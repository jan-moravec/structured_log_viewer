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
#include "dialogs/record_details_window.hpp"
#include "dialogs/regex_templates_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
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
#include "test_services.hpp"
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
#include <loglib/core/key_index.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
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
#include <cstdint>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class RecordDetailsWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // RecordDetails Copy as key/value: the anchor note (when
    // non-empty) rides at the top of the copied payload as a
    // synthetic `anchor.note` line.
    void TestRecordDetailsCopyAsKeyValueIncludesAnchorNote()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 2, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 2);

        const auto key0 = model->Anchors().KeyOf(0);
        QVERIFY(key0.has_value());
        anchors->SetAnchor(*key0, 2);
        anchors->SetAnchorNote(*key0, std::string{"anchor-tag-42"});
        QCoreApplication::processEvents();

        // Build the content directly (avoids the RecordDetailsDock's
        // visibility gating and matches what the widget snapshot
        // would carry).
        const RecordDetailsContent content = BuildRecordDetailsContent(*model, 0);
        QVERIFY(content.valid);
        QVERIFY(content.anchorColorIndex.has_value());
        QCOMPARE(*content.anchorColorIndex, std::uint8_t{2});
        QCOMPARE(content.anchorNote, QStringLiteral("anchor-tag-42"));

        // Drive the copy path through the actual widget so the
        // clipboard layout is exercised end-to-end.
        RecordDetailsWidget widget(TestRemembered());
        widget.SetContent(content);
        QClipboard *clipboard = QApplication::clipboard();
        clipboard->clear();
        auto *copyBtn = widget.findChild<QPushButton *>(QStringLiteral("copyKeyValueButton"));
        QVERIFY(copyBtn != nullptr);
        emit copyBtn->clicked();
        QCoreApplication::processEvents();

        const QString copied = clipboard->text();
        QVERIFY2(
            copied.startsWith(QStringLiteral("anchor.note: anchor-tag-42")),
            qPrintable(QStringLiteral("expected anchor.note prefix, got: %1").arg(copied.left(100)))
        );

        // Un-anchored row: no anchor.note line is emitted.
        const RecordDetailsContent unanchored = BuildRecordDetailsContent(*model, 1);
        QVERIFY(unanchored.valid);
        QVERIFY(!unanchored.anchorColorIndex.has_value());
        widget.SetContent(unanchored);
        clipboard->clear();
        emit copyBtn->clicked();
        QCoreApplication::processEvents();
        QVERIFY(!clipboard->text().contains(QStringLiteral("anchor.note")));

        anchors->ClearAll();
        QCoreApplication::processEvents();
        model->EndStreaming(false);
    }

    // The RecordDetailsWidget's anchor-note subline is rendered as
    // plain text so a user-typed `<b>...</b>` reads literally
    // instead of being interpreted as HTML markup by QLabel's
    // default `Qt::AutoText` format.
    void TestRecordDetailsAnchorNoteRendersPlainText()
    {
        // Build a synthetic content with anchor markup and verify
        // that the label's textFormat forces plain text -- this
        // guards the fix against a future refactor that omits the
        // `setTextFormat` call.
        RecordDetailsWidget widget(TestRemembered());
        RecordDetailsContent content;
        content.valid = true;
        content.summary = QStringLiteral("row summary");
        content.anchorColorIndex = std::uint8_t{2};
        content.anchorNote = QStringLiteral("<b>customer 42</b> & friends");
        widget.SetContent(content);

        auto *noteLabel = widget.findChild<QLabel *>(QStringLiteral("anchorNoteLabel"));
        QVERIFY2(noteLabel != nullptr, "RecordDetailWidget must expose an anchorNoteLabel");
        // `isHidden()` rather than `isVisible()` because the widget
        // is never `show()`n in this test; the assertion is that
        // `PopulateUi` did not explicitly hide the label.
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(!noteLabel->isHidden(), "anchor-note label must be shown when the pinned row is anchored");
        QCOMPARE(noteLabel->textFormat(), Qt::PlainText);
        QVERIFY2(
            noteLabel->text().contains(QStringLiteral("<b>customer 42</b>")),
            qPrintable(QStringLiteral("expected literal `<b>` in label text, got: %1").arg(noteLabel->text()))
        );
    }

    // `RecordDetailsDock` subscribes directly to `AnchorManager`
    // signals so a note edit while a row is pinned refreshes the
    // subline live. Without this the `IsStyleOnlyRoleChange` filter
    // on the `dataChanged` path would swallow the update (the model
    // emits only `Background`/`Foreground`/`ToolTip` roles for
    // anchor mutations, all treated as style-only).
    void TestRecordDetailsDockLiveUpdateOnAnchorNoteEdit()
    {
        auto *anchors = mWindow->ActiveSession()->Anchors();
        QVERIFY(anchors != nullptr);
        auto *model = mWindow->ActiveSession()->Model();
        auto *dock = mWindow->findChild<RecordDetailsDock *>();
        QVERIFY(dock != nullptr);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(*model);
        QtStreamingLogSink *sink = model->Sink();
        QVERIFY(sink != nullptr);
        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 2, true));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 2);

        // Force the dock visible so the subscription's
        // `IsVisibleForRefresh()` gate passes on offscreen QPA.
        emit dock->visibilityChanged(true);

        const auto key0 = model->Anchors().KeyOf(0);
        QVERIFY(key0.has_value());
        anchors->SetAnchor(*key0, 3);
        // Pin the anchored row and verify the initial "anchored,
        // no note" state renders as "Anchored" (empty-note path).
        dock->ShowSourceRow(0);
        QCoreApplication::processEvents();
        auto *widget = dock->findChild<RecordDetailsWidget *>();
        QVERIFY(widget != nullptr);
        auto *noteLabel = widget->findChild<QLabel *>(QStringLiteral("anchorNoteLabel"));
        QVERIFY(noteLabel != nullptr);
        // Use `!isHidden()` (rather than `isVisible()`) because the
        // dock's ancestor chain isn't realised under offscreen QPA
        // -- `isVisible()` requires the whole ancestor chain to be
        // showing, `!isHidden()` reflects only the explicit
        // hide/show state driven by `PopulateUi`.
        QVERIFY(!noteLabel->isHidden());
        QCOMPARE(noteLabel->text(), QStringLiteral("Anchored"));

        // Edit the note through the manager (mirrors what the
        // AnchorsDock inline editor and the F4 shortcut do). The
        // dock must refresh live -- no user re-selection required.
        QVERIFY(anchors->SetAnchorNote(*key0, std::string{"customer report"}));
        QCoreApplication::processEvents();
        QCOMPARE(noteLabel->text(), QStringLiteral("Anchor: customer report"));

        // Clearing the anchor drops the subline. Same `isHidden()`
        // rationale as above.
        QVERIFY(anchors->RemoveAnchor(*key0));
        QCoreApplication::processEvents();
        QVERIFY2(noteLabel->isHidden(), "unanchoring the pinned row must hide the anchor-note subline");

        anchors->ClearAll();
        QCoreApplication::processEvents();
        model->EndStreaming(false);
    }

    // `IsStyleOnlyRoleChange` is the helper the find cache and
    // record-detail dock use to ignore theme-refresh emits. Lock
    // the contract so a future role addition can't silently flip a
    // value-affecting role into the "ignore" set.
    void TestIsStyleOnlyRoleChangeContract()
    {
        QVERIFY2(
            !LogModel::IsStyleOnlyRoleChange({}),
            "empty roles list is the 'I don't know' sentinel; must conservatively refresh"
        );
        QVERIFY(LogModel::IsStyleOnlyRoleChange({Qt::BackgroundRole}));
        QVERIFY(LogModel::IsStyleOnlyRoleChange({Qt::ForegroundRole}));
        QVERIFY(LogModel::IsStyleOnlyRoleChange({Qt::FontRole}));
        QVERIFY(LogModel::IsStyleOnlyRoleChange({Qt::DecorationRole}));
        QVERIFY2(
            LogModel::IsStyleOnlyRoleChange({Qt::ToolTipRole}),
            "ToolTipRole flips with `SetShowLevelIcons` (level-icon mode) and with anchor note "
            "edits; receivers that care about note text must subscribe to `AnchorManager` "
            "directly rather than the `dataChanged` path (see `RecordDetailsDock`)"
        );
        QVERIFY(LogModel::IsStyleOnlyRoleChange({Qt::BackgroundRole, Qt::ForegroundRole, Qt::FontRole}));
        QVERIFY(LogModel::IsStyleOnlyRoleChange({Qt::DecorationRole, Qt::ToolTipRole}));
        QVERIFY2(!LogModel::IsStyleOnlyRoleChange({Qt::DisplayRole}), "DisplayRole change must trigger a refresh");
        QVERIFY2(!LogModel::IsStyleOnlyRoleChange({Qt::EditRole}), "EditRole change must trigger a refresh");
        QVERIFY2(
            !LogModel::IsStyleOnlyRoleChange({Qt::BackgroundRole, Qt::DisplayRole}),
            "mixed list with at least one value-role must trigger a refresh"
        );
        QVERIFY2(
            !LogModel::IsStyleOnlyRoleChange({Qt::ToolTipRole, Qt::DisplayRole}),
            "tooltip + display still has a value-role; must refresh"
        );
    }

    // Basic shape: summary mentions row number, every column lands in
    // `fields`, raw JSON is single-line, formatted JSON is indented.
    void TestBuildRecordDetailsContentBasic()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"timestamp": "2025-01-15T12:34:56Z", "level": "info", "message": "hello"})"),
                QStringLiteral(R"({"timestamp": "2025-01-15T12:34:57Z", "level": "error", "message": "boom"})"),
            }
        );
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 2);

        const int levelCol = ColumnByHeader(*run.model, QStringLiteral("level"));
        const int messageCol = ColumnByHeader(*run.model, QStringLiteral("message"));
        QVERIFY(levelCol >= 0);
        QVERIFY(messageCol >= 0);

        const RecordDetailsContent row1 = BuildRecordDetailsContent(*run.model, 1);
        QVERIFY2(row1.valid, "row 1 must produce a valid content");
        QVERIFY2(row1.summary.contains(QStringLiteral("Row 2")), qPrintable(row1.summary));
        // Time column present -> summary appends the formatted value
        // after a middle-dot.
        QVERIFY2(row1.summary.contains(QStringLiteral("\u00B7")), qPrintable(row1.summary));

        QCOMPARE(row1.fields.size(), static_cast<qsizetype>(run.model->Layout().Columns().size()));
        // Look up by header -- column order from the streaming path is
        // insertion-driven.
        bool sawLevel = false;
        bool sawMessage = false;
        for (const auto &pair : row1.fields)
        {
            if (pair.first == QStringLiteral("level"))
            {
                QCOMPARE(pair.second, QStringLiteral("error"));
                sawLevel = true;
            }
            else if (pair.first == QStringLiteral("message"))
            {
                QCOMPARE(pair.second, QStringLiteral("boom"));
                sawMessage = true;
            }
        }
        QVERIFY(sawLevel);
        QVERIFY(sawMessage);

        // `rawJson` is the on-disk bytes -- single line, no indenting.
        QVERIFY2(
            !row1.rawJson.contains(QLatin1Char('\n')), "raw JSON must reflect on-disk bytes (no inserted indentation)"
        );
        QVERIFY(row1.rawJson.contains(QStringLiteral("\"message\"")));
        QVERIFY(row1.rawJson.contains(QStringLiteral("\"boom\"")));
        // `formattedJson` is pretty-printed -- multi-line, same keys.
        QVERIFY2(row1.formattedJson.contains(QLatin1Char('\n')), "formatted JSON must be indented");
        QVERIFY(row1.formattedJson.contains(QStringLiteral("\"message\"")));
        QVERIFY(row1.formattedJson.contains(QStringLiteral("\"boom\"")));
    }

    // Out-of-range rows produce an invalid placeholder, not a crash.
    void TestBuildRecordDetailsContentOutOfRange()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"a": 1})"),
            }
        );
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 1);

        const RecordDetailsContent negative = BuildRecordDetailsContent(*run.model, -1);
        QVERIFY2(!negative.valid, "negative row must produce a placeholder");
        QVERIFY(!negative.placeholderText.isEmpty());

        const RecordDetailsContent past = BuildRecordDetailsContent(*run.model, 42);
        QVERIFY2(!past.valid, "out-of-range row must produce a placeholder");
        QVERIFY(!past.placeholderText.isEmpty());
    }

    // Huge lines: `formattedJson` is capped (so the UI doesn't stall)
    // and carries a truncation footer, while `rawJson` keeps every
    // on-disk byte so "Copy Raw JSON" stays complete.
    void TestBuildRecordDetailsContentFormattedJsonTruncatesHugeInput()
    {
        // 300 KB > 256 KB display cap, ASCII so byte count == char count.
        constexpr int FILLER_BYTES = 300 * 1024;
        const QString filler(FILLER_BYTES, QLatin1Char('A'));
        const QString hugeLine = QStringLiteral("{\"k\": \"") + filler + QStringLiteral("\"}");
        const TempJsonFile fixture(QStringList{hugeLine});
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QCOMPARE(run.model->rowCount(), 1);

        const RecordDetailsContent content = BuildRecordDetailsContent(*run.model, 0);
        QVERIFY2(content.valid, "huge-but-valid line must still produce a valid content");

        // `rawJson` is the clipboard payload -- must not be truncated.
        // The envelope (`{"k": "..."}`) adds a few bytes, so lower-bound.
        QVERIFY2(
            content.rawJson.size() >= FILLER_BYTES,
            qPrintable(QStringLiteral("rawJson must keep the full on-disk bytes; got %1 chars, expected >= %2")
                           .arg(content.rawJson.size())
                           .arg(FILLER_BYTES))
        );

        // `formattedJson` (what the edit renders) must be bounded. The
        // cap constant lives in the widget TU so we just bound to "well
        // under the full input" to stay robust to footer text length.
        QVERIFY2(
            content.formattedJson.size() < FILLER_BYTES * 9 / 10,
            qPrintable(QStringLiteral("formattedJson must be capped; got %1 chars").arg(content.formattedJson.size()))
        );
        QVERIFY2(
            content.formattedJson.contains(QStringLiteral("truncated")),
            "formattedJson must carry a truncation footer so users know about Copy Raw JSON"
        );
        QVERIFY2(
            content.formattedJson.contains(QStringLiteral("Copy Raw JSON")),
            "truncation footer must mention the Copy Raw JSON button so users have a clear next step"
        );
    }

    // Valid content renders into the table and raw edit; placeholder
    // content hides the table and shows the placeholder label.
    void TestRecordDetailsWidgetRenderingAndPlaceholder()
    {
        RecordDetailsWidget widget(TestRemembered());

        RecordDetailsContent content;
        content.valid = true;
        content.summary = QStringLiteral("Row 1");
        content.fields.append({QStringLiteral("level"), QStringLiteral("info")});
        content.fields.append({QStringLiteral("message"), QStringLiteral("hello")});
        content.rawJson = QStringLiteral(R"({"level": "info", "message": "hello"})");
        content.formattedJson = QStringLiteral("{\n  \"level\": \"info\",\n  \"message\": \"hello\"\n}");
        widget.SetContent(content);

        const auto *table = widget.findChild<QTableWidget *>();
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("level"));
        QCOMPARE(table->item(0, 1)->text(), QStringLiteral("info"));
        QCOMPARE(table->item(1, 0)->text(), QStringLiteral("message"));
        QCOMPARE(table->item(1, 1)->text(), QStringLiteral("hello"));
        // `isHidden()` reflects the explicit-hide state; the offscreen
        // QPA never realises the parent, so `isVisible()` would lie.
        QVERIFY2(!table->isHidden(), "fields table must be explicitly shown when content is valid");

        // The edit shows the *formatted* JSON, not the compact bytes.
        const auto *rawEdit = widget.findChild<QPlainTextEdit *>();
        QVERIFY(rawEdit != nullptr);
        QCOMPARE(rawEdit->toPlainText(), content.formattedJson);

        // Switch to placeholder: table hidden, placeholder label shown.
        RecordDetailsContent placeholder;
        placeholder.valid = false;
        placeholder.placeholderText = QStringLiteral("Nothing to see here");
        widget.SetContent(placeholder);
        QCOMPARE(table->rowCount(), 0);
        QCOMPARE(rawEdit->toPlainText(), QString());

        // Snapshot windows hide the "Open in new window" button.
        const auto *popOutButton = widget.findChild<QPushButton *>(QStringLiteral("openInNewWindowButton"));
        QVERIFY(popOutButton != nullptr);
        QVERIFY(popOutButton->isVisibleTo(&widget));
        widget.SetOpenInNewWindowVisible(false);
        QVERIFY(!popOutButton->isVisibleTo(&widget));
    }

    /** The panel beside the table is narrow, and the window for one record is wide. */
    void TestRecordDetailsButtonsWrapInANarrowPanel()
    {
        RecordDetailsWidget widget(TestRemembered());
        RecordDetailsContent content;
        content.valid = true;
        content.summary = QStringLiteral("Row 1 \u00B7 2026-01-01 10:00:00.000 \u00B7 a longer summary of this record");
        widget.SetContent(content);
        const auto areaOf = [&widget](const char *name) {
            return widget.findChild<QPushButton *>(QString::fromLatin1(name))->geometry();
        };
        widget.resize(900, 600);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget));
        QCOMPARE(areaOf("copyJsonButton").top(), areaOf("openInNewWindowButton").top());
        const int oneRow = areaOf("openInNewWindowButton").right() - areaOf("copyJsonButton").left();

        widget.resize(widget.minimumSizeHint().width(), 600);
        QCoreApplication::processEvents();
        QVERIFY(widget.width() < oneRow);
        const QList<QRect> areas{
            areaOf("copyJsonButton"),
            areaOf("copyKeyValueButton"),
            areaOf("openInNewWindowButton"),
        };
        QVERIFY(areas.last().top() > areas.first().bottom());
        for (const QRect &area : areas)
        {
            QVERIFY(widget.rect().contains(area));
            QCOMPARE(std::ranges::count_if(areas, [&area](const QRect &other) { return other.intersects(area); }), 1);
        }
    }

    // "Copy Raw JSON" pushes the compact on-disk bytes, not the
    // pretty-printed display text.
    void TestRecordDetailsWidgetCopyRawJsonPushesRawBytes()
    {
        RecordDetailsWidget widget(TestRemembered());

        RecordDetailsContent content;
        content.valid = true;
        content.summary = QStringLiteral("Row 1");
        content.fields.append({QStringLiteral("k"), QStringLiteral("v")});
        content.rawJson = QStringLiteral(R"({"k": "v"})");
        content.formattedJson = QStringLiteral("{\n  \"k\": \"v\"\n}");
        widget.SetContent(content);

        QClipboard *clipboard = QApplication::clipboard();
        QVERIFY(clipboard != nullptr);
        clipboard->clear();

        auto *copyButton = widget.findChild<QPushButton *>(QStringLiteral("copyJsonButton"));
        QVERIFY(copyButton != nullptr);

        const QString pasted = ClickAndReadClipboardWithRetry(clipboard, copyButton, content.rawJson);
        QCOMPARE(pasted, content.rawJson);
        QVERIFY2(
            !pasted.contains(QLatin1Char('\n')),
            "Copy Raw JSON must push the compact on-disk bytes, not the formatted display text"
        );
    }

    // "Copy as key/value" writes one `header: value` line per field.
    void TestRecordDetailsWidgetCopyAsKeyValuePushesPairs()
    {
        RecordDetailsWidget widget(TestRemembered());

        RecordDetailsContent content;
        content.valid = true;
        content.summary = QStringLiteral("Row 1");
        content.fields.append({QStringLiteral("level"), QStringLiteral("info")});
        content.fields.append({QStringLiteral("message"), QStringLiteral("hello world")});
        content.fields.append({QStringLiteral("count"), QStringLiteral("42")});
        widget.SetContent(content);

        QClipboard *clipboard = QApplication::clipboard();
        QVERIFY(clipboard != nullptr);
        clipboard->clear();

        auto *copyButton = widget.findChild<QPushButton *>(QStringLiteral("copyKeyValueButton"));
        QVERIFY(copyButton != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
        QVERIFY(copyButton->isEnabled());

        const QString expected = QStringLiteral("level: info\nmessage: hello world\ncount: 42");
        const QString pasted = ClickAndReadClipboardWithRetry(clipboard, copyButton, expected);
        QCOMPARE(pasted, expected);
    }

    // "Copy Raw JSON" stays disabled when `rawJson` is empty (e.g.
    // pinned-but-evicted line). The check box for the raw JSON also disables and retitles.
    void TestRecordDetailsWidgetCopyRawJsonDisabledForEmptyRaw()
    {
        RecordDetailsWidget widget(TestRemembered());

        RecordDetailsContent content;
        content.valid = true;
        content.summary = QStringLiteral("Row 1");
        content.fields.append({QStringLiteral("k"), QStringLiteral("v")});
        // Empty `rawJson` (eviction / parse failure with empty bytes).
        content.rawJson = QString();
        content.formattedJson = QString();
        widget.SetContent(content);

        const auto *rawButton = widget.findChild<QPushButton *>(QStringLiteral("copyJsonButton"));
        const auto *kvButton = widget.findChild<QPushButton *>(QStringLiteral("copyKeyValueButton"));
        QVERIFY(rawButton != nullptr);
        QVERIFY(kvButton != nullptr);
        QVERIFY2(!rawButton->isEnabled(), "Copy Raw JSON must be disabled when there's no raw text");
        QVERIFY2(kvButton->isEnabled(), "Copy as key/value stays enabled -- it reads from the fields, not raw bytes");

        // The check box is disabled and retitled when there are no bytes;
        // a follow-up `SetContent` with bytes must restore both.
        const auto *showRaw = widget.findChild<QCheckBox *>(QStringLiteral("showRawJsonCheckBox"));
        QVERIFY(showRaw != nullptr);
        QVERIFY2(!showRaw->isEnabled(), "Show Raw JSON must be disabled when no raw bytes are available");
        QVERIFY2(showRaw->text().contains(QStringLiteral("unavailable")), qPrintable(showRaw->text()));

        RecordDetailsContent withRaw;
        withRaw.valid = true;
        withRaw.summary = QStringLiteral("Row 1");
        withRaw.fields.append({QStringLiteral("k"), QStringLiteral("v")});
        withRaw.rawJson = QStringLiteral(R"({"k": "v"})");
        withRaw.formattedJson = QStringLiteral("{\n  \"k\": \"v\"\n}");
        widget.SetContent(withRaw);
        QVERIFY2(showRaw->isEnabled(), "Show Raw JSON must re-enable when raw bytes arrive");
        QVERIFY2(!showRaw->text().contains(QStringLiteral("unavailable")), qPrintable(showRaw->text()));
    }

    // "Copy as key/value" escapes embedded newlines / tabs / backslashes
    // C-style so each field still lands on one line.
    void TestRecordDetailsWidgetCopyAsKeyValueEscapesSpecialChars()
    {
        RecordDetailsWidget widget(TestRemembered());

        RecordDetailsContent content;
        content.valid = true;
        content.summary = QStringLiteral("Row 1");
        content.fields.append({QStringLiteral("multiline"), QStringLiteral("line1\nline2\r\nline3")});
        content.fields.append({QStringLiteral("tabbed"), QStringLiteral("col1\tcol2")});
        content.fields.append({QStringLiteral("backslashed"), QStringLiteral(R"(C:\path\to\file)")});
        content.fields.append({QStringLiteral("plain"), QStringLiteral("ok")});
        widget.SetContent(content);

        QClipboard *clipboard = QApplication::clipboard();
        QVERIFY(clipboard != nullptr);
        clipboard->clear();

        const QString pasted = ClickAndReadClipboardWithRetry(
            clipboard,
            widget.findChild<QPushButton *>(QStringLiteral("copyKeyValueButton")),
            QStringLiteral("multiline: line1\\nline2")
        );
        const QStringList lines = pasted.split(QLatin1Char('\n'));
        // One line per field; no real newline mid-entry.
        QCOMPARE(lines.size(), content.fields.size());
        QCOMPARE(lines[0], QStringLiteral("multiline: line1\\nline2\\r\\nline3"));
        QCOMPARE(lines[1], QStringLiteral("tabbed: col1\\tcol2"));
        QCOMPARE(lines[2], QStringLiteral("backslashed: C:\\\\path\\\\to\\\\file"));
        QCOMPARE(lines[3], QStringLiteral("plain: ok"));
    }

    // Header-side companion: newlines / tabs / backslashes in keys
    // are escaped too, so a newline-bearing key doesn't split a
    // field across two output lines.
    void TestRecordDetailsWidgetCopyAsKeyValueEscapesHeaderSpecialChars()
    {
        RecordDetailsWidget widget(TestRemembered());

        RecordDetailsContent content;
        content.valid = true;
        content.summary = QStringLiteral("Row 1");
        content.fields.append({QStringLiteral("key\nwith\nnewlines"), QStringLiteral("v")});
        content.fields.append({QStringLiteral("key\twith\ttabs"), QStringLiteral("v")});
        content.fields.append({QStringLiteral("back\\slash"), QStringLiteral("v")});
        widget.SetContent(content);

        QClipboard *clipboard = QApplication::clipboard();
        QVERIFY(clipboard != nullptr);
        clipboard->clear();

        const QString pasted = ClickAndReadClipboardWithRetry(
            clipboard,
            widget.findChild<QPushButton *>(QStringLiteral("copyKeyValueButton")),
            QStringLiteral("key\\nwith\\nnewlines: v")
        );
        const QStringList lines = pasted.split(QLatin1Char('\n'));
        QCOMPARE(lines.size(), content.fields.size());
        QCOMPARE(lines[0], QStringLiteral("key\\nwith\\nnewlines: v"));
        QCOMPARE(lines[1], QStringLiteral("key\\twith\\ttabs: v"));
        QCOMPARE(lines[2], QStringLiteral("back\\\\slash: v"));
    }

    void TestRecordDetailsDockRendersMultilineMessage()
    {
        const QTemporaryDir tmp;
        QVERIFY2(tmp.isValid(), "temp dir must be creatable");
        const QString fixturePath = tmp.filePath(QStringLiteral("multiline_detail.log"));
        {
            std::ofstream stream(fixturePath.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture file must be openable");
            stream << "level=error msg=boom\n"
                      "\tframe A\n"
                      "\tframe B\n";
        }

        const StreamingRun run = RunStreamingLogfmt(fixturePath);
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.model->rowCount(), 1);

        const RecordDetailsContent content = BuildRecordDetailsContent(*run.model, 0);
        QVERIFY(content.valid);

        QString msgValue;
        for (const auto &field : content.fields)
        {
            if (field.first == QStringLiteral("msg"))
            {
                msgValue = field.second;
                break;
            }
        }
        QVERIFY2(!msgValue.isEmpty(), "record detail must surface the msg field for a multi-line record");
        QVERIFY2(msgValue.contains(QStringLiteral("boom")), qPrintable(msgValue));
        QVERIFY2(msgValue.contains(QStringLiteral("frame A")), qPrintable(msgValue));
        QVERIFY2(msgValue.contains(QStringLiteral("frame B")), qPrintable(msgValue));
    }

    // Empty values render a muted em-dash with the
    // `RECORD_DETAILS_EMPTY_PLACEHOLDER_ROLE` flag set; a literal
    // em-dash value stays distinguishable because the flag is unset.
    void TestRecordDetailsWidgetEmptyValuePlaceholderUsesEmDashAndFlag()
    {
        RecordDetailsWidget widget(TestRemembered());

        RecordDetailsContent content;
        content.valid = true;
        content.summary = QStringLiteral("Row 1");
        content.fields.append({QStringLiteral("present"), QStringLiteral("hello")});
        content.fields.append({QStringLiteral("absent"), QString()});
        // Literal em-dash value: same glyph, but role flag must be off.
        content.fields.append({QStringLiteral("dashy"), QStringLiteral("\u2014")});
        widget.SetContent(content);

        const auto *table = widget.findChild<QTableWidget *>();
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 3);

        // Real value: no placeholder flag.
        QCOMPARE(table->item(0, 1)->text(), QStringLiteral("hello"));
        QVERIFY2(
            !table->item(0, 1)->data(RECORD_DETAILS_EMPTY_PLACEHOLDER_ROLE).toBool(),
            "Real value must not be flagged as the empty-value placeholder"
        );

        // Synthetic empty: em-dash text, flagged, italicised.
        QCOMPARE(table->item(1, 1)->text(), QStringLiteral("\u2014"));
        QVERIFY2(
            table->item(1, 1)->data(RECORD_DETAILS_EMPTY_PLACEHOLDER_ROLE).toBool(),
            "Synthetic placeholder must carry the empty-value role flag"
        );
        QVERIFY2(
            table->item(1, 1)->font().italic(), "Synthetic placeholder must render italic so it reads as 'no value'"
        );
        QVERIFY2(
            !table->item(1, 1)->toolTip().isEmpty(),
            "Synthetic placeholder must carry a tooltip explaining the empty value"
        );

        // Literal em-dash: same text but NOT flagged, NOT italic.
        QCOMPARE(table->item(2, 1)->text(), QStringLiteral("\u2014"));
        QVERIFY2(
            !table->item(2, 1)->data(RECORD_DETAILS_EMPTY_PLACEHOLDER_ROLE).toBool(),
            "Literal em-dash value must not be flagged as the empty-value placeholder"
        );
        QVERIFY2(
            !table->item(2, 1)->font().italic(),
            "Literal em-dash value must not render italic -- italic is the placeholder discriminator"
        );
    }

    // Recycled placeholder cells must clear the role flag, tooltip,
    // italic font, and muted foreground when re-bound to a real value.
    void TestRecordDetailsWidgetReusedCellClearsPlaceholderState()
    {
        RecordDetailsWidget widget(TestRemembered());

        RecordDetailsContent withEmpty;
        withEmpty.valid = true;
        withEmpty.summary = QStringLiteral("Row 1");
        withEmpty.fields.append({QStringLiteral("k"), QString()});
        widget.SetContent(withEmpty);

        const auto *table = widget.findChild<QTableWidget *>();
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 1);
        const QTableWidgetItem *valueItem = table->item(0, 1);
        QVERIFY(valueItem != nullptr);
        // Placeholder state is in effect.
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage)
        QVERIFY(valueItem->data(RECORD_DETAILS_EMPTY_PLACEHOLDER_ROLE).toBool());
        QVERIFY(valueItem->font().italic());
        // NOLINTEND(clang-analyzer-core.CallAndMessage)

        // Refresh with a real value at the same row index. Item is
        // recycled; every placeholder property must be cleared.
        RecordDetailsContent withReal;
        withReal.valid = true;
        withReal.summary = QStringLiteral("Row 1");
        withReal.fields.append({QStringLiteral("k"), QStringLiteral("hello")});
        widget.SetContent(withReal);

        QCOMPARE(table->rowCount(), 1);
        valueItem = table->item(0, 1);
        QVERIFY(valueItem != nullptr);
        QCOMPARE(valueItem->text(), QStringLiteral("hello"));
        QVERIFY2(
            !valueItem->data(RECORD_DETAILS_EMPTY_PLACEHOLDER_ROLE).toBool(),
            "Recycled cell must not carry the placeholder role flag for a real value"
        );
        QVERIFY2(!valueItem->font().italic(), "Recycled cell must drop the italic placeholder font for a real value");
        QVERIFY2(valueItem->toolTip().isEmpty(), "Recycled cell must drop the placeholder tooltip");
    }

    // Ctrl+C inside the fields table coalesces multi-range selections
    // into one (key, value)-ordered line per row, even when Ctrl-click
    // order would otherwise interleave cells or duplicate rows.
    void TestRecordDetailsWidgetFieldsTableCopyCoalescesMultiRanges()
    {
        RecordDetailsWidget widget(TestRemembered());

        RecordDetailsContent content;
        content.valid = true;
        content.summary = QStringLiteral("Row 1");
        content.fields.append({QStringLiteral("alpha"), QStringLiteral("1")});
        content.fields.append({QStringLiteral("beta"), QStringLiteral("2")});
        content.fields.append({QStringLiteral("gamma"), QStringLiteral("3")});
        widget.SetContent(content);

        auto *table = widget.findChild<QTableWidget *>();
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 3);

        // Three discontiguous Ctrl-clicks in click order:
        //   (0, value), (2, key), (0, key)
        // The coalescer must merge the two row-0 picks and emit key
        // before value, regardless of click sequence.
        // `setSelected(true)` accumulates without needing real clicks
        // (which are flaky under offscreen QPA).
        table->clearSelection();
        table->item(0, 1)->setSelected(true);
        table->item(2, 0)->setSelected(true);
        table->item(0, 0)->setSelected(true);

        QClipboard *clipboard = QApplication::clipboard();
        QVERIFY(clipboard != nullptr);
        clipboard->clear();

        // Invoke the slot via the meta-object; real Ctrl+C goes
        // through a `QShortcut` whose activation under offscreen QPA
        // depends on focus state we can't set reliably.
        const QString pasted = InvokeAndReadClipboardWithRetry(
            clipboard, &widget, "CopyFieldsSelectionToClipboard", QStringLiteral("alpha\t1")
        );
        QVERIFY2(!pasted.isEmpty(), "CopyFieldsSelectionToClipboard must be reachable via the meta-object");
        const QStringList lines = pasted.split(QLatin1Char('\n'));
        // Two rows: 0 (both columns), 2 (key only). Row 1 wasn't picked.
        QCOMPARE(lines.size(), 2);
        QCOMPARE(lines[0], QStringLiteral("alpha\t1"));
        QCOMPARE(lines[1], QStringLiteral("gamma"));
    }

    // `ShowSourceRow` pins, `Clear` resets; out-of-range rows fall back
    // to the placeholder without crashing.
    void TestRecordDetailsDockPinAndClear()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "alpha"})"),
                QStringLiteral(R"({"k": "beta"})"),
            }
        );
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.model->rowCount(), 2);

        RecordDetailsDock dock(TestRemembered());
        dock.Bind(apptest_support::BindContextForModel(run.model.get()));
        QCOMPARE(dock.CurrentSourceRow(), -1);

        dock.ShowSourceRow(0);
        QCOMPARE(dock.CurrentSourceRow(), 0);
        QVERIFY(dock.Widget()->Content().valid);
        bool sawAlpha = false;
        for (const auto &pair : dock.Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("k") && pair.second == QStringLiteral("alpha"))
            {
                sawAlpha = true;
            }
        }
        QVERIFY(sawAlpha);

        dock.ShowSourceRow(1);
        QCOMPARE(dock.CurrentSourceRow(), 1);
        bool sawBeta = false;
        for (const auto &pair : dock.Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("k") && pair.second == QStringLiteral("beta"))
            {
                sawBeta = true;
            }
        }
        QVERIFY(sawBeta);

        dock.ShowSourceRow(-1);
        QCOMPARE(dock.CurrentSourceRow(), -1);
        QVERIFY(!dock.Widget()->Content().valid);

        // Out-of-range falls back to placeholder.
        dock.ShowSourceRow(0);
        QCOMPARE(dock.CurrentSourceRow(), 0);
        dock.ShowSourceRow(42);
        QCOMPARE(dock.CurrentSourceRow(), -1);
        QVERIFY(!dock.Widget()->Content().valid);
    }

    // A snapshot window keeps rendering after its `LogModel` is gone;
    // the content was deep-copied at construction.
    void TestRecordDetailsWindowSnapshotSurvivesModelDestruction()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"msg": "snapshot me"})"),
            }
        );
        RecordDetailsContent snapshot;
        {
            const StreamingRun run = RunStreaming(fixture.Path());
            QCOMPARE(run.model->rowCount(), 1);
            snapshot = BuildRecordDetailsContent(*run.model, 0);
            QVERIFY(snapshot.valid);
            // `run` goes out of scope here, destroying the model.
        }
        // `Qt::WA_DeleteOnClose`; QPointer lets us safely close at end.
        // Explicit `delete` below: the WA_DeleteOnClose-via-close() path
        // leaves the orphan top-level widget alive across the next test's
        // MainWindow construction on the ubuntu-22.04 / Qt 6.8.3 release
        // runner, and a still-alive sibling top-level (no parent) trips
        // Qt's internal QWidget-list traversal inside the next test's
        // setup.
        // The analyzer cannot prove the `QScopeGuard`-driven delete
        // runs; suppress the warning across the body with a matching
        // end-marker at the closing brace.
        // NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks)
        QPointer<RecordDetailsWindow> window = new RecordDetailsWindow(snapshot, TestRemembered());
        const QScopeGuard cleanup([&] {
            if (!window.isNull())
            {
                delete window.data();
            }
        });

        const RecordDetailsContent &shown = window->findChild<RecordDetailsWidget *>()->Content();
        QVERIFY(shown.valid);
        QCOMPARE(shown.fields.size(), snapshot.fields.size());
        bool sawMsg = false;
        for (const auto &pair : shown.fields)
        {
            if (pair.first == QStringLiteral("msg") && pair.second == QStringLiteral("snapshot me"))
            {
                sawMsg = true;
            }
        }
        QVERIFY(sawMsg);
        // Pop-outs hide their own "Open in new window" button.
        const QPushButton *popOutButton = window->findChild<RecordDetailsWidget *>()->findChild<QPushButton *>(
            QStringLiteral("openInNewWindowButton")
        );
        QVERIFY(popOutButton != nullptr);
        QVERIFY(!popOutButton->isVisibleTo(window->findChild<RecordDetailsWidget *>()));
    }

    // NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)

    // Double-clicking a row surfaces and pins the dock; `modelReset`
    // clears it back to the placeholder.
    void TestRecordDetailsDockOpensOnDoubleClickAndClearsOnReset()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "alpha"})"),
                QStringLiteral(R"({"k": "beta"})"),
                QStringLiteral(R"({"k": "gamma"})"),
            }
        );
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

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
        QVERIFY(finishedSpy.count() > 0 || finishedSpy.wait(60000));
        QCOMPARE(model->rowCount(), 3);

        auto *dock = mWindow->findChild<RecordDetailsDock *>();
        QVERIFY2(dock != nullptr, "Record Details dock must be owned by MainWindow");
        // Probe `isHidden()` (parent is never `show()`n under
        // offscreen QPA, so `isVisible()` is always false).
        QVERIFY2(dock->isHidden(), "dock starts hidden");

        // Default sort (-1) -> proxy row == source row. Pick row 1.
        auto *table = mWindow->findChild<LogTableView *>();
        QVERIFY(table != nullptr);
        const QAbstractItemModel *proxyModel = table->model();
        QVERIFY(proxyModel != nullptr);
        const QModelIndex proxyIndex = proxyModel->index(1, 0);
        QVERIFY(proxyIndex.isValid());

        // `ShowSourceRow` sets the pin synchronously; the visibility
        // transition is gated on a realised host (see `MainWindow`).
        // We assert only the observable side effects here.
        mWindow->findChild<RecordDetailsController *>()->ShowRow(proxyIndex);
        QCOMPARE(dock->CurrentSourceRow(), 1);
        bool sawBeta = false;
        for (const auto &pair : dock->Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("k") && pair.second == QStringLiteral("beta"))
            {
                sawBeta = true;
            }
        }
        QVERIFY(sawBeta);

        // Reset clears the dock so a stale record doesn't linger.
        model->Reset();
        QCOMPARE(dock->CurrentSourceRow(), -1);
        QVERIFY(!dock->Widget()->Content().valid);
    }

    // `actionToggleRecordDetails` isn't placed in any `<addaction>` in
    // the .ui, so its `Ctrl+I` shortcut would be inert until the View
    // menu is opened. The constructor's explicit `addAction(...)`
    // compensates; this test pins that wiring.
    void TestRecordDetailsToggleShortcutIsLiveFromColdLaunch()
    {
        const QAction *toggleAction = FindActionByObjectName(mWindow, QStringLiteral("actionToggleRecordDetails"));
        QVERIFY2(toggleAction != nullptr, "actionToggleRecordDetails must be wired");
        QCOMPARE(toggleAction->shortcut(), QKeySequence(QStringLiteral("Ctrl+I")));

        // The shortcut machinery dispatches against `actions()`.
        QVERIFY2(
            mWindow->actions().contains(toggleAction),
            "MainWindow must own the toggle action so Ctrl+I fires before the View menu is ever opened"
        );
        // Cross-check the action's associated-objects view.
        QVERIFY2(
            toggleAction->associatedObjects().contains(mWindow),
            "actionToggleRecordDetails must list MainWindow among its associated objects"
        );
    }

    // `OpenRecordDetailsWindow` spawns a top-level snapshot per call;
    // multiple windows can coexist, out-of-range rows are no-ops.
    void TestOpenRecordDetailsWindowSpawnsSnapshot()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "one"})"),
                QStringLiteral(R"({"k": "two"})"),
            }
        );
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));
        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY(finishedSpy.count() > 0 || finishedSpy.wait(60000));
        QCOMPARE(model->rowCount(), 2);

        QVERIFY(mWindow->findChildren<RecordDetailsWindow *>().isEmpty());

        mWindow->findChild<RecordDetailsController *>()->OpenWindow(0);
        mWindow->findChild<RecordDetailsController *>()->OpenWindow(1);

        const auto windows = mWindow->findChildren<RecordDetailsWindow *>();
        QCOMPARE(windows.size(), 2);
        for (const RecordDetailsWindow *window : windows)
        {
            QVERIFY(window->testAttribute(Qt::WA_DeleteOnClose));
            QVERIFY(window->findChild<RecordDetailsWidget *>()->Content().valid);
        }

        // Out-of-range -> no-op.
        mWindow->findChild<RecordDetailsController *>()->OpenWindow(99);
        QCOMPARE(mWindow->findChildren<RecordDetailsWindow *>().size(), 2);

        for (RecordDetailsWindow *window : windows)
        {
            window->close();
        }
    }

    // End-to-end of `doubleClicked -> ShowRecordDetailsForProxyIndex`
    // wired in the ctor.
    void TestRecordDetailsDockOpensViaDoubleClickedSignal()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "alpha"})"),
                QStringLiteral(R"({"k": "beta"})"),
                QStringLiteral(R"({"k": "gamma"})"),
            }
        );
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));
        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY(finishedSpy.count() > 0 || finishedSpy.wait(60000));

        auto *dock = mWindow->findChild<RecordDetailsDock *>();
        auto *table = mWindow->findChild<LogTableView *>();
        QVERIFY(dock != nullptr);
        QVERIFY(table != nullptr);
        QVERIFY(dock->isHidden());

        // Emit `doubleClicked` via the meta-object so the `connect`
        // in `MainWindow` runs. Default sort is identity (-1), so
        // proxy row 2 == source row 2.
        const QModelIndex proxyIndex = table->model()->index(2, 0);
        QVERIFY(proxyIndex.isValid());
        const bool emitted =
            QMetaObject::invokeMethod(table, "doubleClicked", Qt::DirectConnection, Q_ARG(QModelIndex, proxyIndex));
        QVERIFY2(emitted, "doubleClicked signal must be invocable via the meta-object");

        // Pin is the observable side effect; visibility is gated on
        // a realised host (see `MainWindow::ShowRecordDetailsForProxyIndex`).
        QCOMPARE(dock->CurrentSourceRow(), 2);
        bool sawGamma = false;
        for (const auto &pair : dock->Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("k") && pair.second == QStringLiteral("gamma"))
            {
                sawGamma = true;
            }
        }
        QVERIFY(sawGamma);

        model->Reset();
    }

    // FIFO eviction: the persistent pin must keep displaying the same
    // record (now at a lower row index) and report a stable row via
    // `CurrentSourceRow()`. If the pinned record itself is evicted,
    // the dock swaps to the "evicted" placeholder.
    void TestRecordDetailsDockTracksFifoEviction()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        model.SetRetentionCap(100);

        loglib::KeyIndex &keys = model.Sink()->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");

        // Seed exactly the cap (no eviction yet) and pin row 50.
        model.AppendBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 100, /*declareNewKey=*/true));
        QCOMPARE(model.rowCount(), 100);

        RecordDetailsDock dock(TestRemembered());
        dock.Bind(apptest_support::BindContextForModel(&model));
        // Drive the visibility gate via the signal (see the namespace
        // note above for why we don't `dock.show()` here).
        emit dock.visibilityChanged(true);
        dock.ShowSourceRow(50);
        QCOMPARE(dock.CurrentSourceRow(), 50);
        // 1-indexed line ids, batch from firstLineId=1, so row 50 ==
        // line 51.
        QString pinnedValue;
        for (const auto &pair : dock.Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("value"))
            {
                pinnedValue = pair.second;
            }
        }
        QCOMPARE(pinnedValue, QStringLiteral("51"));

        // Append +50 -> 50 evicted from the front. Lines 51..150
        // survive; pinned line 51 is now at row 0.
        model.AppendBatch(MakeSyntheticBatch(streamSource, valueKey, 101, 50, /*declareNewKey=*/false));
        QCOMPARE(model.rowCount(), 100);
        QCOMPARE(dock.CurrentSourceRow(), 0);
        // Content still reflects line 51, not whatever sits at the old index.
        QString shiftedValue;
        for (const auto &pair : dock.Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("value"))
            {
                shiftedValue = pair.second;
            }
        }
        QCOMPARE(shiftedValue, QStringLiteral("51"));

        // Append +100 -> lines 51..150 evicted; only 151..250 survive.
        // The pinned index goes invalid -> placeholder + row -1.
        model.AppendBatch(MakeSyntheticBatch(streamSource, valueKey, 151, 100, /*declareNewKey=*/false));
        QCOMPARE(model.rowCount(), 100);
        QCOMPARE(dock.CurrentSourceRow(), -1);
        QVERIFY(!dock.Widget()->Content().valid);
        // Distinct from the default "select a row" placeholder.
        QCOMPARE(dock.Widget()->Content().placeholderText, EvictedRecordPlaceholder());
        QVERIFY2(
            dock.Widget()->Content().placeholderText != DefaultRecordDetailsPlaceholder(),
            "Evicted-pin placeholder must not collide with the default 'select a row' text"
        );

        model.EndStreaming(false);
    }

    // No pin + eviction == no-op. Without `mEverPinned`, streaming
    // FIFO churn would needlessly rebuild the default placeholder
    // every tick.
    void TestRecordDetailsDockNoPinSkipsEvictionWork()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        model.SetRetentionCap(50);

        loglib::KeyIndex &keys = model.Sink()->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert("value");
        model.AppendBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 50, /*declareNewKey=*/true));
        QCOMPARE(model.rowCount(), 50);

        RecordDetailsDock dock(TestRemembered());
        dock.Bind(apptest_support::BindContextForModel(&model));
        // Drive the visibility gate via the signal (see namespace note).
        emit dock.visibilityChanged(true);
        // No `ShowSourceRow` -> `mEverPinned` stays false.
        const QString initialPlaceholder = dock.Widget()->Content().placeholderText;
        QCOMPARE(initialPlaceholder, DefaultRecordDetailsPlaceholder());

        // Trigger eviction; placeholder must stay default.
        model.AppendBatch(MakeSyntheticBatch(streamSource, valueKey, 51, 50, /*declareNewKey=*/false));
        QCOMPARE(model.rowCount(), 50);
        QCOMPARE(dock.Widget()->Content().placeholderText, DefaultRecordDetailsPlaceholder());
        QVERIFY2(
            dock.Widget()->Content().placeholderText != EvictedRecordPlaceholder(),
            "Dock with no pin history must not surface the eviction placeholder"
        );

        model.EndStreaming(false);
    }

    // `dataChanged` on the pinned row triggers a refresh so out-of-
    // band edits (column rename, back-fill, enum promotion) show up
    // without re-selecting. Fixture renames a column.
    void TestRecordDetailsDockRefreshesOnDataChanged()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "alpha"})"),
                QStringLiteral(R"({"k": "beta"})"),
            }
        );
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.model->rowCount(), 2);

        const int kColumn = ColumnByHeader(*run.model, QStringLiteral("k"));
        QVERIFY(kColumn >= 0);

        RecordDetailsDock dock(TestRemembered());
        dock.Bind(apptest_support::BindContextForModel(run.model.get()));
        // Drive the visibility gate via the signal (see namespace note).
        emit dock.visibilityChanged(true);
        dock.ShowSourceRow(0);
        QVERIFY(dock.Widget()->Content().valid);

        bool sawOriginalHeader = false;
        for (const auto &pair : dock.Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("k"))
            {
                sawOriginalHeader = true;
                QCOMPARE(pair.second, QStringLiteral("alpha"));
            }
        }
        QVERIFY(sawOriginalHeader);

        // Rename the column out-of-band.
        run.model->Table().SetColumnHeader(static_cast<size_t>(kColumn), std::string("renamed"));
        run.model->NotifyColumnEdited(kColumn);
        QCoreApplication::processEvents();

        bool sawRenamedHeader = false;
        bool sawOldHeaderStill = false;
        for (const auto &pair : dock.Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("renamed"))
            {
                sawRenamedHeader = true;
                QCOMPARE(pair.second, QStringLiteral("alpha"));
            }
            else if (pair.first == QStringLiteral("k"))
            {
                sawOldHeaderStill = true;
            }
        }
        QVERIFY2(sawRenamedHeader, "dock must refresh from the model after dataChanged on the pinned row");
        QVERIFY2(!sawOldHeaderStill, "stale pre-rename content must not survive the refresh");

        // Re-pin row 1 and trigger another notify; idempotent.
        dock.ShowSourceRow(1);
        QVERIFY(dock.Widget()->Content().valid);
        run.model->NotifyColumnEdited(kColumn);
        QCoreApplication::processEvents();
        QVERIFY(dock.Widget()->Content().valid);
    }

    // Closing a snapshot drops it from the tracker via `destroyed`,
    // no manual sweep required.
    void TestOpenRecordDetailsWindowClearsTrackerOnClose()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "one"})"),
            }
        );
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));
        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY(finishedSpy.count() > 0 || finishedSpy.wait(60000));

        QVERIFY(mWindow->findChildren<RecordDetailsWindow *>().isEmpty());

        mWindow->findChild<RecordDetailsController *>()->OpenWindow(0);
        mWindow->findChild<RecordDetailsController *>()->OpenWindow(0);
        auto windows = mWindow->findChildren<RecordDetailsWindow *>();
        QCOMPARE(windows.size(), 2);
        for (RecordDetailsWindow *window : windows)
        {
            window->close();
        }
        // `WA_DeleteOnClose` posts a `deleteLater`; flush it before
        // sampling.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();

        QVERIFY2(
            mWindow->findChildren<RecordDetailsWindow *>().isEmpty(),
            "closed snapshots must have been deleted, no live children remain"
        );

        model->Reset();
    }

    // Hidden dock skips the `dataChanged` refresh; a follow-up show +
    // re-pin surfaces the up-to-date content.
    void TestRecordDetailsDockHiddenSkipsDataChangedRefresh()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "alpha"})"),
                QStringLiteral(R"({"k": "beta"})"),
            }
        );
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.model->rowCount(), 2);

        const int kColumn = ColumnByHeader(*run.model, QStringLiteral("k"));
        QVERIFY(kColumn >= 0);

        RecordDetailsDock dock(TestRemembered());
        dock.Bind(apptest_support::BindContextForModel(run.model.get()));
        // Pin row 0 while visible (see namespace note for signal use).
        emit dock.visibilityChanged(true);
        dock.ShowSourceRow(0);
        QVERIFY(dock.Widget()->Content().valid);
        bool sawOriginalHeader = false;
        for (const auto &pair : dock.Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("k"))
            {
                sawOriginalHeader = true;
            }
        }
        QVERIFY(sawOriginalHeader);

        // Hide, then rename. With the visibility gate, content stays
        // pre-hide until something re-pins.
        emit dock.visibilityChanged(false);
        run.model->Table().SetColumnHeader(static_cast<size_t>(kColumn), std::string("renamed"));
        run.model->NotifyColumnEdited(kColumn);
        QCoreApplication::processEvents();

        bool sawRenamedWhileHidden = false;
        for (const auto &pair : dock.Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("renamed"))
            {
                sawRenamedWhileHidden = true;
            }
        }
        QVERIFY2(
            !sawRenamedWhileHidden,
            "Hidden dock must NOT rebuild its content on dataChanged -- the visibility gate would be dead"
        );

        // Show + re-pin (what `UpdateRecordDetailsFromSelection`
        // would do on the next show) surfaces the refreshed content.
        emit dock.visibilityChanged(true);
        dock.ShowSourceRow(0);
        bool sawRenamedAfterShow = false;
        for (const auto &pair : dock.Widget()->Content().fields)
        {
            if (pair.first == QStringLiteral("renamed"))
            {
                sawRenamedAfterShow = true;
            }
        }
        QVERIFY2(sawRenamedAfterShow, "Re-pinning after show must surface the renamed header");
    }

    // `dataChanged` covering only unpinned rows must NOT refresh.
    void TestRecordDetailsDockSkipsDataChangedOutsidePinnedRow()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "alpha"})"),
                QStringLiteral(R"({"k": "beta"})"),
                QStringLiteral(R"({"k": "gamma"})"),
            }
        );
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.model->rowCount(), 3);

        const int kColumn = ColumnByHeader(*run.model, QStringLiteral("k"));
        QVERIFY(kColumn >= 0);

        RecordDetailsDock dock(TestRemembered());
        dock.Bind(apptest_support::BindContextForModel(run.model.get()));
        // Drive the visibility gate via the signal (see namespace note).
        emit dock.visibilityChanged(true);
        dock.ShowSourceRow(0); // pin row 0
        QVERIFY(dock.Widget()->Content().valid);
        QCOMPARE(dock.CurrentSourceRow(), 0);

        MarkRecordDetails(dock);

        // Emit dataChanged on rows 1..2 only -- range check should
        // short-circuit.
        const QModelIndex topLeft = run.model->index(1, kColumn);
        const QModelIndex bottomRight = run.model->index(2, kColumn);
        QVERIFY(topLeft.isValid());
        QVERIFY(bottomRight.isValid());
        emit run.model->dataChanged(topLeft, bottomRight, {Qt::DisplayRole});
        QCoreApplication::processEvents();

        QVERIFY(AreRecordDetailsMarked(dock));

        // Sanity: dataChanged covering the pinned row does refresh.
        const QModelIndex pinnedTopLeft = run.model->index(0, kColumn);
        const QModelIndex pinnedBottomRight = run.model->index(0, kColumn);
        emit run.model->dataChanged(pinnedTopLeft, pinnedBottomRight, {Qt::DisplayRole});
        QCoreApplication::processEvents();
        QVERIFY(!AreRecordDetailsMarked(dock));
    }

    // On dock re-show the dock's own visibility hook refreshes first;
    // when the table selection still points at the same row,
    // `UpdateRecordDetailsFromSelection` must skip the duplicate
    // rebuild.
    void TestUpdateRecordDetailsFromSelectionSkipsWhenAlreadyPinned()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "alpha"})"),
                QStringLiteral(R"({"k": "beta"})"),
                QStringLiteral(R"({"k": "gamma"})"),
            }
        );
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));
        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY(finishedSpy.count() > 0 || finishedSpy.wait(60000));
        QCOMPARE(model->rowCount(), 3);

        auto *dock = mWindow->findChild<RecordDetailsDock *>();
        auto *table = mWindow->findChild<LogTableView *>();
        QVERIFY(dock != nullptr);
        QVERIFY(table != nullptr);

        // Drive selection + pin via the proxy index for source row 1
        // (default identity sort).
        const QModelIndex proxyIndex = table->model()->index(1, 0);
        QVERIFY(proxyIndex.isValid());
        table->selectionModel()->setCurrentIndex(proxyIndex, QItemSelectionModel::ClearAndSelect);
        mWindow->findChild<RecordDetailsController *>()->ShowRow(proxyIndex);
        QCOMPARE(dock->CurrentSourceRow(), 1);

        // Production `setVisible(true)` is guarded on a realised
        // host; drive `visibilityChanged` directly to open the
        // refresh gate (see namespace note).
        emit dock->visibilityChanged(true);
        QVERIFY(dock->IsVisibleForRefresh());

        // Selection AND pin already at row 1. The host's
        // `UpdateRecordDetailsFromSelection` must short-circuit.
        // Sample AFTER the re-emit so the dock's own resume-refresh
        // is in the baseline.
        MarkRecordDetails(*dock);
        mWindow->findChild<RecordDetailsController *>()->FollowSelection();
        QVERIFY(AreRecordDetailsMarked(*dock));

        // Sanity: moving the selection does re-pin.
        const QModelIndex otherProxyIndex = table->model()->index(2, 0);
        QVERIFY(otherProxyIndex.isValid());
        table->selectionModel()->setCurrentIndex(otherProxyIndex, QItemSelectionModel::ClearAndSelect);
        mWindow->findChild<RecordDetailsController *>()->FollowSelection();
        QCOMPARE(dock->CurrentSourceRow(), 2);
        QVERIFY(!AreRecordDetailsMarked(*dock));
    }

    // Buried-tab transition (`visibilityChanged(false)` without
    // `hide()`) skips refreshes; the resuming `(true)` refreshes.
    void TestRecordDetailsDockSkipsRefreshWhileTabInactiveAndCatchesUpOnResume()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "alpha"})"),
                QStringLiteral(R"({"k": "beta"})"),
            }
        );
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.model->rowCount(), 2);

        const int kColumn = ColumnByHeader(*run.model, QStringLiteral("k"));
        QVERIFY(kColumn >= 0);

        RecordDetailsDock dock(TestRemembered());
        dock.Bind(apptest_support::BindContextForModel(run.model.get()));
        // Drive the visibility gate via the signal (see namespace note).
        emit dock.visibilityChanged(true);
        dock.ShowSourceRow(0);
        QVERIFY(dock.Widget()->Content().valid);

        // Synthesise the buried-tab transition: emit
        // `visibilityChanged(false)` without `hide()`. Only
        // `mPerceivedVisible` flips; the dock's explicit hidden flag
        // is unchanged.
        emit dock.visibilityChanged(false);

        MarkRecordDetails(dock);
        const QModelIndex pinnedIdx = run.model->index(0, kColumn);
        emit run.model->dataChanged(pinnedIdx, pinnedIdx, {Qt::DisplayRole});
        QCoreApplication::processEvents();
        QVERIFY(AreRecordDetailsMarked(dock));

        // Tab resumes -> refresh.
        emit dock.visibilityChanged(true);
        QCoreApplication::processEvents();
        QVERIFY(!AreRecordDetailsMarked(dock));
    }

    // The dock self-clears on `modelReset` without any host help.
    void TestRecordDetailsDockClearsOnModelResetStandalone()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"k": "alpha"})"),
                QStringLiteral(R"({"k": "beta"})"),
            }
        );
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.model->rowCount(), 2);

        RecordDetailsDock dock(TestRemembered());
        dock.Bind(apptest_support::BindContextForModel(run.model.get()));
        // Drive the visibility gate via the signal (see namespace note).
        emit dock.visibilityChanged(true);
        dock.ShowSourceRow(1);
        QCOMPARE(dock.CurrentSourceRow(), 1);
        QVERIFY(dock.Widget()->Content().valid);

        run.model->Reset();
        QCoreApplication::processEvents();

        QCOMPARE(dock.CurrentSourceRow(), -1);
        QVERIFY(!dock.Widget()->Content().valid);
        QCOMPARE(dock.Widget()->Content().placeholderText, DefaultRecordDetailsPlaceholder());
    }

    // `columnsMoved` (header drag, streaming `Time` bubble) refreshes
    // the Field/Value list. Driven via the public `MoveColumn` -- in
    // Qt 6 `columnsMoved` is `QPrivateSignal`, so external `emit`
    // doesn't compile. `columnsInserted` shares the same lambda and
    // is exercised indirectly by the streaming tests.
    void TestRecordDetailsDockRefreshesOnColumnsMoved()
    {
        // Three keys so we can move two non-zero columns and keep the
        // pinned column-0 persistent index trivially valid.
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"a": "alpha", "b": "1", "c": "x"})"),
                QStringLiteral(R"({"a": "beta",  "b": "2", "c": "y"})"),
            }
        );
        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.model->rowCount(), 2);
        QVERIFY(run.model->columnCount() >= 3);

        RecordDetailsDock dock(TestRemembered());
        dock.Bind(apptest_support::BindContextForModel(run.model.get()));
        // Drive the visibility gate via the signal (see namespace note).
        emit dock.visibilityChanged(true);
        dock.ShowSourceRow(0);
        QVERIFY(dock.Widget()->Content().valid);
        MarkRecordDetails(dock);

        const int cols = run.model->columnCount();
        const int src = cols - 1;
        const int dest = cols - 2;
        QVERIFY(src != dest);
        QVERIFY2(src >= 1 && dest >= 1, "Move must skip column 0 so the pin stays trivially valid");
        QVERIFY(run.model->MoveColumn(src, dest));
        QCoreApplication::processEvents();
        QVERIFY(!AreRecordDetailsMarked(dock));

        // Hidden gate applies here too -- invisible dock skips the rebuild.
        emit dock.visibilityChanged(false);
        MarkRecordDetails(dock);
        // NOLINTNEXTLINE(readability-suspicious-call-argument): intentional swap to restore the original column order.
        QVERIFY(run.model->MoveColumn(dest, src));
        QCoreApplication::processEvents();
        QVERIFY(AreRecordDetailsMarked(dock));
    }
};

QTEST_MAIN(RecordDetailsWindowTest)
#include "record_details_window_test.moc"
