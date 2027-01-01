#include "application/single_instance_guard.hpp"
#include "apptest_support.hpp"
#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/record_details_controller.hpp"
#include "commands/row_actions.hpp"
#include "condition_fields.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/network_stream_dialog.hpp"
#include "dialogs/preferences_editor.hpp"
#include "dialogs/regex_templates_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "filter_conditions.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/parse_error_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "settings/app_settings.hpp"
#include "settings/regex_template_registry.hpp"
#include "support/qstring_path.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_appearance.hpp"
#include "theme/anchor_colors.hpp"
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

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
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
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class MainWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    void TestWindowTitle()
    {
        // Idle title carries the `[*]` modified-marker placeholder. Qt
        // strips it from the rendered title when `isWindowModified()` is
        // false, but the getter returns the raw string verbatim.
        QCOMPARE(mWindow->windowTitle(), QString("Structured Log Viewer[*]"));
        QVERIFY(!mWindow->isWindowModified());
    }

    void TestWindowIcon()
    {
        const ScopedAppearance appearance(*mTheme);
        QVERIFY(!mWindow->windowIcon().isNull());
    }

    /** A black icon cannot be seen on a dark title bar, so a dialog that is open has to follow the theme too. */
    void TestOpenDialogFollowsTheIconOfTheTheme()
    {
        const ScopedAppearance appearance(*mTheme);
        constexpr QSize ICON_SIZE{32, 32};
        auto *editor = mWindow->findChild<PreferencesEditor *>();
        QVERIFY(editor != nullptr);
        TestSettings().SetTheme(QStringLiteral("Dark"));
        editor->show();
        QVERIFY(editor->windowHandle() != nullptr);
        const QImage dark = editor->windowHandle()->icon().pixmap(ICON_SIZE).toImage();
        QCOMPARE(dark, mWindow->windowHandle()->icon().pixmap(ICON_SIZE).toImage());
        TestSettings().SetTheme(QStringLiteral("Light"));
        const QImage light = editor->windowHandle()->icon().pixmap(ICON_SIZE).toImage();
        editor->hide();
        QCOMPARE(light, mWindow->windowHandle()->icon().pixmap(ICON_SIZE).toImage());
        QVERIFY(light != dark);
    }

    // Regression: after `ApplyAdvancedFilterResult` commits a tree
    // whose root is not a Leaf / And-of-Leaves (e.g. `NOT msg:m1`,
    // `msg:a OR msg:b`), `mFilters` is empty but the expression
    // is non-match-all -- rows are actively being filtered.
    // `actionClearAllFilters` correctly stays enabled (its gate is
    // `AcceptsEverything(expression)`), but the status-bar button used to
    // gate on `!mFilters.empty()` and hide itself, leaving the
    // user with no visible affordance to clear the filter. Both must
    // now agree: button visible + action enabled whenever the
    // expression is non-match-all.
    void TestStatusBarClearButtonVisibleForAdvancedOnlyExpression()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;

        auto *button = mWindow->findChild<QPushButton *>(QStringLiteral("clearFiltersStatusButton"));
        QVERIFY2(button != nullptr, "MainWindow must own the clear-filters status button");
        auto *clearAction = mWindow->findChild<QAction *>(QStringLiteral("actionClearAllFilters"));
        QVERIFY2(clearAction != nullptr, "MainWindow must own actionClearAllFilters");

        // Precondition: button hidden, action disabled with no filter.
        //
        // clang-analyzer-core.CallAndMessage sees `button` reach
        // this line while still `nullptr` (the preceding QVERIFY2
        // is a macro that expands to an early-return, but the
        // analyzer models both branches). Suppressed because the
        // macro's contract is "return on failure" and the test
        // would abort long before the deref otherwise.
        QCoreApplication::processEvents();
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
        QVERIFY2(button->isHidden(), "clear-filters button must start hidden");
        QVERIFY2(!clearAction->isEnabled(), "clear-all action must start disabled");

        // An Or has no entry in the Filters menu, so the session lists no filter for it.
        loglib::FilterExpression advancedTree = loglib::MakeOr({
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"},
                }
            ),
        });
        mWindow->ActiveSession()->Filters().SetExpression(std::move(advancedTree));
        QCoreApplication::processEvents();

        // The invariant this test pins: even with `mFilters`
        // empty, the button follows the compiled expression like the
        // action does.
        QVERIFY2(mWindow->ActiveSession()->Filters().ById().empty(), "Advanced-only commit must not populate mFilters");
        QVERIFY2(
            !loglib::AcceptsEverything(mWindow->ActiveSession()->View().expression),
            "Advanced OR tree must produce a non-match-all expression"
        );
        QVERIFY2(clearAction->isEnabled(), "clear-all action must be enabled with an active Advanced tree");
        QVERIFY2(
            !button->isHidden(),
            "clear-filters status button must stay visible while an Advanced tree is filtering rows"
        );

        // Symmetry: triggering the action must hide the button again.
        clearAction->trigger();
        QCoreApplication::processEvents();
        QVERIFY2(button->isHidden(), "clear-filters button must re-hide after clearing an Advanced tree");
        QVERIFY2(!clearAction->isEnabled(), "clear-all action must disable after clearing an Advanced tree");
    }

    // Item 1: the persistent primary toolbar exists, is movable, and
    // sits in the top dock area. `objectName` is the contract that
    // `restoreState()` keys on; if it ever drifts we lose persisted
    // dock geometry across restarts.
    void TestMainToolbarExistsMovableAndOnTop()
    {
        auto *toolbar = mWindow->findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        QVERIFY2(toolbar != nullptr, "MainWindow must own the primary toolbar");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(toolbar->isMovable(), "primary toolbar must be user-movable");
        QCOMPARE(toolbar->allowedAreas(), Qt::ToolBarAreas(Qt::AllToolBarAreas));
        QCOMPARE(mWindow->toolBarArea(toolbar), Qt::TopToolBarArea);
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Item 1: the primary toolbar exposes the agreed action set in
    // the agreed order. Pinned against drift -- any future tweak
    // (re-order, remove, add) has to update this list deliberately
    // rather than slipping into the diff.
    void TestMainToolbarActionsInOrder()
    {
        auto *toolbar = mWindow->findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        QVERIFY2(toolbar != nullptr, "MainWindow must own the primary toolbar");

        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        // Sentinel values: `__sep` for a `QAction::isSeparator()`
        // boundary, `__widget` for an `addWidget`-inserted custom
        // control (split button, spacer). Comparing in two stages
        // keeps the assertion message readable.
        const QStringList expected = {
            QStringLiteral("actionOpen"),
            QStringLiteral("__widget"), // openStreamSplitButton
            QStringLiteral("__sep"),
            QStringLiteral("__widget"), // addFilterSplitButton
            QStringLiteral("__widget"), // clearFiltersSplitButton
            QStringLiteral("__widget"), // sortBySplitButton
            QStringLiteral("actionClearSort"),
            QStringLiteral("__sep"),
            QStringLiteral("actionToggleFind"),
            QStringLiteral("actionToggleRecordDetails"),
            QStringLiteral("actionToggleAnchors"),
            QStringLiteral("actionToggleHistogram"),
            QStringLiteral("actionToggleOverviewRail"),
            QStringLiteral("__widget"), // expanding spacer
            QStringLiteral("actionPreferences"),
        };

        QStringList actual;
        for (const QAction *act : toolbar->actions())
        {
            if (act == nullptr)
            {
                actual.append(QStringLiteral("<null>"));
                continue;
            }
            if (act->isSeparator())
            {
                actual.append(QStringLiteral("__sep"));
                continue;
            }
            const QString name = act->objectName();
            if (name.isEmpty())
            {
                // Toolbar `addWidget` registers an internal action whose
                // `objectName` is empty; treat it as a widget marker.
                actual.append(QStringLiteral("__widget"));
                continue;
            }
            actual.append(name);
        }

        QCOMPARE(actual, expected);
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    /** Without the entry, a user who hid the toolbar could not bring it back. */
    void TestMainToolbarToggleAppearsInViewMenu()
    {
        auto *viewMenu = mWindow->findChild<QMenu *>(QStringLiteral("menuView"));
        QVERIFY2(viewMenu != nullptr, "View menu must exist");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        emit viewMenu->aboutToShow();

        QAction *toggle = nullptr;
        for (QAction *act : viewMenu->actions())
        {
            if (act != nullptr && act->objectName() == QStringLiteral("actionToggleMainToolbar"))
            {
                toggle = act;
                break;
            }
        }
        QVERIFY2(toggle != nullptr, "View menu must contain the primary-toolbar toggle");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(toggle->isCheckable(), "primary-toolbar toggle must be checkable");

        auto *toolbar = mWindow->findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        QVERIFY2(toolbar != nullptr, "MainWindow must own the primary toolbar");

        // `QToolBar::toggleViewAction()`'s internal slot is gated
        // on `q->isHidden()` (Qt source) -- the toolbar must be
        // genuinely realised on screen for the toggle to flip
        // anything, otherwise the slot short-circuits. Realise the
        // window the same way the find-bar / record-detail tests
        // do, then re-fetch the toggle (it caches the action on
        // first call, and the cached `isChecked` reflects the
        // pre-show visibility otherwise).
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(mWindow, 60000));
        QCoreApplication::processEvents();

        emit viewMenu->aboutToShow();
        toggle = nullptr;
        for (QAction *act : viewMenu->actions())
        {
            if (act != nullptr && act->objectName() == QStringLiteral("actionToggleMainToolbar"))
            {
                toggle = act;
                break;
            }
        }
        QVERIFY2(toggle != nullptr, "View menu must still contain the primary-toolbar toggle after show");

        const bool startHidden = toolbar->isHidden();
        QVERIFY2(!startHidden, "primary toolbar must start visible after the window is exposed");
        QVERIFY2(toggle->isChecked(), "toggle must be checked while the toolbar is visible");

        toggle->trigger();
        QCoreApplication::processEvents();
        QVERIFY2(toolbar->isHidden(), "triggering an active toggle must hide the toolbar");
        QVERIFY2(!toggle->isChecked(), "toggle checked state must follow the toolbar visibility");

        toggle->trigger();
        QCoreApplication::processEvents();
        QVERIFY2(!toolbar->isHidden(), "re-triggering must bring the toolbar back");
        QVERIFY2(toggle->isChecked(), "toggle checked state must follow the toolbar back to visible");

        // Hide the window before returning so later tests in the
        // same fixture run don't inherit an exposed window (the
        // offscreen QPA plugin keeps stale exposure state around
        // until the next show/hide cycle and can confuse
        // focus-driven tests).
        mWindow->hide();
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Item 1: toolbar icons are re-rendered via
    // `MakeThemedIcon` whenever the palette changes,
    // so a Light <-> Dark theme flip keeps the glyphs visible on
    // the new background. Without the `changeEvent` /
    // `OnThemeChanged` hooks the SVGs would stay tinted in the
    // old `WindowText` colour and disappear after one toggle.
    void TestMainToolbarIconsTrackPalette()
    {
        auto *toolbar = mWindow->findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        QVERIFY2(toolbar != nullptr, "MainWindow must own the primary toolbar");

        // `actionOpen` is the first non-separator action on the
        // toolbar and carries the `svgIconPath` property, so it is
        // guaranteed to be re-tinted by `RefreshThemedIcons`.
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        auto *openAction = mWindow->findChild<QAction *>(QStringLiteral("actionOpen"));
        QVERIFY2(openAction != nullptr, "actionOpen must exist");

        auto opaquePixelCount = [](const QIcon &icon, QRgb expected) -> int {
            const QSize size{20, 20};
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

        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        // Vivid red palette: every opaque pixel of the tinted icon
        // must be red (within AA tolerance). A baked icon would
        // stay neutral grey regardless of the palette and fail.
        // `setPalette` is applied to the toolbar directly so the
        // assertion does not depend on Qt's palette-propagation
        // timing through `QMainWindow -> QToolBar`; `processEvents`
        // then flushes the resulting `PaletteChange` which
        // `MainWindow::changeEvent` translates into a refresh.
        QPalette redPalette = toolbar->palette();
        redPalette.setColor(QPalette::Active, QPalette::WindowText, QColor(255, 0, 0));
        redPalette.setColor(QPalette::Inactive, QPalette::WindowText, QColor(255, 0, 0));
        toolbar->setPalette(redPalette);
        // Mirror the palette onto the window too, so `MainWindow::
        // changeEvent` (which is what wires `RefreshThemedIcons`)
        // actually fires -- a palette set only on the toolbar
        // would propagate `PaletteChange` to its child widgets,
        // not back up to the window.
        mWindow->setPalette(redPalette);
        QCoreApplication::processEvents();
        const int redPixels = opaquePixelCount(openAction->icon(), qRgb(255, 0, 0));
        QVERIFY2(redPixels > 0, "primary toolbar icons must paint in the palette's WindowText colour");

        // Flip to vivid blue: the icon must re-mint -- the real
        // regression target is the very first theme toggle, which
        // would leave the cached red pixmap in place if
        // `RefreshThemedIcons` were not wired into `changeEvent`.
        QPalette bluePalette = toolbar->palette();
        bluePalette.setColor(QPalette::Active, QPalette::WindowText, QColor(0, 0, 255));
        bluePalette.setColor(QPalette::Inactive, QPalette::WindowText, QColor(0, 0, 255));
        toolbar->setPalette(bluePalette);
        mWindow->setPalette(bluePalette);
        QCoreApplication::processEvents();
        const int bluePixels = opaquePixelCount(openAction->icon(), qRgb(0, 0, 255));
        QVERIFY2(bluePixels > 0, "primary toolbar icons must repaint after a palette flip");
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // An application-wide palette reaches the window before its toolbars.
    // The icons must end up in the new colour, not in the previous one.
    void TestMainToolbarIconsTrackApplicationPalette()
    {
        const auto *openAction = mWindow->findChild<QAction *>(QStringLiteral("actionOpen"));
        QVERIFY(openAction != nullptr);
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(mWindow));

        const QPalette original = QApplication::palette();
        const QScopeGuard restore([&original] { QApplication::setPalette(original); });
        for (const QColor &color : {QColor(255, 0, 0), QColor(0, 0, 255)})
        {
            QPalette palette = original;
            palette.setColor(QPalette::WindowText, color);
            QApplication::setPalette(palette);
            QCoreApplication::processEvents();

            const QImage image =
                openAction->icon().pixmap(QSize(20, 20)).toImage().convertToFormat(QImage::Format_ARGB32);
            int opaque = 0;
            for (int y = 0; y < image.height(); ++y)
            {
                for (int x = 0; x < image.width(); ++x)
                {
                    const QColor pixel = image.pixelColor(x, y);
                    if (pixel.alpha() == 255)
                    {
                        ++opaque;
                        QCOMPARE(pixel.rgb(), color.rgb());
                    }
                }
            }
            QVERIFY(opaque > 0);
        }
    }

    /** In a dark theme the dock buttons are light, also after floating, and a disabled action is dimmer. */
    void TestDockButtonsAndDisabledIconsFollowDarkPalette()
    {
        auto *dock = mWindow->findChild<AnchorsDock *>();
        const auto *openAction = mWindow->findChild<QAction *>(QStringLiteral("actionOpen"));
        QVERIFY(dock != nullptr);
        QVERIFY(openAction != nullptr);
        mWindow->show();
        dock->show();
        QVERIFY(QTest::qWaitForWindowExposed(mWindow));

        const QPalette original = QApplication::palette();
        const QScopeGuard restore([&original] { QApplication::setPalette(original); });
        const QColor light(240, 240, 240);
        const QColor dimmed(90, 90, 90);
        QPalette palette = original;
        palette.setColor(QPalette::WindowText, light);
        palette.setColor(QPalette::Disabled, QPalette::WindowText, dimmed);
        QApplication::setPalette(palette);
        QCoreApplication::processEvents();

        // The brightest pixel, as the thin lines of a small icon are mostly blended.
        const auto brightest = [](const QIcon &icon, QIcon::Mode mode) {
            const QImage image = icon.pixmap(QSize(20, 20), mode).toImage().convertToFormat(QImage::Format_ARGB32);
            int result = 0;
            for (int y = 0; y < image.height(); ++y)
            {
                for (int x = 0; x < image.width(); ++x)
                {
                    const QColor pixel = image.pixelColor(x, y);
                    result = std::max(result, pixel.alpha() > 128 ? pixel.red() : 0);
                }
            }
            return result;
        };
        const auto checkButtons = [&] {
            for (const char *name : {"qt_dockwidget_closebutton", "qt_dockwidget_floatbutton"})
            {
                const auto *button = dock->findChild<QAbstractButton *>(QLatin1String(name));
                QVERIFY(button != nullptr);
                QVERIFY2(brightest(button->icon(), QIcon::Normal) >= 230, name);
            }
        };
        checkButtons();
        dock->setFloating(true);
        QCoreApplication::processEvents();
        checkButtons();
        dock->setFloating(false);
        QCoreApplication::processEvents();
        checkButtons();

        QVERIFY(brightest(openAction->icon(), QIcon::Normal) >= 230);
        QVERIFY(brightest(openAction->icon(), QIcon::Disabled) <= 100);
    }

    // A saved draft becomes a normal user template: the form names its
    // source and lets the user duplicate or delete it.
    void TestSavingNewRegexTemplateLeavesDraftState()
    {
        RegexTemplateRegistry registry(TestFolders().regexTemplates);
        const QString name = QStringLiteral("apptest saved draft");
        const QScopeGuard cleanup([&registry, &name] {
            if (registry.IsUserTemplate(name))
            {
                registry.DeleteUserTemplate(name);
            }
        });
        RegexTemplatesEditor editor(registry, TestPrompts());
        const auto button = [&editor](const QString &text) -> QPushButton * {
            for (auto *candidate : editor.findChildren<QPushButton *>())
            {
                if (candidate->text().remove(QLatin1Char('&')) == text)
                {
                    return candidate;
                }
            }
            return nullptr;
        };
        QPushButton *newButton = button(QStringLiteral("New\u2026"));
        QPushButton *saveButton = button(QStringLiteral("Save"));
        const QPushButton *duplicateButton = button(QStringLiteral("Duplicate"));
        const QPushButton *deleteButton = button(QStringLiteral("Delete"));
        QVERIFY(newButton != nullptr);
        QVERIFY(saveButton != nullptr);
        QVERIFY(duplicateButton != nullptr);
        QVERIFY(deleteButton != nullptr);

        newButton->click();
        // The first line edit and the first text edit are the name and the pattern.
        auto *nameEdit = editor.findChild<QLineEdit *>();
        auto *patternEdit = editor.findChild<QPlainTextEdit *>();
        QVERIFY(nameEdit != nullptr);
        QVERIFY(patternEdit != nullptr);
        nameEdit->setFocus();
        QTest::keyClicks(nameEdit, name);
        patternEdit->setPlainText(QStringLiteral("^(?<msg>.*)$"));
        QVERIFY(!deleteButton->isEnabled());

        saveButton->click();
        QVERIFY(registry.IsUserTemplate(name));
        QVERIFY(deleteButton->isEnabled());
        QVERIFY(duplicateButton->isEnabled());
        QVERIFY(!saveButton->isEnabled());
        QCOMPARE(nameEdit->text(), name);
    }

    static void TestRegexTemplateErrorStaysUntilTheNextTemplate()
    {
        RegexTemplateRegistry registry(TestFolders().regexTemplates);
        RegexTemplatesEditor editor(registry, TestPrompts());
        const auto *status = editor.findChild<QLabel *>(QStringLiteral("regexTemplateStatusLabel"));
        const auto *timer = editor.findChild<QTimer *>();
        auto *list = editor.findChild<QListWidget *>();
        QVERIFY(status != nullptr && timer != nullptr && list != nullptr);
        const auto click = [&editor](const QString &text) {
            for (auto *candidate : editor.findChildren<QPushButton *>())
            {
                if (candidate->text().remove(QLatin1Char('&')) == text)
                {
                    candidate->click();
                    return;
                }
            }
            QFAIL(qPrintable(text));
        };
        click(QStringLiteral("New\u2026"));
        QVERIFY(timer->isActive());
        editor.findChild<QPlainTextEdit *>()->setPlainText(QStringLiteral("("));
        click(QStringLiteral("Save"));
        QVERIFY2(status->text().contains(QStringLiteral("does not compile")), qPrintable(status->text()));
        QVERIFY(!timer->isActive());

        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        list->setCurrentRow(1);
        QCOMPARE(status->text(), QString());
    }

    // Item 5: status-bar "*n* of *m* shown" indicator + inline
    // Clear-filters button. Three branches:
    //   - no filter             -> "N lines",   button hidden
    //   - filter hides rows     -> "M of N shown", button shown
    //   - filter matches every row -> "N lines", button still shown
    //     (the comment in `UpdateRowsShownStatus` calls this out
    //      explicitly; left untested in the original change).
    void TestFilterProblemLabelReportsUnknownColumn()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "category column must exist after streaming");
        QCoreApplication::processEvents();

        auto *label = mWindow->findChild<QLabel *>(QStringLiteral("filterProblemLabel"));
        QVERIFY2(label != nullptr, "MainWindow must own the filter problem label");
        QVERIFY(label->isHidden());

        loglib::FilterCondition leaf;
        leaf.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "x"};
        leaf.columnKeys = {"no_such_column"};
        mWindow->ActiveSession()->Filters().SetExpression(WireLeavesAsExpression({leaf}));
        QVERIFY(!label->isHidden());
        QVERIFY(label->text().contains(QStringLiteral("no_such_column")));

        mWindow->ActiveSession()->Filters().SetExpression(loglib::FilterExpression{});
        QVERIFY(label->isHidden());
    }

    void TestRowsShownStatusReflectsFilter()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "category column must exist after streaming");

        // The fixture opens no source, but the rows-shown slot only
        // asks whether there are rows.
        QCoreApplication::processEvents();

        auto *label = mWindow->findChild<QLabel *>(QStringLiteral("rowsShownLabel"));
        QVERIFY2(label != nullptr, "MainWindow must own the rows-shown status label");
        auto *button = mWindow->findChild<QPushButton *>(QStringLiteral("clearFiltersStatusButton"));
        QVERIFY2(button != nullptr, "MainWindow must own the clear-filters status button");

        // Locale-formatted total used in every "no filter" / "vacuous
        // filter" assertion below. Matches the slot's own
        // `QLocale::system()` + `qlonglong` round-trip.
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        const int totalRows = model->rowCount();
        QVERIFY2(totalRows > 1, "fixture must stream more than one row for the plural branch");
        const QString totalText = QLocale::system().toString(static_cast<qlonglong>(totalRows));
        const QString unfilteredText = QStringLiteral("%1 lines").arg(totalText);

        // Branch 1: no filter. Label reads "<N> lines"; button is
        // hidden. `isHidden()` (not `isVisible()`) so the assertion
        // exercises the slot's intent -- offscreen-QPA keeps the
        // parent hidden, collapsing `isVisible()` regardless.
        QCOMPARE(label->text(), unfilteredText);
        QVERIFY2(!label->isHidden(), "rows-shown label must show with a non-empty source");
        QVERIFY2(button->isHidden(), "clear-filters button must hide when no filter is active");

        // Branch 2: filter hides most rows. The fixture streams 200
        // lines across 4 categories, so "info" alone leaves ~50.
        const QString hideFilterId = QStringLiteral("rows-shown-test-filter");
        SetFilter(mWindow->ActiveSession(), hideFilterId, categoryCol, Values({QStringLiteral("info")}));
        QCoreApplication::processEvents();

        QVERIFY2(!button->isHidden(), "clear-filters button must un-hide when at least one filter is active");
        auto *filterModel = mWindow->ActiveSession()->FilterProxy();
        QVERIFY2(filterModel != nullptr, "MainWindow must own a LogFilterModel");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        const int visibleRows = filterModel->rowCount();
        QVERIFY2(visibleRows > 0 && visibleRows < totalRows, "fixture filter must hide some but not all rows");
        const QString expectedFiltered =
            QStringLiteral("%1 of %2 shown")
                .arg(QLocale::system().toString(static_cast<qlonglong>(visibleRows)), totalText);
        QCOMPARE(label->text(), expectedFiltered);

        // Branch 3: vacuous filter -- every category selected, so
        // proxyRows == sourceRows but `mFilters` is still populated.
        // Label drops the "of" form; button stays visible.
        // Build the selection outside `Q_ARG`: brace-initializer commas
        // are not protected from the macro's argument splitter.
        const QStringList allCategories{
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
        };
        SetFilter(mWindow->ActiveSession(), hideFilterId, categoryCol, Values(allCategories));
        QCoreApplication::processEvents();

        QCOMPARE(filterModel->rowCount(), totalRows);
        QVERIFY2(!button->isHidden(), "clear-filters button must stay visible even when the filter matches every row");
        QCOMPARE(label->text(), unfilteredText);

        // Clicking the status button must route through
        // `actionClearAllFilters`. Triggering the action directly
        // is the same end-state and avoids needing a real click on
        // a hidden parent window. The action also exercises the
        // signal wiring on the button itself (`clicked ->
        // actionClearAllFilters::trigger`).
        auto *clearAction = mWindow->findChild<QAction *>(QStringLiteral("actionClearAllFilters"));
        QVERIFY2(clearAction != nullptr, "MainWindow must own actionClearAllFilters");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        clearAction->trigger();
        QCoreApplication::processEvents();

        QVERIFY2(button->isHidden(), "clear-filters button must re-hide after clearing all filters");
        QCOMPARE(label->text(), unfilteredText);
    }

    // The Add-filter dropdown lists every *visible* column under
    // `Add filter on "<col>"…`. Verifies both the population
    // (one entry per visible column, in column order) and the
    // hidden-column filter (toggling a column hidden must drop
    // its entry on the next open, mirroring the header
    // right-click which refuses to expose hidden columns).
    void TestAddFilterDropdownListsVisibleColumns()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "fixture must produce columns");

        auto *menu = mWindow->findChild<QMenu *>(QStringLiteral("addFilterSplitMenu"));
        QVERIFY2(menu != nullptr, "add-filter dropdown must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        // `aboutToShow` is the production rebuild trigger; firing
        // it directly is what every other rebuild-on-show test
        // does (`TestMainToolbarToggleAppearsInViewMenu`,
        // `RebuildViewMenu` tests).
        emit menu->aboutToShow();

        QStringList entryTexts;
        for (const QAction *act : menu->actions())
        {
            entryTexts.append(act != nullptr ? act->text() : QStringLiteral("<null>"));
        }
        QVERIFY2(!entryTexts.isEmpty(), "dropdown must list at least one column after streaming a fixture");
        for (const QString &text : entryTexts)
        {
            QVERIFY2(
                text.startsWith(QStringLiteral("Add Filter on")),
                "every dropdown entry must follow the `Add filter on \"<col>\"...` shape"
            );
        }

        // Hide the `level` column and re-open: its entry must
        // drop. Cross-checks the visible-only filter.
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "fixture must expose `msg` column");
        mWindow->ActiveView()->Columns().SetVisible(msgCol, false);
        emit menu->aboutToShow();

        for (const QAction *act : menu->actions())
        {
            QVERIFY2(
                !act->text().contains(QStringLiteral("\"msg\"")),
                "hidden column must not surface in the dropdown after hide"
            );
        }
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Triggering an `Add filter on "<col>"…` dropdown entry opens
    // a `FilterEditor` with the row combobox pre-pointed at the
    // clicked column -- same contract the header right-click
    // `TestHeaderContextMenuAddFilterOpensEditorWithColumnPreselected`
    // pins, replicated for the toolbar entry point so a refactor
    // that changes the `AddFilter` signature can't silently break
    // the new shortcut without tripping a test.
    void TestAddFilterDropdownTriggerPreselectsColumn()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "fixture must produce columns");

        auto *menu = mWindow->findChild<QMenu *>(QStringLiteral("addFilterSplitMenu"));
        QVERIFY2(menu != nullptr, "add-filter dropdown must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        emit menu->aboutToShow();

        QAction *categoryEntry = nullptr;
        for (QAction *act : menu->actions())
        {
            if (act != nullptr && act->text().contains(QStringLiteral("\"category\"")))
            {
                categoryEntry = act;
                break;
            }
        }
        QVERIFY2(categoryEntry != nullptr, "dropdown must offer an entry for the `category` column");

        categoryEntry->trigger();
        QCoreApplication::processEvents();

        FilterEditor *editor = nullptr;
        for (QWidget *widget : QApplication::topLevelWidgets())
        {
            if (auto *e = qobject_cast<FilterEditor *>(widget))
            {
                editor = e;
                break;
            }
        }
        QVERIFY2(editor != nullptr, "triggering a dropdown entry must spawn a FilterEditor");
        QCOMPARE(PickedColumn(*editor), levelCol);
        editor->close();
        editor->deleteLater();
        QCoreApplication::processEvents();
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Both submenus of the Sort dropdown list the visible columns by
    // name. Hiding a column drops its entries on the next open.
    void TestSortByDropdownListsVisibleColumns()
    {
        QVERIFY(StreamFixtureForColumnTests() >= 0);
        auto *const menu = mWindow->findChild<QMenu *>(QStringLiteral("sortBySplitMenu"));
        const auto columns = [menu](const char *submenu) {
            emit menu->aboutToShow();
            QStringList names;
            for (const QAction *const entry : menu->findChild<QMenu *>(QString::fromLatin1(submenu))->actions())
            {
                names.append(entry->text());
            }
            return names;
        };
        QVERIFY(columns("sortAscendingMenu").contains(QStringLiteral("msg")));
        QVERIFY(columns("sortAscendingMenu").contains(QStringLiteral("category")));
        QCOMPARE(columns("sortDescendingMenu"), columns("sortAscendingMenu"));
        QCOMPARE(menu->actions().size(), 2);

        const int msgCol = ColumnByHeader(*mWindow->ActiveSession()->Model(), QStringLiteral("msg"));
        QVERIFY(msgCol >= 0);
        mWindow->ActiveView()->Columns().SetVisible(msgCol, false);
        QVERIFY(!columns("sortAscendingMenu").contains(QStringLiteral("msg")));
        QVERIFY(!columns("sortDescendingMenu").contains(QStringLiteral("msg")));
    }

    // Triggering a desc row installs the matching sort on the
    // proxy.
    void TestSortByDropdownTriggerSortsByColumn()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "fixture must expose `category` column");

        auto *menu = mWindow->findChild<QMenu *>(QStringLiteral("sortBySplitMenu"));
        QVERIFY2(menu != nullptr, "sort dropdown must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        emit menu->aboutToShow();

        QAction *categoryDesc = nullptr;
        for (QAction *act : menu->findChild<QMenu *>(QStringLiteral("sortDescendingMenu"))->actions())
        {
            if (act->text() == QStringLiteral("category"))
            {
                categoryDesc = act;
                break;
            }
        }
        QVERIFY2(categoryDesc != nullptr, "dropdown must offer a desc row for the `category` column");

        categoryDesc->trigger();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->FilterProxy()->SortColumn(), categoryCol);
        QCOMPARE(mWindow->ActiveSession()->FilterProxy()->SortOrder(), Qt::DescendingOrder);
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // When every column is hidden both Sort surfaces must
    // surface the `(every column is hidden ...)` placeholder,
    // not leave the menu empty.
    void TestSortDropdownPlaceholderWhenAllColumnsHidden()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "fixture must expose `category` column");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "fixture must expose `msg` column");

        // Hide every visible column. `SetColumnVisible`
        // clears the sort if the sorted column gets hidden.
        mWindow->ActiveView()->Columns().SetVisible(categoryCol, false);
        mWindow->ActiveView()->Columns().SetVisible(msgCol, false);
        QCoreApplication::processEvents();

        // Toolbar dropdown: a single placeholder, disabled.
        auto *splitMenu = mWindow->findChild<QMenu *>(QStringLiteral("sortBySplitMenu"));
        QVERIFY2(splitMenu != nullptr, "sort split menu must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        emit splitMenu->aboutToShow();
        const QList<QAction *> splitActions = splitMenu->actions();
        QCOMPARE(splitActions.size(), 1);
        QVERIFY2(splitActions[0] != nullptr, "placeholder action must be present");
        QVERIFY2(!splitActions[0]->isEnabled(), "placeholder must be disabled");
        QVERIFY2(
            splitActions[0]->text().contains(QStringLiteral("every column is hidden")),
            "placeholder must explain why the dropdown is empty"
        );

        // Top-level Sort menu: placeholder, separator and
        // Clear Sort.
        auto *sortMenu = mWindow->findChild<QMenu *>(QStringLiteral("menuSort"));
        QVERIFY2(sortMenu != nullptr, "Sort menu must exist");
        emit sortMenu->aboutToShow();
        const QList<QAction *> sortActions = sortMenu->actions();
        QCOMPARE(sortActions.size(), 3);
        QCOMPARE(sortActions[2]->objectName(), QStringLiteral("actionClearSort"));
        QVERIFY2(sortActions[1]->isSeparator(), "second slot must be the separator");
        QVERIFY2(!sortActions[0]->isEnabled(), "placeholder must be disabled");
        QVERIFY2(
            sortActions[0]->text().contains(QStringLiteral("every column is hidden")),
            "placeholder must explain why the menu has no per-column entries"
        );
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // The status-bar tooltip must rebuild when the sorted
    // column is renamed - `NotifyColumnEdited` emits only
    // `headerDataChanged`, so without the dedicated hook the
    // tooltip would freeze on the old label until the next
    // sort / filter event.
    void TestSortStatusTooltipUpdatesOnColumnRename()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "fixture must expose `category` column");

        // Sort so the status-bar button surfaces; its tooltip
        // resolves the live column label.
        mWindow->findChild<LogTableView *>()->sortByColumn(categoryCol, Qt::AscendingOrder);
        QCoreApplication::processEvents();

        auto *button = mWindow->findChild<QPushButton *>(QStringLiteral("clearSortStatusButton"));
        QVERIFY2(button != nullptr, "status bar must host the clear-sort indicator");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(!button->isHidden(), "indicator must surface while a sort is active");
        QVERIFY2(
            button->toolTip().contains(QStringLiteral("\"category\"")), "initial tooltip must name the sorted column"
        );

        // Rename the column and emit the same
        // `NotifyColumnEdited` the column editor would fire.
        // The tooltip must catch the new label without any
        // sort / filter event in between.
        auto *model = mWindow->ActiveSession()->Model();
        model->Table().SetColumnHeader(static_cast<size_t>(categoryCol), std::string("renamed-cat"));
        model->NotifyColumnEdited(categoryCol);
        QCoreApplication::processEvents();

        QVERIFY2(
            button->toolTip().contains(QStringLiteral("\"renamed-cat\"")),
            "tooltip must reflect the renamed column without waiting for a sort/filter event"
        );
        QVERIFY2(
            !button->toolTip().contains(QStringLiteral("\"category\"")),
            "tooltip must not still carry the stale column label"
        );
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // A print format that no value accepts is replaced by the library when a configuration loads. The GUI shows that
    // as one error without a line, titled with the configuration file.
    void TestConfigurationWithBadPrintFormatShowsOneWarning()
    {
        ParseErrorModel *const errors = mWindow->ActiveSession()->ParseErrors();
        errors->Reset();

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString configPath = dir.filePath(QStringLiteral("bad_format.json"));
        WriteBinaryForTest(configPath, QByteArrayLiteral(R"({"version":1,"columns":[
        {"header":"latency","keys":["latency"],"printFormat":"{:q}","type":"any","parseFormats":[],"visible":true},
        {"header":"ok","keys":["ok"],"printFormat":"{:.1f}","type":"any","parseFormats":[],"visible":true}
    ]})"));

        mWindow->UseConfiguration(configPath);
        QCoreApplication::processEvents();

        QCOMPARE(errors->ErrorCount(), 1);
        QStringList texts;
        for (int i = 0; i < errors->rowCount(); ++i)
        {
            texts.append(errors->index(i).data().toString());
        }
        const QString all = texts.join(QChar::fromLatin1('\n'));
        QVERIFY2(all.contains(QStringLiteral("bad_format.json")), qPrintable(all));
        QVERIFY2(all.contains(QStringLiteral("{:q}")), qPrintable(all));

        // Applying the same file again as a lone configuration shows its warning too.
        errors->Reset();
        mWindow->ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(configPath)), configPath
        );
        QCoreApplication::processEvents();
        QCOMPARE(errors->ErrorCount(), 1);
    }

    // A template file with a broken pattern is left out of the registry, but a save under its name would still replace
    // the file, so the editor must know to ask first.
    void TestSkippedRegexTemplateFileCountsAsReplaced()
    {
        const QString name = QStringLiteral("apptest-broken-template");
        const QString path = TestFolders().regexTemplates.filePath(name + QStringLiteral(".json"));
        QFile file(path);
        QVERIFY2(file.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(file.errorString()));
        const auto removeFile = qScopeGuard([&path] { QFile::remove(path); });
        file.write("{\"name\": \"apptest-broken-template\", \"pattern\": \"(?<a\"}");
        file.close();

        const RegexTemplateRegistry registry(TestFolders().regexTemplates);
        QVERIFY2(!registry.Load(name).has_value(), "a template with a broken pattern must not be listed");
        QVERIFY(!registry.IsUserTemplate(name));
        QVERIFY(registry.WouldReplaceUserTemplate(name));
        QVERIFY(!registry.WouldReplaceUserTemplate(QStringLiteral("apptest-no-such-template")));

        // Saving under the name of a built-in shadows it and replaces no file of the user.
        const std::string &builtin = loglib::RegexTemplateCatalog::Builtin().Builtins().front().name;
        QVERIFY(!registry.WouldReplaceUserTemplate(QString::fromStdString(builtin)));
    }

    // Shape contract for the Add-filter split button: it must be
    // a `MenuButtonPopup` `QToolButton` whose default action is
    // the bare `actionAddFilter` (so a click on the face still
    // opens the generic editor, preserving the pre-split UX) and
    // whose dropdown menu carries the `addFilterSplitMenu`
    // objectName the per-column tests find by.
    //
    // Pinned so a future cleanup that drops the dropdown and
    // reverts to a bare `addAction(actionAddFilter)` would trip
    // here, not silently regress the per-column shortcut.
    void TestAddFilterSplitButtonShape()
    {
        auto *button = mWindow->findChild<QToolButton *>(QStringLiteral("addFilterSplitButton"));
        QVERIFY2(button != nullptr, "primary toolbar must host the add-filter split button");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QCOMPARE(button->popupMode(), QToolButton::MenuButtonPopup);

        const QAction *defaultAction = button->defaultAction();
        QVERIFY2(defaultAction != nullptr, "split button must have a default action");
        QCOMPARE(defaultAction->objectName(), QStringLiteral("actionAddFilter"));

        const QMenu *menu = button->menu();
        QVERIFY2(menu != nullptr, "split button must have a popup menu");
        QCOMPARE(menu->objectName(), QStringLiteral("addFilterSplitMenu"));
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Shape contract for the Clear-filters split button, mirrors
    // `TestAddFilterSplitButtonShape`: pinned so a revert to the
    // bare `addAction(actionClearAllFilters)` would trip here.
    void TestClearFiltersSplitButtonShape()
    {
        auto *button = mWindow->findChild<QToolButton *>(QStringLiteral("clearFiltersSplitButton"));
        QVERIFY2(button != nullptr, "primary toolbar must host the clear-filters split button");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QCOMPARE(button->popupMode(), QToolButton::MenuButtonPopup);

        const QAction *defaultAction = button->defaultAction();
        QVERIFY2(defaultAction != nullptr, "split button must have a default action");
        QCOMPARE(defaultAction->objectName(), QStringLiteral("actionClearAllFilters"));

        const QMenu *menu = button->menu();
        QVERIFY2(menu != nullptr, "split button must have a popup menu");
        QCOMPARE(menu->objectName(), QStringLiteral("clearFiltersSplitMenu"));
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // With zero filters the Clear-filters dropdown must still
    // surface a `(no filters)` placeholder rather than open as a
    // blank box. The placeholder is disabled (no-op click), but
    // its presence makes the empty state self-explanatory on the
    // styles where the menu arrow remains clickable while the
    // face button is disabled.
    void TestClearFiltersDropdownPlaceholderWhenEmpty()
    {
        auto *menu = mWindow->findChild<QMenu *>(QStringLiteral("clearFiltersSplitMenu"));
        QVERIFY2(menu != nullptr, "clear-filters dropdown must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(0));
        emit menu->aboutToShow();

        const QList<QAction *> entries = menu->actions();
        QCOMPARE(entries.size(), 1);
        QVERIFY2(!entries.front()->isEnabled(), "empty-state placeholder must be disabled (no-op)");
        QVERIFY2(
            entries.front()->text().contains(QStringLiteral("no filters")),
            "empty-state placeholder text must mention `no filters`"
        );
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // The Clear-filters dropdown lists one entry per active
    // filter, grouped by column index then sorted by title.
    // Seeds two filters on `level` and one on `msg`, verifies all
    // three appear with the `Remove "<col>": <title>` shape, and
    // pins the column-grouping order so a future user-visible
    // sort change here trips the test instead of silently
    // shuffling the menu.
    void TestClearFiltersDropdownListsActiveFilters()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "fixture must produce columns");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "fixture must expose `msg` column");

        const QString levelFilterInfo = QStringLiteral("clear-list-level-info");
        const QString levelFilterWarn = QStringLiteral("clear-list-level-warn");
        const QString msgFilter = QStringLiteral("clear-list-msg");
        SetFilter(mWindow->ActiveSession(), levelFilterInfo, levelCol, Values({QStringLiteral("info")}));
        SetFilter(mWindow->ActiveSession(), levelFilterWarn, levelCol, Values({QStringLiteral("warn")}));
        SetFilter(
            mWindow->ActiveSession(),
            msgFilter,
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"}
        );
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(3));

        auto *menu = mWindow->findChild<QMenu *>(QStringLiteral("clearFiltersSplitMenu"));
        QVERIFY2(menu != nullptr, "clear-filters dropdown must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        emit menu->aboutToShow();

        const QList<QAction *> entries = menu->actions();
        QCOMPARE(entries.size(), 3);

        // ObjectName carries the UUID, so find by id rather than
        // by display text. Cheaper to reason about and survives
        // a label tweak.
        QStringList entryIds;
        QStringList entryTexts;
        for (const QAction *act : entries)
        {
            entryIds.append(act->objectName());
            entryTexts.append(act->text());
        }
        QVERIFY2(entryIds.contains(levelFilterInfo), "dropdown must contain the level=info filter");
        QVERIFY2(entryIds.contains(levelFilterWarn), "dropdown must contain the level=warn filter");
        QVERIFY2(entryIds.contains(msgFilter), "dropdown must contain the msg=m1 filter");
        for (const QString &text : entryTexts)
        {
            QVERIFY2(
                text.startsWith(QStringLiteral("Remove \"")),
                "every entry must follow the `Remove \"<col>\": <title>` shape"
            );
        }

        // Grouping check: the two `level` filters must sit
        // adjacent (column-row primary sort), so the `msg` entry
        // is either the first or the last entry, never sandwiched
        // between the level entries.
        const qsizetype msgIdx = entryIds.indexOf(msgFilter);
        QVERIFY2(
            msgIdx == 0 || msgIdx == entries.size() - 1,
            "msg-column filter must not split the level-column group (column grouping)"
        );
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Triggering one entry in the Clear-filters dropdown removes
    // *only* that filter -- the rest stay. Guards the "let me
    // drop just one filter without nuking the whole set" promise
    // the dropdown sells.
    void TestClearFiltersDropdownTriggerRemovesSingleFilter()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "fixture must produce columns");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "fixture must expose `msg` column");

        const QString keepId = QStringLiteral("single-remove-keep");
        const QString dropId = QStringLiteral("single-remove-drop");
        SetFilter(mWindow->ActiveSession(), keepId, levelCol, Values({QStringLiteral("info")}));
        SetFilter(
            mWindow->ActiveSession(),
            dropId,
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "noise"}
        );
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(2));

        auto *menu = mWindow->findChild<QMenu *>(QStringLiteral("clearFiltersSplitMenu"));
        QVERIFY2(menu != nullptr, "clear-filters dropdown must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        emit menu->aboutToShow();

        QAction *dropEntry = nullptr;
        for (QAction *act : menu->actions())
        {
            if (act != nullptr && act->objectName() == dropId)
            {
                dropEntry = act;
                break;
            }
        }
        QVERIFY2(dropEntry != nullptr, "dropdown must carry an entry for the filter we want to drop");

        dropEntry->trigger();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        QVERIFY2(
            mWindow->ActiveSession()->Filters().ById().contains(keepId.toStdString()),
            "the un-triggered filter must survive a single-entry remove"
        );
        QVERIFY2(
            !mWindow->ActiveSession()->Filters().ById().contains(dropId.toStdString()),
            "the triggered filter must be gone after a single-entry remove"
        );
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Shape of the Sort dropdown button: `InstantPopup`
    // `QToolButton` with `actionSortBy` as its default action
    // and a popup menu named `sortBySplitMenu`.
    void TestSortBySplitButtonShape()
    {
        auto *button = mWindow->findChild<QToolButton *>(QStringLiteral("sortBySplitButton"));
        QVERIFY2(button != nullptr, "primary toolbar must host the sort split button");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QCOMPARE(button->popupMode(), QToolButton::InstantPopup);

        const QAction *defaultAction = button->defaultAction();
        QVERIFY2(defaultAction != nullptr, "split button must have a default action");
        QCOMPARE(defaultAction->objectName(), QStringLiteral("actionSortBy"));

        const QMenu *menu = button->menu();
        QVERIFY2(menu != nullptr, "split button must have a popup menu");
        QCOMPARE(menu->objectName(), QStringLiteral("sortBySplitMenu"));
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // The toolbar's plain Clear-Sort button is the auto-
    // generated `QToolButton` from `addAction`. Resolve it via
    // `widgetForAction` and pin its enable + click contract -
    // without this test a refactor dropping
    // `addAction(actionClearSort)` would only trip the
    // toolbar-layout test.
    void TestToolbarClearSortButtonTriggersClear()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "fixture must expose `category` column");

        auto *toolbar = mWindow->findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        QVERIFY2(toolbar != nullptr, "main toolbar must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        auto *action = mWindow->findChild<QAction *>(QStringLiteral("actionClearSort"));
        QVERIFY2(action != nullptr, "actionClearSort must exist");
        auto *button = qobject_cast<QToolButton *>(toolbar->widgetForAction(action));
        QVERIFY2(button != nullptr, "toolbar must host a plain Clear-Sort button for actionClearSort");

        // Idle: action disabled -> button disabled.
        QVERIFY2(!button->isEnabled(), "toolbar Clear-Sort button must follow the action's disabled state");

        // Install a sort; the button must enable.
        mWindow->findChild<LogTableView *>()->sortByColumn(categoryCol, Qt::AscendingOrder);
        QCoreApplication::processEvents();
        QVERIFY2(button->isEnabled(), "toolbar Clear-Sort button must enable while a sort is active");

        // Click drops the proxy sort and re-disables the button.
        button->click();
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->FilterProxy()->SortColumn(), -1);
        QVERIFY2(!button->isEnabled(), "toolbar Clear-Sort button must re-disable after the sort is cleared");
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // The `actionOpenNetworkStream` UI entry must be reachable by
    // `objectName` so apptest harnesses (and any future tooling that
    // walks the menu tree) can locate it without poking `ui->`.
    static void TestActionOpenNetworkStreamIsExposed()
    {
        // Local variable name avoids the `MainWindowTest::window`
        // member-shadow C4458 warning under MSVC.
        const TestWindow mainWindow;
        const auto *action = mainWindow.findChild<QAction *>(QStringLiteral("actionOpenNetworkStream"));
        QVERIFY2(action != nullptr, "actionOpenNetworkStream must be reachable via objectName");
        // Ctrl+Shift+N was reassigned to File -> New Window; the
        // network-stream action moved to Ctrl+Shift+L.
        QCOMPARE(action->shortcut(), QKeySequence(QStringLiteral("Ctrl+Shift+L")));
    }

    // Bug 2 regression: `actionPauseStream` is checkable and lives in
    // both the toolbar and the **Stream** menu. The menu stays reachable
    // even with the toolbar hidden. Without an explicit disable while
    // idle, a menu click would flip the action's checked state before
    // `TogglePauseStream`'s `IsStreamingActive()` early-return runs;
    // the toggle then survives into the next session — and the teardown
    // path *cannot* unstick it because `LogModel::Reset()` only emits
    // `streamingFinished` when the prior session was still active.
    //
    // The fix disables the three Stream actions whenever the toolbar
    // is hidden, and force-unchecks `actionPauseStream` defensively so
    // a stuck checked state from any other path can never persist.
    void TestStreamMenuActionsDisabledWhileIdle()
    {
        QAction *pauseAction = FindActionByObjectName(mWindow, QStringLiteral("actionPauseStream"));
        const QAction *followAction = FindActionByObjectName(mWindow, QStringLiteral("actionFollowTail"));
        const QAction *stopAction = FindActionByObjectName(mWindow, QStringLiteral("actionStopStream"));
        QVERIFY(pauseAction != nullptr);
        QVERIFY(followAction != nullptr);
        QVERIFY(stopAction != nullptr);

        // Idle at startup: no stream has been opened yet, the toolbar is
        // hidden, and the Stream menu actions must be disabled so a
        // user click on the menu cannot flip the checked state.
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY` aborts on null.
        QVERIFY(!pauseAction->isEnabled());
        QVERIFY(!followAction->isEnabled());
        QVERIFY(!stopAction->isEnabled());
        QVERIFY(!pauseAction->isChecked());
        // NOLINTEND(clang-analyzer-core.CallAndMessage)

        // `trigger()` ignores disabled actions (Qt won't deliver the
        // `triggered` / `toggled` signals on a disabled action), so even
        // a programmatic activation while idle leaves the checked state
        // alone. This is the user-facing guarantee.
        pauseAction->trigger();
        QVERIFY(!pauseAction->isChecked());
    }

    // Companion to `testStreamMenuActionsDisabledWhileIdle`: even if
    // some external path manages to flip `actionPauseStream` checked
    // (a future caller that programmatically re-enables and checks
    // the action; a test that pokes the QAction directly), the
    // `streamingFinished` slot must clear that stale state at the
    // next session boundary. This validates that my new disable-gate
    // in `UpdateStreamToolbarVisibility` did not interfere with the
    // existing Pause-toggle reset in the slot.
    void TestStaleCheckedPauseClearedOnTeardown()
    {
        QAction *pauseAction = FindActionByObjectName(mWindow, QStringLiteral("actionPauseStream"));
        QVERIFY(pauseAction != nullptr);

        // Simulate the bug condition: action enabled + checked
        // while idle.
        pauseAction->setEnabled(true);
        pauseAction->setChecked(true);
        QVERIFY(pauseAction->isChecked());

        // Drive a streaming session and tear it down. `StopAndKeepRows()` emits
        // a compensating `streamingFinished(Cancelled)` whose slot
        // (in `MainWindow`) resets the Pause toggle and refreshes the
        // toolbar gating. This is the existing reset path that must
        // keep working alongside the new disabled-while-idle invariant.
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY(model != nullptr);

        static_cast<void>(model->BeginStreamingForSyncTest(std::unique_ptr<loglib::LineSource>{}));
        model->StopAndKeepRows();
        QCoreApplication::processEvents();

        // After teardown the action is back to its idle baseline:
        // unchecked (cleared by the `streamingFinished` slot) and
        // disabled (by `UpdateStreamToolbarVisibility` since the
        // toolbar is no longer visible). The next legitimate session
        // will re-enable it from a clean baseline.
        QVERIFY(!pauseAction->isChecked());
        QVERIFY(!pauseAction->isEnabled());
    }

    // Regression: every append used to scroll to the bottom,
    // yanking the user back to the tail mid-read. Chat/log
    // convention: auto-follow only when already at the tail.
    void TestParseErrorsDockAutoFollowOnlyWhenAtTail()
    {
        auto *dock = mWindow->findChild<ParseErrorsDock *>();
        QVERIFY2(dock != nullptr, "MainWindow must own a ParseErrorsDock");
        ParseErrorModel *const errors = mWindow->ActiveSession()->ParseErrors();
        errors->Reset();

        auto *list = dock->findChild<QListView *>(QStringLiteral("parseErrorsList"));
        QVERIFY2(list != nullptr, "ParseErrorsDock must list the errors");

        // Realise the dock so the scrollbar has a real viewport.
        // Offscreen QPA still pumps min/max/value updates as long
        // as the widget tree is shown.
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(mWindow, 60000));
        dock->show();
        dock->raise();
        QCoreApplication::processEvents();

        // Seed enough entries that the list scrolls.
        std::vector<std::string> seedMessages;
        seedMessages.reserve(200);
        for (int i = 0; i < 200; ++i)
        {
            seedMessages.emplace_back(std::string("seed-") + std::to_string(i));
        }
        const std::vector<loglib::ParseError> seed = MessagesAsParseErrors(seedMessages);

        // The errors of a file are read from the first one.
        errors->Append(QStringLiteral("Seed"), seed);
        QCoreApplication::processEvents();
        QCOMPARE(list->verticalScrollBar()->value(), list->verticalScrollBar()->minimum());
        errors->Append(QStringLiteral("More"), MessagesAsParseErrors({"more"}));
        QCoreApplication::processEvents();
        QCOMPARE(list->verticalScrollBar()->value(), list->verticalScrollBar()->minimum());

        // A live tail follows the newest error. Following starts with an empty list, which is at its end.
        QTemporaryDir directory;
        const QString followed = directory.filePath(QStringLiteral("followed.jsonl"));
        {
            QFile file(followed);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write("{\"n\":1}\n") > 0);
        }
        LogSession *const session = mWindow->ActiveSession();
        session->Loader()->OpenLiveTail(followed);
        QTRY_VERIFY_WITH_TIMEOUT(session->Source().IsLive() && session->Model()->rowCount() == 1, 60000);
        errors->Clear();
        errors->Append(QStringLiteral("Seed"), seed);
        QCoreApplication::processEvents();

        QScrollBar *vBar = list->verticalScrollBar();
        QVERIFY2(vBar != nullptr, "the list must have a vertical scrollbar");
        // If offscreen geometry leaves `maximum() == minimum()`
        // we can't distinguish "still at tail" from "moved by us",
        // so the test is meaningless on this platform.
        if (vBar->maximum() <= vBar->minimum())
        {
            QSKIP("offscreen QPA produced a degenerate scrollbar -- can't exercise auto-follow");
        }

        // Park mid-list -- comfortably outside the 4 px tail slack.
        const int parkedPosition = vBar->minimum() + ((vBar->maximum() - vBar->minimum()) / 2);
        vBar->setValue(parkedPosition);
        QCoreApplication::processEvents();
        QCOMPARE(vBar->value(), parkedPosition);

        // New batch mid-read must leave the scrollbar parked.
        errors->Append(
            QStringLiteral("Later"), MessagesAsParseErrors({"late-0", "late-1", "late-2", "late-3", "late-4"})
        );
        QCoreApplication::processEvents();
        QVERIFY2(
            vBar->value() == parkedPosition,
            qPrintable(QStringLiteral(
                           "Scroll position must be preserved when the user was not at the tail "
                           "(parked=%1, after=%2, max=%3)"
            )
                           .arg(parkedPosition)
                           .arg(vBar->value())
                           .arg(vBar->maximum()))
        );

        // Scroll back to tail; auto-follow must re-engage.
        vBar->setValue(vBar->maximum());
        QCoreApplication::processEvents();
        QCOMPARE(vBar->value(), vBar->maximum());

        errors->Append(QStringLiteral("Trailing"), MessagesAsParseErrors({"tail-0", "tail-1", "tail-2"}));
        QCoreApplication::processEvents();
        // After more items land `maximum()` grew; auto-follow
        // must have moved `value` along with it.
        QVERIFY2(
            vBar->value() >= vBar->maximum() - 4,
            qPrintable(QStringLiteral(
                           "Auto-follow must re-pin to the tail when the user was at the tail "
                           "(value=%1, max=%2)"
            )
                           .arg(vBar->value())
                           .arg(vBar->maximum()))
        );
    }

    // Regression: the status button used to total `count +
    // droppedCount`, which didn't match the dock summary ("X
    // errors; Y earlier dropped"). Now the button renders the
    // dropped count inline when non-zero.
    void TestParseErrorsStatusButtonShowsDroppedHint()
    {
        ParseErrorModel *const errors = mWindow->ActiveSession()->ParseErrors();
        auto *statusButton = mWindow->findChild<QPushButton *>(QStringLiteral("parseErrorsStatusButton"));
        QVERIFY2(statusButton != nullptr, "MainWindow must own the parse-errors status button");
        errors->Reset();

        // No drops yet: button uses the plain "%n errors" form.
        errors->Append(QStringLiteral("First"), MessagesAsParseErrors({"a", "b", "c"}));
        QCoreApplication::processEvents();
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(
            !statusButton->text().contains(QStringLiteral("dropped"), Qt::CaseInsensitive),
            qPrintable(QStringLiteral("status button must not mention 'dropped' when nothing was dropped: %1")
                           .arg(statusButton->text()))
        );

        // Force an overflow so `droppedCount > 0`. A batch larger
        // than the cap pre-trims to mint a dropped count.
        const int cap = ParseErrorModel::MAX_ERRORS;
        std::vector<std::string> huge;
        huge.reserve(static_cast<size_t>(cap) + 50);
        for (int i = 0; i < cap + 50; ++i)
        {
            huge.emplace_back(std::string("err-") + std::to_string(i));
        }
        errors->Append(QStringLiteral("Huge"), MessagesAsParseErrors(huge));
        QCoreApplication::processEvents();
        QVERIFY2(errors->DroppedCount() > 0, "fixture must produce a non-zero dropped count");

        // Button must now surface the dropped hint so the user can
        // tell from the status bar that the visible total isn't
        // the whole story.
        QVERIFY2(
            statusButton->text().contains(QStringLiteral("dropped"), Qt::CaseInsensitive),
            qPrintable(QStringLiteral("status button must surface dropped count in its label; got: %1")
                           .arg(statusButton->text()))
        );
        // And the tooltip continues to spell out the breakdown.
        QVERIFY2(
            statusButton->toolTip().contains(QStringLiteral("dropped"), Qt::CaseInsensitive),
            qPrintable(QStringLiteral("status button tooltip must still spell out the breakdown; got: %1")
                           .arg(statusButton->toolTip()))
        );
    }

    // Item 9 (partial): the stream toolbar is movable and may be
    // docked to any of the four `QMainWindow` toolbar areas.
    void TestStreamToolbarIsMovable()
    {
        auto *toolbar = mWindow->findChild<QToolBar *>(QStringLiteral("streamToolbar"));
        QVERIFY2(toolbar != nullptr, "MainWindow must own the stream toolbar");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(toolbar->isMovable(), "stream toolbar must be user-movable");
        QCOMPARE(toolbar->allowedAreas(), Qt::ToolBarAreas(Qt::AllToolBarAreas));
    }

    // Item 1: `insertToolBar(mStreamToolbar, mMainToolbar)` puts the
    // primary toolbar ahead of the stream toolbar in the top dock
    // area, so the combined strip reads "Main | Stream" left to
    // right when streaming. Regressed shape would be "Stream | Main"
    // which looks broken when a live-tail session starts.
    void TestMainToolbarPrecedesStreamToolbar()
    {
        auto *mainBar = mWindow->findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        auto *streamBar = mWindow->findChild<QToolBar *>(QStringLiteral("streamToolbar"));
        QVERIFY2(mainBar != nullptr, "MainWindow must own the primary toolbar");
        QVERIFY2(streamBar != nullptr, "MainWindow must own the stream toolbar");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QCOMPARE(mWindow->toolBarArea(mainBar), Qt::TopToolBarArea);
        QCOMPARE(mWindow->toolBarArea(streamBar), Qt::TopToolBarArea);

        // Walk top-level toolbars in the window's child order; the
        // primary toolbar must appear before the stream toolbar.
        // `findChildren<QToolBar*>` returns children in the order
        // they were `addChild`-ed (which is the `insertToolBar` /
        // `addToolBar` order). The pre-existing `streamToolbar`
        // child was added first, but `insertToolBar` re-parents the
        // new bar ahead of it in the dock area, which is what
        // `QMainWindow` queries to lay them out.
        const QList<QToolBar *> bars = mWindow->findChildren<QToolBar *>(QString{}, Qt::FindDirectChildrenOnly);
        const int mainIdx = static_cast<int>(bars.indexOf(mainBar));
        const int streamIdx = static_cast<int>(bars.indexOf(streamBar));
        QVERIFY2(mainIdx >= 0, "primary toolbar must be a direct child of MainWindow");
        QVERIFY2(streamIdx >= 0, "stream toolbar must be a direct child of MainWindow");

        // X coordinates (in window space) are the most reliable
        // visual-order witness because both bars share the top
        // dock area row. The stream toolbar starts hidden, so we
        // force it visible for the geometry probe and restore
        // afterwards. Showing the window + `qWaitForWindowExposed`
        // is what makes the layout deterministic across hosts --
        // an offscreen-platform fixture that never enters the
        // event loop has been observed to leave both bars at x=0
        // until something exposes the window.
        const bool windowWasVisible = mWindow->isVisible();
        const bool streamWasVisible = streamBar->isVisible();
        streamBar->setVisible(true);
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(mWindow, 60000));
        mWindow->adjustSize();
        QCoreApplication::processEvents();
        QVERIFY2(
            mainBar->x() < streamBar->x(),
            qPrintable(QStringLiteral("main toolbar (x=%1) must precede stream toolbar (x=%2)")
                           .arg(mainBar->x())
                           .arg(streamBar->x()))
        );
        streamBar->setVisible(streamWasVisible);
        if (!windowWasVisible)
        {
            mWindow->hide();
        }
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Item 1: the "Open Stream" split button surfaces the log-stream
    // action on its primary face and the network-stream action in
    // its dropdown. Validates both the default-action wiring and the
    // popup-menu population so a `setDefaultAction` regression (no
    // icon on the button) or a missing menu entry would be caught
    // separately.
    void TestOpenStreamSplitButtonPopup()
    {
        auto *button = mWindow->findChild<QToolButton *>(QStringLiteral("openStreamSplitButton"));
        QVERIFY2(button != nullptr, "primary toolbar must host the open-stream split button");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QCOMPARE(button->popupMode(), QToolButton::MenuButtonPopup);

        const QAction *defaultAction = button->defaultAction();
        QVERIFY2(defaultAction != nullptr, "split button must have a default action");
        QCOMPARE(defaultAction->objectName(), QStringLiteral("actionOpenLogStream"));

        const QMenu *menu = button->menu();
        QVERIFY2(menu != nullptr, "split button must have a popup menu");
        QStringList menuNames;
        for (const QAction *act : menu->actions())
        {
            menuNames.append(act != nullptr ? act->objectName() : QStringLiteral("<null>"));
        }
        QCOMPARE(
            menuNames, (QStringList{QStringLiteral("actionOpenLogStream"), QStringLiteral("actionOpenNetworkStream")})
        );
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Regression for the split-button blank-icon bug: the split
    // button was added to the toolbar via `addWidget`, which wraps
    // it in an internal `QWidgetAction` that does NOT appear in
    // `mMainToolbar->actions()`. The first cut of `RefreshThemedIcons`
    // iterated only the toolbar's `actions()` list, so
    // `actionOpenLogStream` (tagged with `svgIconPath`) was never
    // reached; the split button's `setDefaultAction` sync therefore
    // pulled an empty icon and the button rendered as a blank box.
    // The corresponding `actionOpenNetworkStream` entry in the
    // dropdown menu had the same problem.
    //
    // We now route every themed action through `mThemedActions`
    // (anchor-driven, not toolbar-iteration-driven). Three asserts
    // pin the contract: both underlying actions carry a non-empty
    // icon, AND the button face (synced from the default action)
    // renders one too. Any future refactor that reverts to the
    // toolbar-iteration shape would lose one or more of these.
    void TestOpenStreamSplitButtonAndMenuHaveThemedIcons()
    {
        auto *button = mWindow->findChild<QToolButton *>(QStringLiteral("openStreamSplitButton"));
        auto *openLog = mWindow->findChild<QAction *>(QStringLiteral("actionOpenLogStream"));
        auto *openNet = mWindow->findChild<QAction *>(QStringLiteral("actionOpenNetworkStream"));
        QVERIFY2(button != nullptr, "primary toolbar must host the open-stream split button");
        QVERIFY2(openLog != nullptr, "actionOpenLogStream must exist");
        QVERIFY2(openNet != nullptr, "actionOpenNetworkStream must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(
            !openLog->icon().isNull(),
            "actionOpenLogStream must carry a themed icon (split button's default-action icon source)"
        );
        QVERIFY2(
            !openNet->icon().isNull(),
            "actionOpenNetworkStream must carry a themed icon (popup-menu entry next to Log Stream)"
        );
        // QToolButton::setDefaultAction syncs the action's icon
        // onto the button; an empty action icon would land an
        // empty button icon. Asserting on the button face directly
        // catches the visual regression even if the sync is ever
        // re-routed.
        QVERIFY2(!button->icon().isNull(), "split button face must render a non-empty icon");
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Companion regression for the split-button blank-icon bug:
    // it is not enough that the icons are non-null at construction.
    // The original bug also meant a Light <-> Dark flip would
    // leave the (initial-tint) icon stale while every other
    // toolbar action repainted. Pinning palette tracking on
    // `actionOpenLogStream` specifically guards against a future
    // refactor that keeps the constructor-time tint but drops the
    // refresh hook for this action.
    void TestOpenStreamActionsTrackPalette()
    {
        auto *toolbar = mWindow->findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        auto *openLog = mWindow->findChild<QAction *>(QStringLiteral("actionOpenLogStream"));
        QVERIFY2(toolbar != nullptr, "MainWindow must own the primary toolbar");
        QVERIFY2(openLog != nullptr, "actionOpenLogStream must exist");

        // Match the AA-tolerant pixel walk used by
        // `TestMainToolbarIconsTrackPalette`; kept inline rather
        // than hoisted so a future cleanup that drops one test
        // doesn't leave the other one referencing a vanished helper.
        auto opaquePixelCount = [](const QIcon &icon, QRgb expected) -> int {
            const QSize size{20, 20};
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

        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QPalette greenPalette = toolbar->palette();
        greenPalette.setColor(QPalette::Active, QPalette::WindowText, QColor(0, 200, 0));
        greenPalette.setColor(QPalette::Inactive, QPalette::WindowText, QColor(0, 200, 0));
        toolbar->setPalette(greenPalette);
        mWindow->setPalette(greenPalette);
        QCoreApplication::processEvents();
        QVERIFY2(
            opaquePixelCount(openLog->icon(), qRgb(0, 200, 0)) > 0,
            "actionOpenLogStream icon must repaint in the palette WindowText colour"
        );
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Status-bar Clear-sort indicator must be hidden by default,
    // surface when a sort is installed, and hide again when the
    // sort is dropped. Mirrors the existing Clear-filters
    // status-button behaviour.
    void TestClearSortStatusButtonVisibilityFollowsSort()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "fixture must expose `category` column");

        auto *button = mWindow->findChild<QPushButton *>(QStringLiteral("clearSortStatusButton"));
        QVERIFY2(button != nullptr, "status bar must host the clear-sort indicator");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(button->isHidden(), "indicator must be hidden when no sort is active");

        mWindow->findChild<LogTableView *>()->sortByColumn(categoryCol, Qt::AscendingOrder);
        QCoreApplication::processEvents();
        QVERIFY2(!button->isHidden(), "indicator must surface when a sort becomes active");

        // Clicking triggers `actionClearSort`; the next
        // `layoutChanged` must hide the indicator again.
        button->click();
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->FilterProxy()->SortColumn(), -1);
        QVERIFY2(button->isHidden(), "indicator must hide again after a clear");
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // `actionClearSort` enable state must follow the proxy's sort
    // column. Mirrors `actionClearAllFilters`'s gating.
    void TestActionClearSortEnableStateFollowsSort()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "fixture must expose `category` column");

        auto *action = mWindow->findChild<QAction *>(QStringLiteral("actionClearSort"));
        QVERIFY2(action != nullptr, "actionClearSort must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(!action->isEnabled(), "actionClearSort must start disabled");

        mWindow->findChild<LogTableView *>()->sortByColumn(categoryCol, Qt::DescendingOrder);
        QCoreApplication::processEvents();
        QVERIFY2(action->isEnabled(), "actionClearSort must enable while a sort is active");

        mWindow->findChild<LogTableView *>()->sortByColumn(-1, Qt::AscendingOrder);
        QCoreApplication::processEvents();
        QVERIFY2(!action->isEnabled(), "actionClearSort must disable again after a clear");
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Item 1: `actionPauseStream` carries an alternate
    // `svgIconPathChecked` glyph so the button invites the
    // opposite transition (pause when running, play when paused),
    // matching the media-player convention every user already
    // knows. Without the On-state pixmap the icon would stay on
    // the pause glyph even while ingestion is paused, leaving the
    // user with no visual cue that another click will resume.
    void TestPauseActionSwapsIconOnCheckedState()
    {
        auto *pauseAction = mWindow->findChild<QAction *>(QStringLiteral("actionPauseStream"));
        QVERIFY2(pauseAction != nullptr, "actionPauseStream must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(pauseAction->isCheckable(), "actionPauseStream must be checkable");

        const QIcon icon = pauseAction->icon();
        QVERIFY2(!icon.isNull(), "actionPauseStream must carry a themed icon");

        // `QIcon::pixmap(size, Normal, Off/On)` returns the
        // best-matching pixmap for the requested state. When the
        // On state has its own registered pixmap the two images
        // differ; if the override is missing Qt falls back to the
        // Off pixmap and the images compare equal.
        const QSize size{20, 20};
        const QImage offImage = icon.pixmap(size, QIcon::Normal, QIcon::Off).toImage();
        const QImage onImage = icon.pixmap(size, QIcon::Normal, QIcon::On).toImage();
        QVERIFY2(!offImage.isNull(), "Off-state pixmap must be available");
        QVERIFY2(!onImage.isNull(), "On-state pixmap must be available");
        QVERIFY2(
            offImage != onImage, "actionPauseStream's checked-state icon must differ from its unchecked-state icon"
        );
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Item 1: the split button is added via `QToolBar::addWidget`,
    // which does NOT propagate the toolbar's `iconSize` /
    // `toolButtonStyle`. We mirror them explicitly in
    // `BuildMainToolbar`; this test pins that contract so a future
    // refactor that drops the explicit setters would leave the
    // split button visually off-size from every other action.
    void TestOpenStreamSplitButtonMatchesToolbarSizing()
    {
        auto *toolbar = mWindow->findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        QVERIFY2(toolbar != nullptr, "MainWindow must own the primary toolbar");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        auto *button = mWindow->findChild<QToolButton *>(QStringLiteral("openStreamSplitButton"));
        QVERIFY2(button != nullptr, "primary toolbar must host the open-stream split button");
        QCOMPARE(button->iconSize(), toolbar->iconSize());
        QCOMPARE(button->toolButtonStyle(), Qt::ToolButtonIconOnly);
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Item 1: the stream toolbar shares the top dock-area row with
    // the main toolbar when streaming, so the two must use the
    // same icon edge length and button style -- otherwise the
    // combined strip jumps from compact-icon to icon+text mid-row
    // and looks unfinished. Pinned to catch any future drift.
    void TestStreamToolbarMirrorsMainToolbarStyle()
    {
        auto *mainBar = mWindow->findChild<QToolBar *>(QStringLiteral("mainToolbar"));
        auto *streamBar = mWindow->findChild<QToolBar *>(QStringLiteral("streamToolbar"));
        QVERIFY2(mainBar != nullptr, "MainWindow must own the primary toolbar");
        QVERIFY2(streamBar != nullptr, "MainWindow must own the stream toolbar");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QCOMPARE(streamBar->iconSize(), mainBar->iconSize());
        QCOMPARE(streamBar->toolButtonStyle(), mainBar->toolButtonStyle());
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }
};

QTEST_MAIN(MainWindowTest)
#include "main_window_test.moc"
