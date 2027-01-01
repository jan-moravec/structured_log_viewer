/** Tests for the font of the log text: which one is used, and that everything that shows log text follows it. */

#include "commands/filter_controller.hpp"
#include "commands/record_details_controller.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/preferences_editor.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "settings/app_settings.hpp"
#include "settings/regex_template_registry.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_appearance.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"
#include "theme/log_font.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/overview_rail_widget.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/support/theme.hpp>

#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QList>
#include <QPoint>
#include <QPointF>
#include <QProxyStyle>
#include <QPushButton>
#include <QRawFont>
#include <QRectF>
#include <QScrollBar>
#include <QSpinBox>
#include <QStyleOptionViewItem>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWheelEvent>

#include <array>
#include <optional>
#include <utility>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr int INFO_ROW = 0;
constexpr int FATAL_ROW = 1;
constexpr int HIGHLIGHTED_ROW = 2;

constexpr const char *LOG = R"({"level": "info", "msg": "start", "id": "O0l1I"}
{"level": "fatal", "msg": "failed", "id": "O0l1I"}
{"level": "info", "msg": "marked", "id": "O0l1I"}
)";

/** The family of the font that comes with the program. */
QString Included()
{
    return QStringLiteral("Roboto Mono");
}

LogFontChoice Custom(const QString &family, int pointSize = 0)
{
    return {.kind = LogFontKind::Custom, .family = family, .pointSize = pointSize};
}

QComboBox *FontList(const PreferencesEditor &editor)
{
    return editor.findChild<QComboBox *>(QStringLiteral("logFontCombo"));
}

/** Picks an entry of the font list, as a click does. */
void Choose(const PreferencesEditor &editor, const QString &entry)
{
    QComboBox *const list = FontList(editor);
    const int index = list->findText(entry);
    QVERIFY2(index >= 0, qPrintable(entry));
    list->setCurrentIndex(index);
    emit list->activated(index);
}

/** Draws like the style of the program, and remembers the font of each cell. */
class RecordingStyle : public QProxyStyle
{
public:
    void drawControl(
        ControlElement element, const QStyleOption *option, QPainter *painter, const QWidget *widget
    ) const override
    {
        if (const auto *const cell = qstyleoption_cast<const QStyleOptionViewItem *>(option);
            element == CE_ItemViewItem && cell != nullptr)
        {
            mFonts.insert(cell->index.row(), cell->font);
        }
        QProxyStyle::drawControl(element, option, painter, widget);
    }

    [[nodiscard]] QFont FontOf(int row) const
    {
        return mFonts.value(row);
    }

private:
    mutable QHash<int, QFont> mFonts;
};

/** A style with high rows. */
class HighRowsStyle : public QProxyStyle
{
public:
    static constexpr int ROW_HEIGHT = 90;

    int pixelMetric(PixelMetric metric, const QStyleOption *option, const QWidget *widget) const override
    {
        return metric == PM_HeaderDefaultSectionSizeVertical ? ROW_HEIGHT
                                                             : QProxyStyle::pixelMetric(metric, option, widget);
    }
};

/** Returns the family that Qt really paints with. */
QString PaintedFamily(const QFont &font)
{
    return QRawFont::fromFont(font).familyName();
}

QByteArray Lines(int count)
{
    return QByteArray(
               R"({"msg": "line"})"
               "\n"
    )
        .repeated(count);
}

QFont Resized(QFont font, int pointSize)
{
    font.setPointSize(pointSize);
    return font;
}

void WriteTheme(const QString &name, const QString &app)
{
    QFile file(TestFolders().themes.filePath(name + QStringLiteral(".json")));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    const QString json =
        QStringLiteral(R"({"name": "%1", "kind": "light", "levels": {}, "table": {}, "chrome": {}, "app": %2})");
    file.write(json.arg(name, app).toUtf8());
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class LogFontTest : public QObject
{
    Q_OBJECT

private:
    /** The program does this when the desktop changes its font. */
    void ChangeApplicationFont(const QFont &font)
    {
        QApplication::setFont(font);
        // Only the check that the appearance queued, so that the widgets are as they are right after the change.
        QCoreApplication::sendPostedEvents(&mAppearance->Appearance(), QEvent::MetaCall);
    }

    [[nodiscard]] LogTableView *Table() const
    {
        return mTab->Table();
    }

    [[nodiscard]] int Column(const char *key) const
    {
        for (int column = 0; column < mTab->Model()->columnCount(); ++column)
        {
            if (mTab->Model()->headerData(column, Qt::Horizontal).toString() == QLatin1String(key))
            {
                return column;
            }
        }
        return -1;
    }

    // The styles outlive the table that uses them.
    RecordingStyle mRecorder;
    HighRowsStyle mHighRows;

    QFont mAppFont;
    std::optional<ThemeControl> mTheme;
    std::optional<ScopedAppearance> mAppearance;
    std::optional<TestTab> mTab;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        const QDir themes = TestFolders().themes;
        for (const QString &file : themes.entryList({QStringLiteral("*.json")}, QDir::Files))
        {
            QVERIFY(QFile::remove(themes.filePath(file)));
        }
        mAppFont = QApplication::font();
        TestSettings().SetTheme(QStringLiteral("Light"));
        TestSettings().SetLogFont({});
        TestSettings().SetCompactRows(true);
        mTheme.emplace(TestSettings(), TestFolders().themes, QApplication::font());
        mAppearance.emplace(*mTheme);
        mTab.emplace(&*mTheme);
        QVERIFY(mTab->Open(LOG));
        mTab->view.resize(1000, 400);
        mTab->view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&mTab->view));
    }

    void cleanup()
    {
        mTab.reset();
        mAppearance.reset();
        mTheme.reset();
        QApplication::setFont(mAppFont);
    }

    void TestCellsUseRobotoMono()
    {
        Table()->setStyle(&mRecorder);
        Table()->viewport()->grab();
        const QFont font = mRecorder.FontOf(INFO_ROW);
        QCOMPARE(PaintedFamily(font), Included());
        QCOMPARE(font.pointSizeF(), mAppFont.pointSizeF());
        const QFontMetricsF metrics(font);
        QCOMPARE(metrics.horizontalAdvance(QLatin1Char('i')), metrics.horizontalAdvance(QLatin1Char('W')));
    }

    void TestBoldRowsUseTheLogFont()
    {
        loglib::HighlightRule rule;
        rule.name = "marked";
        rule.condition.columnKeys = {"msg"};
        rule.condition.test = loglib::TextCondition{.match = loglib::TextMatch::Exactly, .pattern = "marked"};
        rule.style = {.bold = true, .italic = true};
        mTab->session.SetHighlightRules({rule});
        mTab->session.ApplyPendingHighlightRules();

        Table()->setStyle(&mRecorder);
        Table()->viewport()->grab();
        for (const int row : {FATAL_ROW, HIGHLIGHTED_ROW})
        {
            const QFont font = mRecorder.FontOf(row);
            QVERIFY(font.bold());
            QCOMPARE(PaintedFamily(font), Included());
            QCOMPARE(font.pointSizeF(), mAppFont.pointSizeF());
        }
        QVERIFY(mRecorder.FontOf(HIGHLIGHTED_ROW).italic());
        QVERIFY(!mRecorder.FontOf(INFO_ROW).bold());
    }

    void TestLigaturesAreOff()
    {
        Table()->setStyle(&mRecorder);
        Table()->viewport()->grab();
        for (const int row : {INFO_ROW, FATAL_ROW})
        {
            const QFont font = mRecorder.FontOf(row);
            for (const char *const feature : {"calt", "liga"})
            {
                const auto tag = QFont::Tag::fromString(QLatin1String(feature));
                QVERIFY(tag.has_value());
                QVERIFY(font.isFeatureSet(*tag));
                QCOMPARE(font.featureValue(*tag), 0U);
            }
        }
    }

    void TestOnlyTheCellsUseTheLogFont()
    {
        const int rail = mTab->view.OverviewRail()->sizeHint().width();
        ChangeApplicationFont(Resized(mAppFont, 9));
        // The headers and the overview rail use the font of the table.
        QCOMPARE(Table()->font().family(), mAppFont.family());
        QCOMPARE(Table()->horizontalHeader()->font().family(), mAppFont.family());
        QCOMPARE(Table()->verticalHeader()->font().family(), mAppFont.family());
        QCOMPARE(mTab->view.OverviewRail()->font().family(), mAppFont.family());
        QCOMPARE(mTab->view.OverviewRail()->sizeHint().width(), rail);
    }

    void TestColumnWidthsGrowWithTheLogFont()
    {
        const int id = Column("id");
        const int message = Column("msg");
        QVERIFY(id >= 0 && message >= 0);
        QHeaderView *const header = Table()->horizontalHeader();
        // The last column fills the table, so it says nothing about the widths.
        const int changed = header->visualIndex(id) < header->visualIndex(message) ? id : message;
        header->resizeSection(changed, 200);

        ChangeApplicationFont(Resized(mAppFont, 9));
        const int before = header->sectionSize(changed);
        for (const int size : {12, 18, 27})
        {
            ChangeApplicationFont(Resized(mAppFont, size));
        }
        QVERIFY(header->sectionSize(changed) > before * 5 / 2);
        QVERIFY(header->sectionSize(changed) < before * 7 / 2);
        ChangeApplicationFont(Resized(mAppFont, 9));
        QCOMPARE(header->sectionSize(changed), before);

        // A width that the user chooses in between counts from then on.
        ChangeApplicationFont(Resized(mAppFont, 18));
        header->resizeSection(changed, 150);
        ChangeApplicationFont(Resized(mAppFont, 36));
        QVERIFY(header->sectionSize(changed) > 250);
        QVERIFY(header->sectionSize(changed) < 350);
    }

    void TestAHiddenColumnComesBackInTheRightWidth()
    {
        QHeaderView *const header = Table()->horizontalHeader();
        const int column = Column("msg");
        QVERIFY(header->visualIndex(column) < header->count() - 1);
        ChangeApplicationFont(Resized(mAppFont, 9));
        header->resizeSection(column, 100);
        header->hideSection(column);
        ChangeApplicationFont(Resized(mAppFont, 27));
        QVERIFY(header->isSectionHidden(column));
        QCOMPARE(header->sectionSize(column), 0);
        header->showSection(column);
        QVERIFY(header->sectionSize(column) > 250);
        QVERIFY(header->sectionSize(column) < 350);
    }

    /** The last column fills the table, which must not become the width of a hidden one. */
    void TestAHiddenLastColumnComesBackInTheRightWidth()
    {
        QHeaderView *const header = Table()->horizontalHeader();
        const int column = header->logicalIndex(header->count() - 1);
        ChangeApplicationFont(Resized(mAppFont, 9));
        header->setStretchLastSection(false);
        header->resizeSection(column, 100);
        header->hideSection(column);
        header->setStretchLastSection(true);
        ChangeApplicationFont(Resized(mAppFont, 27));
        QVERIFY(header->isSectionHidden(column));
        QVERIFY(header->stretchLastSection());
        QVERIFY(header->length() >= header->viewport()->width());

        header->setStretchLastSection(false);
        header->showSection(column);
        QVERIFY(header->sectionSize(column) > 250);
        QVERIFY(header->sectionSize(column) < 350);
    }

    void TestTheColumnWithLevelIconsKeepsItsWidth()
    {
        const QHeaderView *const header = Table()->horizontalHeader();
        const int level = mTab->Model()->LevelColumnInfo().Index();
        QVERIFY(mTab->Model()->LevelColumnInfo().ShowsIcons());
        QVERIFY(header->visualIndex(level) < header->count() - 1);
        const int before = header->sectionSize(level);
        ChangeApplicationFont(Resized(mAppFont, 27));
        QCOMPARE(header->sectionSize(level), before);
    }

    void TestColumnsStayWideEnoughForTheirHeader()
    {
        QHeaderView *const header = Table()->horizontalHeader();
        const int first = header->logicalIndex(0);
        header->resizeSection(first, header->sectionSizeHint(first));
        ChangeApplicationFont(Resized(mAppFont, 6));
        QVERIFY(header->sectionSize(first) >= header->sectionSizeHint(first));
    }

    void TestRowsAreHighEnoughForALargeFont_data()
    {
        QTest::addColumn<bool>("compact");
        QTest::newRow("compact") << true;
        QTest::newRow("high") << false;
    }

    void TestRowsAreHighEnoughForALargeFont()
    {
        QFETCH(const bool, compact);
        TestSettings().SetCompactRows(compact);
        const int usual = Table()->rowHeight(INFO_ROW);
        ChangeApplicationFont(Resized(mAppFont, 32));
        QVERIFY(Table()->rowHeight(INFO_ROW) >= QFontMetrics(mTheme->LogFont()).height());
        ChangeApplicationFont(mAppFont);
        QCOMPARE(Table()->rowHeight(INFO_ROW), usual);
    }

    void TestHighRowsKeepTheirHeightForASmallFont()
    {
        TestSettings().SetCompactRows(false);
        const int usual = Table()->rowHeight(INFO_ROW);
        ChangeApplicationFont(Resized(mAppFont, 6));
        QCOMPARE(Table()->rowHeight(INFO_ROW), usual);
    }

    void TestRowHeightFollowsTheStyle()
    {
        TestSettings().SetCompactRows(false);
        ChangeApplicationFont(Resized(mAppFont, 32));
        Table()->setStyle(&mHighRows);
        QCOMPARE(Table()->rowHeight(INFO_ROW), HighRowsStyle::ROW_HEIGHT);
        Table()->setStyle(nullptr);
        QVERIFY(Table()->rowHeight(INFO_ROW) < HighRowsStyle::ROW_HEIGHT);
    }

    void TestCompactRowsAreLowerAndGrowWithZoomAndFont()
    {
        const auto height = [this] { return Table()->rowHeight(INFO_ROW); };
        const auto letters = [this] { return QFontMetrics(mTheme->TableFont()).height(); };
        const int compact = height();
        QVERIFY(compact >= letters());
        TestSettings().SetCompactRows(false);
        QVERIFY(height() > compact);
        TestSettings().SetCompactRows(true);
        QCOMPARE(height(), compact);

        for (const int zoom : {50, 150, 300})
        {
            TestSettings().SetTableZoom(zoom);
            QVERIFY2(height() >= letters(), qPrintable(QString::number(zoom)));
            QCOMPARE(height() > compact, zoom > 100);
        }
        TestSettings().SetTableZoom(100);

        ChangeApplicationFont(Resized(mAppFont, 24));
        QVERIFY(height() > compact);
        QVERIFY(height() >= letters());
    }

    void TestChangingTheRowHeightKeepsTheRows()
    {
        QVERIFY(mTab->Open(Lines(200), QStringLiteral("long.jsonl")));
        QTRY_VERIFY(mTab->Model()->rowCount() >= 200);
        QScrollBar *const bar = Table()->verticalScrollBar();
        QTRY_VERIFY(bar->maximum() > 0);

        bar->setValue(Table()->verticalHeader()->sectionPosition(50));
        for (const bool compact : {false, true})
        {
            TestSettings().SetCompactRows(compact);
            QCoreApplication::processEvents();
            QCOMPARE(Table()->rowAt(0), 50);
        }
    }

    void TestChangingTheRowHeightKeepsALiveTailAtItsNewestRow()
    {
        QVERIFY(mTab->Follow(Lines(200)));
        QTRY_COMPARE(mTab->Model()->rowCount(), 200);
        QScrollBar *const bar = Table()->verticalScrollBar();
        QTRY_VERIFY(bar->maximum() > 0);
        // The window scrolls to new rows, and this tab has none.
        bar->setValue(bar->maximum());
        for (const bool compact : {false, true})
        {
            TestSettings().SetCompactRows(compact);
            QCoreApplication::processEvents();
            QCOMPARE(bar->value(), bar->maximum());
        }
    }

    void TestTheTableStaysAtTheSameRows()
    {
        QVERIFY(mTab->Open(Lines(200), QStringLiteral("long.jsonl")));
        QTRY_VERIFY(mTab->Model()->rowCount() >= 200);
        QScrollBar *const bar = Table()->verticalScrollBar();
        QTRY_VERIFY(bar->maximum() > 0);

        bar->setValue(Table()->verticalHeader()->sectionPosition(50));
        ChangeApplicationFont(Resized(mAppFont, 24));
        QCOMPARE(Table()->rowAt(0), 50);
        QCoreApplication::processEvents();
        QCOMPARE(Table()->rowAt(0), 50);

        bar->setValue(bar->maximum());
        ChangeApplicationFont(Resized(mAppFont, 32));
        QCoreApplication::processEvents();
        QCOMPARE(bar->value(), bar->maximum());
    }

    /** All rows fit at first, so the table is at both ends. A log that nobody follows then starts at its first row. */
    void TestAShortLogStaysAtItsFirstRow()
    {
        QVERIFY(mTab->Open(Lines(10), QStringLiteral("short.jsonl")));
        const QScrollBar *const bar = Table()->verticalScrollBar();
        // The height of a row depends on the platform, so the view grows by what is missing.
        const auto allRowsFit = [this, bar] {
            mTab->view.resize(mTab->view.width(), mTab->view.height() + bar->maximum());
            return bar->maximum() == 0;
        };
        QTRY_VERIFY(allRowsFit());
        ChangeApplicationFont(Resized(mAppFont, 32));
        QCoreApplication::processEvents();
        QVERIFY(bar->maximum() > 0);
        QCOMPARE(Table()->rowAt(0), 0);
    }

    void TestAShortLiveTailStaysAtItsNewestRow()
    {
        QVERIFY(mTab->Follow(Lines(10)));
        QTRY_COMPARE(mTab->Model()->rowCount(), 10);
        QVERIFY(mTab->view.FollowsNewest());
        const QScrollBar *const bar = Table()->verticalScrollBar();
        QTRY_COMPARE(bar->maximum(), 0);
        ChangeApplicationFont(Resized(mAppFont, 32));
        QCoreApplication::processEvents();
        QVERIFY(bar->maximum() > 0);
        QCOMPARE(bar->value(), bar->maximum());
    }

    void TestFixedWidthTextFollowsTheLogFont()
    {
        RegexTemplateRegistry templates(TestFolders().regexTemplates);
        const TestWindow window(&*mTheme, nullptr, &templates);
        QTemporaryDir dir;
        QFile file(dir.filePath(QStringLiteral("a.jsonl")));
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(LOG) > 0);
        file.close();
        window.Opener()->Open({file.fileName()});
        const auto *const tabs = window.findChild<SessionTabs *>();
        QTRY_COMPARE_WITH_TIMEOUT(tabs->ActiveSession()->Model()->rowCount(), 3, TestTab::TIMEOUT_MS);

        auto *const details = window.findChild<RecordDetailsController *>();
        details->ShowRow(tabs->ActiveView()->TableView()->model()->index(0, 0));
        details->OpenWindow(1);
        window.Trigger("actionRegexTemplates");

        const auto check = [&] {
            const QFont &expected = mTheme->LogFont();
            const auto shows = window.findChildren<QTableWidget *>(QStringLiteral("fieldsTable"));
            // The dock and the window.
            QCOMPARE(shows.size(), 2);
            for (const QTableWidget *const fields : shows)
            {
                QVERIFY(fields->rowCount() > 0);
                for (int row = 0; row < fields->rowCount(); ++row)
                {
                    QCOMPARE(fields->item(row, 1)->font().family(), expected.family());
                    QCOMPARE(fields->item(row, 1)->font().pointSize(), expected.pointSize());
                    QCOMPARE(fields->item(row, 0)->font().family(), mAppFont.family());
                }
            }
            QCOMPARE(window.findChildren<QWidget *>(QStringLiteral("rawJsonEdit")).size(), 2);
            constexpr std::array<const char *, 4> EDITS{
                "rawJsonEdit",
                "regexTemplatePatternEdit",
                "regexTemplateSampleLinesEdit",
                "regexTemplateHeaderAnchorEdit",
            };
            for (const char *const name : EDITS)
            {
                const auto edits = window.findChildren<QWidget *>(QLatin1String(name));
                QVERIFY(!edits.isEmpty());
                for (const QWidget *const edit : edits)
                {
                    QCOMPARE(edit->font().family(), expected.family());
                    QCOMPARE(edit->font().pointSize(), expected.pointSize());
                }
            }
        };
        check();
        ChangeApplicationFont(Resized(mAppFont, mAppFont.pointSize() + 7));
        check();

        // The editor blocks the program, so it reads the font when it opens.
        bool checked = false;
        QTimer::singleShot(0, this, [&] {
            auto *const editor = window.findChild<AdvancedFilterEditor *>();
            QVERIFY(editor != nullptr);
            const auto *const query = editor->findChild<QWidget *>(QStringLiteral("advancedFilterQueryEdit"));
            checked = query->font().family() == mTheme->LogFont().family() &&
                      query->font().pointSize() == mTheme->LogFont().pointSize() &&
                      query->minimumHeight() == 4 * QFontMetrics(query->font()).lineSpacing();
            editor->reject();
        });
        window.findChild<FilterController *>()->OpenAdvancedEditor();
        QVERIFY(checked);
    }

    void TestLogFontReachesEveryTabOfEveryWindow()
    {
        TestWindow first(&*mTheme);
        TestWindow second(&*mTheme);
        first.findChild<SessionTabs *>()->AddTab();
        QList<LogTableView *> tables = first.findChildren<LogTableView *>();
        QCOMPARE(tables.size(), 2);
        tables += second.findChildren<LogTableView *>();
        QCOMPARE(tables.size(), 3);

        ChangeApplicationFont(Resized(mAppFont, 30));
        const int height = QFontMetrics(mTheme->LogFont()).height();
        for (const LogTableView *const table : std::as_const(tables))
        {
            QVERIFY(table->verticalHeader()->defaultSectionSize() >= height);
        }
        // A tab that is opened later has it from the start.
        first.findChild<SessionTabs *>()->AddTab();
        for (const LogTableView *const table : first.findChildren<LogTableView *>())
        {
            QVERIFY(table->verticalHeader()->defaultSectionSize() >= height);
        }
    }

    void TestThemeFontIsUsedUntilTheUserChoosesOne()
    {
        const int size = mAppFont.pointSize() + 3;
        const QString family = mAppFont.family();
        WriteTheme(
            QStringLiteral("Own Font"), QStringLiteral(R"({"fontFamily": "%1", "fontSize": %2})").arg(family).arg(size)
        );
        WriteTheme(QStringLiteral("Own Size"), QStringLiteral(R"({"fontSize": %1})").arg(size));
        mTheme->ReloadAll();
        const auto check = [this](const QString &expectedFamily, int expectedSize) {
            QCOMPARE(mTheme->LogFont().family(), expectedFamily);
            QCOMPARE(mTheme->LogFont().pointSize(), expectedSize);
        };

        check(Included(), mAppFont.pointSize());
        TestSettings().SetTheme(QStringLiteral("Own Size"));
        check(Included(), size);
        TestSettings().SetTheme(QStringLiteral("Own Font"));
        check(family, size);
        TestSettings().SetLogFont({.kind = LogFontKind::Default, .family = {}, .pointSize = 20});
        check(family, 20);
        TestSettings().SetLogFont(Custom(Included()));
        check(Included(), size);
        TestSettings().SetLogFont(Custom(Included(), 20));
        check(Included(), 20);

        TestSettings().SetTheme(QStringLiteral("Light"));
        check(Included(), 20);
        TestSettings().SetLogFont({.kind = LogFontKind::Interface, .family = {}, .pointSize = 0});
        check(family, mAppFont.pointSize());
        TestSettings().SetLogFont({});
        check(Included(), mAppFont.pointSize());
    }

    void TestMissingFontFallsBackToRobotoMono()
    {
        const LogFontChoice missing = Custom(QStringLiteral("No Such Font"), 14);
        TestSettings().SetLogFont(missing);
        QCOMPARE(mTheme->LogFont().family(), Included());
        QCOMPARE(mTheme->LogFont().pointSize(), 14);
        QCOMPARE(TestSettings().LogFont(), missing);

        const PreferencesEditor editor(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
        QCOMPARE(FontList(editor)->currentText(), QStringLiteral("No Such Font (not installed)"));
        FontList(editor)->showPopup();
        FontList(editor)->hidePopup();
        QCOMPARE(FontList(editor)->currentText(), QStringLiteral("No Such Font (not installed)"));
    }

    void TestPreferencesCancelRestoresTheLogFont()
    {
        const LogFontChoice before = Custom(Included(), 11);
        TestSettings().SetLogFont(before);
        PreferencesEditor editor(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
        editor.show();
        auto *const size = editor.findChild<QSpinBox *>(QStringLiteral("logFontSizeSpin"));
        QCOMPARE(size->value(), 11);
        const auto change = [&] {
            Choose(editor, QStringLiteral("Same as Menus"));
            size->setValue(20);
        };

        change();
        // The open logs and the sample change at once.
        QCOMPARE(mTheme->LogFont().family(), mAppFont.family());
        QCOMPARE(mTheme->LogFont().pointSize(), 20);
        const auto *const sample = editor.findChild<QLabel *>(QStringLiteral("logFontSample"));
        QCOMPARE(sample->font().family(), mAppFont.family());
        QCOMPARE(sample->font().pointSize(), 20);
        editor.close();
        QCOMPARE(TestSettings().LogFont(), before);
        QCOMPARE(mTheme->LogFont().family(), Included());

        editor.UpdateFields();
        QCOMPARE(size->value(), 11);
        QCOMPARE(FontList(editor)->currentText(), Included());
        editor.show();
        change();
        // The lowest step is the size of the menus.
        size->setValue(size->minimum());
        QCOMPARE(size->text(), QStringLiteral("Automatic"));
        for (QPushButton *const button : editor.findChildren<QPushButton *>())
        {
            if (button->text() == QStringLiteral("OK"))
            {
                button->click();
            }
        }
        const LogFontChoice sameAsMenus{.kind = LogFontKind::Interface, .family = {}, .pointSize = 0};
        QCOMPARE(TestSettings().LogFont(), sameAsMenus);
    }

    void TestFontListHasTheIncludedFont()
    {
        PreferencesEditor editor(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
        QComboBox *const list = FontList(editor);
        // Measuring all fonts takes a while, so that waits until the user opens the list.
        QCOMPARE(list->count(), 2);
        QCOMPARE(list->itemText(0), QStringLiteral("Default (Roboto Mono)"));
        QCOMPARE(list->itemText(1), QStringLiteral("Same as Menus"));
        QCOMPARE(list->currentIndex(), 0);
        list->showPopup();
        list->hidePopup();
        QCOMPARE(list->itemText(0), QStringLiteral("Default (Roboto Mono)"));
        QCOMPARE(list->currentIndex(), 0);
        QVERIFY(list->findText(Included()) >= 2);
        QCOMPARE(TestSettings().LogFont(), LogFontChoice{});

        const int fixedWidth = list->count();
        for (int i = 2; i < fixedWidth; ++i)
        {
            QVERIFY2(
                QFontDatabase::writingSystems(list->itemText(i)).contains(QFontDatabase::Latin),
                qPrintable(list->itemText(i))
            );
        }
        editor.findChild<QCheckBox *>(QStringLiteral("logFontShowAllCheck"))->click();
        QVERIFY(list->count() >= fixedWidth);
        QVERIFY(list->findText(Included()) >= 2);
    }

    void TestTheFontListWorksWithTheKeyboardAndTheWheel()
    {
        {
            PreferencesEditor editor(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
            editor.show();
            QComboBox *const list = FontList(editor);
            QCOMPARE(list->count(), 2);
            QTest::keyClick(list, Qt::Key_End);
            // The last font of the system, not the last of the two entries from before the fonts were looked up.
            QVERIFY(list->count() > 2);
            QCOMPARE(list->currentIndex(), list->count() - 1);
            QCOMPARE(TestSettings().LogFont(), Custom(list->currentText()));
        }
        QCOMPARE(TestSettings().LogFont(), LogFontChoice{});

        PreferencesEditor editor(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
        editor.show();
        QComboBox *const list = FontList(editor);
        const QPointF center = QRectF(list->rect()).center();
        QWheelEvent wheel(
            center,
            list->mapToGlobal(center),
            QPoint(),
            QPoint(0, -120),
            Qt::NoButton,
            Qt::NoModifier,
            Qt::NoScrollPhase,
            /*inverted=*/false
        );
        QApplication::sendEvent(list, &wheel);
        QVERIFY(list->count() > 2);
    }

    void TestDefaultEntryNamesTheFontOfTheTheme()
    {
        WriteTheme(QStringLiteral("Own Font"), QStringLiteral(R"({"fontFamily": "Courier New"})"));
        mTheme->ReloadAll();
        const PreferencesEditor editor(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
        QCOMPARE(FontList(editor)->itemText(0), QStringLiteral("Default (Roboto Mono)"));
        TestSettings().SetTheme(QStringLiteral("Own Font"));
        QCOMPARE(FontList(editor)->itemText(0), QStringLiteral("Default (Courier New, from the theme)"));
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCOMPARE(FontList(editor)->itemText(0), QStringLiteral("Default (Roboto Mono)"));
    }

    void TestChosenFontStaysInTheList()
    {
        PreferencesEditor editor(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
        auto *const showAll = editor.findChild<QCheckBox *>(QStringLiteral("logFontShowAllCheck"));
        QComboBox *const list = FontList(editor);
        list->showPopup();
        list->hidePopup();
        QStringList fixedWidth;
        for (int i = 0; i < list->count(); ++i)
        {
            fixedWidth.append(list->itemText(i));
        }
        showAll->click();
        QString other;
        for (int i = 2; i < list->count() && other.isEmpty(); ++i)
        {
            if (!fixedWidth.contains(list->itemText(i)))
            {
                other = list->itemText(i);
            }
        }
        if (other.isEmpty())
        {
            QSKIP("All fonts of this system are fixed-width");
        }
        Choose(editor, other);
        QCOMPARE(mTheme->LogFont().family(), other);
        showAll->click();
        QCOMPARE(list->currentText(), other);
        QCOMPARE(list->count(), fixedWidth.size() + 1);
        QCOMPARE(TestSettings().LogFont(), Custom(other));
    }

    void TestAutomaticSizeCanBeInPixels()
    {
        QFont font = mAppFont;
        font.setPixelSize(21);
        ChangeApplicationFont(font);
        QCOMPARE(mTheme->LogFont().family(), Included());
        QCOMPARE(mTheme->LogFont().pixelSize(), 21);
    }

    void TestAutomaticSizeFollowsTheDesktopFont()
    {
        const TestWindow window(&*mTheme);
        const int size = mAppFont.pointSize() + 5;
        QApplication::setFont(Resized(mAppFont, size));
        QTRY_COMPARE(mTheme->LogFont().pointSize(), size);
        // The next theme must not bring back the old font.
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCOMPARE(QApplication::font().pointSize(), size);
        QCOMPARE(mTheme->LogFont().pointSize(), size);
    }

    /** Such a theme leaves the font to the desktop, so a new font of the desktop counts with it too. */
    void TestAThemeWithAnEmptyFontFollowsTheDesktopFont()
    {
        WriteTheme(QStringLiteral("Empty Font"), QStringLiteral(R"({"fontFamily": "", "fontSize": 0})"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("Empty Font"));
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Empty Font"));
        QCOMPARE(mTheme->LogFont().family(), Included());

        const int size = mAppFont.pointSize() + 5;
        ChangeApplicationFont(Resized(mAppFont, size));
        QCOMPARE(mTheme->LogFont().pointSize(), size);
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCOMPARE(QApplication::font().pointSize(), size);
        QCOMPARE(mTheme->LogFont().pointSize(), size);
    }
};

QTEST_MAIN(LogFontTest)
#include "log_font_test.moc"
