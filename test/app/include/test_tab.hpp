/**
 * @brief A tab for tests of the classes that make up a main window.
 *
 * Most parts of a window work with the session and the view of a tab and need nothing else. TestTab has both and can
 * open a log or follow one, so such a part can be tested without a MainWindow.
 */
#pragma once

#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QTest>

using namespace logapp;

namespace apptest_support
{

/** @brief The session and the view of one tab, with the files that it opens. */
class TestTab
{
public:
    /** @brief How long a test waits for something that happens on another thread. */
    static constexpr int TIMEOUT_MS = 60000;

    /** @param theme Colors and icons for the rows, in place of the theme of the test. It must outlive the tab. */
    explicit TestTab(ThemeControl *theme = nullptr)
        : session(ServicesWith(theme)), view(session)
    {
    }

    LogSession session;
    LogSessionView view;

    /** @brief Writes lines of JSON to a file, opens it and waits for the rows. Returns whether that worked. */
    [[nodiscard]] bool Open(const QByteArray &lines, const QString &name = QStringLiteral("a.jsonl"))
    {
        if (!Append(name, lines))
        {
            return false;
        }
        session.Loader()->OpenFiles({mDir.filePath(name)});
        return QTest::qWaitFor([this] { return Model()->rowCount() > 0 && !session.Source().IsActive(); }, TIMEOUT_MS);
    }

    /** @brief Writes lines of JSON to a file, follows it and waits for the rows. Returns whether that worked. */
    [[nodiscard]] bool Follow(const QByteArray &lines, const QString &name = QStringLiteral("tail.jsonl"))
    {
        if (!Append(name, lines))
        {
            return false;
        }
        session.Loader()->OpenLiveTail(mDir.filePath(name));
        return QTest::qWaitFor([this] { return Model()->rowCount() > 0; }, TIMEOUT_MS);
    }

    /** @brief Adds lines to a file of this tab. Returns whether they were written. */
    [[nodiscard]] bool Append(const QString &name, const QByteArray &lines) const
    {
        QFile file(mDir.filePath(name));
        return file.open(QIODevice::Append) && file.write(lines) == lines.size();
    }

    [[nodiscard]] QString PathOf(const QString &name) const
    {
        return mDir.filePath(name);
    }

    [[nodiscard]] LogModel *Model() const
    {
        return session.Model();
    }

    [[nodiscard]] LogTableView *Table() const
    {
        return view.TableView();
    }

private:
    [[nodiscard]] static SessionServices ServicesWith(ThemeControl *theme)
    {
        const SessionServices services = Services().Session();
        return {
            .settings = services.settings,
            .theme = theme != nullptr ? *theme : services.theme,
            .store = services.store,
            .templates = services.templates,
            .timeZone = services.timeZone,
        };
    }

    QTemporaryDir mDir;
};

} // namespace apptest_support
