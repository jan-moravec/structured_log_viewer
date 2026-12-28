#include "support/muted_label.hpp"

#include <QApplication>
#include <QColor>
#include <QLabel>
#include <QPalette>

namespace logapp
{

void UseMutedColor(QLabel *label)
{
    // Ask the program, because the label may still have the old color.
    const QColor muted = QApplication::palette().color(QPalette::PlaceholderText);
    // Setting a palette sends the event that this answers, so stop when the color is right.
    if (label->palette().color(label->foregroundRole()) == muted)
    {
        return;
    }
    QPalette palette = label->palette();
    palette.setColor(label->foregroundRole(), muted);
    label->setPalette(palette);
}

} // namespace logapp
