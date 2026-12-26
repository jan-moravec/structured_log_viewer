/**
 * @brief Tokens, lexer and value parsing for the query language.
 *
 * The advanced filter text is split into tokens by Lexer. The helpers here also read numbers and ISO 8601 timestamps,
 * which the parser and the printer's quoting rules both need. Only query_parser.cpp and query_format.cpp include it.
 * The function bodies are in query_lexer.cpp.
 *
 * This is part of the query module.
 */
#pragma once

#include "loglib/query/query_parser.hpp"
#include "loglib/time/time_zone_context.hpp"

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace loglib::internal::query
{

/** @brief Factors for converting time units. The parser and the printer share them. */
inline constexpr int SECONDS_PER_MINUTE = 60;
inline constexpr int SECONDS_PER_HOUR = 3600;
inline constexpr std::int64_t MICROS_PER_SECOND = 1'000'000;

/**
 * @brief Tokens emitted by the lexer.
 *
 * Ident is a bareword column or value. Quoted carries the decoded body of a quoted string. Regex carries the body of a
 * slash-delimited pattern and is only produced after the tilde operator. Number carries the raw digits. The remaining
 * kinds are keywords and punctuation named after what they match.
 */
enum class TokenKind : std::uint8_t
{
    Ident,
    Quoted,
    Regex,
    Number,
    True,
    False,
    KwAnd,
    KwOr,
    KwNot,
    KwIn,
    Colon,
    Eq,
    Tilde,
    Percent,
    Gt,
    GtEq,
    Lt,
    LtEq,
    LParen,
    RParen,
    LBracket,
    RBracket,
    Comma,
    DotDot,
    End,
};

struct Token
{
    TokenKind kind = TokenKind::End;
    /** @brief The text of an Ident, Quoted, Regex or Number token, with quotes and escapes decoded. */
    std::string text;
    /** @brief The byte position of the token in the input, used in error messages. */
    std::size_t offset = 0;
};

/**
 * @brief True for a byte of a character outside ASCII. The syntax uses only ASCII, so such a byte is always part of a
 * word and queries in any language need no quotes.
 */
[[nodiscard]] inline bool IsNonAscii(char ch) noexcept
{
    constexpr unsigned char FIRST_NON_ASCII = 0x80;
    return static_cast<unsigned char>(ch) >= FIRST_NON_ASCII;
}

/**
 * @brief True for characters that may continue a bareword. Operator and bracket characters are excluded, so the lexer
 * never has to go back.
 */
[[nodiscard]] inline bool IsIdentChar(char ch) noexcept
{
    return IsNonAscii(ch) || (std::isalnum(static_cast<unsigned char>(ch)) != 0) || ch == '_' || ch == '.' || ch == '-';
}

[[nodiscard]] inline bool IsIdentStart(char ch) noexcept
{
    return IsNonAscii(ch) || (std::isalpha(static_cast<unsigned char>(ch)) != 0) || ch == '_';
}

/** @brief Splits query text into tokens, one at a time. */
class Lexer
{
public:
    explicit Lexer(std::string_view input) noexcept
        : mInput(input)
    {
    }

    /**
     * @brief Returns the next token. After the end of the input it keeps returning End, so a caller can look ahead
     * without special cases.
     */
    [[nodiscard]] std::expected<Token, ValidationError> Next();

    /**
     * @brief Returns the next token as a slash-delimited regular expression. The parser calls it after a tilde, which
     * keeps the slash an error everywhere else.
     */
    [[nodiscard]] std::expected<Token, ValidationError> NextRegex();

private:
    void SkipWhitespace() noexcept;

    [[nodiscard]] std::expected<Token, ValidationError> LexQuoted();

    /**
     * @brief Reads an ISO 8601 timestamp as one Ident token.
     *
     * It accepts the same shapes as ParseIsoTimestamp: a date alone, or a date and time, with an optional fraction and
     * zone. It returns nullopt if the text is not one, and the caller then tries a number. It can throw, because it
     * builds a string, and the exception reaches the parser like any other error.
     */
    [[nodiscard]] std::optional<Token> TryLexIsoTimestamp();

    [[nodiscard]] std::expected<Token, ValidationError> LexNumber();

    [[nodiscard]] std::expected<Token, ValidationError> LexIdent();

    std::string_view mInput;
    std::size_t mPos = 0;
};

/**
 * @brief Reads text as a number for a range bound. Returns nullopt if it is not one, and the range parser then tries
 * an ISO timestamp.
 *
 * The decimal separator is a dot under every locale. It uses CLocaleStrtod because some standard libraries do not
 * implement from_chars for doubles. CLocaleStrtod accepts more than the query grammar allows, so leading spaces and
 * hexadecimal prefixes are rejected first. That keeps forms such as col > 42, col = -1.5 and col IN [1e3..2e3] valid
 * and nothing else.
 */
[[nodiscard]] std::optional<double> ParseDouble(std::string_view text);

/**
 * @brief Reads an ISO 8601 timestamp, with an optional fraction and zone, as microseconds since the epoch.
 *
 * The shape and the calendar ranges are checked strictly, so a typo gives an error and not a date that rolled over.
 */
[[nodiscard]] std::optional<std::int64_t> ParseIsoTimestamp(std::string_view text, const TimeZoneContext &timeZone);

} // namespace loglib::internal::query
