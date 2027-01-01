#include "application/single_instance_guard.hpp"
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
#include "dialogs/network_stream_dialog.hpp"
#include "dialogs/regex_templates_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "filter_conditions.hpp"
#include "models/find_matcher.hpp"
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
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "theme/anchor_colors.hpp"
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

#include <loglib/core/file_line_source.hpp>
#include <loglib/core/stop_token.hpp>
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

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <utility>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class FindRecordWidgetWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // The base class of the window hides the docks, and by then the members of the window are gone. So no signal of a
    // dock may still reach the window.
    void TestDocksAndFindBarDoNotCallAWindowThatIsBeingDestroyed()
    {
        auto window = std::make_unique<TestWindow>();
        window->show();
        const auto docks = window->findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly);
        QVERIFY(!docks.isEmpty());
        for (QDockWidget *dock : docks)
        {
            dock->show();
        }
        auto *findBar = window->findChild<FindBar *>();
        QVERIFY(findBar != nullptr);
        findBar->show();
        QCoreApplication::processEvents();
        QVERIFY(findBar->isVisible());

        // The window clears the matches in the rail when the find bar is hidden.
        const auto *rail = window->findChild<OverviewRailModel *>();
        QVERIFY(rail != nullptr);
        int clearCount = 0;
        QObject::connect(rail, &OverviewRailModel::matchesChanged, rail, [&clearCount] { ++clearCount; });
        findBar->hide();
        QVERIFY(clearCount > 0);
        findBar->show();
        QCoreApplication::processEvents();
        QVERIFY(findBar->isVisible());

        clearCount = 0;
        window.reset();
        QCOMPARE(clearCount, 0);
    }

    // Find must skip hidden columns. The fixture has `level`
    // (info/warn/...) and `msg` (m0..m199); "info" only matches
    // `level`, so hiding `level` yields an empty match list.
    void TestFindSkipsHiddenColumns()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();

        const LogFilterModel *proxy = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(proxy != nullptr, "MainWindow must own a LogFilterModel");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(proxy->rowCount() > 0, "fixture must yield at least one row");

        const QModelIndex start = proxy->index(0, 0);
        const FindMatcher matcher({.text = QStringLiteral("info"), .caseSensitive = true});

        // Sanity: with `level` visible, "info" matches at least one row.
        const QModelIndexList beforeHide = proxy->MatchRow(start, matcher);
        QVERIFY2(!beforeHide.isEmpty(), "precondition: 'info' must match while level is visible");
        QCOMPARE(beforeHide.front().column(), levelCol);

        mWindow->ActiveView()->Columns().SetVisible(levelCol, false);
        QVERIFY(!model->Layout().Columns()[static_cast<size_t>(levelCol)].visible);

        const QModelIndexList afterHide = proxy->MatchRow(start, matcher);
        QVERIFY2(
            afterHide.isEmpty(), "Find must skip hidden columns; hiding the only matching column must yield no result"
        );
    }

    // Regression: `MatchRow` skips hidden columns, but column-
    // visibility flips don't emit any of the proxy signals the find
    // cache hooks. Without explicit invalidation the "*i* of *N*"
    // indicator would strand a count that includes hits in
    // now-hidden columns. `SetColumnVisible` /
    // `ApplyColumnVisibility` call `LogSession::InvalidateFindMatches`.
    //
    // The main window must be realised so the find bar is visible
    // (the bump gate skips recounts when the bar is hidden).
    void TestHidingColumnInvalidatesFindCache()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "category column must exist after streaming");

        auto *findRecord = mWindow->findChild<FindRecordWidget *>();
        QVERIFY2(findRecord != nullptr, "MainWindow must own a FindRecordWidget");
        auto *findBar = mWindow->findChild<FindBar *>();
        QVERIFY2(findBar != nullptr, "MainWindow must own a FindBar");
        auto *edit = findRecord->findChild<QLineEdit *>(QStringLiteral("findEdit"));
        QVERIFY2(edit != nullptr, "FindRecordWidget must expose its line edit");

        // Realise the window so the bump gate lets through.
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(mWindow, 60000));
        findBar->show();
        QCoreApplication::processEvents();
        QVERIFY2(findBar->isVisible(), "the find bar must be visible for the bump gate to pass");

        edit->setText(QStringLiteral("info"));
        QSignalSpy spy(findRecord, &FindRecordWidget::MatchCountRequested);
        QVERIFY(spy.isValid());
        // Drain the textChanged debounce so the next emit is
        // unambiguously caused by the hide.
        QVERIFY2(
            spy.count() > 0 || spy.wait(60000), "initial textChanged must trigger a debounced MatchCountRequested"
        );
        spy.clear();

        mWindow->ActiveView()->Columns().SetVisible(categoryCol, false);
        QVERIFY2(
            spy.count() > 0 || spy.wait(60000),
            "Hiding a column must invalidate the find cache and trigger a fresh MatchCountRequested"
        );
    }

    // At its minimum width the find bar still has room for every child.
    void TestFindBarChildrenDoNotOverlapAtMinimumWidth()
    {
        FindRecordWidget bar;
        bar.resize(bar.minimumSizeHint());
        bar.show();
        QCoreApplication::processEvents();

        const auto children = bar.findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly);
        QVERIFY(children.size() > 1);
        for (qsizetype i = 0; i < children.size(); ++i)
        {
            for (qsizetype j = i + 1; j < children.size(); ++j)
            {
                if (children[i]->isVisible() && children[j]->isVisible())
                {
                    QVERIFY2(
                        !children[i]->geometry().intersects(children[j]->geometry()),
                        qPrintable(QStringLiteral("%1 overlaps %2")
                                       .arg(children[i]->accessibleName(), children[j]->accessibleName()))
                    );
                }
            }
        }
    }

    // Regression: `LogFilterModel::MatchRow` formats cells via
    // `LogTable::FormattedValueAt` + `ConvertToSingleLineCompactQString`,
    // skipping the `data()` -> `QVariant<QString>` round-trip.
    // Match results must stay identical to the slow path.
    void TestFindUsesFormattedValueFastPath()
    {
        const QStringList levels{
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
        };
        QStringList lines;
        lines.reserve(40);
        for (int i = 0; i < 40; ++i)
        {
            lines.append(QStringLiteral(R"({"category": "%1", "msg": "row%2"})").arg(levels[i % levels.size()]).arg(i));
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
        QCOMPARE(model->rowCount(), 40);

        const LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel proxy");

        // Walk the table the same way Find does (every column,
        // `MatchContains | MatchWrap`) to compute expected `info` rows.
        const int rowCount = filterModel->rowCount();
        const int columnCount = filterModel->columnCount();
        QVERIFY(rowCount > 0 && columnCount > 0);

        QList<int> expectedRows;
        for (int row = 0; row < rowCount; ++row)
        {
            for (int col = 0; col < columnCount; ++col)
            {
                const QString cell = filterModel->index(row, col).data(Qt::DisplayRole).toString();
                if (cell.contains(QStringLiteral("info")))
                {
                    expectedRows.append(row);
                    break;
                }
            }
        }
        QVERIFY2(!expectedRows.isEmpty(), "fixture must contain at least one 'info' match");

        // MatchRow reads the cells without data(), and must find the same rows.
        const QModelIndex start = filterModel->index(0, 0);
        const QList<QModelIndex> hits = filterModel->MatchRow(
            start, FindMatcher({.text = QStringLiteral("info"), .caseSensitive = true}), LogFilterModel::UNLIMITED_HITS
        );

        QList<int> actualRows;
        actualRows.reserve(hits.size());
        for (const QModelIndex &idx : hits)
        {
            actualRows.append(idx.row());
        }
        std::ranges::sort(actualRows);

        QList<int> expectedSorted = expectedRows;
        std::ranges::sort(expectedSorted);
        QCOMPARE(actualRows, expectedSorted);

        model->EndStreaming(false);
    }

    // Regression: `FindRecords` previously routed the proxy
    // `currentIndex()` through `mModel->index(...)`, mixing proxy
    // and source coords. The bug was latent (MatchRow only reads
    // `.row()` / `.parent()`), so this test pins the production
    // wiring under an active filter.
    void TestFindRespectsActiveFilter()
    {
        // 12 rows alternating info/warn -> filtered to 6 visible info rows.
        const QStringList levels{QStringLiteral("info"), QStringLiteral("warn")};
        constexpr int FIXTURE_LINES = 12;
        QStringList lines;
        lines.reserve(FIXTURE_LINES);
        for (int i = 0; i < FIXTURE_LINES; ++i)
        {
            lines.append(QStringLiteral(R"({"category": "%1", "msg": "row%2"})").arg(levels[i % levels.size()]).arg(i));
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

        const int levelCol = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(levelCol >= 0, "level column must exist");

        // Install an enum filter selecting only "info" -> 6 visible rows.
        const QString filterId = QStringLiteral("find-with-filter");
        SetFilter(mWindow->ActiveSession(), filterId, levelCol, Values({QStringLiteral("info")}));
        QCoreApplication::processEvents();

        LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel proxy");
        QCOMPARE(filterModel->rowCount(), FIXTURE_LINES / 2);

        // The table view's selection model is what `Find` reads
        // to pick the start index.
        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY2(tableView != nullptr, "MainWindow must own a LogTableView");
        QCOMPARE(tableView->model(), filterModel);

        // Current index at proxy row 1 -> first forward hit
        // (skipping the selected row) lands at proxy row 2.
        const int startProxyRow = 1;
        const QModelIndex startProxyIdx = filterModel->index(startProxyRow, 0);
        QVERIFY(startProxyIdx.isValid());
        tableView->selectionModel()->setCurrentIndex(
            startProxyIdx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows
        );
        QVERIFY(tableView->selectionModel()->isRowSelected(startProxyRow));

        // `MatchRow` always rebuilds through `this->index(...)`, so the
        // strongest invariant we can pin is "result row < proxy
        // rowCount and the cell matches the needle".
        QVERIFY(model->rowCount() > filterModel->rowCount());

        // Drive `FindRecords` (next=true, no wildcard / regex).
        emit mWindow->findChild<FindRecordWidget *>()->FindRecords(
            FindQuery{.text = QStringLiteral("info"), .caseSensitive = true}, true
        );
        QCoreApplication::processEvents();

        // Selection moved to the next visible info row.
        const QModelIndex selected = tableView->selectionModel()->currentIndex();
        QVERIFY2(selected.isValid(), "FindRecords must move the current index to a match");
        QCOMPARE(selected.model(), filterModel);
        QVERIFY2(
            selected.row() >= 0 && selected.row() < filterModel->rowCount(),
            qPrintable(QStringLiteral("selected row %1 must be inside the filtered proxy [0, %2)")
                           .arg(selected.row())
                           .arg(filterModel->rowCount()))
        );
        QVERIFY2(
            selected.row() != startProxyRow, "next-match must advance past the selected start row when `skipFirstN==1`"
        );

        const QString cellText = filterModel->index(selected.row(), levelCol).data(Qt::DisplayRole).toString();
        QCOMPARE(cellText, QStringLiteral("info"));

        // Cross-check: filter is active and Find stayed inside it.
        for (int r = 0; r < filterModel->rowCount(); ++r)
        {
            const QString v = filterModel->index(r, levelCol).data(Qt::DisplayRole).toString();
            QCOMPARE(v, QStringLiteral("info"));
        }

        model->EndStreaming(false);
    }

    // Regression: Find Next must land on every consecutive match.
    // A double-advance (e.g. FindRecords firing twice per Enter /
    // click, or skipFirstN skipping a row and a match) presents as
    // "every other hit is skipped".
    void TestFindNextVisitsEveryConsecutiveMatch()
    {
        // Every row contains "needle" so matches are consecutive
        // proxy rows 0..N-1 — the strongest repro for skip-by-two.
        constexpr int FIXTURE_LINES = 8;
        QStringList lines;
        lines.reserve(FIXTURE_LINES);
        for (int i = 0; i < FIXTURE_LINES; ++i)
        {
            lines.append(QStringLiteral(R"({"msg": "needle row%1"})").arg(i));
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

        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY2(tableView != nullptr, "MainWindow must own a LogTableView");
        const LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel proxy");
        QCOMPARE(filterModel->rowCount(), FIXTURE_LINES);

        // Clear any inherited selection so the first Next starts at
        // row 0 with skipFirstN==0.
        tableView->selectionModel()->clearSelection();
        tableView->selectionModel()->setCurrentIndex(filterModel->index(0, 0), QItemSelectionModel::NoUpdate);

        QList<int> visited;
        visited.reserve(FIXTURE_LINES);
        for (int step = 0; step < FIXTURE_LINES; ++step)
        {
            emit mWindow->findChild<FindRecordWidget *>()->FindRecords(
                FindQuery{.text = QStringLiteral("needle"), .caseSensitive = true}, true
            );
            const QModelIndex selected = tableView->selectionModel()->currentIndex();
            QVERIFY2(selected.isValid(), "FindRecords must select a match");
            visited.append(selected.row());
        }

        QList<int> expected;
        expected.reserve(FIXTURE_LINES);
        for (int i = 0; i < FIXTURE_LINES; ++i)
        {
            expected.append(i);
        }
        QCOMPARE(visited, expected);

        model->EndStreaming(false);
    }

    // Same consecutive-match walk, but driven through the find bar's
    // Enter / Next-button signals so a double-emit of `FindRecords`
    // cannot hide behind direct slot invocation.
    void TestFindNextViaUiDoesNotDoubleAdvance()
    {
        constexpr int FIXTURE_LINES = 6;
        QStringList lines;
        lines.reserve(FIXTURE_LINES);
        for (int i = 0; i < FIXTURE_LINES; ++i)
        {
            lines.append(QStringLiteral(R"({"msg": "needle row%1"})").arg(i));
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

        auto *findRecord = mWindow->findChild<FindRecordWidget *>();
        QVERIFY2(findRecord != nullptr, "MainWindow must own a FindRecordWidget");
        auto *edit = findRecord->findChild<QLineEdit *>(QStringLiteral("findEdit"));
        auto *nextButton = findRecord->findChild<QToolButton *>(QStringLiteral("findNext"));
        QVERIFY2(edit != nullptr && nextButton != nullptr, "find edit + next button must exist");

        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY2(tableView != nullptr, "MainWindow must own a LogTableView");
        const LogFilterModel *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel proxy");

        tableView->selectionModel()->clearSelection();
        tableView->selectionModel()->setCurrentIndex(filterModel->index(0, 0), QItemSelectionModel::NoUpdate);

        edit->setText(QStringLiteral("needle"));
        QSignalSpy findSpy(findRecord, &FindRecordWidget::FindRecords);
        QVERIFY(findSpy.isValid());

        // Enter in the search field must emit FindRecords exactly once
        // and advance by exactly one match.
        edit->setFocus();
        QTest::keyClick(edit, Qt::Key_Return);
        QCOMPARE(findSpy.count(), 1);
        QCOMPARE(tableView->selectionModel()->currentIndex().row(), 0);

        // Next button: same single-step contract. The bar is hidden, so nothing counts the matches that enable it.
        findRecord->SetMatchInfo(1, FIXTURE_LINES);
        findSpy.clear();
        QTest::mouseClick(nextButton, Qt::LeftButton);
        QCOMPARE(findSpy.count(), 1);
        QCOMPARE(tableView->selectionModel()->currentIndex().row(), 1);

        // Enter again from the edit field after the button click
        // (focus may have moved) — still one step, not a double jump.
        findSpy.clear();
        edit->setFocus();
        QTest::keyClick(edit, Qt::Key_Return);
        QCOMPARE(findSpy.count(), 1);
        QCOMPARE(tableView->selectionModel()->currentIndex().row(), 2);

        model->EndStreaming(false);
    }

    // Regression: `FindRecords` used to OR `MatchContains` with the
    // regex / wildcard flags. `Matches` short-circuits on contains,
    // so the toggles were silently no-ops.
    void TestFindUsesRegexFlagAndIgnoresContainsShadow()
    {
        const QStringList lines{
            QStringLiteral(R"({"msg": "abc-123"})"),
            QStringLiteral(R"({"msg": "abc-xyz"})"),
            QStringLiteral(R"({"msg": "zzz-123"})"),
            QStringLiteral(R"({"msg": "abc-456"})"),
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
        QCOMPARE(model->rowCount(), lines.size());

        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY2(tableView != nullptr, "MainWindow must own a LogTableView");
        auto *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel");

        // Anchor at row 0 so `FindRecords` walks forward from row 1.
        tableView->selectionModel()->setCurrentIndex(
            filterModel->index(0, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows
        );

        // The expression matches rows 0 and 3 only, and no row has it as plain text.
        emit mWindow->findChild<FindRecordWidget *>()->FindRecords(
            FindQuery{.text = QStringLiteral("abc-\\d+"), .mode = FindMode::Regex, .caseSensitive = true}, true
        );
        QCoreApplication::processEvents();

        QModelIndex selected = tableView->selectionModel()->currentIndex();
        QVERIFY2(selected.isValid(), "regex find must advance to a match");
        QVERIFY2(selected.row() != 0, "regex find must not stall on the start row");
        const QString cell = filterModel->index(selected.row(), 0).data(Qt::DisplayRole).toString();
        QVERIFY2(
            cell.contains(QStringLiteral("abc-")) && cell != QStringLiteral("abc-xyz"),
            qPrintable(QStringLiteral("regex find landed on unexpected row text: %1").arg(cell))
        );

        // No row has the text *xyz*, so a hit shows that it was used as a pattern.
        const QModelIndex wildcardStart = filterModel->index(0, 0);
        QVERIFY(wildcardStart.isValid());
        const QModelIndexList wildcardHits = filterModel->MatchRow(
            wildcardStart,
            FindMatcher({.text = QStringLiteral("*xyz*"), .mode = FindMode::Wildcard, .caseSensitive = true}),
            LogFilterModel::UNLIMITED_HITS
        );
        QCOMPARE(wildcardHits.size(), 1);
        const QString wildcardCell = filterModel->index(wildcardHits[0].row(), 0).data(Qt::DisplayRole).toString();
        QVERIFY2(
            wildcardCell.contains(QStringLiteral("xyz")),
            qPrintable(QStringLiteral("wildcard hit landed on a non-xyz row: %1").arg(wildcardCell))
        );

        // The same search from the find bar.
        tableView->selectionModel()->setCurrentIndex(
            filterModel->index(0, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows
        );
        emit mWindow->findChild<FindRecordWidget *>()->FindRecords(
            FindQuery{.text = QStringLiteral("*xyz*"), .mode = FindMode::Wildcard, .caseSensitive = true}, true
        );
        QCoreApplication::processEvents();
        selected = tableView->selectionModel()->currentIndex();
        QVERIFY2(selected.isValid(), "FindRecords with wildcards must advance to a match");
        QCOMPARE(filterModel->index(selected.row(), 0).data(Qt::DisplayRole).toString(), QStringLiteral("abc-xyz"));

        // Plain text finds every row that contains it.
        tableView->selectionModel()->setCurrentIndex(
            filterModel->index(2, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows
        );
        emit mWindow->findChild<FindRecordWidget *>()->FindRecords(
            FindQuery{.text = QStringLiteral("abc"), .caseSensitive = true}, true
        );
        QCoreApplication::processEvents();
        selected = tableView->selectionModel()->currentIndex();
        QVERIFY2(selected.isValid(), "contains find must advance to a match");
        QVERIFY2(
            filterModel->index(selected.row(), 0).data(Qt::DisplayRole).toString().startsWith(QStringLiteral("abc-")),
            "contains find must land on an `abc-...` row"
        );

        model->EndStreaming(false);
    }

    // Toggling regex must un-check wildcards (and vice versa). They
    // are mutually exclusive in `Matches`, so leaving both checked
    // would make the bar look like it's running two modes.
    void TestFindBarRegexAndWildcardsAreMutuallyExclusive()
    {
        auto *findRecord = mWindow->findChild<FindRecordWidget *>();
        QVERIFY2(findRecord != nullptr, "MainWindow must own a FindRecordWidget");
        auto *regex = findRecord->findChild<QAction *>(QStringLiteral("regexToggle"));
        auto *wildcards = findRecord->findChild<QAction *>(QStringLiteral("wildcardsToggle"));
        QVERIFY2(regex != nullptr && wildcards != nullptr, "Find bar must expose regex + wildcards toggles");

        regex->setChecked(true);
        QVERIFY2(regex->isChecked(), "regex toggle must accept setChecked(true)");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(!wildcards->isChecked(), "regex setChecked(true) must leave wildcards off");

        wildcards->setChecked(true);
        QVERIFY2(wildcards->isChecked(), "wildcards toggle must accept setChecked(true)");
        QVERIFY2(!regex->isChecked(), "enabling wildcards must auto-un-check regex");

        regex->setChecked(true);
        QVERIFY2(regex->isChecked(), "regex toggle must re-engage after wildcards turn off");
        QVERIFY2(!wildcards->isChecked(), "re-enabling regex must auto-un-check wildcards");
    }

    // Tab goes from the search field through the options to the arrows.
    void TestFindBarTabOrderIncludesTheOptions()
    {
        const auto *const bar = mWindow->findChild<FindRecordWidget *>();
        QVERIFY(bar != nullptr);
        const QWidget *widget = bar->findChild<QLineEdit *>(QStringLiteral("findEdit"));
        for (const auto *const name :
             {"caseToggleButton", "regexToggleButton", "wildcardsToggleButton", "findPrevious", "findNext"})
        {
            const auto *const next = bar->findChild<QToolButton *>(QLatin1String(name));
            QVERIFY2(next != nullptr, name);
            QVERIFY2((next->focusPolicy() & Qt::TabFocus) != 0, name);
            // The search field has a button of its own inside, which Tab skips.
            widget = widget->nextInFocusChain();
            while ((widget->focusPolicy() & Qt::TabFocus) == 0)
            {
                widget = widget->nextInFocusChain();
            }
            QCOMPARE(widget, next);
        }
    }

    // Regression: re-opening the find bar after a model reset used
    // to show the stale match count from the previous dataset.
    // `FindBar::revealed` is the trigger for a catch-up recount.
    void TestFindBarRevealedSignalTriggersCatchUpRecount()
    {
        auto *findBar = mWindow->findChild<FindBar *>();
        QVERIFY2(findBar != nullptr, "MainWindow must own a FindBar");
        auto *bar = findBar->Widget();
        QVERIFY2(bar != nullptr, "FindBar must host a FindRecordWidget");
        auto *edit = bar->findChild<QLineEdit *>(QStringLiteral("findEdit"));
        QVERIFY2(edit != nullptr, "FindRecordWidget must expose its line edit");

        // Drive the signal directly rather than going through Qt's
        // tab system (which needs a realised main window): the
        // wiring under test is "revealed -> BumpMatchCountDebounce".
        // With a non-empty needle, the debounce timer should arm and
        // eventually emit `MatchCountRequested`.
        edit->setText(QStringLiteral("anything"));
        QSignalSpy spy(bar, &FindRecordWidget::MatchCountRequested);
        QVERIFY(spy.isValid());
        spy.clear();

        emit findBar->revealed();

        // Wait for the 120 ms debounce to fire. `wait()` doesn't
        // depend on the test driver's clock ticking.
        QVERIFY2(
            spy.count() > 0 || spy.wait(60000),
            "FindBar::revealed must trigger a debounced MatchCountRequested for a non-empty needle"
        );

        // Empty needle: the bar suppresses the request.
        edit->clear();
        spy.clear();
        emit findBar->revealed();
        // Absence: the debounce is 120 ms and nothing marks the end of a quiet period, so wait past it and check that
        // no request came.
        QVERIFY2(!spy.wait(300), "FindBar::revealed must NOT trigger MatchCountRequested for an empty needle");
    }

    // Regression: under continuous activity (live-tail, held key)
    // the trailing 120 ms debounce restarts on every bump and
    // never fires, stranding the indicator at the pre-activity
    // count. A max-age timer (capped at 750 ms) that survives
    // subsequent bumps guarantees an emit within that window.
    void TestFindBarDebounceMaxAgeForcesEmitUnderContinuousActivity()
    {
        auto *findRecord = mWindow->findChild<FindRecordWidget *>();
        QVERIFY2(findRecord != nullptr, "MainWindow must own a FindRecordWidget");
        auto *edit = findRecord->findChild<QLineEdit *>(QStringLiteral("findEdit"));
        QVERIFY2(edit != nullptr, "FindRecordWidget must expose its line edit");

        edit->setText(QStringLiteral("anything"));
        QSignalSpy spy(findRecord, &FindRecordWidget::MatchCountRequested);
        QVERIFY(spy.isValid());
        // Drain the textChanged-triggered debounce.
        QVERIFY2(spy.count() > 0 || spy.wait(60000), "initial textChanged must emit");
        spy.clear();

        // Bump every 50 ms (under the 120 ms trailing window) for
        // 1 s. Without the max-age cap the trailing timer never
        // fires; with it, an emit arrives within ~750 ms.
        QElapsedTimer wallClock;
        wallClock.start();
        constexpr int BUMP_INTERVAL_MS = 50;
        constexpr int TOTAL_BUMP_DURATION_MS = 1000;
        constexpr int MAX_AGE_TOLERANCE_MS = 1000; // a bit above the 750 ms cap
        bool emittedDuringHammer = false;
        // A stalled machine delays the emit's delivery, not the cap.
        qint64 oversleptMs = 0;
        while (wallClock.elapsed() - oversleptMs < TOTAL_BUMP_DURATION_MS)
        {
            findRecord->BumpMatchCountDebounce();
            const qint64 beforeWait = wallClock.elapsed();
            // Models continuous activity: a bump every 50 ms, faster than the trailing debounce, which is the
            // input the max-age cap exists for. The pace is the input and not a wait for an event.
            QTest::qWait(BUMP_INTERVAL_MS);
            oversleptMs += std::max<qint64>(0, wallClock.elapsed() - beforeWait - BUMP_INTERVAL_MS);
            if (spy.count() > 0)
            {
                emittedDuringHammer = true;
                break;
            }
        }
        QVERIFY2(
            emittedDuringHammer,
            qPrintable(QStringLiteral(
                           "max-age cap must fire MatchCountRequested under continuous bumps; got %1 emits in %2 ms"
            )
                           .arg(spy.count())
                           .arg(wallClock.elapsed()))
        );
        QVERIFY2(
            wallClock.elapsed() - oversleptMs <= MAX_AGE_TOLERANCE_MS,
            qPrintable(QStringLiteral("first emit took longer than the max-age cap: %1 ms").arg(wallClock.elapsed()))
        );
    }

    // Regression: `UpdateFindMatchCount` used to run the full
    // proxy scan even when the find bar was hidden (a debounce
    // armed while the bar was visible can still fire after the
    // user dismisses it). The slot now bails on hidden, matching
    // the gates on `OnFindMatchesOutdated` and `FindRecords`.
    void TestUpdateFindMatchCountSkipsWorkWhenBarHidden()
    {
        auto *findRecord = mWindow->findChild<FindRecordWidget *>();
        QVERIFY2(findRecord != nullptr, "MainWindow must own a FindRecordWidget");
        auto *findBar = mWindow->findChild<FindBar *>();
        QVERIFY2(findBar != nullptr, "MainWindow must own a FindBar");
        auto *label = findRecord->findChild<QLabel *>(QStringLiteral("findMatchCount"));
        QVERIFY2(label != nullptr, "FindRecordWidget must expose its match-count label");

        findBar->hide();
        QVERIFY(!findBar->isVisible());

        // Sentinel so any write (clear or "N matches") is detectable.
        label->setText(QStringLiteral("sentinel-do-not-touch"));

        // The visibility gate must short-circuit before any write.
        emit mWindow->findChild<FindRecordWidget *>()->MatchCountRequested(
            FindQuery{.text = QStringLiteral("info"), .caseSensitive = true}
        );
        QCOMPARE(label->text(), QStringLiteral("sentinel-do-not-touch"));

        // Empty needle must also short-circuit -- pre-fix it would
        // have cleared the sentinel even though nothing was on
        // screen to clear.
        emit mWindow->findChild<FindRecordWidget *>()->MatchCountRequested(FindQuery{});
        QCOMPARE(label->text(), QStringLiteral("sentinel-do-not-touch"));
    }

    // Regression: `SetMatchInfo(overflowed=true)` used to only
    // append "+" to the visible total, which was ambiguous
    // between "the total is a lower bound (scan bailed)" and
    // "the total is exact but cursor-position lookup is capped".
    // The label now installs a tooltip that spells both effects
    // out; `overflowed=false` must clear the tooltip so a
    // narrower search doesn't inherit a stale hover from the
    // previous broad one. Pins both edges.
    void TestSetMatchInfoOverflowedInstallsTooltip()
    {
        auto *findRecord = mWindow->findChild<FindRecordWidget *>();
        QVERIFY2(findRecord != nullptr, "MainWindow must own a FindRecordWidget");
        auto *label = findRecord->findChild<QLabel *>(QStringLiteral("findMatchCount"));
        QVERIFY2(label != nullptr, "FindRecordWidget must expose its match-count label");

        // Baseline: no matches, tooltip clear.
        findRecord->SetMatchInfo(0, 0);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(label->toolTip().isEmpty(), "empty result must clear the tooltip");

        // Exact count (not overflowed): visible text has no "+"
        // and no tooltip.
        findRecord->SetMatchInfo(3, 42, /*overflowed=*/false);
        QVERIFY2(!label->text().contains(QChar('+')), "non-overflowed total must not carry a '+' suffix");
        QVERIFY2(label->toolTip().isEmpty(), "non-overflowed match info must not install a tooltip");

        // Overflowed: visible text keeps "+" (lower-bound cue),
        // AND the tooltip explains what the "+" means and calls
        // out the cursor-position degradation. Keyword probes
        // rather than exact-text matches so translation drift or
        // wording tweaks don't tank the test.
        findRecord->SetMatchInfo(0, 25000, /*overflowed=*/true);
        QVERIFY2(label->text().contains(QChar('+')), "overflowed total must retain the '+' lower-bound cue");
        const QString tooltip = label->toolTip();
        QVERIFY2(!tooltip.isEmpty(), "overflowed match info must install an explanatory tooltip");
        QVERIFY2(
            tooltip.contains(QStringLiteral("lower bound"), Qt::CaseInsensitive) ||
                tooltip.contains(QStringLiteral("bails"), Qt::CaseInsensitive),
            qPrintable(QStringLiteral(
                           "tooltip should mention the scan's early-exit / lower-bound "
                           "nature so the user can interpret the '+' correctly: %1"
            )
                           .arg(tooltip))
        );
        QVERIFY2(
            tooltip.contains(QStringLiteral("current"), Qt::CaseInsensitive) ||
                tooltip.contains(QStringLiteral("cursor"), Qt::CaseInsensitive) ||
                tooltip.contains(QStringLiteral("index"), Qt::CaseInsensitive),
            qPrintable(
                QStringLiteral("tooltip should also mention the cursor / current-match degradation: %1").arg(tooltip)
            )
        );

        // Narrowing the search (overflow gone) must not leave the
        // previous tooltip stranded on the label.
        findRecord->SetMatchInfo(1, 5, /*overflowed=*/false);
        QVERIFY2(label->toolTip().isEmpty(), "narrower search must clear the stale overflow tooltip");
    }

    // Regression: the chevron pixmap was minted at logical size
    // regardless of DPR, leaving the arrows softer than the
    // surrounding `.*` / `*?` glyphs on a 200%-scaled monitor.
    // Backing pixmap must scale with `devicePixelRatioF()`.
    void TestFindBarArrowIconsScaleWithDevicePixelRatio()
    {
        auto *findRecord = mWindow->findChild<FindRecordWidget *>();
        QVERIFY2(findRecord != nullptr, "MainWindow must own a FindRecordWidget");
        auto *prevButton = findRecord->findChild<QToolButton *>(QStringLiteral("findPrevious"));
        QVERIFY2(prevButton != nullptr, "FindRecordWidget must expose its previous button");

        const QIcon icon = prevButton->icon();
        QVERIFY2(!icon.isNull(), "previous-button icon must be set");
        const QList<QSize> sizes = icon.availableSizes();
        QVERIFY2(!sizes.isEmpty(), "icon must report at least one size");

        // The pixmap returned by `pixmap(size)` is scaled to the
        // logical size; we want the *backing* pixel count. Pull the
        // largest available size and check `devicePixelRatio()`
        // matches the host widget's DPR.
        const QPixmap pix = icon.pixmap(sizes.front());
        QVERIFY2(!pix.isNull(), "pixmap mint must succeed");
        const qreal hostDpr = findRecord->devicePixelRatioF();
        if (hostDpr > 1.0)
        {
            QVERIFY2(
                pix.devicePixelRatio() >= hostDpr - 0.05,
                qPrintable(QStringLiteral("expected DPR %1, got %2 -- HiDPI mint regressed")
                               .arg(hostDpr)
                               .arg(pix.devicePixelRatio()))
            );
            // Backing pixel size scales with DPR: an N-wide logical
            // icon at 2x DPR has a 2N-wide backing pixmap.
            const int expectedBackingPx = static_cast<int>(std::lround(sizes.front().width() * hostDpr));
            QVERIFY2(
                pix.size().width() >= expectedBackingPx - 1 && pix.size().width() <= expectedBackingPx + 1,
                qPrintable(QStringLiteral("backing pixmap width %1 should be ~ logical %2 * DPR %3")
                               .arg(pix.size().width())
                               .arg(sizes.front().width())
                               .arg(hostDpr))
            );
        }
        else
        {
            // 1x display: just confirm the pixmap is realised.
            QVERIFY(pix.devicePixelRatio() >= 1.0 - 0.05);
        }
    }

    // Regression: the find-bar arrow icons used `SP_ArrowUp` /
    // `SP_ArrowDown`, whose baked-black pixmaps disappeared on dark
    // themes. The icons must follow `QPalette::WindowText`.
    void TestFindBarArrowIconsFollowPalette()
    {
        auto *findRecord = mWindow->findChild<FindRecordWidget *>();
        QVERIFY2(findRecord != nullptr, "MainWindow must own a FindRecordWidget");
        auto *prevButton = findRecord->findChild<QToolButton *>(QStringLiteral("findPrevious"));
        auto *nextButton = findRecord->findChild<QToolButton *>(QStringLiteral("findNext"));
        QVERIFY2(prevButton != nullptr, "FindRecordWidget must expose its previous button");
        QVERIFY2(nextButton != nullptr, "FindRecordWidget must expose its next button");

        // Count opaque pixels in @p icon matching @p expected (with
        // a small per-channel tolerance for anti-alias drift). A
        // baked-black glyph never matches a non-black @p expected.
        auto opaquePixelCount = [](const QIcon &icon, QRgb expected) -> int {
            const QList<QSize> sizes = icon.availableSizes();
            const QSize size = sizes.isEmpty() ? QSize{16, 16} : sizes.front();
            const QImage img = icon.pixmap(size).toImage().convertToFormat(QImage::Format_ARGB32);
            int matching = 0;
            for (int y = 0; y < img.height(); ++y)
            {
                for (int x = 0; x < img.width(); ++x)
                {
                    const QRgb px = img.pixel(x, y);
                    if (qAlpha(px) < 128)
                    {
                        continue;
                    }
                    // Tolerate AA drift -- a pure-red apex blends to
                    // half-transparent maroon at the slope's edge.
                    constexpr int CHANNEL_TOLERANCE = 32;
                    if (std::abs(qRed(px) - qRed(expected)) <= CHANNEL_TOLERANCE &&
                        std::abs(qGreen(px) - qGreen(expected)) <= CHANNEL_TOLERANCE &&
                        std::abs(qBlue(px) - qBlue(expected)) <= CHANNEL_TOLERANCE)
                    {
                        ++matching;
                    }
                }
            }
            return matching;
        };

        // Vivid red palette: the rendered pixmap must contain red.
        // The old baked-black icons would be black regardless of
        // `WindowText`.
        QPalette redPalette = findRecord->palette();
        redPalette.setColor(QPalette::Active, QPalette::WindowText, QColor(255, 0, 0));
        redPalette.setColor(QPalette::Inactive, QPalette::WindowText, QColor(255, 0, 0));
        findRecord->setPalette(redPalette);
        // `setPalette` posts `PaletteChange`; pump the event loop
        // so `changeEvent` rebuilds the icons before we sample.
        QCoreApplication::sendPostedEvents(findRecord, QEvent::PaletteChange);
        const int prevRed = opaquePixelCount(prevButton->icon(), qRgb(255, 0, 0));
        const int nextRed = opaquePixelCount(nextButton->icon(), qRgb(255, 0, 0));
        QVERIFY2(prevRed > 0, "previous-button icon must paint in the palette's WindowText colour");
        QVERIFY2(nextRed > 0, "next-button icon must paint in the palette's WindowText colour");

        // Flip to vivid blue: the rendered pixmap must change too.
        // The real regression is that the first Light -> Dark
        // toggle must actually re-paint the arrows.
        QPalette bluePalette = findRecord->palette();
        bluePalette.setColor(QPalette::Active, QPalette::WindowText, QColor(0, 0, 255));
        bluePalette.setColor(QPalette::Inactive, QPalette::WindowText, QColor(0, 0, 255));
        findRecord->setPalette(bluePalette);
        QCoreApplication::sendPostedEvents(findRecord, QEvent::PaletteChange);
        const int prevBlue = opaquePixelCount(prevButton->icon(), qRgb(0, 0, 255));
        const int nextBlue = opaquePixelCount(nextButton->icon(), qRgb(0, 0, 255));
        QVERIFY2(prevBlue > 0, "previous-button icon must repaint after a palette change");
        QVERIFY2(nextBlue > 0, "next-button icon must repaint after a palette change");
    }

    // Regression: every `dataChanged` invalidation used to call
    // `mMatchCountTimer->start()`, which restarted the trailing
    // timer. Under streaming the trailing timer never fired and
    // only the max-age cap (750 ms) ever delivered. Fix: when both
    // timers are already running, skip the start so the trailing
    // timer can run to its natural deadline.
    void TestBumpMatchCountDebounceCoalescesStreamingBursts()
    {
        auto *findRecord = mWindow->findChild<FindRecordWidget *>();
        QVERIFY2(findRecord != nullptr, "MainWindow must own a FindRecordWidget");
        auto *findEdit = findRecord->findChild<QLineEdit *>(QStringLiteral("findEdit"));
        QVERIFY2(findEdit != nullptr, "FindRecordWidget must expose its QLineEdit");
        // Both timers carry `objectName` so the test can probe them
        // without the fragile "walk all timers and guess" dance.
        auto *trailing = findRecord->findChild<QTimer *>(QStringLiteral("matchCountDebounceTimer"));
        auto *maxAge = findRecord->findChild<QTimer *>(QStringLiteral("matchCountMaxAgeTimer"));
        QVERIFY2(trailing != nullptr, "FindRecordWidget must name its trailing debounce timer");
        QVERIFY2(maxAge != nullptr, "FindRecordWidget must name its max-age debounce timer");

        findEdit->setText(QStringLiteral("needle"));
        // First bump arms both timers (the textChanged emit above
        // already armed them; bump is idempotent on that state).
        findRecord->BumpMatchCountDebounce();
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(trailing->isActive(), "first BumpMatchCountDebounce must arm the trailing timer");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(maxAge->isActive(), "first BumpMatchCountDebounce must arm the max-age timer");

        // Let the trailing timer tick down, then re-bump. Remaining
        // time must NOT bounce back up -- that would mean the
        // second bump reset the timer (the bug we're pinning). The wait
        // models time passing on the timer; nothing observable marks it.
        QTest::qWait(20);
        const int remainingBefore = trailing->remainingTime();
        if (remainingBefore < 0)
        {
            QSKIP("The wait outlasted the trailing window; nothing to compare");
        }
        findRecord->BumpMatchCountDebounce();
        const int remainingAfter = trailing->remainingTime();
        // 5 ms slack for scheduler jitter; the invariant is "did
        // not jump back near `interval()`".
        QVERIFY2(
            remainingAfter <= remainingBefore + 5,
            qPrintable(
                QStringLiteral("second bump must not reset the trailing timer (before=%1, after=%2, interval=%3)")
                    .arg(remainingBefore)
                    .arg(remainingAfter)
                    .arg(trailing->interval())
            )
        );
    }
};

QTEST_MAIN(FindRecordWidgetWindowTest)
#include "find_record_widget_window_test.moc"
