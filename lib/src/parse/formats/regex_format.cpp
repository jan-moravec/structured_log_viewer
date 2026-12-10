#include "loglib/parse/internal/format_parsers.hpp"

#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/internal/pcre2_support.hpp"
#include "loglib/core/log_line.hpp"
#include "loglib/core/stream_line_source.hpp"
#include "loglib/parse/internal/classify_bare_scalar.hpp"
#include "loglib/parse/internal/line_decoder.hpp"
#include "loglib/parse/internal/probe_line_view.hpp"
#include "loglib/parse/internal/regex_compiled_pattern.hpp"
#include "loglib/parse/internal/regex_setup.hpp"
#include "loglib/parse/internal/static_parser_pipeline.hpp"
#include "loglib/parse/internal/streaming_parse_loop.hpp"
#include "loglib/parse/parse_sink.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib
{

namespace
{

using internal::CompiledPattern;
using internal::FormatPcre2Error;
using internal::PatternSchema;
using internal::Pcre2CodePtr;
using internal::Pcre2MatchContextPtr;
using internal::Pcre2MatchDataPtr;

/**
 * @brief Interns every named group as a key before the parse starts, in pattern order, so the decoder never has to look
 * a key up by name. CSV does the same with its header.
 */
std::vector<KeyId> InternSchemaKeys(const PatternSchema &schema, KeyIndex &keys)
{
    std::vector<KeyId> ids;
    ids.reserve(schema.groupNames.size());
    for (const std::string &name : schema.groupNames)
    {
        ids.push_back(keys.GetOrInsert(name));
    }
    return ids;
}

// ---------------------------------------------------------------------
// Match-and-emit: shared between the static and streaming pipelines.
// ---------------------------------------------------------------------

/**
 * Run one pcre2_match against @p line and emit the captured
 * named groups as compact values. out is appended in source
 * order (caller sorts before constructing the LogLine). The
 * decoder reuses ClassifyBareScalar so numeric captures get
 * typed (status codes, byte counts, ...), matching CSV's
 * bare-cell typing.
 *
 * fileBegin/fileSize enable the zero-copy Slice fast
 * path for static parsing; streaming callers pass nullptr/0.
 * errorOut is populated on no-match / match-limit / other
 * errors and the function returns false; the caller decides
 * whether to surface it as a ParsedLineError or a
 * LineDecodeResult::Error. The capture of textOnlyKey is always
 * stored as text.
 */
bool MatchLineAndEmit(
    const CompiledPattern &compiled,
    pcre2_match_data *matchData,
    const std::vector<KeyId> &columnKeys,
    std::string_view line,
    const char *fileBegin,
    size_t fileSize,
    std::string &ownedArena,
    std::vector<loglib::CompactLogValue> &out,
    std::string &errorOut,
    KeyId textOnlyKey
)
{
    // Clear the outputs here, so a caller that forgets to clear them between rows cannot leak the previous row's
    // fields.
    out.clear();
    errorOut.clear();

    // Outside UTF mode any bytes are a valid subject, so the check is skipped, and a JIT-compiled pattern is matched
    // directly, which also skips the argument checks of pcre2_match. A UTF pattern keeps the checked call, because
    // invalid UTF-8 must be reported and not read.
    const auto *subject = reinterpret_cast<PCRE2_SPTR>(line.data());
    int rc = 0;
    if (compiled.Utf())
    {
        rc = pcre2_match(compiled.Code(), subject, line.size(), 0, 0, matchData, compiled.Context());
    }
    else if (compiled.JitCompiled())
    {
        rc = pcre2_jit_match(compiled.Code(), subject, line.size(), 0, 0, matchData, compiled.Context());
    }
    else
    {
        rc = pcre2_match(compiled.Code(), subject, line.size(), 0, PCRE2_NO_UTF_CHECK, matchData, compiled.Context());
    }
    if (rc == PCRE2_ERROR_NOMATCH)
    {
        errorOut = "Line did not match the regex pattern.";
        return false;
    }
    if (rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_DEPTHLIMIT)
    {
        errorOut = "Pattern match exceeded the backtracking limit on this line.";
        return false;
    }
    if (rc < 0)
    {
        errorOut = fmt::format("PCRE2 match error: {}", FormatPcre2Error(rc));
        return false;
    }

    const PCRE2_SIZE *ovector = pcre2_get_ovector_pointer(matchData);
    const auto captureCount = static_cast<uint32_t>(rc);

    const auto &schema = compiled.Schema();
    out.reserve(schema.groupIndices.size());
    for (size_t i = 0; i < schema.groupIndices.size(); ++i)
    {
        const uint32_t groupIndex = schema.groupIndices[i];
        if (groupIndex >= captureCount)
        {
            continue;
        }
        const PCRE2_SIZE startOff = ovector[2 * groupIndex];
        const PCRE2_SIZE endOff = ovector[(2 * groupIndex) + 1];
        if (startOff == PCRE2_UNSET || endOff == PCRE2_UNSET || endOff < startOff)
        {
            // Optional groups (e.g. (?<pid>\d+)?) that did not
            // participate are simply absent from the row; lookups
            // return monostate.
            continue;
        }
        const std::string_view captured(line.data() + startOff, endOff - startOff);
        if (captured.empty())
        {
            // Same convention as CSV: an empty capture is
            // "field present but blank" — drop it so it doesn't
            // bloat the per-line array.
            continue;
        }
        // The capture that continuation lines are added to must stay text, or the continuations could not join it.
        const loglib::CompactLogValue compact =
            columnKeys[i] == textOnlyKey ? internal::MakeStringCompact(captured, fileBegin, fileSize, ownedArena)
                                         : internal::ClassifyBareScalar(captured, fileBegin, fileSize, ownedArena);
        out.push_back(compact.WithKey(columnKeys[i]));
    }
    return true;
}

// ---------------------------------------------------------------------
// Static-pipeline glue.
// ---------------------------------------------------------------------

/**
 * Test @p line with an anchored, partial-hard header probe. A partial
 * prefix counts as a header so an incomplete live-tail line is not
 * folded into the preceding record.
 */
bool RegexLooksLikeHeader(const CompiledPattern &compiled, pcre2_match_data *matchData, std::string_view line)
{
    if (line.empty() || compiled.Code() == nullptr)
    {
        return false;
    }
    const int rc = pcre2_match(
        compiled.Code(),
        reinterpret_cast<PCRE2_SPTR>(line.data()),
        line.size(),
        /*startoffset*/ 0,
        PCRE2_ANCHORED | PCRE2_PARTIAL_HARD,
        matchData,
        compiled.Context()
    );
    return rc >= 0 || rc == PCRE2_ERROR_PARTIAL;
}

/**
 * The regex decoder. It classifies continuation lines according to its mode. UntilNextHeader uses the header anchor
 * when one is supplied, otherwise it probes the main compiled pattern. It owns the match data, which is mutable PCRE2
 * state, so each worker needs its own decoder over the shared compiled patterns.
 */
class RegexLineDecoder
{
public:
    /** A UTF-8 byte order mark can start the first line, and the pattern should still match from its start. */
    static constexpr bool K_STRIP_BOM = true;

    RegexLineDecoder(
        const CompiledPattern &compiled,
        const std::vector<KeyId> &columnKeys,
        ContinuationMode mode = ContinuationMode::None,
        const CompiledPattern *headerAnchor = nullptr
    )
        : mCompiled(&compiled),
          mColumnKeys(&columnKeys),
          mMode(mode),
          mContinuationTarget(
              (mode != ContinuationMode::None && !columnKeys.empty()) ? columnKeys.back() : INVALID_KEY_ID
          )
    {
        mMatchData = compiled.NewMatchData();
        if (mMode == ContinuationMode::UntilNextHeader)
        {
            mHeaderProbe = (headerAnchor != nullptr) ? headerAnchor : &compiled;
            mHeaderMatchData = mHeaderProbe->NewMatchData();
        }
    }

    internal::LineDecodeResult Decode(
        std::string_view line,
        internal::LineContext &ctx,
        std::vector<loglib::CompactLogValue> &out,
        std::string &errorOut
    )
    {
        // The schema keys are interned before the parse starts, so the key cache is not needed.
        out.clear();

        // Classify continuations before record matching to avoid false errors.
        if (mMode == ContinuationMode::Indented)
        {
            if (line.front() == ' ' || line.front() == '\t')
            {
                return internal::LineDecodeResult::Continue;
            }
        }
        else if (
            mMode == ContinuationMode::UntilNextHeader &&
            !RegexLooksLikeHeader(*mHeaderProbe, mHeaderMatchData.get(), line)
        )
        {
            return internal::LineDecodeResult::Continue;
        }

        if (!MatchLineAndEmit(
                *mCompiled,
                mMatchData.get(),
                *mColumnKeys,
                line,
                ctx.stableBytes.data(),
                ctx.stableBytes.size(),
                ctx.ownedBytes,
                out,
                errorOut,
                mContinuationTarget
            ))
        {
            return internal::LineDecodeResult::Error;
        }
        // A row stores its fields by ascending key id, and the captures come in pattern order.
        std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.Key() < b.Key(); });
        return internal::LineDecodeResult::Emit;
    }

    /** The key of the pattern's final source-order named group, or none when continuation is off. */
    [[nodiscard]] KeyId ContinuationTarget() const noexcept
    {
        return mContinuationTarget;
    }

private:
    const CompiledPattern *mCompiled;
    const std::vector<KeyId> *mColumnKeys;
    ContinuationMode mMode;
    KeyId mContinuationTarget;
    /** Non-owning header probe; null outside UntilNextHeader mode. */
    const CompiledPattern *mHeaderProbe = nullptr;
    Pcre2MatchDataPtr mMatchData;
    /**
     * Match data is tied to mHeaderProbe and cannot be shared with
     * the main pattern's match state.
     */
    Pcre2MatchDataPtr mHeaderMatchData;
};

static_assert(internal::LineDecoder<RegexLineDecoder>, "RegexLineDecoder must satisfy the LineDecoder concept");

/**
 * @brief What a regex parse needs besides the sink: the compiled patterns, the keys of the groups and the continuation
 * mode.
 *
 * The decoders that MakeDecoder returns point into this object, so it must outlive them. Both parse drivers join their
 * workers before they return, so a setup on the stack of the caller does.
 */
struct RegexParseSetup
{
    CompiledPattern compiled;
    std::optional<CompiledPattern> headerAnchor;
    std::vector<KeyId> columnKeys;
    ContinuationMode mode = ContinuationMode::None;

    [[nodiscard]] RegexLineDecoder MakeDecoder() const
    {
        return RegexLineDecoder(compiled, columnKeys, mode, headerAnchor.has_value() ? &*headerAnchor : nullptr);
    }
};

/**
 * @brief Compiles the patterns of the settings and interns the keys of the groups. The error is what the parse reports
 * when it cannot start.
 *
 * The header anchor only counts in UntilNextHeader mode. Keys are interned after both patterns compiled, so a refused
 * setting leaves no keys behind.
 */
std::expected<RegexParseSetup, std::string> PrepareRegexParse(const RegexSettings &settings, KeyIndex &keys)
{
    auto compiled = internal::CompileRegexPattern(settings.pattern);
    if (!compiled)
    {
        return std::unexpected(std::move(compiled.error()));
    }
    auto headerAnchor = internal::CompileHeaderAnchor(
        settings.continuation == ContinuationMode::UntilNextHeader ? std::string_view(settings.headerAnchor)
                                                                   : std::string_view{}
    );
    if (!headerAnchor)
    {
        return std::unexpected(std::move(headerAnchor.error()));
    }

    RegexParseSetup setup{
        .compiled = std::move(*compiled),
        .headerAnchor = std::move(*headerAnchor),
        .columnKeys = {},
        .mode = settings.continuation,
    };
    setup.columnKeys = InternSchemaKeys(setup.compiled.Schema(), keys);
    return setup;
}

} // namespace

void internal::ParseRegexStream(
    BytesProducer &producer,
    StreamLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
    std::string readAhead,
    const RegexSettings &settings
)
{
    const auto setup = PrepareRegexParse(settings, sink.Keys());
    if (!setup)
    {
        internal::FinishWithError(sink, ParseError{.message = setup.error()}, 0);
        return;
    }

    RegexLineDecoder decoder = setup->MakeDecoder();
    // The named groups are interned up front, so the loop announces them as declared keys.
    internal::RunStreamingParseLoop(producer, source, decoder, sink, options, std::move(readAhead), setup->columnKeys);
}

void internal::ParseRegexFile(
    FileLineSource &source, ParseSink &sink, const ParserOptions &options, const RegexSettings &settings
)
{
    const auto setup = PrepareRegexParse(settings, sink.Keys());
    if (!setup)
    {
        internal::FinishWithError(sink, ParseError{.message = setup.error()}, 0);
        return;
    }

    // The compiled patterns are shared read-only by the decoding workers. The pipeline joins them before it returns, so
    // the setup on this stack outlives them. The named groups are interned up front, so the pipeline announces them as
    // declared keys.
    internal::RunStaticParserPipeline<RegexLineDecoder>(
        source, sink, options, [&] { return setup->MakeDecoder(); }, setup->columnKeys
    );
}

} // namespace loglib
