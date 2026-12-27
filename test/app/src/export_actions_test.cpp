/** Tests for what the export commands check and ask before an export starts. */

#include "dialogs/export_dialog.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "filter_conditions.hpp"
#include "session/session_exporter.hpp"
#include "test_tab.hpp"
#include "window/export_actions.hpp"

#include <QApplication>
#include <QDialogButtonBox>
#include <QFile>
#include <QLineEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWidget>

#include <optional>

using namespace apptest_support;

namespace
{

constexpr auto LINES = "{\"n\":0}\n{\"n\":1}\n";

/** Closes the next dialog of a type without an answer, and counts it. */
template <class Dialog> void CancelDialog(int &shown)
{
    QTimer::singleShot(0, qApp, [&shown] {
        auto *const dialog = qobject_cast<Dialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog != nullptr);
        ++shown;
        dialog->reject();
    });
}

/** Accepts the export dialog with a destination as soon as it opens. */
void AcceptExport(const QString &destination)
{
    QTimer::singleShot(0, qApp, [destination] {
        auto *const dialog = qobject_cast<ExportDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog != nullptr);
        dialog->findChild<QLineEdit *>(QString(), Qt::FindDirectChildrenOnly)->setText(destination);
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
    });
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ExportActionsTest : public QObject
{
    Q_OBJECT

private:
    std::optional<TestTab> mTab;
    std::optional<QWidget> mWindow;
    ExportActions *mActions = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        TestPrompts().Clear();
        mTab.emplace();
        mWindow.emplace();
        mActions = new ExportActions(TestPrompts(), &*mWindow);
        mActions->Bind(&mTab->session, &mTab->view);
    }

    void cleanup()
    {
        mWindow.reset();
        mTab.reset();
    }

    void TestAnEmptyTabHasNothingToExport()
    {
        mActions->ExportRows();
        mActions->ExportBundle();
        QCOMPARE(TestPrompts().Messages().size(), 2);
        QVERIFY(TestPrompts().Messages().last().text.contains(QStringLiteral("No rows")));
        mActions->Bind(nullptr, nullptr);
        mActions->ExportRows();
        mActions->ExportBundle();
        QCOMPARE(TestPrompts().Messages().size(), 2);
    }

    void TestACancelledDialogExportsNothing()
    {
        QVERIFY(mTab->Open(LINES));
        int shown = 0;
        CancelDialog<ExportDialog>(shown);
        mActions->ExportRows();
        CancelDialog<SessionBundleDialog>(shown);
        mActions->ExportBundle();
        QCOMPARE(shown, 2);
        QVERIFY(!mTab->session.Exporter()->IsRunning());
        QVERIFY(TestPrompts().Messages().isEmpty());
    }

    void TestAFilterThatHidesEveryRowLeavesNothingToExport()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QVERIFY(mTab->Open(LINES));
        SetFilter(&mTab->session, QStringLiteral("a"), 0, loglib::NumberCondition{.min = 9});
        const QString path = folder.filePath(QStringLiteral("none.csv"));
        AcceptExport(path);
        mActions->ExportRows();
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QVERIFY(TestPrompts().Messages().first().text.contains(QStringLiteral("No rows match")));
        QVERIFY(!QFile::exists(path));
    }

    void TestALiveTailIsStoppedOnlyForABundle()
    {
        QVERIFY(mTab->Follow(LINES));
        mActions->ExportRows();
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QVERIFY(TestPrompts().Messages().first().text.contains(QStringLiteral("live-tail")));
        QVERIFY(mTab->session.IsLiveTailSession());

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        mActions->ExportBundle();
        QCOMPARE(TestPrompts().Questions().size(), 1);
        QVERIFY(mTab->Model()->IsStreamingActive());

        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        int shown = 0;
        CancelDialog<SessionBundleDialog>(shown);
        mActions->ExportBundle();
        QCOMPARE(shown, 1);
        QVERIFY(!mTab->Model()->IsStreamingActive());
        QCOMPARE(mTab->Model()->rowCount(), 2);
    }
};

QTEST_MAIN(ExportActionsTest)

#include "export_actions_test.moc"
