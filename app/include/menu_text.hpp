/**
 * @brief Shows text from logs and users unchanged in menus and tabs.
 *
 * Qt reads an ampersand in the text of an action, a menu or a tab as the mark of a shortcut letter and leaves it out.
 * Column names, filter values, file names and tab names can hold one, so MainWindow passes them through
 * LiteralMenuText before it adds them to a menu or the tab strip.
 */
#pragma once

#include <QLatin1Char>
#include <QString>

namespace logapp
{

/** @brief Returns the text in the form that Qt displays as given. */
[[nodiscard]] inline QString LiteralMenuText(QString text)
{
    return text.replace(QLatin1Char('&'), QStringLiteral("&&"));
}

} // namespace logapp
