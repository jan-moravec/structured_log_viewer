/** Tests for the commands of a main window: where they are, how they are named, and which keys they have. */

#include "dialogs/export_dialog.hpp"
#include "docks/parse_errors_dock.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "test_window.hpp"
#include "theme/theme_control.hpp"

#include <loglib/config/column.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/table/log_table.hpp>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>

#include <cstddef>
#include <optional>
#include <vector>

using namespace apptest_support;

namespace
{

constexpr int TIMEOUT_MS = 60000;

constexpr auto LINES = R"({"level":"info","msg":"one","n":1}
{"level":"error","msg":"two","n":2}
{"level":"info","msg":"three","n":3}
)";

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class WindowCommandsTest : public QObject
{
    Q_OBJECT

private:
    /** Writes lines of JSON to a file, opens it in the selected tab and waits for the rows. */
    [[nodiscard]] bool Open(const QByteArray &lines, const QString &name = QStringLiteral("a.jsonl")) const
    {
        QFile file(mDir->filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(lines) != lines.size())
        {
            return false;
        }
        file.close();
        LogSession *const session = mWindow->activeSession();
        session->Loader()->OpenFiles({file.fileName()});
        return QTest::qWaitFor(
            [session] { return session->Model()->rowCount() > 0 && !session->IsSessionActive(); }, TIMEOUT_MS
        );
    }

    [[nodiscard]] QPushButton *Button(const char *name) const
    {
        return mWindow->findChild<QPushButton *>(QString::fromLatin1(name));
    }

    std::optional<QTemporaryDir> mDir;
    std::optional<ThemeControl> mTheme;
    std::optional<TestWindow> mWindow;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        TestPrompts().Clear();
        mDir.emplace();
        mTheme.emplace(TestSettings());
        mWindow.emplace(&*mTheme);
    }

    void cleanup()
    {
        mWindow.reset();
        mTheme.reset();
        mDir.reset();
    }

    void TestPluralTextsHaveNoBrackets()
    {
        QVERIFY(Open(LINES));
        LogModel *const model = mWindow->activeSession()->Model();
        const auto mismatch = [&](const char *column) {
            const int index = mWindow->activeSession()->FindColumnIndexByKeys({column});
            model->Table().SetColumnType(static_cast<std::size_t>(index), loglib::ColumnType::Boolean, false);
            model->RefreshColumnHealth();
            QCoreApplication::processEvents();
            return Button("diagnosticsButton")->text();
        };
        QCOMPARE(mismatch("msg"), QStringLiteral("1 column mismatch"));
        QCOMPARE(mismatch("n"), QStringLiteral("2 column mismatches"));

        auto *const errors = mWindow->findChild<ParseErrorsDock *>();
        const auto report = [&] {
            errors->AppendParseErrorsForSession(
                mWindow->activeSession(), QStringLiteral("Error"), {loglib::ParseError{.message = "bad line"}}, {}
            );
            return Button("parseErrorsStatusButton")->text();
        };
        QCOMPARE(report(), QStringLiteral("1 parse error"));
        QCOMPARE(report(), QStringLiteral("2 parse errors"));

        const auto preview = [&](std::size_t rows) {
            const ExportDialog dialog(TestPrompts(), rows, 0, QStringLiteral("a"), mDir->path(), /*isLiveTail=*/false);
            return dialog.findChild<QLabel *>(QStringLiteral("exportPreviewLabel"))->text();
        };
        QCOMPARE(preview(1), QStringLiteral("Will export 1 row matching the current filter."));
        QCOMPARE(preview(2), QStringLiteral("Will export 2 rows matching the current filter."));
    }
};

QTEST_MAIN(WindowCommandsTest)
#include "window_commands_test.moc"
