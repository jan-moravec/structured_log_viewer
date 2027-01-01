#include "apptest_support.hpp"
#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/record_details_controller.hpp"
#include "commands/row_actions.hpp"
#include "condition_fields.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/network_stream_dialog.hpp"
#include "dialogs/preferences_editor.hpp"
#include "dialogs/regex_templates_editor.hpp"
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
#include "session/removed_anchors.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "support/qstring_path.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "theme/anchor_colors.hpp"
#include "views/column_view.hpp"
#include "views/find_bar.hpp"
#include "views/find_record_widget.hpp"
#include "views/goto_navigator.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/support/tzdata_search.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QAbstractButton>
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
#include <QRect>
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
#include <QWindow>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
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

/** Returns the time range that a filter editor submitted. */
loglib::TimeCondition SubmittedTimes(const QSignalSpy &spy)
{
    return std::get<loglib::TimeCondition>(spy.at(0).at(1).value<loglib::FilterCondition>().test);
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class FilterEditorWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // Regression: opening Edit on a `(nullopt, X)` filter must let the
    // user uncheck the begin-unbounded checkbox and pick a begin
    // earlier than `X`. The pre-fix code pinned begin to `[X, X]`
    // because it set `setMinimumDateTime(X)` from the fallback seed
    // and never cleared it.
    void TestRowContextMenuEditUncheckWidensOpenBeginBound()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const qint64 row2Micros = model->data(model->index(2, timeCol), LogModelItemDataRole::SortRole).toLongLong();
        QVERIFY2(row2Micros > 0, "row 2 must carry a positive epoch-microseconds timestamp");

        // Step 1: install a `(nullopt, row2Micros)` filter via the
        // row menu's "older" action.
        QMenu *rowMenu = mWindow->findChild<RowActions *>()->CreateRowMenu(2);
        QVERIFY2(rowMenu != nullptr, "CreateRowMenu must return a menu for a row with a timestamp");
        const QScopeGuard rowMenuDeleter([&rowMenu] { rowMenu->deleteLater(); });
        QAction *olderAction = FindMenuActionByText(rowMenu, MainWindow::tr("Show Only Older"));
        QVERIFY2(olderAction != nullptr, "row menu must carry the older-logs action");
        olderAction->trigger();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        const QString filterId = QString::fromStdString(mWindow->ActiveSession()->Filters().ById().begin()->first);
        QVERIFY2(
            !std::get<loglib::TimeCondition>(mWindow->ActiveSession()->Filters().ById().begin()->second.condition.test)
                 .begin.has_value(),
            "installed filter must carry an open lower bound (nullopt)"
        );

        // Step 2: open the editor via the column-header sub-menu's Edit action.
        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(timeCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard headerMenuDeleter([&built] { built->deleteLater(); });
        const QMenu *subMenu = built->findChild<QMenu *>(filterId);
        QVERIFY2(subMenu != nullptr, "filter sub-menu must be exposed");
        QAction *editAction = nullptr;
        const QString editLabel = MainWindow::tr("Edit\u2026");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        for (QAction *act : subMenu->actions())
        {
            if (act->text() == editLabel)
            {
                editAction = act;
                break;
            }
        }
        QVERIFY2(editAction != nullptr, "sub-menu must contain an Edit action");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        editAction->trigger();
        QCoreApplication::processEvents();

        const FilterEditor *editor = nullptr;
        for (QWidget *widget : QApplication::topLevelWidgets())
        {
            if (auto *e = qobject_cast<FilterEditor *>(widget))
            {
                editor = e;
                break;
            }
        }
        QVERIFY2(editor != nullptr, "Edit must open a FilterEditor");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.

        // Step 3: editor must reflect the loaded shape: begin
        // unbounded, end bounded.
        auto *beginUnbounded = editor->findChild<QCheckBox *>(QStringLiteral("beginUnboundedCheckBox"));
        const auto *endUnbounded = editor->findChild<QCheckBox *>(QStringLiteral("endUnboundedCheckBox"));
        const auto *beginDate = editor->findChild<QDateEdit *>(QStringLiteral("beginDateEdit"));
        const auto *beginTime = editor->findChild<QTimeEdit *>(QStringLiteral("beginTimeEdit"));
        const auto *endDate = editor->findChild<QDateEdit *>(QStringLiteral("endDateEdit"));
        const auto *endTime = editor->findChild<QTimeEdit *>(QStringLiteral("endTimeEdit"));
        QVERIFY(beginUnbounded != nullptr);
        QVERIFY(endUnbounded != nullptr);
        QVERIFY(beginDate != nullptr);
        QVERIFY(beginTime != nullptr);
        QVERIFY(endDate != nullptr);
        QVERIFY(endTime != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY` aborts on null.
        QVERIFY2(beginUnbounded->isChecked(), "begin checkbox must be checked for a (nullopt, X) load");
        QVERIFY2(!endUnbounded->isChecked(), "end checkbox must be unchecked when end is bounded");

        // Step 4: the property the `SetBeginEnd` fix changes: begin
        // edits' minimum must NOT be pinned to the end seed, so the
        // user can pick a value earlier than `X` after unchecking.
        const QDateTime endSeed = endDate->dateTime();
        QVERIFY2(
            beginDate->minimumDateTime() < endSeed,
            "begin date edit's minimum must allow picking values earlier than the bounded end seed"
        );
        QVERIFY2(
            beginTime->minimumDateTime() < endSeed,
            "begin time edit's minimum must allow picking values earlier than the bounded end seed"
        );

        // Step 5: uncheck begin-unbounded; edits must become enabled.
        beginUnbounded->setChecked(false);
        QCoreApplication::processEvents();
        QVERIFY2(beginDate->isEnabled(), "begin date edit must be enabled after uncheck");
        QVERIFY2(beginTime->isEnabled(), "begin time edit must be enabled after uncheck");

        // Step 6: clicking OK now must emit a real begin (not
        // nullopt) and round-trip the original end. The test asserts
        // the *ability* to widen; the actual widening is straight
        // QDateTimeEdit usage once the minimum is clear.
        auto *ok = editor->findChild<QPushButton *>(QStringLiteral("okButton"));
        QVERIFY(ok != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY` aborts on null.
        ok->click();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        const auto it = mWindow->ActiveSession()->Filters().ById().find(filterId.toStdString());
        QVERIFY2(it != mWindow->ActiveSession()->Filters().ById().end(), "filter id must survive Edit -> OK");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on .end().
        QVERIFY(std::holds_alternative<loglib::TimeCondition>(it->second.condition.test));
        QCOMPARE(it->second.condition.columnKeys, model->Layout().Columns()[static_cast<size_t>(timeCol)].keys);
        QVERIFY2(
            std::get<loglib::TimeCondition>(it->second.condition.test).begin.has_value(),
            "uncheck must promote begin from nullopt to the seed value"
        );
        QVERIFY(std::get<loglib::TimeCondition>(it->second.condition.test).end.has_value());
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        QCOMPARE(*std::get<loglib::TimeCondition>(it->second.condition.test).end, row2Micros);

        QCoreApplication::processEvents();
    }

    // End-to-end round-trip for `Column::levelMapping`. Saved config
    // pins `Type::Level` with `NOTICE -> Info`, `PANIC -> Fatal`. A
    // filter selecting `Info` expands via the rank cache to match
    // both `NOTICE` (override) and `info` (built-in) while rejecting `PANIC`.
    void TestLevelMappingRoundTripThroughFilterEditor()
    {
        // Step 1: build the saved configuration on disk.
        loglib::LogConfiguration cfg;
        loglib::Column column;
        column.header = "lvl";
        column.keys = {"lvl"};
        column.printFormat = "{}";
        column.type = loglib::ColumnType::Level;
        column.autoDetect = false;
        column.parseFormats = {};
        column.levelMapping = {
            {"NOTICE", "Info"},
            {"PANIC", "Fatal"},
        };
        cfg.columns.push_back(column);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString cfgPath = tempDir.filePath(QStringLiteral("level-mapping.json"));
        loglib::SaveConfiguration(cfg, cfgPath.toStdString(), loglib::SaveScope::Full);

        // Step 2: load through MainWindow so the filter UI rebuilds.
        mWindow->ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(cfgPath)), cfgPath
        );
        QCoreApplication::processEvents();

        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");
        const int levelCol = ColumnByHeader(*model, QStringLiteral("lvl"));
        QVERIFY2(levelCol >= 0, "lvl column must exist after configuration load");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Level);

        // Step 3: drive a stream with mixed canonical / aliased values.
        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::KeyIndex &keys = model->Table().Keys();
        const auto makeLine = [&](const std::string &value) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.emplace_back(keys.GetOrInsert("lvl"), loglib::LogValue(value));
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.lines.push_back(makeLine("NOTICE")); // override -> Info
            batch.lines.push_back(makeLine("PANIC"));  // override -> Fatal
            batch.lines.push_back(makeLine("info"));   // built-in -> Info
            batch.lines.push_back(makeLine("WARN"));   // built-in -> Warn
            batch.lines.push_back(makeLine("qux"));    // unmapped (no level)
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        // Step 4: submit `Info` through the FilterEditor's slot.
        // `MainWindow::UpdateFilters` expands `"Info"` to every raw
        // dict entry resolving to `LogLevel::Info` via `LevelRankCache`.
        const QString filterId = QStringLiteral("level-mapping-info-only");
        SetFilter(mWindow->ActiveSession(), filterId, levelCol, Values({QStringLiteral("Info")}));
        QCoreApplication::processEvents();

        // Step 5: only `NOTICE` (override) and `info` (built-in)
        // resolve to `Info` and survive. `PANIC`/`WARN`/`qux` drop out.
        const LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel proxy");
        QCOMPARE(filterModel->rowCount(), 2);

        std::vector<QString> visible;
        visible.reserve(static_cast<size_t>(filterModel->rowCount()));
        for (int i = 0; i < filterModel->rowCount(); ++i)
        {
            visible.push_back(filterModel->index(i, levelCol).data(Qt::DisplayRole).toString());
        }
        std::ranges::sort(visible);
        QCOMPARE(visible.size(), static_cast<size_t>(2));
        QCOMPARE(visible[0], QStringLiteral("NOTICE"));
        QCOMPARE(visible[1], QStringLiteral("info"));

        model->EndStreaming(false);
    }

    // An open filter editor must offer the values of the current type, with
    // the same rows ticked.
    void TestOpenFilterEditorFollowsLevelTypeChange()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"info", "INFO", "warn"});
        FilterEditor editor(*model, QStringLiteral("open-editor"), Services().theme);
        editor.Load(FilterOn(*model, stream.Column(), Values({QStringLiteral("Info")})));
        QCOMPARE(TickedValues(editor), QStringList{QStringLiteral("Info")});

        stream.Append({"access", "audit"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QStringList selected = TickedValues(editor);
        selected.sort();
        QCOMPARE(selected, (QStringList{QStringLiteral("INFO"), QStringLiteral("info")}));

        stream.Append(std::vector<std::string>(300, "info"));
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        QCOMPARE(TickedValues(editor), QStringList{QStringLiteral("Info")});
        model->EndStreaming(false);
    }

    // A level column with too many values becomes plain text, which has no
    // list of values to choose from.
    void TestOpenFilterEditorFollowsLevelColumnToText()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        model->Table().SetEnumValueCap(4);
        stream.Append({"info", "INFO", "warn"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        FilterEditor editor(*model, QStringLiteral("open-editor"), Services().theme);
        editor.Load(FilterOn(*model, stream.Column(), Values({QStringLiteral("Info")})));
        const auto *pages = editor.findChild<QStackedWidget *>();
        QVERIFY(pages != nullptr);
        const int listPage = pages->currentIndex();

        stream.Append({"error", "fatal"});
        QCOMPARE(stream.Type(), loglib::ColumnType::String);
        QVERIFY(pages->currentIndex() != listPage);
        model->EndStreaming(false);
    }

    // Regression: clicking Edit after the filter's column was
    // reordered must open the editor against the column's *current*
    // index. Before the fix the lambda captured the filter by value,
    // freezing `row` at menu-build time; after a reorder, Edit
    // would mis-target the wrong column and `AddFilter`'s type-match
    // guard would silently drop the filter.
    void TestEditFilterAfterColumnReorderUsesCurrentRow()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        auto *model = mWindow->ActiveSession()->Model();
        const int columnCount = model->columnCount();
        QVERIFY2(columnCount >= 2, "fixture must yield at least two columns");

        // Install an enum filter on `level` via the production
        // submit slot (mirrors what `FilterEditor` emits on OK).
        const QString filterId = QStringLiteral("edit-after-move");
        SetFilter(mWindow->ActiveSession(), filterId, levelCol, Values({QStringLiteral("info")}));
        QCoreApplication::processEvents();

        const std::string filterKey = filterId.toStdString();
        QVERIFY2(
            mWindow->ActiveSession()->Filters().ById().contains(filterKey), "filter must land in mFilters after submit"
        );
        const std::vector<std::string> levelKeysAtSubmit =
            model->Layout().Columns()[static_cast<size_t>(levelCol)].keys;
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().at(filterKey).condition.columnKeys, levelKeysAtSubmit);

        // Reorder `level` via the production header-drag slot; the
        // source column shifts, but the leaf's `columnKeys` stay
        // the same (key-based binding).
        const int src = levelCol;
        const int dest = (src == 0) ? columnCount - 1 : 0;
        QVERIFY(src != dest);
        mWindow->ActiveView()->TableView()->horizontalHeader()->moveSection(src, dest);
        QCoreApplication::processEvents();

        const int levelColAfter = ColumnByHeader(*model, QStringLiteral("category"));
        QCOMPARE(levelColAfter, dest);
        QVERIFY2(mWindow->ActiveSession()->Filters().ById().contains(filterKey), "filter must survive the reorder");
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().at(filterKey).condition.columnKeys, levelKeysAtSubmit);

        const auto *filtersMenu = mWindow->findChild<QMenu *>(QStringLiteral("menuFilters"));
        QVERIFY2(filtersMenu != nullptr, "MainWindow must expose its Filters menu");
        const QAction *filterMenuAction = nullptr;
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        for (const QAction *action : filtersMenu->actions())
        {
            if (action->data().toString() == filterId)
            {
                filterMenuAction = action;
                break;
            }
        }
        QVERIFY2(filterMenuAction != nullptr, "active filter must have a Filters-menu entry");

        const auto *filterSubMenu = filtersMenu->findChild<QMenu *>(filterId);
        QVERIFY2(filterSubMenu != nullptr, "filter menu entry must own an Edit/Remove sub-menu");
        QAction *editAction = nullptr;
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        for (QAction *action : filterSubMenu->actions())
        {
            if (action->text() == QStringLiteral("Edit\u2026"))
            {
                editAction = action;
                break;
            }
        }
        QVERIFY2(editAction != nullptr, "filter sub-menu must contain an Edit action");

        // Triggering Edit opens a `FilterEditor`. In the buggy build
        // the stale lambda would type-mismatch against `columns[src]`
        // and silently drop the filter from `mFilters`.
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        editAction->trigger();
        QCoreApplication::processEvents();

        QVERIFY2(
            mWindow->ActiveSession()->Filters().ById().contains(filterKey),
            "Edit must not drop the filter; the lambda must look up the live mFilters[id]"
        );
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().at(filterKey).condition.columnKeys, levelKeysAtSubmit);

        // The opened `FilterEditor` should be pointing at `dest`,
        // not the stale `src`.
        FilterEditor *editor = nullptr;
        for (QWidget *widget : QApplication::topLevelWidgets())
        {
            if (auto *e = qobject_cast<FilterEditor *>(widget))
            {
                editor = e;
                break;
            }
        }
        QVERIFY2(editor != nullptr, "Edit must open a FilterEditor");
        QCOMPARE(PickedColumn(*editor), dest);

        editor->close();
        editor->deleteLater();
        QCoreApplication::processEvents();
    }

    // An enum column with an empty dictionary must show the placeholder
    // and disable OK so a "hide everything" filter cannot be submitted.
    void TestFilterEditorEmptyEnumPickerDisablesOk()
    {
        // Configure `level` as enum without streaming so the dict stays empty.
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cfgPath = dir.filePath("empty_enum.json");
        // Save through the manager so the JSON matches the live schema,
        // then load it back into the model.
        {
            loglib::ColumnLayout scratch;
            scratch.AppendKeys({"category"});
            scratch.SetColumnType(0, loglib::ColumnType::Enumeration);
            scratch.SetColumnAutoDetect(0, false);
            loglib::SaveConfiguration(
                loglib::LogConfiguration{.columns = scratch.Columns()}, cfgPath.toStdString(), loglib::SaveScope::Full
            );
        }
        LoadLayoutForTest(*model, cfgPath.toStdString());

        QCOMPARE(model->Layout().Columns().size(), static_cast<size_t>(1));
        QCOMPARE(model->Layout().Columns()[0].type, loglib::ColumnType::Enumeration);

        const FilterEditor editor(*model, QStringLiteral("test-empty-enum"), Services().theme);
        // `UpdateSelectedColumn(0)` settles the OK / placeholder state.

        const auto *okButton = editor.findChild<QPushButton *>(QStringLiteral("okButton"));
        QVERIFY2(okButton != nullptr, "FilterEditor must expose an OK button");
        // clang-analyzer does not model `QVERIFY2`'s test-aborting behaviour,
        // so it still considers `okButton` potentially null on the next line.
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
        QVERIFY2(!okButton->isEnabled(), "OK must be disabled when the picker dictionary is empty");

        const auto *placeholder = editor.findChild<QLabel *>(QStringLiteral("enumEmptyPlaceholder"));
        QVERIFY2(placeholder != nullptr, "FilterEditor must expose the empty-picker placeholder");
        QVERIFY2(
            placeholder->text().contains(QStringLiteral("No values observed"), Qt::CaseInsensitive),
            "placeholder text must explain why the picker is empty"
        );
        // Use `!isHidden()`: `isVisible()` requires shown ancestors.
        QVERIFY2(!placeholder->isHidden(), "placeholder must not be explicitly hidden when the picker is empty");
    }

    // Picker UI: stream a fixture whose `level` column auto-promotes to
    // `Type::Enumeration`, open `FilterEditor` against it, and verify
    // that typing into the search box prunes the visible item count.
    void TestFilterEditorPickerSearchFiltersVisibleCount()
    {
        // Past `ENUM_PROMOTION_MIN_ROWS` (2) and under the 64-value cap.
        const QStringList levels{
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
            QStringLiteral("trace"),
        };
        QStringList lines;
        lines.reserve(300);
        for (int i = 0; i < 300; ++i)
        {
            lines.append(QStringLiteral(R"({"category": "%1"})").arg(levels[i % levels.size()]));
        }
        const TempJsonFile fixture(lines);

        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QVERIFY(run.model->StreamingErrors().empty());

        const int levelCol = ColumnByHeader(*run.model, QStringLiteral("category"));
        QVERIFY2(levelCol >= 0, "auto-promoted level column must exist");
        const auto &columns = run.model->Layout().Columns();
        QVERIFY(static_cast<size_t>(levelCol) < columns.size());
        QCOMPARE(columns[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Enumeration);

        FilterEditor editor(*run.model, QStringLiteral("test-filter"), Services().theme);
        editor.Load(FilterOn(*run.model, levelCol, Values({})));

        const auto *picker = editor.findChild<QListView *>();
        const auto *proxy = editor.findChild<QSortFilterProxyModel *>();
        QVERIFY2(picker != nullptr, "FilterEditor must expose its enum picker QListView");
        QVERIFY2(proxy != nullptr, "picker must wrap a QSortFilterProxyModel");
        QCOMPARE(proxy->rowCount(), 5);

        auto *searchBox = editor.findChild<QLineEdit *>(QStringLiteral("enumSearchEdit"));
        QVERIFY2(searchBox != nullptr, "FilterEditor must expose the picker search QLineEdit");

        searchBox->setText(QStringLiteral("err"));
        QCoreApplication::processEvents();
        QCOMPARE(proxy->rowCount(), 1);
        QCOMPARE(proxy->data(proxy->index(0, 0), Qt::DisplayRole).toString(), QStringLiteral("error"));

        searchBox->setText(QStringLiteral("e"));
        QCoreApplication::processEvents();
        // error / debug / trace contain 'e'; info and warn do not.
        QCOMPARE(proxy->rowCount(), 3);

        searchBox->clear();
        QCoreApplication::processEvents();
        QCOMPARE(proxy->rowCount(), 5);
    }

    // AdvancedFilterEditor: a well-formed query parses cleanly,
    // enables the OK button, and round-trips through `Result()`.
    void TestAdvancedFilterEditorAcceptsWellFormedQuery()
    {
        AdvancedFilterEditor editor(TestTimeZone());
        editor.SetQueryText(QStringLiteral("service:auth AND level:error"));
        QCoreApplication::processEvents();

        const auto result = editor.Result();
        QVERIFY2(result.has_value(), "well-formed query must parse successfully");
        // The parsed tree must be a two-leaf AND (implicit-AND merges
        // with the explicit AND at the same precedence level).
        const auto *andNode = std::get_if<loglib::FilterExpression::And>(&result->node);
        QVERIFY2(andNode != nullptr, "top-level node must be AND");
        QCOMPARE(static_cast<int>(andNode->children.size()), 2);

        // OK is exposed via the QDialogButtonBox; find and confirm
        // it's enabled so the user can commit.
        auto *ok = editor.findChild<QDialogButtonBox *>(QStringLiteral("advancedFilterButtonBox"));
        QVERIFY2(ok != nullptr, "AdvancedFilterEditor must expose its button box");
        auto *okBtn = ok->button(QDialogButtonBox::Ok);
        QVERIFY2(okBtn != nullptr && okBtn->isEnabled(), "OK must be enabled on a valid query");
    }

    // AdvancedFilterEditor: a syntactically invalid query clears the
    // result and disables the OK button.
    void TestAdvancedFilterEditorDisablesOkOnParseError()
    {
        AdvancedFilterEditor editor(TestTimeZone());
        // Leading operator without a column is a lex error at the
        // very first character; the parser produces a diagnostic
        // with an offset >= 0.
        editor.SetQueryText(QStringLiteral("service:"));
        QCoreApplication::processEvents();

        QVERIFY2(!editor.Result().has_value(), "malformed query must not yield a Result()");
        auto *box = editor.findChild<QDialogButtonBox *>(QStringLiteral("advancedFilterButtonBox"));
        QVERIFY2(box != nullptr, "AdvancedFilterEditor must expose its button box");
        auto *okBtn = box->button(QDialogButtonBox::Ok);
        QVERIFY2(okBtn != nullptr && !okBtn->isEnabled(), "OK must be disabled on a parse error");

        // Recovering to a valid query re-enables OK -- this proves
        // the reparse-on-change wiring survives round-trips through
        // an error state.
        editor.SetQueryText(QStringLiteral("service:auth"));
        QCoreApplication::processEvents();
        QVERIFY(editor.Result().has_value());
        QVERIFY(okBtn->isEnabled());
    }

    // AdvancedFilterEditor: `LoadFromExpression` seeds the text field
    // from an existing tree via `FormatExpression`, and `Result()`
    // round-trips back to an equivalent AST. Match-all seeds as an
    // empty field (users start on a clean slate).
    void TestAdvancedFilterEditorRoundTripsThroughFormatAndParse()
    {
        AdvancedFilterEditor editor(TestTimeZone());

        // Default-constructed = match all -> empty field.
        const loglib::FilterExpression matchAll;
        editor.LoadFromExpression(matchAll);
        QCoreApplication::processEvents();
        QCOMPARE(editor.QueryText(), QString());
        const auto matchAllResult = editor.Result();
        QVERIFY(matchAllResult.has_value());
        QVERIFY(loglib::AcceptsEverything(*matchAllResult));

        // Non-trivial expression built via the loglib parser (which is
        // the wire the editor uses internally). `LoadFromExpression`
        // must render it back to a form the parser accepts as
        // equivalent.
        const auto seeded = loglib::ParseQuery("service:auth AND NOT level:info", TestTimeZone());
        QVERIFY2(seeded.has_value(), "seed query must parse");
        editor.LoadFromExpression(*seeded);
        QCoreApplication::processEvents();
        QVERIFY2(!editor.QueryText().isEmpty(), "non-empty tree must seed a non-empty field");
        const auto result = editor.Result();
        QVERIFY2(result.has_value(), "seeded tree must reparse cleanly");
        QVERIFY(*result == *seeded);
    }

    // Regression: `ParseQuery` only extracts the pattern between the
    // `/.../` delimiters; it does not compile the regex. Without a
    // second-stage `QRegularExpression::isValid()` check the Advanced
    // editor would accept a query like `msg~/*[bad/`, hand it to
    // `MakeStringMatcher`, and silently reject every row. Confirm the
    // editor now surfaces the failure and keeps OK disabled.
    void TestAdvancedFilterEditorRejectsInvalidRegex()
    {
        AdvancedFilterEditor editor(TestTimeZone());
        editor.SetQueryText(QStringLiteral("msg ~ /*[bad/"));
        QCoreApplication::processEvents();

        QVERIFY2(
            !editor.Result().has_value(),
            "invalid regex must invalidate the cached Result so OpenAdvancedFilter can't commit it"
        );
        auto *box = editor.findChild<QDialogButtonBox *>(QStringLiteral("advancedFilterButtonBox"));
        QVERIFY2(box != nullptr, "AdvancedFilterEditor must expose its button box");
        auto *okBtn = box->button(QDialogButtonBox::Ok);
        QVERIFY2(okBtn != nullptr && !okBtn->isEnabled(), "OK must be disabled when a regex leaf fails to compile");

        // The status label must name the offending pattern so the
        // user can fix it. The exact QRegularExpression error text
        // is Qt-version-dependent; assert on our stable prefix and
        // the pattern only.
        auto *status = editor.findChild<QLabel *>(QStringLiteral("advancedFilterStatusLabel"));
        QVERIFY2(status != nullptr, "AdvancedFilterEditor must expose its status label");
        const QString msg = status->text();
        QVERIFY2(
            msg.contains(QStringLiteral("Invalid regular expression"), Qt::CaseSensitive),
            qPrintable(QStringLiteral("status must explain the rejection; got '%1'").arg(msg))
        );
        QVERIFY2(
            msg.contains(QStringLiteral("*[bad")),
            qPrintable(QStringLiteral("status must name the offending pattern; got '%1'").arg(msg))
        );

        // Recovering to a valid regex re-enables OK (mirrors the
        // parse-error recovery in `TestAdvancedFilterEditorDisablesOkOnParseError`).
        editor.SetQueryText(QStringLiteral("msg ~ /good.+/"));
        QCoreApplication::processEvents();
        QVERIFY(editor.Result().has_value());
        QVERIFY(okBtn->isEnabled());
    }

    // Regression: editing a `(begin, nullopt)` filter without changes
    // must round-trip the open upper bound. The pre-fix code silently
    // rewrote it to `9999-12-31T23:59:59` (the QDateTimeEdit ceiling).
    void TestRowContextMenuTimeFilterRoundTripsThroughEditor()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const qint64 row1Micros = model->data(model->index(1, timeCol), LogModelItemDataRole::SortRole).toLongLong();
        QVERIFY2(row1Micros > 0, "row 1 must carry a positive epoch-microseconds timestamp");

        // Step 1: install a `(row1Micros, nullopt)` filter via the
        // row menu.
        QMenu *rowMenu = mWindow->findChild<RowActions *>()->CreateRowMenu(1);
        QVERIFY2(rowMenu != nullptr, "CreateRowMenu must return a menu for a row with a timestamp");
        const QScopeGuard rowMenuDeleter([&rowMenu] { rowMenu->deleteLater(); });
        QAction *newerAction = FindMenuActionByText(rowMenu, MainWindow::tr("Show Only Newer"));
        QVERIFY2(newerAction != nullptr, "row menu must carry the newer-logs action");
        newerAction->trigger();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        const QString filterId = QString::fromStdString(mWindow->ActiveSession()->Filters().ById().begin()->first);
        QVERIFY2(
            !std::get<loglib::TimeCondition>(mWindow->ActiveSession()->Filters().ById().begin()->second.condition.test)
                 .end.has_value(),
            "installed filter must carry an open upper bound (nullopt)"
        );

        // Step 2: trigger Edit from the column-header sub-menu.
        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(timeCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard headerMenuDeleter([&built] { built->deleteLater(); });
        const QMenu *subMenu = built->findChild<QMenu *>(filterId);
        QVERIFY2(subMenu != nullptr, "filter sub-menu must be exposed");
        QAction *editAction = nullptr;
        const QString editLabel = MainWindow::tr("Edit\u2026");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        for (QAction *act : subMenu->actions())
        {
            if (act->text() == editLabel)
            {
                editAction = act;
                break;
            }
        }
        QVERIFY2(editAction != nullptr, "sub-menu must contain an Edit action");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        editAction->trigger();
        QCoreApplication::processEvents();

        const FilterEditor *editor = nullptr;
        for (QWidget *widget : QApplication::topLevelWidgets())
        {
            if (auto *e = qobject_cast<FilterEditor *>(widget))
            {
                editor = e;
                break;
            }
        }
        QVERIFY2(editor != nullptr, "Edit must open a FilterEditor");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QCOMPARE(PickedColumn(*editor), timeCol);

        // Step 3: click OK without touching anything. The editor must
        // read the open-bound state and emit `nullopt` back.
        auto *ok = editor->findChild<QPushButton *>(QStringLiteral("okButton"));
        QVERIFY2(ok != nullptr, "FilterEditor must expose its OK button");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        ok->click();
        QCoreApplication::processEvents();

        // Step 4: filter must keep its `(row1Micros, nullopt)` shape.
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        const auto it = mWindow->ActiveSession()->Filters().ById().find(filterId.toStdString());
        QVERIFY2(it != mWindow->ActiveSession()->Filters().ById().end(), "filter id must survive Edit -> OK");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on .end().
        QVERIFY(std::holds_alternative<loglib::TimeCondition>(it->second.condition.test));
        QCOMPARE(it->second.condition.columnKeys, model->Layout().Columns()[static_cast<size_t>(timeCol)].keys);
        QVERIFY(std::get<loglib::TimeCondition>(it->second.condition.test).begin.has_value());
        QVERIFY2(
            !std::get<loglib::TimeCondition>(it->second.condition.test).end.has_value(),
            "open upper bound must round-trip as std::nullopt"
        );
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        QCOMPARE(*std::get<loglib::TimeCondition>(it->second.condition.test).begin, row1Micros);

        // Editor deletes itself via `Qt::WA_DeleteOnClose` on accept;
        // spin the loop to match other editor-using tests.
        QCoreApplication::processEvents();
    }

    // The time-range editor must show bounds in the display zone (the
    // zone the table renders) and emit them back unchanged when Ok is
    // clicked without edits. `Asia/Kolkata` (+05:30, no DST) keeps the
    // expectation independent of the host zone.
    void TestTwoModelsShowTheSameTimestampInTheirOwnZones()
    {
        std::vector<std::filesystem::path> searched;
        const auto tzdata = loglib::FindTzdataDirectory(
            loglib::DefaultTzdataSearchRoots(logapp::QStringToFsPath(QCoreApplication::applicationDirPath())), searched
        );
        QVERIFY2(!tzdata.empty(), "tzdata must be available next to the test binary");

        LogModel tokyoModel(Services().theme);
        LogModel newYorkModel(Services().theme);
        tokyoModel.SetTimeZone(loglib::TimeZoneContext::Load(tzdata, "Asia/Tokyo"));
        newYorkModel.SetTimeZone(loglib::TimeZoneContext::Load(tzdata, "America/New_York"));

        // 2024-04-28 10:00:02 UTC.
        const loglib::TimeStamp stamp{std::chrono::microseconds{1'714'298'402'000'000}};
        QCOMPARE(
            QString::fromStdString(tokyoModel.TimeZone().Format(stamp, loglib::DEFAULT_TIME_PRINT_FORMAT)),
            QStringLiteral("2024-04-28 19:00:02.000")
        );
        QCOMPARE(
            QString::fromStdString(newYorkModel.TimeZone().Format(stamp, loglib::DEFAULT_TIME_PRINT_FORMAT)),
            QStringLiteral("2024-04-28 06:00:02.000")
        );
        QCOMPARE(tokyoModel.Table().TimeSettings().displayZone.IanaName(), std::string_view{"Asia/Tokyo"});
        QCOMPARE(newYorkModel.Table().TimeSettings().displayZone.IanaName(), std::string_view{"America/New_York"});
    }

    void TestFilterEditorTimeRangeRoundTripsInNonUtcDisplayZone()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const qint64 row0Micros = model->data(model->index(0, timeCol), LogModelItemDataRole::SortRole).toLongLong();
        const qint64 row2Micros = model->data(model->index(2, timeCol), LogModelItemDataRole::SortRole).toLongLong();
        QVERIFY2(row0Micros > 0 && row2Micros > row0Micros, "fixture rows must carry increasing timestamps");

        std::vector<std::filesystem::path> searched;
        const auto tzdata = loglib::FindTzdataDirectory(
            loglib::DefaultTzdataSearchRoots(logapp::QStringToFsPath(QCoreApplication::applicationDirPath())), searched
        );
        QVERIFY2(!tzdata.empty(), "tzdata must be available next to the test binary");
        const loglib::TimeZoneContext kolkata = loglib::TimeZoneContext::Load(tzdata, "Asia/Kolkata");
        const loglib::TimeZoneContext previousZone = model->TimeZone();
        const QScopeGuard zoneRestorer([model, &previousZone] { model->SetTimeZone(previousZone); });
        model->SetTimeZone(kolkata);

        FilterEditor editor(*model, QStringLiteral("tz-round-trip"), Services().theme);
        editor.Load(FilterOn(
            *mWindow->ActiveSession()->Model(), timeCol, loglib::TimeCondition{.begin = row0Micros, .end = row2Micros}
        ));

        const auto *beginDate = editor.findChild<QDateEdit *>(QStringLiteral("beginDateEdit"));
        const auto *beginTime = editor.findChild<QTimeEdit *>(QStringLiteral("beginTimeEdit"));
        const auto *endDate = editor.findChild<QDateEdit *>(QStringLiteral("endDateEdit"));
        const auto *endTime = editor.findChild<QTimeEdit *>(QStringLiteral("endTimeEdit"));
        QVERIFY(beginDate != nullptr);
        QVERIFY(beginTime != nullptr);
        QVERIFY(endDate != nullptr);
        QVERIFY(endTime != nullptr);

        const auto shownWallClock = [](const QDateEdit *date, const QTimeEdit *time) {
            return date->date().toString(QStringLiteral("yyyy-MM-dd")) + QLatin1Char(' ') +
                   time->time().toString(QStringLiteral("HH:mm:ss.zzz"));
        };
        const auto displayZoneWallClock = [&kolkata](qint64 micros) {
            return QString::fromStdString(
                kolkata.Format(loglib::TimeStamp{std::chrono::microseconds{micros}}, "%F %T")
            );
        };
        QCOMPARE(shownWallClock(beginDate, beginTime), displayZoneWallClock(row0Micros));
        QCOMPARE(shownWallClock(endDate, endTime), displayZoneWallClock(row2Micros));

        const QSignalSpy spy(&editor, &FilterEditor::submitted);
        auto *ok = editor.findChild<QPushButton *>(QStringLiteral("okButton"));
        QVERIFY(ok != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY` aborts on null.
        ok->click();
        QCoreApplication::processEvents();

        QCOMPARE(spy.count(), 1);
        QCOMPARE(SubmittedTimes(spy), (loglib::TimeCondition{.begin = row0Micros, .end = row2Micros}));
    }

    // A range may cross midnight, and an edit may widen it past the
    // values it was loaded with.
    void TestFilterEditorTimeRangeCrossesMidnightAndWidens()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");

        FilterEditor editor(*mWindow->ActiveSession()->Model(), QStringLiteral("overnight"), Services().theme);
        const qint64 begin = QDateTime(QDate(2024, 4, 27), QTime(22, 0), QTimeZone::UTC).toMSecsSinceEpoch() * 1000;
        const qint64 end = QDateTime(QDate(2024, 4, 28), QTime(2, 0), QTimeZone::UTC).toMSecsSinceEpoch() * 1000;
        editor.Load(
            FilterOn(*mWindow->ActiveSession()->Model(), timeCol, loglib::TimeCondition{.begin = begin, .end = end})
        );

        auto *beginDate = editor.findChild<QDateEdit *>(QStringLiteral("beginDateEdit"));
        auto *beginTime = editor.findChild<QTimeEdit *>(QStringLiteral("beginTimeEdit"));
        auto *endDate = editor.findChild<QDateEdit *>(QStringLiteral("endDateEdit"));
        auto *endTime = editor.findChild<QTimeEdit *>(QStringLiteral("endTimeEdit"));
        QVERIFY(beginDate != nullptr);
        QVERIFY(beginTime != nullptr);
        QVERIFY(endDate != nullptr);
        QVERIFY(endTime != nullptr);

        // Fixed wall-clock values, so the display zone does not matter.
        beginDate->setDate(QDate(2024, 4, 20));
        endDate->setDate(QDate(2024, 4, 30));
        beginTime->setTime(QTime(22, 0));
        endTime->setTime(QTime(2, 0));
        QCOMPARE(beginDate->date(), QDate(2024, 4, 20));
        QCOMPARE(endDate->date(), QDate(2024, 4, 30));
        QCOMPARE(beginTime->time(), QTime(22, 0));
        QCOMPARE(endTime->time(), QTime(2, 0));

        // On one day the end cannot be before the begin.
        endDate->setDate(QDate(2024, 4, 20));
        QCOMPARE(endDate->date(), QDate(2024, 4, 20));
        QVERIFY(endTime->time() >= beginTime->time());
    }

    // The edits show milliseconds, but an untouched limit is submitted
    // with its microseconds, or the row at the end would not match.
    void TestFilterEditorKeepsMicrosecondsOfUntouchedTimeRange()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        FilterEditor editor(*mWindow->ActiveSession()->Model(), QStringLiteral("microseconds"), Services().theme);
        constexpr qint64 BEGIN = 1'714'262'400'000'123;
        constexpr qint64 END = 1'714'262'402'000'456;
        editor.Load(
            FilterOn(*mWindow->ActiveSession()->Model(), timeCol, loglib::TimeCondition{.begin = BEGIN, .end = END})
        );

        const QSignalSpy spy(&editor, &FilterEditor::submitted);
        auto *ok = editor.findChild<QPushButton *>(QStringLiteral("okButton"));
        QVERIFY(ok != nullptr);
        ok->click();
        QCOMPARE(spy.count(), 1);
        QCOMPARE(SubmittedTimes(spy), (loglib::TimeCondition{.begin = BEGIN, .end = END}));
    }

    /**
     * When the clocks go back, an hour occurs twice and looks the same in the edits both times. An untouched limit in
     * the second one must not move to the first.
     */
    void TestFilterEditorKeepsUntouchedLimitInRepeatedHour()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        std::vector<std::filesystem::path> searched;
        const auto tzdata = loglib::FindTzdataDirectory(
            loglib::DefaultTzdataSearchRoots(logapp::QStringToFsPath(QCoreApplication::applicationDirPath())), searched
        );
        QVERIFY2(!tzdata.empty(), "tzdata must be available next to the test binary");
        const loglib::TimeZoneContext previousZone = model->TimeZone();
        const QScopeGuard zoneRestorer([model, &previousZone] { model->SetTimeZone(previousZone); });
        model->SetTimeZone(loglib::TimeZoneContext::Load(tzdata, "Europe/Prague"));

        // 02:10 and 02:40 local time, after the change at 01:00 UTC.
        const qint64 begin = QDateTime(QDate(2024, 10, 27), QTime(1, 10), QTimeZone::UTC).toMSecsSinceEpoch() * 1000;
        const qint64 end = QDateTime(QDate(2024, 10, 27), QTime(1, 40), QTimeZone::UTC).toMSecsSinceEpoch() * 1000;
        FilterEditor editor(*model, QStringLiteral("repeated-hour"), Services().theme);
        editor.Load(
            FilterOn(*mWindow->ActiveSession()->Model(), timeCol, loglib::TimeCondition{.begin = begin, .end = end})
        );

        const QSignalSpy spy(&editor, &FilterEditor::submitted);
        auto *ok = editor.findChild<QPushButton *>(QStringLiteral("okButton"));
        QVERIFY(ok != nullptr);
        ok->click();
        QCOMPARE(spy.count(), 1);
        QCOMPARE(SubmittedTimes(spy), (loglib::TimeCondition{.begin = begin, .end = end}));
    }

    /** Moving the end to the shown begin selects the row at the begin, not an empty range. */
    void TestFilterEditorRangeWithinOneMillisecondIsNotInverted()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        FilterEditor editor(*mWindow->ActiveSession()->Model(), QStringLiteral("one-millisecond"), Services().theme);
        constexpr qint64 BEGIN = 1'714'262'400'000'123;
        constexpr qint64 END = 1'714'262'402'000'456;
        editor.Load(
            FilterOn(*mWindow->ActiveSession()->Model(), timeCol, loglib::TimeCondition{.begin = BEGIN, .end = END})
        );

        const auto *beginTime = editor.findChild<QTimeEdit *>(QStringLiteral("beginTimeEdit"));
        auto *endTime = editor.findChild<QTimeEdit *>(QStringLiteral("endTimeEdit"));
        QVERIFY(beginTime != nullptr);
        QVERIFY(endTime != nullptr);
        endTime->setTime(beginTime->time());

        const QSignalSpy spy(&editor, &FilterEditor::submitted);
        auto *ok = editor.findChild<QPushButton *>(QStringLiteral("okButton"));
        QVERIFY(ok != nullptr);
        ok->click();
        QCOMPARE(spy.count(), 1);
        QCOMPARE(SubmittedTimes(spy), (loglib::TimeCondition{.begin = BEGIN, .end = BEGIN}));
    }

    // Regression: a hand-edited config with `+inf`/`-inf`/`NaN`
    // bounds would open in a non-submittable state (`OnOkClicked`
    // rejects them, `QDoubleValidator` doesn't strip them on
    // `setText`). `Load()` coerces non-finite bounds to "unbounded"
    // so the dialog opens submittable.
    void TestSavedNumericRangeFilterCoercesNonFiniteToUnbounded()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        // Tiny fixture; we just need a numeric column to land on
        // `PAGE_NUMERIC`.
        QStringList lines;
        lines.reserve(64);
        for (int i = 0; i < 64; ++i)
        {
            lines.append(QStringLiteral(R"({"value": %1.5})").arg(i));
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

        const int valueCol = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY2(valueCol >= 0, "value column must exist");

        FilterEditor editor(*model, QStringLiteral("inf-coerce"), Services().theme);
        editor.Load(FilterOn(
            *mWindow->ActiveSession()->Model(),
            valueCol,
            loglib::NumberCondition{
                .min = std::numeric_limits<double>::infinity(),
                .max = -std::numeric_limits<double>::infinity(),
            }
        ));

        QVERIFY2(
            FieldText(editor, "numberMin").isEmpty(),
            "+inf min must coerce to unbounded so the dialog opens submittable"
        );
        QVERIFY2(
            FieldText(editor, "numberMax").isEmpty(),
            "-inf max must coerce to unbounded so the dialog opens submittable"
        );

        // NaN should also coerce.
        editor.Load(FilterOn(
            *mWindow->ActiveSession()->Model(),
            valueCol,
            loglib::NumberCondition{.min = std::nan(""), .max = std::nan("")}
        ));
        QVERIFY2(FieldText(editor, "numberMin").isEmpty(), "NaN min must coerce to unbounded");
        QVERIFY2(FieldText(editor, "numberMax").isEmpty(), "NaN max must coerce to unbounded");

        model->EndStreaming(false);
    }
};

QTEST_MAIN(FilterEditorWindowTest)
#include "filter_editor_window_test.moc"
