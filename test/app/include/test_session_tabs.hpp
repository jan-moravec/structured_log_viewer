/**
 * @brief The tabs of a window with the classes that open and save sessions, but without the window.
 *
 * SessionOpener, SessionArchive and RotationActions work on the tabs of a window and need nothing else of it. This
 * header creates them for their tests.
 */
#pragma once

#include "apptest_support.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_history_manager.hpp"
#include "session/session_loader.hpp"
#include "test_window.hpp"
#include "window/highlight_rules_dialog.hpp"
#include "window/session_archive.hpp"
#include "window/session_tabs.hpp"
#include "window/window_services.hpp"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QWidget>

#include <memory>

namespace apptest_support
{

/** @brief Tabs with a history of their own and a folder for the logs of the test. */
class TestSessionTabs
{
public:
    /** @brief How long a test waits for something that happens on another thread. */
    static constexpr int TIMEOUT_MS = 60000;

private:
    QTemporaryDir mFolder;
    QTemporaryDir mSessions;

public:
    SessionHistoryManager history{
        TestSettings(), QDir(mSessions.path()), std::make_unique<InMemoryRecentsIndexStorage>()
    };
    WindowServices services{
        .settings = TestSettings(),
        .prompts = TestPrompts(),
        .remembered = TestRemembered(),
        .history = &history,
        .timeZone = TestTimeZone()
    };
    QWidget window;
    SessionTabs *tabs = new SessionTabs(services, &window);
    HighlightRulesDialog *highlightRules = new HighlightRulesDialog(TestPrompts(), nullptr, &window);
    SessionArchive *archive = new SessionArchive(tabs, highlightRules, services, &window);

    /** @brief The path of a file in the folder for logs. */
    [[nodiscard]] QString Path(const QString &name) const
    {
        return mFolder.filePath(name);
    }

    [[nodiscard]] QString SessionsFolder() const
    {
        return mSessions.path();
    }

    /** @brief Writes a log with numbered rows and returns its path. */
    [[nodiscard]] QString WriteLog(const QString &name, int rows) const
    {
        QByteArray lines;
        for (int row = 0; row < rows; ++row)
        {
            lines += "{\"n\":" + QByteArray::number(row) + "}\n";
        }
        QFile file(Path(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(lines) != lines.size())
        {
            return {};
        }
        return file.fileName();
    }

    /** @brief Waits until a session has loaded all its files. Returns whether it has the expected number of rows. */
    [[nodiscard]] static bool WaitForRows(const LogSession *session, int rows)
    {
        return QTest::qWaitFor(
            [session, rows] { return session->Model()->rowCount() == rows && !session->IsSessionActive(); }, TIMEOUT_MS
        );
    }
};

} // namespace apptest_support
