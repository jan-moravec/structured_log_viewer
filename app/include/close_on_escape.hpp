/**
 * @brief Lets Escape close a top-level window that is not a dialog.
 *
 * QDialog closes on Escape by itself, but a plain QWidget shown as a window does not. The editors and the Record
 * Details windows are such widgets, so each calls CloseOnEscape in its constructor to behave like the dialogs.
 */
#pragma once

#include <QKeySequence>
#include <QObject>
#include <QShortcut>
#include <QWidget>

namespace logapp
{

/**
 * @brief Makes Escape close the window.
 *
 * The close event of the window still runs, so the window can ask about unsaved edits.
 */
inline void CloseOnEscape(QWidget *window)
{
    const auto *shortcut = new QShortcut(QKeySequence(Qt::Key_Escape), window);
    QObject::connect(shortcut, &QShortcut::activated, window, &QWidget::close);
}

} // namespace logapp
