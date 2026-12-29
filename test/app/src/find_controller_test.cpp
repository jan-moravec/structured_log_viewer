/** Tests for searching the selected tab from the find bar. */

#include "models/find_query.hpp"
#include "models/log_filter_model.hpp"
#include "models/overview_rail_model.hpp"
#include "test_tab.hpp"
#include "theme/theme_control.hpp"
#include "views/find_bar.hpp"
#include "views/find_record_widget.hpp"
#include "window/find_controller.hpp"

#include <loglib/config/filter_expression.hpp>

#include <QAction>
#include <QColor>
#include <QImage>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QPalette>
#include <QRegularExpression>
#include <QTest>
#include <QToolButton>

#include <optional>

using namespace apptest_support;

namespace
{

/** Counts the pixels of an image that have exactly this color. */
int CountPixels(const QImage &image, const QColor &color)
{
    int count = 0;
    for (int y = 0; y < image.height(); ++y)
    {
        for (int x = 0; x < image.width(); ++x)
        {
            count += image.pixelColor(x, y) == color ? 1 : 0;
        }
    }
    return count;
}

constexpr auto LINES = R"({"level":"info","msg":"one"}
{"level":"error","msg":"two"}
{"level":"info","msg":"three"}
{"level":"error","msg":"four"}
{"level":"info","msg":"five"}
)";

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class FindControllerTest : public QObject
{
    Q_OBJECT

private:
    void Search(const QString &text, bool forward = true, bool regularExpressions = false) const
    {
        emit mBar->Widget()->FindRecords(
            {.text = text, .mode = regularExpressions ? FindMode::Regex : FindMode::Text, .caseSensitive = true},
            forward
        );
    }

    void Count(const QString &text) const
    {
        emit mBar->Widget()->MatchCountRequested({.text = text, .caseSensitive = true});
    }

    template <class Widget> [[nodiscard]] Widget *Part(const char *name) const
    {
        return mBar->Widget()->findChild<Widget *>(QLatin1String(name));
    }

    /** Types a text into the empty search field, like the user does. */
    void Type(const QString &text) const
    {
        auto *const edit = Part<QLineEdit>("findEdit");
        edit->clear();
        QTest::keyClicks(edit, text);
    }

    [[nodiscard]] QString ResultText() const
    {
        return Part<QLabel>("findMatchCount")->text();
    }

    [[nodiscard]] bool ArrowsAreEnabled() const
    {
        const bool next = Part<QToolButton>("findNext")->isEnabled();
        const bool previous = Part<QToolButton>("findPrevious")->isEnabled();
        return next && previous;
    }

    [[nodiscard]] QColor ResultColor() const
    {
        return Part<QLabel>("findMatchCount")->palette().color(QPalette::WindowText);
    }

    [[nodiscard]] QColor ErrorColor() const
    {
        return ThemeControl::ErrorTextColorHex(mBar->Widget()->palette().color(QPalette::Window));
    }

    [[nodiscard]] int SelectedRow() const
    {
        const QModelIndexList rows = mFirst->Table()->selectionModel()->selectedRows();
        return rows.size() == 1 ? rows.front().row() : -1;
    }

    // The tabs come before the window, because the find bar must be gone before they are.
    std::optional<TestTab> mFirst;
    std::optional<TestTab> mSecond;
    std::optional<QMainWindow> mWindow;
    FindBar *mBar = nullptr;
    FindController *mFind = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        mFirst.emplace();
        mSecond.emplace();
        QVERIFY(mFirst->Open(LINES));
        QVERIFY(mSecond->Open(LINES));
        // The views are not shown, so the rails do not set a height on their own.
        mFirst->view.OverviewRailModelPtr()->SetBucketCount(10);
        mSecond->view.OverviewRailModelPtr()->SetBucketCount(10);
        mWindow.emplace();
        mBar = new FindBar(&*mWindow);
        mWindow->setCentralWidget(mBar);
        mBar->show();
        mFind = new FindController(mBar, &*mWindow);
        mFind->Bind(&mFirst->session, &mFirst->view);
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(&*mWindow));
    }

    void cleanup()
    {
        mWindow.reset();
        mSecond.reset();
        mFirst.reset();
    }

    void TestNextAndPreviousGoThroughTheMatches()
    {
        Search(QStringLiteral("error"));
        QCOMPARE(SelectedRow(), 1);
        Search(QStringLiteral("error"));
        QCOMPARE(SelectedRow(), 3);
        Search(QStringLiteral("error"), /*forward=*/false);
        QCOMPARE(SelectedRow(), 1);
        Search(QStringLiteral("^f"), /*forward=*/true, /*regularExpressions=*/true);
        QCOMPARE(SelectedRow(), 3);
        Search(QStringLiteral("not there"));
        QCOMPARE(SelectedRow(), 3);
    }

    void TestTheArrowButtonsGoThroughTheMatches()
    {
        Type(QStringLiteral("error"));
        QTRY_VERIFY(ArrowsAreEnabled());
        QTest::mouseClick(Part<QToolButton>("findNext"), Qt::LeftButton);
        QCOMPARE(SelectedRow(), 1);
        QTest::mouseClick(Part<QToolButton>("findPrevious"), Qt::LeftButton);
        QCOMPARE(SelectedRow(), 3);
    }

    void TestSearchKeepsToTheSelectedTab()
    {
        mFind->Bind(&mSecond->session, &mSecond->view);
        Search(QStringLiteral("error"));
        QCOMPARE(SelectedRow(), -1);
        QCOMPARE(mSecond->Table()->currentIndex().row(), 1);
        QVERIFY(!mFirst->session.FindMatchCacheState().has_value());
        QVERIFY(mSecond->session.FindMatchCacheState().has_value());
    }

    void TestMatchesAreCountedOnlyWhileTheBarIsShown()
    {
        mBar->hide();
        Count(QStringLiteral("error"));
        QVERIFY(!mFirst->session.FindMatchCacheState().has_value());
        mBar->show();
        Count(QStringLiteral("error"));
        QVERIFY(mFirst->session.FindMatchCacheState().has_value());
        QCOMPARE(mFirst->session.FindMatchCacheState()->sortedRows, (std::vector<int>{1, 3}));
        Count(QString());
        QVERIFY(!mFirst->session.FindMatchCacheState().has_value());
    }

    void TestFilterForgetsTheMatches()
    {
        Count(QStringLiteral("error"));
        QVERIFY(mFirst->session.FindMatchCacheState().has_value());
        loglib::FilterCondition filter;
        filter.columnKeys = {"msg"};
        filter.test = loglib::TextCondition{.match = loglib::TextMatch::Exactly, .pattern = "four"};
        mFirst->session.SetFilter("id", {.condition = filter});
        QTRY_VERIFY(!mFirst->session.FindMatchCacheState().has_value());
        Count(QStringLiteral("error"));
        QCOMPARE(mFirst->session.FindMatchCacheState()->sortedRows, std::vector<int>{0});
    }

    void TestClosingTheBarRemovesTheMarksAndShowingItBringsThemBack()
    {
        const OverviewRailModel *const rail = mFirst->view.OverviewRailModelPtr();
        Count(QStringLiteral("error"));
        QVERIFY(rail->HasMatchTicks());
        mFind->Close();
        QVERIFY(!rail->HasMatchTicks());
        QVERIFY(mFirst->session.FindMatchCacheState().has_value());
        mBar->RevealAndFocus();
        QVERIFY(rail->HasMatchTicks());
    }

    void TestFindSaysWhenNothingMatches()
    {
        QVERIFY(ResultText().isEmpty());
        QVERIFY(!ArrowsAreEnabled());

        Type(QStringLiteral("error"));
        QTRY_COMPARE(ResultText(), QStringLiteral("2 matches"));
        QVERIFY(ArrowsAreEnabled());
        QVERIFY(ResultColor() != ErrorColor());

        Type(QStringLiteral("not there"));
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));
        QVERIFY(!ArrowsAreEnabled());
        QCOMPARE(ResultColor(), ErrorColor());
        QCOMPARE(Part<QLabel>("findMatchCount")->accessibleName(), QStringLiteral("No matches"));

        Part<QLineEdit>("findEdit")->clear();
        QVERIFY(ResultText().isEmpty());
        QVERIFY(!ArrowsAreEnabled());
    }

    void TestFindIgnoresCaseUnlessAsked()
    {
        Type(QStringLiteral("ERROR"));
        QTRY_COMPARE(ResultText(), QStringLiteral("2 matches"));
        Part<QAction>("caseToggle")->trigger();
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));
        Type(QStringLiteral("error"));
        QTRY_COMPARE(ResultText(), QStringLiteral("2 matches"));

        Part<QAction>("caseToggle")->trigger();
        Part<QAction>("regexToggle")->trigger();
        Type(QStringLiteral("^F(OUR|IVE)$"));
        QTRY_COMPARE(ResultText(), QStringLiteral("2 matches"));
        QTest::keyClick(Part<QLineEdit>("findEdit"), Qt::Key_Return);
        QCOMPARE(SelectedRow(), 3);
        Part<QAction>("caseToggle")->trigger();
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));
    }

    void TestNothingMatchesInAnEmptyLog()
    {
        TestTab empty;
        mFind->Bind(&empty.session, &empty.view);
        Type(QStringLiteral("error"));
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));
        mFind->Bind(&mFirst->session, &mFirst->view);
    }

    void TestFindReportsAnInvalidPatternWithoutSearching()
    {
        // Matching with an invalid expression writes a warning for every cell. The platform writes warnings of its own.
        QTest::failOnWarning(QRegularExpression(QStringLiteral("invalid QRegularExpression")));
        const OverviewRailModel *const rail = mFirst->view.OverviewRailModelPtr();
        Count(QStringLiteral("error"));
        QVERIFY(rail->HasMatchTicks());

        Part<QAction>("regexToggle")->trigger();
        Type(QStringLiteral("(abc"));
        QTRY_COMPARE(ResultText(), QStringLiteral("Invalid regex"));
        const auto *const label = Part<QLabel>("findMatchCount");
        QVERIFY(!label->toolTip().isEmpty());
        QVERIFY(label->accessibleName().startsWith(QStringLiteral("Invalid regex")));
        QVERIFY(label->accessibleName().contains(label->toolTip()));
        QCOMPARE(ResultColor(), ErrorColor());
        QVERIFY(!ArrowsAreEnabled());
        QVERIFY(!rail->HasMatchTicks());
        QVERIFY(!mFirst->session.FindMatchCacheState().has_value());

        QTest::keyClick(Part<QLineEdit>("findEdit"), Qt::Key_Return);
        QCOMPARE(SelectedRow(), -1);

        // As plain text it is only a search without a match.
        Part<QAction>("regexToggle")->trigger();
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));
        QVERIFY(label->toolTip().isEmpty());
    }

    void TestResultFollowsTheSelectedTab()
    {
        const auto select = [this](TestTab &tab) { mFind->Bind(&tab.session, &tab.view); };
        select(*mFirst);
        Type(QStringLiteral("not there"));
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));
        select(*mSecond);
        QVERIFY(ResultText().isEmpty());
        QVERIFY(!ArrowsAreEnabled());
        Type(QStringLiteral("error"));
        QTRY_COMPARE(ResultText(), QStringLiteral("2 matches"));
        select(*mFirst);
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));
        QCOMPARE(ResultColor(), ErrorColor());
        select(*mSecond);
        QTRY_COMPARE(ResultText(), QStringLiteral("2 matches"));
        QVERIFY(ArrowsAreEnabled());
    }

    void TestResultFollowsTheTheme()
    {
        Type(QStringLiteral("not there"));
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));
        QPalette dark;
        dark.setColor(QPalette::Window, Qt::black);
        mBar->setPalette(dark);
        const QColor onDark = ResultColor();
        QCOMPARE(onDark, ErrorColor());
        QPalette light;
        light.setColor(QPalette::Window, Qt::white);
        mBar->setPalette(light);
        QCOMPARE(ResultColor(), ErrorColor());
        QVERIFY(ResultColor() != onDark);
    }

    void TestFoundTextIsMarkedInTheCells()
    {
        // The tab has no window here, but it can still be painted.
        const auto marks = [](const TestTab &tab) {
            const QColor surface = tab.Table()->palette().color(QPalette::Base);
            return CountPixels(
                tab.Table()->viewport()->grab().toImage(), ThemeControl::MatchColorsFor(surface).background
            );
        };
        mFirst->view.resize(600, 300);
        mSecond->view.resize(600, 300);
        QCOMPARE(marks(*mFirst), 0);
        Type(QStringLiteral("error"));
        QTRY_VERIFY(marks(*mFirst) > 0);
        QCOMPARE(marks(*mSecond), 0);

        Type(QStringLiteral("not there"));
        QTRY_COMPARE(marks(*mFirst), 0);
        Type(QStringLiteral("error"));
        QTRY_VERIFY(marks(*mFirst) > 0);
        mFind->Close();
        QCOMPARE(marks(*mFirst), 0);
        mBar->RevealAndFocus();
        QTRY_VERIFY(marks(*mFirst) > 0);

        // The bar may be closed before the first tab is shown again.
        mFind->Bind(&mSecond->session, &mSecond->view);
        QCOMPARE(marks(*mFirst), 0);
    }

    void TestRailMarksComeBackWithTheTab()
    {
        const OverviewRailModel *const rail = mFirst->view.OverviewRailModelPtr();
        Count(QStringLiteral("error"));
        QVERIFY(rail->HasMatchTicks());
        mFind->Bind(&mSecond->session, &mSecond->view);
        QVERIFY(!rail->HasMatchTicks());
        mFind->Bind(&mFirst->session, &mFirst->view);
        QVERIFY(rail->HasMatchTicks());
    }

    void TestToggleOpensFocusesAndCloses()
    {
        mBar->hide();
        QVERIFY(!mFind->HoldsFocus());
        mFind->Toggle();
        QVERIFY(mBar->isVisible());
        QTRY_VERIFY(mFind->HoldsFocus());
        mFind->Toggle();
        QVERIFY(!mBar->isVisible());
        QVERIFY(!mFind->HoldsFocus());
    }

    void TestTheActionFollowsTheBar()
    {
        QAction *const toggle = mFind->ToggleAction();
        mBar->hide();
        QVERIFY(!toggle->isChecked());
        toggle->trigger();
        QVERIFY(toggle->isChecked());
        QTRY_VERIFY(mFind->HoldsFocus());
        // Hiding only the window does not close the bar.
        mWindow->hide();
        QVERIFY(toggle->isChecked());
        mWindow->show();
        QVERIFY(mBar->isVisible());

        QTest::mouseClick(mBar->findChild<QToolButton *>(QStringLiteral("findClose")), Qt::LeftButton);
        QVERIFY(mBar->isHidden());
        QVERIFY(!toggle->isChecked());
        toggle->trigger();
        toggle->trigger();
        QVERIFY(mBar->isHidden());
    }
};

QTEST_MAIN(FindControllerTest)
#include "find_controller_test.moc"
