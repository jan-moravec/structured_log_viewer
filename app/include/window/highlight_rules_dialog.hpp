/**
 * @brief Opens the highlight rules editor and keeps it on the tab that is selected.
 *
 * A window has one editor for all of its tabs. It stays open when the user selects another tab, and then shows the
 * rules of that tab. Changes that are not saved yet go to the session of the old tab and come back with it.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <QObject>
#include <QPointer>

class HighlightRulesEditor;
class LogSession;
class QWidget;
class ThemeControl;
class UserPrompts;

/** @brief The highlight rules editor of a window. */
class HighlightRulesDialog : public QObject
{
    Q_OBJECT

public:
    HighlightRulesDialog(UserPrompts &prompts, const ThemeControl &theme, QWidget *window);

    /** @brief Edits the rules of a session until the next call. */
    void Bind(LogSession *session);

    /** @brief Stores the edits that are not saved in their session, if the editor shows it. */
    void StoreEdits(LogSession *session) const;

    /** @brief Shows the editor. */
    void Open();

private:
    void CreateEditor();

    /** @brief Shows the unsaved changes of the session, or its rules if there are none. */
    void ShowRules();

    UserPrompts &mPrompts;
    const ThemeControl *mTheme;
    QWidget *mWindow;
    QPointer<HighlightRulesEditor> mEditor;
    QPointer<LogSession> mSession;
    ScopedConnections mConnections;
};
