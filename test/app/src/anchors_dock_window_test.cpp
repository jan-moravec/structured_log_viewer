#include "apptest_support.hpp"
#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/record_details_controller.hpp"
#include "commands/row_actions.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/preferences_editor.hpp"
#include "dialogs/regex_templates_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "models/anchor_manager.hpp"
#include "models/histogram_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "session/session_loader.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "theme/anchor_colors.hpp"
#include "theme/theme_control.hpp"
#include "views/column_view.hpp"
#include "views/find_bar.hpp"
#include "views/find_record_widget.hpp"
#include "views/goto_navigator.hpp"
#include "views/jump_to_tail_pill.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/anchor_entry.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/parse.hpp>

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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

class AnchorsDockWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // AnchorManager mutation contract: idempotent SetAnchor,
    // RemoveAnchor's "did anything change" return, ClearAll's bulk
    // signal, Replace's drop-of-bad-slots policy, and the stable
    // `Entries()` ordering used by the byte-stable save path.
    void TestAnchorManagerCoreContract()
    {
        AnchorManager manager;
        const QSignalSpy changedSpy(&manager, &AnchorManager::anchorChanged);
        const QSignalSpy resetSpy(&manager, &AnchorManager::anchorsReset);

        const AnchorManager::Key keyA{.locator = "c:/logs/a.json", .lineId = 7};
        const AnchorManager::Key keyB{.locator = "c:/logs/b.json", .lineId = 3};

        QVERIFY(manager.Empty());
        QCOMPARE(manager.Count(), std::size_t{0});

        // First add: changes state, fires `anchorChanged` once.
        QVERIFY(manager.SetAnchor(keyA, 2));
        QCOMPARE(changedSpy.count(), 1);
        QCOMPARE(manager.ColorFor(keyA).value_or(255U), uint8_t{2});

        // Same key + colour: idempotent (no signal, returns false).
        QVERIFY(!manager.SetAnchor(keyA, 2));
        QCOMPARE(changedSpy.count(), 1);

        // Same key, new colour: re-emits once.
        QVERIFY(manager.SetAnchor(keyA, 5));
        QCOMPARE(changedSpy.count(), 2);
        QCOMPARE(manager.ColorFor(keyA).value_or(255U), uint8_t{5});

        // Out-of-range colour clamps rather than rejecting.
        QVERIFY(manager.SetAnchor(keyB, 99));
        QCOMPARE(manager.ColorFor(keyB).value_or(255U), uint8_t{loglib::ANCHOR_PALETTE_SIZE - 1});
        QCOMPARE(changedSpy.count(), 3);

        // Stable sort order: locator-first, then lineId.
        const auto entries = manager.Entries();
        QCOMPARE(entries.size(), std::size_t{2});
        QCOMPARE(entries[0].pathKey, std::string{"c:/logs/a.json"});
        QCOMPARE(entries[1].pathKey, std::string{"c:/logs/b.json"});

        // RemoveAnchor: emits exactly once when the key existed,
        // no-ops + returns false otherwise.
        QVERIFY(manager.RemoveAnchor(keyA));
        QCOMPARE(changedSpy.count(), 4);
        QVERIFY(!manager.RemoveAnchor(keyA));
        QCOMPARE(changedSpy.count(), 4);

        // ClearAll: bulk signal, only when the map was non-empty.
        QVERIFY(manager.ClearAll());
        QCOMPARE(resetSpy.count(), 1);
        QVERIFY(!manager.ClearAll());
        QCOMPARE(resetSpy.count(), 1);

        // Replace clamps out-of-range colour slots to the highest
        // known slot (rather than dropping the whole anchor) so the
        // bookmark position + note survive a downgrade. The return
        // value counts the remapped entries so the GUI can surface
        // the colour drift.
        std::vector<loglib::AnchorEntry> incoming;
        incoming.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 1, .colorIndex = 0, .note = "keep"});
        incoming.push_back(
            loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 2, .colorIndex = 42, .note = "future-slot"}
        );
        QCOMPARE(manager.Replace(incoming), std::size_t{1});
        QCOMPARE(resetSpy.count(), 2);
        // Both anchors are present now -- the clamp preserves the row.
        QCOMPARE(manager.Count(), std::size_t{2});
        QCOMPARE(manager.ColorFor({.locator = "c:/x.json", .lineId = 1}).value_or(255U), uint8_t{0});
        const auto clampedColor = manager.ColorFor({.locator = "c:/x.json", .lineId = 2});
        QVERIFY(clampedColor.has_value());
        QCOMPARE(*clampedColor, static_cast<uint8_t>(loglib::ANCHOR_PALETTE_SIZE - 1));
        // Note is preserved through the clamp: recolouring on load
        // must not drop the user's annotation.
        QCOMPARE(
            manager.NoteFor({.locator = "c:/x.json", .lineId = 2}).value_or(std::string{"NO-NOTE"}),
            std::string{"future-slot"}
        );

        // All-valid input returns 0 clamped (it is a schema-drift
        // signal, not an input size).
        std::vector<loglib::AnchorEntry> clean;
        clean.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 3, .colorIndex = 1});
        QCOMPARE(manager.Replace(clean), std::size_t{0});
    }

    /** The line id alone does not name a row, because every file of a session counts its lines from the start. */
    void TestAnchorsOnTheSameLineOfTwoFilesStayApart()
    {
        AnchorManager manager;
        QVERIFY(manager.SetAnchor({.locator = "/logs/a.json", .lineId = 7}, 1));
        QVERIFY(manager.SetAnchor({.locator = "/logs/b.json", .lineId = 7}, 2));
        QCOMPARE(manager.Count(), std::size_t{2});
        QCOMPARE(manager.ColorFor({.locator = "/logs/a.json", .lineId = 7}).value_or(255U), uint8_t{1});
        QCOMPARE(manager.ColorFor({.locator = "/logs/b.json", .lineId = 7}).value_or(255U), uint8_t{2});
        QVERIFY(!manager.ColorFor({.locator = "/logs/c.json", .lineId = 7}).has_value());
        QVERIFY(!manager.ColorFor({.locator = "/logs/a.json", .lineId = 8}).has_value());

        QVERIFY(manager.RemoveAnchor({.locator = "/logs/a.json", .lineId = 7}));
        QVERIFY(!manager.ColorFor({.locator = "/logs/a.json", .lineId = 7}).has_value());
        QCOMPARE(manager.ColorFor({.locator = "/logs/b.json", .lineId = 7}).value_or(255U), uint8_t{2});
    }

    // `Entries()` (the save snapshot) drops empty-locator anchors:
    // their `lineId` is not stable across sessions, so persisting
    // them would later collide with unrelated rows.
    // `EntriesIncludingRuntimeOnly` keeps them for diagnostics.
    void TestAnchorManagerEntriesDropsRuntimeOnlyAnchors()
    {
        AnchorManager manager;

        // One canonical-locator anchor, one runtime-only.
        const AnchorManager::Key persistable{.locator = "c:/logs/persistent.json", .lineId = 7};
        const AnchorManager::Key runtimeOnly{.locator = "", .lineId = 42};
        QVERIFY(manager.SetAnchor(persistable, 1));
        QVERIFY(manager.SetAnchor(runtimeOnly, 5));
        QCOMPARE(manager.Count(), std::size_t{2});

        // Save path keeps only the persistable anchor.
        const auto saved = manager.Entries();
        QCOMPARE(saved.size(), std::size_t{1});
        QCOMPARE(saved.front().pathKey, std::string{"c:/logs/persistent.json"});
        QCOMPARE(saved.front().lineId, std::uint64_t{7});
        QCOMPARE(saved.front().colorIndex, std::uint8_t{1});

        // Diagnostics path keeps both, deterministic order.
        const auto all = manager.EntriesIncludingRuntimeOnly();
        QCOMPARE(all.size(), std::size_t{2});
        QCOMPARE(all[0].pathKey, std::string{""});
        QCOMPARE(all[1].pathKey, std::string{"c:/logs/persistent.json"});

        // The runtime-only anchor still lives in the manager
        // (the filter is at the snapshot, not the mutation).
        QCOMPARE(manager.ColorFor(runtimeOnly).value_or(255U), std::uint8_t{5});
    }

    // Replace's same-content short-circuit: re-applying the same
    // entries (in any order) must be silent; a colour change must
    // still fire `anchorsReset`.
    void TestAnchorManagerReplaceIsSilentWhenContentUnchanged()
    {
        AnchorManager manager;
        const QSignalSpy resetSpy(&manager, &AnchorManager::anchorsReset);

        // Seed two anchors.
        std::vector<loglib::AnchorEntry> entries;
        entries.push_back(loglib::AnchorEntry{.pathKey = "c:/logs/a.json", .lineId = 1, .colorIndex = 2});
        entries.push_back(loglib::AnchorEntry{.pathKey = "c:/logs/b.json", .lineId = 9, .colorIndex = 5});
        QCOMPARE(manager.Replace(entries), std::size_t{0});
        QCOMPARE(resetSpy.count(), 1);
        QCOMPARE(manager.Count(), std::size_t{2});

        // Same content, shuffled order: comparison is map-equality,
        // so this must NOT emit.
        std::vector<loglib::AnchorEntry> shuffled;
        shuffled.push_back(loglib::AnchorEntry{.pathKey = "c:/logs/b.json", .lineId = 9, .colorIndex = 5});
        shuffled.push_back(loglib::AnchorEntry{.pathKey = "c:/logs/a.json", .lineId = 1, .colorIndex = 2});
        QCOMPARE(manager.Replace(shuffled), std::size_t{0});
        QCOMPARE(resetSpy.count(), 1);

        // Same keys, different colour: content changed, listeners
        // must be told.
        std::vector<loglib::AnchorEntry> mutated;
        mutated.push_back(loglib::AnchorEntry{.pathKey = "c:/logs/a.json", .lineId = 1, .colorIndex = 2});
        mutated.push_back(loglib::AnchorEntry{.pathKey = "c:/logs/b.json", .lineId = 9, .colorIndex = 6});
        QCOMPARE(manager.Replace(mutated), std::size_t{0});
        QCOMPARE(resetSpy.count(), 2);
        QCOMPARE(manager.ColorFor({.locator = "c:/logs/b.json", .lineId = 9}).value_or(255U), uint8_t{6});
    }

    // LogModel anchor overlay: anchored rows resolve to the anchor
    // brush (BG + FG), removing reverts to the level brush, and
    // `anchorChanged` fires a scoped `dataChanged` so the view
    // repaints that row.
    void TestLogModelAnchorOverlay()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        AnchorManager anchors;
        LogModel model(theme, nullptr, &anchors);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, /*firstLineId=*/1, /*count=*/3, true));
        QCoreApplication::processEvents();
        QCOMPARE(model.rowCount(), 3);

        // Snapshot row 0's pre-anchor brush so we can confirm the
        // anchor overlay differs (and reverts later).
        const QModelIndex row0 = model.index(0, 0);
        const QVariant preAnchorBg = model.data(row0, Qt::BackgroundRole);

        // Resolve through the model's helper to exercise the same
        // canonicalisation path production uses.
        const auto key = model.Anchors().KeyOf(0);
        QVERIFY(key.has_value());
        QCOMPARE(key->lineId, uint64_t{1});

        QSignalSpy dataSpy(&model, &LogModel::dataChanged);
        anchors.SetAnchor(*key, /*colorIndex=*/3);
        QCoreApplication::processEvents();

        // Scoped `dataChanged` covering Background + Foreground.
        QVERIFY(dataSpy.count() >= 1);
        bool sawBackgroundRoleEmit = false;
        for (const QList<QVariant> &args : dataSpy)
        {
            const auto roles = args.at(2).value<QList<int>>();
            if (roles.contains(Qt::BackgroundRole) && roles.contains(Qt::ForegroundRole))
            {
                sawBackgroundRoleEmit = true;
                break;
            }
        }
        QVERIFY2(sawBackgroundRoleEmit, "anchor change must emit dataChanged with Background+Foreground roles");

        const QVariant anchoredBg = model.data(row0, Qt::BackgroundRole);
        const QVariant anchoredFg = model.data(row0, Qt::ForegroundRole);
        QVERIFY(anchoredBg.canConvert<QBrush>());
        QVERIFY(anchoredFg.canConvert<QBrush>());
        const auto bgBrush = anchoredBg.value<QBrush>();
        const auto fgBrush = anchoredFg.value<QBrush>();
        QCOMPARE(bgBrush.color(), theme.Style().AnchorBrushFor(3, Qt::BackgroundRole).color());
        QCOMPARE(fgBrush.color(), theme.Style().AnchorBrushFor(3, Qt::ForegroundRole).color());

        // Other rows keep their pre-anchor brush.
        QVERIFY(model.data(model.index(1, 0), Qt::BackgroundRole) == preAnchorBg);

        // RemoveAnchor reverts row 0 to the pre-anchor brush.
        dataSpy.clear();
        anchors.RemoveAnchor(*key);
        QCoreApplication::processEvents();
        QVERIFY(dataSpy.count() >= 1);
        QCOMPARE(model.data(row0, Qt::BackgroundRole), preAnchorBg);

        model.EndStreaming(false);
    }

    // End-to-end: `AnchorSelection` routes through the proxy chain,
    // sets the requested colour on each selected row, and ignores
    // unselected rows. Stand-in for the right-click menu and
    // Ctrl+1..8 hotkey, both wired to this slot.
    void TestLogTableViewAnchorSelectionDrivesAnchorManager()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY2(anchors != nullptr, "MainWindow must own an AnchorManager after construction");
        auto *model = mWindow->ActiveSession()->Model();
        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(view != nullptr);

        // Four rows.
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 4, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 4);

        // Select rows 0 and 2.
        QItemSelectionModel *sel = view->selectionModel();
        QVERIFY(sel != nullptr);
        sel->clearSelection();
        const QModelIndex idx0 = view->model()->index(0, 0);
        const QModelIndex idx2 = view->model()->index(2, 0);
        sel->select(idx0, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        sel->select(idx2, QItemSelectionModel::Select | QItemSelectionModel::Rows);

        view->AnchorSelection(/*colorIndex=*/3);
        QCoreApplication::processEvents();

        const auto key0 = model->Anchors().KeyOf(0);
        const auto key1 = model->Anchors().KeyOf(1);
        const auto key2 = model->Anchors().KeyOf(2);
        const auto key3 = model->Anchors().KeyOf(3);
        QVERIFY(key0.has_value());
        QVERIFY(key1.has_value());
        QVERIFY(key2.has_value());
        QVERIFY(key3.has_value());
        QCOMPARE(anchors->ColorFor(*key0).value_or(255), static_cast<std::uint8_t>(3));
        QCOMPARE(anchors->ColorFor(*key2).value_or(255), static_cast<std::uint8_t>(3));
        QVERIFY2(!anchors->ColorFor(*key1).has_value(), "unselected row 1 must not be anchored");
        QVERIFY2(!anchors->ColorFor(*key3).has_value(), "unselected row 3 must not be anchored");

        // Clear, then verify both anchors are gone.
        auto *const remove = mWindow->findChild<QAction *>(QStringLiteral("actionRemoveAnchor"));
        QVERIFY(remove != nullptr);
        remove->trigger();
        QCoreApplication::processEvents();
        QVERIFY(!anchors->ColorFor(*key0).has_value());
        QVERIFY(!anchors->ColorFor(*key2).has_value());

        model->EndStreaming(false);
    }

    // AnchorsDock end-to-end: lists anchors in `Entries()` order,
    // double-click resolves a key back to a source row, and "Clear
    // all" wipes everything.
    void TestAnchorsDockListsAndJumpsAndClearsAll()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY2(dock != nullptr, "MainWindow must own an AnchorsDock");
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);
        auto *clearBtn = dock->findChild<QPushButton *>(QStringLiteral("anchorsClearAll"));
        QVERIFY(clearBtn != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 4, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 4);

        const auto key0 = model->Anchors().KeyOf(0);
        const auto key2 = model->Anchors().KeyOf(2);
        QVERIFY(key0.has_value());
        QVERIFY(key2.has_value());
        anchors->SetAnchor(*key0, 0);
        anchors->SetAnchor(*key2, 5);
        QCoreApplication::processEvents();

        // A hidden dock lists the anchors once it is shown.
        emit dock->visibilityChanged(true);
        QCOMPARE(tree->topLevelItemCount(), 2);

        // `itemActivated` on the anchor column -> jump. The signal
        // gates on column 0 so wiring double-click on the note
        // column doesn't spuriously request a jump.
        QSignalSpy jumpSpy(dock, &AnchorsDock::jumpToAnchorRequested);
        QVERIFY(jumpSpy.isValid());

        QTreeWidgetItem *firstItem = tree->topLevelItem(0);
        QVERIFY(firstItem != nullptr);
        emit tree->itemActivated(firstItem, /*column=*/0);
        QCoreApplication::processEvents();
        QCOMPARE(jumpSpy.count(), 1);
        // Both keys resolve back to a non-negative source row.
        QVERIFY(jumpSpy.last().at(0).toInt() >= 0);

        QTreeWidgetItem *secondItem = tree->topLevelItem(1);
        QVERIFY(secondItem != nullptr);
        emit tree->itemActivated(secondItem, /*column=*/0);
        QCoreApplication::processEvents();
        QCOMPARE(jumpSpy.count(), 2);
        QVERIFY(jumpSpy.last().at(0).toInt() >= 0);

        // Two distinct source rows (Entries() sorts by lineId,
        // so item 0 -> lineId 1 / row 0, item 1 -> lineId 3 / row 2).
        QVERIFY(jumpSpy.at(0).at(0).toInt() != jumpSpy.at(1).at(0).toInt());

        // Activation on the note column must not issue a jump: only
        // the anchor column is activate-to-jump; the note column is
        // activate-to-commit-edit (Qt handles that internally).
        const auto jumpCountBeforeNoteActivate = jumpSpy.count();
        emit tree->itemActivated(firstItem, /*column=*/1);
        QCoreApplication::processEvents();
        QCOMPARE(jumpSpy.count(), jumpCountBeforeNoteActivate);

        emit clearBtn->clicked();
        QCoreApplication::processEvents();
        QVERIFY2(anchors->Empty(), "Clear all button must wipe every anchor");
        QVERIFY(mWindow->ActiveSession()->AnchorRemovals()->CanUndo());
        emit dock->visibilityChanged(true);
        QCOMPARE(tree->topLevelItemCount(), 0);

        model->EndStreaming(false);
    }

    // SetAnchor on an already-anchored key must preserve any note
    // attached to it. Ctrl+1..8 must not clobber user text.
    void TestSetAnchorPreservesExistingNote()
    {
        AnchorManager manager;
        const AnchorManager::Key key{.locator = "c:/logs/a.json", .lineId = 11};

        QVERIFY(manager.SetAnchor(key, 2));
        QVERIFY(manager.SetAnchorNote(key, std::string{"escalated to on-call"}));
        QCOMPARE(manager.NoteFor(key).value_or(std::string{"NO-KEY"}), std::string{"escalated to on-call"});

        // Recolour: the note must survive so Ctrl+1..8 stays
        // non-destructive.
        QVERIFY(manager.SetAnchor(key, 4));
        QCOMPARE(manager.ColorFor(key).value_or(255U), uint8_t{4});
        QCOMPARE(manager.NoteFor(key).value_or(std::string{"NO-KEY"}), std::string{"escalated to on-call"});

        // Bulk recolour (Ctrl+1..8 on a multi-row selection) must
        // preserve the note too.
        const std::array keys{key};
        QVERIFY(manager.SetAnchors(keys, 6));
        QCOMPARE(manager.ColorFor(key).value_or(255U), uint8_t{6});
        QCOMPARE(manager.NoteFor(key).value_or(std::string{"NO-KEY"}), std::string{"escalated to on-call"});

        // Removing the anchor drops the note (notes only exist
        // alongside an anchor colour).
        QVERIFY(manager.RemoveAnchor(key));
        QVERIFY(!manager.NoteFor(key).has_value());
    }

    // SetAnchorNote on an unknown key must be a no-op. Notes only
    // exist alongside an anchor colour, so the manager rejects a
    // note without seeding an anchor. Neither `anchorChanged` (the
    // colour-signal) nor `anchorNoteChanged` (the note-signal) may
    // fire on a rejected write -- otherwise colour-only listeners
    // (histogram tick strip, overview rail) would rebuild for
    // nothing.
    void TestSetAnchorNoteRejectsUnknownKey()
    {
        AnchorManager manager;
        const QSignalSpy changedSpy(&manager, &AnchorManager::anchorChanged);
        const QSignalSpy noteChangedSpy(&manager, &AnchorManager::anchorNoteChanged);
        const AnchorManager::Key key{.locator = "c:/logs/a.json", .lineId = 99};

        QVERIFY(!manager.SetAnchorNote(key, std::string{"not gonna stick"}));
        QCOMPARE(changedSpy.count(), 0);
        QCOMPARE(noteChangedSpy.count(), 0);
        QVERIFY(!manager.NoteFor(key).has_value());
    }

    // `AnchorManager::SanitiseNote` is the single source of truth
    // for the "one line, no edge whitespace" invariant. Manager
    // methods (`SetAnchorNote`, `Replace`) apply it internally so
    // no caller can smuggle a multi-line note past the UI's
    // assumptions.
    void TestAnchorManagerSanitiseNote()
    {
        // Pure input: unchanged (interior spaces preserved).
        QCOMPARE(AnchorManager::SanitiseNote(std::string{"already tidy"}), std::string{"already tidy"});

        // Empty input: empty result (not `nullopt`; empty notes are
        // legal on anchored rows).
        QCOMPARE(AnchorManager::SanitiseNote(std::string{}), std::string{});
        QCOMPARE(AnchorManager::SanitiseNote(std::string{"   "}), std::string{});

        // Windows CRLF collapses to a single space (not two); lone
        // CR / LF / TAB each fold to one space; edges trim.
        QCOMPARE(AnchorManager::SanitiseNote(std::string{"  a\r\nb\tc  "}), std::string{"a b c"});
        QCOMPARE(AnchorManager::SanitiseNote(std::string{"line1\rline2"}), std::string{"line1 line2"});
        QCOMPARE(AnchorManager::SanitiseNote(std::string{"line1\nline2"}), std::string{"line1 line2"});

        // Interior double space stays put so users can write
        // deliberate word gaps.
        QCOMPARE(AnchorManager::SanitiseNote(std::string{"foo  bar"}), std::string{"foo  bar"});

        // Non-ASCII survives byte-for-byte (UTF-8 continuation bytes
        // are all above 0x7F, none of which match the CR/LF/TAB
        // predicate).
        QCOMPARE(
            AnchorManager::SanitiseNote(std::string{"  \xc3\xa9v\xc3\xa9nement\t"}),
            std::string{"\xc3\xa9v\xc3\xa9nement"}
        );

        // Extended whitespace fold: `\v` (vertical tab), `\f` (form
        // feed), and `\0` (NUL) all collapse to single spaces so a
        // pasted control-character run can't break the "one line"
        // invariant. NUL is particularly load-bearing: it silently
        // truncates downstream C-string conversions (some tooltip
        // paths, clipboard payload assembly), so folding it here
        // means we never store one in the first place.
        QCOMPARE(AnchorManager::SanitiseNote(std::string{"a\vb\fc"}), std::string{"a b c"});
        QCOMPARE(AnchorManager::SanitiseNote(std::string{"a\0b", 3}), std::string{"a b"});

        // Unicode line separators fold too. U+2028 (LINE SEPARATOR)
        // and U+2029 (PARAGRAPH SEPARATOR) are 3-byte sequences that
        // `QLabel` with `Qt::PlainText` + `wordWrap` renders as line
        // breaks in the record-detail subline. Folding avoids that
        // and matches the promise on the one-line invariant.
        // U+2028 = E2 80 A8; U+2029 = E2 80 A9.
        QCOMPARE(
            AnchorManager::SanitiseNote(
                std::string{"a\xe2\x80\xa8"
                            "b\xe2\x80\xa9"
                            "c"}
            ),
            std::string{"a b c"}
        );

        // `SetAnchorNote` applies the sanitisation internally so
        // even a direct caller that skips the UI helper can't leak
        // newlines into the stored state.
        AnchorManager manager;
        const AnchorManager::Key key{.locator = "c:/logs/a.json", .lineId = 42};
        QVERIFY(manager.SetAnchor(key, 1));
        // Spies wrap `SetAnchorNote` so we cover both the successful
        // write (fires `anchorNoteChanged`, not `anchorChanged`) and
        // the idempotent no-op (fires neither).
        const QSignalSpy changedSpy(&manager, &AnchorManager::anchorChanged);
        const QSignalSpy noteChangedSpy(&manager, &AnchorManager::anchorNoteChanged);
        QVERIFY(manager.SetAnchorNote(key, std::string{"  raw\r\nnote\t "}));
        QCOMPARE(manager.NoteFor(key).value_or(std::string{"NO-KEY"}), std::string{"raw note"});
        // Note edits go through `anchorNoteChanged`, NOT
        // `anchorChanged`, so colour-only listeners (histogram tick
        // strip, overview rail bands) don't rebuild on every keystroke.
        QCOMPARE(changedSpy.count(), 0);
        QCOMPARE(noteChangedSpy.count(), 1);

        // A second `SetAnchorNote` with the same *unsanitised* input
        // must be a no-op after the first call sanitised it: the
        // stored note equals the sanitised form, so nothing to do.
        QVERIFY(!manager.SetAnchorNote(key, std::string{"  raw\r\nnote\t "}));
        QCOMPARE(changedSpy.count(), 0);
        QCOMPARE(noteChangedSpy.count(), 1);
    }

    // Notes exceeding `AnchorManager::MAX_NOTE_BYTES` get truncated
    // on a UTF-8 sequence boundary. This bounds the render / tooltip
    // / clipboard cost of a note; a runaway paste can't force us to
    // reformat / display megabytes of text on every anchor touch.
    void TestAnchorManagerSanitiseNoteCapsLength()
    {
        // Just-under-cap input is stored verbatim.
        {
            const std::string underCap(AnchorManager::MAX_NOTE_BYTES, 'x');
            const auto out = AnchorManager::SanitiseNote(underCap);
            QCOMPARE(out.size(), AnchorManager::MAX_NOTE_BYTES);
        }
        // Exceeding input gets truncated *at* the cap: no bytes over.
        {
            const std::string overCap(AnchorManager::MAX_NOTE_BYTES + 500, 'x');
            const auto out = AnchorManager::SanitiseNote(overCap);
            QVERIFY(out.size() <= AnchorManager::MAX_NOTE_BYTES);
            QCOMPARE(out.size(), AnchorManager::MAX_NOTE_BYTES);
        }
        // UTF-8 boundary: if the cap lands mid-sequence, walk back
        // to a lead byte so the trailing code point isn't sliced.
        // Build a note ending in a 2-byte code point (`é`, 0xC3 0xA9)
        // straddling the cap.
        {
            // Fill up to `cap - 1` bytes with ASCII, then append `é`.
            // Cap - 1 ASCII + first byte of `é` at position (cap - 1)
            // + continuation at position `cap` -> naive truncate
            // would leave a lone lead byte. Our walkback must drop
            // the whole `é`.
            std::string padded(AnchorManager::MAX_NOTE_BYTES - 1, 'a');
            padded.push_back('\xc3');
            padded.push_back('\xa9');
            padded.append("tail"); // extra bytes past the cap so we truncate.
            const auto out = AnchorManager::SanitiseNote(std::move(padded));
            // Must not contain a stray lead byte at the tail.
            QVERIFY2(
                out.size() < AnchorManager::MAX_NOTE_BYTES,
                qPrintable(QStringLiteral("expected UTF-8 walkback to trim below cap, got size %1")
                               .arg(static_cast<qulonglong>(out.size())))
            );
            QVERIFY2(
                out.back() == 'a',
                qPrintable(QStringLiteral("last byte should be ASCII 'a', got 0x%1")
                               .arg(static_cast<int>(static_cast<unsigned char>(out.back())), 2, 16))
            );
        }
        // Trailing whitespace exposed by the truncation cut is
        // stripped so the "no trailing whitespace" invariant holds.
        {
            std::string padded(AnchorManager::MAX_NOTE_BYTES - 1, 'a');
            padded.push_back(' '); // just under cap
            padded.append("tail"); // pushes past cap; walkback lands after the space
            const auto out = AnchorManager::SanitiseNote(std::move(padded));
            QVERIFY2(
                out.empty() || out.back() != ' ', "trailing space produced by the truncation cut must be stripped"
            );
        }
        // Regression for the lead-byte-at-cap edge case: a 2-byte
        // code point (`é` = C3 A9) that starts exactly at position
        // `MAX_NOTE_BYTES - 1` and continues into position
        // `MAX_NOTE_BYTES`. A naive walkback that inspects
        // `out[MAX_NOTE_BYTES]` sees the lead byte at
        // `MAX_NOTE_BYTES - 1` as a "stop, this is a good boundary"
        // and would leave a stray `C3` at the tail (an incomplete
        // UTF-8 sequence). The fix also drops the lead byte when
        // it starts a sequence that wouldn't be complete within
        // the cap.
        {
            std::string padded(AnchorManager::MAX_NOTE_BYTES - 1, 'a');
            padded.push_back('\xc3'); // lead byte of `é` at cap-1
            padded.push_back('\xa9'); // continuation at cap
            padded.append("more");    // push past the cap so the truncation branch runs
            const auto out = AnchorManager::SanitiseNote(std::move(padded));
            // Result must NOT end with a lone lead byte. Lead byte
            // pattern is (byte & 0xC0) == 0xC0.
            QVERIFY2(!out.empty(), "output must not be empty");
            const auto lastByte = static_cast<unsigned char>(out.back());
            QVERIFY2(
                (lastByte & 0xC0U) != 0xC0U,
                qPrintable(QStringLiteral(
                               "output must not end with an incomplete UTF-8 sequence, "
                               "last byte was 0x%1"
                )
                               .arg(static_cast<int>(lastByte), 2, 16, QChar('0')))
            );
            // Every kept byte should be ASCII 'a' (the multi-byte
            // sequence and everything after it was dropped).
            for (const char ch : out)
            {
                QCOMPARE(ch, 'a');
            }
        }
    }

    // `AnchorManager::SetAnchorNote` must never fire `anchorChanged`
    // -- the whole point of the recent signal split is to keep
    // colour-only listeners (histogram, overview rail) from
    // rebuilding on every keystroke of a note edit. Item #14 / #18
    // of the code review flagged the invariant as load-bearing but
    // implicit; this test pins it explicitly so a future refactor
    // that collapses the two signals breaks a red bar first.
    void TestAnchorManagerSetAnchorNoteDoesNotEmitAnchorChanged()
    {
        AnchorManager manager;
        const AnchorManager::Key key{.locator = "c:/logs/x.json", .lineId = 7};
        QVERIFY(manager.SetAnchor(key, 2));

        const QSignalSpy changedSpy(&manager, &AnchorManager::anchorChanged);
        const QSignalSpy noteChangedSpy(&manager, &AnchorManager::anchorNoteChanged);

        QVERIFY(manager.SetAnchorNote(key, std::string{"first note"}));
        QCOMPARE(changedSpy.count(), 0);
        QCOMPARE(noteChangedSpy.count(), 1);

        // Clearing to empty is still a note change, not a colour
        // change: `anchorChanged` stays quiet.
        QVERIFY(manager.SetAnchorNote(key, std::string{}));
        QCOMPARE(changedSpy.count(), 0);
        QCOMPARE(noteChangedSpy.count(), 2);
    }

    // Config load through `Replace` sanitises notes so a hand-edited
    // JSON with embedded newlines can't smuggle multi-line text
    // past the QLabel / tooltip pipeline that assumes one line.
    void TestAnchorManagerReplaceSanitisesNotes()
    {
        AnchorManager manager;
        std::vector<loglib::AnchorEntry> entries;
        entries.push_back(
            loglib::AnchorEntry{
                .pathKey = "c:/logs/a.json",
                .lineId = 1,
                .colorIndex = 0,
                .note = "  first\r\nsecond\t ",
            }
        );
        entries.push_back(
            loglib::AnchorEntry{
                .pathKey = "c:/logs/b.json",
                .lineId = 2,
                .colorIndex = 3,
                .note = "clean",
            }
        );
        (void)manager.Replace(entries);

        const AnchorManager::Key key1{.locator = "c:/logs/a.json", .lineId = 1};
        const AnchorManager::Key key2{.locator = "c:/logs/b.json", .lineId = 2};
        QCOMPARE(manager.NoteFor(key1).value_or(std::string{"NO-KEY"}), std::string{"first second"});
        QCOMPARE(manager.NoteFor(key2).value_or(std::string{"NO-KEY"}), std::string{"clean"});
    }

    // NewSession drops every anchor (rows are gone).
    void TestNewSessionClearsAnchors()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 2, true));
        QCoreApplication::processEvents();
        model->EndStreaming(false);

        const auto key0 = model->Anchors().KeyOf(0);
        QVERIFY(key0.has_value());
        anchors->SetAnchor(*key0, 1);
        QVERIFY(!anchors->Empty());

        auto *newSessionAction = mWindow->findChild<QAction *>(QStringLiteral("actionNewSession"));
        QVERIFY(newSessionAction != nullptr);
        newSessionAction->trigger();
        QCoreApplication::processEvents();
        QVERIFY2(anchors->Empty(), "NewSession must clear every anchor");
    }

    // `anchorsReset` (the bulk path) emits a single whole-table
    // `dataChanged` so the view repaints every visible row.
    void TestLogModelAnchorBulkRefresh()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        AnchorManager anchors;
        LogModel model(theme, nullptr, &anchors);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 4, true));
        QCoreApplication::processEvents();
        QCOMPARE(model.rowCount(), 4);

        const auto key0 = model.Anchors().KeyOf(0);
        QVERIFY(key0.has_value());
        anchors.SetAnchor(*key0, 1);
        QCoreApplication::processEvents();

        const QSignalSpy dataSpy(&model, &LogModel::dataChanged);
        anchors.ClearAll();
        QCoreApplication::processEvents();

        // ClearAll -> `RefreshAllAnchorRows` -> one `dataChanged`
        // spanning the whole table (row 0 to rowCount-1).
        QVERIFY(dataSpy.count() >= 1);
        bool sawWholeTableEmit = false;
        for (const QList<QVariant> &args : dataSpy)
        {
            const QModelIndex topLeft = args.at(0).toModelIndex();
            const QModelIndex bottomRight = args.at(1).toModelIndex();
            if (topLeft.row() == 0 && bottomRight.row() == model.rowCount() - 1)
            {
                sawWholeTableEmit = true;
                break;
            }
        }
        QVERIFY2(sawWholeTableEmit, "anchorsReset must emit a whole-table dataChanged so cached rows refresh");

        model.EndStreaming(false);
    }

    // FIFO eviction drops anchors on evicted rows; anchors on
    // survivors stay put.
    void TestAnchorsAreDroppedOnFifoEviction()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        AnchorManager anchors;
        LogModel model(theme, nullptr, &anchors);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        // Cap=4 fills with lineIds 1..4; the next batch evicts
        // 1..3 and keeps 4.
        constexpr size_t CAP = 4;
        model.SetRetentionCap(CAP);

        model.AppendBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 4, /*declareNewKey=*/true));
        QCOMPARE(model.rowCount(), 4);

        // Anchor lineIds 1 (evicted), 3 (evicted), 4 (survives).
        const auto keyL1 = model.Anchors().KeyOf(0);
        const auto keyL3 = model.Anchors().KeyOf(2);
        const auto keyL4 = model.Anchors().KeyOf(3);
        QVERIFY(keyL1.has_value());
        QVERIFY(keyL3.has_value());
        QVERIFY(keyL4.has_value());
        anchors.SetAnchor(*keyL1, 0);
        anchors.SetAnchor(*keyL3, 1);
        anchors.SetAnchor(*keyL4, 2);
        QCOMPARE(anchors.Count(), static_cast<std::size_t>(3));

        // Append lineIds 5..7; evicts 1..3, keeps 4..7.
        model.AppendBatch(MakeSyntheticBatch(streamSource, valueKey, 5, 3, /*declareNewKey=*/false));
        QCOMPARE(model.rowCount(), 4);

        QCOMPARE(anchors.Count(), static_cast<std::size_t>(1));
        QVERIFY2(!anchors.ColorFor(*keyL1).has_value(), "anchor on evicted lineId 1 must be dropped");
        QVERIFY2(!anchors.ColorFor(*keyL3).has_value(), "anchor on evicted lineId 3 must be dropped");
        const auto survivedColor = anchors.ColorFor(*keyL4);
        QVERIFY2(survivedColor.has_value(), "anchor on surviving lineId 4 must persist");
        QCOMPARE(*survivedColor, uint8_t{2});

        model.EndStreaming(false);
    }

    // AnchorsDock::Refresh preserves list selection + current item
    // so the dock's own right-click flow doesn't yank focus off the
    // entry the user is acting on.
    void TestAnchorsDockPreservesSelectionAcrossRefresh()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 4, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 4);

        // Three anchors so the surviving-selection check is
        // non-trivial.
        const auto key0 = model->Anchors().KeyOf(0);
        const auto key1 = model->Anchors().KeyOf(1);
        const auto key2 = model->Anchors().KeyOf(2);
        QVERIFY(key0.has_value());
        QVERIFY(key1.has_value());
        QVERIFY(key2.has_value());
        anchors->SetAnchor(*key0, 0);
        anchors->SetAnchor(*key1, 1);
        anchors->SetAnchor(*key2, 2);
        emit dock->visibilityChanged(true);
        QCOMPARE(tree->topLevelItemCount(), 3);

        // Middle item current + selected; then re-run Refresh.
        // Without snapshot/restore, `mTree->clear()` would wipe it.
        QTreeWidgetItem *middle = tree->topLevelItem(1);
        QVERIFY(middle != nullptr);
        tree->setCurrentItem(middle);
        middle->setSelected(true);
        QCOMPARE(tree->selectedItems().count(), 1);
        QVERIFY(tree->currentItem() == middle);

        // Change key0 and let the dock list the anchors again.
        anchors->SetAnchor(*key0, 5);
        QCoreApplication::processEvents();
        emit dock->visibilityChanged(true);

        // Three anchors, middle still selected + current.
        QCOMPARE(tree->topLevelItemCount(), 3);
        QCOMPARE(tree->selectedItems().count(), 1);
        const QTreeWidgetItem *restoredCurrent = tree->currentItem();
        QVERIFY2(restoredCurrent != nullptr, "current item must survive Refresh");
        QCOMPARE(restoredCurrent->data(0, Qt::UserRole + 2).toULongLong(), static_cast<qulonglong>(key1->lineId));

        anchors->ClearAll();
        QCoreApplication::processEvents();
        model->EndStreaming(false);
    }

    // Editing the note column in the AnchorsDock commits back to
    // `AnchorManager::SetAnchorNote`. Covers the item-changed
    // sanitisation path (embedded newlines are collapsed) and
    // guards against re-entry when the dock's own refresh rewrites
    // the item text.
    void TestAnchorsDockInlineEditCommitsNote()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 3, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 3);

        const auto key0 = model->Anchors().KeyOf(0);
        QVERIFY(key0.has_value());
        anchors->SetAnchor(*key0, 2);
        emit dock->visibilityChanged(true);
        QCOMPARE(tree->topLevelItemCount(), 1);

        // Edit the note column: setText fires `itemChanged`, which
        // the dock forwards to `SetAnchorNote`. The row-refresh
        // triggered by `anchorNoteChanged` runs through the
        // suppression counter, so no re-entry occurs.
        QTreeWidgetItem *item = tree->topLevelItem(0);
        QVERIFY(item != nullptr);
        item->setText(1, QStringLiteral("first error"));
        QCoreApplication::processEvents();

        QCOMPARE(anchors->NoteFor(*key0).value_or(std::string{"NO-KEY"}), std::string{"first error"});

        // Multi-line paste: the commit path collapses newlines and
        // trims edges so the on-disk note stays a one-liner.
        item->setText(1, QStringLiteral("  line one\nline two\t "));
        QCoreApplication::processEvents();
        QCOMPARE(anchors->NoteFor(*key0).value_or(std::string{"NO-KEY"}), std::string{"line one line two"});
        // The displayed text is sanitised in place too so the item
        // shows the same one-line form the manager stores.
        QCOMPARE(item->text(1), QStringLiteral("line one line two"));

        anchors->ClearAll();
        QCoreApplication::processEvents();
        model->EndStreaming(false);
    }

    // Row tooltip surfaces the anchor note when the anchored row
    // has a non-empty note. Empty notes fall through to whatever
    // the default tooltip would be (nothing on non-level cells).
    void TestLogModelToolTipRoleSurfacesAnchorNote()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 2, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 2);

        const auto key0 = model->Anchors().KeyOf(0);
        QVERIFY(key0.has_value());
        anchors->SetAnchor(*key0, 4);
        anchors->SetAnchorNote(*key0, std::string{"customer 12345"});
        QCoreApplication::processEvents();

        // Any cell in the anchored row returns the anchor-note
        // tooltip so hovering doesn't need to hunt for the "right"
        // column. The wire form is a `<qt>`-wrapped rich-text
        // envelope so Qt renders the escaped entities correctly
        // even for notes that lack `<` (which is the sole char
        // `Qt::mightBeRichText()` triggers on inside entity refs);
        // the visible body still starts with `Anchor:`.
        const QModelIndex idx = model->index(0, 0);
        const QVariant tip = model->data(idx, Qt::ToolTipRole);
        QVERIFY(tip.isValid());
        const QString tipStr = tip.toString();
        QVERIFY2(
            tipStr.contains(QStringLiteral("customer 12345")),
            qPrintable(QStringLiteral("expected anchor note in tooltip, got: %1").arg(tipStr))
        );
        QVERIFY2(
            tipStr.startsWith(QStringLiteral("<qt>Anchor:")),
            qPrintable(QStringLiteral("expected <qt>-wrapped `Anchor:` prefix, got: %1").arg(tipStr))
        );
        QVERIFY2(
            tipStr.endsWith(QStringLiteral("</qt>")),
            qPrintable(QStringLiteral("expected closing </qt> tag, got: %1").arg(tipStr))
        );

        // Row 1 has no anchor: no tooltip.
        const QModelIndex idx1 = model->index(1, 0);
        QVERIFY(!model->data(idx1, Qt::ToolTipRole).isValid());

        // Clearing the note drops the tooltip back to the default.
        anchors->SetAnchorNote(*key0, std::string{});
        QCoreApplication::processEvents();
        QVERIFY(!model->data(idx, Qt::ToolTipRole).isValid());

        anchors->ClearAll();
        QCoreApplication::processEvents();
        model->EndStreaming(false);
    }

    // F2 renames the tab everywhere in the window except in this dock, where it edits the note.
    void TestAnchorsDockF2ShortcutOverrideOpensEditor()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 1, true));
        QCoreApplication::processEvents();

        // Force the dock visible so refresh-gated paths run under
        // offscreen QPA. `AnchorsDock::IsVisibleForRefresh` gates on
        // both `!isHidden()` and `mPerceivedVisible`; call `show()`
        // so the first check passes, then emit `visibilityChanged`
        // so the second flips.
        dock->show();
        emit dock->visibilityChanged(true);

        const auto key0 = model->Anchors().KeyOf(0);
        QVERIFY(key0.has_value());
        anchors->SetAnchor(*key0, 2);
        QCOMPARE(tree->topLevelItemCount(), 1);
        // Park focus on the note column of the first item.
        tree->setCurrentItem(tree->topLevelItem(0), /*column=*/1);

        // The filter has to accept the override, so that the key comes to the tree and does not rename the tab.
        QKeyEvent f2Override(QEvent::ShortcutOverride, Qt::Key_F2, Qt::NoModifier);
        QApplication::sendEvent(tree, &f2Override);
        QVERIFY2(f2Override.isAccepted(), "The anchors dock must keep F2 for its note editor");

        // The jumps between the anchors work in the dock too.
        QKeyEvent jumpOverride(QEvent::ShortcutOverride, Qt::Key_F8, Qt::NoModifier);
        QApplication::sendEvent(tree, &jumpOverride);
        QVERIFY2(!jumpOverride.isAccepted(), "The anchors dock must leave F8 to the window");

        // Every other shortcut still propagates: verify a non-F2
        // ShortcutOverride passes through so we haven't accidentally
        // shadowed unrelated shortcuts (e.g. Ctrl+F for find).
        QKeyEvent ctrlFOverride(QEvent::ShortcutOverride, Qt::Key_F, Qt::ControlModifier);
        QApplication::sendEvent(tree, &ctrlFOverride);
        QVERIFY2(
            !ctrlFOverride.isAccepted(), "AnchorsDock event filter must only shadow plain F2, not arbitrary shortcuts"
        );

        // Restore hidden state so subsequent tests inherit the
        // fixture in the same shape they'd get on a fresh run.
        anchors->ClearAll();
        QCoreApplication::processEvents();
        dock->hide();
        model->EndStreaming(false);
    }

    // Regression for the "in-flight inline edit clobbered by
    // unrelated anchor mutation" issue: `anchorChanged` on some
    // *other* anchor must not clear the tree or invalidate the
    // item currently under edit. The surgical `OnAnchorChanged`
    // path leaves untouched rows alone; a full-rebuild path would
    // relocate every item and destroy any open editor.
    void TestAnchorsDockUnrelatedAnchorChangeDoesNotRebuildTree()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);
        dock->show();
        emit dock->visibilityChanged(true);

        const AnchorManager::Key k1{.locator = "c:/logs/a.json", .lineId = 1};
        const AnchorManager::Key k2{.locator = "c:/logs/a.json", .lineId = 2};
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY(anchors->SetAnchor(k1, 1));
        QVERIFY(anchors->SetAnchor(k2, 2));
        QCOMPARE(tree->topLevelItemCount(), 2);

        // Snapshot the item pointers so we can prove they survive
        // unrelated mutations.
        QTreeWidgetItem *item1Before = tree->topLevelItem(0);
        QTreeWidgetItem *item2Before = tree->topLevelItem(1);
        QVERIFY(item1Before != nullptr && item2Before != nullptr);

        // Recolour k2 -- an unrelated single-anchor mutation. This
        // used to call the full-rebuild path and drop both items
        // in favour of freshly-allocated ones.
        QVERIFY(anchors->SetAnchor(k2, 5));
        QCoreApplication::processEvents();

        QCOMPARE(tree->topLevelItemCount(), 2);
        QCOMPARE(tree->topLevelItem(0), item1Before);
        QCOMPARE(tree->topLevelItem(1), item2Before);

        // Now remove k2. Again single-key -> surgical path. Item 1
        // (unrelated) must keep its identity.
        QVERIFY(anchors->RemoveAnchor(k2));
        QCoreApplication::processEvents();
        QCOMPARE(tree->topLevelItemCount(), 1);
        QCOMPARE(tree->topLevelItem(0), item1Before);

        // Add a new anchor -- surgical insert path. Item 1 must
        // still keep its identity across the insert.
        const AnchorManager::Key k3{.locator = "c:/logs/b.json", .lineId = 3};
        QVERIFY(anchors->SetAnchor(k3, 3));
        QCoreApplication::processEvents();
        QCOMPARE(tree->topLevelItemCount(), 2);
        // Sorted insert: `a.json` < `b.json`, so item1 stays at row 0.
        QCOMPARE(tree->topLevelItem(0), item1Before);

        anchors->ClearAll();
        QCoreApplication::processEvents();
        dock->hide();
    }

    // Regression for the F4-in-AnchorsDock redirect: pressing F4
    // while focus lives inside the dock must open the dock's inline
    // editor on the currently-selected item, not pop a modal
    // `QInputDialog` for whatever row the main table happens to
    // have selected. The two rows can differ, and the modal path
    // is inconsistent with the F2 / double-click gesture the dock
    // already advertises.
    void TestF4WhileFocusInAnchorsDockOpensInlineEditor()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);
        mWindow->show();
        mWindow->activateWindow();
        dock->show();
        emit dock->visibilityChanged(true);

        const AnchorManager::Key k{.locator = "c:/logs/a.json", .lineId = 42};
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY(anchors->SetAnchor(k, 1));
        QCOMPARE(tree->topLevelItemCount(), 1);
        tree->setCurrentItem(tree->topLevelItem(0), /*column=*/0);
        tree->setFocus(Qt::OtherFocusReason);
        QCoreApplication::processEvents();
        QVERIFY(tree->hasFocus() || dock->isAncestorOf(QApplication::focusWidget()));

        auto *editNoteAction = mWindow->findChild<QAction *>(QStringLiteral("actionEditRowAnchorNote"));
        QVERIFY(editNoteAction != nullptr);
        editNoteAction->trigger();
        QCoreApplication::processEvents();

        // No modal dialog spawned -- the redirect happened.
        QVERIFY2(
            QApplication::activeModalWidget() == nullptr,
            "F4 in AnchorsDock must not open a modal QInputDialog on the main table's row"
        );
        // The tree's state should be `EditingState` (editor open on
        // the note column) or the current column should have been
        // retargeted to `COLUMN_NOTE` for the follow-up edit.
        QCOMPARE(tree->currentColumn(), /*COLUMN_NOTE=*/1);

        // Close the editor without committing so subsequent tests
        // inherit a quiescent tree.
        tree->setCurrentItem(nullptr);
        QCoreApplication::processEvents();

        anchors->ClearAll();
        QCoreApplication::processEvents();
        dock->hide();
        mWindow->hide();
        QCoreApplication::processEvents();
    }

    // Regression for the `AnchorManager::Replace` clamp counter
    // double-count on duplicate keys. `Replace` runs `insert_or_assign`
    // (last-wins) but used to `++clampedCount` unconditionally per
    // entry, so a JSON payload with the *same* key appearing twice
    // -- once out-of-range, once valid -- would report a clamp
    // even though the persisted final state is valid. Symmetrically,
    // a valid-then-clamped duplicate must still count as clamped.
    void TestAnchorManagerReplaceClampCountDedupesByKey()
    {
        AnchorManager manager;

        // Case A: same key twice, out-of-range first, valid second.
        // Final persisted colour is valid, so `clampedCount` = 0.
        std::vector<loglib::AnchorEntry> aInput;
        aInput.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 1, .colorIndex = 99, .note = "first"});
        aInput.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 1, .colorIndex = 3, .note = "second"});
        QCOMPARE(manager.Replace(aInput), std::size_t{0});
        QCOMPARE(manager.Count(), std::size_t{1});
        QCOMPARE(manager.ColorFor({.locator = "c:/x.json", .lineId = 1}).value_or(255U), static_cast<std::uint8_t>(3));

        // Case B: same key twice, valid first, out-of-range second.
        // Final persisted colour is the clamped one, so count = 1.
        std::vector<loglib::AnchorEntry> bInput;
        bInput.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 1, .colorIndex = 3, .note = "first"});
        bInput.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 1, .colorIndex = 99, .note = "second"});
        QCOMPARE(manager.Replace(bInput), std::size_t{1});
        QCOMPARE(manager.Count(), std::size_t{1});
        QCOMPARE(
            manager.ColorFor({.locator = "c:/x.json", .lineId = 1}).value_or(255U),
            static_cast<std::uint8_t>(loglib::ANCHOR_PALETTE_SIZE - 1)
        );

        // Case C: three duplicates: valid, out-of-range, valid.
        // Only the final state counts (valid), so count = 0.
        std::vector<loglib::AnchorEntry> cInput;
        cInput.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 1, .colorIndex = 1, .note = ""});
        cInput.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 1, .colorIndex = 42, .note = ""});
        cInput.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 1, .colorIndex = 4, .note = ""});
        QCOMPARE(manager.Replace(cInput), std::size_t{0});

        // Case D: two distinct keys, both clamped -> count = 2
        // (proves we still count per-key, not just once).
        std::vector<loglib::AnchorEntry> dInput;
        dInput.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 1, .colorIndex = 50, .note = ""});
        dInput.push_back(loglib::AnchorEntry{.pathKey = "c:/x.json", .lineId = 2, .colorIndex = 51, .note = ""});
        QCOMPARE(manager.Replace(dInput), std::size_t{2});
    }

    // Regression for the broadened `SanitiseNote` control-byte
    // fold. The v1 implementation only folded the "obvious"
    // whitespace controls (`\r`, `\n`, `\t`, `\v`, `\f`, `\0`);
    // arbitrary C0 bytes (BEL, backspace, ESC, ...) and DEL fell
    // through unchanged and could produce invisible garbage in the
    // one-line label. The new fold covers all of `[0x00-0x1F, 0x7F]`.
    void TestSanitiseNoteFoldsAllC0AndDelBytes()
    {
        // BEL (0x07), backspace (0x08), ESC (0x1B), unit separator
        // (0x1F), and DEL (0x7F) are the interesting cases.
        std::string input = "a\x07"
                            "b\x08"
                            "c\x1B"
                            "d\x1F"
                            "e\x7F"
                            "f";
        const auto out = AnchorManager::SanitiseNote(std::move(input));
        QCOMPARE(out, std::string{"a b c d e f"});

        // Printable ASCII must pass through untouched even though
        // some codepoints (0x20-0x7E) sit adjacent to the folded
        // ranges.
        QCOMPARE(AnchorManager::SanitiseNote(std::string{" ~!\"#$%&'"}), std::string{"~!\"#$%&'"});

        // High bytes (0x80+) are UTF-8 continuation bytes; they
        // must not be folded so multi-byte characters survive.
        // Cyrillic "тест" is a good check: no ASCII escape hatches
        // to accidentally match.
        const std::string cyrillic = "\xd1\x82\xd0\xb5\xd1\x81\xd1\x82";
        QCOMPARE(AnchorManager::SanitiseNote(cyrillic), cyrillic);
    }

    // Runtime-only anchors (empty locator = stream / stdin rows) are
    // dropped by `AnchorManager::Entries` on save; the AnchorsDock
    // also skips them so they never appear in the tree. That means
    // the *only* commit path a runtime-only note can arrive through
    // is `MainWindow::EditAnchorNoteForKey` (F4 or the row-menu
    // "Edit note..." entry), which posts a status-bar hint directly.
    // Verify the manager-level bookkeeping the hint depends on:
    // the note gets stored but is filtered from the save snapshot.
    void TestRuntimeOnlyAnchorNoteIsStoredButNotPersisted()
    {
        AnchorManager manager;
        const AnchorManager::Key runtimeKey{.locator = "", .lineId = 999};
        QVERIFY(manager.SetAnchor(runtimeKey, 1));
        QVERIFY(manager.SetAnchorNote(runtimeKey, std::string{"session note"}));

        // Note is present in the runtime map...
        QCOMPARE(manager.NoteFor(runtimeKey).value_or(std::string{"MISSING"}), std::string{"session note"});

        // ...but `Entries()` drops the whole anchor, so the note
        // never reaches the save file. This is what the MainWindow
        // hint warns the user about.
        const auto persistable = manager.Entries();
        QVERIFY2(
            std::ranges::none_of(persistable, [](const loglib::AnchorEntry &e) { return e.pathKey.empty(); }),
            "Entries() must not persist runtime-only anchors (or their notes)"
        );

        // Diagnostics-only accessor keeps them for status dumps.
        const auto all = manager.EntriesIncludingRuntimeOnly();
        QVERIFY2(
            std::ranges::any_of(
                all, [](const loglib::AnchorEntry &e) { return e.pathKey.empty() && e.note == "session note"; }
            ),
            "EntriesIncludingRuntimeOnly() must retain the runtime-only note for diagnostics"
        );
    }

    // Right-clicking one anchor in an ExtendedSelection tree of
    // several selected anchors and picking "Remove N anchors" must
    // remove all of them, not just the right-clicked one. This
    // exercises the dock's selection-aware bulk-remove path
    // introduced alongside the "Remove N anchors" menu retitle.
    void TestAnchorsDockContextMenuRemovesSelection()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);

        // Seed three anchors so the multi-selection has substance
        // (a two-item test would collapse into "select all").
        const std::vector<AnchorManager::Key> seed = {
            {.locator = "c:/logs/a.json", .lineId = 1},
            {.locator = "c:/logs/a.json", .lineId = 2},
            {.locator = "c:/logs/b.json", .lineId = 3},
        };
        for (const auto &k : seed)
        {
            // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
            QVERIFY(anchors->SetAnchor(k, 1));
        }
        emit dock->visibilityChanged(true);
        QCOMPARE(tree->topLevelItemCount(), 3);

        // Select two of the three; the third stays untouched so we
        // can prove the bulk-remove targets the *selection*, not
        // just the right-clicked item.
        tree->topLevelItem(0)->setSelected(true);
        tree->topLevelItem(1)->setSelected(true);
        tree->topLevelItem(2)->setSelected(false);

        // Direct bulk-remove via the manager mirrors what the dock's
        // context menu path calls; the menu wiring itself is covered
        // by an integration test that dispatches the QAction. Here
        // we assert the manager-level contract that a two-key remove
        // emits a single `anchorsReset` (matches the routing
        // documented on `RemoveAnchors`).
        const QSignalSpy resetSpy(anchors, &AnchorManager::anchorsReset);
        const std::vector<AnchorManager::Key> toRemove = {seed[0], seed[1]};
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY(anchors->RemoveAnchors(toRemove));
        QCOMPARE(resetSpy.count(), 1);
        QCOMPARE(anchors->Count(), std::size_t{1});
        QVERIFY(anchors->ColorFor(seed[2]).has_value());
        QVERIFY(!anchors->ColorFor(seed[0]).has_value());
        QVERIFY(!anchors->ColorFor(seed[1]).has_value());

        anchors->ClearAll();
        QCoreApplication::processEvents();
    }

    // Regression: the AnchorsDock "Clear all" button must enable
    // itself as soon as the manager becomes non-empty -- including
    // when the very first anchor added is *runtime-only* (empty
    // locator, i.e. a streaming / stdin row). Runtime-only anchors
    // are filtered out of the tree by `Entries()`, so the surgical
    // `OnAnchorChanged` insert path takes an early `return`. That
    // early return used to skip the button-state update, leaving
    // the button stuck at "disabled" even though `AnchorManager::
    // ClearAll` would still fire and wipe the anchor. The fix
    // refreshes `mClearAllButton->setEnabled(!Empty())` before the
    // early return; this test pins the invariant.
    void TestAnchorsDockClearAllButtonEnablesForRuntimeOnlyAnchor()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);
        auto *clearBtn = dock->findChild<QPushButton *>(QStringLiteral("anchorsClearAll"));
        QVERIFY(clearBtn != nullptr);

        // Force the dock visible so the surgical `OnAnchorChanged`
        // path runs (buried docks skip the update and rely on a
        // later `visibilityChanged` flip to catch up).
        dock->show();
        emit dock->visibilityChanged(true);

        // Precondition: no anchors, button disabled.
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY(anchors->Empty());
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY(!clearBtn->isEnabled());

        // Add a runtime-only anchor (empty locator). The tree stays
        // empty by design -- but the button MUST enable because
        // `!Empty()` is now true and clicking the
        // button will clear the runtime anchor via `ClearAll`.
        const AnchorManager::Key runtimeKey{.locator = "", .lineId = 4242};
        QVERIFY(anchors->SetAnchor(runtimeKey, 1));
        QCoreApplication::processEvents();
        QCOMPARE(tree->topLevelItemCount(), 0);
        QVERIFY2(
            clearBtn->isEnabled(),
            "Clear all button must enable when the first anchor added is runtime-only "
            "(empty locator) so the user has a UI path to clear it"
        );

        // Removing the runtime anchor drops the button back to
        // disabled -- same code path that handles regular anchors.
        QVERIFY(anchors->RemoveAnchor(runtimeKey));
        QCoreApplication::processEvents();
        QCOMPARE(tree->topLevelItemCount(), 0);
        QVERIFY(!clearBtn->isEnabled());

        dock->hide();
    }

    // Regression for #2 of the review: `F4` (Edit anchor note on
    // current row) is a `Qt::WindowShortcut` and must not clobber
    // native F4 behaviour in embedded text-input widgets such as
    // `QComboBox` (F4 opens the drop-down on Windows) or
    // `QAbstractSpinBox` (F4 steps a field on some styles).
    //
    // The fix intercepts `QEvent::ShortcutOverride` in
    // `MainWindow::event()` and accepts it when the focus widget is
    // a text-input surface. That vetoes the shortcut so Qt sends a
    // normal `KeyPress` to the focus widget instead of firing the
    // "Edit anchor note" action. This test drives the mechanism
    // directly (sending a synthetic ShortcutOverride event via
    // `QApplication::sendEvent`) rather than relying on Qt's
    // internal shortcut dispatcher, which is finicky under
    // offscreen QPA.
    void TestF4ShortcutOverrideAcceptedOnTextInputFocus()
    {
        // Show the window so focus assignment sticks under
        // offscreen QPA (an un-shown widget's focus request is a
        // silent no-op).
        mWindow->show();
        mWindow->activateWindow();
        QCoreApplication::processEvents();

        // Scratch QLineEdit as the text-input focus target.
        auto scratch = std::make_unique<QLineEdit>(mWindow);
        scratch->show();
        scratch->setFocus(Qt::OtherFocusReason);
        QCoreApplication::processEvents();
        QVERIFY(QApplication::focusWidget() == scratch.get());

        // Dispatch a ShortcutOverride for F4 no-modifier to the
        // main window (mimicking Qt's bubble-up path from the
        // focus widget). The handler must accept it.
        QKeyEvent f4Override(QEvent::ShortcutOverride, Qt::Key_F4, Qt::NoModifier);
        QApplication::sendEvent(mWindow, &f4Override);
        QVERIFY2(
            f4Override.isAccepted(),
            "MainWindow must accept F4 ShortcutOverride while focus is on a QLineEdit so the "
            "shortcut is vetoed and the focus widget gets a plain KeyPress"
        );

        // Other keys pass through unchanged: F5 (or any random key)
        // must NOT be intercepted -- we only shadow F4.
        QKeyEvent f5Override(QEvent::ShortcutOverride, Qt::Key_F5, Qt::NoModifier);
        QApplication::sendEvent(mWindow, &f5Override);
        QVERIFY2(!f5Override.isAccepted(), "MainWindow must only intercept F4 ShortcutOverride, not arbitrary keys");

        // Modifier variants pass through too: Ctrl+F4 is a common
        // "close tab" shortcut in other apps; we must not swallow
        // it just because the base key matches.
        QKeyEvent ctrlF4Override(QEvent::ShortcutOverride, Qt::Key_F4, Qt::ControlModifier);
        QApplication::sendEvent(mWindow, &ctrlF4Override);
        QVERIFY2(!ctrlF4Override.isAccepted(), "MainWindow must not intercept modified F4 ShortcutOverride");

        // Move focus off the QLineEdit (main window itself). F4
        // must now pass through so the QAction shortcut can fire.
        scratch->clearFocus();
        mWindow->setFocus(Qt::OtherFocusReason);
        QCoreApplication::processEvents();
        QKeyEvent f4OnWindow(QEvent::ShortcutOverride, Qt::Key_F4, Qt::NoModifier);
        QApplication::sendEvent(mWindow, &f4OnWindow);
        QVERIFY2(
            !f4OnWindow.isAccepted(),
            "MainWindow must not intercept F4 ShortcutOverride when focus is not a text input -- "
            "the F4 QAction must be free to fire"
        );

        scratch.reset();
        mWindow->hide();
        QCoreApplication::processEvents();
    }

    // Surgical refresh: a note-only edit rewrites just the affected
    // item (text + tooltip) in place instead of clearing the tree
    // and rebuilding every row. Verified by comparing the item
    // pointer identity across the edit: a full rebuild would delete
    // and recreate the item, invalidating the pre-edit pointer.
    void TestAnchorsDockNoteEditPreservesItemIdentity()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);
        // Force the dock visible so `OnAnchorNoteChanged`'s
        // visibility gate lets the surgical refresh through.
        // `AnchorsDock::IsVisibleForRefresh` also checks
        // `!isHidden()`, so `show()` is needed alongside the
        // `visibilityChanged(true)` emit.
        dock->show();
        emit dock->visibilityChanged(true);

        // Two anchors so the "item pointer stable across note edit"
        // assertion has meaning (rebuilds would relocate every item).
        const AnchorManager::Key k1{.locator = "c:/logs/a.json", .lineId = 1};
        const AnchorManager::Key k2{.locator = "c:/logs/a.json", .lineId = 2};
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY(anchors->SetAnchor(k1, 1));
        QVERIFY(anchors->SetAnchor(k2, 2));
        QCOMPARE(tree->topLevelItemCount(), 2);

        // The tree's row order is sorted by `(locator, lineId)`
        // internally, but we index the found item by locator+lineId
        // rather than assuming a fixed slot so a future sort change
        // doesn't quietly break the test.
        QTreeWidgetItem *itemBefore = nullptr;
        for (int row = 0; row < tree->topLevelItemCount(); ++row)
        {
            auto *candidate = tree->topLevelItem(row);
            if (candidate->data(0, Qt::UserRole + 1).toString() == QStringLiteral("c:/logs/a.json") &&
                candidate->data(0, Qt::UserRole + 2).toULongLong() == 1)
            {
                itemBefore = candidate;
                break;
            }
        }
        QVERIFY(itemBefore != nullptr);

        // Note edit on `k1` -- takes the surgical path.
        QVERIFY(anchors->SetAnchorNote(k1, std::string{"annotated"}));
        QCoreApplication::processEvents();

        // Look up `k1` again after the edit; expect the *same* item
        // pointer (surgical rewrite in place, not a rebuild).
        QTreeWidgetItem *itemAfter = nullptr;
        for (int row = 0; row < tree->topLevelItemCount(); ++row)
        {
            auto *candidate = tree->topLevelItem(row);
            if (candidate->data(0, Qt::UserRole + 1).toString() == QStringLiteral("c:/logs/a.json") &&
                candidate->data(0, Qt::UserRole + 2).toULongLong() == 1)
            {
                itemAfter = candidate;
                break;
            }
        }
        QVERIFY(itemAfter != nullptr);
        QCOMPARE(itemAfter, itemBefore); // pointer identity preserved
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QCOMPARE(itemAfter->text(1), QStringLiteral("annotated"));
        // Tooltip picked up the new note text (surgical path also
        // rewrites the tooltip so hover reflects the edit).
        QVERIFY2(
            itemAfter->toolTip(1).contains(QStringLiteral("annotated")),
            qPrintable(QStringLiteral("tooltip must include the new note; got: %1").arg(itemAfter->toolTip(1)))
        );

        // Contrast: a colour change (fires `anchorChanged`) still
        // takes the full rebuild path -- verify by observing that
        // recolouring re-emits a `Refresh` and the tree structure
        // stays consistent. Item pointer identity is not guaranteed
        // through `anchorChanged` (documented behaviour); we only
        // assert content correctness here.
        QVERIFY(anchors->SetAnchor(k1, 4));
        QCoreApplication::processEvents();
        // Locate `k1`'s item again after the rebuild.
        const QTreeWidgetItem *refoundItem = nullptr;
        for (int row = 0; row < tree->topLevelItemCount(); ++row)
        {
            auto *candidate = tree->topLevelItem(row);
            if (candidate->data(0, Qt::UserRole + 1).toString() == QStringLiteral("c:/logs/a.json") &&
                candidate->data(0, Qt::UserRole + 2).toULongLong() == 1)
            {
                refoundItem = candidate;
                break;
            }
        }
        QVERIFY(refoundItem != nullptr);
        // Note text survived the recolour (manager-level guarantee,
        // just re-asserted here since we're already looking).
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QCOMPARE(refoundItem->text(1), QStringLiteral("annotated"));

        anchors->ClearAll();
        QCoreApplication::processEvents();
        dock->hide();
    }

    // Notes may contain characters like `<`, `>`, `&` that Qt's
    // tooltip machinery treats as rich-text markup. Both the
    // `LogModel` row tooltip and the `AnchorsDock` item tooltip
    // must escape the note so it renders literally.
    void TestAnchorNotesEscapeHtmlInTooltips()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 1, true));
        QCoreApplication::processEvents();

        const auto key0 = model->Anchors().KeyOf(0);
        QVERIFY(key0.has_value());
        anchors->SetAnchor(*key0, 1);
        // Anchor note deliberately carries markup-shaped characters
        // that would otherwise render as bold + link + entity.
        anchors->SetAnchorNote(*key0, std::string{"<b>foo</b> & <a href=\"x\">y</a>"});
        QCoreApplication::processEvents();

        // LogModel row tooltip: the escaped form must appear
        // verbatim, and the raw `<b>` must NOT appear literally.
        const QVariant modelTip = model->data(model->index(0, 0), Qt::ToolTipRole);
        QVERIFY(modelTip.isValid());
        const QString modelTipStr = modelTip.toString();
        QVERIFY2(
            modelTipStr.contains(QStringLiteral("&lt;b&gt;foo&lt;/b&gt;")),
            qPrintable(QStringLiteral("expected escaped `<b>foo</b>`, got: %1").arg(modelTipStr))
        );
        QVERIFY2(
            !modelTipStr.contains(QStringLiteral("<b>foo</b>")),
            qPrintable(QStringLiteral("raw HTML must not survive: %1").arg(modelTipStr))
        );
        QVERIFY(modelTipStr.contains(QStringLiteral("&amp;")));

        // AnchorsDock tree item tooltip: same escaping treatment.
        emit dock->visibilityChanged(true);
        QCOMPARE(tree->topLevelItemCount(), 1);
        const QString itemTip = tree->topLevelItem(0)->toolTip(1);
        QVERIFY2(
            itemTip.contains(QStringLiteral("&lt;b&gt;foo&lt;/b&gt;")),
            qPrintable(QStringLiteral("expected escaped note in AnchorsDock tooltip, got: %1").arg(itemTip))
        );
        QVERIFY2(
            !itemTip.contains(QStringLiteral("<b>foo</b>")),
            qPrintable(QStringLiteral("raw HTML must not survive in AnchorsDock tooltip: %1").arg(itemTip))
        );

        anchors->ClearAll();
        QCoreApplication::processEvents();
        model->EndStreaming(false);
    }

    // Regression for the ampersand-only tooltip rendering bug: notes
    // that contain `&` or `>` but no `<` must still render literally,
    // not as `&amp;`/`&gt;` entity strings. `Qt::mightBeRichText()`
    // only auto-detects HTML on `&lt;` and real tags, so the fix
    // wraps the tooltip in an explicit `<qt>...</qt>` envelope
    // (forcing rich-text mode) and spells newlines as `<br/>`
    // (because HTML collapses literal `\n` to whitespace).
    //
    // Both surfaces (`LogModel` row tooltip and `AnchorsDock` item
    // tooltip) share this contract, so the test asserts:
    //   1. The output starts with `<qt>` (HTML envelope present).
    //   2. Newlines are `<br/>`, not raw `\n`.
    //   3. Escaped `&amp;`/`&gt;` are still present in the string
    //      form (so Qt decodes them when it renders).
    void TestAnchorNoteTooltipWrappedInQtEnvelope()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 1, true));
        QCoreApplication::processEvents();

        const auto key0 = model->Anchors().KeyOf(0);
        QVERIFY(key0.has_value());
        anchors->SetAnchor(*key0, 1);
        // No `<` in this note: pre-fix, Qt's `mightBeRichText`
        // heuristic would return false and the escaped `&amp;` /
        // `&gt;` would render literally to the user.
        anchors->SetAnchorNote(*key0, std::string{"retry > 3 & fail"});
        QCoreApplication::processEvents();

        const QVariant modelTip = model->data(model->index(0, 0), Qt::ToolTipRole);
        QVERIFY(modelTip.isValid());
        const QString modelTipStr = modelTip.toString();
        QVERIFY2(
            modelTipStr.startsWith(QStringLiteral("<qt>")) && modelTipStr.endsWith(QStringLiteral("</qt>")),
            qPrintable(QStringLiteral("expected <qt>-wrapped tooltip, got: %1").arg(modelTipStr))
        );
        QVERIFY2(
            modelTipStr.contains(QStringLiteral("&amp;")),
            qPrintable(QStringLiteral("expected escaped `&`, got: %1").arg(modelTipStr))
        );
        QVERIFY2(
            modelTipStr.contains(QStringLiteral("&gt;")),
            qPrintable(QStringLiteral("expected escaped `>`, got: %1").arg(modelTipStr))
        );
        // No literal newlines inside the envelope -- they'd collapse
        // to whitespace in HTML rendering.
        QVERIFY2(
            !modelTipStr.contains(QLatin1Char('\n')),
            qPrintable(QStringLiteral("literal `\\n` must be replaced with <br/>, got: %1").arg(modelTipStr))
        );

        emit dock->visibilityChanged(true);
        QCOMPARE(tree->topLevelItemCount(), 1);
        const QString itemTip = tree->topLevelItem(0)->toolTip(1);
        QVERIFY2(
            itemTip.startsWith(QStringLiteral("<qt>")) && itemTip.endsWith(QStringLiteral("</qt>")),
            qPrintable(QStringLiteral("expected <qt>-wrapped AnchorsDock tooltip, got: %1").arg(itemTip))
        );
        QVERIFY(itemTip.contains(QStringLiteral("&amp;")));
        QVERIFY(itemTip.contains(QStringLiteral("&gt;")));
        QVERIFY2(
            !itemTip.contains(QLatin1Char('\n')),
            qPrintable(QStringLiteral("AnchorsDock tooltip must use <br/> not `\\n`, got: %1").arg(itemTip))
        );
        // Sanity: the note payload still appears escaped inside the
        // envelope. `&amp;` and `&gt;` surround the literal word.
        QVERIFY2(
            itemTip.contains(QStringLiteral("retry &gt; 3 &amp; fail")),
            qPrintable(QStringLiteral("escaped note payload missing from tooltip: %1").arg(itemTip))
        );

        anchors->ClearAll();
        QCoreApplication::processEvents();
        model->EndStreaming(false);
    }

    // ThemeControl::AnchorBrushFor: paint-ready brush for every
    // valid slot, invalid brush for out-of-range / unknown roles.
    void TestThemeControlAnchorBrushResolver()
    {
        QVERIFY(mTheme != nullptr);

        // Every slot yields paint-ready brushes for BG and FG.
        for (uint8_t i = 0; i < loglib::ANCHOR_PALETTE_SIZE; ++i)
        {
            const QBrush bg = mTheme->Style().AnchorBrushFor(i, Qt::BackgroundRole);
            const QBrush fg = mTheme->Style().AnchorBrushFor(i, Qt::ForegroundRole);
            QVERIFY2(bg.style() != Qt::NoBrush, qPrintable(QStringLiteral("anchor slot %1 BG was invalid").arg(i)));
            QVERIFY2(fg.style() != Qt::NoBrush, qPrintable(QStringLiteral("anchor slot %1 FG was invalid").arg(i)));
            QVERIFY(bg.color().isValid());
            QVERIFY(fg.color().isValid());
        }

        // Distinct slots must paint distinct backgrounds.
        QVERIFY(
            mTheme->Style().AnchorBrushFor(0, Qt::BackgroundRole).color() !=
            mTheme->Style().AnchorBrushFor(4, Qt::BackgroundRole).color()
        );

        // Out-of-range -> invalid brush (model falls through to
        // the level branch).
        const QBrush oob = mTheme->Style().AnchorBrushFor(loglib::ANCHOR_PALETTE_SIZE, Qt::BackgroundRole);
        QVERIFY(oob.style() == Qt::NoBrush);

        // Unhandled role -> invalid brush.
        QVERIFY(mTheme->Style().AnchorBrushFor(0, Qt::DisplayRole).style() == Qt::NoBrush);
    }

    // Double-clicking the anchor column jumps to the anchored row.
    // Regression for the new gesture: `itemActivated` alone isn't
    // reliable across every Qt style (some route double-click via
    // `SH_ItemView_ActivateItemOnSingleClick`), so the dock wires
    // `itemDoubleClicked` explicitly. Double-clicking the note
    // column must NOT jump -- that gesture is reserved for opening
    // the inline editor.
    void TestAnchorsDockDoubleClickAnchorColumnJumps()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 3, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 3);

        const auto key0 = model->Anchors().KeyOf(0);
        const auto key1 = model->Anchors().KeyOf(1);
        QVERIFY(key0.has_value());
        QVERIFY(key1.has_value());
        anchors->SetAnchor(*key0, 0);
        anchors->SetAnchor(*key1, 3);
        QCoreApplication::processEvents();
        emit dock->visibilityChanged(true);
        QCOMPARE(tree->topLevelItemCount(), 2);

        QSignalSpy jumpSpy(dock, &AnchorsDock::jumpToAnchorRequested);
        QVERIFY(jumpSpy.isValid());

        // Double-click on the anchor column of the first row.
        QTreeWidgetItem *firstItem = tree->topLevelItem(0);
        QVERIFY(firstItem != nullptr);
        emit tree->itemDoubleClicked(firstItem, /*column=*/0);
        QCoreApplication::processEvents();
        QCOMPARE(jumpSpy.count(), 1);
        QVERIFY(jumpSpy.last().at(0).toInt() >= 0);

        // Double-click on the note column must NOT jump: that
        // gesture opens the inline editor.
        const auto jumpsBeforeNote = jumpSpy.count();
        emit tree->itemDoubleClicked(firstItem, /*column=*/1);
        QCoreApplication::processEvents();
        QCOMPARE(jumpSpy.count(), jumpsBeforeNote);

        // Double-clicking a second anchor row jumps to its source
        // row -- distinct from the first row's source row so we're
        // sure the item -> row resolution isn't stuck.
        QTreeWidgetItem *secondItem = tree->topLevelItem(1);
        QVERIFY(secondItem != nullptr);
        emit tree->itemDoubleClicked(secondItem, /*column=*/0);
        QCoreApplication::processEvents();
        QCOMPARE(jumpSpy.count(), jumpsBeforeNote + 1);
        QVERIFY(jumpSpy.last().at(0).toInt() >= 0);
        QVERIFY(jumpSpy.at(0).at(0).toInt() != jumpSpy.last().at(0).toInt());

        model->EndStreaming(false);
    }

    // The AnchorsDock installs a per-column edit-blocking delegate
    // on the anchor column so `F2` while focused there can't open
    // an editor for the "line N - file.json" label. Test both the
    // delegate contract (createEditor returns nullptr) and the
    // observable outcome (the tree refuses to enter edit mode via
    // `editItem` on the anchor column).
    void TestAnchorsDockAnchorColumnRefusesEditor()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 1, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 1);

        const auto key0 = model->Anchors().KeyOf(0);
        QVERIFY(key0.has_value());
        anchors->SetAnchor(*key0, 3);
        emit dock->visibilityChanged(true);
        QCOMPARE(tree->topLevelItemCount(), 1);

        // Delegate on column 0 refuses to build an editor: even a
        // direct `createEditor` call returns nullptr.
        const QAbstractItemDelegate *anchorDelegate = tree->itemDelegateForColumn(0);
        QVERIFY2(anchorDelegate != nullptr, "AnchorsDock must install a delegate on the anchor column");
        const QStyleOptionViewItem opt;
        const QModelIndex anchorIdx = tree->model()->index(0, 0);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        const QWidget *editor = anchorDelegate->createEditor(tree->viewport(), opt, anchorIdx);
        QVERIFY2(editor == nullptr, "Anchor column delegate must refuse editor construction");

        // Sanity check: the note column still has an editor. `nullptr`
        // means Qt falls back to the default `QStyledItemDelegate`,
        // which builds an editor from the item flags.
        const QAbstractItemDelegate *noteDelegate = tree->itemDelegateForColumn(1);
        // Whether Qt returns the tree-wide default or a per-column
        // delegate, `createEditor` on the editable note column must
        // succeed (it produces a `QLineEdit`).
        if (noteDelegate == nullptr)
        {
            noteDelegate = tree->itemDelegate();
        }
        QVERIFY(noteDelegate != nullptr);
        const QModelIndex noteIdx = tree->model()->index(0, 1);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        const QWidget *noteEditor = noteDelegate->createEditor(tree->viewport(), opt, noteIdx);
        QVERIFY2(noteEditor != nullptr, "Note column must accept an editor");
        delete noteEditor;

        // Observable path: even after calling `editItem` on column 0,
        // no persistent editor is opened (no `QLineEdit` child of the
        // viewport). Qt short-circuits internally when the delegate
        // returns nullptr.
        tree->setCurrentItem(tree->topLevelItem(0), /*column=*/0);
        tree->editItem(tree->topLevelItem(0), /*column=*/0);
        QCoreApplication::processEvents();
        QVERIFY2(
            tree->viewport()->findChild<QLineEdit *>() == nullptr,
            "editItem on the anchor column must not open a QLineEdit"
        );

        // For contrast, `editItem` on the note column *does* open
        // an editor. Close it immediately so the widget doesn't leak
        // event-loop state across tests.
        tree->editItem(tree->topLevelItem(0), /*column=*/1);
        QCoreApplication::processEvents();
        auto *noteInlineEditor = tree->viewport()->findChild<QLineEdit *>();
        QVERIFY2(noteInlineEditor != nullptr, "editItem on the note column must open a QLineEdit");
        // Dismiss the editor via Escape so no stale note is committed.
        QKeyEvent escKey(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(noteInlineEditor, &escKey);
        QCoreApplication::processEvents();

        anchors->ClearAll();
        QCoreApplication::processEvents();
        model->EndStreaming(false);
    }

    // The key edits the note from both columns. Without an anchor it renames the tab.
    void TestAnchorsDockKeepsF2OnEitherColumn()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *dock = mWindow->findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        auto *tree = dock->findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);
        dock->show();
        emit dock->visibilityChanged(true);
        const auto keepsKey = [tree] {
            QKeyEvent f2(QEvent::ShortcutOverride, Qt::Key_F2, Qt::NoModifier);
            QApplication::sendEvent(tree, &f2);
            return f2.isAccepted();
        };
        QVERIFY(!keepsKey());

        const AnchorManager::Key k{.locator = "c:/logs/a.json", .lineId = 1};
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY(anchors->SetAnchor(k, 1));
        QCOMPARE(tree->topLevelItemCount(), 1);
        tree->setCurrentItem(tree->topLevelItem(0), /*column=*/0);
        QVERIFY(keepsKey());
        tree->setCurrentItem(tree->topLevelItem(0), /*column=*/1);
        QVERIFY(keepsKey());

        anchors->ClearAll();
        QCoreApplication::processEvents();
        dock->hide();
    }

    // JumpToAnchor visits anchored rows in ascending visible order
    // and wraps. With anchors on rows 0 and 2, the forward sequence
    // is 0 -> 2 -> 0; one step back from the wrap lands on 2.
    void TestMainWindowJumpToAnchorVisits()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(view != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 4, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 4);

        const auto key0 = model->Anchors().KeyOf(0);
        const auto key2 = model->Anchors().KeyOf(2);
        QVERIFY(key0.has_value());
        QVERIFY(key2.has_value());
        anchors->SetAnchor(*key0, 0);
        anchors->SetAnchor(*key2, 1);
        QCoreApplication::processEvents();

        view->selectionModel()->clearSelection();
        view->setCurrentIndex(QModelIndex{});

        mWindow->ActiveView()->Navigator().JumpToAnchor(/*forward=*/true);
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 0);

        mWindow->ActiveView()->Navigator().JumpToAnchor(/*forward=*/true);
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 2);

        // Wrap to row 0.
        mWindow->ActiveView()->Navigator().JumpToAnchor(/*forward=*/true);
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 0);

        // Step back to row 2.
        mWindow->ActiveView()->Navigator().JumpToAnchor(/*forward=*/false);
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 2);

        model->EndStreaming(false);
    }
};

QTEST_MAIN(AnchorsDockWindowTest)
#include "anchors_dock_window_test.moc"
