/**
 * @brief Opens the highlight rules editor and keeps it on the tab that is selected.
 *
 * A window has one editor for all of its tabs. It stays open when the user selects another tab, and then shows the
 * rules of that tab. Every change goes to the session of the tab at once. The rules from before editing, which Undo
 * Changes goes back to, stay with the view of each tab until the editor closes.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <QList>
#include <QObject>
#include <QPointer>

class QWidget;

namespace logapp
{

class HighlightRulesEditor;
class LogSession;
class LogSessionView;
class ThemeControl;

/** @brief The highlight rules editor of a window. */
class HighlightRulesController : public QObject
{
    Q_OBJECT

public:
    HighlightRulesController(const ThemeControl &theme, QWidget *window);

    /** @brief Edits the rules of a tab until the next call. Both are null if there is no tab. */
    void Bind(LogSession *session, LogSessionView *view);

    /** @brief Shows the editor. */
    void Open();

private:
    void CreateEditor();

    /** @brief Shows the rules of the tab, and keeps them for Undo Changes if the editor shows it the first time. */
    void ShowRules();

    /** @brief Drops the rules that Undo Changes would go back to, in every tab. */
    void ForgetRulesBeforeEditing();

    const ThemeControl *mTheme;
    QWidget *mWindow;
    QPointer<HighlightRulesEditor> mEditor;
    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
    ScopedConnections mConnections;

    /** @brief The views that hold rules for Undo Changes. */
    QList<QPointer<LogSessionView>> mViewsWithRules;
};

} // namespace logapp
