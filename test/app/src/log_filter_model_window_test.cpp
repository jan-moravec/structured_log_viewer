#include "apptest_support.hpp"
#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/row_actions.hpp"
#include "condition_fields.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "filter_conditions.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "support/qstring_path.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "views/column_view.hpp"
#include "views/find_bar.hpp"
#include "views/goto_navigator.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QAbstractItemDelegate>
#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QDataStream>
#include <QDateEdit>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGroupBox>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QListView>
#include <QListWidget>
#include <QListWidgetItem>
#include <QLocalSocket>
#include <QLockFile>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalSpy>
#include <QSortFilterProxyModel>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimeEdit>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUuid>
#include <QVariant>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

namespace
{

/// The `level` texts of the rows that @p rows lets through, in view order.
QStringList ShownLevels(const LogFilterModel &rows, int column)
{
    QStringList levels;
    for (int row = 0; row < rows.rowCount(); ++row)
    {
        levels.append(rows.index(row, column).data(Qt::DisplayRole).toString());
    }
    return levels;
}

/** Shows only the rows with one of the values. */
void SubmitEnumFilter(MainWindow *window, int column, const QStringList &values)
{
    SetFilter(window->ActiveSession(), QStringLiteral("level-stream-filter"), column, Values(values));
    QCoreApplication::processEvents();
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class LogFilterModelWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // A column that mixes booleans and numbers is decided as Any. A saved numeric filter on it does not wait for a
    // type that will never come.
    void TestSavedNumericFilterDroppedOnMixedColumn()
    {
        QStringList lines;
        lines.reserve(300);
        for (int i = 0; i < 300; ++i)
        {
            lines.append(i % 2 == 0 ? QStringLiteral(R"({"flag": true})") : QStringLiteral(R"({"flag": 1})"));
        }
        const TempJsonFile fixture(lines);

        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");
        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY2(finishedSpy.count() > 0 || finishedSpy.wait(60000), "streamingFinished must arrive");

        const int flagCol = ColumnByHeader(*model, QStringLiteral("flag"));
        QVERIFY2(flagCol >= 0, "flag column must exist");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(flagCol)].type, loglib::ColumnType::Any);
        QVERIFY(!model->Table().IsAwaitingDetection(static_cast<size_t>(flagCol)));
        const QString tooltip = model->headerData(flagCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(tooltip.contains(QStringLiteral("type: Any (mixed values)")), qPrintable(tooltip));

        SetFilter(mWindow->ActiveSession(), QStringLiteral("number"), flagCol, loglib::NumberCondition{.min = 0.0});
        mWindow->findChild<FilterController *>()->EditFilter(QStringLiteral("number"));
        QVERIFY(mWindow->ActiveSession()->Filters().ById().empty());

        for (QWidget *widget : QApplication::topLevelWidgets())
        {
            if (auto *editor = qobject_cast<FilterEditor *>(widget))
            {
                editor->close();
            }
        }
    }

    // The bitset fast path and the string fallback must accept the same
    // rows on an enum-encoded column.
    void TestEnumFilterRuleFastPathMatchesFallbackPath()
    {
        // 4 levels rotated; selecting 2 gives a 50% pass rate.
        const QStringList levels{
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
        };
        constexpr int FIXTURE_LINES = 320;
        QStringList lines;
        lines.reserve(FIXTURE_LINES);
        for (int i = 0; i < FIXTURE_LINES; ++i)
        {
            lines.append(QStringLiteral(R"({"category": "%1", "n": %2})").arg(levels[i % levels.size()]).arg(i));
        }
        const TempJsonFile fixture(lines);

        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QVERIFY(run.model->StreamingErrors().empty());

        const int levelCol = ColumnByHeader(*run.model, QStringLiteral("category"));
        QVERIFY2(levelCol >= 0, "level column must exist");
        const auto &columns = run.model->Layout().Columns();
        QCOMPARE(columns[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Enumeration);

        const loglib::EnumDictionary *dictionary = nullptr;
        QVERIFY(!columns[static_cast<size_t>(levelCol)].keys.empty());
        const loglib::KeyId canonicalKeyId =
            run.model->Table().Keys().Find(columns[static_cast<size_t>(levelCol)].keys.front());
        QVERIFY(canonicalKeyId != loglib::INVALID_KEY_ID);
        dictionary = run.model->Table().EnumDictionaries().Find(canonicalKeyId);
        QVERIFY2(dictionary != nullptr, "the enum-encoded column must have a dictionary");

        const std::vector<std::string> selectedHolders = {"info", "warn"};
        std::vector<std::string_view> selectedViews;
        selectedViews.reserve(selectedHolders.size());
        for (const auto &v : selectedHolders)
        {
            selectedViews.emplace_back(v);
        }
        const loglib::EnumRowPredicate fastRule(static_cast<size_t>(levelCol), selectedViews, dictionary);
        const loglib::EnumRowPredicate fallbackRule(
            static_cast<size_t>(levelCol), selectedViews, /*dictionary=*/nullptr
        );

        const int rows = run.model->rowCount();
        QCOMPARE(rows, FIXTURE_LINES);

        int matchedRows = 0;
        const loglib::LogTable &table = run.model->Table();
        for (int row = 0; row < rows; ++row)
        {
            const auto r = static_cast<size_t>(row);
            const bool fast = fastRule.MatchesRow(table, r);
            const bool fallback = fallbackRule.MatchesRow(table, r);

            QVERIFY2(
                fast == fallback,
                qPrintable(QStringLiteral("row %1: fast=%2 vs fallback=%3").arg(row).arg(fast).arg(fallback))
            );
            if (fast)
            {
                ++matchedRows;
            }
        }

        QCOMPARE(matchedRows, FIXTURE_LINES / 2);

        // Every enum-encoded row exposes `EnumValueRole`.
        for (int row = 0; row < rows; ++row)
        {
            const QVariant enumId =
                run.model->data(run.model->index(row, levelCol), LogModelItemDataRole::EnumValueRole);
            QVERIFY2(
                enumId.isValid(),
                qPrintable(QStringLiteral("row %1: EnumValueRole must be valid post-promotion").arg(row))
            );
        }
    }

    // Regression: after a demote, `MainWindow::enumColumnsChanged`
    // must rebuild every active enum filter so the predicate
    // falls back to its string-set path. A cached
    // "fully-resolved" snapshot would let a stale armed predicate
    // hide every row (post-demote `EnumValueIdAt` returns nullopt).
    // A `Type::Level -> String` demote in the middle of a session must
    // keep a level filter working. The filter holds the level name and
    // the column holds plain text, in any spelling of the level.
    void TestLevelFilterWorksAfterDemoteToString()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        // Cap of 3 lets batch 1 promote to Level (dict size 2). Batch 2
        // adds three new distinct values, trips the cap, demotes to String.
        constexpr uint16_t TEST_CAP = 3;
        model->Table().SetEnumValueCap(TEST_CAP);

        loglib::KeyIndex &keys = model->Table().Keys();
        const auto makeLine = [&](const std::string &value) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.emplace_back(keys.GetOrInsert("level"), loglib::LogValue(value));
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };

        // Batch 1: 2x `info` + 1x `warn` promotes through Enumeration
        // to Level (`IsLogLevelKey` match + canonical dict entries).
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("level");
            batch.lines.push_back(makeLine("info"));
            batch.lines.push_back(makeLine("info"));
            batch.lines.push_back(makeLine("warn"));
            model->AppendBatch(std::move(batch));
        }

        const int levelCol = ColumnByHeader(*model, QStringLiteral("level"));
        QVERIFY2(levelCol >= 0, "level column must exist after promotion");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Level);

        // Submit `Info` through FilterEditor. Only the two `info`
        // rows out of three should survive.
        const QString filterId = QStringLiteral("level-demote-translation");
        SetFilter(mWindow->ActiveSession(), filterId, levelCol, Values({QStringLiteral("Info")}));
        QCoreApplication::processEvents();

        const LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel proxy");
        QCOMPARE(filterModel->rowCount(), 2);

        // Batch 2: three new values overflow the cap, column demotes
        // to String.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 4;
            batch.lines.push_back(makeLine("error"));
            batch.lines.push_back(makeLine("debug"));
            batch.lines.push_back(makeLine("trace"));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::String);

        QCOMPARE(ShownLevels(*filterModel, levelCol), (QStringList{QStringLiteral("info"), QStringLiteral("info")}));

        // A spelling that first arrives as plain text matches too.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 7;
            batch.lines.push_back(makeLine("INFO"));
            batch.lines.push_back(makeLine("warn"));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();
        QCOMPARE(filterModel->rowCount(), 3);

        model->EndStreaming(false);
    }

    // A live stream can take the Level type away from a column and give it
    // back. A level filter must keep matching the same rows.
    void TestLevelFilterFollowsTypeToEnumerationAndBack()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"info", "INFO", "warn"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        SubmitEnumFilter(mWindow, stream.Column(), {QStringLiteral("Info")});
        const LogFilterModel *rows = mWindow->ActiveSession()->FilterProxy();
        QCOMPARE(rows->rowCount(), 2);

        stream.Append({"access", "audit", "info", "warn"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QCOMPARE(
            ShownLevels(*rows, stream.Column()),
            (QStringList{QStringLiteral("info"), QStringLiteral("INFO"), QStringLiteral("info")})
        );

        // The filter still stands for the level, so a new spelling matches.
        stream.Append({"INF", "warn"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QCOMPARE(rows->rowCount(), 4);

        stream.Append(std::vector<std::string>(300, "info"));
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        QCOMPARE(rows->rowCount(), 304);
        stream.Append({"inf", "warn"});
        QCOMPARE(rows->rowCount(), 305);
        model->EndStreaming(false);
    }

    // A filter on a level that no row had yet must not start to show every
    // row when the column becomes an enumeration.
    void TestFilterOnUnseenLevelStaysEmptyAfterTypeChange()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"info", "warn", "info"});
        SubmitEnumFilter(mWindow, stream.Column(), {QStringLiteral("Fatal")});
        const LogFilterModel *rows = mWindow->ActiveSession()->FilterProxy();
        QCOMPARE(rows->rowCount(), 0);

        stream.Append({"access", "audit"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QCOMPARE(rows->rowCount(), 0);

        stream.Append(std::vector<std::string>(300, "info"));
        stream.Append({"fatal"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        QCOMPARE(rows->rowCount(), 1);
        model->EndStreaming(false);
    }

    // A filter on another column can hold a level name as plain text. It must
    // keep that text when the level column changes its type.
    void TestFilterOnOtherColumnKeepsItsValuesOnTypeChange()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"info", "INFO", "warn"});
        const int msgColumn = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY(msgColumn >= 0);
        SubmitEnumFilter(mWindow, stream.Column(), {QStringLiteral("Info")});
        SetFilter(mWindow->ActiveSession(), QStringLiteral("msg-filter"), msgColumn, Values({QStringLiteral("Info")}));

        const auto valuesOf = [this](const std::string &filterId) {
            return std::get<loglib::EnumerationCondition>(
                       mWindow->ActiveSession()->Filters().ById().at(filterId).condition.test
            )
                .values;
        };
        stream.Append({"access", "audit"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QCOMPARE(valuesOf("level-stream-filter"), std::vector<std::string>{"Info"});
        QCOMPARE(valuesOf("msg-filter"), std::vector<std::string>{"Info"});
        model->EndStreaming(false);
    }

    // The conditions inside an advanced expression name levels too.
    void TestAdvancedLevelFilterFollowsTypeChange()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"info", "error", "warn"});
        const auto parsed = loglib::ParseQuery("level IN [Error] OR level IN [Fatal]", loglib::TimeZoneContext{});
        QVERIFY(parsed.has_value());
        mWindow->ActiveSession()->Filters().SetExpression(*parsed);
        QCoreApplication::processEvents();
        const LogFilterModel *rows = mWindow->ActiveSession()->FilterProxy();
        QCOMPARE(rows->rowCount(), 1);

        stream.Append({"access", "audit", "error"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QCOMPARE(ShownLevels(*rows, stream.Column()), (QStringList{QStringLiteral("error"), QStringLiteral("error")}));

        std::vector<std::string> clean(300, "info");
        clean.insert(clean.end(), {"ERROR", "fatal"});
        stream.Append(clean);
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        QCOMPARE(rows->rowCount(), 4);
        model->EndStreaming(false);
    }

    // A stream can start with words that are no levels. An advanced level
    // filter must find the levels that come later, in any spelling.
    void TestAdvancedLevelFilterWorksBeforeColumnIsLevel()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"access", "audit"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        const auto parsed = loglib::ParseQuery("level IN [Error]", loglib::TimeZoneContext{});
        QVERIFY(parsed.has_value());
        mWindow->ActiveSession()->Filters().SetExpression(*parsed);
        QCoreApplication::processEvents();
        const LogFilterModel *rows = mWindow->ActiveSession()->FilterProxy();
        QCOMPARE(rows->rowCount(), 0);

        stream.Append({"error"});
        stream.Append({"ERROR"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QCOMPARE(ShownLevels(*rows, stream.Column()), (QStringList{QStringLiteral("error"), QStringLiteral("ERROR")}));
        model->EndStreaming(false);
    }

    // The value list of an enumeration offers each spelling on its own, so a
    // ticked spelling must not bring in the others.
    void TestTickedEnumerationValueMatchesOnlyItsSpelling()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"access", "audit", "info"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        SubmitEnumFilter(mWindow, stream.Column(), {QStringLiteral("info")});
        const LogFilterModel *rows = mWindow->ActiveSession()->FilterProxy();
        QCOMPARE(rows->rowCount(), 1);

        stream.Append({"INFO", "info"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QCOMPARE(ShownLevels(*rows, stream.Column()), (QStringList{QStringLiteral("info"), QStringLiteral("info")}));

        const auto &saved = std::get<loglib::EnumerationCondition>(
            mWindow->ActiveSession()->Filters().ById().at("level-stream-filter").condition.test
        );
        QVERIFY(saved.exactValues);
        FilterEditor editor(*model, QStringLiteral("exact-editor"), Services().theme);
        editor.Load(
            {.columnKeys = model->Layout().Columns()[static_cast<std::size_t>(stream.Column())].keys, .test = saved}
        );
        QCOMPARE(TickedValues(editor), QStringList{QStringLiteral("info")});
        model->EndStreaming(false);
    }

    // A filter on a value that is no level must survive the change to Level.
    void TestFilterOnOtherValueSurvivesChangeToLevel()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"access", "audit", "info"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        SubmitEnumFilter(mWindow, stream.Column(), {QStringLiteral("access")});
        const LogFilterModel *rows = mWindow->ActiveSession()->FilterProxy();
        QCOMPARE(rows->rowCount(), 1);

        stream.Append(std::vector<std::string>(300, "info"));
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        QCOMPARE(ShownLevels(*rows, stream.Column()), QStringList{QStringLiteral("access")});
        model->EndStreaming(false);
    }

    // Levels sort by severity and enumerations by text, so a sorted view must
    // follow the type of the column.
    void TestSortedLevelColumnFollowsTypeChange()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"warn", "error", "info"});
        LogFilterModel *rows = mWindow->ActiveSession()->FilterProxy();
        rows->sort(stream.Column(), Qt::AscendingOrder);
        QCOMPARE(
            ShownLevels(*rows, stream.Column()),
            (QStringList{QStringLiteral("info"), QStringLiteral("warn"), QStringLiteral("error")})
        );

        stream.Append({"access", "audit"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QCOMPARE(
            ShownLevels(*rows, stream.Column()),
            (QStringList{
                QStringLiteral("access"),
                QStringLiteral("audit"),
                QStringLiteral("error"),
                QStringLiteral("info"),
                QStringLiteral("warn")
            })
        );

        stream.Append(std::vector<std::string>(300, "info"));
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        QStringList levels = ShownLevels(*rows, stream.Column());
        QCOMPARE(levels.size(), 305);
        levels.removeIf([](const QString &level) { return level.startsWith(QLatin1Char('a')); });
        QCOMPARE(levels.first(), QStringLiteral("info"));
        QCOMPARE(levels.at(levels.size() - 2), QStringLiteral("warn"));
        QCOMPARE(levels.last(), QStringLiteral("error"));
        model->EndStreaming(false);
    }

    // The overview rail and the histogram count rows per level, so both must
    // drop the counts with the type and count again when it returns.
    void TestRailAndHistogramFollowLevelTypeChange()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"info", "warn", "error"});
        OverviewRailModel rail(mWindow->ActiveSession()->FilterProxy(), model, /*anchors=*/nullptr);
        rail.SetBucketCount(1);
        const HistogramModel histogram(model, /*anchors=*/nullptr);
        const auto rowsWithoutLevel = [&rail] {
            rail.RebuildNow();
            return rail.Buckets().front().levels.counts[static_cast<size_t>(loglib::LogLevel::Unknown)];
        };
        QCOMPARE(rowsWithoutLevel(), 0U);
        QCOMPARE(histogram.LevelColumnIndex(), stream.Column());

        stream.Append({"access", "audit"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QCOMPARE(rowsWithoutLevel(), 5U);
        QCOMPARE(histogram.LevelColumnIndex(), -1);

        stream.Append(std::vector<std::string>(300, "info"));
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        QCOMPARE(rowsWithoutLevel(), 2U);
        QCOMPARE(histogram.LevelColumnIndex(), stream.Column());
        model->EndStreaming(false);
    }

    // A stream keeps running in a background tab, so its filter must follow
    // the type there too.
    void TestLevelFilterFollowsTypeInBackgroundTab()
    {
        LogSession *session = mWindow->Tabs()->SessionAt(0);
        QVERIFY(session != nullptr);
        LevelStream stream(*session->Model());
        stream.Append({"info", "warn", "info"});
        SubmitEnumFilter(mWindow, stream.Column(), {QStringLiteral("Info")});
        const LogFilterModel *rows = session->FilterProxy();
        QCOMPARE(rows->rowCount(), 2);

        mWindow->Tabs()->AddTab();
        QVERIFY(mWindow->ActiveSession()->FilterProxy() != rows);
        stream.Append({"access", "audit"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QCOMPARE(rows->rowCount(), 2);

        stream.Append(std::vector<std::string>(300, "info"));
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        QCOMPARE(rows->rowCount(), 302);
        session->Model()->EndStreaming(false);
    }

    // The same changes in a real live tail, where the parser thread decides
    // which rows arrive together.
    void TestTailedFileChangesLevelTypeAndBack()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("app.log"));
        int second = 0;
        const auto append = [&](const std::string &level, int count) {
            std::ofstream file(path.toStdString(), std::ios::binary | std::ios::app);
            for (int i = 0; i < count; ++i, ++second)
            {
                file << std::format(
                            R"({{"msg":"m{0}","time":"2026-01-01T{1:02}:{2:02}:{3:02}Z","level":"{4}"}})",
                            second,
                            second / 3600,
                            second / 60 % 60,
                            second % 60,
                            level
                        )
                     << '\n';
            }
        };
        append("info", 3);
        append("error", 1);

        mWindow->ActiveSession()->Loader()->OpenLiveTail(path);
        LogModel *model = mWindow->ActiveSession()->Model();
        const LogFilterModel *rows = mWindow->ActiveSession()->FilterProxy();
        const auto levelType = [&] {
            const int column = ColumnByHeader(*model, QStringLiteral("level"));
            return column < 0 ? loglib::ColumnType::Any : model->Layout().Columns()[static_cast<size_t>(column)].type;
        };
        QVERIFY(WaitUntilProcessingEvents([&]() { return model->rowCount() == 4; }));
        QCOMPARE(levelType(), loglib::ColumnType::Level);
        const int levelColumn = ColumnByHeader(*model, QStringLiteral("level"));
        QCOMPARE(levelColumn, 1);
        SubmitEnumFilter(mWindow, levelColumn, {QStringLiteral("Error")});
        QCOMPARE(rows->rowCount(), 1);

        append("access", 20);
        append("audit", 20);
        append("error", 1);
        QVERIFY(WaitUntilProcessingEvents([&]() { return model->rowCount() == 45; }));
        QCOMPARE(levelType(), loglib::ColumnType::Enumeration);
        QCOMPARE(ColumnByHeader(*model, QStringLiteral("level")), levelColumn);
        QCOMPARE(ShownLevels(*rows, levelColumn), (QStringList{QStringLiteral("error"), QStringLiteral("error")}));

        append("info", 5000);
        append("ERROR", 1);
        QVERIFY(WaitUntilProcessingEvents([&]() { return model->rowCount() == 5046; }));
        QCOMPARE(levelType(), loglib::ColumnType::Level);
        QCOMPARE(ColumnByHeader(*model, QStringLiteral("level")), levelColumn);
        QCOMPARE(rows->rowCount(), 3);

        // A live tail never finishes by itself; leave no worker for the next slot.
        model->StopAndKeepRows();
        QCoreApplication::processEvents();
    }

    void TestEnumFilterRebuiltAfterDemote()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        // Two-batch path (mirrors `TestEnumColumnsChangedFiresOnDemote`):
        // batch 2 must trip the cap, so we feed `AppendBatch` directly.
        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        constexpr uint16_t TEST_CAP = 2;
        model->Table().SetEnumValueCap(TEST_CAP);

        loglib::KeyIndex &keys = model->Table().Keys();
        const auto makeLine = [&](const std::string &value) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.emplace_back(keys.GetOrInsert("category"), loglib::LogValue(value));
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };

        // Batch 1: two "info" rows promote `level`. Dict size 1;
        // predicate built against it observes `mAllResolved == true`.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("category");
            batch.lines.push_back(makeLine("info"));
            batch.lines.push_back(makeLine("info"));
            model->AppendBatch(std::move(batch));
        }

        const int levelCol = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(levelCol >= 0, "level column must exist after promotion");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Enumeration);

        // Install an enum filter selecting the one resolved value via
        // `FilterEnumSubmitted` (the FilterEditor slot).
        const QString filterId = QStringLiteral("post-demote-rebuild");
        SetFilter(mWindow->ActiveSession(), filterId, levelCol, Values({QStringLiteral("info")}));
        QCoreApplication::processEvents();

        const LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel proxy");
        QCOMPARE(filterModel->rowCount(), 2); // both info rows visible

        // Batch 2: "warn" fits, "error" overflows -> demote to String.
        // `Find` returns nullptr, `EnumFilterFullyResolved` is false,
        // and the slot rebuilds the predicate.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 3;
            batch.lines.push_back(makeLine("warn"));
            batch.lines.push_back(makeLine("error"));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::String);

        // Rebuilt predicate has no dictionary, so the string-set
        // fallback runs against the demoted column's string slots:
        // both "info" rows match; "warn" / "error" do not.
        QCOMPARE(filterModel->rowCount(), 2);

        // Confirm the visible rows are the "info" ones.
        const int levelColInProxy = levelCol; // proxy preserves column layout
        for (int i = 0; i < filterModel->rowCount(); ++i)
        {
            const QModelIndex idx = filterModel->index(i, levelColInProxy);
            QCOMPARE(idx.data(Qt::DisplayRole).toString(), QStringLiteral("info"));
        }

        model->EndStreaming(false);
    }

    // Regression: a column reorder needs no invalidation hook. The
    // proxy keeps the ordering until the next sort, and a sort on the
    // moved column builds the ordering for its new index.
    void TestOrderingSurvivesColumnsMoved()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        // Two-column fixture where "category" promotes to enum (one
        // batch -- 200 lines is below the streaming threshold).
        const QStringList levels{
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
        };
        QStringList lines;
        lines.reserve(200);
        for (int i = 0; i < 200; ++i)
        {
            lines.append(QStringLiteral(R"({"category": "%1", "msg": "m%2"})").arg(levels[i % levels.size()]).arg(i));
        }
        const TempJsonFile fixture(lines);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY2(finishedSpy.count() > 0 || finishedSpy.wait(60000), "streamingFinished must arrive");

        const int levelCol = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(levelCol >= 0, "level column must exist");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Enumeration);

        LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel proxy");

        // Warm the rank cache: sort by the enum column.
        filterModel->sort(levelCol, Qt::AscendingOrder);
        QCoreApplication::processEvents();

        // Reorder columns; the ordering stays until the next sort.
        QVERIFY2(model->columnCount() >= 2, "fixture must have at least two columns");
        const QSignalSpy columnsMovedSpy(model, &QAbstractItemModel::columnsMoved);
        // Pin the proxy-level forwarding contract too: `LogFilterModel`
        // must forward `columnsMoved` so downstream views see the
        // bracketed structural change during a streaming session
        // late-promoted a `Type::Time` column. Post-fix the proxy
        // forwards begin/endMoveColumns through to the view.
        const QSignalSpy filterColumnsAboutToBeMovedSpy(filterModel, &QAbstractItemModel::columnsAboutToBeMoved);
        const QSignalSpy filterColumnsMovedSpy(filterModel, &QAbstractItemModel::columnsMoved);
        QVERIFY(columnsMovedSpy.isValid());
        QVERIFY(filterColumnsAboutToBeMovedSpy.isValid());
        QVERIFY(filterColumnsMovedSpy.isValid());
        const int src = (levelCol == 0) ? 1 : 0;
        const int dest = (levelCol == 0) ? 0 : 1;
        QVERIFY2(model->MoveColumn(src, dest), "MoveColumn must succeed");
        QCoreApplication::processEvents();
        QVERIFY2(columnsMovedSpy.count() >= 1, "MoveColumn must emit columnsMoved");
        QVERIFY2(
            filterColumnsAboutToBeMovedSpy.count() >= 1,
            "LogFilterModel must forward columnsAboutToBeMoved from its source"
        );
        QVERIFY2(filterColumnsMovedSpy.count() >= 1, "LogFilterModel must forward columnsMoved from its source");

        // Re-sort against the column's new position. The proxy
        // tracks the sort column in source-coords, so a reorder
        // shifts what that index points at -- we re-issue `sort()`.
        // The re-sort builds an ordering for the new column index.
        const int levelColAfter = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(levelColAfter >= 0, "level column must still exist after the move");
        filterModel->sort(levelColAfter, Qt::AscendingOrder);
        QCoreApplication::processEvents();

        QStringList sortedLevelsAfter;
        sortedLevelsAfter.reserve(filterModel->rowCount());
        for (int i = 0; i < filterModel->rowCount(); ++i)
        {
            sortedLevelsAfter.append(filterModel->index(i, levelColAfter).data(Qt::DisplayRole).toString());
        }
        // Ascending alphabetical: debug < error < info < warn (50 of each).
        QCOMPARE(sortedLevelsAfter.front(), QStringLiteral("debug"));
        QCOMPARE(sortedLevelsAfter.back(), QStringLiteral("warn"));
        for (int i = 1; i < sortedLevelsAfter.size(); ++i)
        {
            QVERIFY2(
                sortedLevelsAfter[i - 1] <= sortedLevelsAfter[i],
                qPrintable(QStringLiteral("rows out of order: %1 > %2 at index %3")
                               .arg(sortedLevelsAfter[i - 1])
                               .arg(sortedLevelsAfter[i])
                               .arg(i))
            );
        }

        model->EndStreaming(false);
    }

    // `LogModel::MoveColumn` rotates columns at the source level and
    // remaps `LogFilter::row` for every persisted filter through the
    // manager. The proxy chain forwards the move; the in-memory
    // `MainWindow::mFilters` map is updated by `OnHeaderSectionMoved`
    // when the move was initiated from a header drag, but a direct
    // `LogModel::MoveColumn` call only updates the lib-side
    // configuration. This test pins the lib-side remap on the
    // `LogConfiguration::filters` vector that `Save` would persist.
    void TestMoveColumnRemapsConfigurationFilters()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int columnCount = model->columnCount();
        QVERIFY2(columnCount >= 2, "fixture must yield at least two columns");

        // Seed a saved filter on `level`. The public `AddFilter`
        // path opens an editor, so write through Save / Load instead
        // (the manager only exposes a const `Configuration()`).
        loglib::LogConfiguration configuration{.columns = model->Layout().Columns()};
        // Bind by column keys so the leaf survives column moves
        // without any remap step.
        QVERIFY(std::cmp_less(static_cast<size_t>(levelCol), configuration.columns.size()));
        const std::vector<std::string> levelKeys = configuration.columns[static_cast<size_t>(levelCol)].keys;
        loglib::FilterExpression::And andRoot;
        loglib::FilterExpression leafExpr;
        leafExpr.node = loglib::FilterExpression::Leaf{
            loglib::FilterCondition{.columnKeys = levelKeys, .test = loglib::EnumerationCondition{.values = {"info"}}},
        };
        andRoot.children.push_back(std::move(leafExpr));
        configuration.view.expression.node = std::move(andRoot);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString path = tempDir.filePath(QStringLiteral("with-filter.json"));
        loglib::SaveConfiguration(configuration, path.toStdString(), loglib::SaveScope::Full);
        model->Reset();
        mWindow->UseConfiguration(path);
        QCoreApplication::processEvents();

        const int levelAfterReload = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(levelAfterReload >= 0, "level column must reload");

        auto extractSoleLeafKeys = [](const loglib::FilterExpression &expr) -> std::vector<std::string> {
            const auto *asAnd = std::get_if<loglib::FilterExpression::And>(&expr.node);
            if (asAnd == nullptr || asAnd->children.size() != 1)
            {
                return {};
            }
            const auto *leaf = std::get_if<loglib::FilterExpression::Leaf>(&asAnd->children[0].node);
            return leaf != nullptr ? leaf->condition.columnKeys : std::vector<std::string>{};
        };

        QCOMPARE(extractSoleLeafKeys(mWindow->ActiveSession()->View().expression), levelKeys);

        // Move `level`; the leaf's `columnKeys` stay the same, but
        // resolving them now yields the new column index.
        const int src = levelAfterReload;
        const int dest = (src == 0) ? model->columnCount() - 1 : 0;
        QVERIFY(src != dest);
        QVERIFY2(model->MoveColumn(src, dest), "MoveColumn must succeed");
        QCoreApplication::processEvents();

        QCOMPARE(extractSoleLeafKeys(mWindow->ActiveSession()->View().expression), levelKeys);
        QCOMPARE(ColumnByHeader(*model, QStringLiteral("category")), dest);
    }

    // Regression: an implicit source-side move (e.g. the streaming
    // timestamp bubble in `LogModel::AppendBatch`) used to leave
    // the runtime `mFilters` map pointing at the pre-move indices,
    // which `Save` would then mirror back over the lib-rotated
    // wire format and drop on next load. The fix wires
    // `OnSourceColumnsMoved` to `LogModel::columnsMoved`. This
    // exercises the slot through `LogModel::MoveColumn`, which
    // emits the same payload the bubble path does.
    void TestSourceColumnMoveRemapsRuntimeFilters()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int columnCount = model->columnCount();
        QVERIFY2(columnCount >= 2, "fixture must yield at least two columns");

        // Install an enum filter on `level` via the production
        // `FilterEnumSubmitted` slot so both stores populate through
        // the supported entry point.
        const QString filterId = QStringLiteral("bubble-remap");
        SetFilter(mWindow->ActiveSession(), filterId, levelCol, Values({QStringLiteral("info")}));
        QCoreApplication::processEvents();

        const std::string filterKey = filterId.toStdString();
        QVERIFY2(
            mWindow->ActiveSession()->Filters().ById().contains(filterKey), "filter must land in mFilters after submit"
        );
        const std::vector<std::string> expectedKeys = model->Layout().Columns()[static_cast<size_t>(levelCol)].keys;
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().at(filterKey).condition.columnKeys, expectedKeys);

        // Bypass `OnHeaderSectionMoved` and emit `columnsMoved`
        // directly via `LogModel::MoveColumn` -- the streaming
        // bubble path runs the same code synchronously inside
        // `endMoveColumns()`.
        const int src = levelCol;
        const int dest = (src == 0) ? columnCount - 1 : 0;
        QVERIFY(src != dest);
        QVERIFY2(model->MoveColumn(src, dest), "MoveColumn must succeed");
        QCoreApplication::processEvents();

        // Runtime map and wire-format expression both survive the
        // move unchanged; the leaf still binds by keys.
        QVERIFY2(
            mWindow->ActiveSession()->Filters().ById().contains(filterKey), "filter must survive the source-side move"
        );
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().at(filterKey).condition.columnKeys, expectedKeys);
        const auto &loadedExpr = mWindow->ActiveSession()->View().expression;
        const auto *loadedAnd = std::get_if<loglib::FilterExpression::And>(&loadedExpr.node);
        QVERIFY(loadedAnd != nullptr);
        QCOMPARE(loadedAnd->children.size(), static_cast<size_t>(1));
        const auto *loadedLeaf = std::get_if<loglib::FilterExpression::Leaf>(&loadedAnd->children[0].node);
        QVERIFY(loadedLeaf != nullptr);
        QCOMPARE(loadedLeaf->condition.columnKeys, expectedKeys);

        // The rule still targets `level`, so the proxy
        // should keep matching rows visible. A stale `row` would
        // silently zero this out.
        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(tableView != nullptr);
        const QAbstractItemModel *proxy = tableView->model();
        QVERIFY(proxy != nullptr);
        QVERIFY2(proxy->rowCount() > 0, "filter on level=info must keep at least one row visible after the move");
    }

    // Regression: the query grammar types `category:info` as a
    // `String` / `Contains` leaf whatever the column's type is, and
    // that matches correctly at runtime because
    // `TextRowPredicate` compares the *formatted* value.
    // But `ApplyAdvancedFilterResult` used to extract every top-level
    // Leaf into `mFilters`, and `ValidateFilterAgainstColumns`
    // rejects a String leaf on an Enumeration column (the simple
    // editor is type-driven and cannot load one). The clause worked
    // for the rest of the session and was then dropped on the next
    // load with a "column type changed" notice -- the query silently
    // lost a term between sessions. Leaves the simple editor can't
    // represent must stay in the Advanced subtree instead.
    void TestAdvancedStringLeafOnEnumColumnSurvivesReload()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        const auto &columns = model->Layout().Columns();
        const auto levelType = columns[static_cast<size_t>(levelCol)].type;
        QVERIFY2(
            levelType == loglib::ColumnType::Enumeration || levelType == loglib::ColumnType::Level,
            "precondition: streaming must have promoted the level column to an enum-like type"
        );
        const std::vector<std::string> levelKeys = columns[static_cast<size_t>(levelCol)].keys;
        const std::vector<std::string> msgKeys = columns[static_cast<size_t>(msgCol)].keys;

        // What `category:info AND msg:m1` parses to: two String
        // leaves, but only the one on the String column is
        // representable in simple mode.
        std::vector<loglib::FilterExpression> andChildren;
        andChildren.push_back(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = levelKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "info"},
                }
            )
        );
        andChildren.push_back(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"},
                }
            )
        );
        mWindow->ActiveSession()->Filters().SetExpression(loglib::MakeAnd(std::move(andChildren)));
        QCoreApplication::processEvents();

        // Only the `msg` leaf reaches the simple surface.
        QCOMPARE(static_cast<int>(mWindow->ActiveSession()->Filters().ById().size()), 1);
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().begin()->second.condition.columnKeys, msgKeys);

        const auto findEnumStringLeaf = [&levelKeys](const loglib::FilterExpression &expression) {
            const auto leaves = AllLeavesOf(expression);
            return std::ranges::any_of(leaves, [&levelKeys](const loglib::FilterCondition &rule) {
                const auto *text = std::get_if<loglib::TextCondition>(&rule.test);
                return text != nullptr && rule.columnKeys == levelKeys && text->pattern == "info";
            });
        };
        QVERIFY2(
            findEnumStringLeaf(mWindow->ActiveSession()->View().expression),
            "the un-representable leaf must stay on the wire expression"
        );

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString savedPath = savedDir.filePath(QStringLiteral("string-on-enum.json"));
        mWindow->ActiveSession()->SaveToFile(savedPath, loglib::SaveScope::Full);

        mWindow->ActiveSession()->Filters().Clear();
        QCoreApplication::processEvents();

        mWindow->UseConfiguration(savedPath);
        QCoreApplication::processEvents();

        QVERIFY(TestPrompts().Messages().isEmpty());
        QVERIFY2(
            findEnumStringLeaf(mWindow->ActiveSession()->View().expression),
            "a String leaf on an enum column must survive Save/Load instead of being dropped"
        );
        // The representable sibling still round-trips into simple mode.
        QCOMPARE(static_cast<int>(mWindow->ActiveSession()->Filters().ById().size()), 1);
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().begin()->second.condition.columnKeys, msgKeys);
    }

    // Regression: the query parser records exactly one column key
    // per leaf (the identifier the user typed), but real columns
    // often carry an alias vector -- e.g. a `svc` column configured
    // as `keys = {"svc", "service", "svcname"}` so any of those
    // JSON fields feed the same logical column. Simple-mode leaves
    // built via the FilterEditor bind the *full* alias vector so
    // the rule survives future edits (rename, alias drop). Before
    // the fix, `ApplyAdvancedFilterResult` extracted the parser's
    // single-key binding verbatim into `mFilters`, silently
    // narrowing the rule to the typed alias only. Now the
    // extractor promotes each leaf's `columnKeys` to the resolved
    // column's canonical vector, matching what the FilterEditor
    // would install.
    void TestAdvancedFilterExtractionPromotesToFullColumnKeys()
    {
        // Seed a config with a single multi-key `svc` column so
        // the promotion is observable. Loading through
        // the loader mirrors the on-disk load
        // path used by the production entry point.
        loglib::LogConfiguration cfg;
        loglib::Column svcCol;
        svcCol.header = "svc";
        svcCol.keys = {"svc", "service", "svcname"};
        svcCol.printFormat = "{}";
        svcCol.type = loglib::ColumnType::String;
        svcCol.parseFormats = {};
        cfg.columns.push_back(svcCol);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString cfgPath = tempDir.filePath(QStringLiteral("multi-key.json"));
        loglib::SaveConfiguration(cfg, cfgPath.toStdString(), loglib::SaveScope::Full);
        mWindow->ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(cfgPath)), cfgPath
        );
        QCoreApplication::processEvents();

        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");
        const int svcColIndex = ColumnByHeader(*model, QStringLiteral("svc"));
        QVERIFY2(svcColIndex >= 0, "svc column must exist after configuration load");
        const auto &svcColumn = model->Layout().Columns()[static_cast<size_t>(svcColIndex)];
        QCOMPARE(static_cast<int>(svcColumn.keys.size()), 3);

        // Parse `svc:auth` -- ParseQuery emits a single-key
        // binding matching the identifier the user typed.
        auto parsed = loglib::ParseQuery("svc:auth", TestTimeZone());
        QVERIFY2(parsed.has_value(), "ParseQuery must accept a well-formed simple leaf");
        const auto *parsedLeaf = std::get_if<loglib::FilterExpression::Leaf>(&parsed->node);
        QVERIFY2(parsedLeaf != nullptr, "parsed root must be a Leaf");
        QCOMPARE(static_cast<int>(parsedLeaf->condition.columnKeys.size()), 1);
        QCOMPARE(QString::fromStdString(parsedLeaf->condition.columnKeys.front()), QStringLiteral("svc"));

        mWindow->ActiveSession()->Filters().SetExpression(std::move(*parsed));
        QCoreApplication::processEvents();

        // One extracted simple leaf; its `columnKeys` now covers
        // the full alias vector, not just the typed alias.
        QCOMPARE(static_cast<int>(mWindow->ActiveSession()->Filters().ById().size()), 1);
        const auto &extracted = mWindow->ActiveSession()->Filters().ById().begin()->second;
        QCOMPARE(static_cast<int>(extracted.condition.columnKeys.size()), 3);
        QCOMPARE(QString::fromStdString(extracted.condition.columnKeys[0]), QStringLiteral("svc"));
        QCOMPARE(QString::fromStdString(extracted.condition.columnKeys[1]), QStringLiteral("service"));
        QCOMPARE(QString::fromStdString(extracted.condition.columnKeys[2]), QStringLiteral("svcname"));

        // Mirror consistency: the persisted expression carries
        // the same promoted key set, so a follow-up load / mirror
        // won't silently narrow the rule.
        const auto &mirrored = mWindow->ActiveSession()->View().expression;
        const auto *mirroredAnd = std::get_if<loglib::FilterExpression::And>(&mirrored.node);
        QVERIFY2(mirroredAnd != nullptr, "mirror wraps a single leaf in And so it survives future mirrors");
        QCOMPARE(static_cast<int>(mirroredAnd->children.size()), 1);
        const auto *mirroredLeaf = std::get_if<loglib::FilterExpression::Leaf>(&mirroredAnd->children.front().node);
        QVERIFY2(mirroredLeaf != nullptr, "mirrored child must be the promoted Leaf");
        QCOMPARE(static_cast<int>(mirroredLeaf->condition.columnKeys.size()), 3);
    }

    // Regression: `CurrentOrdering` self-heals when the live dictionary
    // has grown or its address changed since the cached rank was
    // built. Production also has a `MainWindow` invalidation tick;
    // this test wires the proxy directly (no `MainWindow`) so the
    // self-heal is the only defence.
    void TestOrderingSelfHealsOnDictionaryGrowth()
    {
        LogModel model(Services().theme);
        RowOrderProxyModel rowOrder(model);
        LogFilterModel filterModel(rowOrder);

        // Direct `AppendBatch` driving. Stream mode needs
        // `BeginStreaming` first; an empty fixture satisfies it.
        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model.BeginStreamingForSyncTest(std::move(fileSource));

        loglib::KeyIndex &keys = model.Table().Keys();
        const auto makeLine = [&](const std::string &value) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.emplace_back(keys.GetOrInsert("category"), loglib::LogValue(value));
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };

        // Batch 1: dict_v1 = {"info" -> 0, "warn" -> 1}.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("category");
            batch.lines.push_back(makeLine("info"));
            batch.lines.push_back(makeLine("warn"));
            model.AppendBatch(std::move(batch));
        }

        const int levelCol = ColumnByHeader(model, QStringLiteral("category"));
        QVERIFY2(levelCol >= 0, "level column must exist after promotion");
        QCOMPARE(model.Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Enumeration);

        // Warm the cache.
        filterModel.sort(levelCol, Qt::AscendingOrder);

        // Snapshot pre-growth order. Without the self-heal, ids past
        // the cached bitset all collide at the past-the-end rank.
        QStringList orderedBeforeGrowth;
        orderedBeforeGrowth.reserve(filterModel.rowCount());
        for (int i = 0; i < filterModel.rowCount(); ++i)
        {
            orderedBeforeGrowth.append(filterModel.index(i, levelCol).data(Qt::DisplayRole).toString());
        }
        QCOMPARE(orderedBeforeGrowth, (QStringList{QStringLiteral("info"), QStringLiteral("warn")}));

        // Batch 2: dictionary grows from 2 to 4 entries; cached rank
        // is now too small.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 3;
            batch.lines.push_back(makeLine("error"));
            batch.lines.push_back(makeLine("debug"));
            model.AppendBatch(std::move(batch));
        }
        const loglib::KeyId levelKey = keys.Find("category");
        QVERIFY(levelKey != loglib::INVALID_KEY_ID);
        const loglib::EnumDictionary *dict = model.Table().EnumDictionaries().Find(levelKey);
        QVERIFY2(dict != nullptr, "level dictionary must still exist after batch 2");
        QCOMPARE(static_cast<int>(dict->Size()), 4);

        // Re-sort. `rank.DictSize() < live.Size()` trips and
        // `CurrentOrdering` rebuilds; the cache stays at one row (same
        // `KeyId`) but its `mIdToRank` now covers all 4 ids.
        filterModel.sort(levelCol, Qt::AscendingOrder);

        QStringList orderedAfterGrowth;
        orderedAfterGrowth.reserve(filterModel.rowCount());
        for (int i = 0; i < filterModel.rowCount(); ++i)
        {
            orderedAfterGrowth.append(filterModel.index(i, levelCol).data(Qt::DisplayRole).toString());
        }
        // Alphabetical: debug < error < info < warn. Without the
        // self-heal, "debug" / "error" would tie at past-the-end and
        // appear at the tail in source order.
        QCOMPARE(
            orderedAfterGrowth,
            (QStringList{
                QStringLiteral("debug"), QStringLiteral("error"), QStringLiteral("info"), QStringLiteral("warn")
            })
        );

        model.EndStreaming(false);
    }

    void TestEnumFilterUpgradesToFastPathOnColumnPromotion()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");
        auto *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel");

        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::KeyIndex &keys = model->Table().Keys();
        const auto makeLine = [&](const std::string &value) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.emplace_back(keys.GetOrInsert("mycol"), loglib::LogValue(value));
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };

        // Batch 1: one row keeps `mycol` below
        // ENUM_PROMOTION_MIN_ROWS (== 2), so the column stays a
        // candidate (`Type::Any + autoDetect`) and
        // `ResolveEnumDictionary` returns nullptr at filter-install
        // time.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("mycol");
            batch.lines.push_back(makeLine("alpha"));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        const int col = ColumnByHeader(*model, QStringLiteral("mycol"));
        QVERIFY2(col >= 0, "mycol column must exist after the first batch");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(col)].type, loglib::ColumnType::Any);
        QVERIFY(model->Layout().Columns()[static_cast<size_t>(col)].autoDetect);

        // Install an enum filter while the column is still a candidate:
        // predicate built with `dictionary = nullptr`, only the slow
        // string-set fallback path is available.
        const QString filterId = QStringLiteral("upgrade-on-promote");
        SetFilter(mWindow->ActiveSession(), filterId, col, Values({QStringLiteral("alpha")}));
        QCoreApplication::processEvents();
        QCOMPARE(filterModel->rowCount(), 1); // matched via the string-set fallback.

        // Spy after install so only post-install rebuilds count. The
        // only `layoutChanged` path on `LogFilterModel` is
        // `RebuildAcceptedRows` (via `SetFilterRules` / sort), so
        // any post-promote emission means `UpdateFilters` re-armed
        // the predicate.
        const QSignalSpy layoutChangedSpy(filterModel, &QAbstractItemModel::layoutChanged);
        QVERIFY(layoutChangedSpy.isValid());
        const QSignalSpy enumChangedSpy(model, &LogModel::enumColumnsChanged);
        QVERIFY(enumChangedSpy.isValid());

        // Batch 2: a second row pushes `presenceCount` to 2 and
        // trips streaming promotion. The slot must rebuild the
        // predicate to upgrade it to the bitset path.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 2;
            batch.lines.push_back(makeLine("alpha"));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(col)].type, loglib::ColumnType::Enumeration);
        bool sawPromoted = false;
        for (const auto &args : enumChangedSpy)
        {
            if (args.at(0).value<EnumColumnsChangeReason>() == EnumColumnsChangeReason::Promoted)
            {
                sawPromoted = true;
                break;
            }
        }
        QVERIFY2(sawPromoted, "promotion batch must emit a `Promoted` reason");

        QVERIFY2(
            layoutChangedSpy.count() >= 1,
            qPrintable(QStringLiteral(
                           "filter must be rebuilt on Promoted to upgrade to the fast path; "
                           "expected layoutChanged >= 1, got %1"
            )
                           .arg(layoutChangedSpy.count()))
        );

        // Sanity: the rebuilt fast-path predicate still matches both rows.
        QCOMPARE(filterModel->rowCount(), 2);

        model->EndStreaming(false);
    }

    // `enumColumnsChanged(Promoted, columnIndex)` only rebuilds
    // filters that target the promoted column.
    void TestEnumPromotedOnUnrelatedColumnDoesNotRebuildFilters()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");
        auto *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel");

        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::KeyIndex &keys = model->Table().Keys();
        const auto makeColARow = [&](const std::string &value) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.emplace_back(keys.GetOrInsert("colA"), loglib::LogValue(value));
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };
        const auto makeColBRow = [&](const std::string &value) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.emplace_back(keys.GetOrInsert("colB"), loglib::LogValue(value));
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };

        // Batch 1: promote colA to Enumeration via the streaming
        // threshold (`presenceCount >= 2`). colB doesn't appear so
        // it stays a candidate (`Type::Any + autoDetect`) until
        // batch 2 introduces it.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("colA");
            batch.lines.push_back(makeColARow("alpha"));
            batch.lines.push_back(makeColARow("alpha"));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        const int colA = ColumnByHeader(*model, QStringLiteral("colA"));
        QVERIFY2(colA >= 0, "colA must exist after batch 1");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(colA)].type, loglib::ColumnType::Enumeration);

        // Install an enum filter on colA only. Predicate is built
        // with the live dictionary so it's already on the fast path.
        const QString filterId = QStringLiteral("scoped-promote-test");
        SetFilter(mWindow->ActiveSession(), filterId, colA, Values({QStringLiteral("alpha")}));
        QCoreApplication::processEvents();

        // Spy after install so only post-install rebuilds count.
        const QSignalSpy layoutChangedSpy(filterModel, &QAbstractItemModel::layoutChanged);
        QVERIFY(layoutChangedSpy.isValid());

        // Batch 2: introduce colB with 2 same-value rows so it
        // promotes via the streaming threshold. colA does not
        // appear in this batch so its dictionary is untouched.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 3;
            batch.newKeys.emplace_back("colB");
            batch.lines.push_back(makeColBRow("x"));
            batch.lines.push_back(makeColBRow("x"));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        const int colB = ColumnByHeader(*model, QStringLiteral("colB"));
        QVERIFY2(colB >= 0, "colB must exist after batch 2");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(colB)].type, loglib::ColumnType::Enumeration);
        QVERIFY2(colA != colB, "colA and colB must be distinct columns for the scoping test");

        // The filter on colA must NOT have been rebuilt. The only
        // `layoutChanged` source on `LogFilterModel` is
        // `RebuildAcceptedRows` (via `SetFilterRules`), so a count
        // of 0 confirms the slot short-circuited.
        QVERIFY2(
            layoutChangedSpy.count() == 0,
            qPrintable(
                QStringLiteral(
                    "filter on colA must not be rebuilt when an unrelated column promotes; got layoutChanged count %1"
                )
                    .arg(layoutChangedSpy.count())
            )
        );

        model->EndStreaming(false);
    }

    // Companion to the bare-Leaf case above: an Advanced commit whose
    // root is `And{[Leaf, Leaf, Or{...}]}` must extract the Leaves
    // into `mFilters` and keep only the Or subtree as the
    // non-Leaf remainder, so the Filters-menu entry count matches
    // the extracted-leaf count and Mirror preserves the Or on a
    // follow-up edit.
    void TestAdvancedFilterMixedTreeExtractsFilters()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;
        const std::vector<std::string> levelKeys = model->Layout().Columns()[static_cast<size_t>(levelCol)].keys;

        // Build `msg:m1 AND msg:m2 AND (msg:m3 OR msg:m4)` -- two
        // representable-as-simple leaves plus one non-Leaf child.
        loglib::FilterExpression leafM1 = loglib::MakeLeaf(
            loglib::FilterCondition{
                .columnKeys = msgKeys,
                .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"},
            }
        );
        loglib::FilterExpression leafM2 = loglib::MakeLeaf(
            loglib::FilterCondition{
                .columnKeys = msgKeys,
                .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m2"},
            }
        );
        std::vector<loglib::FilterExpression> orChildren;
        orChildren.push_back(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m3"},
                }
            )
        );
        orChildren.push_back(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m4"},
                }
            )
        );
        loglib::FilterExpression orNode = loglib::MakeOr(std::move(orChildren));
        std::vector<loglib::FilterExpression> andChildren;
        andChildren.push_back(std::move(leafM1));
        andChildren.push_back(std::move(leafM2));
        andChildren.push_back(std::move(orNode));

        mWindow->ActiveSession()->Filters().SetExpression(loglib::MakeAnd(std::move(andChildren)));
        QCoreApplication::processEvents();

        // Two Filters-menu entries (the extracted Leaves); the Or
        // stays under the wire as a non-Leaf child.
        QCOMPARE(static_cast<int>(mWindow->ActiveSession()->Filters().ById().size()), 2);

        const auto &current = mWindow->ActiveSession()->View().expression;
        const auto *asAnd = std::get_if<loglib::FilterExpression::And>(&current.node);
        QVERIFY2(asAnd != nullptr, "root must be And after Advanced commit of a mixed tree");
        QCOMPARE(static_cast<int>(asAnd->children.size()), 3);
        int seenLeaves = 0;
        int seenOr = 0;
        for (const auto &child : asAnd->children)
        {
            if (std::holds_alternative<loglib::FilterExpression::Leaf>(child.node))
            {
                ++seenLeaves;
            }
            else if (std::holds_alternative<loglib::FilterExpression::Or>(child.node))
            {
                ++seenOr;
            }
        }
        QCOMPARE(seenLeaves, 2);
        QCOMPARE(seenOr, 1);
    }

    // A column with both a type mismatch AND an active filter
    // shows both sections in the tooltip, but the warning glyph
    // wins the single decoration slot. Verified by snapshotting
    // the icon pixmap with and without the warning active.
    void TestHeaderWarningAndFilterCoexistInTooltip()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("hf-coexist"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m7"}
        );
        QCoreApplication::processEvents();
        const QVariant funnelOnlyVariant = model->headerData(msgCol, Qt::Horizontal, Qt::DecorationRole);
        QVERIFY(funnelOnlyVariant.canConvert<QIcon>());
        const auto funnelOnly = funnelOnlyVariant.value<QIcon>();
        QVERIFY2(!funnelOnly.isNull(), "filter-only decoration must be the funnel icon");
        const QImage funnelOnlyImage = funnelOnly.pixmap(16, 16).toImage();

        model->Table().SetColumnType(static_cast<size_t>(msgCol), loglib::ColumnType::Integer, false);
        model->RefreshColumnHealth();
        QCoreApplication::processEvents();

        const QVariant combinedVariant = model->headerData(msgCol, Qt::Horizontal, Qt::DecorationRole);
        QVERIFY(combinedVariant.canConvert<QIcon>());
        const auto combined = combinedVariant.value<QIcon>();
        QVERIFY2(!combined.isNull(), "warning+filter decoration must still be non-null");

        const QImage combinedImage = combined.pixmap(16, 16).toImage();
        // Warning precedence: the painted glyph must have switched
        // from the funnel to the warning icon. Comparing pixmaps
        // (not QIcons) avoids cache-key flakiness.
        QVERIFY2(combinedImage != funnelOnlyImage, "warning must replace funnel decoration when both conditions apply");

        const QString tooltip = model->headerData(msgCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(
            tooltip.contains(QStringLiteral("Filters:")),
            "tooltip must keep the Filters section even when the warning is active"
        );
        QVERIFY2(
            tooltip.contains(QStringLiteral("do not match the configured type")),
            "tooltip must include the type-mismatch warning section"
        );
    }

    // String filters match the user-visible (one-line, simplified)
    // text, not the raw bytes with embedded `\n`. All four match
    // modes share one path.
    void TestStringFilterMatchesDisplayedTextForMultilineValues()
    {
        // Two rows: one matches, one doesn't, so we know the filter
        // is doing work (not just accepting everything).
        const QStringList lines{
            QStringLiteral(R"({"msg": "line1\nline2"})"),
            QStringLiteral(R"({"msg": "other"})"),
        };
        const TempJsonFile fixture(lines);

        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY2(finishedSpy.count() > 0 || finishedSpy.wait(60000), "streamingFinished must arrive");
        QCOMPARE(model->rowCount(), 2);

        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist");

        // Pin the bug's precondition: stored value still has the
        // real newline. `SortRole` would already simplify it, so we
        // pull raw bytes via `LogTable::ValueAt`.
        const loglib::LogValue raw = model->Table().ValueAt(0, static_cast<size_t>(msgCol));
        QVERIFY2(
            std::holds_alternative<std::string_view>(raw) || std::holds_alternative<std::string>(raw),
            "fixture row must store the msg as a string slot so the matcher hits the string branch"
        );
        const std::string_view rawView = std::holds_alternative<std::string_view>(raw)
                                             ? std::get<std::string_view>(raw)
                                             : std::string_view(std::get<std::string>(raw));
        QVERIFY2(rawView.contains('\n'), "fixture must keep the embedded newline so the bug's precondition holds");

        // Displayed text is the simplified one-line form.
        const QString displayed = model->index(0, msgCol).data(Qt::DisplayRole).toString();
        QCOMPARE(displayed, QStringLiteral("line1 line2"));

        const LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel proxy");

        const auto submitFilter = [&](const QString &filterId, const QString &pattern, loglib::TextMatch match) {
            SetFilter(
                mWindow->ActiveSession(),
                filterId,
                msgCol,
                loglib::TextCondition{.match = match, .pattern = pattern.toStdString()}
            );
            QCoreApplication::processEvents();
        };

        const auto clearFilter = [&](const QString &filterId) {
            mWindow->ActiveSession()->Filters().Remove(filterId.toStdString());
            QCoreApplication::processEvents();
            QCOMPARE(filterModel->rowCount(), 2);
        };

        // Contains: needle matches the displayed (simplified) text.
        submitFilter(QStringLiteral("contains-displayed"), QStringLiteral("line1 line2"), loglib::TextMatch::Contains);
        QCOMPARE(filterModel->rowCount(), 1);
        clearFilter(QStringLiteral("contains-displayed"));

        // Exactly: full simplified value.
        submitFilter(QStringLiteral("exact-displayed"), QStringLiteral("line1 line2"), loglib::TextMatch::Exactly);
        QCOMPARE(filterModel->rowCount(), 1);
        clearFilter(QStringLiteral("exact-displayed"));

        // RegularExpression: `^line1 line2$` only spans the simplified
        // form -- `^...$` without `MultilineOption` won't span a `\n`.
        submitFilter(
            QStringLiteral("regex-displayed"), QStringLiteral("^line1 line2$"), loglib::TextMatch::RegularExpression
        );
        QCOMPARE(filterModel->rowCount(), 1);
        clearFilter(QStringLiteral("regex-displayed"));

        // Wildcard: Qt-flavoured `line1 *2` only matches the
        // simplified single-line form.
        submitFilter(QStringLiteral("wildcard-displayed"), QStringLiteral("line1 *2"), loglib::TextMatch::Wildcard);
        QCOMPARE(filterModel->rowCount(), 1);
        clearFilter(QStringLiteral("wildcard-displayed"));

        model->EndStreaming(false);
    }

    // Regression: an enum filter installed while the column is still
    // `Type::Any + autoDetect` builds with `dictionary = nullptr` and
    // runs the slow string-set fallback. On auto-promote,
    // `enumColumnsChanged(Promoted)` must rebuild the predicate so
    // it picks up the bitset hot path -- gating the rebuild on
    // `!EnumFilterFullyResolved` would skip it as soon as the new
    // dictionary contained every selected value. The observable
    // is a
    // `LogFilterModel::layoutChanged` from `UpdateFilters` after the
    // `Promoted` signal.
    void TestNumericRangeFilterFiltersToBoundedRange()
    {
        // Stream into `mWindow`'s own model so the live filter pipeline
        // applies. `RunStreaming` builds a detached model and is not
        // wired to `mWindow->ActiveSession()->FilterProxy()`.
        constexpr int FIXTURE_LINES = 100;
        QStringList lines;
        lines.reserve(FIXTURE_LINES);
        for (int i = 0; i < FIXTURE_LINES; ++i)
        {
            lines.append(QStringLiteral(R"({"value": %1})").arg(i));
        }
        const TempJsonFile fixture(lines);

        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY2(finishedSpy.count() > 0 || finishedSpy.wait(60000), "streamingFinished must arrive");
        QCOMPARE(model->rowCount(), FIXTURE_LINES);

        const int valueCol = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY2(valueCol >= 0, "value column must exist");
        const auto &columns = model->Layout().Columns();
        QCOMPARE(columns[static_cast<size_t>(valueCol)].type, loglib::ColumnType::Integer);

        const QString filterId = QStringLiteral("numeric-range");
        SetFilter(mWindow->ActiveSession(), filterId, valueCol, loglib::NumberCondition{.min = 20.0, .max = 40.0});
        QCoreApplication::processEvents();

        const LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(filterModel != nullptr);
        QCOMPARE(filterModel->rowCount(), 21); // 20..40 inclusive

        model->EndStreaming(false);
    }

    void TestBooleanFilterFiltersByPickedSide()
    {
        constexpr int FIXTURE_LINES = 80;
        QStringList lines;
        lines.reserve(FIXTURE_LINES);
        for (int i = 0; i < FIXTURE_LINES; ++i)
        {
            lines.append(QStringLiteral(R"({"flag": %1})").arg(i % 2 == 0 ? "true" : "false"));
        }
        const TempJsonFile fixture(lines);

        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY2(finishedSpy.count() > 0 || finishedSpy.wait(60000), "streamingFinished must arrive");

        const int flagCol = ColumnByHeader(*model, QStringLiteral("flag"));
        QVERIFY2(flagCol >= 0, "flag column must exist");
        const auto &columns = model->Layout().Columns();
        QCOMPARE(columns[static_cast<size_t>(flagCol)].type, loglib::ColumnType::Boolean);

        const QString filterId = QStringLiteral("boolean-true-only");
        SetFilter(
            mWindow->ActiveSession(),
            filterId,
            flagCol,
            loglib::BooleanCondition{.includeTrue = true, .includeFalse = false}
        );
        QCoreApplication::processEvents();

        const LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(filterModel != nullptr);
        QCOMPARE(filterModel->rowCount(), FIXTURE_LINES / 2); // half are true

        model->EndStreaming(false);
    }

    // Regression: an Advanced-editor commit whose parsed result is a
    // bare `Leaf` (user typed a single `service:auth`-style query in
    // the empty editor) must not be silently dropped by a subsequent
    // mirror. Before the fix, `OpenAdvancedFilter` wrote the bare
    // Leaf onto the configuration and cleared `mFilters`. Any
    // later trigger of `SyncSessionView`
    // (`AddLogFilter`, `ClearFilter`, `AutoSaveSessionSnapshot` on
    // close) rebuilt the expression from the empty simple set, saw
    // the existing bare Leaf, matched neither the And / Or / Not
    // preservation branch, and wrote back match-all -- the user's
    // rule disappeared without warning. The fix extracts the Leaf
    // into `mFilters` on commit so the mirror's "existing And
    // with Leaf children skipped" branch handles it uniformly.
    void TestAdvancedFilterBareLeafSurvivesFollowUpMirror()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;

        // Simulate the user typing `msg:m1` and clicking OK. `Result`
        // is a bare `Leaf` -- the shape the pre-fix branch dropped.
        const loglib::FilterExpression bareLeaf = loglib::MakeLeaf(
            loglib::FilterCondition{
                .columnKeys = msgKeys,
                .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"},
            }
        );
        mWindow->ActiveSession()->Filters().SetExpression(bareLeaf);
        QCoreApplication::processEvents();

        // After the commit, the leaf must be visible in the simple-mode
        // surface (Filters menu entry + `mFilters`), and the wire
        // expression must be `And{[Leaf]}` -- not match-all.
        QCOMPARE(static_cast<int>(mWindow->ActiveSession()->Filters().ById().size()), 1);
        {
            const auto &current = mWindow->ActiveSession()->View().expression;
            const auto *asAnd = std::get_if<loglib::FilterExpression::And>(&current.node);
            QVERIFY2(asAnd != nullptr, "root must be And after Advanced commit of a bare Leaf");
            QCOMPARE(static_cast<int>(asAnd->children.size()), 1);
            const auto *leaf = std::get_if<loglib::FilterExpression::Leaf>(&asAnd->children.front().node);
            QVERIFY2(leaf != nullptr, "the sole child must be the leaf we just committed");
            QVERIFY(std::holds_alternative<loglib::TextCondition>(leaf->condition.test));
            QCOMPARE(std::get<loglib::TextCondition>(leaf->condition.test).pattern, std::string("m1"));
        }

        // Now trigger a follow-up mirror through `FilterSubmitted`
        // (identical to any other simple-mode edit path). The
        // Advanced leaf must survive alongside the new simple leaf.
        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("second-simple"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m2"}
        );
        QCoreApplication::processEvents();

        const auto &current = mWindow->ActiveSession()->View().expression;
        const auto *asAnd = std::get_if<loglib::FilterExpression::And>(&current.node);
        QVERIFY2(asAnd != nullptr, "root must remain And after the follow-up simple edit");
        QCOMPARE(static_cast<int>(asAnd->children.size()), 2);
        bool sawM1 = false;
        bool sawM2 = false;
        for (const auto &child : asAnd->children)
        {
            const auto *leaf = std::get_if<loglib::FilterExpression::Leaf>(&child.node);
            QVERIFY2(leaf != nullptr, "both children must remain Leaves");
            QVERIFY(std::holds_alternative<loglib::TextCondition>(leaf->condition.test));
            if (std::get<loglib::TextCondition>(leaf->condition.test).pattern == "m1")
            {
                sawM1 = true;
            }
            if (std::get<loglib::TextCondition>(leaf->condition.test).pattern == "m2")
            {
                sawM2 = true;
            }
        }
        QVERIFY2(sawM1, "the Advanced-committed bare-Leaf rule must survive the mirror");
        QVERIFY2(sawM2, "the follow-up simple-mode rule must be present");
    }

    void TestNumericRangeFilterUnboundedSideAcceptsTail()
    {
        constexpr int FIXTURE_LINES = 50;
        QStringList lines;
        lines.reserve(FIXTURE_LINES);
        for (int i = 0; i < FIXTURE_LINES; ++i)
        {
            lines.append(QStringLiteral(R"({"value": %1})").arg(i));
        }
        const TempJsonFile fixture(lines);

        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY2(finishedSpy.count() > 0 || finishedSpy.wait(60000), "streamingFinished must arrive");

        const int valueCol = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY2(valueCol >= 0, "value column must exist");

        // Min=30, unbounded max -> 30..49 inclusive (20 rows).
        const QString filterId = QStringLiteral("numeric-range-unbounded");
        SetFilter(
            mWindow->ActiveSession(), filterId, valueCol, loglib::NumberCondition{.min = 30.0, .max = std::nullopt}
        );
        QCoreApplication::processEvents();

        const LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(filterModel != nullptr);
        QCOMPARE(filterModel->rowCount(), 20);

        model->EndStreaming(false);
    }
};

QTEST_MAIN(LogFilterModelWindowTest)
#include "log_filter_model_window_test.moc"
