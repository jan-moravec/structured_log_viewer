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
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/query/row_filter.hpp>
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
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class LogModelWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // Pins the `LogModel::IsSingleLineAsciiTrim` contract that
    // `MainWindow::MakeStringMatcher` relies on. The fast path skips
    // the `ConvertToSingleLineCompactQString` round-trip only when
    // this returns true; misclassifying on either side would
    // silently change filter results.
    void TestIsSingleLineAsciiTrim()
    {
        using L = LogModel;
        // Canonical accepts.
        QVERIFY(L::IsSingleLineAsciiTrim(""));
        QVERIFY(L::IsSingleLineAsciiTrim("hello"));
        QVERIFY(L::IsSingleLineAsciiTrim("hello world"));
        QVERIFY(L::IsSingleLineAsciiTrim("a b c d e f g"));
        QVERIFY(L::IsSingleLineAsciiTrim("INFO"));
        QVERIFY(L::IsSingleLineAsciiTrim("level=info component=auth user=42"));
        QVERIFY(L::IsSingleLineAsciiTrim("!@#$%^&*()_+-=[]{}|;:,.<>/?~`"));

        // Non-ASCII bytes reject (any byte >= 0x80).
        QVERIFY(!L::IsSingleLineAsciiTrim("h\xc3\xa9llo")); // 'é' UTF-8
        QVERIFY(!L::IsSingleLineAsciiTrim("\xe2\x98\x83")); // '☃' UTF-8
        QVERIFY(!L::IsSingleLineAsciiTrim("\xff"));         // raw high byte

        // Leading / trailing whitespace and control bytes reject; the
        // QString pipeline would trim or replace them and a byte
        // compare would diverge.
        QVERIFY(!L::IsSingleLineAsciiTrim(" hello"));
        QVERIFY(!L::IsSingleLineAsciiTrim("hello "));
        QVERIFY(!L::IsSingleLineAsciiTrim("\thello"));
        QVERIFY(!L::IsSingleLineAsciiTrim("hello\n"));
        QVERIFY(!L::IsSingleLineAsciiTrim("hello\r"));

        // Internal whitespace shenanigans reject (`simplified()` would
        // collapse them to a single space).
        QVERIFY(!L::IsSingleLineAsciiTrim("hello  world"));
        QVERIFY(!L::IsSingleLineAsciiTrim("hello\tworld"));
        QVERIFY(!L::IsSingleLineAsciiTrim("hello\nworld"));
        QVERIFY(!L::IsSingleLineAsciiTrim("hello\rworld"));
        QVERIFY(!L::IsSingleLineAsciiTrim("hello\vworld"));
        QVERIFY(!L::IsSingleLineAsciiTrim("hello\fworld"));
        QVERIFY(!L::IsSingleLineAsciiTrim(
            "a\x7f"
            "b"
        )); // DEL

        // Contract: accepted input is byte-equal to
        // `ConvertToSingleLineCompactQString(bytes).toUtf8()`. Pin a
        // few cases so future contract drift in either function
        // fails here.
        for (const std::string_view sample : {
                 std::string_view{""},
                 std::string_view{"hello"},
                 std::string_view{"hello world"},
                 std::string_view{"level=info user=42"},
             })
        {
            QVERIFY(L::IsSingleLineAsciiTrim(sample));
            const QString converted = L::ConvertToSingleLineCompactQString(sample);
            const QByteArray convertedBytes = converted.toUtf8();
            const std::string_view convertedView{
                convertedBytes.constData(), static_cast<size_t>(convertedBytes.size())
            };
            QCOMPARE(convertedView, sample);
        }

        // Rejected input must actually change after conversion. The
        // discrimination is conservative: false negatives are
        // acceptable, false positives break the matcher.
        for (const std::string_view sample : {
                 std::string_view{" hello"},
                 std::string_view{"hello "},
                 std::string_view{"hello  world"},
                 std::string_view{"hello\nworld"},
                 std::string_view{"hello\tworld"},
             })
        {
            QVERIFY(!L::IsSingleLineAsciiTrim(sample));
            const QString converted = L::ConvertToSingleLineCompactQString(sample);
            const QByteArray convertedBytes = converted.toUtf8();
            const std::string_view convertedView{
                convertedBytes.constData(), static_cast<size_t>(convertedBytes.size())
            };
            QVERIFY2(
                convertedView != sample,
                qPrintable(QStringLiteral(
                               "rejected sample '%1' must differ after "
                               "conversion to '%2'"
                )
                               .arg(QString::fromUtf8(sample))
                               .arg(converted))
            );
        }
    }

    static void TestFixtureEmpty()
    {
        const FixtureFile fixture(":/fixtures/empty.jsonl");
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 0);
        QCOMPARE(run.model->columnCount(), 0);
        QVERIFY(run.model->StreamingErrors().empty());
    }

    static void TestFixtureSingleLine()
    {
        const FixtureFile fixture(":/fixtures/single_line.jsonl");
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 1);
        QCOMPARE(run.model->columnCount(), 1);
        QCOMPARE(run.model->headerData(0, Qt::Horizontal, Qt::DisplayRole).toString(), QStringLiteral("message"));
        QCOMPARE(run.model->data(run.model->index(0, 0), Qt::DisplayRole).toString(), QStringLiteral("hello"));
        QVERIFY(run.model->StreamingErrors().empty());
    }

    static void TestFixtureValueTypes()
    {
        const FixtureFile fixture(":/fixtures/value_types.jsonl");
        StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 3);
        QVERIFY(run.model->StreamingErrors().empty());

        // Look up columns by header so the test is robust against the streaming
        // path's insertion-order column layout.
        const int colStr = ColumnByHeader(*run.model, QStringLiteral("str"));
        const int colInt = ColumnByHeader(*run.model, QStringLiteral("int"));
        const int colUint = ColumnByHeader(*run.model, QStringLiteral("uint"));
        const int colDbl = ColumnByHeader(*run.model, QStringLiteral("dbl"));
        const int colFlag = ColumnByHeader(*run.model, QStringLiteral("flag"));
        const int colNul = ColumnByHeader(*run.model, QStringLiteral("nul"));
        const int colObjK = ColumnByHeader(*run.model, QStringLiteral("obj.k"));
        const int colObjDeep = ColumnByHeader(*run.model, QStringLiteral("obj.nested.deep"));
        const int colArr = ColumnByHeader(*run.model, QStringLiteral("arr"));
        QVERIFY(colStr >= 0 && colInt >= 0 && colUint >= 0 && colDbl >= 0);
        QVERIFY(colFlag >= 0 && colNul >= 0 && colObjK >= 0 && colObjDeep >= 0 && colArr >= 0);
        QCOMPARE(ColumnByHeader(*run.model, QStringLiteral("obj")), -1);

        const auto sortVal = [&](int row, int col) {
            return run.model->data(run.model->index(row, col), LogModelItemDataRole::SortRole);
        };
        const auto displayVal = [&](int row, int col) {
            return run.model->data(run.model->index(row, col), Qt::DisplayRole).toString();
        };

        // Row 0 (line 1): comprehensive values that pin the cached simdjson type
        // for each key (especially "uint" → unsigned_integer via 18446744073709551610).
        QCOMPARE(sortVal(0, colStr).toString(), QStringLiteral("alpha"));
        QCOMPARE(sortVal(0, colInt).toLongLong(), qint64(-7));
        QCOMPARE(sortVal(0, colUint).toULongLong(), 18446744073709551610ULL);
        QCOMPARE(sortVal(0, colDbl).toDouble(), 3.14);
        QCOMPARE(sortVal(0, colFlag).toBool(), true);
        QVERIFY(!sortVal(0, colNul).isValid());
        QCOMPARE(displayVal(0, colObjK), QStringLiteral("v"));
        QCOMPARE(displayVal(0, colArr), QStringLiteral("[1,2,3]"));

        // Row 1 (line 2): edge values (0 / 0.0 / false / empty containers).
        QCOMPARE(sortVal(1, colStr).toString(), QStringLiteral("beta"));
        QCOMPARE(sortVal(1, colInt).toLongLong(), qint64(0));
        QCOMPARE(sortVal(1, colDbl).toDouble(), 0.0);
        QCOMPARE(sortVal(1, colFlag).toBool(), false);
        QVERIFY(!sortVal(1, colNul).isValid());
        QVERIFY(!sortVal(1, colObjK).isValid());
        QVERIFY(!sortVal(1, colObjDeep).isValid());
        QCOMPARE(displayVal(1, colArr), QStringLiteral("[]"));

        // Row 2 (line 3): a negative double, a leaf of a nested object and an array kept as text.
        QCOMPARE(sortVal(2, colStr).toString(), QStringLiteral("gamma"));
        QCOMPARE(sortVal(2, colInt).toLongLong(), qint64(42));
        QCOMPARE(sortVal(2, colDbl).toDouble(), -2.5);
        QCOMPARE(sortVal(2, colFlag).toBool(), true);
        QVERIFY(!sortVal(2, colNul).isValid());
        QCOMPARE(sortVal(2, colObjDeep).toLongLong(), qint64(1));
        QCOMPARE(displayVal(2, colArr), QStringLiteral("[\"x\",\"y\"]"));
    }

    static void TestFixtureInvalidLines()
    {
        const FixtureFile fixture(":/fixtures/invalid_lines.jsonl");
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 2);

        const auto &errors = run.model->StreamingErrors();
        QCOMPARE(static_cast<int>(errors.size()), 1);
        const QString message = QString::fromStdString(loglib::FormatParseError(errors.front()));
        QVERIFY2(
            message.contains(QStringLiteral("line"), Qt::CaseInsensitive),
            qPrintable(QStringLiteral("error '%1' must reference a line number").arg(message))
        );

        const int colA = ColumnByHeader(*run.model, QStringLiteral("a"));
        QVERIFY(colA >= 0);
        QCOMPARE(run.model->data(run.model->index(0, colA), Qt::DisplayRole).toString(), QStringLiteral("valid_first"));
        QCOMPARE(run.model->data(run.model->index(1, colA), Qt::DisplayRole).toString(), QStringLiteral("valid_third"));
    }

    static void TestFixtureMixedTzAndOrder()
    {
        const FixtureFile fixture(":/fixtures/mixed_tz_and_order.jsonl");
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 3);
        QVERIFY(run.model->StreamingErrors().empty());

        const int tsCol = ColumnByHeader(*run.model, QStringLiteral("timestamp"));
        const int msgCol = ColumnByHeader(*run.model, QStringLiteral("msg"));
        QVERIFY(tsCol >= 0 && msgCol >= 0);

        const auto &columns = run.model->Layout().Columns();
        QCOMPARE(columns[static_cast<size_t>(tsCol)].type, loglib::ColumnType::Time);

        // (1) Loading: rows preserve file order (msg column).
        QCOMPARE(run.model->data(run.model->index(0, msgCol), Qt::DisplayRole).toString(), QStringLiteral("line1"));
        QCOMPARE(run.model->data(run.model->index(1, msgCol), Qt::DisplayRole).toString(), QStringLiteral("line2"));
        QCOMPARE(run.model->data(run.model->index(2, msgCol), Qt::DisplayRole).toString(), QStringLiteral("line3"));

        // (2) UTC conversion: each offset must be normalised to UTC microseconds.
        // line1 = 2024-04-28T10:00:00+02:00 → 2024-04-28T08:00:00 UTC = 1714291200 s.
        // line2 = 2024-04-28T05:00:00-05:00 → 2024-04-28T10:00:00 UTC = 1714298400 s.
        // line3 = 2024-04-28T07:30:00+00:00 → 2024-04-28T07:30:00 UTC = 1714289400 s.
        const qint64 line1Us = run.model->data(run.model->index(0, tsCol), LogModelItemDataRole::SortRole).toLongLong();
        const qint64 line2Us = run.model->data(run.model->index(1, tsCol), LogModelItemDataRole::SortRole).toLongLong();
        const qint64 line3Us = run.model->data(run.model->index(2, tsCol), LogModelItemDataRole::SortRole).toLongLong();
        QCOMPARE(line1Us, qint64(1714291200000000));
        QCOMPARE(line2Us, qint64(1714298400000000));
        QCOMPARE(line3Us, qint64(1714289400000000));

        // (3) Sorting via the production LogFilterModel proxy. SortRole returns
        // qint64 microseconds, so the proxy's chronological order must be
        // line3 < line1 < line2 ascending and the mirror descending.
        RowOrderProxyModel rowOrder(*run.model);
        LogFilterModel proxy(rowOrder);

        proxy.sort(tsCol, Qt::AscendingOrder);
        QCOMPARE(proxy.mapToSource(proxy.index(0, 0)).row(), 2); // line3 (07:30 UTC)
        QCOMPARE(proxy.mapToSource(proxy.index(1, 0)).row(), 0); // line1 (08:00 UTC)
        QCOMPARE(proxy.mapToSource(proxy.index(2, 0)).row(), 1); // line2 (10:00 UTC)

        proxy.sort(tsCol, Qt::DescendingOrder);
        QCOMPARE(proxy.mapToSource(proxy.index(0, 0)).row(), 1);
        QCOMPARE(proxy.mapToSource(proxy.index(1, 0)).row(), 0);
        QCOMPARE(proxy.mapToSource(proxy.index(2, 0)).row(), 2);
    }

    // Logfmt smoke: a single-line record loads as one row + two
    // columns ("level", "msg"), bare value typed as string and the
    // quoted value's spaces preserved.
    static void TestLogfmtFixtureSingleLine()
    {
        const FixtureFile fixture(":/fixtures/single_line.logfmt");
        const StreamingRun run = RunStreamingLogfmt(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 1);
        QCOMPARE(run.model->columnCount(), 2);

        const int colLevel = ColumnByHeader(*run.model, QStringLiteral("level"));
        const int colMsg = ColumnByHeader(*run.model, QStringLiteral("msg"));
        QVERIFY(colLevel >= 0 && colMsg >= 0);
        QCOMPARE(run.model->data(run.model->index(0, colLevel), Qt::DisplayRole).toString(), QStringLiteral("info"));
        QCOMPARE(
            run.model->data(run.model->index(0, colMsg), Qt::DisplayRole).toString(), QStringLiteral("hello world")
        );
        QVERIFY(run.model->StreamingErrors().empty());
    }

    // Logfmt smoke: bare values get auto-typed (int / uint / double /
    // bool / null); quoted values stay strings.
    static void TestLogfmtFixtureValueTypes()
    {
        const FixtureFile fixture(":/fixtures/value_types.logfmt");
        const StreamingRun run = RunStreamingLogfmt(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 3);
        QVERIFY(run.model->StreamingErrors().empty());

        const int colStr = ColumnByHeader(*run.model, QStringLiteral("str"));
        const int colInt = ColumnByHeader(*run.model, QStringLiteral("int"));
        const int colUint = ColumnByHeader(*run.model, QStringLiteral("uint"));
        const int colDbl = ColumnByHeader(*run.model, QStringLiteral("dbl"));
        const int colFlag = ColumnByHeader(*run.model, QStringLiteral("flag"));
        const int colNul = ColumnByHeader(*run.model, QStringLiteral("nul"));
        const int colQuoted = ColumnByHeader(*run.model, QStringLiteral("quoted"));
        QVERIFY(colStr >= 0 && colInt >= 0 && colUint >= 0 && colDbl >= 0);
        QVERIFY(colFlag >= 0 && colNul >= 0 && colQuoted >= 0);

        const auto sortVal = [&](int row, int col) {
            return run.model->data(run.model->index(row, col), LogModelItemDataRole::SortRole);
        };

        QCOMPARE(sortVal(0, colStr).toString(), QStringLiteral("alpha"));
        QCOMPARE(sortVal(0, colInt).toLongLong(), qint64(-7));
        QCOMPARE(sortVal(0, colUint).toULongLong(), 18446744073709551610ULL);
        QCOMPARE(sortVal(0, colDbl).toDouble(), 3.14);
        QCOMPARE(sortVal(0, colFlag).toBool(), true);
        QVERIFY(!sortVal(0, colNul).isValid());
        // `quoted="42"` must stay a string; promoting it to int
        // would lose the user's intent on round-trip.
        QCOMPARE(sortVal(0, colQuoted).toString(), QStringLiteral("42"));
    }

    // Regression: `LogModel::AppendBatch` must fire `beginInsertRows` /
    // `beginInsertColumns` *before* `LogTable::AppendBatch` mutates, so
    // proxies see the pre-mutation source count in `*AboutToBeInserted`.
    static void TestAppendBatchFiresBeginsBeforeMutation()
    {
        const QStringList fixtureLines = MakeParityFixture();
        const TempJsonFile fixture(fixtureLines);

        LogModel model(Services().theme);
        RowOrderProxyModel rowOrder(model);
        LogFilterModel proxy(rowOrder);

        // Hook the source model's signals, not the proxy's: the proxy delays
        // its own `*AboutToBeInserted` until after the source has mutated.
        std::vector<int> rowCountSnapshotsAtAboutToBeInserted;
        std::vector<int> columnCountSnapshotsAtAboutToBeInserted;
        QObject::connect(
            &model, &QAbstractItemModel::rowsAboutToBeInserted, &model, [&](const QModelIndex &, int, int) {
                rowCountSnapshotsAtAboutToBeInserted.push_back(model.rowCount());
            }
        );
        QObject::connect(
            &model, &QAbstractItemModel::columnsAboutToBeInserted, &model, [&](const QModelIndex &, int, int) {
                columnCountSnapshotsAtAboutToBeInserted.push_back(model.columnCount());
            }
        );

        QSignalSpy finishedSpy(&model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *parseSource = fileSource.get();
        const loglib::StopToken stopToken = model.BeginStreamingForSyncTest(std::move(fileSource));

        QVERIFY(!model.Table().Data().Sources().empty());

        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;

        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*parseSource, format, *model.Sink(), options);

        const bool finished = finishedSpy.count() > 0 || finishedSpy.wait(60000);
        QVERIFY2(finished, "streamingFinished must arrive within the timeout");

        // The fixture grows the model at least once; capture the running
        // pre-snapshot counts and assert each `*AboutToBeInserted` slot saw
        // the count *before* that growth, not after.
        QVERIFY2(!rowCountSnapshotsAtAboutToBeInserted.empty(), "at least one rowsAboutToBeInserted must have fired");
        QVERIFY2(
            !columnCountSnapshotsAtAboutToBeInserted.empty(), "at least one columnsAboutToBeInserted must have fired"
        );

        int expectedRowCount = 0;
        for (const int snapshot : rowCountSnapshotsAtAboutToBeInserted)
        {
            QVERIFY2(
                snapshot == expectedRowCount,
                qPrintable(QStringLiteral("rowsAboutToBeInserted snapshot %1 must equal pre-mutation row count %2")
                               .arg(snapshot)
                               .arg(expectedRowCount))
            );
            ++expectedRowCount; // the test fixture is small; growth is monotonic
        }
        // Final post-batch row count matches the fixture line count (the last
        // batch grew the model from N-1 to N, and the snapshot before it
        // showed N-1).
        QCOMPARE(model.rowCount(), fixtureLines.size());

        int expectedColumnCount = 0;
        for (const int snapshot : columnCountSnapshotsAtAboutToBeInserted)
        {
            QVERIFY2(
                snapshot >= expectedColumnCount,
                qPrintable(QStringLiteral("columnsAboutToBeInserted snapshot %1 must be at least the previous %2")
                               .arg(snapshot)
                               .arg(expectedColumnCount))
            );
            QVERIFY2(
                snapshot < model.columnCount(),
                qPrintable(QStringLiteral("columnsAboutToBeInserted snapshot %1 must be < final column count %2")
                               .arg(snapshot)
                               .arg(model.columnCount()))
            );
            expectedColumnCount = snapshot;
        }
    }

    // Regression for C.4.1: `StopAndKeepRows()` is the API that
    // `MainWindow::StopStream` invokes; it must preserve every row the
    // worker has already produced — including the drain-phase `OnBatch`
    // emitted between `RequestStop()` and `waitForFinished()` returning.
    // The bug was that `DropPendingBatches()` bumped the generation
    // before the GUI thread ran the queued lambdas, so the drain-phase
    // batch was silently discarded. The fix drains queued sink events
    // between the join and the generation bump on the StopAndKeepRows path
    // *only* (Reset keeps dropping them — the table is reset anyway,
    // see `testResetDuringStreamingDropsDrainPhaseBatch`).
    //
    // Test shape mirrors `testResetDuringStreamingDropsDrainPhaseBatch`
    // but swaps `Reset()` for `StopAndKeepRows()` and inverts the row-count
    // assertion (the row must survive) and the signal-count assertion
    // (the drained `OnFinished` lambda emits the *only* terminal
    // signal — no compensating duplicate from the teardown helper).
    static void TestStopAndKeepRowsPreservesDrainPhaseBatch()
    {
        const TempJsonFile fixture(QStringList{QStringLiteral(R"({"a": 1})")});

        LogModel model(Services().theme);
        QSignalSpy finishedSpy(&model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();

        std::mutex releaseMutex;
        std::condition_variable releaseCv;
        bool released = false;
        QtStreamingLogSink *sinkBeforeBegin = model.Sink();
        QVERIFY(sinkBeforeBegin != nullptr);

        const loglib::StopToken stop = model.BeginStreaming(
            std::move(fileSource),
            [sinkBeforeBegin, sourcePtr, &releaseMutex, &releaseCv, &released](const loglib::StopToken &stopToken) {
                while (!stopToken.StopRequested())
                {
                    std::this_thread::yield();
                }

                loglib::KeyIndex &keys = sinkBeforeBegin->Keys();
                const loglib::KeyId keyId = keys.GetOrInsert("a");
                std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
                values.emplace_back(keyId, loglib::LogValue(int64_t{1}));
                loglib::LogLine line(std::move(values), *sourcePtr, 1);
                loglib::RowBatch batch;
                batch.lines.push_back(std::move(line));
                batch.firstLineNumber = 1;
                sinkBeforeBegin->OnBatch(std::move(batch));
                sinkBeforeBegin->OnFinished(true);

                std::unique_lock lock(releaseMutex);
                releaseCv.wait(lock, [&] { return released; });
            }
        );
        static_cast<void>(stop);

        std::thread releaser([&] {
            // Lets `Reset()` block on the worker first, so the test covers the blocked path. It passes when the
            // release comes before `Reset()` blocks, so this only picks the path under test and is not a
            // correctness wait; nothing observable shows that `Reset()` is blocked.
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            {
                const std::scoped_lock lock(releaseMutex);
                released = true;
            }
            releaseCv.notify_all();
        });

        model.StopAndKeepRows();
        releaser.join();

        // The drain at Step 3.4 of `TeardownStreamingSessionInternal` has
        // already delivered the queued `OnBatch` (so the row is in the
        // model) *and* the queued `OnFinished` (so `streamingFinished`
        // has already been emitted via `EndStreaming`). A follow-up
        // `processEvents()` is still safe (any other Qt-posted work
        // should drain too) and matches the surrounding tests' style;
        // it must not change the observed row count or signal count.
        QCoreApplication::processEvents();

        QVERIFY(!model.IsStreamingActive());
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(finishedSpy.count(), 1);
        QCOMPARE(finishedSpy.takeFirst().value(0).value<StreamingResult>(), StreamingResult::Cancelled);
    }

    // FIFO eviction at the retention cap: feed batches of
    // synthetic `LogLine`s directly into `LogModel::AppendBatch`, asserting
    // that:
    //   - `RowCount()` never exceeds the cap once the cap is reached;
    //   - `beginRemoveRows`/`rowsRemoved` fire on the prefix as new lines arrive;
    //   - the surviving rows correspond to the *most recent* lines, not the
    //     oldest ones (FIFO drops oldest).
    static void TestRetentionCapFifoEviction()
    {
        LogModel model(Services().theme);
        // Install a no-producer `StreamLineSource` so synthetic
        // `LogLine`s constructed below have a valid `LineSource *` to
        // bind to.
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        model.SetRetentionCap(100);

        const QSignalSpy rowsRemovedSpy(&model, &QAbstractItemModel::rowsRemoved);
        QVERIFY(rowsRemovedSpy.isValid());

        loglib::KeyIndex &keys = model.Sink()->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");

        const size_t batchSize = 50;
        const size_t totalLines = 500;
        for (size_t batchStart = 0; batchStart < totalLines; batchStart += batchSize)
        {
            const bool declareNewKey = (batchStart == 0);
            model.AppendBatch(MakeSyntheticBatch(streamSource, valueKey, batchStart + 1, batchSize, declareNewKey));
        }

        QCOMPARE(model.rowCount(), 100);
        // 500 lines arrived, cap is 100 → 400 lines were evicted across
        // however many batches breached the cap.
        QVERIFY(rowsRemovedSpy.count() > 0);

        // The first surviving row's `value` field must be the (500-100+1)-th
        // line we fed (1-indexed), i.e. lineId 401.
        const auto firstValue =
            model.data(model.index(0, ColumnByHeader(model, QStringLiteral("value"))), LogModelItemDataRole::SortRole);
        QCOMPARE(firstValue.toLongLong(), qint64(401));
        const auto lastValue = model.data(
            model.index(model.rowCount() - 1, ColumnByHeader(model, QStringLiteral("value"))),
            LogModelItemDataRole::SortRole
        );
        QCOMPARE(lastValue.toLongLong(), qint64(500));

        // Reset the streaming flag so model destructors don't emit a
        // compensating cancelled signal that the test isn't watching for.
        model.EndStreaming(false);
    }

    // Giant-batch collapse: a batch whose row count alone
    // exceeds the cap must collapse the head of the batch *before* it lands
    // in `LogTable`, so per-batch eviction stays O(cap) and the visible
    // model never breaches the cap.
    static void TestRetentionCapGiantBatchCollapse()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        model.SetRetentionCap(1000);

        loglib::KeyIndex &keys = model.Sink()->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");

        // Build the giant 2000-line batch. The model's giant-batch
        // collapse drops the head of `batch.lines` before forwarding
        // to `LogTable::AppendBatch`.
        model.AppendBatch(
            MakeSyntheticBatch(streamSource, valueKey, /*firstLineId=*/1, /*count=*/2000, /*declareNewKey=*/true)
        );

        // Visible rows must equal the cap exactly (the head of the batch
        // was collapsed pre-AppendBatch, so the whole batch never landed).
        QCOMPARE(model.rowCount(), 1000);
        const int valueColumn = ColumnByHeader(model, QStringLiteral("value"));
        QVERIFY(valueColumn >= 0);
        // Surviving rows are lines 1001..2000 in input order.
        QCOMPARE(model.data(model.index(0, valueColumn), LogModelItemDataRole::SortRole).toLongLong(), qint64(1001));
        QCOMPARE(model.data(model.index(999, valueColumn), LogModelItemDataRole::SortRole).toLongLong(), qint64(2000));

        model.EndStreaming(false);
    }

    //  regression: `Stop` ends the streaming session but leaves
    // the most-recently-buffered rows visible (the model becomes a
    // static snapshot of what was in memory at stop time). `StopAndKeepRows()`
    // is the API `MainWindow::StopStream` uses; `Reset()` (which fully
    // resets the model) is reserved for the "open a new session" paths.
    static void TestStopAndKeepRowsPreservesRows()
    {
        LogModel model(Services().theme);
        QSignalSpy finishedSpy(&model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        const QSignalSpy lineCountSpy(&model, &LogModel::lineCountChanged);
        QVERIFY(lineCountSpy.isValid());

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QVERIFY(model.IsStreamingActive());

        // Feed one batch of synthetic stream rows so `StopAndKeepRows` has
        // something to preserve.
        loglib::KeyIndex &keys = model.Sink()->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");

        const int batchSize = 7;
        model.AppendBatch(MakeSyntheticBatch(
            streamSource, valueKey, /*firstLineId=*/1, static_cast<size_t>(batchSize), /*declareNewKey=*/true
        ));
        QCOMPARE(model.rowCount(), batchSize);

        // StopAndKeepRows: streaming flag flips off, compensating
        // `streamingFinished(Cancelled)` fires, but the table keeps
        // every row.
        model.StopAndKeepRows();
        QCoreApplication::processEvents();

        QVERIFY(!model.IsStreamingActive());
        QCOMPARE(model.rowCount(), batchSize);
        QCOMPARE(finishedSpy.count(), 1);
        QCOMPARE(finishedSpy.takeFirst().value(0).value<StreamingResult>(), StreamingResult::Cancelled);

        // A second StopAndKeepRows on an already-idle model is a no-op (no
        // spurious `streamingFinished`, no row mutation).
        model.StopAndKeepRows();
        QCOMPARE(finishedSpy.count(), 0);
        QCOMPARE(model.rowCount(), batchSize);

        // Verify the surviving rows are still queryable (the user can
        // still sort / filter / copy as the ).
        const int valueColumn = ColumnByHeader(model, QStringLiteral("value"));
        QVERIFY(valueColumn >= 0);
        QCOMPARE(model.data(model.index(0, valueColumn), LogModelItemDataRole::SortRole).toLongLong(), qint64(1));
        QCOMPARE(
            model.data(model.index(batchSize - 1, valueColumn), LogModelItemDataRole::SortRole).toLongLong(),
            qint64(batchSize)
        );

        // Reset() on the post-StopAndKeepRows state performs the full reset
        // (no streaming active, so no second `streamingFinished`).
        model.Reset();
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(finishedSpy.count(), 0);
    }

    // Ordering regression: `Resume()` must deliver the coalesced paused
    // buffer **before** any subsequent `OnBatch` (running on the worker
    // thread, observing the now-cleared `mPaused`) can land in the model.
    //
    // The bug: `Resume()` cleared `mPaused` synchronously then
    // posted the coalesced buffer via `Qt::QueuedConnection`.
    // Between those steps a worker `OnBatch` could see
    // `mPaused == false`, skip the buffer, and post its newer
    // batch ahead of the coalesced one via
    // `QueuedConnection`. The Qt event queue is FIFO, but because both
    // posts happen from different threads ordering depends entirely on
    // wall-clock arrival, so the newer batch could be processed first.
    //
    // The synchronous-Resume contract this test pins down is the
    // strongest: after `Resume()` returns, the paused-buffer rows are
    // already in the model — so any later `OnBatch` (queued or direct)
    // necessarily lands after them. We don't try to win the worker race
    // here; the synchronous contract removes the race entirely.
    static void TestResumeDeliversBufferedBatchSynchronouslyForOrdering()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");

        sink->Pause();
        QVERIFY(sink->IsPaused());

        const size_t pausedCount = 8;
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, pausedCount, /*declareNewKey=*/true));
        QCOMPARE(sink->PausedLineCount(), pausedCount);
        QCOMPARE(model.rowCount(), 0);

        // Synchronous-Resume contract: the coalesced paused buffer must
        // already be in the model the instant `Resume()` returns. Pre-
        // fix this required `processEvents()` to run the queued lambda;
        // post-fix it's `mModel->AppendBatch(...)` called inline.
        sink->Resume();
        QVERIFY(!sink->IsPaused());
        QCOMPARE(static_cast<size_t>(model.rowCount()), pausedCount);
        QCOMPARE(sink->PausedLineCount(), size_t{0});

        // Drive a follow-up `OnBatch` directly (mirroring a worker that
        // fires after `mPaused` was cleared) -- its rows must
        // append after the paused-buffer rows because Resume
        // already delivered them. The synchronous contract makes
        // the inversion impossible by construction. We assert the
        // resulting row order matches the input order.
        const size_t followupCount = 4;
        sink->OnBatch(
            MakeSyntheticBatch(streamSource, valueKey, pausedCount + 1, followupCount, /*declareNewKey=*/false)
        );
        QCoreApplication::processEvents();
        QCOMPARE(static_cast<size_t>(model.rowCount()), pausedCount + followupCount);

        const int valueColumn = ColumnByHeader(model, QStringLiteral("value"));
        QVERIFY(valueColumn >= 0);
        // Row 0 must be the first paused-buffer line (lineId == 1) —
        // not the post-Resume batch's first line (lineId == 9).
        QCOMPARE(model.data(model.index(0, valueColumn), LogModelItemDataRole::SortRole).toLongLong(), qint64(1));
        // Last row is the post-Resume batch's last line.
        QCOMPARE(
            model
                .data(
                    model.index(static_cast<int>(pausedCount + followupCount) - 1, valueColumn),
                    LogModelItemDataRole::SortRole
                )
                .toLongLong(),
            static_cast<qint64>(pausedCount + followupCount)
        );

        model.EndStreaming(false);
    }

    static void TestFixtureMixedColumns()
    {
        const FixtureFile fixture(":/fixtures/mixed_columns.jsonl");
        StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 3);
        QVERIFY(run.model->StreamingErrors().empty());

        const int colA = ColumnByHeader(*run.model, QStringLiteral("a"));
        const int colB = ColumnByHeader(*run.model, QStringLiteral("b"));
        const int colC = ColumnByHeader(*run.model, QStringLiteral("c"));
        QVERIFY(colA >= 0 && colB >= 0 && colC >= 0);
        QCOMPARE(run.model->columnCount(), 3);

        const auto displayVal = [&](int row, int col) {
            return run.model->data(run.model->index(row, col), Qt::DisplayRole).toString();
        };

        // Row 0: {a, b}; c is missing → empty.
        QCOMPARE(displayVal(0, colA), QStringLiteral("a1"));
        QCOMPARE(displayVal(0, colB), QStringLiteral("b1"));
        QVERIFY(displayVal(0, colC).isEmpty());

        // Row 1: {a, c}; b is missing.
        QCOMPARE(displayVal(1, colA), QStringLiteral("a2"));
        QVERIFY(displayVal(1, colB).isEmpty());
        QCOMPARE(displayVal(1, colC), QStringLiteral("c2"));

        // Row 2: {b, c}; a is missing.
        QVERIFY(displayVal(2, colA).isEmpty());
        QCOMPARE(displayVal(2, colB), QStringLiteral("b3"));
        QCOMPARE(displayVal(2, colC), QStringLiteral("c3"));
    }

    // Regression: `LogModel` must emit `enumColumnsChanged` on
    // demote (registry entry erased), not only on dict growth. The
    // post-batch column type is `String`, so the back-fill branch
    // can't detect it -- only the registry-shape loop can.
    void TestEnumColumnsChangedFiresOnDemote()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        // Two batches needed: batch 1 promotes, batch 2 overflows the
        // cap. The streaming flush would collapse small fixtures, so
        // we feed `AppendBatch` directly.
        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        // Tiny cap so the 3rd distinct value demotes to `Type::String`.
        // Set after `BeginStreamingForSyncTest` (which resets the table).
        constexpr uint16_t TEST_CAP = 2;
        model->Table().SetEnumValueCap(TEST_CAP);

        QSignalSpy enumChangedSpy(model, &LogModel::enumColumnsChanged);
        QVERIFY(enumChangedSpy.isValid());

        loglib::KeyIndex &keys = model->Table().Keys();
        const auto makeLine = [&](const std::string &value) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.emplace_back(keys.GetOrInsert("category"), loglib::LogValue(value));
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };

        // Batch 1: 2x "info" promotes `level` (stream threshold = 2).
        // Dict size 0 -> 1.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("category");
            batch.lines.push_back(makeLine("info"));
            batch.lines.push_back(makeLine("info"));
            model->AppendBatch(std::move(batch));
        }

        const int levelCol = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(levelCol >= 0, "level column must exist after promoting batch");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Enumeration);
        const loglib::KeyId levelKey = keys.Find("category");
        QVERIFY(levelKey != loglib::INVALID_KEY_ID);
        const loglib::EnumDictionary *dict = model->Table().EnumDictionaries().Find(levelKey);
        QVERIFY2(dict != nullptr, "promotion must create a dictionary entry");
        QCOMPARE(static_cast<int>(dict->Size()), 1);

        // Promotion drives `enumColumnsChanged` via the back-fill
        // loop. The reason must be `Promoted` so receivers skip the
        // rank-cache flush (the cache has no entry for this key yet).
        QVERIFY2(enumChangedSpy.count() >= 1, "enumColumnsChanged must fire on promotion");
        bool sawPromotion = false;
        for (const auto &args : enumChangedSpy)
        {
            if (args.at(0).value<EnumColumnsChangeReason>() == EnumColumnsChangeReason::Promoted)
            {
                sawPromotion = true;
                break;
            }
        }
        QVERIFY2(sawPromotion, "promotion batch must emit at least one `Promoted` reason");
        enumChangedSpy.clear();

        // Batch 2: "warn" fits the cap; "error" is the cap+1th value,
        // demoting to `String` and erasing the registry entry. The
        // back-fill enum-type check sees `String` post-batch, so the
        // registry-shape path is the only signal site.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 3;
            batch.lines.push_back(makeLine("warn"));
            batch.lines.push_back(makeLine("error"));
            model->AppendBatch(std::move(batch));
        }

        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::String);
        QVERIFY2(
            model->Table().EnumDictionaries().Find(levelKey) == nullptr, "demotion must erase the dictionary entry"
        );

        QVERIFY2(
            enumChangedSpy.count() >= 1,
            qPrintable(QStringLiteral("expected enumColumnsChanged on demote (registry erase); got %1")
                           .arg(enumChangedSpy.count()))
        );
        bool sawDemote = false;
        for (const auto &args : enumChangedSpy)
        {
            if (args.at(0).value<EnumColumnsChangeReason>() == EnumColumnsChangeReason::Demoted)
            {
                sawDemote = true;
                break;
            }
        }
        QVERIFY2(sawDemote, "demote batch must emit at least one `Demoted` reason");

        model->EndStreaming(false);
    }

    // Regression: a column auto-promoted to `Type::Enumeration` and
    // demoted back to `Type::String` inside the same batch (encode
    // overflows the dict cap) must still emit `Demoted` so
    // consumers can rebuild any rank-cache entry or filter rule
    // that aliased the transient dictionary.
    void TestEnumDemotedSignalFiresOnSameBatchPromoteThenDemote()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        // Tiny dictionary cap: the promotion encode pass will trip it
        // as soon as it sees a third distinct value.
        model->Table().SetEnumValueCap(2);

        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        const QSignalSpy enumChangedSpy(model, &LogModel::enumColumnsChanged);
        QVERIFY(enumChangedSpy.isValid());

        loglib::KeyIndex &keys = model->Table().Keys();
        const auto makeLine = [&](const std::string &value) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.emplace_back(keys.GetOrInsert("category"), loglib::LogValue(value));
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };

        // One batch, five rows: the candidate scan early-bails after
        // two "info" rows so stream-mode promotion fires. The
        // `PromoteColumnToEnum` encode pass then trips the cap on the
        // third distinct value, demoting back to `Type::String` --
        // all inside a single `AppendBatch`.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("category");
            batch.lines.push_back(makeLine("info"));
            batch.lines.push_back(makeLine("info"));
            batch.lines.push_back(makeLine("warn"));
            batch.lines.push_back(makeLine("error"));
            batch.lines.push_back(makeLine("fatal"));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        const int levelCol = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(levelCol >= 0, "level column must exist post-batch");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::String);
        const loglib::KeyId levelKey = model->Table().Keys().Find("category");
        QVERIFY2(
            model->Table().EnumDictionaries().Find(levelKey) == nullptr,
            "transient dictionary must have been erased by the in-batch demote"
        );

        bool sawDemote = false;
        for (const auto &args : enumChangedSpy)
        {
            if (args.at(0).value<EnumColumnsChangeReason>() == EnumColumnsChangeReason::Demoted)
            {
                sawDemote = true;
                break;
            }
        }
        QVERIFY2(sawDemote, "same-batch promote+demote must still emit a Demoted enumColumnsChanged");

        model->EndStreaming(false);
    }

    // Regression: a source-side column move must rebind
    // `HighlightRuleSet`. Rules bind by keys, but the compiled
    // predicates cache *resolved* column indices; without a
    // rebind on `columnsMoved` those indices would drift and
    // highlights would tint the wrong field.
    void TestSourceColumnMoveRebindsHighlights()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "category column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        auto *highlights = mWindow->ActiveSession()->Highlights();
        QVERIFY2(highlights != nullptr, "MainWindow must own a HighlightRuleSet");
        const int columnCount = model->columnCount();
        QVERIFY2(columnCount >= 2, "fixture must yield at least two columns");

        // Install a Contains rule via `SetRules` (same call path
        // as an editor Save).
        loglib::HighlightRule rule;
        rule.name = "hl-category-info";
        rule.enabled = true;
        rule.condition.columnKeys = {"category"};
        rule.condition.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "info"};
        rule.style.backgroundIndex = 1;
        highlights->SetRules({rule}, model->Layout().Columns(), &model->Table());

        // Sanity: at least one row matches before the move.
        bool anyMatch = false;
        for (int r = 0; r < model->rowCount() && !anyMatch; ++r)
        {
            anyMatch = highlights->LastMatchFor(static_cast<std::size_t>(r)).has_value();
        }
        QVERIFY2(anyMatch, "precondition: at least one row must match the highlight rule before the move");

        // Move `category` via the same entry point the header
        // drag / streaming bubble uses.
        const int src = categoryCol;
        const int dest = (src == 0) ? columnCount - 1 : 0;
        QVERIFY(src != dest);
        QVERIFY2(model->MoveColumn(src, dest), "MoveColumn must succeed");
        QCoreApplication::processEvents();

        // Rebind refreshed the predicate's column index.
        QVERIFY(highlights->HasActiveRules());

        // Matches survive the move; a skipped rebind would zero
        // them out (predicate would read whatever now sits at src).
        bool anyMatchAfter = false;
        for (int r = 0; r < model->rowCount() && !anyMatchAfter; ++r)
        {
            anyMatchAfter = highlights->LastMatchFor(static_cast<std::size_t>(r)).has_value();
        }
        QVERIFY2(anyMatchAfter, "highlight matches must survive a source-side column move");
    }

    // Regression: a source-side column move (header drag or
    // streaming bubble) must keep `setSectionHidden` aligned with
    // `Column::visible`. Qt usually carries hidden flags through
    // `columnsMoved`, but bails on a zero-row source -- so
    // `OnSourceColumnsMoved` re-applies explicitly. Pairs with
    // `TestSourceColumnMoveRemapsRuntimeFilters` (filter remap).
    void TestSourceColumnMovePreservesHiddenColumn()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int columnCount = model->columnCount();
        QVERIFY2(columnCount >= 2, "fixture must yield at least two columns");

        // Hide `level`; after the move it lands at `dest` and the
        // matching header section should still report hidden.
        mWindow->ActiveView()->Columns().SetVisible(levelCol, false);
        const QHeaderView *header = mWindow->findChild<LogTableView *>()->horizontalHeader();
        QVERIFY2(header != nullptr, "view must own a horizontal header");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(header->isSectionHidden(levelCol), "precondition: section hidden before move");

        // `LogModel::MoveColumn` emits the same `columnsMoved`
        // payload the streaming bubble does, so the slot under test
        // runs the same code.
        const int src = levelCol;
        const int dest = (src == 0) ? columnCount - 1 : 0;
        QVERIFY(src != dest);
        QVERIFY2(model->MoveColumn(src, dest), "MoveColumn must succeed");
        QCoreApplication::processEvents();

        // The whole `Column` struct rotates with the move, so
        // `dest` is now the hidden index.
        QVERIFY2(
            !model->Layout().Columns()[static_cast<size_t>(dest)].visible,
            "Column::visible must follow the moved column to its new index"
        );
        QVERIFY2(
            model->Layout().Columns()[static_cast<size_t>(src)].visible,
            "the column displaced to `src` must remain visible"
        );

        // Header flags must agree with the configuration. Without
        // the `ApplyColumnVisibility()` inside `OnSourceColumnsMoved`,
        // this would only hold on the user-drag path.
        QVERIFY2(
            header->isSectionHidden(dest), "header section at the moved column's new logical index must remain hidden"
        );
        QVERIFY2(!header->isSectionHidden(src), "header section at the displaced column's index must not be hidden");
    }

    // `enumColumnsChanged` must fire when a column auto-promotes mid-stream.
    void TestEnumColumnsChangedFiresOnPromotion()
    {
        // 4 levels across 320 rows; well past the promotion threshold.
        const QStringList levels{
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
        };
        QStringList lines;
        lines.reserve(320);
        for (int i = 0; i < 320; ++i)
        {
            lines.append(QStringLiteral(R"({"category": "%1"})").arg(levels[i % levels.size()]));
        }
        const TempJsonFile fixture(lines);

        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        const QSignalSpy enumSpy(model, &LogModel::enumColumnsChanged);
        QVERIFY(enumSpy.isValid());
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

        const bool finished = finishedSpy.count() > 0 || finishedSpy.wait(60000);
        QVERIFY2(finished, "streamingFinished must arrive within the timeout");
        QCOMPARE(model->rowCount(), 320);

        const int levelCol = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(levelCol >= 0, "level column must exist");
        const auto &columns = model->Layout().Columns();
        QCOMPARE(columns[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Enumeration);

        // Don't pin an exact count: dictionary growth may re-fire.
        QVERIFY2(
            enumSpy.count() >= 1,
            qPrintable(
                QStringLiteral("enumColumnsChanged should have fired at least once; got %1").arg(enumSpy.count())
            )
        );

        model->EndStreaming(false);
    }

    // Regression: a pre-existing enum column whose dict only grew in
    // a batch emits `Grew` exactly once and never `Promoted`.
    // the batch result backfill range is a min/max over every back-filled
    // column, so a grow-only column can fall inside it; the
    // back-fill loop must filter rather than firing `Promoted`
    // for every enum column in the range.
    //
    // Setup:
    //   * batch 1 leaves `colA` as a candidate (`Type::Any +
    //     autoDetect`) and promotes `colB`.
    //   * batch 2 promotes `colA` (low index, back-filled), grows
    //     `colB`'s dict (no back-fill), and promotes a new `colC`
    //     (high index, back-filled). Range spans `[colA, colC]`
    //     with `colB` sandwiched in the middle.
    void TestEnumGrewSignalNotDoubledAsPromotedWhenSandwichedInBackfillRange()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::KeyIndex &keys = model->Table().Keys();
        const auto makeRow = [&](const std::vector<std::pair<std::string, std::string>> &kvs) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.reserve(kvs.size());
            for (const auto &[k, v] : kvs)
            {
                values.emplace_back(keys.GetOrInsert(k), loglib::LogValue(v));
            }
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };

        // Batch 1: `colA` gets exactly one presence (stays a
        // candidate, tracker carries 1 presence forward). `colB`
        // gets two identical presences and promotes to Enumeration
        // with dict size 1. `colA` is appended first so it lands at
        // column 0.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("colA");
            batch.newKeys.emplace_back("colB");
            batch.lines.push_back(makeRow({{"colA", "x"}, {"colB", "y"}}));
            batch.lines.push_back(makeRow({{"colB", "y"}}));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        const int colA = ColumnByHeader(*model, QStringLiteral("colA"));
        const int colB = ColumnByHeader(*model, QStringLiteral("colB"));
        QVERIFY2(colA == 0, "colA must land at column 0 (first appended new key)");
        QVERIFY2(colB == 1, "colB must land at column 1 (second appended new key)");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(colA)].type, loglib::ColumnType::Any);
        QVERIFY(model->Layout().Columns()[static_cast<size_t>(colA)].autoDetect);
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(colB)].type, loglib::ColumnType::Enumeration);
        const loglib::KeyId colBKey = keys.Find("colB");
        QVERIFY(colBKey != loglib::INVALID_KEY_ID);
        const loglib::EnumDictionary *colBDict = model->Table().EnumDictionaries().Find(colBKey);
        QVERIFY2(colBDict != nullptr, "colB must have a registry entry after batch 1");
        QCOMPARE(static_cast<int>(colBDict->Size()), 1);

        // Spy after batch 1 so only batch-2 emissions count.
        QSignalSpy enumChangedSpy(model, &LogModel::enumColumnsChanged);
        QVERIFY(enumChangedSpy.isValid());

        // Batch 2 sandwiches `colB` between two recorded back-fills:
        //   * `colA` promotes (presence count crosses 2): recordBackfill(0).
        //   * `colB` dict grows from 1 to 2 (`y` -> `y`, `w`): no back-fill.
        //   * `colC` promotes (2 same-value presences): recordBackfill(2).
        // the batch result backfill range becomes `[0, 2]` with `colB` at column 1.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 3;
            batch.newKeys.emplace_back("colC");
            batch.lines.push_back(makeRow({{"colA", "z"}, {"colB", "w"}, {"colC", "m"}}));
            batch.lines.push_back(makeRow({{"colA", "z"}, {"colB", "w"}, {"colC", "m"}}));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        const int colC = ColumnByHeader(*model, QStringLiteral("colC"));
        QVERIFY2(colC == 2, "colC must land at column 2 (only new key in batch 2)");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(colA)].type, loglib::ColumnType::Enumeration);
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(colB)].type, loglib::ColumnType::Enumeration);
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(colC)].type, loglib::ColumnType::Enumeration);
        const loglib::EnumDictionary *colBDictAfter = model->Table().EnumDictionaries().Find(colBKey);
        QVERIFY2(colBDictAfter != nullptr, "colB must remain enum across batch 2");
        QCOMPARE(static_cast<int>(colBDictAfter->Size()), 2);

        // colB is the sandwiched pre-existing enum: exactly one
        // `Grew`, zero `Promoted`.
        int colBGrewCount = 0;
        int colBPromotedCount = 0;
        int colBDemotedCount = 0;
        for (const auto &args : enumChangedSpy)
        {
            const auto reason = args.at(0).value<EnumColumnsChangeReason>();
            const int columnIndex = args.at(1).toInt();
            if (columnIndex != colB)
            {
                continue;
            }
            switch (reason)
            {
            case EnumColumnsChangeReason::Grew:
                ++colBGrewCount;
                break;
            case EnumColumnsChangeReason::Promoted:
                ++colBPromotedCount;
                break;
            case EnumColumnsChangeReason::Demoted:
                ++colBDemotedCount;
                break;
            }
        }
        QCOMPARE(colBGrewCount, 1);
        QVERIFY2(
            colBPromotedCount == 0,
            qPrintable(QStringLiteral("colB (already enum at snapshot) must NOT receive a spurious `Promoted`; got %1")
                           .arg(colBPromotedCount))
        );
        QCOMPARE(colBDemotedCount, 0);

        // Genuinely new enum columns still get exactly one
        // `Promoted` each, so receivers can rebuild their filters.
        const auto countReasonForColumn = [&](int columnIndex, EnumColumnsChangeReason wanted) {
            int count = 0;
            for (const auto &args : enumChangedSpy)
            {
                if (args.at(1).toInt() == columnIndex && args.at(0).value<EnumColumnsChangeReason>() == wanted)
                {
                    ++count;
                }
            }
            return count;
        };
        QCOMPARE(countReasonForColumn(colA, EnumColumnsChangeReason::Promoted), 1);
        QCOMPARE(countReasonForColumn(colC, EnumColumnsChangeReason::Promoted), 1);

        model->EndStreaming(false);
    }

    // LoadFile must give the same table as the GUI's static load: the same columns, in the same order, with the same
    // types and the same formatted cells. This guards the library loader against drifting from LogModel.
    static void TestLoadFileMatchesStaticLoadInModel()
    {
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());

        const EquivalenceFixtures fixtures = MakeEquivalenceFixtures();

        struct Case
        {
            const char *name;
            QString path;
            loglib::FormatSpec format;
        };
        std::vector<Case> cases;
        cases.push_back({
            .name = "json",
            .path = WriteEquivalenceFixture(directory, "equivalence.jsonl", fixtures.json),
            .format = loglib::FormatSpec{.format = loglib::LogFormat::Json},
        });
        cases.push_back({
            .name = "logfmt",
            .path = WriteEquivalenceFixture(directory, "equivalence.log", fixtures.logfmt),
            .format = loglib::FormatSpec{
                .format = loglib::LogFormat::Logfmt,
                .continuation = loglib::ContinuationMode::Indented,
            },
        });
        cases.push_back({
            .name = "csv",
            .path = WriteEquivalenceFixture(directory, "equivalence.csv", fixtures.csv),
            .format = loglib::FormatSpec{.format = loglib::LogFormat::Csv},
        });

        for (const Case &testCase : cases)
        {
            const auto model = RunStaticLoadInModel(testCase.path, testCase.format);
            loglib::LoadOptions loadOptions;
            loadOptions.time = model->Table().TimeSettings();
            const loglib::LoadResult loaded = loglib::LoadFile(logapp::QStringToFsPath(testCase.path), loadOptions);
            const loglib::LogTable &fromModel = model->Table();
            const loglib::LogTable &fromLibrary = loaded.table;
            const QString name = QString::fromLatin1(testCase.name);

            QVERIFY2(loaded.errors.empty(), qPrintable(name));
            QCOMPARE(static_cast<int>(fromLibrary.RowCount()), static_cast<int>(fromModel.RowCount()));
            QCOMPARE(static_cast<int>(fromLibrary.ColumnCount()), static_cast<int>(fromModel.ColumnCount()));
            QVERIFY2(fromLibrary.ColumnCount() >= 5, qPrintable(name));

            const auto &modelColumns = fromModel.Layout().Columns();
            const auto &libraryColumns = fromLibrary.Layout().Columns();
            for (size_t column = 0; column < fromLibrary.ColumnCount(); ++column)
            {
                QVERIFY2(
                    fromLibrary.ColumnHeader(column) == fromModel.ColumnHeader(column),
                    qPrintable(name + QStringLiteral(": header of column %1").arg(column))
                );
                QVERIFY2(
                    libraryColumns[column].type == modelColumns[column].type,
                    qPrintable(
                        name + QStringLiteral(": type of column %1 (%2, library %3 vs model %4)")
                                   .arg(column)
                                   .arg(QString::fromStdString(fromLibrary.ColumnHeader(column)))
                                   .arg(static_cast<int>(libraryColumns[column].type))
                                   .arg(static_cast<int>(modelColumns[column].type))
                    )
                );
            }
            for (size_t row = 0; row < fromLibrary.RowCount(); row += 7)
            {
                for (size_t column = 0; column < fromLibrary.ColumnCount(); ++column)
                {
                    QVERIFY2(
                        fromLibrary.FormattedValueAt(row, column) == fromModel.FormattedValueAt(row, column),
                        qPrintable(name + QStringLiteral(": cell %1, %2").arg(row).arg(column))
                    );
                }
            }
        }
    }

    static void TestFixtureIsoTTimestamp()
    {
        const FixtureFile fixture(":/fixtures/iso_t_timestamp.jsonl");
        StreamingRun run = RunStreaming(fixture.Path());
        // 2024-04-28T07:14:30 → 1714288470 seconds since epoch as a wall clock.
        AssertTimestampFixture(run, NaiveToUtcUs(1714288470000000), 3);
    }

    static void TestFixtureIsoSpaceTimestamp()
    {
        const FixtureFile fixture(":/fixtures/iso_space_timestamp.jsonl");
        StreamingRun run = RunStreaming(fixture.Path());
        // 2024-04-28 07:14:30 → 1714288470 seconds since epoch as a wall clock.
        AssertTimestampFixture(run, NaiveToUtcUs(1714288470000000), 3);
    }

    static void TestFixtureIsoOffsetTimestamp()
    {
        const FixtureFile fixture(":/fixtures/iso_offset_timestamp.jsonl");
        StreamingRun run = RunStreaming(fixture.Path());
        // 2024-04-28T07:14:30+02:00 → 2024-04-28T05:14:30 UTC → 1714281270 seconds.
        AssertTimestampFixture(run, static_cast<qint64>(1714281270000000), 3);
    }

    static void TestFixtureIsoFractionalTimestamp()
    {
        const FixtureFile fixture(":/fixtures/iso_fractional_timestamp.jsonl");
        StreamingRun run = RunStreaming(fixture.Path());
        // 2024-04-28T07:14:30.123 → 1714288470.123 → 1714288470123000 µs as a wall clock.
        AssertTimestampFixture(run, NaiveToUtcUs(1714288470123000), 3);

        // Spot-check the µs and 0.5s rows separately so all three fractional
        // widths in the fixture are exercised.
        const int tsCol = ColumnByHeader(*run.model, QStringLiteral("timestamp"));
        const qint64 row1Us = run.model->data(run.model->index(1, tsCol), LogModelItemDataRole::SortRole).toLongLong();
        QCOMPARE(row1Us, NaiveToUtcUs(1714288470123456));
        const qint64 row2Us = run.model->data(run.model->index(2, tsCol), LogModelItemDataRole::SortRole).toLongLong();
        QCOMPARE(row2Us, NaiveToUtcUs(1714288470500000));
    }

    static void TestFixtureAltTimestampKeys()
    {
        const FixtureFile fixture(":/fixtures/alt_timestamp_keys.jsonl");
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 3);
        QVERIFY(run.model->StreamingErrors().empty());

        const auto &columns = run.model->Layout().Columns();
        const auto findColumn = [&](const std::string &header) -> const loglib::Column * {
            for (const auto &c : columns)
            {
                if (c.header == header)
                {
                    return &c;
                }
            }
            return nullptr;
        };

        // "time", "ts", "Timestamp" (case-insensitive) all auto-promote to
        // `Type::Time`. The bare "t" alias was dropped to avoid false
        // positives on columns literally named `t`.
        for (const std::string &header : {std::string("time"), std::string("ts"), std::string("Timestamp")})
        {
            const auto *column = findColumn(header);
            QVERIFY2(
                column != nullptr,
                qPrintable(QStringLiteral("column '%1' must exist").arg(QString::fromStdString(header)))
            );
            QCOMPARE(column->type, loglib::ColumnType::Time);
        }

        // Each row populated only its own timestamp column; the other two are empty.
        const int colTime = ColumnByHeader(*run.model, QStringLiteral("time"));
        const int colTs = ColumnByHeader(*run.model, QStringLiteral("ts"));
        const int colTimestamp = ColumnByHeader(*run.model, QStringLiteral("Timestamp"));
        QVERIFY(run.model->data(run.model->index(0, colTime), LogModelItemDataRole::SortRole).isValid());
        QVERIFY(!run.model->data(run.model->index(0, colTs), LogModelItemDataRole::SortRole).isValid());
        QVERIFY(!run.model->data(run.model->index(0, colTimestamp), LogModelItemDataRole::SortRole).isValid());
        QVERIFY(run.model->data(run.model->index(1, colTs), LogModelItemDataRole::SortRole).isValid());
        QVERIFY(run.model->data(run.model->index(2, colTimestamp), LogModelItemDataRole::SortRole).isValid());
    }

    // Logfmt fixture: ISO-T timestamps promote to `Type::Time` like
    // the JSON path. Reuses `AssertTimestampFixture` so the pinned
    // format-detection contract stays in lockstep across formats.
    static void TestLogfmtFixtureIsoTTimestamp()
    {
        const FixtureFile fixture(":/fixtures/iso_t_timestamp.logfmt");
        StreamingRun run = RunStreamingLogfmt(fixture.Path());
        // 2024-04-28T07:14:30 -> 1714288470 seconds since epoch as a wall clock.
        AssertTimestampFixture(run, NaiveToUtcUs(1714288470000000), 3);
    }

    /// Regression: an auto-promoted `Type::Level` column with
    /// non-canonical columns ahead of it must bubble to
    /// `CANONICAL_LEVEL_COLUMN_INDEX` via `columnsMoved`. The
    /// pre-fix code rotated silently inside `mLogTable.AppendBatch`,
    /// leaving Qt's column-keyed view state on the wrong section.
    void TestStreamingLevelBubbleEmitsColumnsMoved()
    {
        // Fixture: `body, scope, level`. Once `level` promotes,
        // it bubbles to index 1, pushing `scope` to index 2.
        const QStringList levels{
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
        };
        QStringList lines;
        lines.reserve(200);
        for (int i = 0; i < 200; ++i)
        {
            lines.append(QStringLiteral(R"({"body": "msg %1", "scope": "core", "level": "%2"})")
                             .arg(i)
                             .arg(levels[i % levels.size()]));
        }
        const TempJsonFile fixture(lines);

        auto model = std::make_unique<LogModel>(Services().theme);
        model->SetTimeZone(TestTimeZone());
        QSignalSpy columnsMovedSpy(model.get(), &QAbstractItemModel::columnsMoved);
        const QSignalSpy columnsInsertedSpy(model.get(), &QAbstractItemModel::columnsInserted);
        QSignalSpy finishedSpy(model.get(), &LogModel::streamingFinished);
        QVERIFY(columnsMovedSpy.isValid());
        QVERIFY(columnsInsertedSpy.isValid());
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));
        {
            loglib::ParserOptions options;
            options.stopToken = stopToken;
            options.threads = 1;
            const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
            loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        }
        if (finishedSpy.count() == 0)
        {
            QVERIFY2(finishedSpy.wait(60000), "streamingFinished must arrive");
        }

        // Post-bubble column layout: `body, level, scope`.
        const int levelCol = ColumnByHeader(*model, QStringLiteral("level"));
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        QCOMPARE(levelCol, static_cast<int>(loglib::CANONICAL_LEVEL_COLUMN_INDEX));
        const auto &columns = model->Layout().Columns();
        QCOMPARE(columns.size(), static_cast<size_t>(3));
        QCOMPARE(columns[0].header, std::string{"body"});
        QCOMPARE(columns[1].header, std::string{"level"});
        QCOMPARE(columns[1].type, loglib::ColumnType::Level);
        QCOMPARE(columns[2].header, std::string{"scope"});

        // Match any single-column `columnsMoved` whose destination
        // is canonical. We don't pin the last emit because a Time
        // fixture would interleave its own bubble. Qt's
        // `destinationColumn` equals the final index for leftward
        // moves. Param `signalArgs` because `emit` is a Qt macro.
        const auto matchesLevelBubble = [](const QList<QVariant> &signalArgs) {
            const int first = signalArgs.value(1).toInt();
            const int last = signalArgs.value(2).toInt();
            const int destColumn = signalArgs.value(4).toInt();
            return first == last && first >= 0 && std::cmp_equal(destColumn, loglib::CANONICAL_LEVEL_COLUMN_INDEX);
        };
        const bool sawLevelBubble = std::any_of(columnsMovedSpy.begin(), columnsMovedSpy.end(), matchesLevelBubble);
        QVERIFY2(
            sawLevelBubble,
            qPrintable(QStringLiteral("expected a columnsMoved emit with destination=%1; got %2 emit(s)")
                           .arg(static_cast<int>(loglib::CANONICAL_LEVEL_COLUMN_INDEX))
                           .arg(columnsMovedSpy.count()))
        );

        // Sanity: rank cache survived the bubble.
        QCOMPARE(model->Table().LevelAt(0, static_cast<size_t>(levelCol)).value(), loglib::LogLevel::Info);

        model->EndStreaming(false);
    }

    /// Regression: a single batch carrying both `Level` and
    /// `Time` columns must end up with `[time, level, ...]`. The
    /// Time bubble shifts the just-promoted Level out of place,
    /// and the Level bubble's re-check rebalances it.
    ///
    /// Pre-fix bug: `[time, body, level]` -- level stranded.
    /// Post-fix:    `[time, level, body]`.
    void TestStreamingLevelBubblesAfterTimeBubbleSameBatch()
    {
        // Fixture order matters: `body, level, time` so level
        // transiently lands at canonical (index 1) before the
        // Time bubble shifts it out.
        QStringList lines;
        lines.reserve(200);
        const QStringList levels{
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
        };
        for (int i = 0; i < 200; ++i)
        {
            lines.append(QStringLiteral(R"({"body": "msg %1", "level": "%2", "time": "2025-01-15T12:34:%3Z"})")
                             .arg(i)
                             .arg(levels[i % levels.size()])
                             .arg(i % 60, 2, 10, QLatin1Char('0')));
        }
        const TempJsonFile fixture(lines);

        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);

        const auto &columns = run.model->Layout().Columns();
        QCOMPARE(columns.size(), static_cast<size_t>(3));
        QCOMPARE(columns[0].header, std::string{"time"});
        QCOMPARE(columns[0].type, loglib::ColumnType::Time);
        // Level rejoined canonical index 1 after the Time bubble.
        QCOMPARE(columns[1].header, std::string{"level"});
        QCOMPARE(columns[1].type, loglib::ColumnType::Level);
        QCOMPARE(columns[2].header, std::string{"body"});

        const int levelCol = ColumnByHeader(*run.model, QStringLiteral("level"));
        QCOMPARE(levelCol, static_cast<int>(loglib::CANONICAL_LEVEL_COLUMN_INDEX));
        // Sanity: rank cache survived both bubbles.
        QCOMPARE(run.model->Table().LevelAt(0, static_cast<size_t>(levelCol)).value(), loglib::LogLevel::Info);
    }

    // A time column that arrives after a Level column moves to the front and
    // shifts the Level column, so the cached level column index must follow.
    void TestNewTimeColumnShiftsLevelColumn()
    {
        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        auto model = std::make_unique<LogModel>(Services().theme);
        model->SetTimeZone(TestTimeZone());
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::KeyIndex &keys = model->Table().Keys();
        const auto makeBatch = [&](size_t firstLine, bool withTime) {
            loglib::RowBatch batch;
            batch.firstLineNumber = firstLine;
            for (const char *level : {"error", "info"})
            {
                std::vector<std::pair<std::string, std::string>> row{{"msg", "m"}, {"level", level}};
                if (withTime)
                {
                    row.emplace_back("timestamp", "2024-01-01T00:00:00Z");
                }
                std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
                for (const auto &[key, value] : row)
                {
                    if (keys.Find(key) == loglib::INVALID_KEY_ID)
                    {
                        batch.newKeys.push_back(key);
                    }
                    values.emplace_back(keys.GetOrInsert(key), loglib::LogValue(value));
                }
                batch.lines.emplace_back(std::move(values), *sourcePtr, 0);
            }
            return batch;
        };

        model->AppendBatch(makeBatch(1, false));
        QCOMPARE(model->LevelColumnInfo().Index(), ColumnByHeader(*model, QStringLiteral("level")));

        model->AppendBatch(makeBatch(3, true));
        QCOMPARE(ColumnByHeader(*model, QStringLiteral("timestamp")), 0);
        const int levelCol = ColumnByHeader(*model, QStringLiteral("level"));
        QCOMPARE(levelCol, 2);
        // Level icons and level styling read the row levels through this column.
        QCOMPARE(model->LevelColumnInfo().Index(), levelCol);
        const auto cachedCol = static_cast<size_t>(model->LevelColumnInfo().Index());
        QVERIFY(model->Table().LevelAt(0, cachedCol) == std::optional{loglib::LogLevel::Error});
        QVERIFY(model->Table().LevelAt(3, cachedCol) == std::optional{loglib::LogLevel::Info});

        model->EndStreaming(false);
    }

    // Records every `enumColumnsChanged`, `dataChanged` and `columnsMoved`
    // signal over a scripted stream and compares the whole sequence with a
    // fixed expectation, so the order of the signals cannot drift.
    void TestStreamSignalSequenceIsStable()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));
        model->Table().SetEnumValueCap(3);

        QStringList recorded;
        const auto reasonName = [](EnumColumnsChangeReason reason) {
            switch (reason)
            {
            case EnumColumnsChangeReason::Grew:
                return QStringLiteral("Grew");
            case EnumColumnsChangeReason::Promoted:
                return QStringLiteral("Promoted");
            case EnumColumnsChangeReason::Demoted:
                return QStringLiteral("Demoted");
            }
            return QStringLiteral("?");
        };
        QObject context;
        connect(model, &LogModel::enumColumnsChanged, &context, [&](EnumColumnsChangeReason reason, int column) {
            recorded.append(QStringLiteral("enum %1 %2").arg(reasonName(reason)).arg(column));
        });
        connect(
            model,
            &QAbstractItemModel::dataChanged,
            &context,
            [&](const QModelIndex &topLeft, const QModelIndex &bottomRight, const QList<int> &roles) {
                recorded.append(QStringLiteral("data r%1-%2 c%3-%4 roles=%5")
                                    .arg(topLeft.row())
                                    .arg(bottomRight.row())
                                    .arg(topLeft.column())
                                    .arg(bottomRight.column())
                                    .arg(roles.size()));
            }
        );
        connect(
            model,
            &QAbstractItemModel::columnsMoved,
            &context,
            [&](const QModelIndex &, int start, int end, const QModelIndex &, int destination) {
                recorded.append(QStringLiteral("moved %1-%2 to %3").arg(start).arg(end).arg(destination));
            }
        );

        loglib::KeyIndex &keys = model->Table().Keys();
        using Fields = std::vector<std::pair<std::string, std::string>>;
        const auto makeBatch = [&](size_t firstLine, const std::vector<Fields> &rows) {
            loglib::RowBatch batch;
            batch.firstLineNumber = firstLine;
            for (const Fields &row : rows)
            {
                std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
                for (const auto &[key, value] : row)
                {
                    if (keys.Find(key) == loglib::INVALID_KEY_ID)
                    {
                        batch.newKeys.push_back(key);
                    }
                    values.emplace_back(keys.GetOrInsert(key), loglib::LogValue(value));
                }
                batch.lines.emplace_back(std::move(values), *sourcePtr, 0);
            }
            return batch;
        };

        // Batch 1: "category" becomes an enum.
        model->AppendBatch(makeBatch(1, {{{"msg", "a"}, {"category", "info"}}, {{"msg", "b"}, {"category", "info"}}}));
        recorded.append(QStringLiteral("--- batch 2"));
        // Batch 2: "category" grows; "kind" arrives and is back-filled.
        model->AppendBatch(makeBatch(
            3,
            {
                {{"msg", "c"}, {"category", "warn"}, {"kind", "x"}},
                {{"msg", "d"}, {"category", "warn"}, {"kind", "x"}},
                {{"msg", "e"}, {"category", "info"}, {"kind", "x"}},
            }
        ));
        recorded.append(QStringLiteral("--- batch 3"));
        // Batch 3: a level column arrives and moves to its slot.
        model->AppendBatch(makeBatch(
            6,
            {
                {{"msg", "f"}, {"category", "info"}, {"kind", "x"}, {"level", "info"}},
                {{"msg", "g"}, {"category", "info"}, {"kind", "x"}, {"level", "warn"}},
                {{"msg", "h"}, {"category", "info"}, {"kind", "x"}, {"level", "info"}},
            }
        ));
        recorded.append(QStringLiteral("--- batch 4"));
        // Batch 4: the level column overflows the cap and demotes.
        model->AppendBatch(makeBatch(
            9,
            {
                {{"msg", "i"}, {"category", "info"}, {"kind", "x"}, {"level", "error"}},
                {{"msg", "j"}, {"category", "info"}, {"kind", "x"}, {"level", "debug"}},
                {{"msg", "k"}, {"category", "info"}, {"kind", "x"}, {"level", "trace"}},
            }
        ));
        recorded.append(QStringLiteral("--- batch 5"));
        // Batch 5: two time columns arrive in one batch.
        model->AppendBatch(makeBatch(
            12,
            {
                {{"msg", "l"}, {"timestamp", "2024-01-01T00:00:00Z"}, {"time", "2024-01-01T00:00:01Z"}},
                {{"msg", "m"}, {"timestamp", "2024-01-01T00:00:02Z"}, {"time", "2024-01-01T00:00:03Z"}},
            }
        ));
        recorded.append(QStringLiteral("--- finish"));
        model->EndStreaming(false);
        QCoreApplication::processEvents();

        const QStringList expected{
            QStringLiteral("data r0-1 c0-1 roles=3"),
            QStringLiteral("enum Promoted 0"),
            QStringLiteral("enum Promoted 1"),
            QStringLiteral("--- batch 2"),
            QStringLiteral("enum Demoted 0"),
            QStringLiteral("enum Grew 1"),
            QStringLiteral("data r0-4 c0-2 roles=3"),
            QStringLiteral("enum Promoted 2"),
            QStringLiteral("--- batch 3"),
            QStringLiteral("data r0-7 c3-3 roles=3"),
            QStringLiteral("enum Promoted 3"),
            QStringLiteral("moved 3-3 to 1"),
            QStringLiteral("--- batch 4"),
            QStringLiteral("enum Demoted 1"),
            QStringLiteral("data r0-10 c1-1 roles=3"),
            QStringLiteral("--- batch 5"),
            QStringLiteral("data r0-12 c4-5 roles=3"),
            QStringLiteral("moved 4-4 to 0"),
            QStringLiteral("moved 5-5 to 0"),
            QStringLiteral("--- finish"),
        };
        QCOMPARE(recorded.join(QLatin1Char('\n')), expected.join(QLatin1Char('\n')));
    }

    // Regression: a streaming batch through `LogFilterModel` (no
    // sort, no filter) must emit one bracketed `rowsInserted` pair
    // covering the whole range, not one pair per source row. The
    // reverse-index rebuild lives inside the bracket so no O(n)
    // staleness window on `mSourceRowToProxyRow` is observable.
    void TestStreamingBatchEmitsSingleRowsInsertedBracket()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");
        auto *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel");

        // Drive via direct `AppendBatch` so the batch boundary is
        // well-defined and the only `rowsInserted` emission is ours.
        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        const QSignalSpy aboutToInsertSpy(filterModel, &QAbstractItemModel::rowsAboutToBeInserted);
        QSignalSpy insertedSpy(filterModel, &QAbstractItemModel::rowsInserted);
        QVERIFY(aboutToInsertSpy.isValid());
        QVERIFY(insertedSpy.isValid());

        constexpr int BATCH_SIZE = 100;
        loglib::KeyIndex &keys = model->Table().Keys();
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("msg");
            batch.lines.reserve(BATCH_SIZE);
            for (int i = 0; i < BATCH_SIZE; ++i)
            {
                std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
                values.emplace_back(keys.GetOrInsert("msg"), loglib::LogValue(std::string("msg-") + std::to_string(i)));
                batch.lines.emplace_back(std::move(values), *sourcePtr, static_cast<size_t>(i));
            }
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        QCOMPARE(filterModel->rowCount(), BATCH_SIZE);

        // One bulk bracket, not BATCH_SIZE pairs.
        QCOMPARE(aboutToInsertSpy.count(), 1);
        QCOMPARE(insertedSpy.count(), 1);

        const auto args = insertedSpy.takeFirst();
        QCOMPARE(args.at(1).toInt(), 0);
        QCOMPARE(args.at(2).toInt(), BATCH_SIZE - 1);

        // Reverse index must be consistent: `mapToSource` ->
        // `mapFromSource` round-trips for every row.
        for (int proxyRow = 0; proxyRow < BATCH_SIZE; ++proxyRow)
        {
            const QModelIndex proxyIdx = filterModel->index(proxyRow, 0);
            const QModelIndex sourceIdx = filterModel->mapToSource(proxyIdx);
            QVERIFY2(
                sourceIdx.isValid(),
                qPrintable(QStringLiteral("proxy row %1 must map to a valid source index").arg(proxyRow))
            );
            const QModelIndex roundTrip = filterModel->mapFromSource(sourceIdx);
            QVERIFY2(
                roundTrip.isValid() && roundTrip.row() == proxyRow,
                qPrintable(QStringLiteral("proxy row %1 must round-trip through mapFromSource (got %2)")
                               .arg(proxyRow)
                               .arg(roundTrip.isValid() ? roundTrip.row() : -1))
            );
        }

        model->EndStreaming(false);
    }
};

QTEST_MAIN(LogModelWindowTest)
#include "log_model_window_test.moc"
