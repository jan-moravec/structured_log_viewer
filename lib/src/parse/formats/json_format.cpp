#include "loglib/parse/internal/format_parsers.hpp"

#include "loglib/parse/format_detection.hpp"

#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/log_line.hpp"
#include "loglib/core/stream_line_source.hpp"
#include "loglib/parse/internal/line_decoder.hpp"
#include "loglib/parse/internal/probe_line_view.hpp"
#include "loglib/parse/internal/static_parser_pipeline.hpp"
#include "loglib/parse/internal/streaming_parse_loop.hpp"
#include "loglib/parse/parse_sink.hpp"
#include "loglib/time/internal/timestamp_promotion.hpp"

#include <date/date.h>
#include <fmt/format.h>
#include <glaze/glaze.hpp>
#include <algorithm>

#include <simdjson.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib
{

namespace
{

/** The key of a JSON field. A key without escapes is a view into the line; one with escapes is decoded into owned. */
struct FastFieldKey
{
    bool isView = false;
    std::string_view view;
    std::string owned;
};

template <class Field> FastFieldKey ExtractFieldKey(Field &field)
{
    FastFieldKey result;

    std::string_view escaped;
    if (field.escaped_key().get(escaped))
    {
        return result;
    }

    if (!escaped.contains('\\'))
    {
        result.isView = true;
        result.view = escaped;
        return result;
    }

    std::string_view unescaped;
    if (!field.unescaped_key().get(unescaped))
    {
        result.isView = false;
        result.owned = std::string(unescaped);
    }
    return result;
}

/**
 * The field count from which InsertSorted uses a binary search in place of a scan from the back. Set on the wide-row
 * benchmarks.
 */
constexpr size_t INSERT_SORTED_LOWER_BOUND_THRESHOLD = 8;
constexpr size_t INITIAL_OBJECT_FIELD_CAPACITY = 16;
constexpr size_t LINE_PADDED_EXTRA_SLACK_BYTES = 64;

void InsertSorted(std::vector<loglib::CompactLogValue> &out, KeyId id, loglib::CompactLogValue value)
{
    if (out.size() < INSERT_SORTED_LOWER_BOUND_THRESHOLD)
    {
        auto it = out.end();
        while (it != out.begin())
        {
            auto prev = it - 1;
            if (prev->Key() < id)
            {
                break;
            }
            if (prev->Key() == id)
            {
                *prev = value.WithKey(id);
                return;
            }
            it = prev;
        }
        out.insert(it, value.WithKey(id));
        return;
    }

    // Asymmetric comparator: std::ranges::lower_bound rejects it.
    const auto it = std::lower_bound(out.begin(), out.end(), id, [](const loglib::CompactLogValue &lhs, KeyId rhs) {
        return lhs.Key() < rhs;
    });
    if (it != out.end() && it->Key() == id)
    {
        *it = value.WithKey(id);
        return;
    }
    out.insert(it, value.WithKey(id));
}

/**
 * Turns a string into a compact value. Text that lies inside the mapped file becomes a Slice value with no copy.
 * Other text is appended to ownedArena and becomes an OwnedString value.
 */
loglib::CompactLogValue MakeStringCompact(
    std::string_view sv, const char *fileBegin, size_t fileSize, std::string &ownedArena
)
{
    if (sv.data() >= fileBegin && sv.data() + sv.size() <= fileBegin + fileSize)
    {
        const auto offset = static_cast<uint64_t>(sv.data() - fileBegin);
        return loglib::CompactLogValue::MakeSlice(offset, static_cast<uint32_t>(sv.size()));
    }
    const uint64_t offset = ownedArena.size();
    ownedArena.append(sv.data(), sv.size());
    return loglib::CompactLogValue::MakeOwnedString(offset, static_cast<uint32_t>(sv.size()));
}

template <class Value>
loglib::CompactLogValue ExtractStringValue(
    Value &value, bool sourceIsStable, const char *fileBegin, size_t fileSize, std::string &ownedArena
)
{
    // The string_view fast path is safe only when simdjson iterates over the mapped file. The views of the padded
    // scratch fallback dangle on the next line. The source aliasing of raw_json_token() and raw_json() is pinned to
    // simdjson v4.6.3, so verify it again when the version changes. The fast-path fraction of the allocations benchmark
    // is the regression signal.
    if (sourceIsStable)
    {
        const std::string_view rawToken(value.raw_json_token());
        if (rawToken.size() >= 2 && rawToken.front() == '"' && rawToken.back() == '"')
        {
            const std::string_view inner = rawToken.substr(1, rawToken.size() - 2);
            if (!inner.contains('\\'))
            {
                return MakeStringCompact(inner, fileBegin, fileSize, ownedArena);
            }
        }
    }

    std::string_view stringValue;
    if (!value.get_string().get(stringValue))
    {
        // Padded scratch fallback: the view points into the scratch buffer of the worker, so MakeStringCompact falls
        // through to the OwnedString arena path.
        return MakeStringCompact(stringValue, fileBegin, fileSize, ownedArena);
    }
    return loglib::CompactLogValue::MakeMonostate();
}

template <class Value>
loglib::CompactLogValue ExtractRawJsonValue(
    Value &value, bool sourceIsStable, const char *fileBegin, size_t fileSize, std::string &ownedArena
)
{
    std::string_view rawJson;
    if (!value.raw_json().get(rawJson))
    {
        while (!rawJson.empty() &&
               (rawJson.back() == ' ' || rawJson.back() == '\n' || rawJson.back() == '\r' || rawJson.back() == '\t'))
        {
            rawJson.remove_suffix(1);
        }
        if (sourceIsStable)
        {
            return MakeStringCompact(rawJson, fileBegin, fileSize, ownedArena);
        }
        // Padded-scratch fallback: copy into the per-batch arena.
        const uint64_t offset = ownedArena.size();
        ownedArena.append(rawJson.data(), rawJson.size());
        return loglib::CompactLogValue::MakeOwnedString(offset, static_cast<uint32_t>(rawJson.size()));
    }
    return loglib::CompactLogValue::MakeMonostate();
}

/**
 * The simdjson type seen last for each key, so the type queries run only on the first value of a key. The cached number
 * type only picks the fast path to try. A fast path accepts a value only when the value's own text has that type, so a
 * key gets the same cell types on every worker.
 */
struct ParseCache
{
    std::vector<simdjson::ondemand::json_type> keyTypes;
    std::vector<simdjson::ondemand::number_type> numberTypes;
    std::vector<bool> hasKeyType;
    std::vector<bool> hasNumberType;
};

void EnsureCacheCapacity(ParseCache &cache, KeyId id)
{
    const size_t needed = static_cast<size_t>(id) + 1;
    // Geometric growth keeps the wide-log first-batch cost amortized O(K).
    auto growTo = [needed](auto &vec, auto fill) {
        if (vec.size() >= needed)
        {
            return;
        }
        const size_t target = std::max(needed, vec.size() * 2);
        vec.resize(target, fill);
    };
    growTo(cache.keyTypes, simdjson::ondemand::json_type::null);
    growTo(cache.hasKeyType, false);
    growTo(cache.numberTypes, simdjson::ondemand::number_type::signed_integer);
    growTo(cache.hasNumberType, false);
}

void ParseJsonLine(
    std::vector<loglib::CompactLogValue> &result,
    simdjson::ondemand::object &object,
    KeyIndex &keys,
    ParseCache &cache,
    bool sourceIsStable,
    internal::WorkerKeyCache &keyCache,
    const char *fileBegin,
    size_t fileSize,
    std::string &ownedArena,
    simdjson::error_code &outError
)
{
    result.clear();
    result.reserve(INITIAL_OBJECT_FIELD_CAPACITY);
    outError = simdjson::SUCCESS;

    for (auto field : object)
    {
        if (field.error())
        {
            outError = field.error();
            return;
        }
        const FastFieldKey fk = ExtractFieldKey(field);
        if (!fk.isView && fk.owned.empty())
        {
            outError = simdjson::STRING_ERROR;
            return;
        }

        const KeyId keyId = internal::InternKeyVia(fk.isView ? fk.view : std::string_view(fk.owned), keys, keyCache);
        EnsureCacheCapacity(cache, keyId);

        auto value = field.value();

        if (cache.hasKeyType[keyId])
        {
            const auto type = cache.keyTypes[keyId];
            switch (type)
            {
            case simdjson::ondemand::json_type::boolean:
            {
                bool b = false;
                if (!value.get(b))
                {
                    InsertSorted(result, keyId, loglib::CompactLogValue::MakeBool(b));
                    continue;
                }
                break;
            }
            case simdjson::ondemand::json_type::number:
            {
                if (cache.hasNumberType[keyId])
                {
                    switch (cache.numberTypes[keyId])
                    {
                    case simdjson::ondemand::number_type::signed_integer:
                    {
                        int64_t i = 0;
                        if (!value.get(i))
                        {
                            InsertSorted(result, keyId, loglib::CompactLogValue::MakeInt64(i));
                            continue;
                        }
                        break;
                    }
                    case simdjson::ondemand::number_type::unsigned_integer:
                    {
                        uint64_t u = 0;
                        if (!value.get(u))
                        {
                            // A value that fits in 64 bits signed is an Int64, as it would be on any other worker.
                            InsertSorted(
                                result,
                                keyId,
                                u > static_cast<uint64_t>(INT64_MAX)
                                    ? loglib::CompactLogValue::MakeUint64(u)
                                    : loglib::CompactLogValue::MakeInt64(static_cast<int64_t>(u))
                            );
                            continue;
                        }
                        break;
                    }
                    case simdjson::ondemand::number_type::floating_point_number:
                    {
                        // get(double) also accepts 5, so the text must show a fraction or an exponent.
                        double d = NAN;
                        std::string_view token;
                        if (!value.raw_json_token().get(token) &&
                            token.find_first_of(".eE") != std::string_view::npos && !value.get(d))
                        {
                            InsertSorted(result, keyId, loglib::CompactLogValue::MakeDouble(d));
                            continue;
                        }
                        break;
                    }
                    default:
                        break;
                    }
                }
                break;
            }
            case simdjson::ondemand::json_type::string:
            {
                const loglib::CompactLogValue stringValue =
                    ExtractStringValue(value, sourceIsStable, fileBegin, fileSize, ownedArena);
                if (stringValue.tag != loglib::CompactTag::Monostate)
                {
                    InsertSorted(result, keyId, stringValue);
                    continue;
                }
                break;
            }
            case simdjson::ondemand::json_type::array:
            case simdjson::ondemand::json_type::object:
            {
                const loglib::CompactLogValue rawValue =
                    ExtractRawJsonValue(value, sourceIsStable, fileBegin, fileSize, ownedArena);
                if (rawValue.tag == loglib::CompactTag::Monostate)
                {
                    // Reading a malformed container has already moved the iterator past its start, so the value
                    // cannot be asked for its type again. The line is an error, as it is on the uncached path.
                    outError = simdjson::TAPE_ERROR;
                    return;
                }
                InsertSorted(result, keyId, rawValue);
                continue;
            }
            case simdjson::ondemand::json_type::null:
                if (value.is_null())
                {
                    InsertSorted(result, keyId, loglib::CompactLogValue::MakeMonostate());
                    continue;
                }
                break;
            default:
                break;
            }
        }

        auto typeResult = value.type();
        if (typeResult.error())
        {
            outError = typeResult.error();
            return;
        }

        const auto type = typeResult.value();
        cache.keyTypes[keyId] = type;
        cache.hasKeyType[keyId] = true;

        switch (type)
        {
        case simdjson::ondemand::json_type::boolean:
        {
            bool b = false;
            if (const auto error = value.get(b); error)
            {
                outError = error;
                return;
            }
            InsertSorted(result, keyId, loglib::CompactLogValue::MakeBool(b));
            break;
        }
        case simdjson::ondemand::json_type::number:
        {
            auto numberType = value.get_number_type();
            if (numberType.error())
            {
                outError = numberType.error();
                return;
            }
            cache.numberTypes[keyId] = numberType.value();
            cache.hasNumberType[keyId] = true;
            switch (numberType.value())
            {
            case simdjson::ondemand::number_type::signed_integer:
            {
                int64_t i = 0;
                if (const auto error = value.get(i); error)
                {
                    outError = error;
                    return;
                }
                InsertSorted(result, keyId, loglib::CompactLogValue::MakeInt64(i));
                break;
            }
            case simdjson::ondemand::number_type::unsigned_integer:
            {
                uint64_t u = 0;
                if (const auto error = value.get(u); error)
                {
                    outError = error;
                    return;
                }
                InsertSorted(result, keyId, loglib::CompactLogValue::MakeUint64(u));
                break;
            }
            case simdjson::ondemand::number_type::floating_point_number:
            {
                double d = NAN;
                if (const auto error = value.get(d); error)
                {
                    outError = error;
                    return;
                }
                InsertSorted(result, keyId, loglib::CompactLogValue::MakeDouble(d));
                break;
            }
            default:
            {
                // An integer too large for 64 bits keeps its exact text.
                const loglib::CompactLogValue rawValue =
                    ExtractRawJsonValue(value, sourceIsStable, fileBegin, fileSize, ownedArena);
                if (rawValue.tag == loglib::CompactTag::Monostate)
                {
                    outError = simdjson::NUMBER_ERROR;
                    return;
                }
                InsertSorted(result, keyId, rawValue);
                break;
            }
            }
            break;
        }
        case simdjson::ondemand::json_type::string:
        {
            const loglib::CompactLogValue stringValue =
                ExtractStringValue(value, sourceIsStable, fileBegin, fileSize, ownedArena);
            if (stringValue.tag == loglib::CompactTag::Monostate)
            {
                outError = simdjson::STRING_ERROR;
                return;
            }
            InsertSorted(result, keyId, stringValue);
            break;
        }
        case simdjson::ondemand::json_type::array:
        case simdjson::ondemand::json_type::object:
        {
            const loglib::CompactLogValue rawValue =
                ExtractRawJsonValue(value, sourceIsStable, fileBegin, fileSize, ownedArena);
            if (rawValue.tag == loglib::CompactTag::Monostate)
            {
                outError = simdjson::TAPE_ERROR;
                return;
            }
            InsertSorted(result, keyId, rawValue);
            break;
        }
        case simdjson::ondemand::json_type::null:
        default:
        {
            bool isNull = false;
            if (const auto error = value.is_null().get(isNull); error || !isNull)
            {
                outError = error ? error : simdjson::N_ATOM_ERROR;
                return;
            }
            InsertSorted(result, keyId, loglib::CompactLogValue::MakeMonostate());
            break;
        }
        }
    }
}

} // namespace

namespace internal
{

bool LooksLikeJson(std::string_view sniffBuffer)
{
    std::size_t cursor = 0;
    while (cursor < sniffBuffer.size())
    {
        const internal::ProbeLine probe = internal::NextProbeLine(sniffBuffer, cursor);
        cursor = probe.nextOffset;
        if (probe.line.empty())
        {
            continue;
        }
        // padded_string owns a copy with the padding simdjson reads past the end. simdjson::pad would count trailing
        // whitespace of the line as padding and let the parser read beyond the string.
        const simdjson::padded_string padded(probe.line);
        simdjson::ondemand::parser parser;
        auto doc = parser.iterate(padded);
        return !doc.get_object().error();
    }
    return false;
}

} // namespace internal

namespace
{

/**
 * The JSON decoder. It owns the simdjson parser, a padded copy of the line for the lines that cannot be read in place,
 * and the per-key type cache, so successive lines reuse them. A line of a mapped file is read in place when enough
 * bytes follow it, and then its strings can point into the mapping. A stream line is always copied, because a
 * producer's buffer has no padding after the line.
 */
class JsonLineDecoder
{
public:
    JsonLineDecoder() = default;

    /**
     * Decodes one line into compact values whose OwnedString payloads point into ctx.ownedBytes. It returns Emit for a
     * row, and an empty object still gives a row with no fields. On a parse failure it returns Error with the message
     * in errorOut. It never returns Skip, because JSON has no header line.
     */
    internal::LineDecodeResult Decode(
        std::string_view line,
        internal::LineContext &ctx,
        std::vector<loglib::CompactLogValue> &out,
        std::string &errorOut
    )
    {
        out.clear();
        try
        {
            // The mapped file is read in place when SIMDJSON_PADDING bytes follow the line. Otherwise the line is
            // copied into a padded scratch buffer and its strings are copied out.
            const bool sourceIsStable = !ctx.stableBytes.empty() && ctx.bytesAfterLine >= simdjson::SIMDJSON_PADDING;
            auto result = sourceIsStable ? mParser.iterate(line.data(), line.size(), line.size() + ctx.bytesAfterLine)
                                         : IteratePadded(line);
            if (result.error())
            {
                errorOut = std::string(simdjson::error_message(result.error()));
                return internal::LineDecodeResult::Error;
            }

            auto object = result.get_object();
            if (object.error())
            {
                errorOut = "Not a JSON object.";
                return internal::LineDecodeResult::Error;
            }

            auto objectValue = object.value();
            simdjson::error_code parseError = simdjson::SUCCESS;
            ParseJsonLine(
                out,
                objectValue,
                ctx.keys,
                mCache,
                sourceIsStable,
                ctx.keyCache,
                ctx.stableBytes.data(),
                ctx.stableBytes.size(),
                ctx.ownedBytes,
                parseError
            );
            if (parseError)
            {
                errorOut = std::string(simdjson::error_message(parseError));
                return internal::LineDecodeResult::Error;
            }
            return internal::LineDecodeResult::Emit;
        }
        catch (const std::exception &e)
        {
            errorOut = std::string(e.what());
            return internal::LineDecodeResult::Error;
        }
    }

    /** The result is a variable for the drivers, which compare it with INVALID_KEY_ID at run time. */
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    [[nodiscard]] KeyId ContinuationTarget() const noexcept
    {
        return INVALID_KEY_ID;
    }

private:
    simdjson::simdjson_result<simdjson::ondemand::document> IteratePadded(std::string_view line)
    {
        const size_t needed = line.size() + simdjson::SIMDJSON_PADDING;
        if (line.size() > mMaxLineSize || mLinePadded.size() < needed)
        {
            mMaxLineSize = std::max(mMaxLineSize, line.size());
            mLinePadded.resize(mMaxLineSize + simdjson::SIMDJSON_PADDING + LINE_PADDED_EXTRA_SLACK_BYTES);
        }
        std::memcpy(mLinePadded.data(), line.data(), line.size());
        std::memset(mLinePadded.data() + line.size(), 0, simdjson::SIMDJSON_PADDING);
        return mParser.iterate(mLinePadded.data(), line.size(), mLinePadded.size());
    }

    simdjson::ondemand::parser mParser;
    std::string mLinePadded;
    size_t mMaxLineSize = 0;
    ParseCache mCache;
};

static_assert(internal::LineDecoder<JsonLineDecoder>, "JsonLineDecoder must satisfy the LineDecoder concept");

} // namespace

void internal::ParseJsonStream(
    BytesProducer &producer,
    StreamLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
    std::string readAhead
)
{
    JsonLineDecoder decoder;
    internal::RunStreamingParseLoop(producer, source, decoder, sink, options, std::move(readAhead));
}

void internal::ParseJsonFile(FileLineSource &source, ParseSink &sink, const ParserOptions &options)
{
    internal::RunStaticParserPipeline<JsonLineDecoder>(source, sink, options, [] { return JsonLineDecoder{}; });
}

} // namespace loglib
