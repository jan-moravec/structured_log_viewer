/** Tests for the areas that a window shows while files are dragged over it. */

#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "tabs/drop_areas.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_appearance.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"
#include "theme/color_math.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QApplication>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QFile>
#include <QFrame>
#include <QLabel>
#include <QLayout>
#include <QMimeData>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <optional>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr auto LINES = "{\"n\":1}\n";

/** The least contrast of usual text to its background that is easy to read. */
constexpr double READABLE_CONTRAST = 4.5;

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class DropAreasTest : public QObject
{
    Q_OBJECT

private:
    std::optional<QWidget> mWindow;
    std::optional<QTemporaryDir> mDir;
    DropAreas *mAreas = nullptr;

    [[nodiscard]] QString Write(const QString &name, const QByteArray &content) const
    {
        QFile file(mDir->filePath(name));
        const bool written = file.open(QIODevice::WriteOnly) && file.write(content) == content.size();
        return written ? file.fileName() : QString();
    }

    [[nodiscard]] QString Log() const
    {
        return Write(QStringLiteral("dropped.jsonl"), LINES);
    }

    void Offer(const QStringList &files, const LogSession &session, QSize size = {900, 500})
    {
        mAreas->Offer(files, session, QRect(QPoint(0, 0), size));
        mAreas->layout()->activate();
    }

    [[nodiscard]] QFrame *Area(const char *name) const
    {
        return mAreas->findChild<QFrame *>(QString::fromLatin1(name));
    }

    /** The titles of the areas that are offered. */
    [[nodiscard]] QStringList Titles() const
    {
        QStringList titles;
        for (const char *const name : {"dropAreaOpen", "dropAreaAdd"})
        {
            if (const QFrame *const area = Area(name); !area->isHidden())
            {
                titles.append(area->findChild<QLabel *>()->text());
            }
        }
        return titles;
    }

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        mDir.emplace();
        mWindow.emplace();
        mWindow->resize(900, 500);
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(&*mWindow));
        mAreas = new DropAreas(&*mWindow);
    }

    void cleanup()
    {
        mWindow.reset();
        mDir.reset();
    }

    void TestAnEmptyTabHasOneArea()
    {
        const TestTab tab;
        Offer({Log()}, tab.session);
        QCOMPARE(Titles(), QStringList{QStringLiteral("Open")});
        QVERIFY(mAreas->isVisible());
    }

    void TestALogCanBeOpenedOrAddedTo()
    {
        TestTab tab;
        QVERIFY(tab.Open(LINES));
        Offer({Log()}, tab.session);
        QCOMPARE(Titles(), (QStringList{QStringLiteral("Open in New Tab"), QStringLiteral("Add to This Log")}));
        QVERIFY(Area("dropAreaOpen")->geometry().right() < Area("dropAreaAdd")->geometry().left());

        // A narrow window shows one above the other.
        mAreas->hide();
        Offer({Log()}, tab.session, {400, 500});
        QTRY_VERIFY(Area("dropAreaOpen")->geometry().bottom() < Area("dropAreaAdd")->geometry().top());
    }

    void TestAStreamCannotBeAddedTo()
    {
        TestTab tab;
        QVERIFY(tab.Follow(LINES));
        Offer({Log()}, tab.session);
        QCOMPARE(Titles(), QStringList{QStringLiteral("Open in New Tab")});
    }

    void TestAConfigurationDecidesItself()
    {
        TestTab tab;
        QVERIFY(tab.Open(LINES));
        loglib::LogConfiguration saved;
        saved.columns.push_back({.header = "number", .keys = {"n"}});
        const QString configuration = mDir->filePath(QStringLiteral("view.json"));
        loglib::SaveConfiguration(saved, configuration.toStdString(), loglib::SaveScope::Columns);
        Offer({configuration}, tab.session);
        QCOMPARE(Titles(), QStringList{QStringLiteral("Load Configuration or Session")});
        mAreas->hide();
        Offer({configuration, Log()}, tab.session);
        QCOMPARE(Titles(), QStringList{QStringLiteral("Open in New Tab")});
    }

    void TestTheAreaUnderThePointerDecides_data()
    {
        QTest::addColumn<QString>("area");
        QTest::addColumn<SessionOpener::Mode>("mode");
        QTest::newRow("new tab") << QStringLiteral("dropAreaOpen") << SessionOpener::Mode::NewTab;
        QTest::newRow("add") << QStringLiteral("dropAreaAdd") << SessionOpener::Mode::AddToTab;
    }

    void TestTheAreaUnderThePointerDecides()
    {
        QFETCH(const QString, area);
        QFETCH(const SessionOpener::Mode, mode);
        TestTab tab;
        QVERIFY(tab.Open(LINES));
        const QString log = Log();
        Offer({log}, tab.session);

        QMimeData data;
        data.setUrls({QUrl::fromLocalFile(log)});
        const QFrame *const target = Area(area.toLatin1().constData());
        const QPoint point = target->geometry().center();
        // Shift changes nothing.
        QDragEnterEvent over(point, Qt::CopyAction, &data, Qt::LeftButton, Qt::ShiftModifier);
        QApplication::sendEvent(mAreas, &over);
        QCOMPARE(target->backgroundRole(), QPalette::Highlight);
        QVERIFY(target->lineWidth() > 1);

        const QSignalSpy dropped(mAreas, &DropAreas::dropped);
        QDropEvent drop(point, Qt::CopyAction, &data, Qt::LeftButton, Qt::ShiftModifier);
        QApplication::sendEvent(mAreas, &drop);
        QCOMPARE(dropped.count(), 1);
        QCOMPARE(dropped.first().at(0).toStringList(), QStringList{log});
        QCOMPARE(dropped.first().at(1).value<SessionOpener::Mode>(), mode);
        QVERIFY(mAreas->isHidden());
    }

    void TestTheNearestAreaTakesAPointerBetweenThem()
    {
        const TestTab tab;
        const QString log = Log();
        Offer({log}, tab.session);
        QMimeData data;
        data.setUrls({QUrl::fromLocalFile(log)});
        QDragEnterEvent enter(QPoint(1, 1), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(mAreas, &enter);
        QDragMoveEvent move(QPoint(1, 1), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(mAreas, &move);
        QVERIFY(move.isAccepted());
        // The hidden area to add to is not one of the targets.
        QCOMPARE(Area("dropAreaOpen")->backgroundRole(), QPalette::Highlight);
        QVERIFY(Area("dropAreaAdd")->backgroundRole() != QPalette::Highlight);
        // Qt remembers the target of a drag, so the drag has to end before the widget goes.
        QDragLeaveEvent left;
        QApplication::sendEvent(mAreas, &left);
    }

    void TestOnlyTheEndOfTheDragHidesTheAreas()
    {
        const TestTab tab;
        Offer({Log()}, tab.session);
        // The window gets a leave event as soon as the areas are under the pointer.
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(&*mWindow, &leave);
        QDragLeaveEvent leftWindow;
        QApplication::sendEvent(&*mWindow, &leftWindow);
        QVERIFY(mAreas->isVisible());

        QDragLeaveEvent left;
        QApplication::sendEvent(mAreas, &left);
        QVERIFY(mAreas->isHidden());

        // Some systems report no end of a cancelled drag. A mouse that moves shows that it is over.
        Offer({Log()}, tab.session);
        QTest::mouseMove(&*mWindow, QPoint(10, 10));
        QTRY_VERIFY(mAreas->isHidden());
    }

    void TestTheTextIsReadableInEveryTheme()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        const ScopedAppearance appearance(theme);
        const TestTab tab;
        for (const ThemeStore::Listing &listing : theme.Themes().Available())
        {
            TestSettings().SetTheme(listing.name);
            QCoreApplication::processEvents();
            mAreas->hide();
            Offer({Log()}, tab.session);
            const QFrame *const area = Area("dropAreaOpen");
            const QLabel *const title = area->findChild<QLabel *>();
            for (const bool isTarget : {false, true})
            {
                if (isTarget)
                {
                    QMimeData data;
                    data.setUrls({QUrl::fromLocalFile(Log())});
                    QDragEnterEvent over(
                        area->geometry().center(), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier
                    );
                    QApplication::sendEvent(mAreas, &over);
                    QCOMPARE(area->backgroundRole(), QPalette::Highlight);
                }
                const double contrast = logapp::ContrastRatio(
                    title->palette().color(title->foregroundRole()), area->palette().color(area->backgroundRole())
                );
                QVERIFY2(
                    contrast >= READABLE_CONTRAST,
                    qPrintable(QStringLiteral("%1, target %2: %3").arg(listing.name).arg(isTarget).arg(contrast))
                );
            }
        }
    }
};

QTEST_MAIN(DropAreasTest)

#include "drop_areas_test.moc"
