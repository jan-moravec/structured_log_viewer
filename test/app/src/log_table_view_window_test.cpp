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
#include "fake_source.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "row_rules.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "settings/app_settings.hpp"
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
#include "views/log_header_view.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/core/key_index.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/query/row_filter.hpp>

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
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

class LogTableViewWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // The rows the export worker walks must match the user's
    // visible top-to-bottom order. Regression guard for the
    // single-level `mapToSource` bug that dropped the outer proxy
    // (newest-first) and silently reversed the exported order.
    void TestCollectExportSourceRowsRespectsDisplayOrder()
    {
        auto *rowOrderProxy = mWindow->findChild<RowOrderProxyModel *>();
        auto *model = mWindow->findChild<LogModel *>();
        auto *filterProxy = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(rowOrderProxy != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(filterProxy != nullptr);

        // Five rows with deterministic ids for exact ordering asserts.
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 5, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 5);

        // Natural order: source rows 0..4.
        {
            const std::vector<std::size_t> collected = mWindow->ActiveView()->SourceRows(/*selectionOnly=*/false);
            QCOMPARE(collected.size(), std::size_t(5));
            for (std::size_t i = 0; i < collected.size(); ++i)
            {
                QCOMPARE(collected[i], i);
            }
        }

        // Newest-first flips the mapping (display 0 == source 4,
        // ..., display 4 == source 0). The pre-fix code walked
        // only one proxy level and got [0,1,2,3,4] here.
        rowOrderProxy->SetReversed(true);
        QVERIFY(rowOrderProxy->IsReversed());
        {
            const std::vector<std::size_t> collected = mWindow->ActiveView()->SourceRows(/*selectionOnly=*/false);
            QCOMPARE(collected.size(), std::size_t(5));
            const std::vector<std::size_t> expected = {4, 3, 2, 1, 0};
            QCOMPARE(collected, expected);
        }
        rowOrderProxy->SetReversed(false);

        model->EndStreaming(false);
    }

    // Selection-only must preserve display order (top-to-bottom),
    // not sort by source-row index (the pre-fix behaviour that
    // lost the user's column sort).
    void TestCollectExportSourceRowsSelectionKeepsDisplayOrder()
    {
        auto *model = mWindow->findChild<LogModel *>();
        auto *filterProxy = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(model != nullptr);
        QVERIFY(filterProxy != nullptr);

        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(tableView != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY` aborts on null.
        QVERIFY(tableView->selectionModel() != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 5, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 5);

        const int valueColumn = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY(valueColumn >= 0);

        // Descending by value: display rows 0..4 map to source
        // rows 4,3,2,1,0.
        filterProxy->sort(valueColumn, Qt::DescendingOrder);
        QCoreApplication::processEvents();

        // Select the middle three display rows (1..3) -- source
        // rows 3, 2, 1 in that order.
        QItemSelection selection;
        selection.select(filterProxy->index(1, 0), filterProxy->index(3, filterProxy->columnCount() - 1));
        tableView->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        QCOMPARE(tableView->selectionModel()->selectedRows().size(), 3);

        const std::vector<std::size_t> collected = mWindow->ActiveView()->SourceRows(/*selectionOnly=*/true);
        // Must be in display order (`{3,2,1}`), NOT sorted by
        // source-row index (`{1,2,3}`).
        const std::vector<std::size_t> expected = {3, 2, 1};
        QCOMPARE(collected, expected);

        filterProxy->sort(-1);
        model->EndStreaming(false);
    }

    // Pins the table's Explorer/Excel selection idiom (plain click
    // replaces, Ctrl-click toggles, Shift-click extends) at whole-row
    // granularity.
    void TestTableExtendedSelectionRowClickSemantics()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        mWindow->show();

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 5, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(tableView->model()->rowCount(), 5);

        // Clicks the first cell of a row and returns the rows that are
        // selected as a whole.
        const auto click = [tableView](int row, Qt::KeyboardModifiers modifiers) {
            const QRect cell = tableView->visualRect(tableView->model()->index(row, 0));
            QTest::mouseClick(tableView->viewport(), Qt::LeftButton, modifiers, cell.center());
            QList<int> rows;
            for (const QModelIndex &index : tableView->selectionModel()->selectedRows())
            {
                rows.append(index.row());
            }
            std::ranges::sort(rows);
            return rows;
        };
        QCOMPARE(click(1, Qt::NoModifier), QList<int>{1});
        QCOMPARE(click(3, Qt::ControlModifier), (QList<int>{1, 3}));
        QCOMPARE(click(1, Qt::ControlModifier), QList<int>{3});
        QCOMPARE(click(0, Qt::NoModifier), QList<int>{0});
        QCOMPARE(click(2, Qt::ShiftModifier), (QList<int>{0, 1, 2}));

        model->EndStreaming(false);
    }

    // SelectSourceRow scrolls + selects the source row through the
    // proxy chain and moves the current index there. Negative rows
    // no-op.
    void TestMainWindowSelectSourceRowScrollsAndSelects()
    {
        auto *model = mWindow->ActiveSession()->Model();
        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(view != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 5, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 5);

        view->selectionModel()->clearSelection();
        view->setCurrentIndex(QModelIndex{});

        mWindow->ActiveView()->Navigator().SelectSourceRow(/*sourceRow=*/3);
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 3);
        QCOMPARE(view->selectionModel()->selectedRows().count(), 1);
        QCOMPARE(view->selectionModel()->selectedRows().first().row(), 3);

        // Negative rows no-op.
        mWindow->ActiveView()->Navigator().SelectSourceRow(/*sourceRow=*/-1);
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 3);

        model->EndStreaming(false);
    }

    // Regression: `LogTableView` installs `LogHeaderView`, and
    // its icon-centering rule centres icon-only sections. The
    // model-side `TextAlignmentRole` alone can't fix this because
    // text alignment doesn't move the icon. Exercises the rule
    // via the public static helper to avoid needing a model.
    void TestLogHeaderViewCentersIconOnlySections()
    {
        // Reach through the production wiring rather than building
        // a detached view, so the install path is exercised too.
        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY2(tableView != nullptr, "MainWindow must own a LogTableView");

        auto *headerView = dynamic_cast<LogHeaderView *>(tableView->horizontalHeader());
        QVERIFY2(headerView != nullptr, "LogTableView must install LogHeaderView as its horizontal header");

        // Empty text + non-null icon -> centred icon.
        QStyleOptionHeader iconOnly;
        iconOnly.text = QString{};
        iconOnly.icon = QApplication::style()->standardIcon(QStyle::SP_MessageBoxInformation);
        iconOnly.iconAlignment = Qt::AlignVCenter; // QHeaderView's default
        LogHeaderView::CenterIconAlignmentForIconOnlySection(&iconOnly);
        QCOMPARE(static_cast<int>(iconOnly.iconAlignment), static_cast<int>(Qt::AlignCenter));

        // Icon + text -> default (icon left of text); matches the
        // funnel / warning case.
        QStyleOptionHeader textAndIcon;
        textAndIcon.text = QStringLiteral("level");
        textAndIcon.icon = QApplication::style()->standardIcon(QStyle::SP_MessageBoxWarning);
        textAndIcon.iconAlignment = Qt::AlignVCenter;
        LogHeaderView::CenterIconAlignmentForIconOnlySection(&textAndIcon);
        QCOMPARE(static_cast<int>(textAndIcon.iconAlignment), static_cast<int>(Qt::AlignVCenter));

        // No icon -> no-op, even with empty text.
        QStyleOptionHeader emptyBoth;
        emptyBoth.text = QString{};
        emptyBoth.icon = QIcon{};
        emptyBoth.iconAlignment = Qt::AlignVCenter;
        LogHeaderView::CenterIconAlignmentForIconOnlySection(&emptyBoth);
        QCOMPARE(static_cast<int>(emptyBoth.iconAlignment), static_cast<int>(Qt::AlignVCenter));

        // Defensive: nullptr is a no-op (must not crash).
        LogHeaderView::CenterIconAlignmentForIconOnlySection(nullptr);
    }

    void TestLogTableViewCopyMultipleRowsEscapesEmbeddedNewlines()
    {
        const QTemporaryDir tmp;
        QVERIFY2(tmp.isValid(), "temp dir must be creatable");
        const QString fixturePath = tmp.filePath(QStringLiteral("multiline.log"));
        {
            std::ofstream stream(fixturePath.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture file must be openable");
            stream << "level=error msg=boom\r\n"
                      "\tframe 1\n"
                      "\tframe 2\n"
                      "level=info msg=ok\n";
        }

        const StreamingRun run = RunStreamingLogfmt(fixturePath);
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 2);

        LogTableView view;
        view.setModel(run.model.get());

        QItemSelectionModel *sel = view.selectionModel();
        QVERIFY(sel != nullptr);
        for (int row = 0; row < run.model->rowCount(); ++row)
        {
            sel->select(run.model->index(row, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
        QCOMPARE(sel->selectedRows().size(), 2);

        QClipboard *clipboard = QApplication::clipboard();
        QVERIFY(clipboard != nullptr);
        clipboard->clear();

        const QString pasted =
            InvokeAndReadClipboardWithRetry(clipboard, &view, "CopySelectedRowsToClipboard", QStringLiteral("frame 1"));

        const QStringList lines = pasted.split(QLatin1Char('\n'));
        QCOMPARE(lines.size(), 2);

        QVERIFY2(lines[0].contains(QStringLiteral("boom")), qPrintable(lines[0]));
        QVERIFY2(lines[0].contains(QStringLiteral("frame 1")), qPrintable(lines[0]));
        QVERIFY2(lines[0].contains(QStringLiteral("frame 2")), qPrintable(lines[0]));
        QVERIFY2(lines[0].contains(QStringLiteral("\\n")), qPrintable(lines[0]));
        QVERIFY2(lines[0].contains(QStringLiteral("\\r")), qPrintable(lines[0]));
        QVERIFY2(!lines[0].contains(QChar('\r')), "raw CR must not leak into a row");

        QVERIFY2(lines[1].contains(QStringLiteral("msg=ok")), qPrintable(lines[1]));
    }

    void TestLogTableViewCopyMultipleRowsEscapesBackslashesBeforeNewlines()
    {
        const QTemporaryDir tmp;
        QVERIFY2(tmp.isValid(), "temp dir must be creatable");
        const QString fixturePath = tmp.filePath(QStringLiteral("multiline_bs.log"));
        {
            std::ofstream stream(fixturePath.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture file must be openable");
            stream << "level=error msg=boom\n"
                      "\tpath C:\\a\\b\n"
                      "level=info msg=ok\n";
        }

        const StreamingRun run = RunStreamingLogfmt(fixturePath);
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.model->rowCount(), 2);

        LogTableView view;
        view.setModel(run.model.get());

        QItemSelectionModel *sel = view.selectionModel();
        QVERIFY(sel != nullptr);
        for (int row = 0; row < run.model->rowCount(); ++row)
        {
            sel->select(run.model->index(row, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
        QCOMPARE(sel->selectedRows().size(), 2);

        QClipboard *clipboard = QApplication::clipboard();
        QVERIFY(clipboard != nullptr);
        clipboard->clear();

        const QString pasted =
            InvokeAndReadClipboardWithRetry(clipboard, &view, "CopySelectedRowsToClipboard", QStringLiteral("path"));

        const QStringList lines = pasted.split(QLatin1Char('\n'));
        QCOMPARE(lines.size(), 2);

        QVERIFY2(lines[0].contains(QStringLiteral("C:\\\\a\\\\b")), qPrintable(lines[0]));
        QVERIFY2(!lines[0].contains(QStringLiteral("\\\\\\\\")), qPrintable(lines[0]));
        QVERIFY2(lines[0].contains(QStringLiteral("boom\\n\tpath")), qPrintable(lines[0]));
    }

    void TestLogTableViewCopySingleRowPreservesEmbeddedNewlines()
    {
        const QTemporaryDir tmp;
        QVERIFY2(tmp.isValid(), "temp dir must be creatable");
        const QString fixturePath = tmp.filePath(QStringLiteral("multiline_single.log"));
        {
            std::ofstream stream(fixturePath.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture file must be openable");
            stream << "level=error msg=boom\n"
                      "\tframe 1\n"
                      "\tframe 2\n"
                      "level=info msg=ok\n";
        }

        const StreamingRun run = RunStreamingLogfmt(fixturePath);
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.model->rowCount(), 2);

        LogTableView view;
        view.setModel(run.model.get());

        QItemSelectionModel *sel = view.selectionModel();
        QVERIFY(sel != nullptr);
        sel->select(run.model->index(0, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        QCOMPARE(sel->selectedRows().size(), 1);

        QClipboard *clipboard = QApplication::clipboard();
        QVERIFY(clipboard != nullptr);
        clipboard->clear();

        const QString pasted =
            InvokeAndReadClipboardWithRetry(clipboard, &view, "CopySelectedRowsToClipboard", QStringLiteral("frame 2"));

        QVERIFY2(pasted.contains(QStringLiteral("level=error msg=boom")), qPrintable(pasted));
        QVERIFY2(pasted.contains(QStringLiteral("\tframe 1")), qPrintable(pasted));
        QVERIFY2(pasted.contains(QStringLiteral("\tframe 2")), qPrintable(pasted));
        QVERIFY2(pasted.contains(QChar('\n')), "single-row copy keeps real newlines");
        QVERIFY2(!pasted.contains(QStringLiteral("\\n")), "single-row copy must NOT escape newlines");
    }

    // Same contract with a user column sort instead of
    // newest-first: descending on `value` puts the highest
    // lineId at proxy row 0 and the export must reflect that.
    void TestCollectExportSourceRowsRespectsColumnSort()
    {
        auto *model = mWindow->findChild<LogModel *>();
        auto *filterProxy = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(model != nullptr);
        QVERIFY(filterProxy != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 5, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 5);

        const int valueColumn = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY(valueColumn >= 0);

        // Descending on `value` (== lineId), so proxy row 0 is
        // lineId 5 (source row 4).
        filterProxy->sort(valueColumn, Qt::DescendingOrder);
        QCoreApplication::processEvents();

        const std::vector<std::size_t> collected = mWindow->ActiveView()->SourceRows(/*selectionOnly=*/false);
        QCOMPARE(collected.size(), std::size_t(5));
        const std::vector<std::size_t> expected = {4, 3, 2, 1, 0};
        QCOMPARE(collected, expected);

        // Ascending: reverts to source order.
        filterProxy->sort(valueColumn, Qt::AscendingOrder);
        QCoreApplication::processEvents();
        const std::vector<std::size_t> ascending = mWindow->ActiveView()->SourceRows(/*selectionOnly=*/false);
        const std::vector<std::size_t> ascendingExpected = {0, 1, 2, 3, 4};
        QCOMPARE(ascending, ascendingExpected);

        // Clear the sort so the fixture teardown starts clean.
        filterProxy->sort(-1);

        model->EndStreaming(false);
    }

    // A click on a column header sorts by that column, and a second
    // click reverses the order.
    void TestHeaderClickSortsColumn()
    {
        QVERIFY(StreamFixtureForColumnTests() >= 0);
        // The header has no size to click on until the window is shown.
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(mWindow));
        const auto *table = mWindow->findChild<LogTableView *>();
        QVERIFY(table != nullptr);
        const QHeaderView *header = table->horizontalHeader();
        QVERIFY(header->sectionsClickable());

        const int column = header->logicalIndex(0);
        const QPoint middle(
            header->sectionViewportPosition(column) + (header->sectionSize(column) / 2), header->height() / 2
        );
        QTest::mouseClick(header->viewport(), Qt::LeftButton, Qt::NoModifier, middle);
        QCOMPARE(header->sortIndicatorSection(), column);
        const Qt::SortOrder firstOrder = header->sortIndicatorOrder();

        // Past the double-click interval, so this is a second click.
        QTest::mouseClick(
            header->viewport(), Qt::LeftButton, Qt::NoModifier, middle, QApplication::doubleClickInterval() + 50
        );
        QCOMPARE(header->sortIndicatorSection(), column);
        QVERIFY(header->sortIndicatorOrder() != firstOrder);
    }

    // Regression: hover / layout-driven scrollbar updates must not
    // auto-disengage **Follow newest**. Earlier `LogTableView`
    // connected `valueChanged` directly to the edge-trigger lambda,
    // so any programmatic value change (`endInsertRows` clamp,
    // hover/repaint scroll adjustment,
    // a viewport-size update) flipped `mAtTailEdge` from true to false
    // and emitted `userScrolledAwayFromTail`, which the `MainWindow`
    // then dutifully translated into "uncheck Follow newest" — even
    // though the user never scrolled.
    //
    // The fix gates `userScrolledAwayFromTail` /
    // `userScrolledToTail` emissions on a user-input depth counter
    // that's only non-zero during real wheel / keyboard / scrollbar-
    // mouse events. A bare programmatic `setValue` to the middle of
    // the range — the closest in-process simulation of a hover-
    // triggered internal scroll update — must therefore leave the
    // toggle alone.
    void TestFollowTailIgnoresProgrammaticScrollbarChanges()
    {
        QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        const auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(followAction != nullptr);
        QVERIFY(tableView != nullptr);

        // Enable + check the toggle from the simulated streaming-active
        // baseline (the production path enables it when a stream opens
        // via `UpdateStreamToolbarVisibility`). We bypass the gate here
        // because the test only needs the toggle's checked state to
        // observe the scrollbar→toggle wiring in isolation.
        followAction->setEnabled(true);
        followAction->setChecked(true);
        QVERIFY(followAction->isChecked());

        // Force the scrollbar into a valid range so `setValue` can push
        // the slider somewhere genuinely "not at bottom". Without this
        // setup the maximum stays at 0 and the at-bottom check is
        // trivially true regardless of value.
        QScrollBar *scrollBar = tableView->verticalScrollBar();
        QVERIFY(scrollBar != nullptr);
        scrollBar->setRange(0, 1000);
        scrollBar->setValue(scrollBar->maximum());

        const QSignalSpy awaySpy(tableView, &LogTableView::userScrolledAwayFromTail);
        QVERIFY(awaySpy.isValid());

        // Programmatic value change: mimics a layout-driven scroll
        // adjustment Qt fires on hover / repaint.
        scrollBar->setValue(scrollBar->maximum() / 2);
        QCoreApplication::processEvents();

        QCOMPARE(awaySpy.count(), 0);
        QVERIFY(followAction->isChecked());
    }

    // The **Show newest lines first** preference flips the
    // `RowOrderProxyModel` into reversed mode: the highest source
    // row index (the most-recently-appended streamed line) lands at
    // proxy row 0 and the oldest at the bottom of the visible model.
    // Drives the proxy directly (no Preferences dialog round-trip)
    // because the dialog's Ok handler is just a thin wrapper around
    // `RowOrderProxyModel::SetReversed` plus the persisted
    // `streaming/newestFirst` setting — exercising the proxy here
    // covers the contract that the GUI relies on.
    void TestNewestFirstReversesProxyOrder()
    {
        auto *rowOrderProxy = mWindow->findChild<RowOrderProxyModel *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(rowOrderProxy != nullptr);
        QVERIFY(model != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY` aborts on null.
        QVERIFY(!rowOrderProxy->IsReversed());

        // Drive a tiny streaming session with three rows so the proxy
        // has something to reorder. `valueKey` plus a per-line integer
        // gives us a deterministic identifier we can read back via
        // `data(SortRole)` to assert the visible row order.
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 3, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 3);

        const int valueColumn = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY(valueColumn >= 0);

        // Default (oldest-first) order: proxy row 0 == source row 0
        // == lineId 1, proxy row 2 == source row 2 == lineId 3.
        QCOMPARE(
            rowOrderProxy->data(rowOrderProxy->index(0, valueColumn), LogModelItemDataRole::SortRole).toLongLong(),
            qint64(1)
        );
        QCOMPARE(
            rowOrderProxy->data(rowOrderProxy->index(2, valueColumn), LogModelItemDataRole::SortRole).toLongLong(),
            qint64(3)
        );

        rowOrderProxy->SetReversed(true);
        QVERIFY(rowOrderProxy->IsReversed());

        // Reversed order: proxy row 0 carries the *most-recently-
        // appended* line (lineId 3), and proxy row 2 the oldest
        // (lineId 1). The source model (`model`) is untouched — only
        // the proxy mapping flips, so the underlying append-order
        // contract continues to hold.
        QCOMPARE(
            rowOrderProxy->data(rowOrderProxy->index(0, valueColumn), LogModelItemDataRole::SortRole).toLongLong(),
            qint64(3)
        );
        QCOMPARE(
            rowOrderProxy->data(rowOrderProxy->index(2, valueColumn), LogModelItemDataRole::SortRole).toLongLong(),
            qint64(1)
        );

        // Toggling back leaves the source order intact and restores
        // the identity mapping (idempotency contract for
        // `SetReversed`).
        rowOrderProxy->SetReversed(false);
        QVERIFY(!rowOrderProxy->IsReversed());
        QCOMPARE(
            rowOrderProxy->data(rowOrderProxy->index(0, valueColumn), LogModelItemDataRole::SortRole).toLongLong(),
            qint64(1)
        );

        model->EndStreaming(false);
    }

    // Regression for incremental streaming: `QSortFilterProxyModel`
    // does not reliably keep descending-by-insertion-order stable
    // across successive `rowsInserted` unless we queue an explicit
    // `sort()` after each structural change. **Show newest lines
    // first** enables reversed mode before any data (matching session
    // startup); the second batch must land with its newest line at
    // proxy row 0, not stuck under the first batch.
    void TestNewestFirstIncrementalBatchesKeepNewestAtTop()
    {
        auto *rowOrderProxy = mWindow->findChild<RowOrderProxyModel *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(rowOrderProxy != nullptr);
        QVERIFY(model != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);

        rowOrderProxy->SetReversed(true);
        QVERIFY(rowOrderProxy->IsReversed());

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 3, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 3);

        const int valueColumn = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY(valueColumn >= 0);

        QCOMPARE(
            rowOrderProxy->data(rowOrderProxy->index(0, valueColumn), LogModelItemDataRole::SortRole).toLongLong(),
            qint64(3)
        );

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 4, 2, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 5);

        QCOMPARE(
            rowOrderProxy->data(rowOrderProxy->index(0, valueColumn), LogModelItemDataRole::SortRole).toLongLong(),
            qint64(5)
        );

        model->EndStreaming(false);
    }

    // Guard test: toggling `RowOrderProxyModel::SetReversed` must be
    // O(persistent indices), not O(rows). Regression here would mean
    // we accidentally re-introduced a `QSortFilterProxyModel`-style
    // full mapping rebuild — which is the exact O(N²) trap Phase 3
    // was written to fix.
    //
    // Method: install a single persistent index, fill the model with
    // 10'000 rows (one order of magnitude past anything Qt's painter
    // visits per frame), toggle 100 times, and assert the wall-time
    // stays well under a budget that a full per-row rebuild would
    // blow. Set deliberately loose to absorb CI noise; the failing
    // implementation routinely lands at multiple seconds, while the
    // current one lands in single-digit ms.
    void TestNewestFirstToggleIsOPersistentIndices()
    {
        auto *rowOrderProxy = mWindow->findChild<RowOrderProxyModel *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(rowOrderProxy != nullptr);
        QVERIFY(model != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);

        constexpr int K_ROWS = 10'000;
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, K_ROWS, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), K_ROWS);

        // Hold a single persistent index from somewhere in the
        // middle of the proxy. Toggling SetReversed must remap *this
        // one* via `changePersistentIndexList`; nothing else.
        const QPersistentModelIndex pinned(rowOrderProxy->index(K_ROWS / 2, 0));
        QVERIFY(pinned.isValid());

        rowOrderProxy->SetReversed(false);
        QVERIFY(!rowOrderProxy->IsReversed());

        QElapsedTimer timer;
        timer.start();
        constexpr int K_TOGGLES = 100;
        for (int i = 0; i < K_TOGGLES; ++i)
        {
            rowOrderProxy->SetReversed(i % 2 == 1);
        }
        const qint64 elapsedMs = timer.elapsed();

        // Budget: 200 ms for 100 toggles over 10'000 rows. The
        // QSortFilterProxyModel-based predecessor in newest-first
        // mode was O(N log N) per toggle and timed in seconds for
        // this row count.
        QVERIFY2(
            elapsedMs < 200,
            qPrintable(QStringLiteral(
                           "RowOrderProxyModel::SetReversed must be O(persistent indices), "
                           "not O(rows); 100 toggles over %1 rows took %2 ms (budget 200 ms)"
            )
                           .arg(K_ROWS)
                           .arg(elapsedMs))
        );

        // Sanity check: the persistent index correctly tracks the
        // mapping flip. After the last toggle (kToggles-1=99 -> odd
        // -> reversed=true), the pinned source row (kRows/2 in
        // identity, which is what the constructor saw) should sit at
        // proxy row (kRows - 1 - kRows/2).
        QVERIFY(pinned.isValid());
        QCOMPARE(pinned.row(), K_ROWS - 1 - (K_ROWS / 2));

        rowOrderProxy->SetReversed(false);
        model->EndStreaming(false);
    }

    // Regression for `LogFilterModel`'s persistent-index handling
    // across a *source-side* layout change. Toggling
    // `RowOrderProxyModel::SetReversed` is the production trigger:
    // it flips its mapping (source row K now points at a different
    // entity), emits `layoutChanged`, and the `LogFilterModel` above
    // must remap its own persistent indices to follow the entity,
    // not the bare row number.
    //
    // Earlier the snapshot stored an integer source row, which
    // under a no-filter pass-through stayed numerically the same
    // after the flip; the persistent index ended up pointing at
    // the row that moved into the slot -- a silent selection swap.
    // The
    // fix anchors each snapshot on a `QPersistentModelIndex` of the
    // source-mapped index, which the source's own
    // `changePersistentIndexList` remaps to the entity's new row.
    void TestNewestFirstReversalPreservesFilterModelSelection()
    {
        auto *rowOrderProxy = mWindow->findChild<RowOrderProxyModel *>();
        auto *model = mWindow->findChild<LogModel *>();
        auto *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(rowOrderProxy != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(filterModel != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);

        constexpr int K_ROWS = 16;
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, K_ROWS, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(filterModel->rowCount(), K_ROWS);

        const int valueColumn = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY(valueColumn >= 0);

        // Pin a persistent index on the filter model (not the
        // RowOrderProxyModel) at proxy row 5. In default
        // (oldest-first) mode that's lineId 6.
        constexpr int K_PINNED_PROXY_ROW = 5;
        const QPersistentModelIndex pinned(filterModel->index(K_PINNED_PROXY_ROW, valueColumn));
        QVERIFY(pinned.isValid());
        const qint64 originalLineId = filterModel->data(pinned, LogModelItemDataRole::SortRole).toLongLong();
        QCOMPARE(originalLineId, qint64(K_PINNED_PROXY_ROW + 1));

        // Flip the source layout via SetReversed. The persistent
        // index must follow the entity (lineId K_PINNED_PROXY_ROW + 1),
        // which after reversal lives at proxy row
        // `K_ROWS - 1 - K_PINNED_PROXY_ROW`.
        rowOrderProxy->SetReversed(true);
        QCoreApplication::processEvents();
        QVERIFY(rowOrderProxy->IsReversed());

        QVERIFY(pinned.isValid());
        const qint64 lineIdAfterFlip = filterModel->data(pinned, LogModelItemDataRole::SortRole).toLongLong();
        QCOMPARE(lineIdAfterFlip, originalLineId);
        QCOMPARE(pinned.row(), K_ROWS - 1 - K_PINNED_PROXY_ROW);

        // Flip back; the persistent index returns to its original row.
        rowOrderProxy->SetReversed(false);
        QCoreApplication::processEvents();
        QVERIFY(pinned.isValid());
        QCOMPARE(pinned.row(), K_PINNED_PROXY_ROW);
        QCOMPARE(filterModel->data(pinned, LogModelItemDataRole::SortRole).toLongLong(), originalLineId);

        model->EndStreaming(false);
    }

    // Companion to `testNewestFirstReversesProxyOrder`: the user-input
    // gate on the `LogTableView` must follow the configured tail edge
    // when **Show newest lines first** is enabled. Specifically:
    //
    //   - With `TailEdge::Top`, "at tail" is `value <= minimum` (the
    //     newest row sits at proxy row 0, which is at the top of the
    //     scroll viewport).
    //   - A user scrolling down (away from the top) must edge-trigger
    //     `userScrolledAwayFromTail` so `MainWindow` disengages
    //     Follow newest.
    //   - A user scrolling back to the top must edge-trigger
    //     `userScrolledToTail` so Follow newest re-engages.
    //
    // The companion `testFollowTailIgnoresProgrammaticScrollbarChanges`
    // already covers the bottom edge; this test pins down the top edge
    // contract introduced by the newest-first feature.
    void TestTailEdgeTopFollowsScrollbarMinimum()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(tableView != nullptr);

        tableView->SetTailEdge(LogTableView::TailEdge::Top);
        QCOMPARE(tableView->GetTailEdge(), LogTableView::TailEdge::Top);

        QScrollBar *scrollBar = tableView->verticalScrollBar();
        QVERIFY(scrollBar != nullptr);
        scrollBar->setRange(0, 1000);
        scrollBar->setValue(scrollBar->minimum());

        // Programmatic value change to the middle: must not flip the
        // toggle (mirrors the bottom-edge programmatic-scroll test).
        const QSignalSpy awaySpy(tableView, &LogTableView::userScrolledAwayFromTail);
        const QSignalSpy toSpy(tableView, &LogTableView::userScrolledToTail);
        QVERIFY(awaySpy.isValid());
        QVERIFY(toSpy.isValid());

        scrollBar->setValue(scrollBar->maximum() / 2);
        QCoreApplication::processEvents();
        QCOMPARE(awaySpy.count(), 0);
        QCOMPARE(toSpy.count(), 0);

        // Reset the view to "at tail" (top) so the next user-initiated
        // event can flip the edge tracking. We bypass the user-input
        // gate by re-seeding via `SetTailEdge`, which is the production
        // path the view takes when `ApplyDisplayOrder`
        // re-orients the view.
        scrollBar->setValue(scrollBar->minimum());
        QCoreApplication::processEvents();
        tableView->SetTailEdge(LogTableView::TailEdge::Top);

        // Simulate a real user wheel-scroll down. `wheelEvent` on the
        // viewport sets `mNextValueChangeIsUser`, so the resulting
        // `valueChanged` *is* attributed to the user — and because
        // the tail edge is Top, leaving the minimum must emit
        // `userScrolledAwayFromTail`.
        QWheelEvent wheelDown(
            QPointF(10, 10), // position in viewport
            tableView->viewport()->mapToGlobal(QPointF(10, 10)),
            QPoint(0, -120), // pixelDelta (downward)
            QPoint(0, -120), // angleDelta (downward)
            Qt::NoButton,
            Qt::NoModifier,
            Qt::NoScrollPhase,
            false
        );
        QCoreApplication::sendEvent(tableView->viewport(), &wheelDown);
        QCoreApplication::processEvents();

        QCOMPARE(awaySpy.count(), 1);
        QCOMPARE(toSpy.count(), 0);
    }

    // Regression for the user-reported "Follow newest never auto-
    // disables when I scroll manually" bug: the previous
    // `installEventFilter`-based user-input gate ran *before* the
    // scrollbar processed the event, so direct interactions with the
    // scrollbar widget (drag, arrow / track click, Page Up / Down,
    // Home / End) saw `mUserInteractionDepth` flip back to zero
    // before `valueChanged` actually fired — and the edge transition
    // was therefore treated as programmatic, not user-initiated.
    //
    // The fix replaces the filter with a connection to
    // `QAbstractSlider::actionTriggered`, which fires synchronously
    // *before* the slider value is updated. `triggerAction(...)` is
    // the public API the same internal handlers (mouse press on the
    // arrows, key press on the slider) ultimately call, so driving
    // it directly here is the closest in-process equivalent of the
    // user clicking the scrollbar.
    void TestFollowNewestDisengagesOnScrollbarAction()
    {
        QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        const auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(followAction != nullptr);
        QVERIFY(tableView != nullptr);

        followAction->setEnabled(true);
        followAction->setChecked(true);
        QVERIFY(followAction->isChecked());

        QScrollBar *scrollBar = tableView->verticalScrollBar();
        QVERIFY(scrollBar != nullptr);
        scrollBar->setRange(0, 1000);
        scrollBar->setValue(scrollBar->maximum());

        const QSignalSpy awaySpy(tableView, &LogTableView::userScrolledAwayFromTail);
        QVERIFY(awaySpy.isValid());

        // `triggerAction(SliderToMinimum)` mirrors a Home keypress on
        // the scrollbar: the slider emits `actionTriggered`, our slot
        // sets `mNextValueChangeIsUser`, then the action proper
        // updates the slider value and fires `valueChanged` — which
        // now sees the user flag and emits `userScrolledAwayFromTail`.
        scrollBar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCoreApplication::processEvents();

        QCOMPARE(awaySpy.count(), 1);
        QVERIFY(!followAction->isChecked());
    }

    // Companion to `testFollowNewestDisengagesOnScrollbarAction`:
    // **Show newest lines first** mode preserves the user's reading
    // position when new lines arrive. Without preservation each
    // incoming batch grows the proxy's row count above the user's
    // current viewport row, the scrollbar value stays where it was,
    // and the visible content visually shifts down by the new rows'
    // height. With preservation the view records the topmost visible
    // row + its pixel offset before the structural change and
    // re-aligns the scrollbar after, so the row stays at the same
    // pixel position from the user's perspective (chat-app pattern).
    void TestNewestFirstPreservesReadingPositionAcrossBatches()
    {
        auto *rowOrderProxy = mWindow->findChild<RowOrderProxyModel *>();
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        QVERIFY(rowOrderProxy != nullptr);
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(followAction != nullptr);

        // The preservation hook is the **Follow newest OFF, user is
        // reading** path. In production a real scroll-away would
        // disengage Follow newest via `userScrolledAwayFromTail`; the
        // test bypasses that path by writing the scrollbar value
        // programmatically below, so we have to uncheck the action
        // up front to match the same end state.
        followAction->setEnabled(true);
        followAction->setChecked(false);

        // Force a known viewport size so `visualRect` / `indexAt`
        // produce meaningful pixel coordinates and the scrollbar
        // reaches a non-zero range below.
        tableView->resize(400, 200);
        tableView->show();
        QCoreApplication::processEvents();

        // Reverse the proxy and orient the table view's tail edge so
        // the preservation hook (which only fires for `TailEdge::Top`)
        // is in the right configuration. Mirrors what
        // `LogSession::ApplyDisplayOrder` does in production.
        rowOrderProxy->SetReversed(true);
        tableView->SetTailEdge(LogTableView::TailEdge::Top);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        // Seed the model with enough rows that the viewport is
        // genuinely scrollable.
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 50, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 50);

        QScrollBar *vbar = tableView->verticalScrollBar();
        QVERIFY(vbar != nullptr);
        if (vbar->maximum() == 0)
        {
            QSKIP("offscreen layout did not produce a scrollable viewport for the seeded rows");
        }

        // Scroll to the middle so the view is *not* at the
        // configured tail edge — preservation only kicks in here.
        const int midValue = vbar->maximum() / 2;
        vbar->setValue(midValue);
        QCoreApplication::processEvents();
        QVERIFY(vbar->value() > 0);

        // Capture the topmost visible row (mapped through both
        // proxies down to the source model) and the scrollbar value
        // at the start of the structural change.
        const QModelIndex topProxyBefore = tableView->indexAt(QPoint(0, 1));
        QVERIFY2(topProxyBefore.isValid(), "indexAt(0,1) must land inside a row");
        const int valueBefore = vbar->value();

        // Push another batch. In reversed mode the new rows land at
        // the visual top of the proxy; without preservation the
        // scrollbar value stays at `valueBefore` and the visible
        // content slides down by the new rows' total height. With
        // preservation the scrollbar advances by that same amount so
        // the previously-visible content stays put.
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 51, 5, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 55);

        const int valueAfter = vbar->value();
        QVERIFY2(
            valueAfter > valueBefore,
            qPrintable(QStringLiteral(
                           "scrollbar value should advance to compensate for the new top rows; "
                           "before=%1 after=%2"
            )
                           .arg(valueBefore)
                           .arg(valueAfter))
        );

        model->EndStreaming(false);
    }

    // Pill is hidden on a fresh idle window: no rows, no
    // scroll-away, nothing to announce. Pins the resting state
    // so a future change to the construction order is caught.
    //
    // Note: this group uses `isHidden()` instead of `!isVisible()`
    // because under the offscreen QPA the test window is never
    // mapped, so `isVisible()` is always false. `isHidden()`
    // reflects the explicit `setVisible(false)` the pill ctor
    // issues -- the production "would show if mapped" property.
    void TestJumpToTailPillHiddenOnIdle()
    {
        const auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(tableView != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY2(pill != nullptr, "log table view must construct the jump-to-tail pill");
        QVERIFY2(pill->isHidden(), "pill must be hidden on a fresh idle window");
        QCOMPARE(pill->Count(), 0);
    }

    static void TestJumpToTailPillHasOneArrow()
    {
        // The icon is the arrow, and it turns with the order. The text has none.
        JumpToTailPill pill(nullptr);
        pill.SetCount(1);
        QCOMPARE(pill.text(), QStringLiteral("1 new line"));
        pill.SetCount(5);
        QCOMPARE(pill.text(), QStringLiteral("5 new lines"));
        QVERIFY(!pill.icon().isNull());
        const QImage down = pill.icon().pixmap(pill.iconSize()).toImage();
        pill.SetArrowDirection(JumpToTailPill::ArrowDirection::Up);
        QCOMPARE(pill.text(), QStringLiteral("5 new lines"));
        QVERIFY(pill.icon().pixmap(pill.iconSize()).toImage() != down);
        pill.SetCount(5000);
        QCOMPARE(pill.text(), QStringLiteral("999+ new lines"));
    }

    // While the user is at the tail edge, inserted rows must not
    // raise the pill -- they're already current.
    void TestJumpToTailPillStaysHiddenAtTail()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        // Default `TailEdge::Bottom` + empty scrollbar starts us
        // at the tail edge.
        QVERIFY(tableView->verticalScrollBar()->value() >= tableView->verticalScrollBar()->maximum());

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 10, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 10);

        QCOMPARE(pill->Count(), 0);
        QVERIFY2(pill->isHidden(), "pill must stay hidden while the user sits at the tail edge");

        model->EndStreaming(false);
    }

    // After a user scroll-away from the tail, the next batch
    // raises the pill with a matching count. Uses
    // `triggerAction(SliderToMinimum)` so the scroll-edge state
    // machine sees a user-flagged change; a plain `setValue`
    // would be filtered out as programmatic.
    void TestJumpToTailPillSurfacesAfterScrollAway()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        // Seed scrollable rows, then simulate a user Home press
        // to scroll away from the bottom tail.
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 30, /*declareNewKey=*/true));
        QCoreApplication::processEvents();

        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 1000);
        vbar->setValue(vbar->maximum());
        // Re-seed the at-tail flag: the prior programmatic
        // `setValue` may have transitioned it silently. Production
        // reaches the same state via `SetTailEdge` in
        // `ApplyDisplayOrder`.
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        vbar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCoreApplication::processEvents();

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 31, 7, /*declareNewKey=*/false));
        QCoreApplication::processEvents();

        QCOMPARE(pill->Count(), 7);
        QVERIFY2(!pill->isHidden(), "pill must be un-hidden after a scroll-away + batch");

        model->EndStreaming(false);
    }

    // The pill count accumulates across batches: it tracks "rows
    // since you scrolled away", not "rows in the last batch".
    void TestJumpToTailPillAccumulatesAcrossBatches()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        // More rows than the view can show, or there is nothing to scroll away from.
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 100, /*declareNewKey=*/true));
        QCoreApplication::processEvents();

        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 1000);
        vbar->setValue(vbar->maximum());
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        vbar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCoreApplication::processEvents();

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 101, 3, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(pill->Count(), 3);

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 104, 5, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(pill->Count(), 8);

        model->EndStreaming(false);
    }

    // Returning to the tail edge zeroes the counter and hides
    // the pill: a single user scroll back catches them up.
    void TestJumpToTailPillResetsOnTailReturn()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 25, /*declareNewKey=*/true));
        QCoreApplication::processEvents();

        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 1000);
        vbar->setValue(vbar->maximum());
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        vbar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCoreApplication::processEvents();

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 26, 4, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(pill->Count(), 4);

        // User returns to the tail. `triggerAction` flags the
        // change as user-initiated, so `OnVerticalScrollValueChanged`
        // emits `userScrolledToTail` and drops the pending count.
        vbar->triggerAction(QAbstractSlider::SliderToMaximum);
        QCoreApplication::processEvents();

        QCOMPARE(pill->Count(), 0);

        model->EndStreaming(false);
    }

    // Clicking the pill emits `jumpToTailRequested`, which the
    // host turns into a scroll back to tail (zeroing the counter)
    // and a Follow-newest re-engage. Without the re-engage the
    // next batch would push the user behind the tail again.
    void TestJumpToTailPillClickJumpsAndResets()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(followAction != nullptr);
        JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        // Scrolling to the end turns Follow Newest on only for a live source, and here no loader sets one.
        auto restore = qScopeGuard([this] { FakeSource(*mWindow->ActiveSession()).Finish(); });
        FakeSource(*mWindow->ActiveSession()).StartStream({});

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 40, /*declareNewKey=*/true));
        QCoreApplication::processEvents();

        // Pin Follow on so the scroll-away assertion below is
        // meaningful (Follow already off would mask a missing
        // re-engage).
        followAction->setEnabled(true);
        followAction->setChecked(true);

        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 1000);
        vbar->setValue(vbar->maximum());
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        vbar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCoreApplication::processEvents();

        // Sanity-check the scroll-away disengaged Follow before
        // we exercise the re-engage path.
        QVERIFY2(
            !followAction->isChecked(),
            "scroll-away must disengage Follow newest before the click test exercises re-engage"
        );

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 41, 6, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(pill->Count(), 6);

        const QSignalSpy jumpSpy(tableView, &LogTableView::jumpToTailRequested);
        QVERIFY(jumpSpy.isValid());

        pill->click();
        QCoreApplication::processEvents();

        QCOMPARE(jumpSpy.count(), 1);
        // `JumpToNewestRow` scrolls back to the bottom; the
        // at-tail transition fires `ResetPendingNewRows`.
        QCOMPARE(pill->Count(), 0);
        // Follow newest must be re-engaged: the pill click is
        // "catch me up", not "show the tail once and then fall
        // behind again".
        QVERIFY2(followAction->isChecked(), "pill click must re-engage Follow newest in a live-tail session");

        model->EndStreaming(false);
    }

    // Following ends on the last row of each batch, not one batch short.
    void TestFollowNewestReachesLastRowOfEachBatch()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(followAction != nullptr);

        auto restore = qScopeGuard([this] { FakeSource(*mWindow->ActiveSession()).Finish(); });
        FakeSource(*mWindow->ActiveSession()).StartStream({});
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(mWindow));

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        const loglib::KeyId valueKey = sink->Keys().GetOrInsert("value");
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        followAction->setEnabled(true);
        followAction->setChecked(true);

        const QScrollBar *vbar = tableView->verticalScrollBar();
        constexpr int BATCH_ROWS = 200;
        for (int batch = 0; batch < 3; ++batch)
        {
            sink->OnBatch(MakeSyntheticBatch(
                streamSource, valueKey, (batch * BATCH_ROWS) + 1, BATCH_ROWS, /*declareNewKey=*/batch == 0
            ));
            QTRY_COMPARE(model->rowCount(), (batch + 1) * BATCH_ROWS);
            QCoreApplication::processEvents();
            QVERIFY(vbar->maximum() > 0);
            QCOMPARE(vbar->value(), vbar->maximum());
        }
        QVERIFY(followAction->isChecked());

        model->EndStreaming(false);
    }

    // `SetTailEdge(Top)` must flip the pill arrow to Up so the
    // glyph reads correctly in newest-first mode.
    void TestJumpToTailPillArrowFollowsTailEdge()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(tableView != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        QCOMPARE(tableView->GetTailEdge(), LogTableView::TailEdge::Bottom);
        QCOMPARE(pill->Direction(), JumpToTailPill::ArrowDirection::Down);

        tableView->SetTailEdge(LogTableView::TailEdge::Top);
        QCOMPARE(pill->Direction(), JumpToTailPill::ArrowDirection::Up);

        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        QCOMPARE(pill->Direction(), JumpToTailPill::ArrowDirection::Down);
    }

    // Regression: a tail-edge flip while the user was mid-scroll
    // used to leave the pill showing the old direction's tally
    // under the new arrow ("5 rows below" becoming "5 rows
    // above"). The fix gates the reset on the orientation flip
    // itself, not just on `mAtTailEdge`.
    void TestJumpToTailPillResetsOnEdgeFlipMidScroll()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 30, /*declareNewKey=*/true));
        QCoreApplication::processEvents();

        // Park at the (Bottom) tail, scroll away, then take a
        // batch so the pill ends up with a non-zero count under
        // Bottom orientation.
        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 1000);
        vbar->setValue(vbar->maximum());
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        vbar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCoreApplication::processEvents();

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 31, 5, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(pill->Count(), 5);

        // Park the scrollbar in the middle so neither tail edge
        // computes as true -- the exact mid-scroll condition
        // where the old `if (mAtTailEdge)` gate would skip the
        // reset. `setRange` is needed because `SliderToMinimum`
        // clamped the range to Qt's computed layout.
        vbar->setRange(0, 1000);
        vbar->setValue(500);

        tableView->SetTailEdge(LogTableView::TailEdge::Top);

        QCOMPARE(pill->Direction(), JumpToTailPill::ArrowDirection::Up);
        QCOMPARE(vbar->value(), 500);
        QCOMPARE(pill->Count(), 0);

        model->EndStreaming(false);
    }

    // `JumpToNewestRow` used to bail (and the pill click do
    // nothing) when the source's newest row was filtered out --
    // a common live-tail + level filter case. The fallback now
    // walks back to the first visible source row and ultimately
    // snaps to the proxy's visual tail, so the click always
    // moves the viewport.
    //
    // Setup: push values 1..30, exclude `value >= 26`, scroll
    // off tail, and check that `JumpToNewestRow` advances the
    // scrollbar (vs. the pre-fix early-return that left it put).
    void TestJumpToNewestRowFallbackToVisualTailWhenFiltered()
    {
        auto *model = mWindow->findChild<LogModel *>();
        auto *tableView = mWindow->findChild<LogTableView *>();
        LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(model != nullptr);
        QVERIFY(tableView != nullptr);
        QVERIFY(filterModel != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 30, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 30);

        const int valueCol = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY2(valueCol >= 0, "MakeSyntheticBatch must produce a 'value' column for the filter to target");

        // Exclude `value >= 26` so the source-newest row
        // (value=30) is filtered out -- the bug condition.
        {
            std::vector<loglib::RowPredicate> rules;
            rules.emplace_back(
                std::in_place_type<loglib::NumericRangeRowPredicate>,
                static_cast<size_t>(valueCol),
                std::optional<double>{},
                std::optional<double>{25.5}
            );
            SetFilterRules(*filterModel, std::move(rules));
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 30);
        QCOMPARE(filterModel->rowCount(), 25);

        // Park the scrollbar off tail; this test exercises
        // `JumpToNewestRow`'s mapping path, not the scroll-edge
        // state machine, so a plain `setRange` + `setValue` is
        // enough.
        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 1000);
        vbar->setValue(0);
        const int valueBefore = vbar->value();
        QCOMPARE(valueBefore, 0);

        mWindow->ActiveView()->JumpToNewestRow();
        QCoreApplication::processEvents();

        // Pre-fix: stays at 0 (source-newest mapping was
        // invalid). With the fallback we land near the proxy's
        // visual tail.
        QVERIFY2(
            vbar->value() > valueBefore,
            qPrintable(QStringLiteral(
                           "scrollbar must move toward the visual tail when the newest source row is "
                           "filtered out; value stayed at %1"
            )
                           .arg(vbar->value()))
        );

        model->EndStreaming(false);
    }

    // A row insert that grows `maximum` without moving `value`
    // used to leave `mAtTailEdge` stale (`OnVerticalScrollValueChanged`
    // only fires when `value` changes), so a user at the previous
    // tail would silently drift behind. The `rangeChanged`
    // listener refreshes the flag without emitting user-scroll
    // signals (a layout change must not toggle Follow newest).
    //
    // Drives `setRange` directly, because a row insert under the
    // offscreen QPA can call `setRange(0, 0)` during geometry and
    // mask the bug. A later user scroll shows what the view believed:
    // it only announces the arrival at the tail if it was away before,
    // and the other way round.
    void TestRangeChangeFreshensAtTailFlag()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(tableView != nullptr);

        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 0);
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);

        const QSignalSpy awaySpy(tableView, &LogTableView::userScrolledAwayFromTail);
        const QSignalSpy toSpy(tableView, &LogTableView::userScrolledToTail);
        QVERIFY(awaySpy.isValid());
        QVERIFY(toSpy.isValid());

        // The range grows, so the unchanged value is off the tail.
        vbar->setRange(0, 500);
        QCOMPARE(awaySpy.count(), 0);
        vbar->triggerAction(QAbstractSlider::SliderToMaximum);
        QCOMPARE(toSpy.count(), 1);

        // The range shrinks to the value, so it is at the tail again
        // (the rare "rows removed past value" branch).
        vbar->setValue(50);
        vbar->setRange(0, 50);
        QCOMPARE(vbar->value(), 50);
        QCOMPARE(toSpy.count(), 1);
        QCOMPARE(awaySpy.count(), 0);
        vbar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCOMPARE(awaySpy.count(), 1);
    }

    // Regression: under live-tail with Follow newest engaged,
    // signal ordering during a row insert (`rangeChanged` ->
    // `mAtTailEdge` to false -> our `OnRowsInserted` increments
    // -> `lineCountChanged` -> scroll-back -> reset) used to
    // briefly leak a count between steps 3 and 5. The fix
    // mirrors `actionFollowTail` into `mPendingNewRowsSuppressed`
    // so the increment short-circuits.
    //
    // Pin: with Follow engaged, no batch may push the pill above
    // zero regardless of signal ordering.
    void TestJumpToTailPillStaysZeroUnderFollowNewest()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(followAction != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        auto restore = qScopeGuard([this] { FakeSource(*mWindow->ActiveSession()).Finish(); });
        FakeSource(*mWindow->ActiveSession()).StartStream({});

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        // Engage Follow newest and verify the suppression flag
        // followed. Suppression must be active *before* the
        // batch arrives or the window we're closing would still
        // leak a count.
        followAction->setEnabled(true);
        followAction->setChecked(true);
        QVERIFY2(
            tableView->PendingNewRowsSuppressed(),
            "Follow newest engaging must mirror into the view's pending-new-rows suppression flag"
        );

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 25, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 25);

        QCOMPARE(pill->Count(), 0);
        QVERIFY2(pill->isHidden(), "pill must stay hidden across a batch in the live-tail Follow-newest steady state");

        // A second batch must also stay silent -- the
        // suppression flag is sticky, not one-shot.
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 26, 13, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(pill->Count(), 0);

        model->EndStreaming(false);
    }

    // Toggling Follow newest back on while scrolled away with a
    // pending tally must drain the count -- engaging suppression
    // implies the user has acknowledged the announcement.
    void TestFollowNewestEngagingClearsPendingTally()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(followAction != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        auto restore = qScopeGuard([this] { FakeSource(*mWindow->ActiveSession()).Finish(); });
        FakeSource(*mWindow->ActiveSession()).StartStream({});

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        // Start with Follow off so the scroll-away + batch path
        // accumulates a tally (same path as
        // `TestJumpToTailPillSurfaces*`, just under live-tail).
        followAction->setEnabled(true);
        followAction->setChecked(false);

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 30, /*declareNewKey=*/true));
        QCoreApplication::processEvents();

        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 1000);
        vbar->setValue(vbar->maximum());
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        vbar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCoreApplication::processEvents();

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 31, 4, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(pill->Count(), 4);

        // Toggle Follow back on. Engaging suppression must drain
        // the tally: "I trust auto-follow more than the catch-up
        // affordance".
        followAction->setChecked(true);

        QVERIFY2(
            tableView->PendingNewRowsSuppressed(),
            "engaging Follow newest must mirror into the view's pending-new-rows suppression flag"
        );
        QCOMPARE(pill->Count(), 0);

        model->EndStreaming(false);
    }

    // Regression: under a custom sort the pill-click scroll can
    // land short of the visual tail (the source-newest row sits
    // in the middle of the proxy), so `mAtTailEdge` never
    // transitions and `ResetPendingNewRows` would not fire. The
    // host's `jumpToTailRequested` handler now acknowledges
    // up-front so the count clears regardless of where the
    // scroll lands.
    void TestJumpToTailPillClickAcknowledgesUnderCustomSort()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        const QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(followAction != nullptr);
        JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        // Static session keeps Follow newest out of the picture:
        // live-tail's auto re-engage would drain the tally as a
        // side effect and mask the regression.
        auto restore = qScopeGuard([this] { FakeSource(*mWindow->ActiveSession()).Finish(); });
        FakeSource(*mWindow->ActiveSession()).StartOpening();

        loglib::StreamLineSource &streamSource = BeginSyntheticStaticSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 30, /*declareNewKey=*/true));
        QCoreApplication::processEvents();

        // Sort descending so source-newest (value=30) lands at
        // proxy row 0 -- the visual top under Bottom orientation.
        // `JumpToNewestRow`'s `scrollTo(PositionAtBottom)` then
        // can't move that row to the visual bottom, leaving the
        // scrollbar short of `maximum()`.
        const int valueCol = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY2(valueCol >= 0, "MakeSyntheticBatch must produce a 'value' column for the sort to target");
        tableView->sortByColumn(valueCol, Qt::DescendingOrder);
        QCoreApplication::processEvents();

        // Park scrolled away and seed a pending tally via a
        // second batch. The count tracks "rows since I scrolled
        // away" regardless of where they land visually.
        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 1000);
        vbar->setValue(vbar->maximum());
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        vbar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCoreApplication::processEvents();

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 31, 8, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QVERIFY2(
            pill->Count() > 0,
            qPrintable(QStringLiteral("precondition: pill must have non-zero tally before the click; got %1")
                           .arg(pill->Count()))
        );

        // Click the pill. The host handler calls
        // `AcknowledgePendingNewRows` up-front, so the count
        // clears regardless of where the scroll lands.
        pill->click();
        QCoreApplication::processEvents();

        QCOMPARE(pill->Count(), 0);

        model->EndStreaming(false);
    }

    // Accessibility contract: the pill must be keyboard-reachable
    // (`Qt::TabFocus`) and its `accessibleName` must include the
    // running count so AT users hear updates (Qt's bridge prefers
    // `accessibleName` over the visible `text`). Substring match
    // on the digit keeps the assertion robust to locale wording.
    void TestJumpToTailPillAccessibilityContract()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        QCOMPARE(pill->focusPolicy(), Qt::TabFocus);
        QVERIFY2(
            pill->accessibleName().contains(QStringLiteral("Jump to newest row")),
            "pill accessibleName must reference the action while the count is zero"
        );

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 30, /*declareNewKey=*/true));
        QCoreApplication::processEvents();

        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 1000);
        vbar->setValue(vbar->maximum());
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        vbar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCoreApplication::processEvents();

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 31, 7, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(pill->Count(), 7);

        // Live-update path: with a non-zero count, the
        // accessible name must include the count so screen
        // readers convey *how many* rows are pending.
        // Substring match: locales rephrase the sentence (and
        // some embed `7` differently), the contract is that
        // the digit is present in the announced name.
        QVERIFY2(
            pill->accessibleName().contains(QStringLiteral("7")),
            qPrintable(QStringLiteral("pill accessibleName must include the running count for AT users; got: %1")
                           .arg(pill->accessibleName()))
        );

        model->EndStreaming(false);
    }

    // When every row is filtered out, `JumpToNewestRow` has
    // nothing to scroll to and used to leave the pill stranded.
    // The empty-proxy branch now acknowledges so a pending tally
    // doesn't linger across the swallow.
    void TestJumpToNewestRowAcknowledgesWhenProxyEmpty()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(filterModel != nullptr);
        const JumpToTailPill *pill = tableView->findChild<JumpToTailPill *>();
        QVERIFY(pill != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 30, /*declareNewKey=*/true));
        QCoreApplication::processEvents();

        // Park scrolled away and accumulate a pending count.
        QScrollBar *vbar = tableView->verticalScrollBar();
        vbar->setRange(0, 1000);
        vbar->setValue(vbar->maximum());
        tableView->SetTailEdge(LogTableView::TailEdge::Bottom);
        vbar->triggerAction(QAbstractSlider::SliderToMinimum);
        QCoreApplication::processEvents();

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 31, 4, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(pill->Count(), 4);

        // Tighten the filter to swallow every row. Pre-fix the
        // empty-proxy branch left the pill alone.
        const int valueCol = ColumnByHeader(*model, QStringLiteral("value"));
        QVERIFY2(valueCol >= 0, "MakeSyntheticBatch must produce a 'value' column");
        {
            std::vector<loglib::RowPredicate> rules;
            // Range that excludes every value (max < min).
            rules.emplace_back(
                std::in_place_type<loglib::NumericRangeRowPredicate>,
                static_cast<size_t>(valueCol),
                std::optional<double>{1000.0},
                std::optional<double>{0.0}
            );
            SetFilterRules(*filterModel, std::move(rules));
        }
        QCoreApplication::processEvents();
        QCOMPARE(filterModel->rowCount(), 0);

        mWindow->ActiveView()->JumpToNewestRow();
        QCoreApplication::processEvents();

        QCOMPARE(pill->Count(), 0);

        model->EndStreaming(false);
    }

    // Alternating row colours stay off on the log table regardless
    // of newest-first orientation. Per-level theme colours already
    // partition rows; toggling alternation also used to flicker
    // every batch in newest-first mode. The test guards against a
    // regression that re-enables alternation.
    void TestAlternatingRowColoursDisabledInNewestFirstMode()
    {
        const auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);

        const bool originalNewestFirst = TestSettings().StreamNewestFirst();
        auto restoreNewestFirst = qScopeGuard([this, originalNewestFirst]() {
            TestSettings().SetStreamNewestFirst(originalNewestFirst);
            FakeSource(*mWindow->ActiveSession()).Finish();
        });

        // Stage a stream-mode session so `ApplyDisplayOrder` consults
        // `StreamNewestFirst()` (and not `FileNewestFirst()`).
        static_cast<void>(BeginSyntheticStreamSession(*model));
        FakeSource(*mWindow->ActiveSession()).StartStream({});

        TestSettings().SetStreamNewestFirst(false);
        QVERIFY2(
            !tableView->alternatingRowColors(),
            "log table must keep alternating row colours off regardless of display order"
        );

        TestSettings().SetStreamNewestFirst(true);
        QVERIFY2(
            !tableView->alternatingRowColors(), "log table must keep alternating row colours off in newest-first mode"
        );

        TestSettings().SetStreamNewestFirst(false);
        QVERIFY2(
            !tableView->alternatingRowColors(),
            "log table must keep alternating row colours off after toggling newest-first back"
        );

        model->EndStreaming(false);
    }

    // Static-mode parallel of `testAlternatingRowColoursDisabledInNewestFirstMode`:
    // when the active session is static the apply path must read the
    // **static** preference (`AppSettings::FileNewestFirst`),
    // not the stream-mode one. Toggling only the stream-mode flag must
    // be a no-op while a static session is active.
    void TestStaticNewestFirstReversesProxyOrder()
    {
        const auto *rowOrderProxy = mWindow->findChild<RowOrderProxyModel *>();
        const auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(rowOrderProxy != nullptr);
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);

        const bool originalStream = TestSettings().StreamNewestFirst();
        const bool originalStatic = TestSettings().FileNewestFirst();
        auto restore = qScopeGuard([this, originalStream, originalStatic]() {
            TestSettings().SetStreamNewestFirst(originalStream);
            TestSettings().SetFileNewestFirst(originalStatic);
            FakeSource(*mWindow->ActiveSession()).Finish();
        });

        BeginSyntheticStaticSession(*model);
        FakeSource(*mWindow->ActiveSession()).StartOpening();

        // Stream-mode flag has no effect on a static session: with
        // the stream flag ON and the static flag OFF, the proxy
        // stays in the identity orientation. Alternation stays off
        // (per-level theme colours own the row partitioning).
        TestSettings().SetStreamNewestFirst(true);
        TestSettings().SetFileNewestFirst(false);
        QVERIFY2(!rowOrderProxy->IsReversed(), "static session must ignore the stream-mode newest-first flag");
        QVERIFY(!tableView->alternatingRowColors());

        // Flipping the static-mode flag drives the same proxy reversal
        // as the stream-mode flag does for live-tail sessions.
        TestSettings().SetFileNewestFirst(true);
        QVERIFY(rowOrderProxy->IsReversed());
        QVERIFY(!tableView->alternatingRowColors());

        TestSettings().SetFileNewestFirst(false);
        QVERIFY(!rowOrderProxy->IsReversed());
        QVERIFY(!tableView->alternatingRowColors());

        model->EndStreaming(false);
    }

    // Regression for the user-reported "static file mode keeps
    // following the newest data" bug: while a large static file is
    // being parsed, every batch fires `LogModel::lineCountChanged`,
    // which in turn called `ScrollToNewestRowIfFollowing()` whenever
    // `mModel->IsStreamingActive()` -- a flag that's true for *both*
    // live-tail and static sessions. With `actionFollowTail` defaulting
    // to checked at startup (and on every `streamingFinished` reset),
    // a static session would silently chase the newest parsed row and
    // yank the viewport away from wherever the user had scrolled.
    //
    // Only a live source is followed, and `ScrollToNewestRowIfFollowing()`
    // checks that itself too.
    //
    // The test simulates a static-mode batch arrival after the user
    // has scrolled away from the bottom and asserts the scrollbar
    // value does not change.
    void TestStaticSessionDoesNotFollowNewestRows()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        const QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(followAction != nullptr);

        auto restore = qScopeGuard([this] { FakeSource(*mWindow->ActiveSession()).Finish(); });

        // Static session, with `actionFollowTail` left in its startup
        // baseline (checked). Production users never see this toggle
        // in static mode (the toolbar is hidden, the action is
        // disabled), but the *value* persists across sessions and is
        // what the buggy auto-scroll path was reading.
        loglib::StreamLineSource &streamSource = BeginSyntheticStaticSession(*model);
        FakeSource(*mWindow->ActiveSession()).StartOpening();
        QVERIFY(followAction->isChecked());

        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        // Force a known viewport size so the seeded rows actually
        // produce a scrollable range.
        tableView->resize(400, 200);
        tableView->show();
        QCoreApplication::processEvents();

        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 200, /*declareNewKey=*/true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 200);

        QScrollBar *vbar = tableView->verticalScrollBar();
        QVERIFY(vbar != nullptr);
        if (vbar->maximum() == 0)
        {
            QSKIP("offscreen layout did not produce a scrollable viewport for the seeded rows");
        }

        // Park the user mid-file. A live-tail session would re-yank
        // the viewport to the bottom on the next batch (see
        // `testFollowNewestDisengagesOnScrollbarAction` for the
        // production scroll-away behaviour); a static session must
        // leave the value alone.
        const int parkedValue = vbar->maximum() / 2;
        vbar->setValue(parkedValue);
        QCoreApplication::processEvents();
        QCOMPARE(vbar->value(), parkedValue);

        // Push another batch; the slot must not snap the viewport
        // to the bottom (only live-tail sessions follow).
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 201, 200, /*declareNewKey=*/false));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 400);

        // Post-fix: the scrollbar's range can grow because rows were
        // appended, but the *value* must not have been programmatic-
        // ally snapped to the new maximum. Allow at most a small
        // delta from any layout / viewport recalc that genuinely
        // affected the parked row's pixel position.
        const int valueAfter = vbar->value();
        QVERIFY2(
            qAbs(valueAfter - parkedValue) <= 4,
            qPrintable(QStringLiteral(
                           "static-mode batch must not move the scrollbar; "
                           "parked=%1 after=%2 max=%3"
            )
                           .arg(parkedValue)
                           .arg(valueAfter)
                           .arg(vbar->maximum()))
        );
        QVERIFY2(
            valueAfter < vbar->maximum(),
            qPrintable(QStringLiteral(
                           "static-mode batch must not snap the scrollbar to the bottom; "
                           "after=%1 max=%2"
            )
                           .arg(valueAfter)
                           .arg(vbar->maximum()))
        );

        model->EndStreaming(false);
    }

    // Companion to `testStaticSessionDoesNotFollowNewestRows`:
    // user scroll-to-tail must not silently re-arm
    // `actionFollowTail` in a static session. The slot must gate
    // on session mode, not on `IsStreamingActive()` (which is true
    // for static sessions too).
    // partially-parsed static file would have the next incoming
    // batch yank the viewport away.
    void TestStaticSessionDoesNotReArmFollowOnScrollToTail()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        auto *model = mWindow->findChild<LogModel *>();
        QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        QVERIFY(tableView != nullptr);
        QVERIFY(model != nullptr);
        QVERIFY(followAction != nullptr);

        auto restore = qScopeGuard([this] { FakeSource(*mWindow->ActiveSession()).Finish(); });

        BeginSyntheticStaticSession(*model);
        FakeSource(*mWindow->ActiveSession()).StartOpening();

        // Force the action *unchecked* so the re-arm path has a
        // visible state transition to attempt.
        followAction->setChecked(false);
        QVERIFY(!followAction->isChecked());

        const QSignalSpy toSpy(tableView, &LogTableView::userScrolledToTail);
        QVERIFY(toSpy.isValid());

        // Synthesise the same `userScrolledToTail` emission the
        // production path produces when the user drags the scrollbar
        // to the bottom edge. Going through `Q_EMIT` here is the
        // narrowest possible exercise of the slot we just narrowed.
        Q_EMIT tableView->userScrolledToTail();
        QCoreApplication::processEvents();

        QCOMPARE(toSpy.count(), 1);
        QVERIFY2(!followAction->isChecked(), "scroll-to-tail in static mode must not re-arm the Follow newest toggle");

        model->EndStreaming(false);
    }

    // Mode-transition guard: with both flags ON, switching from a
    // static session to a stream session must keep the proxy reversed
    // because both modes' preferences agree. Then with only the
    // *static* flag ON, the proxy must reverse on a static session and
    // de-reverse on a stream session, proving the mode dispatch in
    // `ApplyDisplayOrder` actually picks per-mode (and isn't reading
    // either flag's value unconditionally).
    void TestNewestFirstFollowsSessionModeOnTransition()
    {
        const auto *rowOrderProxy = mWindow->findChild<RowOrderProxyModel *>();
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(rowOrderProxy != nullptr);
        QVERIFY(model != nullptr);

        const bool originalStream = TestSettings().StreamNewestFirst();
        const bool originalStatic = TestSettings().FileNewestFirst();
        auto restore = qScopeGuard([this, originalStream, originalStatic]() {
            TestSettings().SetStreamNewestFirst(originalStream);
            TestSettings().SetFileNewestFirst(originalStatic);
            FakeSource(*mWindow->ActiveSession()).Finish();
        });

        // Both ON: every session orientation should land reversed.
        TestSettings().SetStreamNewestFirst(true);
        TestSettings().SetFileNewestFirst(true);

        BeginSyntheticStaticSession(*model);
        FakeSource(*mWindow->ActiveSession()).StartOpening();
        QVERIFY(rowOrderProxy->IsReversed());

        // End the static session and start a stream one; the proxy
        // must stay reversed because the stream-mode flag is also ON.
        model->EndStreaming(false);
        static_cast<void>(BeginSyntheticStreamSession(*model));
        FakeSource(*mWindow->ActiveSession()).StartStream({});
        QVERIFY(rowOrderProxy->IsReversed());

        // Asymmetric: only the static-mode flag is ON. The proxy must
        // de-reverse for the stream session (still active) and only
        // re-reverse once we transition back to a static session.
        TestSettings().SetStreamNewestFirst(false);
        QVERIFY2(
            !rowOrderProxy->IsReversed(), "stream session must follow the stream-mode flag, not the static-mode one"
        );

        model->EndStreaming(false);
        BeginSyntheticStaticSession(*model);
        FakeSource(*mWindow->ActiveSession()).StartOpening();
        QVERIFY2(
            rowOrderProxy->IsReversed(),
            "static session must follow the static-mode flag even when the stream-mode flag is OFF"
        );

        model->EndStreaming(false);
    }

    // The parser of a running session has a copy of the columns, so
    // they cannot be moved. The menu of the header stays, because it
    // also hides, filters and sorts.
    void TestStreamingDisablesOnlyColumnReorder()
    {
        QVERIFY(StreamFixtureForColumnTests() >= 0);
        auto *tableView = mWindow->findChild<LogTableView *>();
        const QHeaderView *header = tableView->horizontalHeader();
        QVERIFY(header != nullptr);

        // Idle baseline: drag + custom context menu armed.
        QVERIFY2(header->sectionsMovable(), "precondition: header must allow drag in idle state");
        QCOMPARE(header->contextMenuPolicy(), Qt::CustomContextMenu);

        // Streaming-armed: gate fires on every open path.
        FakeSource(*mWindow->ActiveSession()).StartOpening();
        QVERIFY2(!header->sectionsMovable(), "drag must be disabled while rows arrive");
        QCOMPARE(header->contextMenuPolicy(), Qt::CustomContextMenu);

        FakeSource(*mWindow->ActiveSession()).Finish();
        QVERIFY2(header->sectionsMovable(), "drag must be possible again at the end");
        QCOMPARE(header->contextMenuPolicy(), Qt::CustomContextMenu);
    }
};

QTEST_MAIN(LogTableViewWindowTest)
#include "log_table_view_window_test.moc"
