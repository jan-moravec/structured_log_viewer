#include "application/single_instance_guard.hpp"
#include "apptest_support.hpp"
#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/row_actions.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/histogram_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "support/qstring_path.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_appearance.hpp"
#include "theme/theme_control.hpp"
#include "views/column_view.hpp"
#include "views/find_bar.hpp"
#include "views/find_record_widget.hpp"
#include "views/goto_navigator.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/log_configuration.hpp>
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
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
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
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ColumnEditorWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // Pinning a string-only column (`msg`) to `Integer` is the
    // canonical "user misconfiguration" case: every present value is
    // a string, no value is an integer, so `ColumnTypeHealth` reports
    // presentSlots > matchingSlots and the header should advertise a
    // mismatch via tooltip + decoration role.
    void TestColumnHealthFlagsMismatchedType()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Streaming auto-detected `msg` to `String`; pin it to
        // `Integer` to force a mismatch and re-snapshot health.
        model->Table().SetColumnType(static_cast<size_t>(msgCol), loglib::ColumnType::Integer, false);

        const QSignalSpy healthSpy(model, &LogModel::columnHealthChanged);
        model->RefreshColumnHealth();
        // RefreshColumnHealth emits when health moves; the pin
        // shifts matching from N to 0, which is always a delta.
        QVERIFY2(healthSpy.count() >= 1, "RefreshColumnHealth must emit columnHealthChanged on a mismatch flip");

        const auto health = model->ColumnHealth(msgCol);
        QVERIFY2(health.has_value(), "ColumnHealth must yield a snapshot after Refresh");
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): asserted above.
        QVERIFY2(health->presentSlots > 0, "msg column must have data after streaming");
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        QVERIFY2(health->matchingSlots < health->presentSlots, "Integer-pinned string column must report mismatches");

        // Tooltip carries the human-readable diagnostics; decoration
        // returns the standard warning icon. Both are wired through
        // the same path so a downstream UI test exercising header
        // rendering sees a consistent surface.
        const QVariant tooltip = model->headerData(msgCol, Qt::Horizontal, Qt::ToolTipRole);
        QVERIFY(tooltip.canConvert<QString>());
        QVERIFY2(
            tooltip.toString().contains(QStringLiteral("do not match the configured type")),
            "Mismatched column tooltip must explain the diagnostic"
        );

        const QVariant decoration = model->headerData(msgCol, Qt::Horizontal, Qt::DecorationRole);
        QVERIFY(decoration.canConvert<QIcon>());
        QVERIFY2(!decoration.value<QIcon>().isNull(), "Mismatched column must surface a warning icon");

        // Auto-detected columns (Type::Any + autoDetect=true) never
        // mismatch by definition. Promoted enum columns (level) carry
        // dictionary slots so their matching count equals presentSlots.
        const auto levelHealth = model->ColumnHealth(levelCol);
        QVERIFY(levelHealth.has_value());
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        QCOMPARE(levelHealth->matchingSlots, levelHealth->presentSlots);
    }

    // Status-bar diagnostics button + dialog summary are driven by
    // `ConfigurationDiagnosticsDialog::MismatchedColumnCount`, so they
    // both flip together. Verify the aggregate stays in lockstep with
    // the per-column health (no double-counting, no stale reads).
    void TestDiagnosticsButtonSurfacesMismatchCount()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Steady state after streamingFinished: every column either
        // auto-detected to a matching type or stayed Any; zero
        // mismatches.
        QCOMPARE(ConfigurationDiagnosticsDialog::MismatchedColumnCount(*model), 0);
        auto *button = mWindow->findChild<QPushButton *>(QStringLiteral("diagnosticsButton"));
        QVERIFY2(button != nullptr, "MainWindow must own the diagnostics status-bar button");
        // Offscreen-QPA leaves the parent window hidden, which would
        // collapse `isVisible` to false regardless of the slot's
        // intent; check `isHidden` so we exercise only the state the
        // slot actually drives.
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(button->isHidden(), "Diagnostics button must be hidden when no mismatches are present");

        // Force a mismatch by pinning `msg` to Integer.
        model->Table().SetColumnType(static_cast<size_t>(msgCol), loglib::ColumnType::Integer, false);
        model->RefreshColumnHealth();
        QCoreApplication::processEvents();

        QCOMPARE(ConfigurationDiagnosticsDialog::MismatchedColumnCount(*model), 1);
        // `isVisible` is gated by the parent window's visibility,
        // which the offscreen-QPA test harness keeps hidden; check
        // the inverse (`isHidden`) instead so the assertion exercises
        // the only state the slot controls.
        QVERIFY2(!button->isHidden(), "Diagnostics button must un-hide when a column mismatches");
        QVERIFY2(button->text().contains(QStringLiteral("1")), "Button label must surface the mismatch count");
    }

    // The diagnostics dialog walks the same per-column snapshot as
    // the status-bar aggregate; opening it must list exactly one
    // mismatched row (matching the count surfaced by the button).
    void TestDiagnosticsDialogListsMismatchedColumns()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        model->Table().SetColumnType(static_cast<size_t>(msgCol), loglib::ColumnType::Integer, false);
        model->RefreshColumnHealth();

        const ConfigurationDiagnosticsDialog dialog(model);
        const auto *table = dialog.findChild<QTableWidget *>();
        QVERIFY2(table != nullptr, "Dialog must own a diagnosticsTable widget");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QCOMPARE(table->rowCount(), static_cast<int>(model->Layout().Columns().size()));

        // Find the mismatched row by header text and assert the
        // counter columns. Sorting is enabled, so look up by item
        // rather than fixed row index.
        int matchedRowIndex = -1;
        for (int row = 0; row < table->rowCount(); ++row)
        {
            const QTableWidgetItem *headerItem = table->item(row, 0);
            if (headerItem != nullptr && headerItem->text() == QStringLiteral("msg"))
            {
                matchedRowIndex = row;
                break;
            }
        }
        QVERIFY2(matchedRowIndex >= 0, "Dialog must include a row for the `msg` column");

        // Column 6 is the "Mismatched" counter (see the header layout
        // in `ConfigurationDiagnosticsDialog`'s constructor).
        constexpr int MISMATCHED_COLUMN = 6;
        const QTableWidgetItem *mismatchedItem = table->item(matchedRowIndex, MISMATCHED_COLUMN);
        QVERIFY(mismatchedItem != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY2(mismatchedItem->text().toInt() > 0, "Dialog must report a non-zero mismatch count for `msg`");

        // Regression: the mismatched row must pin both halves of the
        // contrast pair; bg alone leaves fg on the palette default,
        // which is near-white on a dark theme (row text invisible).
        for (int c = 0; c < table->columnCount(); ++c)
        {
            const QTableWidgetItem *item = table->item(matchedRowIndex, c);
            QVERIFY2(item != nullptr, qPrintable(QStringLiteral("mismatched row column %1 must have an item").arg(c)));
            // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
            const QBrush bg = item->background();
            const QBrush fg = item->foreground();
            QVERIFY2(
                bg.style() != Qt::NoBrush,
                qPrintable(QStringLiteral("mismatched row column %1 must paint an explicit background").arg(c))
            );
            QVERIFY2(
                fg.style() != Qt::NoBrush,
                qPrintable(QStringLiteral(
                               "mismatched row column %1 must paint an explicit foreground "
                               "so it stays legible on dark themes"
                )
                               .arg(c))
            );
            // ITU-R BT.601 luma: foreground must be visibly darker
            // than the background, or we're back to the original bug.
            const QColor fgColor = fg.color();
            const QColor bgColor = bg.color();
            constexpr double R_LUMA = 0.299;
            constexpr double G_LUMA = 0.587;
            constexpr double B_LUMA = 0.114;
            const double fgLuma = (R_LUMA * fgColor.red()) + (G_LUMA * fgColor.green()) + (B_LUMA * fgColor.blue());
            const double bgLuma = (R_LUMA * bgColor.red()) + (G_LUMA * bgColor.green()) + (B_LUMA * bgColor.blue());
            constexpr double MIN_LUMA_GAP = 80.0;
            QVERIFY2(
                bgLuma - fgLuma >= MIN_LUMA_GAP,
                qPrintable(QStringLiteral(
                               "mismatched row column %1 must keep a high contrast between fg (%2) and bg (%3); "
                               "got fgLuma=%4, bgLuma=%5"
                )
                               .arg(c)
                               .arg(fgColor.name(), bgColor.name())
                               .arg(fgLuma)
                               .arg(bgLuma))
            );
        }
    }

    // Regression: the mismatched-row highlight must adapt to the
    // active palette. The original fix pinned a pale-pink bg + dark
    // fg which read as a glaringly bright row in Dark themes.
    // Flipping to Dark must hand the dialog a darker bg + lighter
    // fg while keeping the same luma gap.
    void TestDiagnosticsDialogHighlightAdaptsToDarkTheme()
    {
        const ScopedAppearance appearance(*mTheme);
        QVERIFY(mTheme != nullptr);
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Force `msg` into a mismatch so the dialog paints a warning row.
        model->Table().SetColumnType(static_cast<size_t>(msgCol), loglib::ColumnType::Integer, false);
        model->RefreshColumnHealth();

        // Snapshot the Light-theme brushes for the `msg` row.
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCoreApplication::processEvents();

        const ConfigurationDiagnosticsDialog dialog(model);
        auto *table = dialog.findChild<QTableWidget *>();
        QVERIFY2(table != nullptr, "Dialog must own a diagnosticsTable widget");

        const auto findMsgRow = [table] {
            // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
            for (int row = 0; row < table->rowCount(); ++row)
            {
                const QTableWidgetItem *headerItem = table->item(row, 0);
                if (headerItem != nullptr && headerItem->text() == QStringLiteral("msg"))
                {
                    return row;
                }
            }
            return -1;
        };

        const int lightRow = findMsgRow();
        QVERIFY2(lightRow >= 0, "Light-theme dialog must include a row for the `msg` column");
        const QTableWidgetItem *lightItem = table->item(lightRow, 0);
        QVERIFY(lightItem != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        const QColor lightBg = lightItem->background().color();
        const QColor lightFg = lightItem->foreground().color();

        // Flip to Dark. The palette change fires `ApplicationPaletteChange`
        // on the dialog; the override re-runs `Refresh()`.
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCoreApplication::processEvents();

        const int darkRow = findMsgRow();
        QVERIFY2(darkRow >= 0, "Dark-theme dialog must still include a row for the `msg` column");
        const QTableWidgetItem *darkItem = table->item(darkRow, 0);
        QVERIFY(darkItem != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        const QColor darkBg = darkItem->background().color();
        const QColor darkFg = darkItem->foreground().color();

        QVERIFY2(
            lightBg != darkBg,
            qPrintable(QStringLiteral("Highlight bg must differ between Light and Dark; got light=%1, dark=%2")
                           .arg(lightBg.name(), darkBg.name()))
        );
        QVERIFY2(
            lightFg != darkFg,
            qPrintable(QStringLiteral("Highlight fg must differ between Light and Dark; got light=%1, dark=%2")
                           .arg(lightFg.name(), darkFg.name()))
        );

        constexpr double R_LUMA = 0.299;
        constexpr double G_LUMA = 0.587;
        constexpr double B_LUMA = 0.114;
        auto luma = [](const QColor &c) { return (R_LUMA * c.red()) + (G_LUMA * c.green()) + (B_LUMA * c.blue()); };

        // Dark-mode highlight bg must actually be dark; otherwise the
        // row punches through the dialog as a near-white slab.
        constexpr double DARK_BG_MAX_LUMA = 110.0;
        QVERIFY2(
            luma(darkBg) <= DARK_BG_MAX_LUMA,
            qPrintable(QStringLiteral("Dark-theme highlight bg must be dark; got %1 (luma=%2)")
                           .arg(darkBg.name())
                           .arg(luma(darkBg)))
        );

        // Dark mode reverses the pair: fg must be lighter than bg,
        // by the same gap as the light-mode highlight.
        constexpr double MIN_LUMA_GAP = 80.0;
        QVERIFY2(
            luma(darkFg) - luma(darkBg) >= MIN_LUMA_GAP,
            qPrintable(QStringLiteral(
                           "Dark-theme highlight must keep high contrast (fg lighter than bg); "
                           "got fg=%1 (luma=%2), bg=%3 (luma=%4)"
            )
                           .arg(darkFg.name())
                           .arg(luma(darkFg))
                           .arg(darkBg.name())
                           .arg(luma(darkBg)))
        );

        // Restore the default before the next test starts.
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCoreApplication::processEvents();
    }

    // The Column Editor writes back every user-controllable Column
    // field on Apply: header, type, autoDetect, visible. Verify each
    // surface lands in the live configuration and the health cache
    // re-snapshots so the diagnostics surfaces flip in lockstep.
    void TestColumnEditorAppliesEveryField()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Baseline: msg auto-detected to String, visible, header "msg".
        QVERIFY(model->Layout().Columns()[static_cast<size_t>(msgCol)].visible);
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(msgCol)].type, loglib::ColumnType::String);

        ColumnEditor editor(model, msgCol);

        // Direct accessors instead of `findChild` -- Linux Qt 6.8 +
        // offscreen QPA strands the lookup for child widgets the same
        // way it does for QActions (see `FindActionByObjectName`).
        auto *headerEdit = editor.findChild<QLineEdit *>();
        auto *typeCombo = editor.findChild<QComboBox *>();
        auto *visibleCheck = editor.findChild<QCheckBox *>();
        QVERIFY(headerEdit != nullptr);
        QVERIFY(typeCombo != nullptr);
        QVERIFY(visibleCheck != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFYs abort on null.
        QCOMPARE(headerEdit->text(), QStringLiteral("msg"));

        // Drive the form: rename, pin to Integer, and hide.
        headerEdit->setText(QStringLiteral("message"));
        // Index 4 in the combo is "Integer" (see TypeChoices() in
        // column_editor.cpp); the choice list is the single source of
        // truth and the order is documented inline.
        constexpr int INTEGER_CHOICE_INDEX = 4;
        typeCombo->setCurrentIndex(INTEGER_CHOICE_INDEX);
        visibleCheck->setChecked(false);

        const QSignalSpy healthSpy(model, &LogModel::columnHealthChanged);
        editor.Apply();

        const auto &updated = model->Layout().Columns()[static_cast<size_t>(msgCol)];
        QCOMPARE(QString::fromStdString(updated.header), QStringLiteral("message"));
        QCOMPARE(updated.type, loglib::ColumnType::Integer);
        QVERIFY2(!updated.autoDetect, "Pinning a concrete type must flip autoDetect off");
        QVERIFY2(!updated.visible, "Visible checkbox must round-trip to Column::visible");

        // The diagnostics cache picked up the new type immediately;
        // pinning a string column to Integer must reveal mismatches.
        QVERIFY2(healthSpy.count() >= 1, "Apply must trigger RefreshColumnHealth and emit columnHealthChanged");
        const auto health = model->ColumnHealth(msgCol);
        QVERIFY(health.has_value());
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        QVERIFY2(health->matchingSlots < health->presentSlots, "Pinned-Integer string column must report mismatches");
    }

    // Regression: editor-driven type edits that cross the
    // Enumeration/Level boundary must emit `enumColumnsChanged`. The
    // streaming auto-detect path emits the signal from
    // `LogModel::AppendBatch`'s snapshot diff; before
    // `LogModel::ApplyColumnTypeEdit` was introduced the editor path
    // silently skipped it, leaving any active enum filter on the
    // column wired to a now-stale bitset and the proxy's
    // ordering uninvalidated.
    //
    // We drive both directions on the `category` column (4 unique
    // values, well within `DEFAULT_ENUM_VALUE_CAP`) returned by
    // `StreamFixtureForColumnTests`:
    //   1. Enumeration -> String: should emit `Demoted`.
    //   2. String -> Enumeration: should emit `Promoted`.
    void TestColumnEditorTypeEditEmitsEnumColumnsChanged()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "category column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        // The streaming detector auto-promotes `category` to
        // `Enumeration` (the key is not a recognized level name, so
        // it stops short of `Type::Level`). Verify the precondition
        // so a future detector change doesn't silently disarm the
        // test.
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Enumeration);

        // (1) Enumeration -> String: editor demotes the column. The
        // signal must fire so any active enum filter rebuilds onto
        // the string-set fallback and the cached rank entry is dropped.
        {
            const QSignalSpy enumSpy(model, &LogModel::enumColumnsChanged);
            QVERIFY(enumSpy.isValid());
            ColumnEditor editor(model, levelCol);
            auto *typeCombo = editor.findChild<QComboBox *>();
            QVERIFY(typeCombo != nullptr);
            // Index 2 is "String" -- mirrors TypeChoices() in
            // column_editor.cpp; same convention as the other editor
            // tests in this file.
            constexpr int STRING_CHOICE_INDEX = 2;
            // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
            typeCombo->setCurrentIndex(STRING_CHOICE_INDEX);
            editor.Apply();

            QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::String);
            bool sawDemote = false;
            for (int i = 0; i < enumSpy.count(); ++i)
            {
                const QList<QVariant> &args = enumSpy.at(i);
                const auto reason = args.at(0).value<EnumColumnsChangeReason>();
                const int columnIndex = args.at(1).toInt();
                if (reason == EnumColumnsChangeReason::Demoted && columnIndex == levelCol)
                {
                    sawDemote = true;
                    break;
                }
            }
            QVERIFY2(sawDemote, "Editor-driven Enumeration->String must emit enumColumnsChanged(Demoted, levelCol)");
        }

        // (2) String -> Enumeration: editor re-promotes the column.
        // The signal must fire so any pre-existing string-fallback
        // enum filter upgrades onto the new bitset fast path and the
        // proxy refreshes its rank cache.
        {
            const QSignalSpy enumSpy(model, &LogModel::enumColumnsChanged);
            QVERIFY(enumSpy.isValid());
            ColumnEditor editor(model, levelCol);
            auto *typeCombo = editor.findChild<QComboBox *>();
            QVERIFY(typeCombo != nullptr);
            constexpr int ENUMERATION_CHOICE_INDEX = 8;
            // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
            typeCombo->setCurrentIndex(ENUMERATION_CHOICE_INDEX);
            editor.Apply();

            QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Enumeration);
            bool sawPromote = false;
            for (int i = 0; i < enumSpy.count(); ++i)
            {
                const QList<QVariant> &args = enumSpy.at(i);
                const auto reason = args.at(0).value<EnumColumnsChangeReason>();
                const int columnIndex = args.at(1).toInt();
                if (reason == EnumColumnsChangeReason::Promoted && columnIndex == levelCol)
                {
                    sawPromote = true;
                    break;
                }
            }
            QVERIFY2(sawPromote, "Editor-driven String->Enumeration must emit enumColumnsChanged(Promoted, levelCol)");
        }
    }

    // Regression: a no-op editor accept (user presses OK without
    // touching the type combo) must not emit `enumColumnsChanged`.
    // The signal triggers an O(n) filter rebuild downstream, so the
    // editor path should short-circuit when nothing changed.
    void TestColumnEditorNoTypeChangeIsSilent()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        const QSignalSpy enumSpy(model, &LogModel::enumColumnsChanged);
        QVERIFY(enumSpy.isValid());
        ColumnEditor editor(model, msgCol);
        editor.Apply(); // Combo untouched -- still on the same choice.

        QCOMPARE(enumSpy.count(), 0);
    }

    // Regression: an auto-promoted column (e.g. `category` ->
    // `Enumeration` via the streaming detector) carries
    // `(type=Enumeration, autoDetect=true)` because the pipeline
    // flips only `type` through `SetColumnType`. The Type combo
    // must therefore:
    //   1. Surface the resolved type in the combo (the user must
    //      see "Enumeration", not a fallback to "Auto-detect").
    //   2. Round-trip cleanly on accept-without-change: the
    //      column's `(type, autoDetect)` pair stays intact (no
    //      silent `(Enumeration, false)` pin, no destructive
    //      `(Any, true)` rewrite via the "Auto-detect" entry).
    void TestColumnEditorPreservesAutoDetectFlagOnPromotedColumn()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "category column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();

        // Precondition: streaming auto-promoted `category` to
        // `Enumeration` with `autoDetect = true`: the detector
        // never clears the flag. `FindTypeChoiceIndex` must surface
        // this as "Enumeration", not as index 0 ("Auto-detect").
        const auto &preEdit = model->Layout().Columns()[static_cast<size_t>(categoryCol)];
        QCOMPARE(preEdit.type, loglib::ColumnType::Enumeration);
        QVERIFY2(preEdit.autoDetect, "streaming auto-promotion must leave autoDetect=true");

        ColumnEditor editor(model, categoryCol);
        auto *typeCombo = editor.findChild<QComboBox *>();
        QVERIFY(typeCombo != nullptr);
        // (1) Combo must show the resolved type. Index 8 is
        // "Enumeration" in `TypeChoices()`. Index 0 (the auto-detect
        // fallback) would mislead the user.
        constexpr int ENUMERATION_CHOICE_INDEX = 8;
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QCOMPARE(typeCombo->currentIndex(), ENUMERATION_CHOICE_INDEX);

        // (2) Accept-without-change must preserve both fields.
        // No `enumColumnsChanged` either: the column did not cross
        // the enum boundary, and downstream filter rebuilds are
        // expensive.
        const QSignalSpy enumSpy(model, &LogModel::enumColumnsChanged);
        QVERIFY(enumSpy.isValid());
        editor.Apply();

        const auto &postEdit = model->Layout().Columns()[static_cast<size_t>(categoryCol)];
        QCOMPARE(postEdit.type, loglib::ColumnType::Enumeration);
        QVERIFY2(postEdit.autoDetect, "Accept-without-change must preserve the auto-detector's autoDetect=true flag");
        QCOMPARE(enumSpy.count(), 0);
    }

    // Companion to the above for the *enum-promotion* branch of
    // the rescan: pick a column whose data forms a small set of
    // repeated values (`category` -> info/warn/error/debug). After
    // pinning to a wrong terminal type and flipping to
    // "Auto-detect", the rescan must promote the column to
    // `Enumeration` (or `Level`, since the alias matches and the
    // dictionary tolerance holds). Validates the integrated
    // ApplyColumnTypeEdit -> detection ->
    // PromoteColumnToEnum chain through the actual GUI seam.
    void TestColumnEditorAutoDetectPromotesEnumColumn()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "category column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();

        // `category` was already promoted by streaming. Demote it
        // to Integer so picking Auto-detect is a real transition.
        model->Table().SetColumnType(static_cast<size_t>(categoryCol), loglib::ColumnType::Integer, false);

        // Pump the model through the same edit path the user would
        // hit to make sure `SetColumnType` is invoked
        // (which clears dict state) before the rescan runs.
        model->ApplyColumnTypeEdit(categoryCol, loglib::ColumnType::Integer, false);
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(categoryCol)].type, loglib::ColumnType::Integer);

        ColumnEditor editor(model, categoryCol);
        auto *typeCombo = editor.findChild<QComboBox *>();
        QVERIFY(typeCombo != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        typeCombo->setCurrentIndex(0); // "Auto-detect"
        editor.Apply();

        const auto promotedType = model->Layout().Columns()[static_cast<size_t>(categoryCol)].type;
        QVERIFY2(
            promotedType == loglib::ColumnType::Enumeration || promotedType == loglib::ColumnType::Level,
            "Auto-detect must promote a small-cardinality column out of Any"
        );
    }

    // Double-clicking a diagnostics row emits `editColumnRequested`
    // with the source-table column index. Verifying the signal
    // (rather than reaching into the editor it eventually pops) keeps
    // the dialog test layer-agnostic and lets `MainWindow` own the
    // editor wiring.
    void TestDiagnosticsDialogDoubleClickEmitsEditRequest()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        const ConfigurationDiagnosticsDialog dialog(model);
        QSignalSpy editSpy(&dialog, &ConfigurationDiagnosticsDialog::editColumnRequested);

        auto *table = dialog.findChild<QTableWidget *>();
        QVERIFY(table != nullptr);

        // Find the row corresponding to `msg` (sorting may rearrange
        // the table independently of source-column order) and
        // simulate a double-click.
        int msgRow = -1;
        for (int row = 0; row < table->rowCount(); ++row)
        {
            const QTableWidgetItem *item = table->item(row, 0);
            if (item != nullptr && item->text() == QStringLiteral("msg"))
            {
                msgRow = row;
                break;
            }
        }
        QVERIFY2(msgRow >= 0, "Dialog must surface a row for `msg`");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        emit table->cellDoubleClicked(msgRow, 0);

        QCOMPARE(editSpy.count(), 1);
        QCOMPARE(editSpy.takeFirst().at(0).toInt(), msgCol);
    }

    // The columns manager mirrors every `Column` row in the live
    // configuration -- one table row per column, with the visible
    // checkbox in the rightmost cell. This is the smoke test that
    // the dialog is wired to the live model rather than a stale
    // snapshot, and that the Visible cell carries an interactable
    // check state.
    void TestColumnsManagerListsEveryColumn()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        const ColumnsManagerDialog dialog(model);

        auto *table = dialog.findChild<QTableWidget *>();
        QVERIFY(table != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QCOMPARE(table->rowCount(), static_cast<int>(model->Layout().Columns().size()));

        // The Visible cell sits in column 4 (see COL_VISIBLE in
        // columns_manager_dialog.cpp); a row whose underlying
        // column is visible must surface as Qt::Checked.
        constexpr int VISIBLE_COL = 4;
        const QTableWidgetItem *msgVisible = table->item(msgCol, VISIBLE_COL);
        QVERIFY(msgVisible != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QCOMPARE(msgVisible->checkState(), Qt::Checked);
        QVERIFY2(
            (msgVisible->flags() & Qt::ItemIsUserCheckable) != 0,
            "Visible cell must be user-checkable so the in-place toggle works"
        );
    }

    // The dialog only asks for the change. The window makes it, so the header and the menus follow.
    void TestColumnsManagerVisibilityToggleHidesColumn()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        QVERIFY(model->Layout().Columns()[static_cast<size_t>(msgCol)].visible);

        mWindow->findChild<ColumnMenus *>()->ShowManager();
        const ColumnsManagerDialog *dialog = mWindow->findChild<ColumnsManagerDialog *>();
        QVERIFY(dialog != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        auto *table = dialog->findChild<QTableWidget *>();
        QVERIFY(table != nullptr);

        constexpr int VISIBLE_COL = 4;
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QTableWidgetItem *item = table->item(msgCol, VISIBLE_COL);
        QVERIFY(item != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        item->setCheckState(Qt::Unchecked);

        QVERIFY2(
            !model->Layout().Columns()[static_cast<size_t>(msgCol)].visible,
            "Unchecking the Visible cell must flip Column::visible to false"
        );

        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY2(tableView != nullptr, "MainWindow must own a LogTableView");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY2(
            tableView->horizontalHeader()->isSectionHidden(msgCol),
            "Toggle must reach the header (i.e. go via MainWindow::SetColumnVisible, not just the lib mutator)"
        );
    }

    // `MoveSelectedDown` calls `LogModel::MoveColumn`, which both
    // rotates `Configuration().columns` and re-emits header /
    // visibility state to the view. The test verifies the order
    // shift end-to-end: pick the first row, push it one slot down,
    // and assert the two columns swap positions in both the model
    // and the manager table itself.
    void TestColumnsManagerMoveDownReordersColumns()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY2(model->Layout().Columns().size() >= 2, "fixture must yield at least two columns");

        const std::string firstKeys = model->Layout().Columns().front().keys.empty()
                                          ? std::string{}
                                          : model->Layout().Columns().front().keys.front();
        const std::string secondKeys =
            model->Layout().Columns()[1].keys.empty() ? std::string{} : model->Layout().Columns()[1].keys[0];
        QVERIFY2(!firstKeys.empty() && !secondKeys.empty(), "fixture columns must carry stable keys");

        ColumnsManagerDialog dialog(model);
        auto *table = dialog.findChild<QTableWidget *>();
        QVERIFY(table != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        table->selectRow(0);

        dialog.MoveSelectedDown();

        const auto &columns = model->Layout().Columns();
        QVERIFY2(columns.size() >= 2, "Move must not lose columns");
        QCOMPARE(columns[0].keys.empty() ? std::string{} : columns[0].keys.front(), secondKeys);
        QCOMPARE(columns[1].keys.empty() ? std::string{} : columns[1].keys.front(), firstKeys);
        // The manager moves the selection along with the row so the
        // user can drag the same column further down with repeated
        // clicks. (Verifying the selection prevents a regression
        // where a stable index lookup would re-pick the *new* top
        // row by mistake.)
        QCOMPARE(table->currentRow(), 1);
    }

    void TestColumnsManagerAsksToEditTheSelectedColumn()
    {
        QVERIFY(StreamFixtureForColumnTests() >= 0);
        ColumnsManagerDialog dialog(mWindow->ActiveSession()->Model());
        const QSignalSpy editSpy(&dialog, &ColumnsManagerDialog::columnEditRequested);
        auto *table = dialog.findChild<QTableWidget *>();
        QVERIFY(table != nullptr);

        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        table->clearSelection();
        dialog.EditSelected();
        QCOMPARE(editSpy.count(), 0);

        table->selectRow(1);
        dialog.EditSelected();
        QCOMPARE(editSpy, QList<QVariantList>{{1}});
    }

    // The dialog only asks for the edit, so the window has to open the editor for the selected column.
    void TestColumnsManagerEditOpensTheColumnEditor()
    {
        QVERIFY(StreamFixtureForColumnTests() >= 0);
        const LogModel *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY(msgCol >= 0);

        mWindow->findChild<ColumnMenus *>()->ShowManager();
        ColumnsManagerDialog *dialog = mWindow->findChild<ColumnsManagerDialog *>();
        QVERIFY(dialog != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        auto *table = dialog->findChild<QTableWidget *>();
        QVERIFY(table != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        table->selectRow(msgCol);

        // The editor blocks EditSelected until it closes, so a timer renames the column and clicks OK.
        bool edited = false;
        QTimer::singleShot(0, dialog, [&edited] {
            auto *editor = qobject_cast<ColumnEditor *>(QApplication::activeModalWidget());
            if (editor == nullptr)
            {
                return;
            }
            auto *header = editor->findChild<QLineEdit *>();
            const auto *buttons = editor->findChild<QDialogButtonBox *>();
            if (header == nullptr || buttons == nullptr)
            {
                editor->reject();
                return;
            }
            edited = header->text() == QStringLiteral("msg");
            header->setText(QStringLiteral("Message"));
            buttons->button(QDialogButtonBox::Ok)->click();
        });
        dialog->EditSelected();

        QVERIFY2(edited, "the editor must open for the selected column");
        QCOMPARE(model->headerData(msgCol, Qt::Horizontal).toString(), QStringLiteral("Message"));
    }

    void TestColumnEditorOffersEveryTypeByName()
    {
        QVERIFY(StreamFixtureForColumnTests() >= 0);
        const ColumnEditor editor(mWindow->ActiveSession()->Model(), 0);
        const auto *combo = editor.findChild<QComboBox *>();
        QVERIFY(combo != nullptr);

        QStringList names;
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        for (int i = 0; i < combo->count(); ++i)
        {
            names.append(combo->itemText(i));
        }
        const QStringList expected{
            QStringLiteral("Auto-detect"),
            QStringLiteral("Any value (no type check)"),
            QStringLiteral("String"),
            QStringLiteral("Boolean"),
            QStringLiteral("Integer"),
            QStringLiteral("Floating-point"),
            QStringLiteral("Number"),
            QStringLiteral("Time"),
            QStringLiteral("Enumeration"),
            QStringLiteral("Level"),
        };
        QCOMPARE(names, expected);
    }

    // Edge case: Move up on the top row, Move down on the bottom
    // row. Either would push the index out of [0, columnCount());
    // the dialog must clamp instead of asserting or wrapping.
    void TestColumnsManagerMoveAtBoundariesIsNoOp()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const auto initialColumns = model->Layout().Columns();
        QVERIFY2(initialColumns.size() >= 2, "fixture must yield at least two columns");

        ColumnsManagerDialog dialog(model);
        auto *table = dialog.findChild<QTableWidget *>();
        QVERIFY(table != nullptr);

        // Top row: Move up is a no-op.
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        table->selectRow(0);
        dialog.MoveSelectedUp();
        for (size_t i = 0; i < initialColumns.size(); ++i)
        {
            QCOMPARE(model->Layout().Columns()[i].keys, initialColumns[i].keys);
        }

        // Bottom row: Move down is a no-op.
        const int lastRow = static_cast<int>(initialColumns.size()) - 1;
        table->selectRow(lastRow);
        dialog.MoveSelectedDown();
        for (size_t i = 0; i < initialColumns.size(); ++i)
        {
            QCOMPARE(model->Layout().Columns()[i].keys, initialColumns[i].keys);
        }
    }

    // Regression for bug 1: the manager only listened to
    // `modelReset`, `headerDataChanged`, and `columnHealthChanged`.
    // A header-drag (or the streaming timestamp-bubble) reorders
    // columns via `MoveColumn`, which emits
    // `beginMoveColumns`/`endMoveColumns` only -- no
    // `headerDataChanged` follows because the column data is
    // unchanged. Before the fix, the manager's table widget kept
    // its pre-move row order until something else (e.g. a sort
    // toggle) happened to trigger a refresh.
    void TestColumnsManagerRefreshesAfterExternalColumnsMoved()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY2(model->Layout().Columns().size() >= 2, "fixture must yield at least two columns");

        ColumnsManagerDialog dialog(model);
        dialog.show();
        auto *table = dialog.findChild<QTableWidget *>();
        QVERIFY(table != nullptr);

        // Snapshot the pre-move dialog row 0 / row 1 headers so the
        // assertion below sees the actual swap rather than any
        // canonical ordering.
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        const QTableWidgetItem *row0Before = table->item(0, 0);
        const QTableWidgetItem *row1Before = table->item(1, 0);
        QVERIFY(row0Before != nullptr && row1Before != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        const QString headerAt0Before = row0Before->text();
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        const QString headerAt1Before = row1Before->text();
        QVERIFY(headerAt0Before != headerAt1Before);

        // Reorder via the model layer -- the same seam a header drag
        // (`OnSourceColumnsMoved`) goes through. The fix adds a
        // `columnsMoved` -> `Refresh` connection in the dialog, so
        // the manager's rows must now follow this move without any
        // intervening UI event.
        QVERIFY2(model->MoveColumn(0, 1), "MoveColumn must succeed for a 2+ column model");

        // Pump the event loop so the queued-connection (if any) fires
        // before we sample the table widget.
        QCoreApplication::processEvents();

        const QTableWidgetItem *row0After = table->item(0, 0);
        const QTableWidgetItem *row1After = table->item(1, 0);
        QVERIFY(row0After != nullptr && row1After != nullptr);
        QCOMPARE(row0After->text(), headerAt1Before);
        QCOMPARE(row1After->text(), headerAt0Before);
        dialog.close();
    }

    // Duplicate-header disambiguation in the View / Show menus.
    // Qt lets two columns share a header; the stable id is `keys`.
    // Each duplicate gets `header [keys]` so the user can tell
    // them apart.
    void TestDuplicateHeaderDisambiguation()
    {
        QVERIFY(StreamFixtureForColumnTests() >= 0);
        auto *model = mWindow->ActiveSession()->Model();

        // Make column 1's header collide with column 0's so we
        // have a real duplicate. The configuration is read-only
        // through the manager, so we round-trip via Save / Load.
        const auto &columns = model->Layout().Columns();
        QVERIFY2(columns.size() >= 2, "fixture must have at least two columns");

        loglib::LogConfiguration mutated;
        mutated.columns = columns;
        const QString sharedHeader = QString::fromStdString(mutated.columns[0].header);
        mutated.columns[1].header = mutated.columns[0].header;

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString cfgPath = tempDir.filePath(QStringLiteral("dupes.json"));
        loglib::SaveConfiguration(mutated, cfgPath.toStdString(), loglib::SaveScope::Full);
        mWindow->ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(cfgPath)), cfgPath
        );
        QCoreApplication::processEvents();

        QMenu menu;
        mWindow->findChild<FilterController *>()->FillAddMenu(&menu);

        QStringList labels;
        for (const QAction *act : menu.actions())
        {
            labels.append(act->text());
        }
        // Both colliding entries must include a `[...]` disambiguator;
        // a non-colliding entry (any other column) must not.
        int withDisambiguator = 0;
        for (const QString &label : labels)
        {
            if (label.contains(sharedHeader + QStringLiteral(" [")))
            {
                ++withDisambiguator;
            }
        }
        QVERIFY2(withDisambiguator == 2, "both duplicate-headered columns must be told apart in a menu");
    }

    // The Auto-detect choice at the top of the Type combo collapses
    // the (Type::Any, autoDetect=true) pair into a single user-
    // visible entry. Selecting it must restore both fields atomically
    // -- otherwise the column ends up in the legacy "user-pinned Any"
    // state that suppresses promotion.
    void TestColumnEditorAutoDetectChoiceRestoresFlag()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Pre-rescan: the streaming detector already promoted `msg`
        // to `String` because its 200 unique values trip the
        // cardinality bail. We need a column whose post-rescan type
        // is observably different from its pre-edit type, so park
        // `msg` at a deliberately-wrong terminal type first. Picking
        // "Auto-detect" then exercises both the autoDetect flag
        // restoration *and* the rescan that promotes the column
        // back to the detector's preferred type.
        model->Table().SetColumnType(static_cast<size_t>(msgCol), loglib::ColumnType::Integer, false);

        ColumnEditor editor(model, msgCol);
        auto *typeCombo = editor.findChild<QComboBox *>();
        QVERIFY(typeCombo != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        typeCombo->setCurrentIndex(0); // "Auto-detect"
        editor.Apply();

        const auto &updated = model->Layout().Columns()[static_cast<size_t>(msgCol)];
        // The rescan kicks in (bug 4 fix). `msg` carries 200 unique
        // values, so the candidate tracker bails on cardinality and
        // routes to `String`. The autoDetect flag survives the
        // re-route -- consistent with the streaming detector's
        // behaviour, and harmless because `Type::String` columns
        // are not enum-pass-eligible.
        QCOMPARE(updated.type, loglib::ColumnType::String);
        QVERIFY2(updated.autoDetect, "Auto-detect choice must restore autoDetect=true");
    }
};

QTEST_MAIN(ColumnEditorWindowTest)
#include "column_editor_window_test.moc"
