/** Tests for the page that a tab shows while nothing is open in it. */

#include "apptest_support.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_history_manager.hpp"
#include "session/session_loader.hpp"
#include "test_appearance.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/start_page.hpp"
#include "window/session_tabs.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <memory>
#include <optional>

using namespace apptest_support;

namespace
{

constexpr int TIMEOUT_MS = 60000;

constexpr auto LINES = R"({"level":"info","msg":"one"}
{"level":"error","msg":"two"}
)";

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class StartPageTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] StartPage *Page() const
    {
        return mWindow->activeSessionView()->findChild<StartPage *>();
    }

    [[nodiscard]] QAbstractButton *Button(const char *name) const
    {
        return Page()->findChild<QAbstractButton *>(QString::fromLatin1(name));
    }

    [[nodiscard]] QWidget *Section(const char *name) const
    {
        return Page()->findChild<QWidget *>(QString::fromLatin1(name));
    }

    /** Writes a log and returns its path. */
    [[nodiscard]] QString WriteLog(const QString &name = QStringLiteral("a.jsonl")) const
    {
        QFile file(mDir->filePath(name));
        const bool written = file.open(QIODevice::WriteOnly) && file.write(LINES) > 0;
        return written ? file.fileName() : QString();
    }

    /** Puts a session with one file into the history. */
    [[nodiscard]] QString Remember(const QString &path) const
    {
        loglib::LogConfiguration configuration;
        configuration.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::File,
            .locators = {{.path = path.toStdString(), .key = path.toStdString()}},
        };
        return mHistory->WriteSnapshot(configuration);
    }

    [[nodiscard]] bool WaitForRows() const
    {
        const LogSession *const session = mWindow->activeSession();
        return QTest::qWaitFor(
            [session] { return session->Model()->rowCount() == 2 && !session->IsSessionActive(); }, TIMEOUT_MS
        );
    }

    /** Checks that every visible part of the page is inside it, and that no part covers another one. */
    void CheckThatNothingIsCut() const
    {
        const StartPage *const page = Page();
        QList<QWidget *> parts;
        for (QWidget *const part : page->findChildren<QWidget *>())
        {
            const bool isLeaf = qobject_cast<QLabel *>(part) != nullptr || qobject_cast<QAbstractButton *>(part);
            if (isLeaf && part->isVisible())
            {
                parts.append(part);
            }
        }
        QVERIFY(!parts.isEmpty());
        const auto areaOf = [page](const QWidget *part) {
            return QRect(part->mapTo(page, QPoint(0, 0)), part->size());
        };
        for (const QWidget *const part : parts)
        {
            const QString name =
                QStringLiteral("%1 at %2x%3").arg(part->objectName()).arg(page->width()).arg(page->height());
            QVERIFY2(page->rect().contains(areaOf(part)), qPrintable(name));
            QVERIFY2(part->height() >= part->minimumSizeHint().height(), qPrintable(name));
            const QString widths =
                QStringLiteral(" has %1, needs %2").arg(part->width()).arg(part->minimumSizeHint().width());
            QVERIFY2(part->width() >= part->minimumSizeHint().width(), qPrintable(name + widths));
            for (const QWidget *const other : parts)
            {
                QVERIFY2(other == part || !areaOf(part).intersects(areaOf(other)), qPrintable(name));
            }
        }
    }

    std::optional<QTemporaryDir> mDir;
    std::unique_ptr<SessionHistoryManager> mHistory;
    std::optional<TestWindow> mWindow;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        TestPrompts().Clear();
        mDir.emplace();
        QVERIFY(QDir(mDir->path()).mkdir(QStringLiteral("sessions")));
        mHistory = std::make_unique<SessionHistoryManager>(
            TestSettings(),
            QDir(mDir->filePath(QStringLiteral("sessions"))),
            std::make_unique<InMemoryRecentsIndexStorage>()
        );
        mWindow.emplace(nullptr, mHistory.get());
        mWindow->resize(1000, 700);
        mWindow->show();
        mWindow->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&*mWindow));
    }

    void cleanup()
    {
        mWindow.reset();
        mHistory.reset();
        mDir.reset();
    }

    void TestTheButtonsRunTheActions()
    {
        QVERIFY(Page()->isVisible());
        QVERIFY(Section("startPageShortcuts")->isVisible());
        QVERIFY(!Section("startPageRecentSessions")->isVisible());
        QCOMPARE(Button("actionOpenButton")->text(), QStringLiteral("Open\u2026"));

        TestPrompts().ChooseNext({WriteLog()});
        QTest::mouseClick(Button("actionOpenButton"), Qt::LeftButton);
        QVERIFY(WaitForRows());
        QVERIFY(!Page()->isVisible());

        mWindow->Action("actionOpenNetworkStream")->setEnabled(false);
        QVERIFY(!Button("actionOpenNetworkStreamButton")->isEnabled());
    }

    void TestTheFocusIsNeverBehindThePage()
    {
        QVERIFY(Page()->isAncestorOf(QApplication::focusWidget()));
        QVERIFY(!Remember(WriteLog()).isEmpty());
        // Tab leads through the whole page.
        Button("actionOpenButton")->setFocus();
        for (const char *const name : {
                 "actionOpenLogStreamButton",
                 "actionOpenNetworkStreamButton",
                 "startPageSession0",
                 "startPageAllSessions",
             })
        {
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
            QCOMPARE(QApplication::focusWidget(), Button(name));
        }

        mWindow->activeSession()->Loader()->OpenFiles({mDir->filePath(QStringLiteral("a.jsonl"))});
        QVERIFY(WaitForRows());
        QVERIFY(mWindow->activeSessionView()->TableView()->hasFocus());

        mWindow->Trigger("actionNewTab");
        QVERIFY(Page()->isVisible());
        QVERIFY(Page()->isAncestorOf(QApplication::focusWidget()));
        mWindow->Trigger("actionPreviousTab");
        QVERIFY(mWindow->activeSessionView()->TableView()->hasFocus());
        mWindow->Trigger("actionNewSession");
        QVERIFY(Page()->isVisible());
        QVERIFY(Page()->isAncestorOf(QApplication::focusWidget()));
    }

    /** The user can also be typing somewhere else when a log ends or arrives. */
    void TestThePageDoesNotTakeTheFocusFromOthers()
    {
        mWindow->Trigger("actionFind");
        QWidget *const field = QApplication::focusWidget();
        QVERIFY(!Page()->isAncestorOf(field));
        mWindow->activeSession()->Loader()->OpenFiles({WriteLog()});
        QVERIFY(WaitForRows());
        QCOMPARE(QApplication::focusWidget(), field);
        mWindow->activeSession()->Clear();
        QVERIFY(Page()->isVisible());
        QCOMPARE(QApplication::focusWidget(), field);
    }

    void TestStartPageOpensARecentSession_data()
    {
        QTest::addColumn<bool>("withKeyboard");
        QTest::newRow("click") << false;
        QTest::newRow("enter key") << true;
    }

    void TestStartPageOpensARecentSession()
    {
        QFETCH(const bool, withKeyboard);
        QVERIFY(!Remember(WriteLog()).isEmpty());
        // The page follows the history while it is visible.
        QAbstractButton *const session = Button("startPageSession0");
        QVERIFY(session->isVisible());
        QCOMPARE(session->text(), QStringLiteral("a.jsonl"));
        QVERIFY(!Button("startPageSession1")->isVisible());
        QCOMPARE(
            qobject_cast<QPushButton *>(Button("startPageAllSessions"))->menu(),
            mWindow->findChild<QMenu *>(QStringLiteral("menuRecentSessions"))
        );
        if (withKeyboard)
        {
            session->setFocus();
            QTest::keyClick(session, Qt::Key_Return);
        }
        else
        {
            QTest::mouseClick(session, Qt::LeftButton);
        }
        QVERIFY(WaitForRows());
        QCOMPARE(mWindow->Tabs()->count(), 1);
        QVERIFY(!Page()->isVisible());
    }

    void TestStartPageMarksAMissingFile()
    {
        const QString path = WriteLog();
        QVERIFY(!Remember(path).isEmpty());
        const QAbstractButton *const session = Button("startPageSession0");
        QVERIFY(!session->accessibleDescription().contains(QStringLiteral("File not found")));
        QVERIFY(QFile::remove(path));
        // The page looks again whenever it appears.
        mWindow->Trigger("actionNewTab");
        mWindow->Trigger("actionPreviousTab");
        QVERIFY(session->accessibleDescription().contains(QStringLiteral("File not found")));
        QVERIFY(session->toolTip().contains(path));
    }

    void TestStartPageFitsASmallWindow_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<bool>("withPanel");
        QTest::newRow("small") << QSize(600, 400) << false;
        QTest::newRow("small with a panel") << QSize(600, 400) << true;
        QTest::newRow("low") << QSize(1200, 300) << false;
        QTest::newRow("narrow") << QSize(400, 700) << false;
        QTest::newRow("large") << QSize(1400, 1000) << true;
    }

    void TestStartPageFitsASmallWindow()
    {
        QFETCH(const QSize, size);
        QFETCH(const bool, withPanel);
        for (int number = 0; number < 7; ++number)
        {
            const QString name = QString(number * 20, QLatin1Char('x')) + QString::number(number);
            QVERIFY(!Remember(WriteLog(name + QStringLiteral(".jsonl"))).isEmpty());
        }
        if (withPanel)
        {
            mWindow->Trigger("actionToggleAnchors");
        }
        mWindow->resize(size);
        QTest::qWait(0);
        QVERIFY(Page()->isVisible());
        QVERIFY(Button("actionOpenButton")->isVisible());
        CheckThatNothingIsCut();
        if (size.width() > 1000 && size.height() > 900)
        {
            QVERIFY(Section("startPageShortcuts")->isVisible());
            QVERIFY(Button("startPageSession4")->isVisible());
        }

        // A larger font needs more space.
        QFont font = Page()->font();
        font.setPointSizeF(font.pointSizeF() * 1.5);
        Page()->setFont(font);
        QTest::qWait(0);
        CheckThatNothingIsCut();
    }

    void TestDropOnTheStartPageOpensTheFile()
    {
        QMimeData data;
        data.setUrls({QUrl::fromLocalFile(WriteLog())});
        QWidget *const target = Section("startPageHint");
        QVERIFY(target->isVisible());
        const QPoint middle = target->rect().center();
        // Qt looks for the widget that takes the files from here on upwards.
        QDragEnterEvent enter(middle, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(target, &enter);
        QVERIFY(enter.isAccepted());
        QDropEvent drop(middle, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(target, &drop);
        QVERIFY(WaitForRows());
        QVERIFY(!Page()->isVisible());
    }

    /** A file whose format nothing fits is explained in the tab, not counted as a bad line. */
    void TestAnUnknownFormatIsExplained()
    {
        const QString path = mDir->filePath(QStringLiteral("notes.bin"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("just some words\n") > 0);
        file.close();
        LogSession *const session = mWindow->activeSession();
        session->Loader()->OpenFiles({path});
        QTRY_VERIFY_WITH_TIMEOUT(!session->OpenFailures().empty(), TIMEOUT_MS);

        const auto *const strip =
            mWindow->activeSessionView()->findChild<QWidget *>(QStringLiteral("openFailureStrip"));
        QVERIFY(strip != nullptr && !strip->isHidden());
        const auto *const label = strip->findChild<QLabel *>(QStringLiteral("openFailureLabel"));
        QVERIFY(label->text().contains(QStringLiteral("notes.bin")));
        QVERIFY(label->text().contains(QStringLiteral("format was not recognized")));
        QVERIFY(!strip->findChild<QAbstractButton *>(QStringLiteral("openFailureTemplatesButton"))->isHidden());
        QVERIFY(strip->findChild<QAbstractButton *>(QStringLiteral("openFailureAddressButton"))->isHidden());
        QVERIFY(mWindow->findChild<QAbstractButton *>(QStringLiteral("parseErrorsStatusButton"))->isHidden());
        QCOMPARE(mWindow->Tabs()->tabText(0), QStringLiteral("Untitled"));
    }

    void TestTheStartPageStaysAfterAFailure()
    {
        LogSession *const session = mWindow->activeSession();
        session->Loader()->OpenFiles(
            {mDir->filePath(QStringLiteral("missing.log")), mDir->filePath(QStringLiteral("gone.log"))}
        );
        QTRY_COMPARE_WITH_TIMEOUT(session->OpenFailures().size(), std::size_t{2}, TIMEOUT_MS);
        QCOMPARE(mWindow->Tabs()->tabText(0), QStringLiteral("Untitled"));
        QVERIFY(mWindow->activeSessionView()->TableView()->ShowsStartPage());
        QVERIFY(Page()->isVisible());

        // The logs that did open are not a failed tab either.
        const QString log = WriteLog(QStringLiteral("good.jsonl"));
        session->Loader()->OpenFiles({mDir->filePath(QStringLiteral("missing.log")), log});
        QTRY_VERIFY_WITH_TIMEOUT(session->Model()->rowCount() > 0 && !session->IsSessionActive(), TIMEOUT_MS);
        QCOMPARE(session->OpenFailures().size(), std::size_t{1});
        QCOMPARE(mWindow->Tabs()->tabText(0), QStringLiteral("good.jsonl"));
    }

    void TestAFileThatCannotBeReadSaysWhy_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("reason");
        QTest::newRow("missing") << "missing.log" << "the file does not exist";
        QTest::newRow("folder") << "folder.log" << "it is a folder";
        QTest::newRow("no permission") << "locked.log" << "you do not have permission";
    }

    void TestAFileThatCannotBeReadSaysWhy()
    {
        QFETCH(const QString, name);
        QFETCH(const QString, reason);
        const QString path = mDir->filePath(name);
        if (name == QStringLiteral("folder.log"))
        {
            QVERIFY(QDir().mkdir(path));
        }
        else if (name == QStringLiteral("locked.log"))
        {
            QVERIFY(!WriteLog(name).isEmpty());
            // Windows cannot take the read permission away this way.
            if (!QFile::setPermissions(path, QFileDevice::Permissions()) || QFile(path).open(QIODevice::ReadOnly))
            {
                QSKIP("This system reads a file without the permission.");
            }
        }
        LogSession *const session = mWindow->activeSession();
        session->Loader()->OpenFiles({path});
        QTRY_VERIFY_WITH_TIMEOUT(!session->OpenFailures().empty(), TIMEOUT_MS);

        const auto *const label = mWindow->activeSessionView()->findChild<QLabel *>(QStringLiteral("openFailureLabel"));
        QVERIFY(label != nullptr);
        QVERIFY2(label->text().contains(name) && label->text().contains(reason), qPrintable(label->text()));
    }

    void TestTheShortcutsAreThoseOfTheActions()
    {
        const auto shows = [this](const QString &text) {
            const QList<QLabel *> labels = Section("startPageShortcuts")->findChildren<QLabel *>();
            return std::ranges::contains(labels, text, &QLabel::text);
        };
        QVERIFY(shows(QStringLiteral("Add Filter\u2026")));
        QVERIFY(shows(mWindow->Action("actionAddFilter")->shortcut().toString(QKeySequence::NativeText)));
        const QKeySequence other(QStringLiteral("Ctrl+Alt+F9"));
        mWindow->Action("actionAddFilter")->setShortcut(other);
        QVERIFY(shows(other.toString(QKeySequence::NativeText)));
    }

    void TestThePageFollowsATheme()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        const ScopedAppearance appearance(theme);
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCoreApplication::processEvents();
        const QColor light = Page()->grab().toImage().pixelColor(2, 2);
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCoreApplication::processEvents();
        const QColor dark = Page()->grab().toImage().pixelColor(2, 2);
        QVERIFY2(light.lightness() > 200 && dark.lightness() < 60, qPrintable(light.name() + dark.name()));
        QCOMPARE(dark, Page()->palette().color(QPalette::Base));
    }
};

QTEST_MAIN(StartPageTest)

#include "start_page_test.moc"
