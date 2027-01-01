#include "apptest_support.hpp"
#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/record_details_controller.hpp"
#include "commands/row_actions.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/parse_error_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "row_rules.hpp"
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

#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/wait.hpp>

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

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

namespace
{

/** The first row of the list whose text holds the part, or an invalid index. */
QModelIndex RowContaining(const ParseErrorModel &errors, const QString &part)
{
    for (int row = 0; row < errors.rowCount(); ++row)
    {
        if (errors.index(row).data().toString().contains(part))
        {
            return errors.index(row);
        }
    }
    return {};
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class GotoNavigatorWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // `ParseGotoTimestampInput` + `TimeZoneContext::LocalToUtc`
    // compose correctly: naive parses get TZ-shifted, zoned ones
    // do NOT (double-shift regression pin). Shift bound is +/-14h
    // to stay TZ-agnostic across CI hosts.
    void TestParseAndLocalShiftHelpersComposeForNaiveInput()
    {
        const std::chrono::system_clock::time_point kNow =
            std::chrono::system_clock::time_point{std::chrono::microseconds{1'700'000'000'000'000LL}};

        const auto naiveParse = GotoNavigator::ParseGotoTimestampInput(QStringLiteral("2024-04-28T12:00:00"), {}, kNow);
        QVERIFY(naiveParse.has_value());
        QVERIFY(naiveParse->isNaive);

        const int64_t naiveMicros = naiveParse->micros;
        const int64_t shiftedMicros = mWindow->ActiveSession()->Model()->TimeZone().LocalToUtc(naiveMicros);

        // Shift is exactly the UTC offset at that instant. Bound it
        // to +/-14 h (max real-world offset today) so the assertion
        // catches an accidental "shift by seconds since epoch"
        // regression regardless of the host TZ.
        const int64_t deltaMicros = shiftedMicros - naiveMicros;
        constexpr int64_t MAX_TZ_OFFSET_MICROS = 14LL * 3600LL * 1'000'000LL;
        QVERIFY2(std::llabs(deltaMicros) <= MAX_TZ_OFFSET_MICROS, "TZ shift must be within +/-14 h");

        // Zoned input must NOT shift (double-shift regression pin).
        const std::vector<std::string> zonedFormats{"%FT%T%Ez"};
        const auto zonedParse =
            GotoNavigator::ParseGotoTimestampInput(QStringLiteral("2024-04-28T12:00:00+00:00"), zonedFormats, kNow);
        QVERIFY(zonedParse.has_value());
        QVERIFY(!zonedParse->isNaive);
    }

    // Parser: the column's own `parseFormats` are tried first
    // (ROADMAP acceptance bar). Naive formats (no `%z` / `%Ez` /
    // `%Z`) yield `isNaive == true` so the caller knows to
    // TZ-shift the value.
    void TestParseGotoTimestampInputHonoursColumnParseFormats()
    {
        const std::chrono::system_clock::time_point kNow =
            std::chrono::system_clock::time_point{std::chrono::microseconds{1'700'000'000'000'000LL}};

        // Slash-separated custom format that would fail the ISO
        // fallbacks. `%FT%T` = "%Y-%m-%dT%H:%M:%S" and `%F %T` =
        // "%Y-%m-%d %H:%M:%S".
        const std::vector<std::string> columnFormats{"%Y/%m/%d %H:%M:%S"};
        const auto parsed =
            GotoNavigator::ParseGotoTimestampInput(QStringLiteral("2024/04/28 12:34:56"), columnFormats, kNow);
        QVERIFY(parsed.has_value());
        QVERIFY(parsed->micros > 0);
        QVERIFY2(parsed->isNaive, "column format has no %z, result must be flagged naive");

        // ISO fallback works even with no column formats.
        const auto isoT = GotoNavigator::ParseGotoTimestampInput(QStringLiteral("2024-04-28T12:34:56"), {}, kNow);
        QVERIFY(isoT.has_value());
        QVERIFY(isoT->micros > 0);
        QVERIFY2(isoT->isNaive, "ISO fallback lacks %z, result must be flagged naive");

        const auto isoSpace = GotoNavigator::ParseGotoTimestampInput(QStringLiteral("2024-04-28 12:34:56"), {}, kNow);
        QVERIFY(isoSpace.has_value());
        QCOMPARE(isoT->micros, isoSpace->micros);

        // A format WITH `%Ez` marks the result as TZ-aware -- the
        // slot must not double-shift.
        const std::vector<std::string> zonedFormats{"%FT%T%Ez"};
        const auto zoned =
            GotoNavigator::ParseGotoTimestampInput(QStringLiteral("2024-04-28T12:34:56+02:00"), zonedFormats, kNow);
        QVERIFY(zoned.has_value());
        QVERIFY2(!zoned->isNaive, "format contains %Ez, result must NOT be flagged naive");
    }

    // Seam: bail-out branch when the log has no time column.
    void TestExecuteGotoTimestampSeamHintsWhenNoTimeColumn()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");
        // Synthetic rows carry only a `value` key -- no time col.
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 3, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 3);
        QVERIFY(!loglib::FirstTimeColumnIndex(model->Layout()).has_value());

        mWindow->statusBar()->clearMessage();
        mWindow->ActiveView()->Navigator().ExecuteGotoTimestamp(
            QStringLiteral("2024-04-28T10:00:02+00:00"), std::chrono::system_clock::now()
        );
        QCoreApplication::processEvents();

        const QString hint = mWindow->statusBar()->currentMessage();
        QVERIFY2(
            hint.contains(QStringLiteral("no timestamp column"), Qt::CaseInsensitive),
            qUtf8Printable(QStringLiteral("Expected 'no timestamp column' hint, got: '%1'").arg(hint))
        );

        model->EndStreaming(false);
    }

    // Goto Line happy path: drive the post-dialog body via the
    // test seam so both the 1-based-to-0-based flip and the
    // visibility probe run end-to-end. Line 12 -> source row 11.
    void TestMainWindowGotoLineJumpsToRequestedSourceRow()
    {
        auto *model = mWindow->ActiveSession()->Model();
        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(view != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 20, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 20);

        view->selectionModel()->clearSelection();
        view->setCurrentIndex(QModelIndex{});

        mWindow->ActiveView()->Navigator().ExecuteGotoLine(QStringLiteral("12"));
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 11);
        QCOMPARE(view->selectionModel()->selectedRows().count(), 1);
        QCOMPARE(view->selectionModel()->selectedRows().first().row(), 11);

        model->EndStreaming(false);
    }

    // Regression pin: the range check reads the live row count,
    // not a value captured before the modal. Driving the seam with
    // an oversize input simulates the shrink-during-modal case;
    // the hint must show the current range, not the stale one.
    void TestGotoLineOutOfRangeAfterShrinkSurfacesLiveRange()
    {
        auto *model = mWindow->ActiveSession()->Model();
        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(view != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 10, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 10);

        view->selectionModel()->clearSelection();
        view->setCurrentIndex(QModelIndex{});
        mWindow->statusBar()->clearMessage();

        // Line 999 is well past the current 10-row model. The seam
        // must reject with a specific "out of range (1 - 10)" hint,
        // NOT jump the view.
        mWindow->ActiveView()->Navigator().ExecuteGotoLine(QStringLiteral("999"));
        QCoreApplication::processEvents();

        const QString message = mWindow->statusBar()->currentMessage();
        QVERIFY2(
            message.contains(QStringLiteral("out of range"), Qt::CaseInsensitive),
            qUtf8Printable(QStringLiteral("Expected out-of-range hint, got: '%1'").arg(message))
        );
        // The bracketed range must reflect the *current* row count,
        // not the value captured before a hypothetical modal open.
        // If someone regresses to a stale captured value the range
        // would be wrong and this substring check would fail.
        QVERIFY2(
            message.contains(QStringLiteral("1 - 10")),
            qUtf8Printable(QStringLiteral("Expected live range '1 - 10' in hint, got: '%1'").arg(message))
        );
        // View selection unchanged (no accidental jump).
        QVERIFY(view->selectionModel()->selectedRows().isEmpty());

        model->EndStreaming(false);
    }

    // Activating a parse error that has a line selects the row of that line. A line after the last row is reported
    // in the status bar and the selection stays.
    void TestParseErrorActivationSelectsTheRowOfItsLine()
    {
        auto *model = mWindow->ActiveSession()->Model();
        auto *view = mWindow->findChild<LogTableView *>();
        auto *dock = mWindow->findChild<ParseErrorsDock *>();
        QVERIFY(model != nullptr && view != nullptr && dock != nullptr);
        ParseErrorModel *const errors = mWindow->ActiveSession()->ParseErrors();
        errors->Reset();

        QStringList lines;
        for (int i = 1; i <= 10; ++i)
        {
            lines.append(QStringLiteral(R"({"msg": "line-%1"})").arg(i));
        }
        const TempJsonFile fixture(lines);
        mWindow->Opener()->Open({fixture.Path()});
        QVERIFY(test_common::WaitUntil([&] {
            QCoreApplication::processEvents();
            return model->rowCount() == 10 && !model->IsStreamingActive();
        }));

        mWindow->ActiveSession()->ReportErrors(
            QStringLiteral("Test errors"),
            {
                loglib::ParseError{.firstLine = 5, .lastLine = 5, .message = "bad value"},
                loglib::ParseError{.firstLine = 99, .lastLine = 99, .message = "gone"},
            }
        );
        auto *list = dock->findChild<QListView *>(QStringLiteral("parseErrorsList"));
        QVERIFY(list != nullptr);
        const QModelIndex lineFive = RowContaining(*errors, QStringLiteral("bad value"));
        const QModelIndex lineGone = RowContaining(*errors, QStringLiteral("gone"));
        QVERIFY(lineFive.isValid() && lineGone.isValid());

        view->selectionModel()->clearSelection();
        emit list->activated(lineFive);
        QCoreApplication::processEvents();
        const QModelIndexList selected = view->selectionModel()->selectedRows();
        QCOMPARE(selected.size(), 1);
        QCOMPARE(selected.front().row(), 4);

        view->selectionModel()->clearSelection();
        mWindow->statusBar()->clearMessage();
        emit list->activated(lineGone);
        QCoreApplication::processEvents();
        QVERIFY(view->selectionModel()->selectedRows().isEmpty());
        QVERIFY(mWindow->statusBar()->currentMessage().contains(QStringLiteral("99")));
    }

    // Line numbers restart in every file. Activating an error of the second file of a session selects the row of that
    // file, not the row with the same line in the first file.
    void TestParseErrorActivationSelectsTheRowInItsOwnFile()
    {
        auto *model = mWindow->ActiveSession()->Model();
        auto *view = mWindow->findChild<LogTableView *>();
        auto *dock = mWindow->findChild<ParseErrorsDock *>();
        QVERIFY(model != nullptr && view != nullptr && dock != nullptr);
        ParseErrorModel *const errors = mWindow->ActiveSession()->ParseErrors();
        errors->Reset();

        const TempJsonFile first({
            QStringLiteral(R"({"msg": "a-1"})"),
            QStringLiteral(R"({"msg": "a-2"})"),
            QStringLiteral(R"({"msg": "a-3"})"),
        });
        const TempJsonFile second(
            {QStringLiteral(R"({"msg": "b-1"})"), QStringLiteral("not json"), QStringLiteral(R"({"msg": "b-3"})")}
        );
        mWindow->Opener()->Open({first.Path(), second.Path()});
        QVERIFY(test_common::WaitUntil([&] {
            QCoreApplication::processEvents();
            return model->rowCount() == 5 && !model->IsStreamingActive() && errors->ErrorCount() > 0;
        }));

        auto *list = dock->findChild<QListView *>(QStringLiteral("parseErrorsList"));
        QVERIFY(list != nullptr);
        const QModelIndex lineTwo = RowContaining(*errors, QStringLiteral("line 2"));
        QVERIFY(lineTwo.isValid());

        // Line 2 of the second file did not parse, so it has no row. The jump goes to the row after it, the second
        // file's line 3, which is the fifth row. The first file's line 2 must not be selected.
        view->selectionModel()->clearSelection();
        emit list->activated(lineTwo);
        QCoreApplication::processEvents();
        const QModelIndexList selected = view->selectionModel()->selectedRows();
        QCOMPARE(selected.size(), 1);
        QCOMPARE(selected.front().row(), 4);

        // No row of the second file is at or after line 9, even though the jump could have gone to another file.
        mWindow->ActiveSession()->ReportErrors(
            QStringLiteral("Second file"),
            {loglib::ParseError{.firstLine = 9, .lastLine = 9, .message = "past the end"}},
            second.Path()
        );
        const QModelIndex pastEnd = RowContaining(*errors, QStringLiteral("past the end"));
        QVERIFY(pastEnd.isValid());
        view->selectionModel()->clearSelection();
        mWindow->statusBar()->clearMessage();
        emit list->activated(pastEnd);
        QCoreApplication::processEvents();
        QVERIFY(view->selectionModel()->selectedRows().isEmpty());
        QVERIFY(mWindow->statusBar()->currentMessage().contains(QStringLiteral("No row at or after line 9")));
    }

    // Regression pin: a filter-hidden target must surface the
    // caller-specific "Line %1 is currently filtered out." hint
    // instead of `SelectSourceRow`'s generic fallback.
    void TestGotoLineFilteredOutRowSurfacesSpecificHint()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        auto *proxy = mWindow->ActiveSession()->FilterProxy();
        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(model != nullptr);
        QVERIFY(proxy != nullptr);
        QVERIFY(view != nullptr);
        QCOMPARE(model->rowCount(), 3);

        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist");

        // Keep only "third" (source row 2). Lines 1 and 2 become
        // filter-hidden targets; line 3 stays reachable.
        loglib::TextRowPredicate keepThird(static_cast<std::size_t>(msgCol), [](std::string_view value) {
            return value == std::string_view{"third"};
        });
        std::vector<loglib::RowPredicate> rules;
        rules.emplace_back(std::move(keepThird));
        SetFilterRules(*proxy, std::move(rules));
        QCoreApplication::processEvents();
        QCOMPARE(proxy->rowCount(), 1);

        // Line 1 is filter-hidden -> specific hint, no jump.
        view->selectionModel()->clearSelection();
        view->setCurrentIndex(QModelIndex{});
        mWindow->statusBar()->clearMessage();
        mWindow->ActiveView()->Navigator().ExecuteGotoLine(QStringLiteral("1"));
        QCoreApplication::processEvents();

        const QString hiddenMessage = mWindow->statusBar()->currentMessage();
        QVERIFY2(
            hiddenMessage.contains(QStringLiteral("filtered out"), Qt::CaseInsensitive),
            qUtf8Printable(QStringLiteral("Expected 'filtered out' hint, got: '%1'").arg(hiddenMessage))
        );
        QVERIFY2(
            hiddenMessage.contains(QStringLiteral("Line 1")),
            qUtf8Printable(QStringLiteral("Expected 'Line 1' in hint, got: '%1'").arg(hiddenMessage))
        );
        QVERIFY(view->selectionModel()->selectedRows().isEmpty());

        // Line 3 is visible -> jump succeeds and the "filtered out"
        // hint is NOT re-printed. Under the single-row visible
        // filter, source row 2 maps to proxy row 0.
        mWindow->statusBar()->clearMessage();
        mWindow->ActiveView()->Navigator().ExecuteGotoLine(QStringLiteral("3"));
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 0);
        QCOMPARE(view->selectionModel()->selectedRows().count(), 1);

        // Restore the pristine "no filter" state so downstream tests
        // see the fixture unchanged.
        SetFilterRules(*proxy, {});
        QCoreApplication::processEvents();
    }

    // Empty-model early bail: the seam surfaces "No log loaded."
    // and does nothing else.
    void TestGotoLineNoLogLoadedSurfacesHint()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);
        QCOMPARE(model->rowCount(), 0);

        mWindow->statusBar()->clearMessage();
        mWindow->ActiveView()->Navigator().ExecuteGotoLine(QStringLiteral("1"));
        QCoreApplication::processEvents();

        const QString message = mWindow->statusBar()->currentMessage();
        QVERIFY2(
            message.contains(QStringLiteral("No log loaded"), Qt::CaseInsensitive),
            qUtf8Printable(QStringLiteral("Expected 'No log loaded' hint, got: '%1'").arg(message))
        );
    }

    // Parser: relative `-Nh` / `-Nm` shortcuts (case-insensitive,
    // whitespace-tolerant) resolve against the pinned @p now.
    // `isNaive == false` since @p now is already UTC.
    void TestParseGotoTimestampInputAcceptsRelativeShortcuts()
    {
        const std::chrono::system_clock::time_point kNow =
            std::chrono::system_clock::time_point{std::chrono::microseconds{1'700'000'000'000'000LL}};
        const int64_t kNowMicros = 1'700'000'000'000'000LL;

        const std::vector<std::string> noFormats;

        const auto oneHourAgo = GotoNavigator::ParseGotoTimestampInput(QStringLiteral("-1h"), noFormats, kNow);
        QVERIFY(oneHourAgo.has_value());
        QCOMPARE(oneHourAgo->micros, kNowMicros - (3600LL * 1'000'000LL));
        QVERIFY(!oneHourAgo->isNaive);

        const auto thirtyMinAgo = GotoNavigator::ParseGotoTimestampInput(QStringLiteral("-30m"), noFormats, kNow);
        QVERIFY(thirtyMinAgo.has_value());
        QCOMPARE(thirtyMinAgo->micros, kNowMicros - (30LL * 60LL * 1'000'000LL));
        QVERIFY(!thirtyMinAgo->isNaive);

        // Case-insensitive, tolerant of internal whitespace.
        const auto capitalH = GotoNavigator::ParseGotoTimestampInput(QStringLiteral("- 2 H"), noFormats, kNow);
        QVERIFY(capitalH.has_value());
        QCOMPARE(capitalH->micros, kNowMicros - (2LL * 3600LL * 1'000'000LL));

        // `+N` and bare `N` also mean "N units ago" (parity with
        // lnav / less; "future" is meaningless in a log viewer).
        const auto plusOneHour = GotoNavigator::ParseGotoTimestampInput(QStringLiteral("+1h"), noFormats, kNow);
        QVERIFY(plusOneHour.has_value());
        QCOMPARE(plusOneHour->micros, kNowMicros - (3600LL * 1'000'000LL));

        const auto bareOneHour = GotoNavigator::ParseGotoTimestampInput(QStringLiteral("1h"), noFormats, kNow);
        QVERIFY(bareOneHour.has_value());
        QCOMPARE(bareOneHour->micros, kNowMicros - (3600LL * 1'000'000LL));
    }

    // Parser: relative shortcuts must reject over-`int64_t`
    // micros rather than wrap (a wrap would jump the user
    // forward). Both units are covered since the cap arithmetic
    // uses a per-unit `microsPerUnit`.
    void TestParseGotoTimestampInputRejectsOverflowingRelativeShortcut()
    {
        const std::chrono::system_clock::time_point kNow = std::chrono::system_clock::now();
        const std::vector<std::string> noFormats;

        // 10^19 hours -- above both the int64 hour cap and 2^63.
        QVERIFY(!GotoNavigator::ParseGotoTimestampInput(QStringLiteral("-10000000000000000000h"), noFormats, kNow)
                     .has_value());

        // Hour boundary: cap itself parses, cap+1 rejects.
        const auto hourCap = static_cast<qulonglong>(std::numeric_limits<int64_t>::max() / (3600LL * 1'000'000LL));
        const auto overHourCap =
            GotoNavigator::ParseGotoTimestampInput(QString::number(hourCap + 1) + QStringLiteral("h"), noFormats, kNow);
        QVERIFY(!overHourCap.has_value());

        const auto atHourCap =
            GotoNavigator::ParseGotoTimestampInput(QString::number(hourCap) + QStringLiteral("h"), noFormats, kNow);
        QVERIFY(atHourCap.has_value());

        // Minute boundary: distinct code path (different
        // `microsPerUnit`), so a branch-swap regression would
        // pass the hour test above and fail here.
        const auto minuteCap = static_cast<qulonglong>(std::numeric_limits<int64_t>::max() / (60LL * 1'000'000LL));
        const auto overMinuteCap = GotoNavigator::ParseGotoTimestampInput(
            QString::number(minuteCap + 1) + QStringLiteral("m"), noFormats, kNow
        );
        QVERIFY(!overMinuteCap.has_value());

        const auto atMinuteCap =
            GotoNavigator::ParseGotoTimestampInput(QString::number(minuteCap) + QStringLiteral("m"), noFormats, kNow);
        QVERIFY(atMinuteCap.has_value());
    }

    // Parser: empty and garbage strings return nullopt.
    void TestParseGotoTimestampInputRejectsGarbage()
    {
        const std::chrono::system_clock::time_point kNow = std::chrono::system_clock::now();

        QVERIFY(!GotoNavigator::ParseGotoTimestampInput(QString{}, {}, kNow).has_value());
        QVERIFY(!GotoNavigator::ParseGotoTimestampInput(QStringLiteral("   "), {}, kNow).has_value());
        QVERIFY(!GotoNavigator::ParseGotoTimestampInput(QStringLiteral("not a timestamp"), {}, kNow).has_value());
        // Mixed sign / letters in the relative shortcut still fail.
        QVERIFY(!GotoNavigator::ParseGotoTimestampInput(QStringLiteral("-1x"), {}, kNow).has_value());
        QVERIFY(!GotoNavigator::ParseGotoTimestampInput(QStringLiteral("--1h"), {}, kNow).has_value());
    }

    // Goto Timestamp binary search: no user sort active. The
    // fixture streams three timestamps 1 s apart; the query
    // targets the middle row exactly.
    void TestFindRowAtOrAfterBinarySearchesWhenUnsorted()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *proxy = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(proxy != nullptr);
        QCOMPARE(proxy->SortColumn(), -1);

        // Middle row's exact timestamp: 2024-04-28T10:00:02+00:00.
        // Feed epoch micros directly so the test is timezone-agnostic.
        const auto *table = &mWindow->ActiveSession()->Model()->Table();
        const auto midMicros = loglib::AsEpochMicroseconds(table->ValueAt(1, static_cast<std::size_t>(timeCol)));
        QVERIFY(midMicros.has_value());

        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *midMicros), 1);

        // A tick earlier still lands on the middle row.
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *midMicros - 1), 1);

        // Way past the last timestamp: no row qualifies.
        const auto lastMicros = loglib::AsEpochMicroseconds(table->ValueAt(2, static_cast<std::size_t>(timeCol)));
        QVERIFY(lastMicros.has_value());
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *lastMicros + 1), -1);
    }

    // Regression pin: a mid-file *missing* timestamp must not
    // break the fast-path binary search. Middle row omits the
    // `timestamp` key entirely. Covers every boundary: before /
    // at-first, between valid rows (skip the missing one), at /
    // past last.
    void TestFindRowAtOrAfterHandlesInterleavedMissingTimestamps()
    {
        auto *model = mWindow->ActiveSession()->Model();
        Q_ASSERT(model != nullptr);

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
        loglib::ParseFile(
            *fileSourcePtr, loglib::FormatSpec{.format = loglib::LogFormat::Json}, *model->Sink(), options
        );
        if (finishedSpy.count() == 0)
        {
            finishedSpy.wait(60000);
        }
        QCoreApplication::processEvents();

        const int timeCol = ColumnByHeader(*model, QStringLiteral("timestamp"));
        QVERIFY2(timeCol >= 0, "timestamp column must exist");
        QCOMPARE(model->rowCount(), 3);

        const auto *table = &model->Table();
        const auto firstMicros = loglib::AsEpochMicroseconds(table->ValueAt(0, static_cast<std::size_t>(timeCol)));
        const auto lastMicros = loglib::AsEpochMicroseconds(table->ValueAt(2, static_cast<std::size_t>(timeCol)));
        QVERIFY(firstMicros.has_value());
        QVERIFY(lastMicros.has_value());

        // Before the earliest timestamp -> row 0 (row 1 is missing
        // and must be skipped over, not treated as a match).
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *firstMicros - 1'000'000), 0);
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *firstMicros), 0);

        // Between the two valid timestamps -> row 2 (row 1 is
        // missing; must NOT be returned).
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *firstMicros + 1), 2);

        // Exactly-last / past-last.
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *lastMicros), 2);
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *lastMicros + 1), -1);
    }

    // Regression pin: with a filter that hides source rows 0 and 1
    // (keeps only row 2), the fast path must jump forward to the
    // visible row rather than returning the hidden one.
    void TestFindRowAtOrAfterSkipsFilterHiddenRowsInFastPath()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        auto *proxy = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(model != nullptr);
        QVERIFY(proxy != nullptr);
        QCOMPARE(model->rowCount(), 3);

        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist");

        // Keep only the row whose `msg` equals "third" (source
        // row 2). `TextRowPredicate` is the same variant
        // arm the Filters dock uses.
        loglib::TextRowPredicate keepThird(static_cast<std::size_t>(msgCol), [](std::string_view value) {
            return value == std::string_view{"third"};
        });

        std::vector<loglib::RowPredicate> rules;
        rules.emplace_back(std::move(keepThird));
        SetFilterRules(*proxy, std::move(rules));
        QCoreApplication::processEvents();
        QCOMPARE(proxy->rowCount(), 1);
        QCOMPARE(proxy->SortColumn(), -1);

        // Target before every row's ts: without the visibility
        // step this would return row 0 (filtered out); with it,
        // it must jump forward to visible row 2 ("third").
        const auto *table = &model->Table();
        const auto firstMicros = loglib::AsEpochMicroseconds(table->ValueAt(0, static_cast<std::size_t>(timeCol)));
        QVERIFY(firstMicros.has_value());
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *firstMicros - 1'000'000), 2);
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *firstMicros), 2);

        // Target past the only visible row's ts: no live row
        // qualifies -- must be -1, not a hidden row further down.
        const auto lastMicros = loglib::AsEpochMicroseconds(table->ValueAt(2, static_cast<std::size_t>(timeCol)));
        QVERIFY(lastMicros.has_value());
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *lastMicros + 1), -1);

        // Restore the pristine "no filter" state so downstream
        // tests in this suite see the fixture unchanged.
        SetFilterRules(*proxy, {});
        QCoreApplication::processEvents();
    }

    // User-sort path: descending `msg` sort forces a real
    // permutation. The scan walks proxy rows in display order,
    // so the "first" qualifying row is the last-in-file
    // ("third", source row 2).
    void TestFindRowAtOrAfterLinearScansWhenUserSortActive()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        const int msgCol = ColumnByHeader(*mWindow->ActiveSession()->Model(), QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(view != nullptr);
        view->sortByColumn(msgCol, Qt::DescendingOrder);
        QCoreApplication::processEvents();

        auto *proxy = mWindow->ActiveSession()->FilterProxy();
        QVERIFY(proxy != nullptr);
        QCOMPARE(proxy->SortColumn(), msgCol);

        // Earliest possible target (INT64_MIN) still picks the
        // *first* row in display order, which under `msg DESC` is
        // source row 2 ("third").
        const int found =
            FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, std::numeric_limits<int64_t>::min());
        QCOMPARE(found, 2);
    }

    // Seam: post-`exec` body dispatches naive-vs-zoned, updates
    // the sticky-input mirror BEFORE the parse (so a garbage
    // input the user wants to correct survives), and lands on
    // the qualifying source row.
    void TestExecuteGotoTimestampSeamJumpsAndRemembersInput()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(model != nullptr);
        QVERIFY(view != nullptr);
        QCOMPARE(model->rowCount(), 3);

        const std::chrono::system_clock::time_point kNow =
            std::chrono::system_clock::time_point{std::chrono::microseconds{1'700'000'000'000'000LL}};

        view->selectionModel()->clearSelection();
        view->setCurrentIndex(QModelIndex{});
        mWindow->statusBar()->clearMessage();

        // Zoned ISO input matching the fixture's middle row. The
        // zoned parse skips the naive -> UTC shift (double-shift
        // regression pin) so the row lands regardless of host TZ.
        mWindow->ActiveView()->Navigator().ExecuteGotoTimestamp(QStringLiteral("2024-04-28T10:00:02+00:00"), kNow);
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 1);

        // Sticky mirror keeps the raw string, not a canonicalised
        // form.
        QCOMPARE(
            mWindow->ActiveView()->Navigator().LastGotoTimestampInput(), QStringLiteral("2024-04-28T10:00:02+00:00")
        );

        // Garbage input: parse fails, sticky mirror still updates
        // so the user can correct without retyping the whole
        // string.
        mWindow->ActiveView()->Navigator().ExecuteGotoTimestamp(QStringLiteral("not a timestamp"), kNow);
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveView()->Navigator().LastGotoTimestampInput(), QStringLiteral("not a timestamp"));
        const QString hint = mWindow->statusBar()->currentMessage();
        QVERIFY2(
            hint.contains(QStringLiteral("Could not parse"), Qt::CaseInsensitive),
            qUtf8Printable(QStringLiteral("Expected parse-error hint, got: '%1'").arg(hint))
        );
    }

    // Seam: an out-of-range target surfaces the "no visible row
    // at or after that time" hint without moving the selection.
    void TestExecuteGotoTimestampSeamHintsWhenNoRowQualifies()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(view != nullptr);

        const std::chrono::system_clock::time_point kNow =
            std::chrono::system_clock::time_point{std::chrono::microseconds{1'700'000'000'000'000LL}};

        view->selectionModel()->clearSelection();
        view->setCurrentIndex(QModelIndex{});
        mWindow->statusBar()->clearMessage();

        // 2099 is well past the fixture's 2024 rows.
        mWindow->ActiveView()->Navigator().ExecuteGotoTimestamp(QStringLiteral("2099-01-01T00:00:00+00:00"), kNow);
        QCoreApplication::processEvents();

        const QString hint = mWindow->statusBar()->currentMessage();
        QVERIFY2(
            hint.contains(QStringLiteral("No visible row"), Qt::CaseInsensitive),
            qUtf8Printable(QStringLiteral("Expected 'No visible row' hint, got: '%1'").arg(hint))
        );
        QVERIFY(view->selectionModel()->selectedRows().isEmpty());
    }

    // `NewSession()` wipes the sticky Goto Timestamp mirror so
    // a stale reference doesn't pre-populate the next dialog.
    void TestGotoTimestampStickyInputClearsOnNewSession()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");

        const std::chrono::system_clock::time_point kNow =
            std::chrono::system_clock::time_point{std::chrono::microseconds{1'700'000'000'000'000LL}};

        mWindow->ActiveView()->Navigator().ExecuteGotoTimestamp(QStringLiteral("2024-04-28T10:00:02+00:00"), kNow);
        QCoreApplication::processEvents();
        QCOMPARE(
            mWindow->ActiveView()->Navigator().LastGotoTimestampInput(), QStringLiteral("2024-04-28T10:00:02+00:00")
        );

        // Trigger via the wired action so the private slot is
        // reached the same way `Ctrl+N` reaches it in the app.
        auto *action = mWindow->findChild<QAction *>(QStringLiteral("actionNewSession"));
        QVERIFY2(action != nullptr, "actionNewSession must be reachable via objectName");
        action->trigger();
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveView()->Navigator().LastGotoTimestampInput(), QString{});
    }

    // Seam: relative shortcut resolves against the pinned @p now
    // (not `system_clock::now()`) and lands on the qualifying
    // row. `-1h` from `midMicros + 1h` lands on the middle row.
    void TestExecuteGotoTimestampSeamResolvesRelativeShortcutAgainstPinnedNow()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(model != nullptr);
        QVERIFY(view != nullptr);

        // Middle row's stored ts is the "target" the shortcut
        // will resolve to when `now` sits exactly one hour later.
        const auto *table = &model->Table();
        const auto midMicros = loglib::AsEpochMicroseconds(table->ValueAt(1, static_cast<std::size_t>(timeCol)));
        QVERIFY(midMicros.has_value());
        const std::chrono::system_clock::time_point pinnedNow{
            std::chrono::microseconds{*midMicros + (3600LL * 1'000'000LL)}
        };

        view->selectionModel()->clearSelection();
        view->setCurrentIndex(QModelIndex{});

        mWindow->ActiveView()->Navigator().ExecuteGotoTimestamp(QStringLiteral("-1h"), pinnedNow);
        QCoreApplication::processEvents();

        // `-1h` from `midMicros + 1h` == `midMicros` -> row 1.
        QCOMPARE(view->currentIndex().row(), 1);
    }

    // Timestamps out of order: a binary search would be wrong here.
    // The jump picks the earliest timestamp at or after the target,
    // wherever its row is.
    void TestFindRowAtOrAfterUsesProxyIterationWhenNonMonotonic()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests({2, 1, 3});
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        const LogSession &session = *mWindow->ActiveSession();
        QVERIFY(!session.Model()->TimestampsAreMonotonic());

        const auto timestampOf = [&session, timeCol](std::size_t row) {
            const loglib::LogTable &table = session.Model()->Table();
            return loglib::AsEpochMicroseconds(table.ValueAt(row, static_cast<std::size_t>(timeCol))).value_or(0);
        };
        QVERIFY(timestampOf(0) > timestampOf(1));
        QCOMPARE(FindRowAtOrAfter(*session.FilterProxy(), timeCol, timestampOf(0)), 0);
        QCOMPARE(FindRowAtOrAfter(*session.FilterProxy(), timeCol, timestampOf(0) - 1), 0);
        QCOMPARE(FindRowAtOrAfter(*session.FilterProxy(), timeCol, timestampOf(1)), 1);
        // Past the last row -> -1.
        QCOMPARE(FindRowAtOrAfter(*session.FilterProxy(), timeCol, timestampOf(2) + 1), -1);
    }

    // Streaming path: the monotonicity flag flips false when a
    // second batch's first valid ts predates the first batch's
    // last (multi-file `Append` / rotation). Pinned end-to-end
    // through `LogModel::AppendBatch`.
    void TestLogModelTimestampsMonotonicFlipsOnBatchBoundaryInversion()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY` aborts on null.
        QVERIFY(model->TimestampsAreMonotonic());

        // Batch 1: three rows at 2024-04-28T10:00:0{1,2,3}Z.
        const QStringList firstBatchLines{
            QStringLiteral(R"({"timestamp":"2024-04-28T10:00:01+00:00","msg":"first"})"),
            QStringLiteral(R"({"timestamp":"2024-04-28T10:00:02+00:00","msg":"second"})"),
            QStringLiteral(R"({"timestamp":"2024-04-28T10:00:03+00:00","msg":"third"})"),
        };
        const TempJsonFile firstFixture(firstBatchLines);
        QSignalSpy firstFinishedSpy(model, &LogModel::streamingFinished);
        auto firstSource = std::make_unique<loglib::FileLineSource>(firstFixture.Path().toStdString());
        loglib::FileLineSource *firstPtr = firstSource.get();
        const loglib::StopToken firstToken = model->BeginStreamingForSyncTest(std::move(firstSource));
        loglib::ParserOptions firstOpts;
        firstOpts.stopToken = firstToken;
        firstOpts.threads = 1;
        loglib::ParseFile(*firstPtr, loglib::FormatSpec{.format = loglib::LogFormat::Json}, *model->Sink(), firstOpts);
        if (firstFinishedSpy.count() == 0)
        {
            firstFinishedSpy.wait(60000);
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 3);
        // Still monotonic after a well-ordered batch.
        QVERIFY(model->TimestampsAreMonotonic());

        // Batch 2 (via `AppendStreaming`): rows dated BEFORE the
        // first batch -- the multi-file `Append` scenario.
        const QStringList secondBatchLines{
            QStringLiteral(R"({"timestamp":"2024-04-28T09:00:01+00:00","msg":"older-a"})"),
            QStringLiteral(R"({"timestamp":"2024-04-28T09:00:02+00:00","msg":"older-b"})"),
        };
        const TempJsonFile secondFixture(secondBatchLines);
        QSignalSpy secondFinishedSpy(model, &LogModel::streamingFinished);
        auto secondSource = std::make_unique<loglib::FileLineSource>(secondFixture.Path().toStdString());
        loglib::FileLineSource *secondPtr = secondSource.get();
        const loglib::StopToken secondToken = model->AppendStreaming(std::move(secondSource), {});
        loglib::ParserOptions secondOpts;
        secondOpts.stopToken = secondToken;
        secondOpts.threads = 1;
        loglib::ParseFile(
            *secondPtr, loglib::FormatSpec{.format = loglib::LogFormat::Json}, *model->Sink(), secondOpts
        );
        if (secondFinishedSpy.count() == 0)
        {
            secondFinishedSpy.wait(60000);
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 5);
        // Flag flipped false and does NOT self-heal.
        QVERIFY(!model->TimestampsAreMonotonic());
    }

    // `NewSession()` restores the monotonicity flag so a fresh
    // well-ordered log doesn't inherit a prior "non-monotonic"
    // verdict.
    void TestLogModelTimestampsMonotonicResetsOnNewSession()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        QVERIFY(StreamFixtureWithTimeColumnForRowMenuTests({2, 1, 3}) >= 0);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY` aborts on null.
        QVERIFY(!model->TimestampsAreMonotonic());

        auto *action = mWindow->findChild<QAction *>(QStringLiteral("actionNewSession"));
        QVERIFY2(action != nullptr, "actionNewSession must be reachable via objectName");
        action->trigger();
        QCoreApplication::processEvents();
        QVERIFY(model->TimestampsAreMonotonic());
    }

    // Regression pin: newest-first display reversal is a mid-
    // proxy concern; the binary search still returns the source
    // row in file order. `SelectSourceRow` handles the mapping
    // to the reversed display position.
    void TestFindRowAtOrAfterHonoursNewestFirstDisplay()
    {
        const int timeCol = StreamFixtureWithTimeColumnForRowMenuTests();
        QVERIFY2(timeCol >= 0, "timestamp column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        auto *rowOrder = mWindow->findChild<RowOrderProxyModel *>();
        auto *view = mWindow->findChild<LogTableView *>();
        QVERIFY(model != nullptr);
        QVERIFY(rowOrder != nullptr);
        QVERIFY(view != nullptr);
        QCOMPARE(model->rowCount(), 3);

        // Flip into newest-first mode. Save the original so we can
        // restore it (this is process-wide global state).
        const bool wasReversed = rowOrder->IsReversed();
        rowOrder->SetReversed(true);
        QCoreApplication::processEvents();
        QVERIFY(rowOrder->IsReversed());

        // Fast path must still return the earliest-in-file row that
        // qualifies (source row 1 for the middle timestamp).
        const auto *table = &model->Table();
        const auto midMicros = loglib::AsEpochMicroseconds(table->ValueAt(1, static_cast<std::size_t>(timeCol)));
        QVERIFY(midMicros.has_value());
        QCOMPARE(FindRowAtOrAfter(*mWindow->ActiveSession()->FilterProxy(), timeCol, *midMicros), 1);

        // And `SelectSourceRow` must land the view on the reversed
        // proxy position (source row 1 in a 3-row reversed view
        // is proxy row `3 - 1 - 1 == 1`; middle stays middle).
        view->selectionModel()->clearSelection();
        view->setCurrentIndex(QModelIndex{});
        mWindow->ActiveView()->Navigator().SelectSourceRow(1);
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 1);

        // Source row 0 (earliest) -> reversed proxy row 2 (bottom).
        mWindow->ActiveView()->Navigator().SelectSourceRow(0);
        QCoreApplication::processEvents();
        QCOMPARE(view->currentIndex().row(), 2);

        rowOrder->SetReversed(wasReversed);
        QCoreApplication::processEvents();
    }
};

QTEST_MAIN(GotoNavigatorWindowTest)
#include "goto_navigator_window_test.moc"
