/** Tests for what the export commands check and ask before an export starts. */

#include "dialogs/export_dialog.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "filter_conditions.hpp"
#include "session/session_exporter.hpp"
#include "test_tab.hpp"
#include "window/export_actions.hpp"

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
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

void SetDestination(const QDialog &dialog, const QString &path)
{
    dialog.findChild<QLineEdit *>(QString(), Qt::FindDirectChildrenOnly)->setText(path);
}

/** Clicks the button that accepts. The dialog stays open if it refuses its inputs. */
void Accept(const QDialog &dialog)
{
    dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
}

/** Accepts the export dialog with a destination as soon as it opens. */
void AcceptExport(const QString &destination)
{
    QTimer::singleShot(0, qApp, [destination] {
        auto *const dialog = qobject_cast<ExportDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog != nullptr);
        SetDestination(*dialog, destination);
        Accept(*dialog);
    });
}

[[nodiscard]] bool CreateFile(const QString &path)
{
    return QFile(path).open(QIODevice::WriteOnly);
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

    static void TestTheExportDialogChecksTheDestination()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        ExportDialog dialog(TestPrompts(), 2, 0, QStringLiteral("log"), folder.path(), /*isLiveTail=*/false);
        const auto tryPath = [&dialog](const QString &path) {
            SetDestination(dialog, path);
            Accept(dialog);
            return dialog.result() == QDialog::Accepted;
        };
        QVERIFY(!tryPath(QString()));
        QVERIFY(!tryPath(folder.path() + QStringLiteral("/missing/out.csv")));
        QVERIFY(QDir(folder.path()).mkdir(QStringLiteral("folder.csv")));
        QVERIFY(!tryPath(folder.filePath(QStringLiteral("folder.csv"))));
        QCOMPARE(TestPrompts().Messages().size(), 3);
        QVERIFY(TestPrompts().Messages().at(1).text.contains(QStringLiteral("does not exist")));

        const QString existing = folder.filePath(QStringLiteral("old.csv"));
        QVERIFY(CreateFile(existing));
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QVERIFY(!tryPath(existing));
        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        QVERIFY(tryPath(existing));
        QCOMPARE(TestPrompts().Questions().size(), 2);
        QVERIFY(TestPrompts().Questions().first().text.contains(QStringLiteral("old.csv")));
    }

    static void TestTheBundleDialogChecksTheDestination()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        SessionBundleDialog dialog(TestPrompts(), 2, QStringLiteral("log"), folder.path(), /*isLiveTail=*/false);
        SetDestination(dialog, QString());
        Accept(dialog);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QVERIFY(dialog.result() != QDialog::Accepted);

        // The question names the file with the extension that the dialog adds.
        QVERIFY(CreateFile(folder.filePath(QStringLiteral("old.slvbundle"))));
        SetDestination(dialog, folder.filePath(QStringLiteral("old")));
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        Accept(dialog);
        QVERIFY(dialog.result() != QDialog::Accepted);
        QVERIFY(TestPrompts().Questions().first().text.contains(QStringLiteral("old.slvbundle")));
        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        Accept(dialog);
        QCOMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
    }

    /** The dialogs ask about an existing file when they are accepted, so the file choice must not ask as well. */
    static void TestBrowsingFillsInTheDestinationAndAsksNothing()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const QString chosen = folder.filePath(QStringLiteral("chosen"));
        const auto browse = [&chosen](QDialog &dialog) {
            TestPrompts().ChooseNext({chosen});
            for (auto *button : dialog.findChildren<QPushButton *>())
            {
                if (button->text().contains(QStringLiteral("Browse")))
                {
                    button->click();
                }
            }
            return dialog.findChild<QLineEdit *>(QString(), Qt::FindDirectChildrenOnly)->text();
        };
        ExportDialog rows(TestPrompts(), 2, 0, QStringLiteral("log"), folder.path(), /*isLiveTail=*/false);
        QCOMPARE(browse(rows), QDir::toNativeSeparators(chosen));
        SessionBundleDialog bundle(TestPrompts(), 2, QStringLiteral("log"), folder.path(), /*isLiveTail=*/false);
        QCOMPARE(browse(bundle), chosen + QStringLiteral(".slvbundle"));
        QCOMPARE(TestPrompts().FileChoices().size(), 2);
        QVERIFY(!TestPrompts().FileChoices().first().confirmOverwrite);
        QVERIFY(!TestPrompts().FileChoices().last().confirmOverwrite);
        QVERIFY(TestPrompts().Questions().isEmpty());
    }
};

QTEST_MAIN(ExportActionsTest)

#include "export_actions_test.moc"
