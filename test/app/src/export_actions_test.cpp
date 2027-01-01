/** Tests for what the export commands check and ask before an export starts. */

#include "commands/export_actions.hpp"
#include "dialogs/export_dialog.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "filter_conditions.hpp"
#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"

#include <loglib/core/stream_line_source.hpp>

#include <QApplication>
#include <QByteArray>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QTimer>
#include <QWidget>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>

using namespace logapp;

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

/** Rows with a number that counts up. */
QByteArray NumberedLines(int first, int count)
{
    QByteArray lines;
    for (int n = first; n < first + count; ++n)
    {
        lines += "{\"n\":" + QByteArray::number(n) + "}\n";
    }
    return lines;
}

/** The default format writes one line for each row, and no line break after the last one. */
[[nodiscard]] int CountLines(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? static_cast<int>(file.readAll().trimmed().count('\n')) + 1 : -1;
}

/** Lets no worker start while it exists, so that an export runs for as long as a test needs. */
class HeldThreadPool
{
public:
    HeldThreadPool()
    {
        QThreadPool::globalInstance()->setMaxThreadCount(0);
    }

    ~HeldThreadPool()
    {
        QThreadPool::globalInstance()->setMaxThreadCount(mThreads);
    }

    HeldThreadPool(const HeldThreadPool &) = delete;
    HeldThreadPool &operator=(const HeldThreadPool &) = delete;
    HeldThreadPool(HeldThreadPool &&) = delete;
    HeldThreadPool &operator=(HeldThreadPool &&) = delete;

private:
    int mThreads = QThreadPool::globalInstance()->maxThreadCount();
};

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

    /** Follows a file and waits for all of its rows. */
    [[nodiscard]] bool FollowAll(const QByteArray &lines, const QString &name = QStringLiteral("tail.jsonl"))
    {
        const auto count = static_cast<int>(lines.count('\n'));
        return mTab->Follow(lines, name) &&
               QTest::qWaitFor([this, count] { return mTab->Model()->rowCount() >= count; }, TestTab::TIMEOUT_MS);
    }

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        TestPrompts().Clear();
        TestSettings().SetRetentionLines(loglib::DEFAULT_RETENTION_LINES);
        mTab.emplace();
        mWindow.emplace();
        mActions = new ExportActions(TestPrompts(), TestRemembered(), &*mWindow);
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

    void TestExportDuringALiveTailWritesTheRowsShownAtThePause()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        TestSettings().SetRetentionLines(loglib::MAX_RETENTION_LINES);
        QVERIFY(FollowAll(NumberedLines(0, 100)));
        const LogModel *const model = mTab->Model();

        // Writes all the time, as a busy program does.
        std::atomic<int> written = 100;
        std::atomic<bool> stop = false;
        std::thread producer([&written, &stop, path = mTab->PathOf(QStringLiteral("tail.jsonl"))] {
            constexpr int LINES_PER_WRITE = 20;
            QFile file(path);
            const bool isOpen = file.open(QIODevice::Append);
            while (isOpen && !stop)
            {
                file.write(NumberedLines(written, LINES_PER_WRITE));
                file.flush();
                written += LINES_PER_WRITE;
                // Paces the writer.
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });

        const auto endProducer = [&stop, &producer] {
            stop = true;
            if (producer.joinable())
            {
                producer.join();
            }
        };
        const auto guard = qScopeGuard(endProducer);

        for (int round = 0; round < 5; ++round)
        {
            const int before = model->rowCount();
            QTRY_VERIFY_WITH_TIMEOUT(model->rowCount() > before, TestTab::TIMEOUT_MS);
            const bool isBundle = round % 2 == 1;
            const QString path =
                folder.filePath(QStringLiteral("%1.%2").arg(round).arg(isBundle ? "slvbundle" : "csv"));
            int counted = 0;
            QTimer::singleShot(0, qApp, [&counted, model, path] {
                const auto *const dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog != nullptr);
                counted = model->rowCount();
                // The dialog stays open for a while, and the rows that it counted stay the same.
                QTest::qWait(50);
                QCOMPARE(model->rowCount(), counted);
                SetDestination(*dialog, path);
                Accept(*dialog);
            });
            isBundle ? mActions->ExportBundle() : mActions->ExportRows();
            QVERIFY(counted > 0);
            QVERIFY(mTab->session.Exporter()->IsRunning());
            QCOMPARE(model->rowCount(), counted);
            QTRY_VERIFY_WITH_TIMEOUT(!mTab->session.Exporter()->IsRunning(), TestTab::TIMEOUT_MS);
            QVERIFY(QFile::exists(path));
            if (isBundle)
            {
                TestTab opened;
                opened.session.Loader()->OpenFiles({path});
                QTRY_COMPARE_WITH_TIMEOUT(opened.Model()->rowCount(), counted, TestTab::TIMEOUT_MS);
            }
            else
            {
                QCOMPARE(CountLines(path), counted);
            }
        }

        endProducer();
        // No row is lost, none is there twice, and the order is right.
        QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), written.load(), TestTab::TIMEOUT_MS);
        const int column = FindColumnByKeys(*mTab->session.Model(), {"n"});
        for (int row = 0; row < model->rowCount(); ++row)
        {
            QCOMPARE(model->index(row, column).data().toString().toInt(), row);
        }
        QVERIFY(TestPrompts().Messages().isEmpty());
        QVERIFY(TestPrompts().Questions().isEmpty());
    }

    void TestExportResumesTheStreamItPaused()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QVERIFY(FollowAll(LINES));
        const QtStreamingLogSink *const sink = mTab->Model()->Sink();
        int rows = 2;
        const auto goesOn = [&] {
            ++rows;
            return !sink->IsPaused() && mTab->Append(QStringLiteral("tail.jsonl"), "{\"n\":2}\n") &&
                   QTest::qWaitFor([&] { return mTab->Model()->rowCount() == rows; }, TestTab::TIMEOUT_MS);
        };

        int shown = 0;
        CancelDialog<ExportDialog>(shown);
        mActions->ExportRows();
        QVERIFY(goesOn());
        CancelDialog<SessionBundleDialog>(shown);
        mActions->ExportBundle();
        QVERIFY(goesOn());
        QCOMPARE(shown, 2);

        SessionExporter *const exporter = mTab->session.Exporter();
        std::optional<ExportResult> result;
        connect(exporter, &SessionExporter::finished, this, [&result](const ExportResult &ended) { result = ended; });
        const auto exportTo = [&](const QString &path, bool stop) {
            result.reset();
            const HeldThreadPool pool;
            AcceptExport(path);
            mActions->ExportRows();
            QVERIFY(exporter->IsRunning());
            QVERIFY(sink->IsPaused());
            QVERIFY(!sink->IsPausedByUser());
            if (stop)
            {
                exporter->RequestStop();
            }
        };
        exportTo(folder.filePath(QStringLiteral("a.csv")), false);
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), TestTab::TIMEOUT_MS);
        QVERIFY(result->error.isEmpty());
        QVERIFY(goesOn());

        exportTo(folder.filePath(QStringLiteral("b.csv")), true);
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), TestTab::TIMEOUT_MS);
        QVERIFY(result->cancelled);
        QVERIFY(goesOn());

        // The folder disappears after the dialog has checked it.
        QVERIFY(QDir(folder.path()).mkdir(QStringLiteral("gone")));
        {
            const HeldThreadPool pool;
            AcceptExport(folder.filePath(QStringLiteral("gone/c.csv")));
            result.reset();
            mActions->ExportRows();
            QVERIFY(QDir(folder.path()).rmdir(QStringLiteral("gone")));
        }
        QTRY_VERIFY_WITH_TIMEOUT(result.has_value(), TestTab::TIMEOUT_MS);
        QVERIFY(!result->error.isEmpty());
        QVERIFY(goesOn());
    }

    void TestExportLeavesAPausedStreamPaused()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QVERIFY(FollowAll(LINES));
        mTab->session.SetPaused(true);
        const QtStreamingLogSink *const sink = mTab->Model()->Sink();
        QVERIFY(mTab->Append(QStringLiteral("tail.jsonl"), "{\"n\":2}\n"));
        QTRY_COMPARE_WITH_TIMEOUT(sink->PausedLineCount(), std::size_t{1}, TestTab::TIMEOUT_MS);

        const QString path = folder.filePath(QStringLiteral("a.csv"));
        AcceptExport(path);
        mActions->ExportRows();
        QTRY_VERIFY_WITH_TIMEOUT(!mTab->session.Exporter()->IsRunning(), TestTab::TIMEOUT_MS);
        QCOMPARE(CountLines(path), 2);
        QVERIFY(sink->IsPausedByUser());
        QCOMPARE(sink->PausedLineCount(), std::size_t{1});
        QCOMPARE(mTab->Model()->rowCount(), 2);

        mTab->session.SetPaused(false);
        QCOMPARE(mTab->Model()->rowCount(), 3);
    }

    void TestClosingATabDuringItsExportIsSafe()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QVERIFY(FollowAll(LINES));
        const QString path = folder.filePath(QStringLiteral("a.csv"));
        {
            const HeldThreadPool pool;
            AcceptExport(path);
            mActions->ExportRows();
            QVERIFY(mTab->session.Exporter()->IsRunning());
            // Rows wait when the tab goes away.
            QVERIFY(mTab->Append(QStringLiteral("tail.jsonl"), "{\"n\":2}\n"));
            QTRY_COMPARE_WITH_TIMEOUT(mTab->Model()->Sink()->PausedLineCount(), std::size_t{1}, TestTab::TIMEOUT_MS);
            mTab.reset();
        }
        QVERIFY(!QFile::exists(path));

        // The tab can also close while the dialog is open.
        for (const bool isBundle : {false, true})
        {
            mTab.emplace();
            QVERIFY(FollowAll(LINES));
            mActions->Bind(&mTab->session, &mTab->view);
            QTimer::singleShot(0, qApp, [this, path] {
                const auto *const dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog != nullptr);
                mTab.reset();
                SetDestination(*dialog, path);
                Accept(*dialog);
            });
            isBundle ? mActions->ExportBundle() : mActions->ExportRows();
            QVERIFY(!mTab.has_value());
        }
        QVERIFY(!QFile::exists(path));
    }

    void TestStoppingTheStreamEndsAnExport()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QVERIFY(FollowAll(LINES));
        const QString path = folder.filePath(QStringLiteral("a.csv"));
        {
            const HeldThreadPool pool;
            AcceptExport(path);
            mActions->ExportRows();
            QVERIFY(mTab->Append(QStringLiteral("tail.jsonl"), "{\"n\":2}\n"));
            QTRY_COMPARE_WITH_TIMEOUT(mTab->Model()->Sink()->PausedLineCount(), std::size_t{1}, TestTab::TIMEOUT_MS);
            mTab->session.StopStreaming();
            QVERIFY(!mTab->session.Exporter()->IsRunning());
        }
        QCOMPARE(mTab->Model()->rowCount(), 3);
        QVERIFY(!QFile::exists(path));

        // A stream that stops while the dialog is open has other rows than the dialog has counted.
        QVERIFY(FollowAll(LINES, QStringLiteral("other.jsonl")));
        QTimer::singleShot(0, qApp, [this, path] {
            const auto *const dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog != nullptr);
            mTab->session.StopStreaming();
            SetDestination(*dialog, path);
            Accept(*dialog);
        });
        mActions->ExportRows();
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QVERIFY(TestPrompts().Messages().first().text.contains(QStringLiteral("rows changed")));
        QVERIFY(!mTab->session.Exporter()->IsRunning());
    }

    void TestABundleIsRefusedIfTheStreamStopsWhileTheDialogIsOpen()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QVERIFY(FollowAll(LINES));
        const QString path = folder.filePath(QStringLiteral("a.slvbundle"));
        QTimer::singleShot(0, qApp, [this, path] {
            const auto *const dialog = qobject_cast<SessionBundleDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog != nullptr);
            mTab->session.StopStreaming();
            SetDestination(*dialog, path);
            Accept(*dialog);
        });
        mActions->ExportBundle();
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QVERIFY(TestPrompts().Messages().first().text.contains(QStringLiteral("rows changed")));
        QVERIFY(!mTab->session.Exporter()->IsRunning());
        QVERIFY(!QFile::exists(path));
    }

    void TestRowLimitChangeWaitsForTheExport()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        TestSettings().SetRetentionLines(2000);
        QVERIFY(FollowAll(NumberedLines(0, 1500)));
        QTRY_COMPARE_WITH_TIMEOUT(mTab->Model()->rowCount(), 1500, TestTab::TIMEOUT_MS);
        const QString path = folder.filePath(QStringLiteral("a.csv"));
        {
            const HeldThreadPool pool;
            AcceptExport(path);
            mActions->ExportRows();
            TestSettings().SetRetentionLines(1000);
            QCOMPARE(mTab->Model()->rowCount(), 1500);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!mTab->session.Exporter()->IsRunning(), TestTab::TIMEOUT_MS);
        QCOMPARE(CountLines(path), 1500);
        QCOMPARE(mTab->Model()->rowCount(), 1000);
    }

    void TestRowsThatDoNotFitDuringAnExportAreCounted()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        TestSettings().SetRetentionLines(1000);
        QVERIFY(FollowAll(LINES));
        const QSignalSpy messages(&mTab->session, &LogSession::statusMessage);
        {
            const HeldThreadPool pool;
            AcceptExport(folder.filePath(QStringLiteral("a.csv")));
            mActions->ExportRows();
            QVERIFY(mTab->Append(QStringLiteral("tail.jsonl"), NumberedLines(2, 1003)));
            QTRY_COMPARE_WITH_TIMEOUT(mTab->Model()->Sink()->PausedDropCount(), std::uint64_t{3}, TestTab::TIMEOUT_MS);
        }
        QTRY_COMPARE_WITH_TIMEOUT(messages.count(), 1, TestTab::TIMEOUT_MS);
        const QString message = messages.first().first().toString();
        QVERIFY2(message.startsWith(QStringLiteral("3 new lines did not fit")), qPrintable(message));
        QCOMPARE(mTab->Model()->rowCount(), 1000);
    }

    static void TestTheExportDialogChecksTheDestination()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        ExportDialog dialog(
            TestPrompts(), TestRemembered(), 2, 0, QStringLiteral("log"), folder.path(), /*isLiveTail=*/false
        );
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
        SessionBundleDialog dialog(
            TestPrompts(), TestRemembered(), 2, QStringLiteral("log"), folder.path(), /*isLiveTail=*/false
        );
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
        ExportDialog rows(
            TestPrompts(), TestRemembered(), 2, 0, QStringLiteral("log"), folder.path(), /*isLiveTail=*/false
        );
        QCOMPARE(browse(rows), QDir::toNativeSeparators(chosen));
        SessionBundleDialog bundle(
            TestPrompts(), TestRemembered(), 2, QStringLiteral("log"), folder.path(), /*isLiveTail=*/false
        );
        QCOMPARE(browse(bundle), chosen + QStringLiteral(".slvbundle"));
        QCOMPARE(TestPrompts().FileChoices().size(), 2);
        QVERIFY(!TestPrompts().FileChoices().first().confirmOverwrite);
        QVERIFY(!TestPrompts().FileChoices().last().confirmOverwrite);
        QVERIFY(TestPrompts().Questions().isEmpty());
    }
};

QTEST_MAIN(ExportActionsTest)

#include "export_actions_test.moc"
