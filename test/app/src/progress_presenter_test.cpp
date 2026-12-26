/** Tests for how a window shows the progress of its tabs. They need the view of a tab, but no main window. */

#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "support/readable_amount.hpp"
#include "views/log_session_view.hpp"
#include "window/progress_presenter.hpp"

#include <loglib/output/exports/row_exporter.hpp>

#include <QFile>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QSemaphore>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace
{

constexpr int TIMEOUT_MS = 60000;

/** Keeps workers from starting, so that an operation lasts as long as a test needs it. */
class PausedWorkers
{
public:
    PausedWorkers()
        : mThreads(QThreadPool::globalInstance()->maxThreadCount())
    {
        // The pool always starts at least one thread, so that one has to be busy.
        QThreadPool::globalInstance()->setMaxThreadCount(1);
        QThreadPool::globalInstance()->start([resumed = mResumed] { resumed->acquire(); });
    }

    ~PausedWorkers()
    {
        Resume();
    }

    PausedWorkers(const PausedWorkers &) = delete;
    PausedWorkers &operator=(const PausedWorkers &) = delete;
    PausedWorkers(PausedWorkers &&) = delete;
    PausedWorkers &operator=(PausedWorkers &&) = delete;

    void Resume() const
    {
        QThreadPool::globalInstance()->setMaxThreadCount(mThreads);
        mResumed->release();
    }

private:
    int mThreads;
    // Shared, because the busy thread may still use it when this object is gone.
    std::shared_ptr<QSemaphore> mResumed = std::make_shared<QSemaphore>();
};

/** One tab without a window. */
struct Tab
{
    LogSession session;
    LogSessionView view{&session};
};

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ProgressPresenterTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] QProgressDialog *Dialog() const
    {
        return mWindow->findChild<QProgressDialog *>();
    }

    [[nodiscard]] bool IsDialogShown() const
    {
        return Dialog() != nullptr && Dialog()->isVisible();
    }

    std::optional<QTemporaryDir> mDir;
    QString mLog;
    // The tabs come before the window, because the display must be gone before they are.
    std::optional<Tab> mFirst;
    std::optional<Tab> mSecond;
    std::optional<QWidget> mWindow;
    ProgressPresenter *mPresenter = nullptr;

private slots:
    static void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("slv-progress-presenter-test"));
    }

    void init()
    {
        mDir.emplace();
        QVERIFY(mDir->isValid());
        QFile file(mDir->filePath(QStringLiteral("a.jsonl")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("{\"n\":1}\n{\"n\":2}\n") > 0);
        mLog = file.fileName();

        mFirst.emplace();
        mSecond.emplace();
        mWindow.emplace();
        mPresenter = new ProgressPresenter(&*mWindow);
        mPresenter->AddSession(&mFirst->session, &mFirst->view);
        mPresenter->AddSession(&mSecond->session, &mSecond->view);
        mPresenter->SetActiveSession(&mFirst->session);
    }

    void cleanup()
    {
        mWindow.reset();
        mSecond.reset();
        mFirst.reset();
        mDir.reset();
    }

    void TestTheDialogIsAboutTheSelectedTab()
    {
        const PausedWorkers paused;
        mFirst->session.Loader()->OpenFiles({mLog});
        // Most operations end sooner than the dialog appears.
        QVERIFY(!IsDialogShown());
        QTRY_VERIFY_WITH_TIMEOUT(IsDialogShown(), TIMEOUT_MS);
        QCOMPARE(Dialog()->windowTitle(), QStringLiteral("Opening"));
        QVERIFY(Dialog()->labelText().contains(QStringLiteral("a.jsonl")));

        mPresenter->SetActiveSession(&mSecond->session);
        QVERIFY(!IsDialogShown());
        mPresenter->SetActiveSession(&mFirst->session);
        QVERIFY(IsDialogShown());

        paused.Resume();
        QTRY_COMPARE_WITH_TIMEOUT(mFirst->session.Model()->rowCount(), 2, TIMEOUT_MS);
        QVERIFY(!IsDialogShown());
    }

    void TestCancelInTheDialogStopsTheOperation()
    {
        {
            const PausedWorkers paused;
            mFirst->session.Loader()->OpenFiles({mLog});
            QTRY_VERIFY_WITH_TIMEOUT(IsDialogShown(), TIMEOUT_MS);
            auto *button = Dialog()->findChild<QPushButton *>();
            QVERIFY(button != nullptr);
            button->click();
            // The worker still has to notice it, but the user is done with the dialog.
            QVERIFY(mFirst->session.Loader()->IsOpeningFile());
            mPresenter->SetActiveSession(&mFirst->session);
            QVERIFY(!IsDialogShown());
        }
        QTRY_VERIFY_WITH_TIMEOUT(!mFirst->session.Loader()->IsOpeningFile(), TIMEOUT_MS);
        QCOMPARE(mFirst->session.Model()->rowCount(), 0);

        const PausedWorkers paused;
        mFirst->session.Loader()->OpenFiles({mLog});
        QTRY_VERIFY_WITH_TIMEOUT(IsDialogShown(), TIMEOUT_MS);
    }

    /** The name of a downloaded file often has an encoded slash. */
    void TestAPercentSignInAFileNameIsShown()
    {
        mFirst->session.Loader()->OpenFiles({mLog});
        QTRY_VERIFY_WITH_TIMEOUT(!mFirst->session.Loader()->IsOpeningFile(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!mFirst->session.IsSessionActive(), TIMEOUT_MS);

        const PausedWorkers paused;
        loglib::ExportRequest request;
        request.format = loglib::ExportFormat::JsonLines;
        request.rows = {0, 1};
        mFirst->session.Exporter()->ExportRows(
            std::move(request), mDir->filePath(QStringLiteral("a%2Fb.jsonl")), QStringLiteral("JSON Lines")
        );
        QTRY_VERIFY_WITH_TIMEOUT(IsDialogShown(), TIMEOUT_MS);
        QCOMPARE(Dialog()->labelText(), QStringLiteral("Exporting a%2Fb.jsonl\n0 of 2 rows"));
    }

    void TestTheStripStaysWhenTheDialogIsTurnedOff()
    {
        const PausedWorkers paused;
        mFirst->session.Loader()->OpenFiles({mLog});
        QTRY_VERIFY_WITH_TIMEOUT(IsDialogShown(), TIMEOUT_MS);
        mPresenter->SetDialogEnabled(false);
        QVERIFY(!IsDialogShown());
        const auto *bar = mFirst->view.findChild<QProgressBar *>();
        QVERIFY(bar != nullptr);
        QVERIFY(bar->isVisibleTo(&mFirst->view));
    }

    void TestARemovedSessionIsNotShown()
    {
        const PausedWorkers paused;
        mFirst->session.Loader()->OpenFiles({mLog});
        QTRY_VERIFY_WITH_TIMEOUT(IsDialogShown(), TIMEOUT_MS);
        mPresenter->RemoveSession(&mFirst->session);
        QVERIFY(!IsDialogShown());

        // Its operation goes on.
        paused.Resume();
        QTRY_COMPARE_WITH_TIMEOUT(mFirst->session.Model()->rowCount(), 2, TIMEOUT_MS);
    }

    static void TestAmountsAreReadable()
    {
        using namespace std::chrono_literals;
        constexpr std::int64_t KIB = 1024;
        QCOMPARE(logapp::ReadableBytes(0), QStringLiteral("0 B"));
        QCOMPARE(logapp::ReadableBytes(KIB - 1), QStringLiteral("1023 B"));
        QCOMPARE(logapp::ReadableBytes(KIB * 3 / 2), QStringLiteral("1.5 KiB"));
        QCOMPARE(logapp::ReadableBytes(KIB * KIB * KIB), QStringLiteral("1.0 GiB"));
        // There is no larger unit than this one.
        QCOMPARE(logapp::ReadableBytes(2 * KIB * KIB * KIB * KIB * KIB), QStringLiteral("2048.0 TiB"));

        QCOMPARE(logapp::ReadableDuration(999ms), QStringLiteral("999 ms"));
        QCOMPARE(logapp::ReadableDuration(1500ms), QStringLiteral("1.5 s"));
        QCOMPARE(logapp::ReadableDuration(125s), QStringLiteral("2m 5s"));
    }
};

QTEST_MAIN(ProgressPresenterTest)
#include "progress_presenter_test.moc"
