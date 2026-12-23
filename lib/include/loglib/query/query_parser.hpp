/**
 * @brief Parses the text of the advanced filter into a filter expression.
 *
 * ParseQuery reads a query with and, or, not and groups, and returns either a FilterExpression or an error with the
 * position of the problem. Nesting depth is limited. FormatExpression in query_format.hpp writes an expression back as
 * text.
 *
 * This is part of the query module.
 */
#pragma once

#include "loglib/config/filter_expression.hpp"
#include "loglib/core/error.hpp"
#include "loglib/time/time_zone_context.hpp"

#include <cstddef>
#include <expected>
#include <string_view>

namespace loglib
{

/**
 * @brief Deepest group and NOT nesting ParseQuery accepts.
 *
 * A filter that parses must also open again after it is saved. A group can take four levels of the saved JSON and the
 * JSON reader stops at 256, so 48 groups leave room for the levels around the filter and for the NOT and AND that are
 * added to a parsed query.
 */
inline constexpr std::size_t MAX_QUERY_NESTING = 48;

/**
 * @brief Parses query text into a FilterExpression.
 *
 * Grammar:
 *
 *   query    := or_expr
 *   or_expr  := and_expr ( ('OR'|'or'|'||') and_expr )*
 *   and_expr := not_expr ( ('AND'|'and'|'&&') not_expr )*
 *               -- adjacent not_exprs compose as implicit AND
 *   not_expr := ('NOT'|'not'|'!') not_expr | atom
 *   atom     := '(' or_expr ')' | leaf
 *
 *   leaf     := column op value
 *             | column ('IN'|'in') value_list
 *
 *   column   := ident | quoted-string
 *   op       := ':' | '=' | '~' | '%' | '>' | '>=' | '<' | '<='
 *
 *   value      := quoted-string | number | 'true' | 'false' | bareword | regex-lit
 *   regex-lit  := '/' ... '/'    (only valid after '~')
 *   value_list := '[' value (',' value)* ']'
 *               | '[' bound? '..' bound? ']'     (range form)
 *
 * Leaf semantics:
 *   col:val         String Contains
 *   col="val"       String Exactly
 *   col~/re/        String RegularExpression
 *   col%"pat"       String Wildcard
 *   col=N           Numeric equal
 *   col>N / >=N / <N / <=N   Numeric one-sided range
 *   col=true / =false        Boolean
 *   col IN [a,b,c]  Enumeration multi-select
 *   col IN [a..b]   Numeric or Time range (Time when bounds
 *                   parse as ISO timestamps, else Numeric;
 *                   either bound may be empty)
 *
 * An ISO timestamp without Z or an offset is read in timeZone.
 *
 * AND, OR, NOT and IN can be written in any case, and FormatExpression writes them in upper case. The column name is
 * stored as written, as the only element of FilterCondition::columnKeys. Empty text, or text with only whitespace,
 * gives a match-all expression.
 *
 * An error always has an offset, which is the size of the input when the problem is at its end.
 */
[[nodiscard]] std::expected<FilterExpression, ValidationError> ParseQuery(
    std::string_view input, const TimeZoneContext &timeZone
);

} // namespace loglib
