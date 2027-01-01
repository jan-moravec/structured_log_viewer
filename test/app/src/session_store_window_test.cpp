#include "apptest_support.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "fake_source.hpp"
#include "filter_conditions.hpp"
#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/input_files.hpp"
#include "session/log_session.hpp"
#include "session/session_database.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"
#include "tabs/session_opener.hpp"
#include "theme/theme_control.hpp"
#include "views/column_view.hpp"
#include "views/find_record_widget.hpp"
#include "views/jump_to_tail_pill.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_bundle_format.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/query/row_filter.hpp>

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
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSignalSpy>
#include <QSortFilterProxyModel>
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
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUuid>
#include <QVariant>
#include <QWheelEvent>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionStoreWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // Anchors round-trip: live AnchorManager -> saved JSON ->
    // loaded JSON -> AnchorManager. Covers the mirror, save, load,
    // and Replace plumbing.
    void TestAnchorPersistenceRoundTripsThroughSavedConfiguration()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();

        // A file, because the anchors of a stream are not saved.
        const TempJsonFile fixture(
            {QStringLiteral(R"({"value": 1})"), QStringLiteral(R"({"value": 2})"), QStringLiteral(R"({"value": 3})")}
        );
        const QSignalSpy finished(model, &LogModel::streamingFinished);
        mWindow->Opener()->Open({fixture.Path()});
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 60000);
        QCOMPARE(model->rowCount(), 3);

        const auto key0 = model->Anchors().KeyOf(0);
        const auto key2 = model->Anchors().KeyOf(2);
        QVERIFY(key0.has_value());
        QVERIFY(key2.has_value());
        anchors->SetAnchor(*key0, 2);
        anchors->SetAnchor(*key2, 6);
        // Attach a note to one anchor so the round-trip also
        // covers the on-disk `note` field. Leaving the other note
        // empty keeps the default-value branch covered too.
        QVERIFY(anchors->SetAnchorNote(*key2, std::string{"first error of the incident"}));
        QCOMPARE(anchors->Count(), static_cast<std::size_t>(2));

        // Save via the test seam (mirror -> serialise).
        const QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString cfgPath = tmp.filePath(QStringLiteral("anchors-roundtrip.json"));
        mWindow->ActiveSession()->SaveToFile(cfgPath, loglib::SaveScope::Full);
        QCoreApplication::processEvents();

        // On-disk JSON must contain an `anchors` key and the
        // populated `note` payload.
        QFile saved(cfgPath);
        QVERIFY(saved.open(QIODevice::ReadOnly | QIODevice::Text));
        const QString savedJson = QString::fromUtf8(saved.readAll());
        saved.close();
        QVERIFY2(savedJson.contains(QStringLiteral("\"anchors\"")), "saved JSON must carry an anchors key");
        QVERIFY2(
            savedJson.contains(QStringLiteral("first error of the incident")),
            "saved JSON must carry the anchor note payload"
        );

        // Wipe live state so the load is observable.
        auto *newSessionAction = mWindow->findChild<QAction *>(QStringLiteral("actionNewSession"));
        QVERIFY(newSessionAction != nullptr);
        newSessionAction->trigger();
        QCoreApplication::processEvents();
        QVERIFY(anchors->Empty());

        // Load through the same path the menu uses; anchors come
        // back.
        mWindow->ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(cfgPath)), cfgPath
        );
        QCoreApplication::processEvents();

        QCOMPARE(anchors->Count(), static_cast<std::size_t>(2));
        QCOMPARE(anchors->ColorFor(*key0).value_or(255U), uint8_t{2});
        QCOMPARE(anchors->ColorFor(*key2).value_or(255U), uint8_t{6});
        // Notes come back exactly as saved -- populated for key2,
        // empty (default-constructed) for key0.
        QCOMPARE(anchors->NoteFor(*key0).value_or(std::string{"NO-KEY"}), std::string{});
        QCOMPARE(anchors->NoteFor(*key2).value_or(std::string{"NO-KEY"}), std::string{"first error of the incident"});
    }

    // `SetColumnVisible(idx, true)` reverses a hide.
    void TestShowColumnRestoresSection()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        auto *model = mWindow->ActiveSession()->Model();
        mWindow->ActiveView()->Columns().SetVisible(levelCol, false);
        QVERIFY(!model->Layout().Columns()[static_cast<size_t>(levelCol)].visible);

        mWindow->ActiveView()->Columns().SetVisible(levelCol, true);

        QVERIFY2(
            model->Layout().Columns()[static_cast<size_t>(levelCol)].visible, "Column::visible must flip back to true"
        );
        const QHeaderView *header = mWindow->findChild<LogTableView *>()->horizontalHeader();
        QVERIFY2(header != nullptr, "view must own a horizontal header");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(!header->isSectionHidden(levelCol), "header section must no longer be hidden");
    }

    // `TryLoadAsConfiguration` is the single-file entry from
    // `OpenFiles`. It must reapply `Column::visible` to the header,
    // otherwise a saved config would load but every column would
    // still be shown.
    void TestTryLoadAsConfigurationAppliesVisibility()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();

        mWindow->ActiveView()->Columns().SetVisible(levelCol, false);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString savedPath = tempDir.filePath(QStringLiteral("hidden-level.json"));
        SaveLayoutForTest(*model, savedPath.toStdString());

        // Re-show first so the load + reapply has something to
        // do; otherwise the test would pass without the new
        // `ApplyColumnVisibility` inside `TryLoadAsConfiguration`.
        mWindow->ActiveView()->Columns().SetVisible(levelCol, true);
        const QHeaderView *header = mWindow->findChild<LogTableView *>()->horizontalHeader();
        QVERIFY2(header != nullptr, "view must own a horizontal header");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(!header->isSectionHidden(levelCol), "precondition: section visible before load");

        mWindow->ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(savedPath)), savedPath
        );
        QCoreApplication::processEvents();

        QVERIFY2(
            !model->Layout().Columns()[static_cast<size_t>(levelCol)].visible,
            "loaded configuration must mark level hidden"
        );
        QVERIFY2(header->isSectionHidden(levelCol), "TryLoadAsConfiguration must reapply visibility to the header");
    }

    // Regression: filters added via the Filters menu used to live
    // only in `mFilters` and were never mirrored into the wire-
    // format vector `Save` persists, so they vanished on Save /
    // Load. The eager mirror keeps both stores in lockstep; the
    // load path rebuilds `mFilters` from the loaded vector.
    void TestFilterPersistenceRoundtrip()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();

        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Install a string filter on `msg` (string-typed by
        // default) via the production submit slot.
        const QString filterId = QStringLiteral("persisted-string");
        SetFilter(
            mWindow->ActiveSession(),
            filterId,
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"}
        );
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;

        // The eager mirror must have copied the filter into the
        // wire-format expression before any Save -- the load-
        // bearing invariant this fix establishes.
        auto mirrored = WireLeavesOf(mWindow->ActiveSession()->View().expression);
        QCOMPARE(mirrored.size(), static_cast<size_t>(1));
        QCOMPARE(mirrored[0].columnKeys, msgKeys);
        QVERIFY(std::holds_alternative<loglib::TextCondition>(mirrored[0].test));

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString savedPath = savedDir.filePath(QStringLiteral("filter-persistence.json"));

        mWindow->ActiveSession()->SaveToFile(savedPath, loglib::SaveScope::Full);

        // Clear the active filter; the eager mirror empties the
        // wire-format expression too (match-all).
        mWindow->ActiveSession()->Filters().Clear();
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(0));
        QVERIFY(loglib::AcceptsEverything(mWindow->ActiveSession()->View().expression));

        // Suppress the modal so the test thread does not block.
        // No drops are expected here, but the load path always
        // checks before showing.
        mWindow->UseConfiguration(savedPath);
        QCoreApplication::processEvents();

        QVERIFY(TestPrompts().Messages().isEmpty());
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        const auto &revived = mWindow->ActiveSession()->Filters().ById().begin()->second;
        QVERIFY(std::holds_alternative<loglib::TextCondition>(revived.condition.test));
        QCOMPARE(revived.condition.columnKeys, msgKeys);
        QVERIFY(std::holds_alternative<loglib::TextCondition>(revived.condition.test));
        QCOMPARE(std::get<loglib::TextCondition>(revived.condition.test).pattern, std::string("m1"));
        QCOMPARE(std::get<loglib::TextCondition>(revived.condition.test).match, loglib::TextMatch::Contains);

        // The wire-format expression also reflects the revived state.
        QCOMPARE(WireLeavesOf(mWindow->ActiveSession()->View().expression).size(), static_cast<size_t>(1));
    }

    // Multi-type round-trip: a string filter and an enum filter
    // persist together and revive into the correct slots, with one
    // Filters-menu entry per revived filter.
    void TestFilterPersistenceMultipleTypes()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // String filter on msg.
        const QString stringId = QStringLiteral("persisted-string");
        SetFilter(
            mWindow->ActiveSession(),
            stringId,
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"}
        );
        // Enum filter on level (auto-promoted to enum by the streaming threshold).
        const QString enumId = QStringLiteral("persisted-enum");
        // Hoist to a named local: an inline brace-init inside
        // `Q_ARG(...)` confuses the preprocessor (commas).
        const QStringList enumValues{QStringLiteral("info"), QStringLiteral("warn")};
        SetFilter(mWindow->ActiveSession(), enumId, levelCol, Values(enumValues));
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(2));
        QCOMPARE(WireLeavesOf(mWindow->ActiveSession()->View().expression).size(), static_cast<size_t>(2));

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString savedPath = savedDir.filePath(QStringLiteral("multi-filter.json"));
        mWindow->ActiveSession()->SaveToFile(savedPath, loglib::SaveScope::Full);

        mWindow->ActiveSession()->Filters().Clear();
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(0));

        mWindow->UseConfiguration(savedPath);
        QCoreApplication::processEvents();

        QVERIFY(TestPrompts().Messages().isEmpty());
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(2));

        // Verify both types survived. UUIDs are regenerated on load
        // so look up by (type, columnKeys) rather than original IDs.
        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;
        const std::vector<std::string> levelKeys = model->Layout().Columns()[static_cast<size_t>(levelCol)].keys;
        bool sawString = false;
        bool sawEnum = false;
        for (const auto &[id, f] : mWindow->ActiveSession()->Filters().ById())
        {
            if (std::holds_alternative<loglib::TextCondition>(f.condition.test) && f.condition.columnKeys == msgKeys)
            {
                sawString = true;
                QCOMPARE(std::get<loglib::TextCondition>(f.condition.test).pattern, std::string("m1"));
            }
            else if (
                std::holds_alternative<loglib::EnumerationCondition>(f.condition.test) &&
                f.condition.columnKeys == levelKeys
            )
            {
                sawEnum = true;
                QCOMPARE(
                    std::get<loglib::EnumerationCondition>(f.condition.test).values.size(), static_cast<size_t>(2)
                );
            }
        }
        QVERIFY2(sawString, "string filter on msg must revive");
        QVERIFY2(sawEnum, "enum filter on level must revive");

        // Filters menu must hold one sub-menu per revived filter.
        const auto *filtersMenu = mWindow->findChild<QMenu *>(QStringLiteral("menuFilters"));
        QVERIFY2(filtersMenu != nullptr, "MainWindow must expose its Filters menu");
        int subMenuCount = 0;
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        for (const QAction *action : filtersMenu->actions())
        {
            if (!action->data().toString().isNull())
            {
                ++subMenuCount;
            }
        }
        QCOMPARE(subMenuCount, 2);
    }

    // A configuration JSON mixing a valid filter with an invalid
    // one (out-of-range column index) must keep the valid filter,
    // drop the invalid one, and surface the drop through
    // `ShowDroppedFiltersDialog` (observed via the test counter).
    void TestFilterPersistenceDropsInvalidFilters()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int columnCount = model->columnCount();

        // Build a config with two leaves: a valid enum on `level`
        // and a string leaf whose column keys don't match any
        // column (so `FindColumnByKeys` finds nothing). Serialise
        // via Glaze so the load path sees the same wire format
        // `Save` emits.
        (void)columnCount;
        loglib::LogConfiguration configuration{.columns = model->Layout().Columns()};
        const std::vector<std::string> levelKeys = configuration.columns[static_cast<size_t>(levelCol)].keys;
        configuration.view.expression = WireLeavesAsExpression({
            loglib::FilterCondition{.columnKeys = levelKeys, .test = loglib::EnumerationCondition{.values = {"info"}}},
            loglib::FilterCondition{
                .columnKeys = {"__does_not_exist__"},
                .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "nope"},
            },
        });

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString path = tempDir.filePath(QStringLiteral("mixed-filters.json"));
        loglib::SaveConfiguration(configuration, path.toStdString(), loglib::SaveScope::Full);

        mWindow->UseConfiguration(path);
        QCoreApplication::processEvents();

        QCOMPARE(TestPrompts().Messages().size(), 1);
        QVERIFY(TestPrompts().Messages().constFirst().text.startsWith(QStringLiteral("1 saved filter was dropped")));
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        const auto &surviving = mWindow->ActiveSession()->Filters().ById().begin()->second;
        QVERIFY(std::holds_alternative<loglib::EnumerationCondition>(surviving.condition.test));
        const int levelColAfterLoad = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(levelColAfterLoad >= 0, "level column must reload");
        QCOMPARE(
            surviving.condition.columnKeys, model->Layout().Columns()[static_cast<size_t>(levelColAfterLoad)].keys
        );
    }

    // Two consecutive `Save`s of the same filter set must produce
    // byte-identical JSON. `SyncSessionView` sorts the
    // snapshot so the output is independent of the `unordered_map`
    // iteration order. Without the sort, save -> reopen -> save
    // would change the file every round-trip.
    void TestFilterPersistenceSaveOrderingIsDeterministic()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Three filters across two columns and two types so the
        // sort has to break ties beyond `row`. Submit out of sort
        // order so a missing sort would show in the saved bytes.
        const QStringList enumValues{QStringLiteral("info"), QStringLiteral("warn")};
        SetFilter(mWindow->ActiveSession(), QStringLiteral("z-enum"), levelCol, Values(enumValues));
        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("a-string-msg"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"}
        );
        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("m-string-msg-2"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m2"}
        );
        QCoreApplication::processEvents();

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString pathA = savedDir.filePath(QStringLiteral("save-a.json"));
        const QString pathB = savedDir.filePath(QStringLiteral("save-b.json"));

        mWindow->ActiveSession()->SaveToFile(pathA, loglib::SaveScope::Full);
        mWindow->ActiveSession()->SaveToFile(pathB, loglib::SaveScope::Full);

        QFile fileA(pathA);
        QFile fileB(pathB);
        QVERIFY(fileA.open(QFile::ReadOnly));
        QVERIFY(fileB.open(QFile::ReadOnly));
        const QByteArray bytesA = fileA.readAll();
        const QByteArray bytesB = fileB.readAll();
        QCOMPARE(bytesA, bytesB);

        // Stronger pin: round-trip through Load and save again. The
        // load rebuilds `mFilters` with fresh UUIDs, so the iteration
        // order is guaranteed different -- yet the bytes must match.
        mWindow->UseConfiguration(pathA);
        QCoreApplication::processEvents();
        const QString pathRoundTrip = savedDir.filePath(QStringLiteral("save-c.json"));
        mWindow->ActiveSession()->SaveToFile(pathRoundTrip, loglib::SaveScope::Full);

        QFile fileC(pathRoundTrip);
        QVERIFY(fileC.open(QFile::ReadOnly));
        const QByteArray bytesC = fileC.readAll();
        QCOMPARE(bytesC, bytesA);
    }

    // Regression: an Advanced-editor tree whose root is `Or` / `Not`
    // (i.e. cannot be represented by simple-mode leaves) must survive
    // a Save / Load round-trip. Before the fix the load path called
    // `SyncSessionView` after `ClearAllFilters` and
    // that helper only preserved non-Leaf siblings of an `And` root
    // -- an `Or` / `Not` root was silently overwritten with the
    // empty simple-mode `And` (match-all), losing the user's tree.
    void TestFilterPersistenceAdvancedRootRoundTrips()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;
        const std::vector<std::string> levelKeys = model->Layout().Columns()[static_cast<size_t>(levelCol)].keys;

        // Build `NOT msg:m1 OR level in [info]` -- a two-node
        // Advanced tree whose root is `Or` and one branch is a
        // `Not` (both shapes trigger the fixed preservation path).
        loglib::FilterExpression notLeaf = loglib::MakeNot(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"},
                }
            )
        );
        loglib::FilterExpression enumLeaf = loglib::MakeLeaf(
            loglib::FilterCondition{.columnKeys = levelKeys, .test = loglib::EnumerationCondition{.values = {"info"}}}
        );
        std::vector<loglib::FilterExpression> orChildren;
        orChildren.push_back(std::move(notLeaf));
        orChildren.push_back(std::move(enumLeaf));
        const loglib::FilterExpression advancedTree = loglib::MakeOr(std::move(orChildren));

        // Install the Advanced tree exactly as `OpenAdvancedFilter`
        // would after the user clicks OK.
        mWindow->ActiveSession()->Filters().SetExpression(advancedTree);

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString savedPath = savedDir.filePath(QStringLiteral("advanced-root.json"));
        mWindow->ActiveSession()->SaveToFile(savedPath, loglib::SaveScope::Full);

        // Remove the filter, so that only the load can bring it back.
        mWindow->ActiveSession()->Filters().Clear();
        QCoreApplication::processEvents();
        QVERIFY(loglib::AcceptsEverything(mWindow->ActiveSession()->View().expression));

        mWindow->UseConfiguration(savedPath);
        QCoreApplication::processEvents();

        // Locate the preserved Advanced subtree. The mirror wraps a
        // pure-Advanced root in a single-child `And` for uniform
        // simple-mode-plus-Advanced siblings; both shapes are
        // semantically equivalent, so accept either.
        const auto &reloaded = mWindow->ActiveSession()->View().expression;
        const loglib::FilterExpression *advanced = &reloaded;
        if (const auto *asAnd = std::get_if<loglib::FilterExpression::And>(&reloaded.node); asAnd != nullptr)
        {
            QCOMPARE(static_cast<int>(asAnd->children.size()), 1);
            advanced = &asAnd->children.front();
        }
        QVERIFY2(
            *advanced == advancedTree, "Advanced Or/Not tree must survive Save/Load exactly (structure + payload)"
        );
    }

    // `Save Configuration...` (SaveScope::Columns) writes a
    // portable layout: columns survive, session-only state
    // (filters, sort) is omitted from the file on purpose so the
    // configuration can be applied to a different log source
    // without dragging old filter rows / sort indices along.
    void TestSaveScopeColumnsOnlyOmitsSession()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Engage filter + sort so the wire-format vector + sort field
        // are non-default before saving.
        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("columns-only-filter"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"}
        );
        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(tableView != nullptr);
        tableView->sortByColumn(levelCol, Qt::DescendingOrder);
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString columnsOnlyPath = savedDir.filePath(QStringLiteral("columns-only.json"));
        mWindow->ActiveSession()->SaveToFile(columnsOnlyPath, loglib::SaveScope::Columns);

        // Reload into a fresh manager and confirm the on-disk file is
        // a configuration-shape file: columns present, session-only
        // fields back at their inert defaults.
        const loglib::LogConfiguration probe = loglib::LoadConfiguration(columnsOnlyPath.toStdString());
        QVERIFY(!probe.columns.empty());
        QVERIFY2(loglib::AcceptsEverything(probe.view.expression), "SaveScope::Columns must omit filter expression");
        QVERIFY(probe.view.sort.columnKeys.empty());
        QVERIFY2(!probe.source.has_value(), "SaveScope::Columns must omit source");
    }

    // `Save Session...` (SaveScope::Full) persists the live sort
    // indicator and a Load restores it. This is the load-bearing
    // promise of the session/configuration split: filters already
    // round-trip; the sort indicator now travels with them.
    void TestSaveScopeFullPersistsSortAndRestoresOnLoad()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(tableView != nullptr);
        const QHeaderView *header = tableView->horizontalHeader();
        QVERIFY(header != nullptr);

        tableView->sortByColumn(levelCol, Qt::DescendingOrder);
        QCoreApplication::processEvents();
        QVERIFY2(
            header->isSortIndicatorShown() && header->sortIndicatorSection() == levelCol,
            "precondition: sort indicator must be on the level column before save"
        );

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString sessionPath = savedDir.filePath(QStringLiteral("with-sort.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);

        // Drop the live sort so the load has to actually reapply it,
        // not just look like it did.
        tableView->sortByColumn(-1, Qt::AscendingOrder);
        QCoreApplication::processEvents();

        mWindow->UseConfiguration(sessionPath);
        QCoreApplication::processEvents();

        QVERIFY2(header->isSortIndicatorShown(), "Load must restore the persisted sort indicator");
        QCOMPARE(header->sortIndicatorSection(), levelCol);
        QCOMPARE(header->sortIndicatorOrder(), Qt::DescendingOrder);
    }

    // Regression: `Save Session...` used to silently drop the
    // `Source` descriptor for a static file because
    // `streamingFinished` reset `mCurrentSource` unconditionally,
    // and a follow-up `Save` mirrored the now-empty mirror into
    // the configuration. The fix is to keep the descriptor alive
    // for the lifetime of the loaded rows; this test exercises the
    // full save -> wipe -> load round-trip.
    //
    // The shared streaming fixture bypasses `OpenFiles`, so we
    // poke `mCurrentSource` directly: production sets it on every
    // open path; the test fakes that to keep the fixture small.
    void TestSaveScopeFullRoundTripsSourceDescriptor()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        // Stand in for the open-path `mCurrentSource` write that the
        // sync fixture skips. `streamingFinished` already ran by now
        // -- before the fix the reset there would have wiped this
        // back to `nullopt` regardless.
        const std::string syntheticSource = "/test/source/path.log";
        FakeSource(*mWindow->ActiveSession())
            .Describe(
                loglib::SourceDescriptor{
                    .kind = loglib::SourceDescriptor::Kind::File,
                    .locators = {{.path = syntheticSource, .key = syntheticSource}},
                }
            );

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString sessionPath = savedDir.filePath(QStringLiteral("with-source.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);

        // Read back through a fresh manager so we don't accidentally
        // observe the still-live runtime mirror.
        const loglib::LogConfiguration probe = loglib::LoadConfiguration(sessionPath.toStdString());
        QVERIFY2(
            probe.source.has_value(),
            "SaveScope::Full must persist the source descriptor for a streamed-then-finished file"
        );
        QCOMPARE(static_cast<int>(probe.source->kind), static_cast<int>(loglib::SourceDescriptor::Kind::File));
        QCOMPARE(probe.source->locators.size(), static_cast<std::size_t>(1));
        QCOMPARE(QString::fromStdString(probe.source->locators.front().path), QString::fromStdString(syntheticSource));

        // Now load the freshly-saved session back into the running
        // window and re-save: the descriptor must survive that round
        // too (regression for the symmetric bug where Load -> Save
        // dropped a loaded source because the runtime mirror was
        // never seeded from disk).
        mWindow->UseConfiguration(sessionPath);
        QCoreApplication::processEvents();

        const QString resavePath = savedDir.filePath(QStringLiteral("with-source-resave.json"));
        mWindow->ActiveSession()->SaveToFile(resavePath, loglib::SaveScope::Full);

        const loglib::LogConfiguration resaveProbe = loglib::LoadConfiguration(resavePath.toStdString());
        QVERIFY2(resaveProbe.source.has_value(), "Load -> Save round trip must preserve a loaded source descriptor");
        QCOMPARE(resaveProbe.source->locators.size(), static_cast<std::size_t>(1));
        QCOMPARE(resaveProbe.source->locators.front().path, syntheticSource);
    }

    // Configuration-only refresh clears stale rotation Undo state.
    void TestTryLoadAsConfigurationClearsUndoRotationExpansion()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString olderPath = dir.filePath(QStringLiteral("app.log.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            olderPath,
            R"({"msg":"g1"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        (void)mWindow->Opener()->Open({primaryPath});
        for (int i = 0; i < 2; ++i)
        {
            QVERIFY2(finishedSpy.wait(60000), "two per-file streamingFinished emits expected");
        }
        QCoreApplication::processEvents();
        QVERIFY(mWindow->Action("actionUndoRotationExpansion")->isEnabled());

        // Columns-only scope exercises the row-preserving refresh path.
        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString columnsPath = savedDir.filePath(QStringLiteral("cols.json"));
        mWindow->ActiveSession()->SaveToFile(columnsPath, loglib::SaveScope::Columns);

        mWindow->ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(columnsPath)), columnsPath
        );
        QCoreApplication::processEvents();

        QVERIFY2(
            !mWindow->Action("actionUndoRotationExpansion")->isEnabled(),
            "TryLoadAsConfiguration must disable Undo Rotated History Expansion"
        );
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->FilesBeforeRotation().isEmpty(),
            "TryLoadAsConfiguration must clear the stored original-inputs list"
        );
    }

    // Item 1: the File -> Recent Sessions submenu carries the
    // `file-clock` Lucide glyph so the entry is recognisable at a
    // glance. The icon is set on the submenu's `menuAction()` and
    // refreshed through the same `RefreshThemedIcons` pipeline as
    // toolbar actions, so a Light <-> Dark flip keeps it visible.
    void TestRecentSessionsMenuHasThemedIcon()
    {
        auto *recentMenu = mWindow->findChild<QMenu *>(QStringLiteral("menuRecentSessions"));
        QVERIFY2(recentMenu != nullptr, "File menu must expose menuRecentSessions");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        const QAction *menuAction = recentMenu->menuAction();
        QVERIFY2(menuAction != nullptr, "menuRecentSessions must have a menuAction");
        QVERIFY2(!menuAction->icon().isNull(), "menuRecentSessions menuAction must carry a themed icon");
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Regression: a saved sort must be deferred until streaming
    // finishes. Avoids the O(N^2) per-row insert path
    // `LogFilterModel::OnSourceRowsInserted` takes under an
    // active sort (a 1 GB restore "never finishes" otherwise).
    // Asserts both halves: proxy is unsorted while streaming, and
    // the saved sort is applied exactly once at the end.
    void TestRestoreLastSessionDefersSortUntilStreamingFinishes()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));

        // Seed: stream, engage a sort, save the session via the
        // close-event autosave so the saved JSON carries the sort.
        auto seeder = std::make_unique<TestWindow>(mTheme, &manager);
        const QStringList fixtureLines{
            QStringLiteral(R"({"category": "info", "msg": "alpha"})"),
            QStringLiteral(R"({"category": "warn", "msg": "beta"})"),
        };
        const TempJsonFile fixture(fixtureLines);

        QSignalSpy seederFinishedSpy(seeder->ActiveSession()->Model(), &LogModel::streamingFinished);
        seeder->Opener()->Open({fixture.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(seederFinishedSpy.wait(60000));
        QCoreApplication::processEvents();

        const int categoryCol = ColumnByHeader(*seeder->ActiveSession()->Model(), QStringLiteral("category"));
        QVERIFY2(categoryCol >= 0, "category column must exist after streaming");
        auto *seederTable = seeder->findChild<LogTableView *>();
        QVERIFY(seederTable != nullptr);
        seederTable->sortByColumn(categoryCol, Qt::DescendingOrder);
        QCoreApplication::processEvents();

        // closeEvent autosave captures the manual sort engaged
        // after `streamingFinished` -- the earlier streaming
        // autosave saw the proxy before the sort.
        seeder->close();
        QCoreApplication::processEvents();
        seeder.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();

        QCOMPARE(manager.Recent().size(), 1);
        const QString id = manager.Recent().front().id;

        // The saved session carries the sort.
        {
            const loglib::LogConfiguration probe = SavedConfiguration(manager, id);
            QCOMPARE(probe.view.sort.columnKeys, std::vector<std::string>{"category"});
            QVERIFY(probe.view.sort.direction == loglib::SortDirection::Descending);
        }

        // Fresh window restores the snapshot.
        auto restored = std::make_unique<TestWindow>(mTheme, &manager);
        auto *restoredFilter = restored->ActiveSession()->FilterProxy();
        QVERIFY2(restoredFilter != nullptr, "restored window must own a LogFilterModel");

        QSignalSpy restoredFinishedSpy(restored->ActiveSession()->Model(), &LogModel::streamingFinished);
        restored->Opener()->OpenRecent(id);
        // Sort still deferred immediately after the call returns:
        // no batches have been processed yet.
        QCOMPARE(restoredFilter->SortColumn(), -1);

        QVERIFY(restoredFinishedSpy.wait(60000));
        QCoreApplication::processEvents();

        // `ApplyDeferredSortFromConfig` applies the sort once
        // when streaming finishes.
        QCOMPARE(restoredFilter->SortColumn(), categoryCol);
        QCOMPARE(restoredFilter->SortOrder(), Qt::DescendingOrder);
        QCOMPARE(restored->ActiveSession()->Model()->rowCount(), fixtureLines.size());

        // The deferred sort reaches `UpdateSortStatus` via
        // the `layoutChanged` it issues. Pin the status-bar
        // indicator and `actionClearSort` to mirror the
        // restored sort once streaming settles.
        auto *restoredClearSortAction = restored->findChild<QAction *>(QStringLiteral("actionClearSort"));
        QVERIFY2(restoredClearSortAction != nullptr, "restored window must own actionClearSort");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(restoredClearSortAction->isEnabled(), "actionClearSort must be enabled after deferred restore");
        auto *restoredClearSortButton = restored->findChild<QPushButton *>(QStringLiteral("clearSortStatusButton"));
        QVERIFY2(restoredClearSortButton != nullptr, "restored window must own clearSortStatusButton");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(!restoredClearSortButton->isHidden(), "status-bar Clear-sort indicator must surface after restore");
    }

    // Recent Sessions submenu rebuild on `aboutToShow`. Asserts:
    // entries + separator + Clear are present, clicking an entry
    // reopens the session, and the tab holds the entry, so further
    // edits update it.
    void TestRecentSessionsMenuReopensEntry()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        // Seed a recents entry via a real open.
        const QStringList fixtureLines{
            QStringLiteral(R"({"category": "info", "msg": "alpha"})"),
            QStringLiteral(R"({"category": "warn", "msg": "beta"})"),
        };
        const TempJsonFile fixture(fixtureLines);

        QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        wired->Opener()->Open({fixture.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        QCOMPARE(manager.Recent().size(), 1);
        const QString uuid = manager.Recent().front().id;

        // Tear the session down so the menu reopen has work to do.
        wired->findChild<QAction *>(QStringLiteral("actionNewSession"))->trigger();
        QCoreApplication::processEvents();
        QCOMPARE(wired->ActiveSession()->Model()->rowCount(), 0);

        // Force the submenu rebuild + drive the entry action.
        // Reach for the menu via the explicit accessor: the Qt 6.8 +
        // offscreen-QPA `findChild<QMenu*>` traversal bug strands the
        // by-objectName lookup on the Linux runner.
        auto *recentsMenu = wired->findChild<QMenu *>(QStringLiteral("menuRecentSessions"));
        QVERIFY2(recentsMenu != nullptr, "menuRecentSessions must exist");
        emit recentsMenu->aboutToShow();

        const QList<QAction *> actions = recentsMenu->actions();
        QVERIFY2(actions.size() >= 3, "rebuild must produce at least one entry + separator + clear");

        // First action is the single recents entry.
        QAction *entryAction = actions.first();
        finishedSpy.clear();
        entryAction->trigger();
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        QCOMPARE(wired->ActiveSession()->Model()->rowCount(), fixtureLines.size());

        // Re-stream auto-save updates the same recents entry.
        QCOMPARE(manager.Recent().size(), 1);
        QCOMPARE(manager.Recent().front().id, uuid);
    }

    // A tab saves its session each time a load finishes, so a second
    // file that joins it updates the same entry instead of growing
    // the list.
    void TestMainWindowAutoSavesOnStreamingFinished()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));

        // The fixture's `mWindow` is unwired; use the production
        // constructor that takes a manager.
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        auto *model = wired->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QStringList fixtureLines{
            QStringLiteral(R"({"category": "info", "msg": "a-0"})"),
            QStringLiteral(R"({"category": "warn", "msg": "a-1"})"),
        };
        const TempJsonFile fixture(fixtureLines);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        const QSignalSpy changedSpy(&manager, &SessionStore::recentChanged);
        QVERIFY(changedSpy.isValid());

        wired->Opener()->Open({fixture.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        QCOMPARE(changedSpy.count(), 1);
        QCOMPARE(manager.Recent().size(), 1);
        const QString firstUuid = manager.Recent().front().id;

        // Second open updates the existing entry, not appends.
        const TempJsonFile fixtureB(QStringList{QStringLiteral(R"({"msg": "b-0"})")});
        finishedSpy.clear();
        wired->Opener()->Open({fixtureB.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        QCOMPARE(manager.Recent().size(), 1);
        QCOMPARE(manager.Recent().front().id, firstUuid);
        // Label now tracks both A and B (B appended onto A).
        QCOMPARE(manager.Recent().front().fileCount, 2);
    }

    // Lone-config input: `TryLoadAsConfiguration` applies columns
    // / filters / sort, model is not reset, no streaming starts.
    // Dispatcher reports `AppliedConfigOnly` for the CLI hint.
    void TestDispatchMixedSingleConfigDelegatesToTryLoadAsConfiguration()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        const QTemporaryDir cfgDir;
        QVERIFY(cfgDir.isValid());
        const QString cfgPath = cfgDir.filePath(QStringLiteral("lone-cfg.json"));
        loglib::ColumnLayout builderLayout;
        builderLayout.AppendKeys({"msg", "level"});
        loglib::SaveConfiguration(
            loglib::LogConfiguration{.columns = builderLayout.Columns()},
            cfgPath.toStdString(),
            loglib::SaveScope::Columns
        );

        const QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        const SessionOpener::Outcome result = wired->Opener()->Open({cfgPath}, SessionOpener::Mode::AddToTab);
        QCoreApplication::processEvents();

        QCOMPARE(result, SessionOpener::Outcome::AppliedConfiguration);
        QCOMPARE(static_cast<int>(wired->ActiveSession()->Model()->Layout().Columns().size()), 2);
        QCOMPARE(wired->ActiveSession()->Model()->rowCount(), 0);
        QCOMPARE(finishedSpy.count(), 0);
    }

    void TestSessionBundleUsesNormalCompressedFileOpen()
    {
        const QTemporaryDir sessionsDir;
        const QTemporaryDir bundleDir;
        QVERIFY(sessionsDir.isValid());
        QVERIFY(bundleDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        const QString original = WriteBundleFixture(
            bundleDir,
            {QStringLiteral(R"({"value":1,"msg":"first"})"), QStringLiteral(R"({"value":2,"msg":"second"})")},
            [](loglib::LogConfiguration &configuration) {
                configuration.columns.at(0).header = "Embedded value";
                configuration.view.sort = {.columnKeys = {"value"}, .direction = loglib::SortDirection::Descending};
                configuration.view.anchors = {{.pathKey = {}, .lineId = 1, .colorIndex = 0, .note = "moved"}};
            }
        );
        const QString moved = bundleDir.filePath(QStringLiteral("renamed.slvbundle"));
        QVERIFY(QFile::rename(original, moved));

        QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        QCOMPARE(wired->Opener()->Open({moved}), SessionOpener::Outcome::OpenedLogs);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        QCOMPARE(wired->ActiveSession()->Model()->rowCount(), 2);
        QCOMPARE(
            QString::fromStdString(wired->ActiveSession()->Model()->Layout().Columns().at(0).header),
            QString("Embedded value")
        );
        QCOMPARE(wired->ActiveSession()->FilterProxy()->SortColumn(), 0);
        QCOMPARE(wired->ActiveSession()->FilterProxy()->SortOrder(), Qt::DescendingOrder);

        const auto &source = wired->ActiveSession()->Source().Descriptor();
        QVERIFY(source.has_value());
        QCOMPARE(source->kind, loglib::SourceDescriptor::Kind::File);
        QCOMPARE(source->locators.size(), static_cast<std::size_t>(1));
        QCOMPARE(source->locators.front().path, logapp::CanonicalDisplayPath(moved).toStdString());
        QCOMPARE(source->locators.front().key, logapp::PathKeyOf(moved));
        QVERIFY(!wired->windowTitle().contains(QStringLiteral("[Bundle]")));
        QCOMPARE(wired->ActiveSession()->View().anchors.size(), static_cast<size_t>(1));
        // Anchors must carry the path key of the source so
        // `AnchorManager::Key` compares hit; the display path
        // silently mismatched on Windows.
        QCOMPARE(wired->ActiveSession()->View().anchors.front().pathKey, logapp::PathKeyOf(moved));
        // Fixture anchored line-id 1 -> source row 1 must actually be
        // reachable through `LogModel`. Guards a load-side
        // canonicalization regression where `AnchorSlotForRow` would
        // return nullopt because the stored key didn't match the row.
        QVERIFY(wired->ActiveSession()->Anchors() != nullptr);
        QVERIFY(wired->ActiveSession()->Anchors()->Count() == 1);
        const std::optional<std::uint8_t> slot = wired->ActiveSession()->Model()->Anchors().ColorOf(1);
        QVERIFY(slot.has_value());
        QCOMPARE(*slot, static_cast<std::uint8_t>(0));

        const QList<RecentSession> recent = manager.Recent();
        QCOMPARE(recent.size(), 1);
        QVERIFY(!wired->ActiveSession()->SessionId().isEmpty());
    }

    void TestSessionBundleAppliesEmbeddedHighlightRulesToLoadedRows()
    {
        // Regression: embedded rules must populate the runtime cache.
        const QTemporaryDir sessionsDir;
        const QTemporaryDir bundleDir;
        QVERIFY(sessionsDir.isValid());
        QVERIFY(bundleDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        // Only the second row matches `severity == "err"`.
        const QString bundle = WriteBundleFixture(
            bundleDir,
            {
                QStringLiteral(R"({"severity":"info","msg":"first"})"),
                QStringLiteral(R"({"severity":"err","msg":"second"})"),
            },
            [](loglib::LogConfiguration &configuration) {
                loglib::HighlightRule rule{};
                rule.name = "Errors";
                rule.enabled = true;
                rule.condition.columnKeys = {"severity"};
                rule.condition.test = loglib::TextCondition{.match = loglib::TextMatch::Exactly, .pattern = "err"};
                rule.style.foregroundIndex = 2;
                rule.style.backgroundIndex = 0;
                rule.style.bold = true;
                configuration.view.highlightRules = {rule};
            }
        );

        QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        QCOMPARE(wired->Opener()->Open({bundle}), SessionOpener::Outcome::OpenedLogs);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        QCOMPARE(wired->ActiveSession()->Model()->rowCount(), 2);
        // First verify the embedded rule reached configuration.
        QCOMPARE(wired->ActiveSession()->View().highlightRules.size(), static_cast<size_t>(1));

        const HighlightRuleSet *const highlights = wired->ActiveSession()->Highlights();
        QVERIFY(highlights != nullptr);
        QCOMPARE(highlights->Rules().size(), static_cast<size_t>(1));
        QVERIFY(highlights->HasActiveRules());
        QCOMPARE(highlights->InactiveCount(), static_cast<size_t>(0));

        // Then verify the runtime cache evaluated it.
        QVERIFY(!highlights->LastMatchFor(0).has_value());
        const std::optional<std::size_t> secondMatch = highlights->LastMatchFor(1);
        QVERIFY(secondMatch.has_value());
        QCOMPARE(*secondMatch, static_cast<std::size_t>(0));
    }

    void TestSessionBundleAutosaveConfigOverridesEmbeddedDefault()
    {
        const QTemporaryDir sessionsDir;
        const QTemporaryDir bundleDir;
        QVERIFY(sessionsDir.isValid());
        QVERIFY(bundleDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));

        const QString bundle = WriteBundleFixture(
            bundleDir, {QStringLiteral(R"({"msg":"saved"})")}, [](loglib::LogConfiguration &configuration) {
                configuration.columns.at(0).header = "Embedded";
            }
        );

        QString uuid;
        {
            auto wired = std::make_unique<TestWindow>(mTheme, &manager);
            const QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
            wired->Opener()->Open({bundle});
            QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() >= 1, 60000);

            wired->ActiveSession()->Model()->Table().SetColumnHeader(0, "Autosaved");
            wired->ActiveSession()->Model()->ReplaceLayout(wired->ActiveSession()->Model()->Layout());
            (void)wired->ActiveSession()->SaveSnapshot(SessionStore::Listing::MoveToTop);
            uuid = wired->ActiveSession()->SessionId();
            QVERIFY(!uuid.isEmpty());
        }

        auto restored = std::make_unique<TestWindow>(mTheme, &manager);
        const QSignalSpy restoredSpy(restored->ActiveSession()->Model(), &LogModel::streamingFinished);
        restored->Opener()->OpenRecent(uuid);
        QTRY_VERIFY_WITH_TIMEOUT(restoredSpy.count() >= 1, 60000);
        QCOMPARE(
            QString::fromStdString(restored->ActiveSession()->Model()->Layout().Columns().at(0).header),
            QString("Autosaved")
        );
    }

    void TestAppendingSessionBundlePreservesActiveConfiguration()
    {
        const QTemporaryDir sessionsDir;
        const QTemporaryDir bundleDir;
        QVERIFY(sessionsDir.isValid());
        QVERIFY(bundleDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        const TempJsonFile initial({QStringLiteral(R"({"msg":"plain"})")});
        const QSignalSpy initialSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        wired->Opener()->Open({initial.Path()});
        QTRY_VERIFY_WITH_TIMEOUT(initialSpy.count() >= 1, 60000);

        wired->ActiveSession()->Model()->Table().SetColumnHeader(0, "Active");
        wired->ActiveSession()->Model()->ReplaceLayout(wired->ActiveSession()->Model()->Layout());

        const QString bundle = WriteBundleFixture(
            bundleDir, {QStringLiteral(R"({"msg":"bundled"})")}, [](loglib::LogConfiguration &configuration) {
                configuration.columns.at(0).header = "Embedded";
            }
        );
        const QSignalSpy appendSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        wired->Opener()->Open({bundle}, SessionOpener::Mode::AddToTab);
        QTRY_VERIFY_WITH_TIMEOUT(appendSpy.count() >= 1, 60000);

        QCOMPARE(wired->ActiveSession()->Model()->rowCount(), 2);
        QCOMPARE(
            QString::fromStdString(wired->ActiveSession()->Model()->Layout().Columns().at(0).header), QString("Active")
        );
        QVERIFY(wired->ActiveSession()->Source().Descriptor().has_value());
        QCOMPARE(wired->ActiveSession()->Source().Descriptor()->kind, loglib::SourceDescriptor::Kind::File);
        QCOMPARE(wired->ActiveSession()->Source().Descriptor()->locators.size(), static_cast<size_t>(2));
    }

    // A bundle of a live tail has the rows from its start. Rows that arrive meanwhile follow when it is written.
    void TestSessionBundleExportSnapshotsALiveTail()
    {
        const QTemporaryDir sessionsDir;
        const QTemporaryDir bundleDir;
        QVERIFY(sessionsDir.isValid());
        QVERIFY(bundleDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        auto restore = qScopeGuard([&wired] { FakeSource(*wired->ActiveSession()).Finish(); });
        FakeSource(*wired->ActiveSession()).StartStream({});

        LogModel *const model = wired->ActiveSession()->Model();
        QVERIFY(model != nullptr);
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        constexpr size_t ROW_COUNT = 12;
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, ROW_COUNT, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), static_cast<int>(ROW_COUNT));
        QVERIFY(model->IsStreamingActive());

        const QString destination = bundleDir.filePath(QStringLiteral("livetail-snapshot.slvbundle"));
        wired->ActiveSession()->Exporter()->ExportBundle(destination, /*compressionLevel=*/3, /*totalWorkers=*/0);
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, ROW_COUNT + 1, 1, /*declareNewKey=*/false));
        QVERIFY(model->IsStreamingActive());
        QCOMPARE(model->rowCount(), static_cast<int>(ROW_COUNT));

        // Wait for the asynchronous writer.
        QTRY_VERIFY_WITH_TIMEOUT(!wired->ActiveSession()->Exporter()->IsRunning(), 60000);
        QCOMPARE(model->rowCount(), static_cast<int>(ROW_COUNT) + 1);

        // Verify the produced bundle.
        const auto destPath = logapp::QStringToFsPath(destination);
        QVERIFY2(std::filesystem::exists(destPath), "Bundle export must produce the requested destination file.");
        QVERIFY(loglib::HasSessionBundleExtension(destPath));

        // Parse metadata to catch truncated output.
        const loglib::OpenedFile decoded = loglib::OpenFileSource(destPath);
        QCOMPARE(decoded.bundle.value().rowCount, static_cast<std::uint64_t>(ROW_COUNT));
    }

    // Glaze accepts `{}` as a default-valued `LogConfiguration` with
    // no columns; treating that as a config would wipe the live
    // column layout. `TryLoadAsConfiguration` must reject column-
    // less parses so the caller opens the file as a log instead.
    void TestTryLoadAsConfigurationRejectsEmptyJsonObject()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        const TempJsonFile fixtureA({QStringLiteral(R"({"msg": "alpha"})")});

        QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        wired->Opener()->Open({fixtureA.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        const auto columnsBefore = wired->ActiveSession()->Model()->Layout().Columns().size();
        QVERIFY2(columnsBefore > 0, "fixture must produce at least one column");

        // `{}` parses cleanly into a default config; without the
        // explicit reject this would wipe the live columns.
        const QTemporaryDir emptyDir;
        QVERIFY(emptyDir.isValid());
        const QString emptyPath = QDir(emptyDir.path()).filePath(QStringLiteral("empty.json"));
        {
            std::ofstream stream(emptyPath.toStdString(), std::ios::binary);
            QVERIFY(stream.is_open());
            stream << "{}";
        }
        QVERIFY(!LooksLikeConfiguration(emptyPath));
        QCoreApplication::processEvents();

        QCOMPARE(wired->ActiveSession()->Model()->Layout().Columns().size(), columnsBefore);
    }

    // Recent Sessions lists every session whose source can be
    // opened again, and no other.
    void TestClosingListsEverySourceThatCanBeOpenedAgain()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));

        // Case A: a followed file.
        {
            auto wired = std::make_unique<TestWindow>(mTheme, &manager);
            FakeSource(*wired->ActiveSession())
                .Describe(
                    loglib::SourceDescriptor{
                        .kind = loglib::SourceDescriptor::Kind::File,
                        .locators = {{.path = "/tmp/live.log", .key = "/tmp/live.log"}},
                        .follow = true,
                    }
                );
            FakeSource(*wired->ActiveSession()).StartStream({});

            wired->close();
            QCoreApplication::processEvents();

            QCOMPARE(manager.Recent().size(), 1);
            QCOMPARE(manager.Recent().front().kind, RecentSession::Kind::FollowedFile);
        }

        // Case B: a network stream.
        {
            auto wired = std::make_unique<TestWindow>(mTheme, &manager);
            FakeSource(*wired->ActiveSession())
                .Describe(
                    loglib::SourceDescriptor{
                        .kind = loglib::SourceDescriptor::Kind::NetworkStream,
                        .locators = {{.path = "tcp://127.0.0.1:5170", .key = "tcp://127.0.0.1:5170"}},
                    }
                );
            FakeSource(*wired->ActiveSession()).StartStream({});

            wired->close();
            QCoreApplication::processEvents();

            QCOMPARE(manager.Recent().size(), 2);
            QCOMPARE(manager.Recent().front().kind, RecentSession::Kind::NetworkStream);
        }

        // Case C: standard input, whose other end is gone.
        {
            auto wired = std::make_unique<TestWindow>(mTheme, &manager);
            FakeSource(*wired->ActiveSession())
                .Describe(
                    loglib::SourceDescriptor{
                        .kind = loglib::SourceDescriptor::Kind::Stdin,
                        .locators = {{.path = "<stdin>", .key = "<stdin>"}},
                    }
                );
            FakeSource(*wired->ActiveSession()).StartStream({});

            wired->close();
            QCoreApplication::processEvents();

            QCOMPARE(manager.Recent().size(), 2);
        }
    }

    // -------------------------------------------------------------------------
    // MainWindow lifecycle regressions.
    // -------------------------------------------------------------------------

    void TestOpenRecentSessionDropsCorruptEntry()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        const QString database = sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite"));
        SessionStore manager(TestSettings(), database);

        loglib::LogConfiguration cfg;
        cfg.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::File,
            .locators = {{.path = "C:/logs/will-be-corrupted.json", .key = "C:/logs/will-be-corrupted.json"}},
        };
        const QString id = SaveListedSession(manager, cfg);
        static_cast<void>(
            SessionDatabase(database).Run(QStringLiteral("UPDATE session SET configuration = 'this is not json {{'"))
        );

        auto wired = std::make_unique<TestWindow>(mTheme, &manager);
        wired->Opener()->OpenRecent(id);
        QCoreApplication::processEvents();

        QCOMPARE(TestPrompts().Messages().size(), 1);
        QVERIFY2(manager.Recent().isEmpty(), "An entry that cannot be read is removed");
    }

    // `RestoreLastSessionOnLaunch` round-trip; default is `true`.
    void TestRestoreLastSessionOnLaunchPreferenceRoundTrip()
    {
        QSettings &settings = TestStore();
        const QVariant previous = settings.value(QStringLiteral("recentSessions/restoreLastSessionOnLaunch"));
        auto restoreGuard = qScopeGuard([&]() {
            QSettings &restore = TestStore();
            if (previous.isValid())
            {
                restore.setValue(QStringLiteral("recentSessions/restoreLastSessionOnLaunch"), previous);
            }
            else
            {
                restore.remove(QStringLiteral("recentSessions/restoreLastSessionOnLaunch"));
            }
            restore.sync();
        });

        settings.remove(QStringLiteral("recentSessions/restoreLastSessionOnLaunch"));
        settings.sync();
        QVERIFY2(
            TestSettings().RestoreLastSession(),
            "default RestoreLastSessionOnLaunch must be true when the key is absent"
        );

        TestSettings().SetRestoreLastSession(false);
        QVERIFY(!TestSettings().RestoreLastSession());

        TestSettings().SetRestoreLastSession(true);
        QVERIFY(TestSettings().RestoreLastSession());
    }
};

QTEST_MAIN(SessionStoreWindowTest)
#include "session_store_window_test.moc"
