#include "apptest_support.hpp"
#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/row_actions.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/preferences_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "models/histogram_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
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
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/core/log_level.hpp>
#include <loglib/time/time_zone_context.hpp>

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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class PreferencesEditorWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    /// Integration: a streamed `Type::Level` column makes
    /// `LogModel::data(Qt::BackgroundRole)` return the cached
    /// theme brush for styled levels and an empty QVariant for
    /// unstyled ones.
    void TestLogModelDataReturnsThemeBackground()
    {
        // The fixture owns a `ThemeControl` and threads it into
        // `MainWindow` + `LogModel`; force Light for determinism.
        QVERIFY(mTheme != nullptr);
        TestSettings().SetTheme(QStringLiteral("Light"));
        const QBrush expectedErrorBg = mTheme->Style().BackgroundFor(loglib::LogLevel::Error);
        QVERIFY2(expectedErrorBg.style() != Qt::NoBrush, "the Light theme must define an Error background brush");
        const QBrush expectedInfoBg = mTheme->Style().BackgroundFor(loglib::LogLevel::Info);
        QCOMPARE(expectedInfoBg.style(), Qt::NoBrush);

        // Stream a tiny fixture so `level` promotes to `Type::Level`.
        const QStringList levels{
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
            QStringLiteral("trace"),
            QStringLiteral("fatal"),
        };
        QStringList lines;
        lines.reserve(300);
        for (int i = 0; i < 300; ++i)
        {
            lines.append(QStringLiteral(R"({"level": "%1"})").arg(levels[i % levels.size()]));
        }
        const TempJsonFile fixture(lines);

        const StreamingRun run = RunStreaming(fixture.Path(), mTheme);
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);

        const int levelCol = ColumnByHeader(*run.model, QStringLiteral("level"));
        QVERIFY2(levelCol >= 0, "level column must exist");

        // Row 0 = Info (unstyled) -> empty QVariant.
        const QModelIndex infoIndex = run.model->index(0, levelCol);
        const QVariant infoBg = run.model->data(infoIndex, Qt::BackgroundRole);
        QVERIFY2(!infoBg.isValid(), "Info row must defer to the palette (empty QVariant)");

        // Row 2 = Error (styled) -> theme brush.
        const QModelIndex errorIndex = run.model->index(2, levelCol);
        const QVariant errorBg = run.model->data(errorIndex, Qt::BackgroundRole);
        QVERIFY2(errorBg.isValid(), "Error row must carry the theme background brush");
        const auto actualErrorBg = qvariant_cast<QBrush>(errorBg);
        QCOMPARE(actualErrorBg.color(), expectedErrorBg.color());

        // Row 5 = Fatal -> bold font via FontRole.
        const QModelIndex fatalIndex = run.model->index(5, levelCol);
        const QVariant fatalFont = run.model->data(fatalIndex, Qt::FontRole);
        QVERIFY2(fatalFont.isValid(), "Fatal row must carry a bold font (theme sets bold=true)");
        QVERIFY(qvariant_cast<QFont>(fatalFont).bold());
    }

    // A theme with a header icon and no text of its own for the
    // header keeps the name of the column next to the icon.
    void TestLevelHeaderShowsItsIconAndItsName()
    {
        QVERIFY(mTheme != nullptr);
        TestSettings().SetTheme(QStringLiteral("Light"));
        QVERIFY2(mTheme->Style().HasLevelColumnOverride(), "shipped Light theme must opt into icon mode");
        QVERIFY2(!mTheme->Style().LevelColumnHeaderIcon().isNull(), "shipped Light theme must ship a `headerIcon`");
        QVERIFY2(
            !mTheme->Style().LevelColumnHeaderTextOverride().has_value(),
            "shipped Light theme must not set an explicit `header`"
        );

        const QStringList lines{
            QStringLiteral(R"({"level": "info"})"),
            QStringLiteral(R"({"level": "warn"})"),
        };
        const TempJsonFile fixture(lines);
        const StreamingRun run = RunStreaming(fixture.Path(), mTheme);
        QCOMPARE(run.cancelled, false);
        QVERIFY(run.model != nullptr);

        const int levelCol = ColumnByHeader(*run.model, QStringLiteral("level"));
        QVERIFY2(levelCol >= 0, "level column must resolve via configured Column::header");

        QCOMPARE(run.model->headerData(levelCol, Qt::Horizontal, Qt::DisplayRole).toString(), QStringLiteral("level"));
        QVERIFY(!run.model->headerData(levelCol, Qt::Horizontal, Qt::DecorationRole).value<QIcon>().isNull());

        // Tooltip still names the column.
        const QString tooltip = run.model->headerData(levelCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(
            tooltip.contains(QStringLiteral("level")),
            qPrintable(QStringLiteral("tooltip must keep naming the column, got '%1'").arg(tooltip))
        );

        run.model->SetShowLevelIcons(false);
        QCOMPARE(run.model->headerData(levelCol, Qt::Horizontal, Qt::DisplayRole).toString(), QStringLiteral("level"));
        QVERIFY(!run.model->headerData(levelCol, Qt::Horizontal, Qt::DecorationRole).isValid());
    }

    // Regression: `LevelCellDelegate::paint` must (1) actually
    // render the pill, (2) hard-clip to `option.rect` so a narrow
    // column can't bleed into the neighbour, and (3) fall back to
    // the base delegate when icon mode is off. The pixmap probe
    // pins the visual contract -- a change to the insets, clip,
    // gate, or pill-brush resolution surfaces as a pixel diff.
    void TestLevelCellDelegatePaintsPillAndClipsToRect()
    {
        QVERIFY(mTheme != nullptr);
        // Dark ships a concrete Info pill (`#1E3A5F`) to assert
        // against; pinning to a fixed theme keeps the test stable.
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QVERIFY(mTheme->Style().HasLevelColumnOverride());
        const QBrush expectedPill = mTheme->Style().PillBackgroundFor(loglib::LogLevel::Info);
        QVERIFY2(expectedPill.style() != Qt::NoBrush, "Dark theme must define an Info pill background");
        const QColor expectedPillColor = expectedPill.color();
        QVERIFY(expectedPillColor.isValid());

        // Minimal fixture so the rank cache resolves `info`.
        const QStringList lines{
            QStringLiteral(R"({"level": "info"})"),
            QStringLiteral(R"({"level": "info"})"),
        };
        const TempJsonFile fixture(lines);
        const StreamingRun run = RunStreaming(fixture.Path(), mTheme);
        QCOMPARE(run.cancelled, false);
        QVERIFY(run.model != nullptr);
        run.model->SetShowLevelIcons(true);
        QVERIFY(run.model->LevelColumnInfo().ShowsIcons());

        const int levelCol = ColumnByHeader(*run.model, QStringLiteral("level"));
        QVERIFY2(levelCol >= 0, "fixture must resolve a level column");
        const QModelIndex cell = run.model->index(0, levelCol);
        QVERIFY(cell.isValid());

        const LevelCellDelegate delegate(*mTheme);

        // Pixmap > cell rect, filled with a sentinel colour. Any
        // sentinel pixel changing after `paint` means the clip
        // leaked.
        constexpr int CELL_WIDTH = 64;
        constexpr int CELL_HEIGHT = 24;
        constexpr int OUTSIDE_MARGIN = 8;
        constexpr int PIXMAP_WIDTH = CELL_WIDTH + (2 * OUTSIDE_MARGIN);
        constexpr int PIXMAP_HEIGHT = CELL_HEIGHT + (2 * OUTSIDE_MARGIN);
        const QColor sentinel(0xFF, 0x00, 0xFF); // magenta -- not used by Dark theme.

        QPixmap pix(PIXMAP_WIDTH, PIXMAP_HEIGHT);
        pix.fill(sentinel);

        QStyleOptionViewItem option;
        option.rect = QRect(OUTSIDE_MARGIN, OUTSIDE_MARGIN, CELL_WIDTH, CELL_HEIGHT);
        option.state = QStyle::State_Enabled;
        option.widget = nullptr;

        {
            QPainter painter(&pix);
            delegate.paint(&painter, option, cell);
        }
        const QImage image = pix.toImage();

        // (1) Pill paint ran: at least one sampled pixel inside
        // the inset matches the theme's pill colour. Sampling a
        // ring avoids false negatives from AA edges and DPR
        // rounding.
        constexpr int PILL_PROBE_INSET = 6;
        const QPoint sampleCentre = option.rect.center();
        const std::array<QPoint, 5> samples = {
            sampleCentre,
            QPoint(option.rect.left() + PILL_PROBE_INSET, sampleCentre.y()),
            QPoint(option.rect.right() - PILL_PROBE_INSET, sampleCentre.y()),
            QPoint(sampleCentre.x(), option.rect.top() + PILL_PROBE_INSET),
            QPoint(sampleCentre.x(), option.rect.bottom() - PILL_PROBE_INSET),
        };
        const auto colorsMatch = [](QRgb actual, const QColor &expected) {
            // Per-channel tolerance covers AA edges + a swapped
            // compositing mode in any installed stylesheet.
            constexpr int CHANNEL_TOLERANCE = 3;
            return std::abs(qRed(actual) - expected.red()) <= CHANNEL_TOLERANCE &&
                   std::abs(qGreen(actual) - expected.green()) <= CHANNEL_TOLERANCE &&
                   std::abs(qBlue(actual) - expected.blue()) <= CHANNEL_TOLERANCE;
        };
        const bool pillVisible = std::ranges::any_of(samples, [&](const QPoint &pt) {
            return colorsMatch(image.pixel(pt), expectedPillColor);
        });
        QVERIFY2(pillVisible, "expected at least one pixel inside the cell to match the Dark Info pill brush");

        // (2) Clip held: every pixel outside the cell rect is
        // still the sentinel.
        for (int y = 0; y < PIXMAP_HEIGHT; ++y)
        {
            for (int x = 0; x < PIXMAP_WIDTH; ++x)
            {
                if (option.rect.contains(x, y))
                {
                    continue;
                }
                const QRgb actual = image.pixel(x, y);
                QVERIFY2(
                    qRed(actual) == 0xFF && qGreen(actual) == 0x00 && qBlue(actual) == 0xFF,
                    qPrintable(QStringLiteral("delegate painted outside option.rect at (%1, %2); RGBA=#%3")
                                   .arg(x)
                                   .arg(y)
                                   .arg(QString::number(actual, 16)))
                );
            }
        }

        // (3) Icon mode off: the delegate forwards to the base
        // class. Observed as "pill colour no longer at the
        // centre sample"; the exact fallback colour is palette-
        // dependent so we don't pin it.
        run.model->SetShowLevelIcons(false);
        QVERIFY(!run.model->LevelColumnInfo().ShowsIcons());
        pix.fill(sentinel);
        {
            QPainter painter(&pix);
            delegate.paint(&painter, option, cell);
        }
        const QImage offModeImage = pix.toImage();
        QVERIFY2(
            !colorsMatch(offModeImage.pixel(sampleCentre), expectedPillColor),
            "with icon mode disabled the delegate must not paint the pill"
        );
    }

    // Regression: a theme switch must repaint the visible rows.
    // Symptom of failure: rows keep the old level colours until
    // the user scrolls or resizes the table.
    void TestThemeSwitchRefreshesLogTableRows()
    {
        QVERIFY(mTheme != nullptr);

        // Tiny multi-level fixture to get a themed Error row.
        const QStringList lines{
            QStringLiteral(R"({"level": "info"})"),
            QStringLiteral(R"({"level": "error"})"),
            QStringLiteral(R"({"level": "warn"})"),
        };
        const TempJsonFile fixture(lines);

        TestSettings().SetTheme(QStringLiteral("Light"));
        const StreamingRun run = RunStreaming(fixture.Path(), mTheme);
        QCOMPARE(run.cancelled, false);
        QVERIFY(run.model != nullptr);

        const int levelCol = ColumnByHeader(*run.model, QStringLiteral("level"));
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        // Locate the Error row by display value (robust to reorders).
        int errorRow = -1;
        for (int r = 0; r < run.model->rowCount(); ++r)
        {
            if (run.model->data(run.model->index(r, levelCol), Qt::DisplayRole).toString() == QStringLiteral("error"))
            {
                errorRow = r;
                break;
            }
        }
        QVERIFY2(errorRow >= 0, "fixture must include an Error-level row");

        const QModelIndex errorIndex = run.model->index(errorRow, levelCol);
        const QVariant lightErrorBg = run.model->data(errorIndex, Qt::BackgroundRole);
        QVERIFY2(lightErrorBg.isValid(), "Light theme must style the Error row background");
        const auto lightBrush = qvariant_cast<QBrush>(lightErrorBg);

        // Flip to Dark; `ThemeControl` rebuilds its cache so the
        // next `data()` call sees the new brush.
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCoreApplication::processEvents();

        const QVariant darkErrorBg = run.model->data(errorIndex, Qt::BackgroundRole);
        QVERIFY2(darkErrorBg.isValid(), "Dark theme must style the Error row background");
        const auto darkBrush = qvariant_cast<QBrush>(darkErrorBg);
        QVERIFY2(
            lightBrush.color() != darkBrush.color(),
            qPrintable(QStringLiteral(
                           "Error row background must differ between Light and Dark themes; "
                           "got light=%1, dark=%2"
            )
                           .arg(lightBrush.color().name(), darkBrush.color().name()))
        );

        // Inverse: Light -> Dark -> Light returns the original brush.
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCoreApplication::processEvents();
        const auto lightBrushAgain = qvariant_cast<QBrush>(run.model->data(errorIndex, Qt::BackgroundRole));
        QCOMPARE(lightBrushAgain.color(), lightBrush.color());
    }

    // Regression: a theme switch must emit `dataChanged` on the
    // styled roles so the view drops its per-item style cache.
    // `viewport()->update()` alone doesn't reliably invalidate it.
    void TestLocalTimestampsShowAsWrittenInTheDisplayZone()
    {
        // A file with timestamps that name no zone is read in the application's zone and shown in it, so the
        // cells show the text as written, and the stored instant is that wall clock converted to UTC.
        const QStringList lines{
            QStringLiteral(R"({"timestamp":"2024-04-28 10:00:01","msg":"first"})"),
            QStringLiteral(R"({"timestamp":"2024-04-28 10:00:02","msg":"second"})"),
            QStringLiteral(R"({"timestamp":"2024-07-01 23:30:00","msg":"summer"})"),
        };
        const TempJsonFile fixture(lines);
        mWindow->Opener()->Open({fixture.Path()});
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");
        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        if (finishedSpy.count() == 0)
        {
            finishedSpy.wait(60000);
        }
        QCOMPARE(model->rowCount(), 3);
        const int timeCol = ColumnByHeader(*model, QStringLiteral("timestamp"));
        QVERIFY2(timeCol >= 0, "timestamp column must exist");

        QCOMPARE(
            model->data(model->index(0, timeCol), Qt::DisplayRole).toString(), QStringLiteral("2024-04-28 10:00:01.000")
        );
        QCOMPARE(
            model->data(model->index(2, timeCol), Qt::DisplayRole).toString(), QStringLiteral("2024-07-01 23:30:00.000")
        );

        constexpr std::int64_t MICROS_2024_04_28_10_00_02 = 1'714'298'402'000'000;
        const std::int64_t expectedUtc = TestTimeZone().LocalToUtc(MICROS_2024_04_28_10_00_02);
        QCOMPARE(
            static_cast<std::int64_t>(
                model->data(model->index(1, timeCol), LogModelItemDataRole::SortRole).toLongLong()
            ),
            expectedUtc
        );
    }

    void TestThemeSwitchEmitsDataChangedOnLogTable()
    {
        QVERIFY(mTheme != nullptr);
        // Stream into the live `MainWindow` to observe the
        // production-wired `LogModel`.
        const QStringList lines{
            QStringLiteral(R"({"level": "info"})"),
            QStringLiteral(R"({"level": "error"})"),
            QStringLiteral(R"({"level": "warn"})"),
        };
        const TempJsonFile fixture(lines);
        TestSettings().SetTheme(QStringLiteral("Light"));
        mWindow->Opener()->Open({fixture.Path()});
        // Pump until `streamingFinished` arrives (queued connection).
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");
        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        if (finishedSpy.count() == 0)
        {
            finishedSpy.wait(60000);
        }
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(model->rowCount() > 0, "fixture must produce at least one streamed row");

        const QSignalSpy spy(model, &QAbstractItemModel::dataChanged);
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCoreApplication::processEvents();

        // At least one `dataChanged` must cover a styled role.
        // Other (e.g. anchor-related) notifications can ride along.
        bool foundStyledNotification = false;
        for (int i = 0; i < spy.count(); ++i)
        {
            const QList<QVariant> &args = spy.at(i);
            QVERIFY2(args.size() >= 3, "dataChanged must carry topLeft, bottomRight, roles");
            const auto roles = args.at(2).value<QList<int>>();
            // Empty roles = "all roles changed" in Qt; counts as styled.
            if (roles.isEmpty() || roles.contains(Qt::BackgroundRole) || roles.contains(Qt::ForegroundRole) ||
                roles.contains(Qt::FontRole))
            {
                foundStyledNotification = true;
                break;
            }
        }
        QVERIFY2(
            foundStyledNotification,
            "Theme switch must emit a dataChanged covering BackgroundRole / ForegroundRole / FontRole "
            "(or all roles) so the table view refreshes the row tints."
        );
    }

    /** A row without a color of its own takes the background of the new theme. */
    void TestThemeSwitchRepaintsPlainRows()
    {
        const ScopedAppearance appearance(*mTheme);
        const TempJsonFile fixture({QStringLiteral(R"({"level": "info"})"), QStringLiteral(R"({"level": "error"})")});
        TestSettings().SetTheme(QStringLiteral("Light"));
        mWindow->show();
        mWindow->Opener()->Open({fixture.Path()});
        auto *const table = mWindow->findChild<QTableView *>();
        QVERIFY(table != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(table->model()->rowCount(), 2, 60000);

        const auto background = [table] {
            const QRect cell = table->visualRect(table->model()->index(0, 0));
            const QPixmap picture = table->viewport()->grab(QRect(cell.topLeft() + QPoint(1, 1), QSize(1, 1)));
            return picture.toImage().pixelColor(0, 0).rgb();
        };
        const QRgb light = background();
        QCOMPARE(light, QApplication::palette().color(QPalette::Base).rgb());
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QTRY_COMPARE(background(), QApplication::palette().color(QPalette::Base).rgb());
        QVERIFY(background() != light);
    }

    // Row colors come from the level, so they go with the type and return
    // with it.
    void TestLevelRowColorsFollowTypeChange()
    {
        QVERIFY(mTheme != nullptr);
        TestSettings().SetTheme(QStringLiteral("Light"));
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);
        LevelStream stream(*model);
        stream.Append({"error", "info", "warn"});
        const auto background = [&] { return model->index(0, 0).data(Qt::BackgroundRole); };
        QVERIFY(background().isValid());

        stream.Append({"access", "audit"});
        QCOMPARE(stream.Type(), loglib::ColumnType::Enumeration);
        QVERIFY(!background().isValid());

        stream.Append(std::vector<std::string>(300, "info"));
        QCOMPARE(stream.Type(), loglib::ColumnType::Level);
        QVERIFY(background().isValid());
        model->EndStreaming(false);
    }

    /** The window is wide enough for its content, which has no horizontal scroll bar. */
    void TestPreferencesFitsItsContent()
    {
        PreferencesEditor editor(TestSettings(), TestPrompts(), TestRemembered(), *mTheme, mWindow);
        editor.show();
        QVERIFY(QTest::qWaitForWindowExposed(&editor));
        auto *const pages = editor.findChild<QListWidget *>(QStringLiteral("preferencesPages"));
        const auto *const stack = editor.findChild<QStackedWidget *>();
        for (int page = 0; page < stack->count(); ++page)
        {
            pages->setCurrentRow(page);
            QCoreApplication::processEvents();
            const auto *const area = qobject_cast<QScrollArea *>(stack->currentWidget());
            QVERIFY(area != nullptr);
            QVERIFY(editor.rect().contains(QRect(area->mapTo(&editor, QPoint(0, 0)), area->size())));
            QVERIFY(area->widget()->width() <= area->viewport()->width());
        }
        pages->setCurrentRow(0);
    }

    /** What can be tried out comes back, and the rest was never saved. */
    void TestPreferencesCancelRestoresEveryPage()
    {
        TestSettings().SetTheme(QStringLiteral("Dark"));
        auto *const editor = mWindow->findChild<PreferencesEditor *>();
        QVERIFY(editor != nullptr);
        editor->UpdateFields();
        editor->show();
        auto *const pages = editor->findChild<QListWidget *>(QStringLiteral("preferencesPages"));
        const auto *const stack = editor->findChild<QStackedWidget *>();
        QVERIFY(pages != nullptr && stack != nullptr);
        QCOMPARE(pages->count(), 4);
        QCOMPARE(stack->count(), 4);

        const auto toggled = [editor] {
            QList<bool> states;
            for (const char *const name : {
                     "showLevelIcons",
                     "highContrastLevels",
                     "streamNewestFirst",
                     "fileNewestFirst",
                     "restoreLastSession",
                     "listenAgainAtStart",
                 })
            {
                states.append(editor->findChild<QCheckBox *>(QString::fromLatin1(name))->isChecked());
            }
            return states;
        };
        const auto numbers = [editor] {
            return QList<int>{
                editor->findChild<QSpinBox *>(QStringLiteral("retentionLines"))->value(),
                editor->findChild<QSpinBox *>(QStringLiteral("maxRecentSessions"))->value(),
                editor->findChild<QComboBox *>(QStringLiteral("overviewRailWidthCombo"))->currentIndex(),
            };
        };
        const QList<bool> togglesBefore = toggled();
        const QList<int> numbersBefore = numbers();
        const bool iconsBefore = TestSettings().ShowLevelIcons();
        for (int page = 0; page < pages->count(); ++page)
        {
            pages->setCurrentRow(page);
            QCOMPARE(stack->currentIndex(), page);
            // Restoring the session last, because it decides whether the box after it can be used.
            for (QCheckBox *const box : stack->currentWidget()->findChildren<QCheckBox *>())
            {
                if (box->objectName() != QStringLiteral("logFontShowAllCheck"))
                {
                    box->toggle();
                }
            }
            for (QSpinBox *const box : stack->currentWidget()->findChildren<QSpinBox *>())
            {
                box->stepUp();
            }
        }
        QVERIFY(toggled() != togglesBefore);
        QVERIFY(TestSettings().ShowLevelIcons() != iconsBefore);

        const LogFontChoice changedFont = TestSettings().LogFont();
        editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Cancel)->click();
        QVERIFY(!editor->isVisible());
        QVERIFY(TestSettings().LogFont() != changedFont);
        QCOMPARE(TestSettings().ShowLevelIcons(), iconsBefore);
        editor->UpdateFields();
        QCOMPARE(toggled(), togglesBefore);
        QCOMPARE(numbers(), numbersBefore);
        // The next dialog opens on the page that was used last.
        PreferencesEditor other(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
        QCOMPARE(other.findChild<QListWidget *>(QStringLiteral("preferencesPages"))->currentRow(), pages->count() - 1);
        pages->setCurrentRow(0);
    }

    void TestEscapeClosesPreferences()
    {
        auto *editor = mWindow->findChild<PreferencesEditor *>();
        QVERIFY2(editor != nullptr, "MainWindow must own a PreferencesEditor");
        editor->UpdateFields();
        editor->show();
        editor->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(editor));
        QTest::keyClick(editor, Qt::Key_Escape);
        QTRY_VERIFY(!editor->isVisible());
    }

    /** Without a restored session there is no tab that could listen, so the second choice depends on the first. */
    void TestPreferencesEditorOffersToListenAgain()
    {
        const auto restore = qScopeGuard([] {
            TestSettings().SetRestoreLastSession(true);
            TestSettings().SetListenAgainAtStart(true);
        });
        auto *const editor = mWindow->findChild<PreferencesEditor *>();
        QVERIFY(editor != nullptr);
        editor->UpdateFields();
        auto *const listenAgain = editor->findChild<QCheckBox *>(QStringLiteral("listenAgainAtStart"));
        QVERIFY(listenAgain != nullptr);
        QVERIFY(listenAgain->isChecked() && listenAgain->isEnabled());
        listenAgain->setChecked(false);
        for (QPushButton *const button : editor->findChildren<QPushButton *>())
        {
            if (button->text() == QStringLiteral("OK"))
            {
                button->click();
            }
        }
        QVERIFY(!TestSettings().ListenAgainAtStart());

        TestSettings().SetRestoreLastSession(false);
        editor->UpdateFields();
        QVERIFY(!listenAgain->isEnabled());
    }

    // Live preview + rollback: toggling Preferences checkboxes
    // updates the model + theme immediately, and Cancel/X-close
    // rewinds to the pre-dialog state.
    void TestPreferencesEditorLevelIconsLivePreviewAndRevert()
    {
        QVERIFY(mTheme != nullptr);

        // Baseline showLevelIcons=true so toggling off is a real
        // change. Built-in themes ship `levelColumnOverride`.
        TestSettings().SetShowLevelIcons(true);
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCoreApplication::processEvents();
        QVERIFY(mTheme->Style().HasLevelColumnOverride());
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);
        QVERIFY(model->LevelColumnInfo().ShowsIcons());

        auto *editor = mWindow->findChild<PreferencesEditor *>();
        QVERIFY2(editor != nullptr, "MainWindow must own a PreferencesEditor");
        editor->UpdateFields();
        QCheckBox *const checkbox = editor->findChild<QCheckBox *>(QStringLiteral("showLevelIcons"));
        QVERIFY2(checkbox != nullptr, "Preferences must expose a `Show level icons` checkbox");
        // Explicit null-check for clang-analyzer (it doesn't model
        // QVERIFY2's early return).
        if (checkbox == nullptr)
        {
            return;
        }
        QVERIFY(checkbox->isChecked());

        checkbox->setChecked(false);
        QCoreApplication::processEvents();
        QVERIFY2(!model->LevelColumnInfo().ShowsIcons(), "Untoggling the checkbox must live-preview icon mode OFF");

        // X-close triggers `closeEvent` revert.
        editor->close();
        QCoreApplication::processEvents();

        QVERIFY2(
            model->LevelColumnInfo().ShowsIcons(),
            "Closing the dialog without Ok must revert the level-icons live preview to the initial state"
        );
        QVERIFY(TestSettings().ShowLevelIcons());
    }

    /** Like the test of the level icons, for the high contrast colors. */
    void TestPreferencesEditorHighContrastLivePreviewAndRevert()
    {
        QVERIFY(mTheme != nullptr);

        // Baseline highContrast=false on a theme with a
        // `levelsHighContrast` block so the checkbox is enabled.
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCoreApplication::processEvents();
        QVERIFY(mTheme->Style().HasLevelsHighContrast());
        TestSettings().SetHighContrastLevels(false);
        const auto errorRow = [this] { return mTheme->Style().BackgroundFor(loglib::LogLevel::Error).color(); };
        const QColor plain = errorRow();

        auto *editor = mWindow->findChild<PreferencesEditor *>();
        QVERIFY2(editor != nullptr, "MainWindow must own a PreferencesEditor");
        editor->UpdateFields();

        QCheckBox *const checkbox = editor->findChild<QCheckBox *>(QStringLiteral("highContrastLevels"));
        QVERIFY2(checkbox != nullptr, "Preferences must expose a `High contrast levels` checkbox");
        // Explicit null-check for clang-analyzer (see sibling test).
        if (checkbox == nullptr)
        {
            return;
        }
        QVERIFY(!checkbox->isChecked());

        // Live preview: the rows change at once.
        checkbox->setChecked(true);
        QCoreApplication::processEvents();
        QVERIFY2(errorRow() != plain, "Toggling the checkbox must live-preview high contrast ON");

        // X-close reverts via `closeEvent`.
        editor->close();
        QCoreApplication::processEvents();

        QVERIFY2(errorRow() == plain, "Closing the dialog without Ok must revert the high-contrast live preview");
        QVERIFY(!TestSettings().HighContrastLevels());
    }

    // Regression: closing the Preferences window via the X button
    // must revert a live-previewed theme to the persisted selection.
    // Without the `closeEvent` override the Dark preview leaked
    // past the dialog until the next app restart.
    void TestPreferencesEditorCloseEventRevertsThemePreview()
    {
        QVERIFY(mTheme != nullptr);

        TestSettings().SetTheme(QStringLiteral("Light"));
        PreferencesEditor editor(TestSettings(), TestPrompts(), TestRemembered(), *mTheme);
        auto *themes = editor.findChild<QComboBox *>(QStringLiteral("themeCombo"));
        QVERIFY(themes != nullptr);
        const int dark = themes->findData(QStringLiteral("Dark"));
        QVERIFY(dark >= 0);

        themes->setCurrentIndex(dark);
        emit themes->activated(dark);
        QCOMPARE(mTheme->ActiveSelection(), QStringLiteral("Dark"));

        // The same as the X button of the window.
        editor.close();
        QCOMPARE(mTheme->ActiveSelection(), QStringLiteral("Light"));
        QCOMPARE(TestSettings().Theme(), QStringLiteral("Light"));
    }

    // A window can be deleted while its preferences are still open, and
    // only then the old look comes back. The window follows the theme,
    // so it must still be complete at that moment.
    void TestDeletingAWindowEndsItsThemePreview()
    {
        QVERIFY(mTheme != nullptr);

        TestSettings().SetTheme(QStringLiteral("Light"));
        auto window = std::make_unique<TestWindow>(mTheme);
        auto *themes = window->findChild<QComboBox *>(QStringLiteral("themeCombo"));
        QVERIFY(themes != nullptr);
        const int dark = themes->findData(QStringLiteral("Dark"));
        QVERIFY(dark >= 0);
        themes->setCurrentIndex(dark);
        emit themes->activated(dark);
        QCOMPARE(mTheme->ActiveSelection(), QStringLiteral("Dark"));

        bool windowWasComplete = false;
        const QObject *const shell = window.get();
        const QMetaObject::Connection connection = connect(mTheme, &ThemeControl::themeChanged, this, [&] {
            windowWasComplete = shell->metaObject() == &MainWindow::staticMetaObject;
        });
        window.reset();
        disconnect(connection);
        QVERIFY(windowWasComplete);
        QCOMPARE(mTheme->ActiveSelection(), QStringLiteral("Light"));
        QCOMPARE(TestSettings().Theme(), QStringLiteral("Light"));
    }
};

QTEST_MAIN(PreferencesEditorWindowTest)
#include "preferences_editor_window_test.moc"
