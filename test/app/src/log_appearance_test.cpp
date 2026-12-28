/** Tests for how the rows and the column headers of a log look, and for finding the row of an anchor. */

#include "apptest_support.hpp"
#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/row_anchors.hpp"
#include "test_tab.hpp"
#include "theme/theme_control.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/core/log_level.hpp>

#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QFont>
#include <QIcon>
#include <QImage>
#include <QItemSelectionModel>
#include <QPalette>
#include <QPoint>
#include <QRect>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include <optional>

using namespace apptest_support;

namespace
{

constexpr int INFO_ROW = 0;
constexpr int ERROR_ROW = 1;
constexpr int ODD_ROW = 2;

/** Three rows: one with a level that the theme leaves alone, one with an error, and one with an unknown level. */
constexpr const char *LOG = R"({"level": "info", "msg": "start"}
{"level": "error", "msg": "failed"}
{"level": "odd", "msg": "end"}
)";

loglib::HighlightRule MessageRule(const char *text, const loglib::HighlightStyle &style)
{
    loglib::HighlightRule rule;
    rule.name = text;
    rule.condition.columnKeys = {"msg"};
    rule.condition.test = loglib::TextCondition{.match = loglib::TextMatch::Exactly, .pattern = text};
    rule.style = style;
    return rule;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class LogAppearanceTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] QVariant Cell(int row, int role, const char *column = "msg") const
    {
        return Model()->index(row, Column(column)).data(role);
    }

    [[nodiscard]] QVariant Header(const char *column, int role) const
    {
        return Model()->headerData(Column(column), Qt::Horizontal, role);
    }

    [[nodiscard]] int Column(const char *name) const
    {
        return ColumnByHeader(*Model(), QString::fromLatin1(name));
    }

    [[nodiscard]] LogModel *Model() const
    {
        return mTab->Model();
    }

    void Anchor(int row, std::uint8_t color) const
    {
        const auto key = Model()->Anchors().KeyOf(row);
        QVERIFY(key.has_value());
        QVERIFY(mTab->session.Anchors()->SetAnchor(*key, color));
    }

    std::optional<ThemeControl> mTheme;
    std::optional<TestTab> mTab;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        TestSettings().SetTheme(QStringLiteral("Light"));
        TestSettings().SetShowLevelIcons(true);
        mTheme.emplace(TestSettings());
        mTab.emplace(&*mTheme);
        QVERIFY(mTab->Open(LOG));
    }

    void cleanup()
    {
        mTab.reset();
        mTheme.reset();
    }

    void TestLevelColorsTheWholeRow()
    {
        const QBrush expected = mTheme->BackgroundFor(loglib::LogLevel::Error);
        QCOMPARE(Cell(ERROR_ROW, Qt::BackgroundRole).value<QBrush>(), expected);
        QCOMPARE(Cell(ERROR_ROW, Qt::BackgroundRole, "level").value<QBrush>(), expected);
        QVERIFY(!Cell(ODD_ROW, Qt::BackgroundRole).isValid());
    }

    void TestHighlightWinsOverLevelAndAnchorWinsOverBoth()
    {
        mTab->session.SetHighlightRules({MessageRule("failed", {.backgroundIndex = 2})});
        QCOMPARE(Cell(ERROR_ROW, Qt::BackgroundRole).value<QBrush>(), mTheme->HighlightBrushFor(2, Qt::BackgroundRole));
        // The rule has no color for the text, so that of the level stays.
        const QBrush text = mTheme->ForegroundFor(loglib::LogLevel::Error);
        QCOMPARE(Cell(ERROR_ROW, Qt::ForegroundRole).isValid(), text.style() != Qt::NoBrush);

        Anchor(ERROR_ROW, 3);
        QCOMPARE(Cell(ERROR_ROW, Qt::BackgroundRole).value<QBrush>(), mTheme->AnchorBrushFor(3, Qt::BackgroundRole));
    }

    void TestHighlightAddsToTheFont()
    {
        QVERIFY(!Cell(INFO_ROW, Qt::FontRole).isValid());
        mTab->session.SetHighlightRules({MessageRule("start", {.bold = true, .italic = true})});
        const auto font = Cell(INFO_ROW, Qt::FontRole).value<QFont>();
        QVERIFY(font.bold());
        QVERIFY(font.italic());
        QVERIFY(!Cell(ODD_ROW, Qt::FontRole).isValid());
    }

    void TestLevelIconsHaveATooltip()
    {
        QVERIFY(!Cell(ERROR_ROW, Qt::DecorationRole, "level").value<QIcon>().isNull());
        QVERIFY(!Cell(ODD_ROW, Qt::DecorationRole, "level").value<QIcon>().isNull());
        QVERIFY(!Cell(ERROR_ROW, Qt::DecorationRole).isValid());
        const QString level = QString::fromUtf8(loglib::CanonicalLevelName(loglib::LogLevel::Error).data());
        QCOMPARE(Cell(ERROR_ROW, Qt::ToolTipRole, "level").toString(), QStringLiteral("<qt>%1</qt>").arg(level));
        QVERIFY(!Cell(ERROR_ROW, Qt::ToolTipRole).isValid());

        TestSettings().SetShowLevelIcons(false);
        QVERIFY(!Cell(ERROR_ROW, Qt::DecorationRole, "level").isValid());
        QVERIFY(!Cell(ERROR_ROW, Qt::ToolTipRole, "level").isValid());
    }

    void TestSelectedAnchoredRowKeepsItsColor()
    {
        LogTableView *const table = mTab->Table();
        mTab->view.resize(600, 300);
        mTab->view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&mTab->view));
        Anchor(ERROR_ROW, 3);
        table->selectRow(ERROR_ROW);
        const QColor anchor = mTheme->AnchorBrushFor(3, Qt::BackgroundRole).color();
        const QColor selection = table->palette().color(QPalette::Highlight);
        QVERIFY(anchor != selection);

        // The strip is four pixels wide. The frame of the current row covers the first one.
        const auto colorAt = [table](int row, int x) {
            const QRect cell = table->visualRect(table->FirstShownCell(row));
            const QImage image = table->viewport()->grab().toImage();
            // The grid line is at the left of a mirrored cell, which visualRect does not know.
            const int pixel = table->isRightToLeft() ? cell.right() + 1 - x : cell.left() + x;
            return image.pixelColor(QPoint(pixel, cell.center().y()) * image.devicePixelRatio());
        };
        const auto checkStrip = [&] {
            QCOMPARE(colorAt(ERROR_ROW, 2), anchor);
            QCOMPARE(colorAt(ERROR_ROW, 3), anchor);
            QVERIFY(colorAt(ERROR_ROW, 4) != anchor);
        };
        checkStrip();
        table->selectRow(ODD_ROW);
        QVERIFY(colorAt(ODD_ROW, 2) != anchor);

        // The strip is in the first column that the user sees, which can be the one with the icons.
        table->selectRow(ERROR_ROW);
        const int first = table->FirstShownCell(0).column();
        table->setColumnHidden(first, true);
        QVERIFY(table->FirstShownCell(0).column() != first);
        checkStrip();
        table->setColumnHidden(first, false);

        QApplication::setLayoutDirection(Qt::RightToLeft);
        const QScopeGuard restore([] { QApplication::setLayoutDirection(Qt::LeftToRight); });
        QTRY_VERIFY(table->isRightToLeft());
        checkStrip();
    }

    void TestTheCurrentRowHasAFrame()
    {
        LogTableView *const table = mTab->Table();
        mTab->view.resize(600, 300);
        mTab->view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&mTab->view));
        const auto topLineOf = [table](int row) {
            const QImage image = table->viewport()->grab().toImage();
            const QPoint place(
                table->visualRect(table->FirstShownCell(row)).center().x(), table->rowViewportPosition(row)
            );
            return image.pixelColor(place * image.devicePixelRatio());
        };
        for (const ThemeControl::ThemeListing &theme : mTheme->AvailableThemes())
        {
            TestSettings().SetTheme(theme.name);
            table->selectRow(ODD_ROW);
            for (const QPalette::ColorRole surface : {QPalette::Base, QPalette::Highlight})
            {
                const double contrast =
                    ThemeControl::ContrastRatio(topLineOf(ODD_ROW), table->palette().color(surface));
                QVERIFY2(
                    contrast >= ThemeControl::SHAPE_CONTRAST,
                    qPrintable(QStringLiteral("%1: %2 on %3").arg(theme.name).arg(contrast).arg(surface))
                );
            }
            // It moves along, also if the row is not selected.
            const QColor frame = topLineOf(ODD_ROW);
            table->selectionModel()->setCurrentIndex(table->FirstShownCell(INFO_ROW), QItemSelectionModel::NoUpdate);
            QCOMPARE(topLineOf(INFO_ROW), frame);
            QVERIFY(topLineOf(ODD_ROW) != frame);
        }
    }

    void TestAnchorNoteIsEscapedInTheTooltip()
    {
        Anchor(ERROR_ROW, 1);
        QVERIFY(!Cell(ERROR_ROW, Qt::ToolTipRole).isValid());
        QVERIFY(mTab->session.Anchors()->SetAnchorNote(*Model()->Anchors().KeyOf(ERROR_ROW), "a < b & c"));
        QCOMPARE(Cell(ERROR_ROW, Qt::ToolTipRole).toString(), QStringLiteral("<qt>Anchor: a &lt; b &amp; c</qt>"));
        QVERIFY(Cell(ERROR_ROW, Qt::ToolTipRole, "level").toString().contains(QStringLiteral("c<br/>")));
    }

    void TestAnchorChangeAnnouncesOnlyItsRow()
    {
        const QSignalSpy spy(Model(), &LogModel::dataChanged);
        Anchor(ERROR_ROW, 1);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.front().at(0).toModelIndex().row(), ERROR_ROW);
        QCOMPARE(spy.front().at(1).toModelIndex().row(), ERROR_ROW);
    }

    void TestKeysLeadBackToTheirRows()
    {
        const RowAnchors &anchors = Model()->Anchors();
        for (int row = 0; row < Model()->rowCount(); ++row)
        {
            const auto key = anchors.KeyOf(row);
            QVERIFY(key.has_value());
            QCOMPARE(anchors.RowOf(*key), row);
            QCOMPARE(anchors.RowsOf(*key), std::vector<int>{row});
            // The lines of a file are counted from one, their ids from zero.
            QCOMPARE(anchors.LineNumberOf(key->locator, key->lineId), static_cast<std::uint64_t>(row + 1));
            QVERIFY(!anchors.IsStream(key->locator));
        }
        QVERIFY(!anchors.KeyOf(-1).has_value());
        QVERIFY(!anchors.KeyOf(Model()->rowCount()).has_value());
        QCOMPARE(anchors.RowOf({.locator = "other", .lineId = 0}), -1);
    }

    void TestAnchoredKeysBeforeARow()
    {
        const RowAnchors &anchors = Model()->Anchors();
        QVERIFY(anchors.AnchoredKeysBefore(Model()->rowCount()).empty());
        Anchor(ERROR_ROW, 1);
        QVERIFY(anchors.AnchoredKeysBefore(ERROR_ROW).empty());
        QCOMPARE(anchors.AnchoredKeysBefore(ERROR_ROW + 1).size(), std::size_t{1});
    }

    void TestHeaderAnnouncesOnlyChangedFilters()
    {
        const int column = Column("msg");
        std::vector<QStringList> titles(static_cast<std::size_t>(Model()->columnCount()));
        titles[static_cast<std::size_t>(column)] = {QStringLiteral("a < b")};
        const QSignalSpy spy(Model(), &LogModel::headerDataChanged);
        Model()->SetColumnFilterDetails(titles);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.front().at(1).toInt(), column);
        QCOMPARE(spy.front().at(2).toInt(), column);
        QVERIFY(Header("msg", Qt::ToolTipRole).toString().contains(QStringLiteral("a &lt; b")));
        QVERIFY(!Header("msg", Qt::DecorationRole).value<QIcon>().isNull());
        QVERIFY(!HeaderShowsFilter(*Model(), Column("level")));

        Model()->SetColumnFilterDetails(titles);
        QCOMPARE(spy.count(), 1);
        Model()->SetColumnFilterDetails({});
        QCOMPARE(spy.count(), 2);
        QVERIFY(!Header("msg", Qt::DecorationRole).isValid());
    }

    void TestHeaderOfTheLevelColumnFollowsTheIcons()
    {
        QCOMPARE(Header("level", Qt::DisplayRole).toString(), QString());
        QVERIFY(!Header("level", Qt::DecorationRole).value<QIcon>().isNull());
        QCOMPARE(Header("level", Qt::TextAlignmentRole).toInt(), static_cast<int>(Qt::AlignCenter));

        TestSettings().SetShowLevelIcons(false);
        QCOMPARE(Header("level", Qt::DisplayRole).toString(), QStringLiteral("level"));
        QVERIFY(!Header("level", Qt::DecorationRole).isValid());
        QVERIFY(!Header("level", Qt::TextAlignmentRole).isValid());
    }

    void TestLevelColumnIsFoundAgainAfterItMoved()
    {
        const int before = Model()->LevelColumnInfo().Index();
        QCOMPARE(before, Column("level"));
        QVERIFY(Model()->MoveColumn(before, before == 0 ? 1 : 0));
        QCOMPARE(Model()->LevelColumnInfo().Index(), Column("level"));
        QVERIFY(Model()->LevelColumnInfo().Index() != before);
    }
};

QTEST_MAIN(LogAppearanceTest)
#include "log_appearance_test.moc"
