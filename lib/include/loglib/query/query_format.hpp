/**
 * @brief Writes a filter expression, or one number of it, back as query text.
 *
 * FormatExpression is the inverse of ParseQuery. The advanced filter editor uses it to show the text of a filter that
 * was built in another way, and the tests use it to check that every expression the parser accepts survives a round
 * trip. The number functions let the rest of the app write the bounds of a number filter the same way.
 *
 * This is part of the query module.
 */
#pragma once

#include "loglib/config/filter_expression.hpp"

#include <string>

namespace loglib
{

/**
 * @brief Writes an expression as query text. Every expression that ParseQuery accepts is written so that ParseQuery
 * reads back the same expression.
 *
 * An expression that the parser cannot make has no such guarantee. A leaf with no bounds or values, such as an empty IN
 * list, is written as IN [] for debugging, and that text does not parse.
 *
 * - A bareword is put in quotes when it contains whitespace or operator characters, or starts with a digit. A regular
 *   expression is always written between slashes.
 * - An empty And at the top gives empty text. An empty And deeper in the tree is written as * for debugging, and an
 *   empty Or as (). Neither parses.
 * - An Or under an And or a Not gets parentheses. An And under an And and an Or under an Or do too, because the parser
 *   keeps a group as a nested expression. A Not gets parentheses around its child unless the child is a leaf or another
 *   Not.
 */
[[nodiscard]] std::string FormatExpression(const FilterExpression &expression);

/**
 * @brief Writes a number with the fewest digits that read back as the same number. The locale does not matter.
 *
 * Only very large and very small numbers get an exponent, so 100000 is not written as 1e+05.
 */
[[nodiscard]] std::string FormatNumber(double value);

/**
 * @brief One end of a number range as a person would write it.
 *
 * A NumberCondition holds only inclusive bounds, so the parser stores "more than 100" as the next number after 100,
 * which takes 17 digits to write. This names the 100 instead and says that it does not match itself.
 */
struct NumberBound
{
    /**
     * @brief The number to show.
     */
    std::string text;

    /**
     * @brief True when only numbers beyond the shown one match.
     */
    bool exclusive = false;
};

/**
 * @brief Describes the lower bound of a NumberCondition.
 */
[[nodiscard]] NumberBound DescribeMinimum(double minimum);

/**
 * @brief Describes the upper bound of a NumberCondition.
 */
[[nodiscard]] NumberBound DescribeMaximum(double maximum);

} // namespace loglib
