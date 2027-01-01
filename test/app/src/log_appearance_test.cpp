/** Tests for how the rows and the column headers of a log look, and for finding the row of an anchor. */

#include "apptest_support.hpp"
#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/row_anchors.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "theme/color_math.hpp"
#include "theme/theme_control.hpp"
#include "views/log_header_view.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/core/log_level.hpp>

#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QItemSelectionModel>
#include <QPalette>
#include <QPoint>
#include <QRect>
#include <QRectF>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStyleOptionHeader>
#include <QTest>

#include <algorithm>
#include <optional>

using namespace logapp;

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
        ResetServices();
        TestSettings().SetTheme(QStringLiteral("Light"));
        TestSettings().SetShowLevelIcons(true);
        mTheme.emplace(TestSettings(), TestFolders().themes, QApplication::font());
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
        const QBrush expected = mTheme->Style().BackgroundFor(loglib::LogLevel::Error);
        QCOMPARE(Cell(ERROR_ROW, Qt::BackgroundRole).value<QBrush>(), expected);
        QCOMPARE(Cell(ERROR_ROW, Qt::BackgroundRole, "level").value<QBrush>(), expected);
        QVERIFY(!Cell(ODD_ROW, Qt::BackgroundRole).isValid());
    }

    void TestHighlightWinsOverLevelAndAnchorWinsOverBoth()
    {
        mTab->session.SetHighlightRules({MessageRule("failed", {.backgroundIndex = 2})});
        mTab->session.ApplyPendingHighlightRules();
        QCOMPARE(
            Cell(ERROR_ROW, Qt::BackgroundRole).value<QBrush>(),
            mTheme->Style().HighlightBrushFor(2, Qt::BackgroundRole)
        );
        // The rule has no color for the text, so that of the level stays.
        const QBrush text = mTheme->Style().ForegroundFor(loglib::LogLevel::Error);
        QCOMPARE(Cell(ERROR_ROW, Qt::ForegroundRole).isValid(), text.style() != Qt::NoBrush);

        Anchor(ERROR_ROW, 3);
        QCOMPARE(
            Cell(ERROR_ROW, Qt::BackgroundRole).value<QBrush>(), mTheme->Style().AnchorBrushFor(3, Qt::BackgroundRole)
        );
    }

    void TestHighlightAddsToTheFont()
    {
        QVERIFY(!Cell(INFO_ROW, Qt::FontRole).isValid());
        mTab->session.SetHighlightRules({MessageRule("start", {.bold = true, .italic = true})});
        mTab->session.ApplyPendingHighlightRules();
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
        const QColor anchor = mTheme->Style().AnchorBrushFor(3, Qt::BackgroundRole).color();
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
        for (const ThemeStore::Listing &theme : mTheme->Themes().Available())
        {
            TestSettings().SetTheme(theme.name);
            table->selectRow(ODD_ROW);
            for (const QPalette::ColorRole surface : {QPalette::Base, QPalette::Highlight})
            {
                const double contrast = logapp::ContrastRatio(topLineOf(ODD_ROW), table->palette().color(surface));
                QVERIFY2(
                    contrast >= logapp::SHAPE_CONTRAST,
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
        QCOMPARE(Header("level", Qt::DisplayRole).toString(), QStringLiteral("level"));
        QVERIFY(!Header("level", Qt::DecorationRole).value<QIcon>().isNull());

        TestSettings().SetShowLevelIcons(false);
        QCOMPARE(Header("level", Qt::DisplayRole).toString(), QStringLiteral("level"));
        QVERIFY(!Header("level", Qt::DecorationRole).isValid());
    }

    void TestTheFilteredLevelColumnKeepsItsIcon()
    {
        const int column = Column("level");
        const auto pictureOf = [](const QVariant &icon) { return icon.value<QIcon>().pixmap(16).toImage(); };
        const QImage usual = pictureOf(Header("level", Qt::DecorationRole));
        QHeaderView *const header = mTab->Table()->horizontalHeader();
        const int width = header->sectionSizeHint(column);
        QVERIFY(!Header("level", HeaderFunnelRole).isValid());

        std::vector<QStringList> titles(static_cast<std::size_t>(Model()->columnCount()), {QStringLiteral("a filter")});
        Model()->SetColumnFilterDetails(titles);
        QCOMPARE(pictureOf(Header("level", Qt::DecorationRole)), usual);
        QCOMPARE(pictureOf(Header("level", HeaderFunnelRole)), pictureOf(Header("msg", Qt::DecorationRole)));
        QVERIFY(!Header("msg", HeaderFunnelRole).isValid());
        QVERIFY(header->sectionSizeHint(column) > width);

        TestSettings().SetShowLevelIcons(false);
        QVERIFY(!Header("level", HeaderFunnelRole).isValid());
        QVERIFY(Header("level", Qt::DecorationRole).isValid());
    }

    void TestTheFunnelIsDrawnAtTheEndOfTheLevelHeader()
    {
        const int column = Column("level");
        LogHeaderView header(Qt::Horizontal);
        header.setModel(Model());
        std::vector<QStringList> titles(static_cast<std::size_t>(Model()->columnCount()));
        titles[static_cast<std::size_t>(column)] = {QStringLiteral("a filter")};
        Model()->SetColumnFilterDetails(titles);
        header.resizeSection(column, header.sectionSizeHint(column) + 20);
        header.resize(header.length(), header.sizeHint().height());
        const QImage filtered = header.grab().toImage();
        Model()->SetColumnFilterDetails({});
        const QImage usual = header.grab().toImage();
        QCOMPARE(filtered.size(), usual.size());

        const int left = header.sectionViewportPosition(column);
        const int width = header.sectionSize(column);
        const int half = width / 2;
        const auto part = [&](const QImage &image, int from, int length) {
            const qreal ratio = image.devicePixelRatio();
            return image.copy(QRectF(from * ratio, 0, length * ratio, image.height()).toRect());
        };
        QCOMPARE(part(filtered, left, half), part(usual, left, half));
        QVERIFY(part(filtered, left + half, width - half) != part(usual, left + half, width - half));
    }

    void TestANarrowHeaderKeepsItsIcon()
    {
        /** Shows what the header is about to draw. */
        class Header : public LogHeaderView
        {
        public:
            using LogHeaderView::LogHeaderView;

            [[nodiscard]] QStyleOptionHeader Look(int column) const
            {
                QStyleOptionHeader option;
                initStyleOption(&option);
                initStyleOptionForIndex(&option, column);
                return option;
            }
        };
        const int column = Column("level");
        Header header(Qt::Horizontal);
        header.setModel(Model());
        header.resizeSection(column, header.sectionSizeHint(column));
        QCOMPARE(header.Look(column).text, QStringLiteral("level"));

        header.resizeSection(column, header.sectionSizeHint(column) - 10);
        const QStyleOptionHeader narrow = header.Look(column);
        QVERIFY2(narrow.text.endsWith(QChar(0x2026)), qPrintable(narrow.text));
        QVERIFY(!narrow.icon.isNull());

        header.setMinimumSectionSize(20);
        header.resizeSection(column, 24);
        const QStyleOptionHeader tiny = header.Look(column);
        QVERIFY(tiny.text.isEmpty());
        QVERIFY(!tiny.icon.isNull());
        QCOMPARE(tiny.iconAlignment, Qt::Alignment(Qt::AlignCenter));

        // Without room for both, the funnel takes the place of the icon.
        Model()->SetColumnFilterDetails(
            std::vector<QStringList>(static_cast<std::size_t>(Model()->columnCount()), {QStringLiteral("a filter")})
        );
        const auto pictureOf = [](const QIcon &icon) { return icon.pixmap(16).toImage(); };
        const QImage funnel = pictureOf(Model()->headerData(column, Qt::Horizontal, HeaderFunnelRole).value<QIcon>());
        QCOMPARE(pictureOf(header.Look(column).icon), funnel);
        header.resizeSection(column, header.sectionSizeHint(column));
        QCOMPARE(header.Look(column).text, QStringLiteral("level"));
        QVERIFY(pictureOf(header.Look(column).icon) != funnel);
    }

    void TestNumbersAreRightAligned()
    {
        const auto isRight = [](const QVariant &alignment) {
            return Qt::Alignment(alignment.toInt()).testFlag(Qt::AlignRight);
        };
        TestTab tab(&*mTheme);
        QVERIFY(tab.Follow(
            R"({"whole": 1, "part": 1.5, "both": 1, "text": "a"})"
            "\n"
        ));
        const LogModel &model = *tab.Model();
        const auto column = [&model](const char *name) { return ColumnByHeader(model, QString::fromLatin1(name)); };
        // The type of a column is not known after the first row, so nothing moves yet.
        for (int i = 0; i < model.columnCount(); ++i)
        {
            QVERIFY(!model.index(0, i).data(Qt::TextAlignmentRole).isValid());
        }

        const QSignalSpy headers(&model, &LogModel::headerDataChanged);
        const QSignalSpy cells(&model, &LogModel::dataChanged);
        QByteArray more;
        constexpr int MANY = 3000;
        for (int i = 0; i < MANY; ++i)
        {
            more += i % 2 == 0 ? R"({"whole": 22, "part": 2.5, "both": 3, "text": "b"})"
                               : R"({"whole": 333, "part": 3.5, "both": 0.5, "text": "c"})";
            more += '\n';
        }
        QVERIFY(tab.Append(QStringLiteral("tail.jsonl"), more));
        QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), MANY + 1, TestTab::TIMEOUT_MS);
        for (const char *name : {"whole", "part", "both"})
        {
            const int number = column(name);
            QVERIFY2(isRight(model.index(0, number).data(Qt::TextAlignmentRole)), name);
            QVERIFY2(isRight(model.headerData(number, Qt::Horizontal, Qt::TextAlignmentRole)), name);
            const auto names = [number](const QSignalSpy &spy, int argument, const auto &columnOf) {
                return std::ranges::any_of(spy, [&](const QList<QVariant> &call) {
                    return columnOf(call.at(argument)) == number;
                });
            };
            QVERIFY(names(headers, 1, [](const QVariant &value) { return value.toInt(); }));
            QVERIFY(names(cells, 0, [](const QVariant &value) { return value.toModelIndex().column(); }));
        }
        QVERIFY(!model.index(0, column("text")).data(Qt::TextAlignmentRole).isValid());
        QVERIFY(!model.headerData(column("text"), Qt::Horizontal, Qt::TextAlignmentRole).isValid());
    }

    void TestLevelColumnIsFoundAgainAfterItMoved()
    {
        const int before = Model()->LevelColumnInfo().Index();
        QCOMPARE(before, Column("level"));
        QVERIFY(Model()->MoveColumn(before, before == 0 ? 1 : 0));
        QCOMPARE(Model()->LevelColumnInfo().Index(), Column("level"));
        QVERIFY(Model()->LevelColumnInfo().Index() != before);
    }

    void TestTheLevelIconOfACompactRowIsLargeEnoughToRead()
    {
        // An icon that fills its square, so that what is painted shows how large the delegate drew it.
        const QDir themes = TestFolders().themes;
        QFile icon(themes.filePath(QStringLiteral("square.svg")));
        QVERIFY(icon.open(QIODevice::WriteOnly));
        // Not a raw string, because moc takes the two slashes of the address for a comment.
        icon.write(
            "<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'>"
            "<rect width='16' height='16'/></svg>"
        );
        icon.close();
        QFile theme(themes.filePath(QStringLiteral("square.json")));
        QVERIFY(theme.open(QIODevice::WriteOnly));
        theme.write(
            "{ \"name\": \"Square\", \"kind\": \"light\", \"levelColumnOverride\": { \"levels\": {"
            "\"Error\": { \"icon\": \"square.svg\", \"pillForeground\": \"#00FF00\" } } } }"
        );
        theme.close();
        const QScopeGuard removeTheme([&] {
            theme.remove();
            icon.remove();
        });
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("Square"));
        TestSettings().SetCompactRows(true);

        LogTableView *const table = mTab->Table();
        mTab->view.resize(600, 300);
        mTab->view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&mTab->view));
        const QRect cell = table->visualRect(table->model()->index(ERROR_ROW, Column("level")));
        const QImage image = table->viewport()->grab(cell).toImage();
        int painted = 0;
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                if (image.pixelColor(x, y) == QColor(0, 0xFF, 0))
                {
                    ++painted;
                    break;
                }
            }
        }
        constexpr int LEAST_ICON_HEIGHT = 14;
        QVERIFY2(painted / image.devicePixelRatio() >= LEAST_ICON_HEIGHT, qPrintable(QString::number(painted)));

        // The theme has no pill, so the icon is on the color of the selection and takes that of selected text.
        table->selectRow(ERROR_ROW);
        const QImage selected = table->viewport()->grab(cell).toImage();
        QCOMPARE(
            selected.pixelColor(selected.rect().center()).name(),
            table->palette().color(QPalette::HighlightedText).name()
        );
    }
};

QTEST_MAIN(LogAppearanceTest)
#include "log_appearance_test.moc"
