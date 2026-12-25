#include "loglib/query/query_format.hpp"

#include "loglib/query/query_parser.hpp"

#include "loglib/core/ascii_case.hpp"
#include "loglib/query/internal/query_lexer.hpp"

#include "loglib/config/filter_expression.hpp"
#include "loglib/time/time_zone_context.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <ratio>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace loglib
{

namespace
{

using namespace internal::query;

/**
 * Range accepted by the pretty printer -- outside [0, 9999] there's no plain ISO spelling in this grammar, so the
 * printer falls back to the epoch_micros:N marker.
 */
constexpr int ISO_YEAR_MAX = 9999;

/**
 * days_from_civil / civil_from_days epoch constant from Howard Hinnant's date algorithms (days between 0000-03-01 and
 * the UNIX epoch 1970-01-01).
 */
constexpr std::int64_t CIVIL_DAYS_EPOCH_OFFSET = 719468;

/** Scratch buffer for std::to_chars(double): 64 bytes fits every output of FormatNumber with slack. */
constexpr std::size_t NUMBER_TO_CHARS_BUFFER_SIZE = 64;

/** Numbers from the first limit up to the second are written without an exponent. */
constexpr double PLAIN_NUMBER_MIN = 1e-6;
constexpr double PLAIN_NUMBER_LIMIT = 1e15;

/**
 * True iff text needs quoting to survive the round-trip (starts with a non-ident char, contains operator chars, or
 * happens to be a reserved keyword).
 */
[[nodiscard]] bool NeedsQuoting(std::string_view text) noexcept
{
    if (text.empty())
    {
        return true;
    }
    if (!IsIdentStart(text.front()))
    {
        return true;
    }
    for (const char ch : text)
    {
        if (!IsIdentChar(ch))
        {
            return true;
        }
    }
    // Reserved keywords must be quoted so they don't relex as tokens.
    static constexpr std::array<std::string_view, 6> RESERVED{"and", "or", "not", "in", "true", "false"};
    return std::ranges::any_of(RESERVED, [text](std::string_view keyword) {
        return EqualsIgnoreCaseAscii(text, keyword);
    });
}

[[nodiscard]] std::string QuoteString(std::string_view text)
{
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (const char ch : text)
    {
        switch (ch)
        {
        case '"':
            out.append("\\\"");
            break;
        case '\\':
            out.append("\\\\");
            break;
        case '\n':
            out.append("\\n");
            break;
        case '\r':
            out.append("\\r");
            break;
        case '\t':
            out.append("\\t");
            break;
        default:
            out.push_back(ch);
            break;
        }
    }
    out.push_back('"');
    return out;
}

[[nodiscard]] std::string FormatIdent(std::string_view text)
{
    return NeedsQuoting(text) ? QuoteString(text) : std::string(text);
}

/**
 * Describes an inclusive bound, given the closest number on its other side. The parser stores an exclusive bound as
 * the number right after the one in the query, so the shorter of the two is the one that was written. Both name
 * exactly the same range.
 */
[[nodiscard]] NumberBound DescribeBound(double bound, double neighbor)
{
    std::string inclusive = FormatNumber(bound);
    // Adding zero turns a negative zero into a plain one.
    std::string exclusive = FormatNumber(neighbor + 0.0);
    // An infinite bound comes from an exclusive bound at the largest number, and it has no spelling of its own.
    if ((std::isinf(bound) && std::isfinite(neighbor)) || exclusive.size() < inclusive.size())
    {
        return {.text = std::move(exclusive), .exclusive = true};
    }
    return {.text = std::move(inclusive), .exclusive = false};
}

/** Calendar fields for a day count relative to the UNIX epoch. */
struct CivilDate
{
    std::int64_t year = 0;
    unsigned month = 1;
    unsigned day = 1;
};

/**
 * civil_from_days (Howard Hinnant's date algorithms): exact inverse of the days_from_civil arithmetic used above, valid
 * across the whole int64_t range including negative days.
 */
[[nodiscard]] CivilDate CivilFromDays(std::int64_t z) noexcept
{
    z += CIVIL_DAYS_EPOCH_OFFSET;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = static_cast<std::uint64_t>(z - (era * 146097)); // [0, 146096]
    const std::uint64_t yoe =                                        // [0, 399]
        (doe - (doe / 1460) + (doe / 36524) - (doe / 146096)) / 365;
    const std::int64_t y = static_cast<std::int64_t>(yoe) + (era * 400);
    const std::uint64_t doy = doe - ((365 * yoe) + (yoe / 4) - (yoe / 100)); // [0, 365]
    const std::uint64_t mp = ((5 * doy) + 2) / 153;                          // [0, 11]
    const auto d = static_cast<unsigned>(doy - (((153 * mp) + 2) / 5) + 1);  // [1, 31]
    // Shift mp, which counts from March, back to a month that counts from January. Use signed arithmetic, because the
    // canonical unsigned wrap form works but is subtle.
    const auto marchBased = static_cast<int>(mp);
    const auto m = static_cast<unsigned>(marchBased + (marchBased < 10 ? 3 : -9)); // [1, 12]
    return CivilDate{.year = y + (m <= 2 ? 1 : 0), .month = m, .day = d};
}

/**
 * Render epoch microseconds as YYYY-MM-DDTHH:MM:SS.uuuuuuZ. Uses the same civil-date arithmetic as ParseIsoTimestamp so
 * the two are exact inverses on every platform, including pre-epoch values (MSVC gmtime_s returns EINVAL below
 * 1969-12-31T12:00:00Z, hence the manual arithmetic).
 *
 * Years outside [0, 9999] (no plain ISO spelling in this grammar) fall back to an epoch_micros:<n> marker. That marker
 * is deliberately not re-parseable, so a corrupt/synthetic far-out bound is visible instead of silently mis-rendered.
 */
[[nodiscard]] std::string FormatTimestampMicros(std::int64_t micros)
{
    // C++ integer division truncates toward zero, so negative microseconds with a non-zero remainder must borrow a
    // whole second. Otherwise -500'000 renders as 1970-01-01T00:00:00.500000Z and not as the correct
    // 1969-12-31T23:59:59.500000Z.
    std::int64_t totalSeconds = micros / MICROS_PER_SECOND;
    std::int64_t microRemainder = micros % MICROS_PER_SECOND;
    if (microRemainder < 0)
    {
        totalSeconds -= 1;
        microRemainder += MICROS_PER_SECOND;
    }

    // Floor-divide into days and seconds of the day, so that values before the epoch land on the previous day and do
    // not truncate toward zero.
    constexpr std::int64_t SECONDS_PER_DAY = 86'400;
    std::int64_t days = totalSeconds / SECONDS_PER_DAY;
    std::int64_t secondOfDay = totalSeconds % SECONDS_PER_DAY;
    if (secondOfDay < 0)
    {
        days -= 1;
        secondOfDay += SECONDS_PER_DAY;
    }

    const CivilDate date = CivilFromDays(days);
    if (date.year < 0 || date.year > ISO_YEAR_MAX)
    {
        return "epoch_micros:" + std::to_string(micros);
    }

    const auto hour = static_cast<int>(secondOfDay / SECONDS_PER_HOUR);
    const auto minute = static_cast<int>((secondOfDay % SECONDS_PER_HOUR) / SECONDS_PER_MINUTE);
    const auto second = static_cast<int>(secondOfDay % SECONDS_PER_MINUTE);

    // std::format avoids the variadic snprintf, which cppcoreguidelines-pro-type-vararg flags, and caps the buffer at
    // what [0, ISO_YEAR_MAX] produces.
    return std::format(
        "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:06}Z",
        static_cast<int>(date.year),
        date.month,
        date.day,
        hour,
        minute,
        second,
        static_cast<int>(microRemainder)
    );
}

// ---- Pretty printer --------------------------------------------------------

enum class Precedence : std::uint8_t
{
    Root,
    Or,
    And,
    Not,
    Atom,
};

void AppendExpression(const FilterExpression &expr, Precedence parent, std::string &out);

void AppendTest(const TextCondition &test, std::string &out)
{
    switch (test.match)
    {
    case TextMatch::Contains:
        out.push_back(':');
        out.append(FormatIdent(test.pattern));
        break;
    case TextMatch::Exactly:
        out.push_back('=');
        // Always quoted so the round-trip stays unambiguous vs. numeric / boolean = literals.
        out.append(QuoteString(test.pattern));
        break;
    case TextMatch::RegularExpression:
        out.push_back('~');
        out.push_back('/');
        for (const char ch : test.pattern)
        {
            if (ch == '/')
            {
                out.append("\\/");
            }
            else
            {
                out.push_back(ch);
            }
        }
        out.push_back('/');
        break;
    case TextMatch::Wildcard:
        out.push_back('%');
        out.append(QuoteString(test.pattern));
        break;
    }
}

void AppendTest(const NumberCondition &test, std::string &out)
{
    // Single value -> =N; one-sided -> >=N / >N / <=N / <N; both sides -> IN [min..max].
    if (test.min && test.max && *test.min == *test.max)
    {
        out.push_back('=');
        out.append(FormatNumber(*test.min));
    }
    else if (test.min && test.max)
    {
        out.append(" IN [");
        out.append(FormatNumber(*test.min));
        out.append("..");
        out.append(FormatNumber(*test.max));
        out.push_back(']');
    }
    else if (test.min)
    {
        const NumberBound bound = DescribeMinimum(*test.min);
        out.append(bound.exclusive ? ">" : ">=");
        out.append(bound.text);
    }
    else if (test.max)
    {
        const NumberBound bound = DescribeMaximum(*test.max);
        out.append(bound.exclusive ? "<" : "<=");
        out.append(bound.text);
    }
    else
    {
        // No bounds -> inert. Debug placeholder only: the parser rejects an empty list.
        out.append(" IN []");
    }
}

void AppendTest(const TimeCondition &test, std::string &out)
{
    if (test.begin && test.end)
    {
        out.append(" IN [");
        out.append(FormatTimestampMicros(*test.begin));
        out.append("..");
        out.append(FormatTimestampMicros(*test.end));
        out.push_back(']');
    }
    else if (test.begin)
    {
        out.append(">=");
        out.append(FormatTimestampMicros(*test.begin));
    }
    else if (test.end)
    {
        out.append("<=");
        out.append(FormatTimestampMicros(*test.end));
    }
    else
    {
        out.append(" IN []");
    }
}

void AppendTest(const BooleanCondition &test, std::string &out)
{
    // Collapse to =true / =false / IN [true, false].
    if (test.includeTrue && test.includeFalse)
    {
        out.append(" IN [true, false]");
    }
    else if (test.includeTrue)
    {
        out.append("=true");
    }
    else if (test.includeFalse)
    {
        out.append("=false");
    }
    else
    {
        out.append(" IN []");
    }
}

void AppendTest(const EnumerationCondition &test, std::string &out)
{
    out.append(" IN [");
    for (std::size_t i = 0; i < test.values.size(); ++i)
    {
        if (i != 0)
        {
            out.append(", ");
        }
        out.append(FormatIdent(test.values[i]));
    }
    out.push_back(']');
}

/**
 * Emit one leaf. Barewords for common cases; quoted forms when the payload would collide with a keyword / operator /
 * number.
 */
void AppendLeaf(const FilterCondition &rule, std::string &out)
{
    const std::string columnText = rule.columnKeys.empty() ? std::string() : FormatIdent(rule.columnKeys.front());
    out.append(columnText);
    std::visit([&out](const auto &test) { AppendTest(test, out); }, rule.test);
}

/** The same condition as exact text tests, because the grammar has no value list that never stands for levels. */
FilterExpression ExactValuesAsTextTests(const FilterCondition &rule, const EnumerationCondition &selection)
{
    FilterExpression::Or either;
    either.children.reserve(selection.values.size());
    for (const std::string &value : selection.values)
    {
        FilterCondition exact{
            .columnKeys = rule.columnKeys,
            .test = TextCondition{.match = TextMatch::Exactly, .pattern = value},
        };
        either.children.push_back(FilterExpression{FilterExpression::Leaf{std::move(exact)}});
    }
    if (either.children.size() == 1)
    {
        return std::move(either.children.front());
    }
    return FilterExpression{std::move(either)};
}

/** The Append functions walk the expression tree recursively. */
// NOLINTNEXTLINE(misc-no-recursion)
void AppendAnd(const FilterExpression::And &node, Precedence parent, std::string &out)
{
    if (node.children.empty())
    {
        // An empty And is match-all. At the top level it renders as the empty string in FormatExpression. A nested
        // empty And is not in the grammar, so emit * as a debug placeholder.
        out.append("*");
        return;
    }
    // A group inside a group of the same kind keeps its parentheses, because the parser reads "a AND (b AND c)" as a
    // nested And and "a AND b AND c" as one flat And.
    const bool needParens = parent >= Precedence::And;
    if (needParens)
    {
        out.push_back('(');
    }
    for (std::size_t i = 0; i < node.children.size(); ++i)
    {
        if (i != 0)
        {
            out.append(" AND ");
        }
        AppendExpression(node.children[i], Precedence::And, out);
    }
    if (needParens)
    {
        out.push_back(')');
    }
}

// NOLINTNEXTLINE(misc-no-recursion)
void AppendOr(const FilterExpression::Or &node, Precedence parent, std::string &out)
{
    if (node.children.empty())
    {
        // Empty Or = match-none. No grammar spelling; debug placeholder.
        out.append("()");
        return;
    }
    const bool needParens = parent >= Precedence::Or;
    if (needParens)
    {
        out.push_back('(');
    }
    for (std::size_t i = 0; i < node.children.size(); ++i)
    {
        if (i != 0)
        {
            out.append(" OR ");
        }
        AppendExpression(node.children[i], Precedence::Or, out);
    }
    if (needParens)
    {
        out.push_back(')');
    }
}

// NOLINTNEXTLINE(misc-no-recursion)
void AppendNot(const FilterExpression::Not &node, std::string &out)
{
    out.append("NOT ");
    if (node.child == nullptr)
    {
        out.append("()");
        return;
    }
    AppendExpression(*node.child, Precedence::Not, out);
}

// NOLINTNEXTLINE(misc-no-recursion)
void AppendExpression(const FilterExpression &expr, Precedence parent, std::string &out)
{
    std::visit(
        // NOLINTNEXTLINE(misc-no-recursion)
        [&out, parent](const auto &node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, FilterExpression::Leaf>)
            {
                const auto *selection = std::get_if<EnumerationCondition>(&node.condition.test);
                if (selection != nullptr && selection->exactValues && !selection->values.empty())
                {
                    AppendExpression(ExactValuesAsTextTests(node.condition, *selection), parent, out);
                    return;
                }
                AppendLeaf(node.condition, out);
            }
            else if constexpr (std::is_same_v<T, FilterExpression::And>)
            {
                AppendAnd(node, parent, out);
            }
            else if constexpr (std::is_same_v<T, FilterExpression::Or>)
            {
                AppendOr(node, parent, out);
            }
            else
            {
                AppendNot(node, out);
            }
        },
        expr.node
    );
}

} // namespace

std::string FormatNumber(double value)
{
    std::array<char, NUMBER_TO_CHARS_BUFFER_SIZE> buffer{};
    const double magnitude = std::abs(value);
    const bool plain = value == 0.0 || (magnitude >= PLAIN_NUMBER_MIN && magnitude < PLAIN_NUMBER_LIMIT);
    char *const first = buffer.data();
    char *const last = first + buffer.size();
    const auto result =
        plain ? std::to_chars(first, last, value, std::chars_format::fixed) : std::to_chars(first, last, value);
    if (result.ec != std::errc{})
    {
        return std::to_string(value);
    }
    return {first, static_cast<std::size_t>(result.ptr - first)};
}

NumberBound DescribeMinimum(double minimum)
{
    return DescribeBound(minimum, std::nextafter(minimum, -std::numeric_limits<double>::infinity()));
}

NumberBound DescribeMaximum(double maximum)
{
    return DescribeBound(maximum, std::nextafter(maximum, std::numeric_limits<double>::infinity()));
}

std::string FormatExpression(const FilterExpression &expression)
{
    // Match-all -> empty string (round-trip contract in the header).
    if (AcceptsEverything(expression))
    {
        return {};
    }
    // Peel single-child And wrappers at the root. A caller that keeps simple leaves apart from advanced subtrees wraps
    // the advanced part in And([X]), and unwrapping it keeps the printed text stable across a round trip. Stop before
    // producing match-all, so a nested empty And still reaches the placeholder path.
    const FilterExpression *effective = &expression;
    while (true)
    {
        const auto *andNode = std::get_if<FilterExpression::And>(&effective->node);
        if (andNode == nullptr || andNode->children.size() != 1 || AcceptsEverything(andNode->children.front()))
        {
            break;
        }
        effective = &andNode->children.front();
    }
    std::string out;
    AppendExpression(*effective, Precedence::Root, out);
    return out;
}

} // namespace loglib
