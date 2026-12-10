#include "loglib/parse/internal/regex_probe.hpp"

#include "loglib/parse/format_detection.hpp"
#include "loglib/parse/internal/line_decoder.hpp"
#include "loglib/parse/internal/probe_line_view.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace loglib::internal
{

std::vector<std::string> CollectProbeLines(std::string_view sample)
{
    std::vector<std::string> lines;
    lines.reserve(PROBE_MAX_LINES);
    std::size_t cursor = 0;
    std::size_t bytesScanned = 0;
    bool firstLine = true;
    while (cursor < sample.size())
    {
        const ProbeLine probe = NextProbeLine(sample, cursor);
        cursor = probe.nextOffset;
        bytesScanned += probe.bytesConsumed;
        std::string_view lineView = probe.line;
        // Some editors start a text file with a byte order mark. Anchors such as ^date in the built-in templates cannot
        // match before it, so detection would refuse the file.
        if (firstLine && lineView.starts_with(UTF8_BYTE_ORDER_MARK))
        {
            lineView.remove_prefix(UTF8_BYTE_ORDER_MARK.size());
        }
        firstLine = false;
        if (!lineView.empty())
        {
            lines.emplace_back(lineView);
        }
        if (bytesScanned >= PROBE_BYTES_BUDGET || lines.size() >= PROBE_MAX_LINES)
        {
            break;
        }
    }
    return lines;
}

bool MatchesWholeLine(const CompiledPattern &pattern, std::string_view line)
{
    const Pcre2MatchDataPtr matchData = pattern.NewMatchData();
    if (matchData == nullptr)
    {
        return false;
    }
    const int rc = pcre2_match(
        pattern.Code(),
        reinterpret_cast<PCRE2_SPTR>(line.data()),
        line.size(),
        /*startoffset*/ 0,
        PCRE2_ANCHORED | PCRE2_ENDANCHORED,
        matchData.get(),
        pattern.Context()
    );
    return rc > 0;
}

bool PatternFitsLines(const CompiledPattern &pattern, std::span<const std::string> lines)
{
    if (lines.size() < PROBE_MIN_MATCHES)
    {
        // Pattern matching is brittle on a one-line sample, so no pattern wins from a coin flip.
        return false;
    }
    std::size_t hits = 0;
    for (const std::string &line : lines)
    {
        if (MatchesWholeLine(pattern, line) && ++hits >= PROBE_MIN_MATCHES)
        {
            return true;
        }
    }
    return false;
}

} // namespace loglib::internal
