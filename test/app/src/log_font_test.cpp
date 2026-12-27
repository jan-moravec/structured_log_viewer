/** Tests for the font of the log text: which one is used, and that everything that shows log text follows it. */

#include "dialogs/advanced_filter_editor.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "settings/regex_template_registry.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"
#include "theme/log_font.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/overview_rail_widget.hpp"
#include "window/filter_controller.hpp"
#include "window/record_details.hpp"
#include "window/session_opener.hpp"
#include "window/session_tabs.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/support/theme.hpp>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QFontMetrics>
#include <QHash>
#include <QHeaderView>
#include <QList>
#include <QProxyStyle>
#include <QRawFont>
#include <QScrollBar>
#include <QStyleOptionViewItem>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <optional>
#include <utility>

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

QFont Resized(QFont font, int pointSize)
{
    font.setPointSize(pointSize);
    return font;
}

void WriteTheme(const QString &name, const QString &app)
{
    QFile file(ThemeControl::UserThemesDir().filePath(name + QStringLiteral(".json")));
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
        mTheme->FollowApplicationFont();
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
    std::optional<TestTab> mTab;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        const QDir themes = ThemeControl::UserThemesDir();
        for (const QString &file : themes.entryList({QStringLiteral("*.json")}, QDir::Files))
        {
            QVERIFY(QFile::remove(themes.filePath(file)));
        }
        mAppFont = QApplication::font();
        TestSettings().SetTheme(QStringLiteral("Light"));
        mTheme.emplace(TestSettings());
        mTab.emplace(&*mTheme);
        QVERIFY(mTab->Open(LOG));
        mTab->view.resize(1000, 400);
        mTab->view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&mTab->view));
    }

    void cleanup()
    {
        mTab.reset();
        mTheme.reset();
        QApplication::setFont(mAppFont);
    }

    void TestCellsUseRobotoMono()
    {
        Table()->setStyle(&mRecorder);
        Table()->viewport()->grab();
        const QFont font = mRecorder.FontOf(INFO_ROW);
        QCOMPARE(PaintedFamily(font), QStringLiteral("Roboto Mono"));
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

        Table()->setStyle(&mRecorder);
        Table()->viewport()->grab();
        for (const int row : {FATAL_ROW, HIGHLIGHTED_ROW})
        {
            const QFont font = mRecorder.FontOf(row);
            QVERIFY(font.bold());
            QCOMPARE(PaintedFamily(font), QStringLiteral("Roboto Mono"));
            QCOMPARE(font.pointSizeF(), mAppFont.pointSizeF());
        }
        QVERIFY(mRecorder.FontOf(HIGHLIGHTED_ROW).italic());
        QVERIFY(!mRecorder.FontOf(INFO_ROW).bold());
    }

    void TestLigaturesAreOff()
    {
#if QT_VERSION < QT_VERSION_CHECK(6, 7, 0)
        QSKIP("This version of Qt cannot turn them off");
#else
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
#endif
    }

    void TestOnlyTheCellsUseTheLogFont()
    {
        const int rail = mTab->view.OverviewRail()->sizeHint().width();
        ChangeApplicationFont(Resized(mAppFont, 9));
        // The start card and the overview rail use the font of the table.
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

    void TestRowsAreHighEnoughForALargeFont()
    {
        const int usual = Table()->rowHeight(INFO_ROW);
        ChangeApplicationFont(Resized(mAppFont, 6));
        QCOMPARE(Table()->rowHeight(INFO_ROW), usual);
        ChangeApplicationFont(Resized(mAppFont, 32));
        QVERIFY(Table()->rowHeight(INFO_ROW) >= QFontMetrics(mTheme->LogFont()).height());
        ChangeApplicationFont(mAppFont);
        QCOMPARE(Table()->rowHeight(INFO_ROW), usual);
    }

    void TestRowHeightFollowsTheStyle()
    {
        ChangeApplicationFont(Resized(mAppFont, 32));
        Table()->setStyle(&mHighRows);
        QCOMPARE(Table()->rowHeight(INFO_ROW), HighRowsStyle::ROW_HEIGHT);
        Table()->setStyle(nullptr);
        QVERIFY(Table()->rowHeight(INFO_ROW) < HighRowsStyle::ROW_HEIGHT);
    }

    void TestTheTableStaysAtTheSameRows()
    {
        QByteArray lines;
        for (int i = 0; i < 200; ++i)
        {
            lines += R"({"msg": "line"})"
                     "\n";
        }
        QVERIFY(mTab->Append(QStringLiteral("long.jsonl"), lines));
        QVERIFY(mTab->Open({}, QStringLiteral("long.jsonl")));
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

    void TestFixedWidthTextFollowsTheLogFont()
    {
        RegexTemplateRegistry templates;
        const TestWindow window(&*mTheme, nullptr, &templates);
        QTemporaryDir dir;
        QFile file(dir.filePath(QStringLiteral("a.jsonl")));
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(LOG) > 0);
        file.close();
        window.Opener()->Open({file.fileName()}, SessionOpener::Mode::Replace);
        const auto *const tabs = window.findChild<SessionTabs *>();
        QTRY_COMPARE_WITH_TIMEOUT(tabs->ActiveSession()->Model()->rowCount(), 3, TestTab::TIMEOUT_MS);

        auto *const details = window.findChild<RecordDetails *>();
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
            for (const char *const name :
                 {"rawJsonEdit",
                  "regexTemplatePatternEdit",
                  "regexTemplateSampleLinesEdit",
                  "regexTemplateHeaderAnchorEdit"})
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

    void TestThemeFontWinsOverRobotoMono()
    {
        const int size = mAppFont.pointSize() + 3;
        const QString family = mAppFont.family();
        WriteTheme(
            QStringLiteral("Own Font"), QStringLiteral(R"({"fontFamily": "%1", "fontSize": %2})").arg(family).arg(size)
        );
        WriteTheme(QStringLiteral("Own Size"), QStringLiteral(R"({"fontSize": %1})").arg(size));
        mTheme->ReloadAll();

        TestSettings().SetTheme(QStringLiteral("Own Font"));
        QCOMPARE(mTheme->LogFont().family(), family);
        QCOMPARE(mTheme->LogFont().pointSize(), size);
        TestSettings().SetTheme(QStringLiteral("Own Size"));
        QCOMPARE(mTheme->LogFont().family(), QStringLiteral("Roboto Mono"));
        QCOMPARE(mTheme->LogFont().pointSize(), size);
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCOMPARE(mTheme->LogFont().family(), QStringLiteral("Roboto Mono"));
        QCOMPARE(mTheme->LogFont().pointSize(), mAppFont.pointSize());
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
};

QTEST_MAIN(LogFontTest)
#include "log_font_test.moc"
