#include "loglib/query/internal/query_lexer.hpp"

#include "loglib/time/time_zone_context.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace loglib::internal::query
{

namespace
{

// The constants below name the digit positions, ranges and scale factors of ISO 8601 timestamps, so the parsing code reads without bare numbers.

/** @brief The length of a date written as YYYY-MM-DD, and the positions of its digits and separators. */
constexpr std::size_t ISO_DATE_LEN = 10;
constexpr std::size_t ISO_YEAR_LEN = 4;
constexpr std::size_t ISO_MONTH_DIGIT_POS = 5;
constexpr std::size_t ISO_MONTH_LAST_DIGIT_POS = 6;
constexpr std::size_t ISO_MONTH_DAY_DASH_POS = 7;
constexpr std::size_t ISO_DAY_DIGIT_POS = 8;
constexpr std::size_t ISO_DAY_LAST_DIGIT_POS = 9;
/** @brief The length of HH:MM, the shortest time of day that may follow the date. */
constexpr std::size_t ISO_TIME_HHMM_LEN = 5;

/** @brief Limits of calendar and clock fields. An upper limit is included unless noted. */
constexpr int MONTHS_PER_YEAR = 12;
constexpr int FEB_DAYS_LEAP = 29;
constexpr int FEB_DAYS_NORMAL = 28;
constexpr int HOUR_MAX_INCLUSIVE = 24; // ISO end-of-day 24:00:00
constexpr int MINUTE_MAX_INCLUSIVE = 59;
constexpr int SECOND_MAX_INCLUSIVE = 60; // ISO leap second :60
constexpr int TZ_HOUR_MAX_INCLUSIVE = 23;

/** @brief Factors for converting time units and for calendar arithmetic. */
constexpr int DECIMAL_BASE = 10;

/**
 * @brief The largest denominator kept while reading a fraction of a second. Past it, the value already has microsecond
 * precision and further digits change nothing.
 */
constexpr std::int64_t MICROS_DENOM_CAP = 10'000'000;

/** @brief The number of days in a month of a year (month 1 to 12), by the Gregorian calendar. */
int DaysInMonth(int year, int month) noexcept
{
    // Days per month for the non-February cases. February varies with the leap-year check below.
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
    constexpr std::array<int, MONTHS_PER_YEAR> LENGTHS{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > MONTHS_PER_YEAR)
    {
        return 0;
    }
    if (month == 2)
    {
        // Gregorian leap-year rule: divisible by 4 except centuries that are not divisible by 400.
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
        const bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
        return leap ? FEB_DAYS_LEAP : FEB_DAYS_NORMAL;
    }
    return LENGTHS[static_cast<std::size_t>(month - 1)];
}

/** @brief True if the text starts with four ASCII digits, as an ISO year does. */
bool StartsWithDigitYear(std::string_view text) noexcept
{
    if (text.size() < 4)
    {
        return false;
    }
    for (std::size_t i = 0; i < 4; ++i)
    {
        if (std::isdigit(static_cast<unsigned char>(text[i])) == 0)
        {
            return false;
        }
    }
    return true;
}

} // namespace

std::expected<Token, ValidationError> Lexer::Next()
{
    SkipWhitespace();
    Token tok;
    tok.offset = mPos;
    if (mPos >= mInput.size())
    {
        tok.kind = TokenKind::End;
        return tok;
    }
    const char ch = mInput[mPos];
    if (ch == '"')
    {
        return LexQuoted();
    }
    if (ch == '(')
    {
        ++mPos;
        tok.kind = TokenKind::LParen;
        return tok;
    }
    if (ch == ')')
    {
        ++mPos;
        tok.kind = TokenKind::RParen;
        return tok;
    }
    if (ch == '[')
    {
        ++mPos;
        tok.kind = TokenKind::LBracket;
        return tok;
    }
    if (ch == ']')
    {
        ++mPos;
        tok.kind = TokenKind::RBracket;
        return tok;
    }
    if (ch == ',')
    {
        ++mPos;
        tok.kind = TokenKind::Comma;
        return tok;
    }
    if (ch == ':')
    {
        ++mPos;
        tok.kind = TokenKind::Colon;
        return tok;
    }
    if (ch == '=')
    {
        ++mPos;
        tok.kind = TokenKind::Eq;
        return tok;
    }
    if (ch == '~')
    {
        ++mPos;
        tok.kind = TokenKind::Tilde;
        return tok;
    }
    if (ch == '%')
    {
        ++mPos;
        tok.kind = TokenKind::Percent;
        return tok;
    }
    if (ch == '>')
    {
        ++mPos;
        if (mPos < mInput.size() && mInput[mPos] == '=')
        {
            ++mPos;
            tok.kind = TokenKind::GtEq;
        }
        else
        {
            tok.kind = TokenKind::Gt;
        }
        return tok;
    }
    if (ch == '<')
    {
        ++mPos;
        if (mPos < mInput.size() && mInput[mPos] == '=')
        {
            ++mPos;
            tok.kind = TokenKind::LtEq;
        }
        else
        {
            tok.kind = TokenKind::Lt;
        }
        return tok;
    }
    if (ch == '.' && mPos + 1 < mInput.size() && mInput[mPos + 1] == '.')
    {
        mPos += 2;
        tok.kind = TokenKind::DotDot;
        return tok;
    }
    if (ch == '&' && mPos + 1 < mInput.size() && mInput[mPos + 1] == '&')
    {
        mPos += 2;
        tok.kind = TokenKind::KwAnd;
        return tok;
    }
    if (ch == '|' && mPos + 1 < mInput.size() && mInput[mPos + 1] == '|')
    {
        mPos += 2;
        tok.kind = TokenKind::KwOr;
        return tok;
    }
    if (ch == '!')
    {
        ++mPos;
        tok.kind = TokenKind::KwNot;
        return tok;
    }
    // A number literal may start with a sign followed by a digit, so ranges like [-1..1] parse. The ISO 8601 shape takes precedence, so 2024-01-02T00:00:00Z is not split at the dash.
    if ((std::isdigit(static_cast<unsigned char>(ch)) != 0) ||
        ((ch == '+' || ch == '-') && mPos + 1 < mInput.size() &&
         std::isdigit(static_cast<unsigned char>(mInput[mPos + 1])) != 0))
    {
        if (auto iso = TryLexIsoTimestamp(); iso.has_value())
        {
            return *iso;
        }
        return LexNumber();
    }
    if (IsIdentStart(ch))
    {
        return LexIdent();
    }
    ValidationError err;
    err.offset = mPos;
    err.message = std::string("unexpected character '") + ch + "'";
    return std::unexpected(err);
}

std::expected<Token, ValidationError> Lexer::NextRegex()
{
    SkipWhitespace();
    Token tok;
    tok.offset = mPos;
    if (mPos >= mInput.size() || mInput[mPos] != '/')
    {
        ValidationError err;
        err.offset = mPos;
        err.message = "expected '/' to open regex literal";
        return std::unexpected(err);
    }
    ++mPos;
    std::string body;
    while (mPos < mInput.size())
    {
        const char ch = mInput[mPos];
        if (ch == '\\' && mPos + 1 < mInput.size())
        {
            // Escapes are kept as written because the regex engine decodes them. Only \/ collapses to /.
            const char next = mInput[mPos + 1];
            if (next == '/')
            {
                body.push_back('/');
            }
            else
            {
                body.push_back('\\');
                body.push_back(next);
            }
            mPos += 2;
            continue;
        }
        if (ch == '/')
        {
            ++mPos;
            tok.kind = TokenKind::Regex;
            tok.text = std::move(body);
            return tok;
        }
        body.push_back(ch);
        ++mPos;
    }
    ValidationError err;
    err.offset = mPos;
    err.message = "unterminated regex literal";
    return std::unexpected(err);
}

void Lexer::SkipWhitespace() noexcept
{
    while (mPos < mInput.size() && (std::isspace(static_cast<unsigned char>(mInput[mPos])) != 0))
    {
        ++mPos;
    }
}

std::expected<Token, ValidationError> Lexer::LexQuoted()
{
    Token tok;
    tok.offset = mPos;
    tok.kind = TokenKind::Quoted;
    ++mPos; // consume opening "
    std::string body;
    while (mPos < mInput.size())
    {
        const char ch = mInput[mPos];
        if (ch == '\\' && mPos + 1 < mInput.size())
        {
            const char next = mInput[mPos + 1];
            switch (next)
            {
            case '"':
                body.push_back('"');
                break;
            case '\\':
                body.push_back('\\');
                break;
            case 'n':
                body.push_back('\n');
                break;
            case 'r':
                body.push_back('\r');
                break;
            case 't':
                body.push_back('\t');
                break;
            default:
                body.push_back(next);
                break;
            }
            mPos += 2;
            continue;
        }
        if (ch == '"')
        {
            ++mPos;
            tok.text = std::move(body);
            return tok;
        }
        body.push_back(ch);
        ++mPos;
    }
    ValidationError err;
    err.offset = mPos;
    err.message = "unterminated string literal";
    return std::unexpected(err);
}

std::optional<Token> Lexer::TryLexIsoTimestamp()
{
    // A date needs at least ten bytes: YYYY-MM-DD.
    if (mPos + ISO_DATE_LEN > mInput.size())
    {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < ISO_YEAR_LEN; ++i)
    {
        if (std::isdigit(static_cast<unsigned char>(mInput[mPos + i])) == 0)
        {
            return std::nullopt;
        }
    }
    if (mInput[mPos + ISO_YEAR_LEN] != '-')
    {
        return std::nullopt;
    }
    for (std::size_t i = ISO_MONTH_DIGIT_POS; i <= ISO_MONTH_LAST_DIGIT_POS; ++i)
    {
        if (std::isdigit(static_cast<unsigned char>(mInput[mPos + i])) == 0)
        {
            return std::nullopt;
        }
    }
    if (mInput[mPos + ISO_MONTH_DAY_DASH_POS] != '-')
    {
        return std::nullopt;
    }
    for (std::size_t i = ISO_DAY_DIGIT_POS; i <= ISO_DAY_LAST_DIGIT_POS; ++i)
    {
        if (std::isdigit(static_cast<unsigned char>(mInput[mPos + i])) == 0)
        {
            return std::nullopt;
        }
    }
    const std::size_t start = mPos;
    std::size_t cursor = mPos + ISO_DATE_LEN;
    // The time part is optional: T or a space, then HH:MM, then optional seconds, fraction and zone.
    if (cursor < mInput.size() && (mInput[cursor] == 'T' || mInput[cursor] == ' '))
    {
        const std::size_t timeStart = cursor;
        ++cursor;
        if (cursor + ISO_TIME_HHMM_LEN > mInput.size() ||
            std::isdigit(static_cast<unsigned char>(mInput[cursor])) == 0 ||
            std::isdigit(static_cast<unsigned char>(mInput[cursor + 1])) == 0 || mInput[cursor + 2] != ':' ||
            std::isdigit(static_cast<unsigned char>(mInput[cursor + 3])) == 0 ||
            std::isdigit(static_cast<unsigned char>(mInput[cursor + 4])) == 0)
        {
            // There is no time part, so rewind and let the bare date match.
            cursor = timeStart;
        }
        else
        {
            cursor += ISO_TIME_HHMM_LEN;
            if (cursor + 2 < mInput.size() && mInput[cursor] == ':' &&
                std::isdigit(static_cast<unsigned char>(mInput[cursor + 1])) != 0 &&
                std::isdigit(static_cast<unsigned char>(mInput[cursor + 2])) != 0)
            {
                cursor += 3;
            }
            // A fraction needs a digit, so .. after a bound stays a token.
            if (cursor + 1 < mInput.size() && (mInput[cursor] == '.' || mInput[cursor] == ',') &&
                std::isdigit(static_cast<unsigned char>(mInput[cursor + 1])) != 0)
            {
                ++cursor;
                while (cursor < mInput.size() && (std::isdigit(static_cast<unsigned char>(mInput[cursor])) != 0))
                {
                    ++cursor;
                }
            }
            if (cursor < mInput.size())
            {
                const char tzCh = mInput[cursor];
                if (tzCh == 'Z')
                {
                    ++cursor;
                }
                else if (tzCh == '+' || tzCh == '-')
                {
                    ++cursor;
                    while (
                        cursor < mInput.size() &&
                        (mInput[cursor] == ':' || (std::isdigit(static_cast<unsigned char>(mInput[cursor])) != 0)))
                    {
                        ++cursor;
                    }
                }
            }
        }
    }
    // Reject the token if it runs into more identifier or number characters.
    if (cursor < mInput.size() && IsIdentChar(mInput[cursor]) && mInput[cursor] != '-' && mInput[cursor] != '.')
    {
        return std::nullopt;
    }
    Token tok;
    tok.kind = TokenKind::Ident;
    tok.offset = start;
    tok.text = std::string(mInput.substr(start, cursor - start));
    mPos = cursor;
    return tok;
}

std::expected<Token, ValidationError> Lexer::LexNumber()
{
    Token tok;
    tok.offset = mPos;
    tok.kind = TokenKind::Number;
    const std::size_t start = mPos;
    if (mInput[mPos] == '+' || mInput[mPos] == '-')
    {
        ++mPos;
    }
    while (mPos < mInput.size() && (std::isdigit(static_cast<unsigned char>(mInput[mPos])) != 0))
    {
        ++mPos;
    }
    // A decimal part must not swallow the dots of 1..2, so that .. stays a token.
    if (mPos < mInput.size() && mInput[mPos] == '.' && (mPos + 1 >= mInput.size() || mInput[mPos + 1] != '.'))
    {
        ++mPos;
        while (mPos < mInput.size() && (std::isdigit(static_cast<unsigned char>(mInput[mPos])) != 0))
        {
            ++mPos;
        }
    }
    if (mPos < mInput.size() && (mInput[mPos] == 'e' || mInput[mPos] == 'E'))
    {
        const std::size_t expStart = mPos;
        ++mPos;
        if (mPos < mInput.size() && (mInput[mPos] == '+' || mInput[mPos] == '-'))
        {
            ++mPos;
        }
        const std::size_t digitsStart = mPos;
        while (mPos < mInput.size() && (std::isdigit(static_cast<unsigned char>(mInput[mPos])) != 0))
        {
            ++mPos;
        }
        // Reject 1e, 1e+ and 1e- here, so that the error points at the exponent and not at the start of the token.
        if (mPos == digitsStart)
        {
            ValidationError err;
            err.offset = expStart;
            err.message = "exponent in numeric literal must include at least one digit";
            return std::unexpected(err);
        }
    }
    tok.text = std::string(mInput.substr(start, mPos - start));
    return tok;
}

std::expected<Token, ValidationError> Lexer::LexIdent()
{
    Token tok;
    tok.offset = mPos;
    const std::size_t start = mPos;
    while (mPos < mInput.size() && IsIdentChar(mInput[mPos]))
    {
        ++mPos;
    }
    tok.text = std::string(mInput.substr(start, mPos - start));
    // Keywords match in any letter case.
    std::string lower = tok.text;
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (lower == "and")
    {
        tok.kind = TokenKind::KwAnd;
    }
    else if (lower == "or")
    {
        tok.kind = TokenKind::KwOr;
    }
    else if (lower == "not")
    {
        tok.kind = TokenKind::KwNot;
    }
    else if (lower == "in")
    {
        tok.kind = TokenKind::KwIn;
    }
    else if (lower == "true")
    {
        tok.kind = TokenKind::True;
    }
    else if (lower == "false")
    {
        tok.kind = TokenKind::False;
    }
    else
    {
        tok.kind = TokenKind::Ident;
    }
    return tok;
}

std::optional<double> ParseDouble(std::string_view text)
{
    if (text.empty())
    {
        return std::nullopt;
    }
    // strtod accepts leading whitespace, hexadecimal prefixes and the text before an embedded null. None of them is a number in the query grammar.
    const auto firstChar = static_cast<unsigned char>(text.front());
    if (std::isspace(firstChar) != 0)
    {
        return std::nullopt;
    }
    if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    {
        return std::nullopt;
    }
    if (text.contains('\0'))
    {
        return std::nullopt;
    }
    // strtod needs a null-terminated buffer, so copy the text. Bounds are short.
    const std::string nulTerminated(text);
    const char *first = nulTerminated.c_str();
    char *end = nullptr;
    const double value = std::strtod(first, &end);
    if (end == nullptr || end != first + nulTerminated.size())
    {
        return std::nullopt;
    }
    // Some libraries set ERANGE for a result that underflows to a tiny number, which is a valid bound and which the
    // printer writes for an exclusive bound next to zero. Only a result too large for a double is rejected.
    if (!std::isfinite(value))
    {
        return std::nullopt;
    }
    return value;
}

std::optional<std::int64_t> ParseIsoTimestamp(std::string_view text, const TimeZoneContext &timeZone)
{
    if (!StartsWithDigitYear(text))
    {
        return std::nullopt;
    }
    if (text.size() < ISO_DATE_LEN)
    {
        return std::nullopt;
    }
    if (text[ISO_YEAR_LEN] != '-')
    {
        return std::nullopt;
    }

    const auto readInt = [](std::string_view sv, std::size_t start, std::size_t width) -> std::optional<int> {
        if (start + width > sv.size())
        {
            return std::nullopt;
        }
        int out = 0;
        for (std::size_t i = 0; i < width; ++i)
        {
            const char ch = sv[start + i];
            if (std::isdigit(static_cast<unsigned char>(ch)) == 0)
            {
                return std::nullopt;
            }
            out = (out * DECIMAL_BASE) + (ch - '0');
        }
        return out;
    };

    const auto year = readInt(text, 0, ISO_YEAR_LEN);
    const auto month = readInt(text, ISO_MONTH_DIGIT_POS, 2);
    if (!year.has_value() || !month.has_value())
    {
        return std::nullopt;
    }
    if (text.size() < ISO_DATE_LEN || text[ISO_MONTH_DAY_DASH_POS] != '-')
    {
        return std::nullopt;
    }
    const auto day = readInt(text, ISO_DAY_DIGIT_POS, 2);
    if (!day.has_value())
    {
        return std::nullopt;
    }
    // Reject out-of-range fields. The formula below would roll 2024-13-45 over to 2025-02-14.
    if (*month < 1 || *month > MONTHS_PER_YEAR || *day < 1 || *day > DaysInMonth(*year, *month))
    {
        return std::nullopt;
    }

    int hour = 0;
    int minute = 0;
    int second = 0;
    std::int64_t fractionalMicros = 0;
    std::int64_t offsetSeconds = 0;
    bool hasZone = false;
    std::size_t cursor = ISO_DATE_LEN;
    if (cursor < text.size() && (text[cursor] == 'T' || text[cursor] == ' '))
    {
        ++cursor;
        const auto h = readInt(text, cursor, 2);
        if (!h.has_value() || cursor + 2 >= text.size() || text[cursor + 2] != ':')
        {
            return std::nullopt;
        }
        hour = *h;
        cursor += 3;
        const auto m = readInt(text, cursor, 2);
        if (!m.has_value())
        {
            return std::nullopt;
        }
        minute = *m;
        cursor += 2;
        if (cursor < text.size() && text[cursor] == ':')
        {
            ++cursor;
            const auto s = readInt(text, cursor, 2);
            if (!s.has_value())
            {
                return std::nullopt;
            }
            second = *s;
            cursor += 2;
        }
        // Accept the ISO end of day (24:00:00) and the leap second (:60), which both roll over below. Reject anything past 24:00:00, so that 24:00:00.5 does not become 00:00:00.5 of the next day.
        if (hour > HOUR_MAX_INCLUSIVE || minute > MINUTE_MAX_INCLUSIVE || second > SECOND_MAX_INCLUSIVE ||
            (hour == HOUR_MAX_INCLUSIVE && (minute != 0 || second != 0)))
        {
            return std::nullopt;
        }
        if (cursor < text.size() && (text[cursor] == '.' || text[cursor] == ','))
        {
            ++cursor;
            std::int64_t fractional = 0;
            std::int64_t denom = 1;
            while (cursor < text.size() && (std::isdigit(static_cast<unsigned char>(text[cursor])) != 0) &&
                   denom < MICROS_DENOM_CAP)
            {
                fractional = (fractional * DECIMAL_BASE) + (text[cursor] - '0');
                denom *= DECIMAL_BASE;
                ++cursor;
            }
            // Ignore digits past microsecond precision.
            while (cursor < text.size() && (std::isdigit(static_cast<unsigned char>(text[cursor])) != 0))
            {
                ++cursor;
            }
            // Scale the fraction to microseconds.
            fractionalMicros = (fractional * MICROS_PER_SECOND) / denom;
            // Reject 24:00:00.5 for the same reason.
            if (hour == HOUR_MAX_INCLUSIVE && fractionalMicros != 0)
            {
                return std::nullopt;
            }
        }
        // The zone is optional: Z, +HH:MM, +HHMM, -HH:MM or -HHMM.
        if (cursor < text.size())
        {
            const char tzCh = text[cursor];
            if (tzCh == 'Z')
            {
                hasZone = true;
                ++cursor;
            }
            else if (tzCh == '+' || tzCh == '-')
            {
                hasZone = true;
                const int sign = (tzCh == '-') ? -1 : 1;
                ++cursor;
                const auto tzH = readInt(text, cursor, 2);
                if (!tzH.has_value())
                {
                    return std::nullopt;
                }
                cursor += 2;
                int tzM = 0;
                if (cursor < text.size() && text[cursor] == ':')
                {
                    // Minutes are mandatory after the colon, so +00: and +00:0 are rejected.
                    ++cursor;
                    const auto tzMinutes = readInt(text, cursor, 2);
                    if (!tzMinutes.has_value())
                    {
                        return std::nullopt;
                    }
                    tzM = *tzMinutes;
                    cursor += 2;
                }
                else if (cursor + 1 < text.size() && (std::isdigit(static_cast<unsigned char>(text[cursor])) != 0))
                {
                    // The compact form +HHMM has two more digits.
                    const auto tzMinutes = readInt(text, cursor, 2);
                    if (!tzMinutes.has_value())
                    {
                        return std::nullopt;
                    }
                    tzM = *tzMinutes;
                    cursor += 2;
                }
                if (*tzH > TZ_HOUR_MAX_INCLUSIVE || tzM > MINUTE_MAX_INCLUSIVE)
                {
                    return std::nullopt;
                }
                offsetSeconds = sign * ((*tzH * SECONDS_PER_HOUR) + (tzM * SECONDS_PER_MINUTE));
            }
        }
    }
    if (cursor != text.size())
    {
        return std::nullopt;
    }
    // The civil-from-fields conversion uses Howard Hinnant's date algorithms, which need no time zone database.
    const long long y = *year - ((*month <= 2) ? 1 : 0);
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = static_cast<unsigned long long>(y - (era * 400));
    const long long m = *month;
    const auto doy = static_cast<unsigned long long>((((153LL * (m + ((m > 2) ? -3 : 9))) + 2) / 5) + (*day - 1));
    const unsigned long long doe = (yoe * 365) + (yoe / 4) - (yoe / 100) + doy;
    const long long daysSinceEpoch = (era * 146097) + static_cast<long long>(doe) - 719468;
    const long long secondsSinceEpoch = (daysSinceEpoch * 86400LL) + (static_cast<long long>(hour) * 3600LL) +
                                        (static_cast<long long>(minute) * 60LL) + static_cast<long long>(second) -
                                        offsetSeconds;
    // A bare date keeps hour, minute and second at zero, which is midnight.
    const std::int64_t micros = (secondsSinceEpoch * 1'000'000LL) + fractionalMicros;
    return hasZone ? micros : timeZone.LocalToUtc(micros);
}

} // namespace loglib::internal::query
