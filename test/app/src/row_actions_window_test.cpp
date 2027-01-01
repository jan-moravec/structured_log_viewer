#include "apptest_support.hpp"
#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/record_details_controller.hpp"
#include "commands/row_actions.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "filter_conditions.hpp"
#include "models/histogram_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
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
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>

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

#include <cmath>
#include <cstddef>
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
class RowActionsWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // Right-clicking outside an existing selection collapses to
    // the clicked row (Explorer idiom); clicking inside the
    // selection keeps the set intact for multi-row actions.
    void TestRowContextMenuAdoptsRightClickedRowOutsideSelection()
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
        const loglib::KeyId valueKey = keys.GetOrInsert("value");
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 5, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 5);

        const QAbstractItemModel *proxy = view->model();
        QVERIFY(proxy != nullptr);
        QItemSelectionModel *selection = view->selectionModel();
        QVERIFY(selection != nullptr);

        // Seed a multi-row selection on rows 0-2.
        selection->clearSelection();
        const QModelIndex anchorIdx = proxy->index(0, 0);
        const QModelIndex middleIdx = proxy->index(1, 0);
        const QModelIndex tailIdx = proxy->index(2, 0);
        selection->select(
            QItemSelection(anchorIdx, tailIdx), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows
        );
        selection->setCurrentIndex(middleIdx, QItemSelectionModel::NoUpdate);
        QCOMPARE(selection->selectedRows().count(), 3);

        // Right-click inside the selection leaves it alone.
        const QPoint insideClick = view->visualRect(middleIdx).center();
        mWindow->findChild<RowActions *>()->ShowRowMenu(insideClick);
        QCoreApplication::processEvents();
        QCOMPARE(selection->selectedRows().count(), 3);

        // Close the popup before the next case.
        if (QWidget *popup = QApplication::activePopupWidget(); popup != nullptr)
        {
            popup->close();
            QCoreApplication::processEvents();
        }

        // Right-click outside the selection collapses to that row.
        const QModelIndex outsideIdx = proxy->index(4, 0);
        const QPoint outsideClick = view->visualRect(outsideIdx).center();
        mWindow->findChild<RowActions *>()->ShowRowMenu(outsideClick);
        QCoreApplication::processEvents();
        QCOMPARE(selection->selectedRows().count(), 1);
        QCOMPARE(selection->selectedRows().first().row(), 4);
        QCOMPARE(view->currentIndex().row(), 4);

        if (QWidget *popup = QApplication::activePopupWidget(); popup != nullptr)
        {
            popup->close();
            QCoreApplication::processEvents();
        }

        model->EndStreaming(false);
    }

    // Row menu carries the newer/older time-range actions plus the
    // always-present Anchor sub-menu.
    void TestRowContextMenuOffersAtOrAfterAndAtOrBefore()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");

        QMenu *menu = mWindow->findChild<RowActions *>()->CreateRowMenu(1);
        QVERIFY2(menu != nullptr, "CreateRowMenu must return a menu for a row with a timestamp");
        const QScopeGuard menuDeleter([&menu] { menu->deleteLater(); });

        // Build labels via `tr` so the test survives a future
        // `QTranslator` install.
        const QString newerLabel = MainWindow::tr("Show Only Newer");
        const QString olderLabel = MainWindow::tr("Show Only Older");
        QVERIFY2(FindMenuActionByText(menu, newerLabel) != nullptr, "menu must offer the newer-logs action");
        QVERIFY2(FindMenuActionByText(menu, olderLabel) != nullptr, "menu must offer the older-logs action");

        QVERIFY2(
            FindMenuActionByText(menu, MainWindow::tr("Anchor")) != nullptr, "menu must carry the Anchor sub-menu"
        );
    }

    // Each click adds a fresh-UUID filter rather than replacing an
    // existing one on the same column. The additive behaviour lets the
    // user combine "newer than X" + "older than Y" without opening the
    // FilterEditor.
    void TestRowContextMenuAdditiveDoesNotReplaceExisting()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");

        // Pre-seed a permissive bounded filter on the same column.
        // Bounds are decades around the fixture so it's identifiable
        // (real values, not INT64 sentinels) and excludes no rows.
        const QString preSeededId = QStringLiteral("pre-seeded-time-filter");
        const std::optional<qint64> preBegin{1'000'000'000'000'000LL}; // 2001-09-09 UTC, micros.
        const std::optional<qint64> preEnd{4'000'000'000'000'000LL};   // 2096-10-02 UTC, micros.
        SetFilter(
            mWindow->ActiveSession(), preSeededId, timeCol, loglib::TimeCondition{.begin = preBegin, .end = preEnd}
        );
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));

        QMenu *menu = mWindow->findChild<RowActions *>()->CreateRowMenu(1);
        QVERIFY2(menu != nullptr, "CreateRowMenu must return a menu for a row with a timestamp");
        const QScopeGuard menuDeleter([&menu] { menu->deleteLater(); });

        QAction *newerAction = FindMenuActionByText(menu, MainWindow::tr("Show Only Newer"));
        QVERIFY2(newerAction != nullptr, "menu must carry the newer-logs action");

        newerAction->trigger();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(2));
        // Pre-seeded filter survives unchanged; the menu added a sibling.
        const auto it = mWindow->ActiveSession()->Filters().ById().find(preSeededId.toStdString());
        QVERIFY2(
            it != mWindow->ActiveSession()->Filters().ById().end(), "pre-seeded filter must survive the menu trigger"
        );
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on .end().
        QVERIFY(std::holds_alternative<loglib::TimeCondition>(it->second.condition.test));
        QVERIFY(std::get<loglib::TimeCondition>(it->second.condition.test).begin.has_value());
        QVERIFY(std::get<loglib::TimeCondition>(it->second.condition.test).end.has_value());
        // NOLINTBEGIN(bugprone-unchecked-optional-access)
        QCOMPARE(*std::get<loglib::TimeCondition>(it->second.condition.test).begin, *preBegin);
        QCOMPARE(*std::get<loglib::TimeCondition>(it->second.condition.test).end, *preEnd);
        // NOLINTEND(bugprone-unchecked-optional-access)
    }

    // Without a `Type::Time` column the time-range actions drop out
    // but the Anchor sub-menu still keeps the row menu alive.
    void TestRowContextMenuOffersAnchorOnlyWithoutTimeColumn()
    {
        // The returned index is for `category`; used only as a
        // streaming-completed sentinel.
        const int streamedColumn = StreamFixtureForColumnTests();
        QVERIFY2(streamedColumn >= 0, "streaming must complete before the row-menu probe");

        QMenu *menu = mWindow->findChild<RowActions *>()->CreateRowMenu(0);
        QVERIFY2(menu != nullptr, "CreateRowMenu must return the anchor-only menu when no time column exists");
        const QScopeGuard menuDeleter([&menu] { menu->deleteLater(); });

        QVERIFY2(
            FindMenuActionByText(menu, MainWindow::tr("Anchor")) != nullptr,
            "anchor-only menu must still expose the Anchor sub-menu"
        );
        // No "Show only ..." entries when there is no time column.
        for (const QAction *action : menu->actions())
        {
            QVERIFY2(
                !action->text().startsWith(MainWindow::tr("Show Only")),
                "menu must not expose time-range actions without a Type::Time column"
            );
        }
    }

    // Action lambdas must re-resolve the time column by its captured
    // keys at trigger time so a reorder between build and click still
    // targets the right column.
    void TestRowContextMenuAddTimeFilterAfterColumnReorderResolvesByKeys()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int columnCount = model->columnCount();
        QVERIFY2(columnCount >= 2, "fixture must yield at least two columns");

        QMenu *menu = mWindow->findChild<RowActions *>()->CreateRowMenu(0);
        QVERIFY2(menu != nullptr, "CreateRowMenu must return a menu for a row with a timestamp");
        const QScopeGuard menuDeleter([&menu] { menu->deleteLater(); });

        // Move the time column after building the menu, before
        // triggering. The captured keys must re-resolve to the new
        // index.
        const int src = timeCol;
        const int dest = (src == 0) ? columnCount - 1 : 0;
        QVERIFY(src != dest);
        mWindow->ActiveView()->TableView()->horizontalHeader()->moveSection(src, dest);
        QCoreApplication::processEvents();
        const int timeColAfter = ColumnByHeader(*model, QStringLiteral("timestamp"));
        QCOMPARE(timeColAfter, dest);

        QAction *newerAction = FindMenuActionByText(menu, MainWindow::tr("Show Only Newer"));
        QVERIFY2(newerAction != nullptr, "menu must carry the newer-logs action");

        newerAction->trigger();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        const auto &installed = mWindow->ActiveSession()->Filters().ById().begin()->second;
        QCOMPARE(installed.condition.columnKeys, model->Layout().Columns()[static_cast<size_t>(timeColAfter)].keys);
    }

    // Row with a Time column but a monostate slot: suppress the
    // time-range entries (would install a `(nullopt, nullopt)`
    // filter) but keep the anchor sub-menu live.
    void TestRowContextMenuOffersAnchorOnlyForMonostateTimeSlot()
    {
        auto *model = mWindow->ActiveSession()->Model();
        Q_ASSERT(model != nullptr);

        // Three rows so the parser promotes `timestamp` to `Type::Time`;
        // the middle row omits the key so its slot is `monostate`.
        const QStringList lines{
            QStringLiteral(R"({"timestamp":"2024-04-28T10:00:01+00:00","msg":"first"})"),
            QStringLiteral(R"({"msg":"middle has no timestamp"})"),
            QStringLiteral(R"({"timestamp":"2024-04-28T10:00:03+00:00","msg":"third"})"),
        };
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
        if (finishedSpy.count() == 0)
        {
            finishedSpy.wait(60000);
        }
        QCoreApplication::processEvents();

        const int timeCol = ColumnByHeader(*model, QStringLiteral("timestamp"));
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        QCOMPARE(model->rowCount(), 3);

        QMenu *first = mWindow->findChild<RowActions *>()->CreateRowMenu(0);
        QVERIFY2(first != nullptr, "row 0 has a timestamp slot, menu must be offered");
        const QScopeGuard firstDeleter([&first] { first->deleteLater(); });
        QVERIFY2(
            FindMenuActionByText(first, MainWindow::tr("Show Only Newer")) != nullptr,
            "row 0's populated time slot must keep the time-range action"
        );

        QMenu *middle = mWindow->findChild<RowActions *>()->CreateRowMenu(1);
        QVERIFY2(middle != nullptr, "row 1's anchor sub-menu must keep the row menu alive");
        const QScopeGuard middleDeleter([&middle] { middle->deleteLater(); });
        QVERIFY2(
            FindMenuActionByText(middle, MainWindow::tr("Anchor")) != nullptr,
            "row 1's anchor sub-menu must still be present"
        );
        for (const QAction *action : middle->actions())
        {
            QVERIFY2(
                !action->text().startsWith(MainWindow::tr("Show Only")),
                "row 1's monostate time slot must suppress time-range actions"
            );
        }
    }

    // Triggering "newer" installs an inclusive time filter with the
    // clicked row's micros as the lower bound and `nullopt` as the
    // upper bound. Lower bound comes from `SortRole`, which normalises
    // every `Type::Time` slot to epoch microseconds.
    void TestRowContextMenuAtOrAfterAddsTimeFilter()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        QCOMPARE(model->rowCount(), 3);
        const qint64 row1Micros = model->data(model->index(1, timeCol), LogModelItemDataRole::SortRole).toLongLong();
        QVERIFY2(row1Micros > 0, "row 1 must carry a positive epoch-microseconds timestamp");

        QMenu *menu = mWindow->findChild<RowActions *>()->CreateRowMenu(1);
        QVERIFY2(menu != nullptr, "CreateRowMenu must return a menu for a row with a timestamp");
        const QScopeGuard menuDeleter([&menu] { menu->deleteLater(); });

        QAction *newerAction = FindMenuActionByText(menu, MainWindow::tr("Show Only Newer"));
        QVERIFY2(newerAction != nullptr, "menu must carry the newer-logs action");
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(0));

        newerAction->trigger();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        const auto &installed = mWindow->ActiveSession()->Filters().ById().begin()->second;
        QVERIFY(std::holds_alternative<loglib::TimeCondition>(installed.condition.test));
        QCOMPARE(installed.condition.columnKeys, model->Layout().Columns()[static_cast<size_t>(timeCol)].keys);
        QVERIFY(std::get<loglib::TimeCondition>(installed.condition.test).begin.has_value());
        // Open upper bound encoded as `std::nullopt` (not INT64_MAX).
        QVERIFY2(
            !std::get<loglib::TimeCondition>(installed.condition.test).end.has_value(),
            "open upper bound must be std::nullopt, not INT64_MAX"
        );
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        QCOMPARE(*std::get<loglib::TimeCondition>(installed.condition.test).begin, row1Micros);
    }

    // Symmetric: "older" gives `(nullopt, micros)`.
    void TestRowContextMenuAtOrBeforeAddsTimeFilter()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        QCOMPARE(model->rowCount(), 3);
        const qint64 row2Micros = model->data(model->index(2, timeCol), LogModelItemDataRole::SortRole).toLongLong();
        QVERIFY2(row2Micros > 0, "row 2 must carry a positive epoch-microseconds timestamp");

        QMenu *menu = mWindow->findChild<RowActions *>()->CreateRowMenu(2);
        QVERIFY2(menu != nullptr, "CreateRowMenu must return a menu for a row with a timestamp");
        const QScopeGuard menuDeleter([&menu] { menu->deleteLater(); });

        QAction *olderAction = FindMenuActionByText(menu, MainWindow::tr("Show Only Older"));
        QVERIFY2(olderAction != nullptr, "menu must carry the older-logs action");

        olderAction->trigger();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        const auto &installed = mWindow->ActiveSession()->Filters().ById().begin()->second;
        QVERIFY(std::holds_alternative<loglib::TimeCondition>(installed.condition.test));
        QCOMPARE(installed.condition.columnKeys, model->Layout().Columns()[static_cast<size_t>(timeCol)].keys);
        QVERIFY2(
            !std::get<loglib::TimeCondition>(installed.condition.test).begin.has_value(),
            "open lower bound must be std::nullopt, not INT64_MIN"
        );
        QVERIFY(std::get<loglib::TimeCondition>(installed.condition.test).end.has_value());
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        QCOMPARE(*std::get<loglib::TimeCondition>(installed.condition.test).end, row2Micros);
    }
};

QTEST_MAIN(RowActionsWindowTest)
#include "row_actions_window_test.moc"
