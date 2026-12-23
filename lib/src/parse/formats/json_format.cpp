#include "loglib/parse/internal/format_parsers.hpp"

#include "loglib/parse/format_detection.hpp"

#include "loglib/config/column.hpp"
#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/log_line.hpp"
#include "loglib/core/stream_line_source.hpp"
#include "loglib/core/transparent_string_hash.hpp"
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

#include <tsl/robin_set.h>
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

/** The most segments a flattened key has. An object at a path this long is stored as its JSON text. */
constexpr size_t MAX_JSON_KEY_SEGMENTS = 4;

void InsertSorted(std::vector<loglib::CompactLogValue> &out, KeyId id, loglib::CompactLogValue value)
{
    // Lines tend to have their fields in the same order, and the first line gave the keys their ids in that order.
    if (out.empty() || out.back().Key() < id)
    {
        out.push_back(value.WithKey(id));
        return;
    }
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

std::string_view TrimTrailingJsonWhitespace(std::string_view text)
{
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r' || text.back() == '\t'))
    {
        text.remove_suffix(1);
    }
    return text;
}

/** Turns the source text of a value into a string value that holds that text. */
loglib::CompactLogValue MakeRawTextCompact(
    std::string_view text, bool sourceIsStable, const char *fileBegin, size_t fileSize, std::string &ownedArena
)
{
    if (sourceIsStable)
    {
        return MakeStringCompact(text, fileBegin, fileSize, ownedArena);
    }
    // Padded-scratch fallback: copy into the per-batch arena.
    const uint64_t offset = ownedArena.size();
    ownedArena.append(text.data(), text.size());
    return loglib::CompactLogValue::MakeOwnedString(offset, static_cast<uint32_t>(text.size()));
}

template <class Value>
loglib::CompactLogValue ExtractRawJsonValue(
    Value &value, bool sourceIsStable, const char *fileBegin, size_t fileSize, std::string &ownedArena
)
{
    std::string_view rawJson;
    if (!value.raw_json().get(rawJson))
    {
        return MakeRawTextCompact(TrimTrailingJsonWhitespace(rawJson), sourceIsStable, fileBegin, fileSize, ownedArena);
    }
    return loglib::CompactLogValue::MakeMonostate();
}

/**
 * The number type seen last for each key, so a number is classified only when the fast path of that type does not
 * accept it. The cached type only picks the fast path to try. A fast path accepts a value only when the value's own
 * text has that type, so a key gets the same cell types on every worker.
 */
struct ParseCache
{
    std::vector<simdjson::ondemand::number_type> numberTypes;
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
    growTo(cache.numberTypes, simdjson::ondemand::number_type::signed_integer);
    growTo(cache.hasNumberType, false);
}

/** The keys of the String columns the user fixed. An object whose path is one of them is stored as its JSON text. */
class KeepWholeKeys
{
public:
    explicit KeepWholeKeys(const std::vector<Column> &columns)
    {
        for (const Column &column : columns)
        {
            // The type detector also makes String columns, and leaves autoDetect on. Only the user's choice counts.
            if (column.type == ColumnType::String && !column.autoDetect)
            {
                mKeys.insert(column.keys.begin(), column.keys.end());
            }
        }
    }

    [[nodiscard]] bool Contains(std::string_view path) const
    {
        return !mKeys.empty() && mKeys.contains(path);
    }

private:
    tsl::robin_set<std::string, TransparentStringHash, TransparentStringEqual> mKeys;
};

struct JsonLineState;

/**
 * The key ids of the previous line, by the position of the field. Lines of a log tend to have the same fields in the
 * same order, so comparing the key with the one met there last time usually saves the lookup.
 */
class FieldOrder
{
public:
    /** Starts the next line. */
    void Rewind() noexcept
    {
        mPosition = 0;
    }

    /** The id of the next key of the line. A key that the decoder has not met before is added to the index. */
    KeyId Intern(std::string_view key, JsonLineState &state);

private:
    struct Entry
    {
        std::string key;
        KeyId id = INVALID_KEY_ID;
    };

    std::vector<Entry> mEntries;
    size_t mPosition = 0;
};

/** What the parse of one line writes to and reads from. */
struct JsonLineState
{
    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    std::vector<loglib::CompactLogValue> &result;
    KeyIndex &keys;
    internal::WorkerKeyCache &keyCache;
    ParseCache &cache;
    const KeepWholeKeys &keepWhole;
    bool sourceIsStable;
    const char *fileBegin;
    size_t fileSize;
    std::string &ownedArena;
    /** The dotted path of the object being read. Empty between the fields of the line itself. */
    std::string &path;
    FieldOrder &fieldOrder;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
};

KeyId FieldOrder::Intern(std::string_view key, JsonLineState &state)
{
    if (mPosition == mEntries.size())
    {
        mEntries.emplace_back();
    }
    Entry &entry = mEntries[mPosition];
    ++mPosition;
    if (entry.id != INVALID_KEY_ID && entry.key == key)
    {
        state.keyCache.NoteSeen(entry.id);
        return entry.id;
    }
    entry.id = internal::InternKeyVia(key, state.keys, state.keyCache);
    entry.key.assign(key);
    EnsureCacheCapacity(state.cache, entry.id);
    return entry.id;
}

/**
 * Stores a number under id if the fast path of the number type last seen for the key accepts it. Returns false, with
 * nothing stored, when the value has to be classified.
 */
bool TryParseCachedNumber(JsonLineState &state, simdjson::ondemand::value &value, KeyId id)
{
    if (!state.cache.hasNumberType[id])
    {
        return false;
    }
    switch (state.cache.numberTypes[id])
    {
    case simdjson::ondemand::number_type::signed_integer:
    {
        int64_t i = 0;
        if (!value.get(i))
        {
            InsertSorted(state.result, id, loglib::CompactLogValue::MakeInt64(i));
            return true;
        }
        return false;
    }
    case simdjson::ondemand::number_type::unsigned_integer:
    {
        uint64_t u = 0;
        if (!value.get(u))
        {
            // A value that fits in 64 bits signed is an Int64, as it would be on any other worker.
            InsertSorted(
                state.result,
                id,
                u > static_cast<uint64_t>(INT64_MAX) ? loglib::CompactLogValue::MakeUint64(u)
                                                     : loglib::CompactLogValue::MakeInt64(static_cast<int64_t>(u))
            );
            return true;
        }
        return false;
    }
    case simdjson::ondemand::number_type::floating_point_number:
    {
        // get(double) also accepts 5, so the text must show a fraction or an exponent.
        double d = NAN;
        const std::string_view token = value.raw_json_token();
        if (token.find_first_of(".eE") != std::string_view::npos && !value.get(d))
        {
            InsertSorted(state.result, id, loglib::CompactLogValue::MakeDouble(d));
            return true;
        }
        return false;
    }
    default:
        return false;
    }
}

/** Classifies a number, remembers its type for the key and stores the number under id. */
simdjson::error_code ParseNumber(JsonLineState &state, simdjson::ondemand::value &value, KeyId id)
{
    simdjson::ondemand::number_type numberType = simdjson::ondemand::number_type::signed_integer;
    if (const auto error = value.get_number_type().get(numberType); error)
    {
        return error;
    }
    state.cache.numberTypes[id] = numberType;
    state.cache.hasNumberType[id] = true;
    switch (numberType)
    {
    case simdjson::ondemand::number_type::signed_integer:
    {
        int64_t i = 0;
        if (const auto error = value.get(i); error)
        {
            return error;
        }
        InsertSorted(state.result, id, loglib::CompactLogValue::MakeInt64(i));
        return simdjson::SUCCESS;
    }
    case simdjson::ondemand::number_type::unsigned_integer:
    {
        uint64_t u = 0;
        if (const auto error = value.get(u); error)
        {
            return error;
        }
        InsertSorted(state.result, id, loglib::CompactLogValue::MakeUint64(u));
        return simdjson::SUCCESS;
    }
    case simdjson::ondemand::number_type::floating_point_number:
    {
        double d = NAN;
        if (const auto error = value.get(d); error)
        {
            return error;
        }
        InsertSorted(state.result, id, loglib::CompactLogValue::MakeDouble(d));
        return simdjson::SUCCESS;
    }
    default:
    {
        // An integer too large for 64 bits keeps its exact text.
        const loglib::CompactLogValue rawValue =
            ExtractRawJsonValue(value, state.sourceIsStable, state.fileBegin, state.fileSize, state.ownedArena);
        if (rawValue.tag == loglib::CompactTag::Monostate)
        {
            return simdjson::NUMBER_ERROR;
        }
        InsertSorted(state.result, id, rawValue);
        return simdjson::SUCCESS;
    }
    }
}

/**
 * Stores one value under id. The type was read from the value. A number takes the fast path of the number type last
 * seen for the key, and learns the type again when that path does not accept the value.
 */
simdjson::error_code ParseValue(
    JsonLineState &state, simdjson::ondemand::value &value, simdjson::ondemand::json_type type, KeyId id
)
{
    switch (type)
    {
    case simdjson::ondemand::json_type::boolean:
    {
        bool b = false;
        if (const auto error = value.get(b); error)
        {
            return error;
        }
        InsertSorted(state.result, id, loglib::CompactLogValue::MakeBool(b));
        return simdjson::SUCCESS;
    }
    case simdjson::ondemand::json_type::number:
        if (TryParseCachedNumber(state, value, id))
        {
            return simdjson::SUCCESS;
        }
        return ParseNumber(state, value, id);
    case simdjson::ondemand::json_type::string:
    {
        const loglib::CompactLogValue stringValue =
            ExtractStringValue(value, state.sourceIsStable, state.fileBegin, state.fileSize, state.ownedArena);
        if (stringValue.tag == loglib::CompactTag::Monostate)
        {
            return simdjson::STRING_ERROR;
        }
        InsertSorted(state.result, id, stringValue);
        return simdjson::SUCCESS;
    }
    case simdjson::ondemand::json_type::array:
    case simdjson::ondemand::json_type::object:
    {
        const loglib::CompactLogValue rawValue =
            ExtractRawJsonValue(value, state.sourceIsStable, state.fileBegin, state.fileSize, state.ownedArena);
        if (rawValue.tag == loglib::CompactTag::Monostate)
        {
            return simdjson::TAPE_ERROR;
        }
        InsertSorted(state.result, id, rawValue);
        return simdjson::SUCCESS;
    }
    case simdjson::ondemand::json_type::null:
    default:
    {
        bool isNull = false;
        if (const auto error = value.is_null().get(isNull); error || !isNull)
        {
            return error ? error : simdjson::N_ATOM_ERROR;
        }
        InsertSorted(state.result, id, loglib::CompactLogValue::MakeMonostate());
        return simdjson::SUCCESS;
    }
    }
}

/**
 * Stores a value that is neither an object nor an array and could not be read, such as NaN or 01234, as a string with
 * its raw text. A structural character in the place of a value means the line itself is broken, and then the error of
 * the failed read is returned. Reading a scalar does not move past its start, so its token is still available here.
 */
simdjson::error_code StoreUnreadableValue(
    JsonLineState &state, simdjson::ondemand::value &value, KeyId id, simdjson::error_code error
)
{
    const std::string_view token = TrimTrailingJsonWhitespace(value.raw_json_token());
    if (token.empty() || std::string_view("{}[],:").contains(token.front()))
    {
        return error;
    }
    InsertSorted(
        state.result,
        id,
        MakeRawTextCompact(token, state.sourceIsStable, state.fileBegin, state.fileSize, state.ownedArena)
    );
    return simdjson::SUCCESS;
}

/**
 * Parses the fields of an object. depth is the number of segments in the object's own path: 0 for the line itself. A
 * field whose value is an object is not stored: its fields are parsed in its place. A top-level key is interned from
 * the line with no copy. A nested key is the path, a dot and the field name.
 */
// NOLINTNEXTLINE(misc-no-recursion)
simdjson::error_code ParseObject(JsonLineState &state, simdjson::ondemand::object &object, size_t depth)
{
    for (auto field : object)
    {
        if (field.error())
        {
            return field.error();
        }
        const FastFieldKey fk = ExtractFieldKey(field);
        if (!fk.isView && fk.owned.empty())
        {
            return simdjson::STRING_ERROR;
        }
        const std::string_view name = fk.isView ? fk.view : std::string_view(fk.owned);

        simdjson::ondemand::value value;
        if (const auto error = field.value().get(value); error)
        {
            return error;
        }
        // The type is read before the key is interned, because the key of an object that is flattened must not be
        // interned: it would become an empty column. Reading the type only looks at the first character of the value.
        simdjson::ondemand::json_type type{};
        if (value.type().get(type))
        {
            type = simdjson::ondemand::json_type::unknown;
        }
        const bool isObject = type == simdjson::ondemand::json_type::object;

        // A top-level leaf needs no path, so its name is not copied.
        const size_t parentLength = state.path.size();
        std::string_view key = name;
        if (depth > 0 || isObject)
        {
            if (depth > 0)
            {
                state.path.push_back('.');
            }
            state.path.append(name);
            key = state.path;
        }

        if (isObject && depth + 1 < MAX_JSON_KEY_SEGMENTS && !state.keepWhole.Contains(key))
        {
            simdjson::ondemand::object child;
            if (const auto error = value.get_object().get(child); error)
            {
                return error;
            }
            // NOLINTNEXTLINE(misc-no-recursion)
            if (const auto error = ParseObject(state, child, depth + 1); error)
            {
                return error;
            }
        }
        else
        {
            const KeyId id = state.fieldOrder.Intern(key, state);
            if (auto error = ParseValue(state, value, type, id); error)
            {
                // Reading a malformed container has already moved the parser past its start, so only a scalar can
                // still be stored as text.
                if (!isObject && type != simdjson::ondemand::json_type::array)
                {
                    error = StoreUnreadableValue(state, value, id, error);
                }
                if (error)
                {
                    return error;
                }
            }
        }
        state.path.resize(parentLength);
    }
    return simdjson::SUCCESS;
}

simdjson::error_code ParseJsonLine(JsonLineState &state, simdjson::ondemand::object &object)
{
    state.result.clear();
    state.result.reserve(INITIAL_OBJECT_FIELD_CAPACITY);
    // A line that failed can leave a partial path behind.
    state.path.clear();
    state.fieldOrder.Rewind();
    return ParseObject(state, object, 0);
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
 * the per-key number type cache and the path buffer of nested keys, so successive lines reuse them. A line of a mapped
 * file is read in place when enough bytes follow it, and then its strings can point into the mapping. A stream line is
 * always copied, because a producer's buffer has no padding after the line.
 */
class JsonLineDecoder
{
public:
    /** keepWhole is shared by the decoders of one parse and must outlive them. */
    explicit JsonLineDecoder(const KeepWholeKeys &keepWhole)
        : mKeepWhole(&keepWhole)
    {
    }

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
            JsonLineState state{
                .result = out,
                .keys = ctx.keys,
                .keyCache = ctx.keyCache,
                .cache = mCache,
                .keepWhole = *mKeepWhole,
                .sourceIsStable = sourceIsStable,
                .fileBegin = ctx.stableBytes.data(),
                .fileSize = ctx.stableBytes.size(),
                .ownedArena = ctx.ownedBytes,
                .path = mPath,
                .fieldOrder = mFieldOrder,
            };
            const simdjson::error_code parseError = ParseJsonLine(state, objectValue);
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

    const KeepWholeKeys *mKeepWhole;
    simdjson::ondemand::parser mParser;
    std::string mLinePadded;
    size_t mMaxLineSize = 0;
    ParseCache mCache;
    std::string mPath;
    FieldOrder mFieldOrder;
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
    const KeepWholeKeys keepWhole(options.columns);
    JsonLineDecoder decoder(keepWhole);
    internal::RunStreamingParseLoop(producer, source, decoder, sink, options, std::move(readAhead));
}

void internal::ParseJsonFile(FileLineSource &source, ParseSink &sink, const ParserOptions &options)
{
    const KeepWholeKeys keepWhole(options.columns);
    internal::RunStaticParserPipeline<JsonLineDecoder>(source, sink, options, [&keepWhole] {
        return JsonLineDecoder(keepWhole);
    });
}

} // namespace loglib
