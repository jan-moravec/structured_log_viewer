#pragma once

#include <QKeySequence>
#include <QObject>
#include <QShortcut>
#include <QWidget>

namespace logapp
{

/// Makes Escape close @p window, as it does for a `QDialog`. For
/// top-level windows that are plain `QWidget`s. The window's
/// `closeEvent` still runs, so it can ask about unsaved edits.
inline void CloseOnEscape(QWidget *window)
{
    const auto *shortcut = new QShortcut(QKeySequence(Qt::Key_Escape), window);
    QObject::connect(shortcut, &QShortcut::activated, window, &QWidget::close);
}

} // namespace logapp
