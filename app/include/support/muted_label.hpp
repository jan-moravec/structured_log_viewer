/**
 * @brief The color of notes that a dialog shows less strongly than its other text.
 *
 * Every built-in theme keeps muted text readable on the background of a window. The color of disabled text looks
 * similar but is weaker, so it is not for text that the user should read. A label that got the color keeps it, so a
 * dialog calls this again in its changeEvent when the theme changes.
 */
#pragma once

class QLabel;

namespace logapp
{

/** @brief Gives a label the color of muted text in the current theme. */
void UseMutedColor(QLabel *label);

} // namespace logapp
