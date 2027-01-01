#include "apptest_support.hpp"
#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/record_details_controller.hpp"
#include "commands/row_actions.hpp"
#include "condition_fields.hpp"
#include "dialogs/advanced_filter_editor.hpp"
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
#include "models/highlight_rule_set.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "support/qstring_path.hpp"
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
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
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
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ColumnMenusWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // Triggering `Edit` on a header-menu filter submenu opens a
    // `FilterEditor` bound to the filter's column.
    void TestHeaderContextMenuEditOpensEditor()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        const QString filterId = QStringLiteral("header-edit");
        SetFilter(mWindow->ActiveSession(), filterId, levelCol, Values({QStringLiteral("info")}));
        QCoreApplication::processEvents();

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(levelCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard menuDeleter([&built] { built->deleteLater(); });

        const QMenu *subMenu = built->findChild<QMenu *>(filterId);
        QVERIFY2(subMenu != nullptr, "filter sub-menu must be exposed");
        QAction *editAction = nullptr;
        const QString editLabel = MainWindow::tr("Edit\u2026");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        for (QAction *act : subMenu->actions())
        {
            if (act->text() == editLabel)
            {
                editAction = act;
                break;
            }
        }
        QVERIFY2(editAction != nullptr, "sub-menu must contain an Edit action");

        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        editAction->trigger();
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
        QVERIFY2(editor != nullptr, "Edit must open a FilterEditor");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage,clang-analyzer-core.NonNullParamChecker): false positive.
        QCOMPARE(PickedColumn(*editor), levelCol);
        QVERIFY2(
            mWindow->ActiveSession()->Filters().ById().contains(filterId.toStdString()),
            "Edit must not drop the filter; the lambda re-resolves mFilters[id] live"
        );

        editor->close();
        editor->deleteLater();
        QCoreApplication::processEvents();
    }

    // The header menu must keep a stable, polished order: Hide →
    // separator → Add filter → filter submenus. The order is only
    // encoded in `BuildHeaderContextMenu`'s control flow, so a
    // future reorder could quietly break the menu's polish without
    // tripping any other test.
    void TestHeaderContextMenuActionOrdering()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Hide `msg` to assert it does *not* leak into the menu
        // (re-showing is owned by the `View` menu), add a filter on
        // `level` so the filter group is present, and root the menu
        // at `level` (still visible) so every group is reachable.
        mWindow->ActiveView()->Columns().SetVisible(msgCol, false);
        const QString filterId = QStringLiteral("order-test");
        SetFilter(mWindow->ActiveSession(), filterId, levelCol, Values({QStringLiteral("info")}));
        QCoreApplication::processEvents();

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(levelCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard menuDeleter([&built] { built->deleteLater(); });

        const QList<QAction *> topActions = built->actions();
        QCOMPARE(topActions.size(), 9);

        // Order: Hide, Edit column, separator, Add filter on,
        // filter submenu, separator, Sort asc, Sort desc,
        // Clear sort. Sort sits after filter so column-
        // mutation actions group above row-projection ones.
        QVERIFY2(topActions[0]->text().startsWith("Hide"), "first action must be Hide");
        QVERIFY2(topActions[1]->text().startsWith("Edit Column"), "second action must be Edit Column ...");
        QVERIFY2(topActions[2]->isSeparator(), "third action must be a separator");
        QVERIFY2(topActions[3]->text().startsWith("Add Filter on"), "fourth action must be Add filter on ...");
        QVERIFY2(!topActions[4]->isSeparator(), "fifth action must be the filter submenu");
        QVERIFY2(topActions[5]->isSeparator(), "sixth action must be the sort-block separator");
        QVERIFY2(topActions[6]->text().startsWith("Sort Ascending"), "seventh action must be Sort Ascending");
        QVERIFY2(topActions[7]->text().startsWith("Sort Descending"), "eighth action must be Sort Descending");
        // The trailing Clear-sort entry is the shared
        // `actionClearSort` re-attached; pin by `objectName` so the
        // entry's text can evolve in the .ui without a test edit.
        QCOMPARE(topActions[8]->objectName(), QStringLiteral("actionClearSort"));
    }

    // `SetColumnVisible(idx, false)` flips `Column::visible` and
    // hides the matching header section.
    void TestHideColumnUpdatesHeaderAndConfiguration()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(
            model->Layout().Columns()[static_cast<size_t>(levelCol)].visible,
            "column must default to visible before hide"
        );

        mWindow->ActiveView()->Columns().SetVisible(levelCol, false);

        QVERIFY2(
            !model->Layout().Columns()[static_cast<size_t>(levelCol)].visible, "Column::visible must flip to false"
        );
        const QHeaderView *header = mWindow->findChild<LogTableView *>()->horizontalHeader();
        QVERIFY2(header != nullptr, "view must own a horizontal header");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(header->isSectionHidden(levelCol), "header section must be hidden");
    }

    // The header menu must never advertise a hidden column on a
    // visible-column right-click: re-showing hidden columns is
    // intentionally delegated to the `View` menu (the only escape
    // hatch when *every* column is hidden, since no header section
    // is left to right-click). Built against a visible clicked
    // column so the `Hide` entry is present and the contrast is
    // sharp. Pinned so a future regression that reintroduces a
    // `Show column` submenu trips here.
    void TestHeaderContextMenuOmitsShowColumnSubmenu()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        mWindow->ActiveView()->Columns().SetVisible(msgCol, false);

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(levelCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard menuDeleter([&built] { built->deleteLater(); });

        const QList<QAction *> topActions = built->actions();
        QVERIFY2(!topActions.isEmpty(), "visible-column menu must contain at least the Hide entry");
        QVERIFY2(topActions.front()->text().startsWith("Hide"), "first action must be the Hide entry");

        for (const QAction *act : topActions)
        {
            QVERIFY2(
                act->text() != QStringLiteral("Show column"),
                "header context menu must not offer a Show column submenu (use the View menu)"
            );
            QVERIFY2(
                act->text() != QStringLiteral("msg"),
                "header context menu must not list the hidden `msg` column as an action"
            );
        }
    }

    // For a hidden column the menu must omit both `Hide` and
    // `Add filter on ...` (both would be confusing no-ops). The
    // hidden-column right-click is only reachable via the test
    // seam -- production right-clicks fire on visible sections --
    // and re-showing hidden columns is delegated to the `View`
    // menu, so the resulting menu is empty in this branch.
    void TestHeaderContextMenuOmitsHideForHiddenColumn()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        mWindow->ActiveView()->Columns().SetVisible(levelCol, false);

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(levelCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard menuDeleter([&built] { built->deleteLater(); });

        for (const QAction *act : built->actions())
        {
            QVERIFY2(
                !act->text().startsWith("Hide"), "menu rooted at a hidden column must not advertise a Hide action"
            );
            QVERIFY2(
                !act->text().startsWith("Add Filter on"),
                "menu rooted at a hidden column must not advertise an Add-filter action"
            );
        }
    }

    // Triggering Add filter opens a `FilterEditor` with the row
    // combobox already pointed at the clicked column.
    void TestHeaderContextMenuAddFilterOpensEditorWithColumnPreselected()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(levelCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard menuDeleter([&built] { built->deleteLater(); });

        QAction *addFilterAction = nullptr;
        for (QAction *act : built->actions())
        {
            if (act->text().startsWith(QStringLiteral("Add Filter on")))
            {
                addFilterAction = act;
                break;
            }
        }
        QVERIFY2(addFilterAction != nullptr, "menu must contain an `Add filter on ...` action");

        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        addFilterAction->trigger();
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
        QVERIFY2(editor != nullptr, "Add filter must spawn a FilterEditor");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage,clang-analyzer-core.NonNullParamChecker): false positive.
        QCOMPARE(PickedColumn(*editor), levelCol);

        editor->close();
        editor->deleteLater();
        QCoreApplication::processEvents();
    }

    // Every existing filter on the clicked column gets a per-filter
    // submenu (titled with its display value, mirroring the Filters
    // menu) carrying `Edit` and `Remove` actions.
    void TestHeaderContextMenuListsExistingFiltersForColumn()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Two filters on `level`, one on `msg` (the latter must
        // not appear in the menu rooted at `level`).
        const QString levelFilter1 = QStringLiteral("level-filter-1");
        const QString levelFilter2 = QStringLiteral("level-filter-2");
        const QString msgFilter = QStringLiteral("msg-filter");
        SetFilter(mWindow->ActiveSession(), levelFilter1, levelCol, Values({QStringLiteral("info")}));
        SetFilter(mWindow->ActiveSession(), levelFilter2, levelCol, Values({QStringLiteral("warn")}));
        SetFilter(
            mWindow->ActiveSession(),
            msgFilter,
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"}
        );
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(3));

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(levelCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard menuDeleter([&built] { built->deleteLater(); });

        const QList<QMenu *> subMenus = built->findChildren<QMenu *>();
        QCOMPARE(subMenus.size(), 2);
        QVERIFY2(built->findChild<QMenu *>(levelFilter1) != nullptr, "level-filter-1 submenu must be exposed");
        QVERIFY2(built->findChild<QMenu *>(levelFilter2) != nullptr, "level-filter-2 submenu must be exposed");
        QVERIFY2(
            built->findChild<QMenu *>(msgFilter) == nullptr,
            "filters on a different column must not appear in this header menu"
        );

        // Use MainWindow's translation context so a future
        // translation of "Edit" / "Remove" cannot silently break
        // this assertion.
        const QString editLabel = MainWindow::tr("Edit\u2026");
        const QString removeLabel = MainWindow::tr("Remove");
        for (const QMenu *subMenu : subMenus)
        {
            QVERIFY2(subMenu != nullptr, "filter sub-menu pointer must be non-null");
            const QList<QAction *> actions = subMenu->actions();
            QStringList labels;
            // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
            for (const QAction *act : actions)
            {
                labels.append(act->text());
            }
            QVERIFY2(labels.contains(editLabel), "filter sub-menu must contain an Edit action");
            QVERIFY2(labels.contains(removeLabel), "filter sub-menu must contain a Remove action");
        }
    }

    // Regression: the `Add filter on ...` lambda must re-resolve by
    // keys, so a column reorder between menu build and click still
    // targets the column's current index. Mirrors
    // `TestEditFilterAfterColumnReorderUsesCurrentRow`.
    void TestHeaderContextMenuAddFilterAfterColumnReorderResolvesByKeys()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int columnCount = model->columnCount();
        QVERIFY2(columnCount >= 2, "fixture must yield at least two columns");

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(levelCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard menuDeleter([&built] { built->deleteLater(); });

        QAction *addFilterAction = nullptr;
        for (QAction *act : built->actions())
        {
            if (act->text().startsWith(QStringLiteral("Add Filter on")))
            {
                addFilterAction = act;
                break;
            }
        }
        QVERIFY2(addFilterAction != nullptr, "menu must contain an `Add filter on ...` action");

        // Reorder `level` after the menu is built but before the
        // action is triggered; the lambda must re-resolve the index
        // from the captured keys.
        const int src = levelCol;
        const int dest = (src == 0) ? columnCount - 1 : 0;
        QVERIFY(src != dest);
        mWindow->ActiveView()->TableView()->horizontalHeader()->moveSection(src, dest);
        QCoreApplication::processEvents();
        QCOMPARE(ColumnByHeader(*model, QStringLiteral("category")), dest);

        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        addFilterAction->trigger();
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
        QVERIFY2(editor != nullptr, "Add filter must spawn a FilterEditor");
        // The editor's row must reflect the post-reorder index,
        // proving the lambda re-resolved by keys rather than
        // freezing on the build-time index.
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage,clang-analyzer-core.NonNullParamChecker): false positive.
        QCOMPARE(PickedColumn(*editor), dest);

        editor->close();
        editor->deleteLater();
        QCoreApplication::processEvents();
    }

    // `Column::visible` survives the Save / Reset / Load round-trip
    // (driven through the manager directly so the file dialogs
    // don't pop).
    void TestColumnVisibilityRoundTripsThroughSaveLoad()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();

        mWindow->ActiveView()->Columns().SetVisible(levelCol, false);
        QVERIFY(!model->Layout().Columns()[static_cast<size_t>(levelCol)].visible);

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString savedPath = savedDir.filePath(QStringLiteral("config.json"));
        SaveLayoutForTest(*model, savedPath.toStdString());

        // `Reset` wipes the model; `Load` repopulates columns;
        // `ApplyColumnVisibility` is the production hook that pushes
        // the loaded flags onto the header.
        model->Reset();
        LoadLayoutForTest(*model, savedPath.toStdString());
        mWindow->ActiveView()->Columns().ApplyVisibility();
        QCoreApplication::processEvents();

        const auto &reloadedColumns = model->Layout().Columns();
        QVERIFY2(
            static_cast<size_t>(levelCol) < reloadedColumns.size(), "level column index must remain valid after reload"
        );
        QVERIFY2(
            !reloadedColumns[static_cast<size_t>(levelCol)].visible, "hidden flag must survive Save / Reset / Load"
        );

        const QHeaderView *header = mWindow->findChild<LogTableView *>()->horizontalHeader();
        QVERIFY2(header != nullptr, "view must own a horizontal header");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(header->isSectionHidden(levelCol), "header section must remain hidden after reload");
    }

    // Pin the wire format: `Save` output must contain `visible`
    // for both visible and hidden columns. A future Glaze meta
    // change that hides the field would surface here.
    void TestColumnVisibleFieldEmittedInSavedJson()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        mWindow->ActiveView()->Columns().SetVisible(levelCol, false);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString path = tempDir.filePath(QStringLiteral("with-visible.json"));
        SaveLayoutForTest(*model, path.toStdString());

        QFile file(path);
        QVERIFY(file.open(QFile::ReadOnly));
        const QByteArray contents = file.readAll();
        QVERIFY2(contents.contains("\"visible\": true"), "JSON must contain \"visible\": true");
        QVERIFY2(contents.contains("\"visible\": false"), "JSON must contain \"visible\": false");
    }

    // Regression: `Reset` emits `modelReset`, which clears every
    // `setSectionHidden` flag. The configuration's `Column::visible`
    // survives, and the wired `modelReset -> ApplyColumnVisibility`
    // pushes the flags back. Without it, a hidden column would be
    // silently re-shown after every reset.
    void TestVisibilityReappliedAfterModelReset()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();

        mWindow->ActiveView()->Columns().SetVisible(levelCol, false);
        const QHeaderView *header = mWindow->findChild<LogTableView *>()->horizontalHeader();
        QVERIFY2(header != nullptr, "view must own a horizontal header");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(header->isSectionHidden(levelCol), "precondition: section hidden");

        const QSignalSpy resetSpy(model, &QAbstractItemModel::modelReset);
        QVERIFY(resetSpy.isValid());
        model->Reset();
        QCoreApplication::processEvents();
        QVERIFY2(resetSpy.count() >= 1, "Reset must emit modelReset");

        QVERIFY2(
            !model->Layout().Columns().empty(),
            "configuration columns must survive Reset (Reset wipes data, not configuration)"
        );
        QVERIFY2(
            !model->Layout().Columns()[static_cast<size_t>(levelCol)].visible, "Column::visible flag must survive Reset"
        );
        QVERIFY2(header->isSectionHidden(levelCol), "modelReset hook must reapply Column::visible to the header");
    }

    // Renaming a column refreshes the tooltip header but keeps
    // the funnel and "Filters:" section. Pins that
    // `mColumnFilterDetails` is keyed by section, not by label.
    void TestHeaderFilterIndicatorSurvivesColumnRename()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        const QString needle = QStringLiteral("m9");
        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("hf-rename"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = needle.toStdString()}
        );
        QCoreApplication::processEvents();
        QVERIFY2(HeaderShowsFilter(*model, msgCol), "precondition: filter recorded on msg column");

        model->Table().SetColumnHeader(static_cast<size_t>(msgCol), std::string("message"));
        model->NotifyColumnEdited(msgCol);
        QCoreApplication::processEvents();

        QVERIFY2(
            HeaderShowsFilter(*model, msgCol),
            "rename must not clear the per-column filter cache (keyed by section, not label)"
        );

        const QVariant decoration = model->headerData(msgCol, Qt::Horizontal, Qt::DecorationRole);
        QVERIFY(decoration.canConvert<QIcon>());
        QVERIFY2(!decoration.value<QIcon>().isNull(), "funnel decoration must survive a column rename");

        const QString tooltip = model->headerData(msgCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(tooltip.contains(QStringLiteral("message")), "tooltip header line must reflect the renamed label");
        QVERIFY2(tooltip.contains(QStringLiteral("Filters:")), "tooltip must keep its Filters section after rename");
        QVERIFY2(tooltip.contains(needle), "Filters section must still list the active filter title after rename");
    }

    // Hiding then re-showing a filtered column keeps the funnel
    // attached. Visibility doesn't change `filter.row`, so the
    // sync calls in `SetColumnVisible` / `ApplyColumnVisibility`
    // are no-ops -- but the symmetric wiring is what we pin.
    void TestHeaderFilterIndicatorSurvivesColumnHideShow()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "category column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("hf-visibility"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m4"}
        );
        QCoreApplication::processEvents();
        QVERIFY2(HeaderShowsFilter(*model, msgCol), "precondition: filter installed on msg column");

        mWindow->ActiveView()->Columns().SetVisible(msgCol, false);
        QCoreApplication::processEvents();
        // Hiding is a header-view concern; the filter cache stays.
        QVERIFY2(HeaderShowsFilter(*model, msgCol), "hiding a column must not drop the per-column filter cache entry");

        mWindow->ActiveView()->Columns().SetVisible(msgCol, true);
        QCoreApplication::processEvents();
        QVERIFY2(HeaderShowsFilter(*model, msgCol), "re-showing the column must surface the same cache entry");

        const QVariant decoration = model->headerData(msgCol, Qt::Horizontal, Qt::DecorationRole);
        QVERIFY(decoration.canConvert<QIcon>());
        QVERIFY2(
            !decoration.value<QIcon>().isNull(),
            "funnel decoration must reappear with the column on a hide -> show round trip"
        );
    }

    // After a `Level -> String` demote the filter still stands for the
    // level, so the "Filters:" section must keep the name the user chose.
    void TestHeaderFilterTooltipKeepsLevelNameAfterDemote()
    {
        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        const TempJsonFile emptyFixture(QStringList{});
        auto fileSource = std::make_unique<loglib::FileLineSource>(emptyFixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        (void)model->BeginStreamingForSyncTest(std::move(fileSource));

        // Cap of 3: batch 1 promotes to Level (dict size 2);
        // batch 2 trips the cap and demotes back to String.
        constexpr uint16_t TEST_CAP = 3;
        model->Table().SetEnumValueCap(TEST_CAP);

        loglib::KeyIndex &keys = model->Table().Keys();
        const auto makeLine = [&](const std::string &value) {
            std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
            values.emplace_back(keys.GetOrInsert("level"), loglib::LogValue(value));
            return loglib::LogLine{std::move(values), *sourcePtr, 0};
        };

        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("level");
            batch.lines.push_back(makeLine("info"));
            batch.lines.push_back(makeLine("info"));
            batch.lines.push_back(makeLine("warn"));
            model->AppendBatch(std::move(batch));
        }

        const int levelCol = ColumnByHeader(*model, QStringLiteral("level"));
        QVERIFY2(levelCol >= 0, "level column must exist after promotion");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Level);

        // Submit `Info` while the column is still Level; the
        // pre-demote tooltip lists the canonical name.
        const QString filterId = QStringLiteral("hf-level-demote");
        SetFilter(mWindow->ActiveSession(), filterId, levelCol, Values({QStringLiteral("Info")}));
        QCoreApplication::processEvents();

        const QString tooltipBefore = model->headerData(levelCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(
            tooltipBefore.contains(QStringLiteral("Info")),
            "tooltip pre-demote must list the canonical Level name the user submitted"
        );

        // Batch 2 overflows the cap and demotes `level` to String.
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 4;
            batch.lines.push_back(makeLine("error"));
            batch.lines.push_back(makeLine("debug"));
            batch.lines.push_back(makeLine("trace"));
            model->AppendBatch(std::move(batch));
        }
        QCoreApplication::processEvents();

        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::String);

        const QString tooltipAfter = model->headerData(levelCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(
            tooltipAfter.contains(QStringLiteral("Filters:")), "tooltip post-demote must keep its Filters section"
        );
        QVERIFY2(
            tooltipAfter.contains(QStringLiteral("&bull; Info")), "tooltip post-demote must keep the chosen level name"
        );

        model->EndStreaming(false);
    }

    // The other tests only cover `BuildFilterTitle`'s String
    // branch. Pin the Enumeration and numeric-range branches so
    // their tooltip rendering stays correct.
    void TestHeaderFilterTooltipForEnumAndNumericFilters()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "category column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Enumeration);

        // Enum branch: assert each selected value is mentioned;
        // the exact separator is an implementation detail. The
        // local lifts the `{a, b}` list out of the `Q_ARG` macro,
        // which would mis-parse the embedded comma.
        const QStringList enumValues{QStringLiteral("info"), QStringLiteral("warn")};
        SetFilter(mWindow->ActiveSession(), QStringLiteral("hf-enum"), levelCol, Values(enumValues));
        QCoreApplication::processEvents();

        const QString enumTooltip = model->headerData(levelCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(enumTooltip.contains(QStringLiteral("Filters:")), "enum filter must show in the Filters section");
        QVERIFY2(
            enumTooltip.contains(QStringLiteral("info")) && enumTooltip.contains(QStringLiteral("warn")),
            "enum tooltip must list every selected value"
        );

        // Wipe the enum filter so the numeric branch starts clean
        // and the two filter bullets don't collide.
        mWindow->ActiveSession()->Filters().Clear();
        QCoreApplication::processEvents();
        QVERIFY2(
            mWindow->ActiveSession()->Filters().ById().empty(), "ClearAllFilters must drain mFilters between branches"
        );

        // Numeric branch: `BuildFilterTitle` formats from
        // `LogFilter::Type`, not the column's declared type, so a
        // numeric filter on the (string) `msg` column still
        // exercises this branch.
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("hf-numeric"),
            msgCol,
            loglib::NumberCondition{.min = 1.5, .max = 42.0}
        );
        QCoreApplication::processEvents();

        const QString numericTooltip = model->headerData(msgCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(
            numericTooltip.contains(QStringLiteral("Filters:")), "numeric filter must show in the Filters section"
        );
        // Both bounds must appear; the separator (`>=`, `<=`,
        // dash) is an implementation detail.
        QVERIFY2(
            numericTooltip.contains(QStringLiteral("1.5")) && numericTooltip.contains(QStringLiteral("42")),
            "numeric tooltip must list both bounds"
        );
    }

    // Hiding the sorted-by column would leave the sort active
    // with no UI glyph to clear it (the indicator lives on a
    // zero-width section). `SetColumnVisible` resets the sort.
    void TestHidingSortedColumnClearsSort()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY2(tableView != nullptr, "MainWindow must own a LogTableView");
        const QHeaderView *header = tableView->horizontalHeader();
        QVERIFY2(header != nullptr, "view must own a horizontal header");

        // Sort by `level` so the indicator points at it.
        tableView->sortByColumn(levelCol, Qt::AscendingOrder);
        QCoreApplication::processEvents();
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(header->isSortIndicatorShown(), "precondition: sort indicator must be shown after sortByColumn");
        QCOMPARE(header->sortIndicatorSection(), levelCol);

        mWindow->ActiveView()->Columns().SetVisible(levelCol, false);

        QVERIFY2(
            !header->isSortIndicatorShown() || header->sortIndicatorSection() != levelCol,
            "hiding the sorted column must clear the sort indicator"
        );
    }

    // Hiding a non-sorted column must NOT touch the sort indicator
    // -- only the case where the user actively hides the column they
    // sorted by needs the reset.
    void TestHidingUnsortedColumnLeavesSortAlone()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        auto *tableView = mWindow->findChild<LogTableView *>();
        const QHeaderView *header = tableView->horizontalHeader();

        tableView->sortByColumn(levelCol, Qt::AscendingOrder);
        QCoreApplication::processEvents();
        QCOMPARE(header->sortIndicatorSection(), levelCol);

        mWindow->ActiveView()->Columns().SetVisible(msgCol, false);

        QVERIFY2(
            header->isSortIndicatorShown() && header->sortIndicatorSection() == levelCol,
            "hiding an unrelated column must not change the sort indicator"
        );
    }

    // The header menu always offers `Add filter on "<col>"...` so
    // the user can scope a filter to the clicked column without
    // leaving the right-click menu.
    void TestHeaderContextMenuOffersAddFilter()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(levelCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard menuDeleter([&built] { built->deleteLater(); });

        const QAction *addFilterAction = nullptr;
        for (const QAction *act : built->actions())
        {
            if (act->text().startsWith(QStringLiteral("Add Filter on")))
            {
                addFilterAction = act;
                break;
            }
        }
        QVERIFY2(addFilterAction != nullptr, "menu must contain an `Add filter on ...` action");
        QVERIFY2(
            // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
            addFilterAction->text().contains(QStringLiteral("category")),
            "Add filter action title must reference the clicked column"
        );
    }

    // Triggering `Remove` on a header-menu filter submenu drops
    // the filter from `mFilters` (and the wire-format mirror).
    void TestHeaderContextMenuRemoveClearsFilter()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");

        const QString filterId = QStringLiteral("header-remove");
        SetFilter(mWindow->ActiveSession(), filterId, levelCol, Values({QStringLiteral("info")}));
        QCoreApplication::processEvents();
        QVERIFY2(
            mWindow->ActiveSession()->Filters().ById().contains(filterId.toStdString()),
            "filter must land in mFilters before remove"
        );

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(levelCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard menuDeleter([&built] { built->deleteLater(); });

        const QMenu *subMenu = built->findChild<QMenu *>(filterId);
        QVERIFY2(subMenu != nullptr, "filter sub-menu must be exposed via the struct");
        QAction *removeAction = nullptr;
        const QString removeLabel = MainWindow::tr("Remove");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        for (QAction *act : subMenu->actions())
        {
            if (act->text() == removeLabel)
            {
                removeAction = act;
                break;
            }
        }
        QVERIFY2(removeAction != nullptr, "sub-menu must contain a Remove action");

        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        removeAction->trigger();
        QCoreApplication::processEvents();

        QVERIFY2(
            !mWindow->ActiveSession()->Filters().ById().contains(filterId.toStdString()),
            "Remove must drop the filter from mFilters"
        );
    }

    // With zero rows, Add-filter and per-filter Edit must be
    // disabled (`AddFilter` short-circuits with a status-bar hint,
    // so enabled entries would advertise a no-op). Remove stays
    // enabled -- dropping a filter doesn't need rows. The save /
    // reset / load detour is the only seam that yields a
    // columns-without-rows state outside a fresh stream open.
    void TestHeaderContextMenuDisablesFilterActionsWhenModelEmpty()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();

        // Round-trip the configuration so the model keeps its
        // streamed columns but loses all rows. Same shape as
        // `TestColumnVisibilityRoundTripsThroughSaveLoad`.
        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString savedPath = tempDir.filePath(QStringLiteral("rowless.json"));
        SaveLayoutForTest(*model, savedPath.toStdString());
        model->Reset();
        LoadLayoutForTest(*model, savedPath.toStdString());
        mWindow->ActiveView()->Columns().ApplyVisibility();
        QCoreApplication::processEvents();

        QCOMPARE(model->rowCount(), 0);
        const int reloadedLevelCol = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(reloadedLevelCol >= 0, "level column must survive the config round-trip");

        // Inject a filter post-reload so the Edit/Remove submenus
        // are populated. `FilterEnumSubmitted` does not need rows.
        const QString filterId = QStringLiteral("empty-model-filter");
        SetFilter(mWindow->ActiveSession(), filterId, reloadedLevelCol, Values({QStringLiteral("info")}));
        QCoreApplication::processEvents();

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(reloadedLevelCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard menuDeleter([&built] { built->deleteLater(); });

        const QAction *addFilterAction = nullptr;
        for (const QAction *act : built->actions())
        {
            if (act->text().startsWith(QStringLiteral("Add Filter on")))
            {
                addFilterAction = act;
                break;
            }
        }
        QVERIFY2(addFilterAction != nullptr, "menu must contain an Add-filter action");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        QVERIFY2(!addFilterAction->isEnabled(), "Add filter must be disabled when the model has no rows");

        const QMenu *subMenu = built->findChild<QMenu *>(filterId);
        QVERIFY2(subMenu != nullptr, "filter sub-menu must be exposed");
        const QString editLabel = MainWindow::tr("Edit\u2026");
        const QString removeLabel = MainWindow::tr("Remove");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): false positive; prior `QVERIFY2` aborts on null.
        for (const QAction *act : subMenu->actions())
        {
            if (act->text() == editLabel)
            {
                QVERIFY2(!act->isEnabled(), "Edit must be disabled when the model has no rows");
            }
            else if (act->text() == removeLabel)
            {
                QVERIFY2(act->isEnabled(), "Remove must stay enabled even when the model has no rows");
            }
        }
    }

    // Regression: loading a configuration must reset the active
    // sort. Saved column layouts can reorder or remove columns, so
    // a stale `mSortColumn` index from before the load now points
    // at a different column identity (or none at all). Without the
    // explicit `sortByColumn(-1, ...)` inside the load helpers, the
    // proxy would silently sort by whatever column happens to land
    // at the old index, and the header's sort indicator would still
    // be advertising the wrong column.
    void TestLoadConfigurationResetsActiveSort()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();

        // Engage a sort on `level` via the view, then save the
        // configuration and reload it. Sort state lives on the
        // header (indicator) and on the proxy (`mSortColumn`); both
        // must clear after the reload.
        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(tableView != nullptr);
        const QHeaderView *header = tableView->horizontalHeader();
        QVERIFY(header != nullptr);
        tableView->sortByColumn(levelCol, Qt::AscendingOrder);
        QCoreApplication::processEvents();
        QVERIFY2(header->isSortIndicatorShown(), "precondition: sort indicator must be shown after sortByColumn");
        QCOMPARE(header->sortIndicatorSection(), levelCol);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString savedPath = tempDir.filePath(QStringLiteral("with-sort.json"));
        SaveLayoutForTest(*model, savedPath.toStdString());

        // The single-file open path; `DoLoadConfiguration` does the
        // same reset, so both entry points share the contract.
        mWindow->ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(savedPath)), savedPath
        );
        QCoreApplication::processEvents();

        QVERIFY2(
            !header->isSortIndicatorShown() || header->sortIndicatorSection() == -1,
            "sort indicator must clear after configuration load"
        );
    }

    // Regression: `RebuildFiltersFromConfiguration` opens with
    // `ResetSimpleFilterState`, which disables
    // `actionClearAllFilters`, and only `AddLogFilter` re-enables it.
    // Loading a session whose saved expression is Advanced-only adds
    // no simple leaves, so the action stayed disabled while rows were
    // actively being filtered -- and the status-bar clear button
    // triggers that same action, so it sat visible but inert. There
    // was no route back to an unfiltered view short of a restart.
    void TestAdvancedOnlyLoadEnablesClearAllFilters()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;

        auto *clearAction = mWindow->findChild<QAction *>(QStringLiteral("actionClearAllFilters"));
        QVERIFY2(clearAction != nullptr, "MainWindow must own actionClearAllFilters");

        // `msg:m1 OR msg:m2` -- an `Or` root, so the load path finds
        // no top-level Leaf to extract into `mFilters`.
        std::vector<loglib::FilterExpression> orChildren;
        orChildren.push_back(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"},
                }
            )
        );
        orChildren.push_back(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m2"},
                }
            )
        );
        mWindow->ActiveSession()->Filters().SetExpression(loglib::MakeOr(std::move(orChildren)));

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString savedPath = savedDir.filePath(QStringLiteral("advanced-only.json"));
        mWindow->ActiveSession()->SaveToFile(savedPath, loglib::SaveScope::Full);

        // Remove the filter, so that only the load can bring it back.
        mWindow->ActiveSession()->Filters().Clear();
        QCoreApplication::processEvents();
        QVERIFY2(!clearAction->isEnabled(), "precondition: action starts disabled with no simple filters");

        mWindow->UseConfiguration(savedPath);
        QCoreApplication::processEvents();

        QVERIFY2(
            mWindow->ActiveSession()->Filters().ById().empty(), "an Advanced-only expression must not populate mFilters"
        );
        QVERIFY2(
            !loglib::AcceptsEverything(mWindow->ActiveSession()->View().expression),
            "precondition: the loaded Advanced tree must still be filtering rows"
        );
        QVERIFY2(clearAction->isEnabled(), "Clear All Filters must be enabled after loading an Advanced-only session");
        // The status-bar twin isn't asserted here: a configuration
        // load resets the model, and with no rows to count the whole
        // "N of M rows" status group (button included) is correctly
        // hidden. `TestStatusBarClearButtonVisibleForAdvancedOnlyExpression`
        // covers the button against a populated session.

        // And the affordance must actually work, not just look live.
        clearAction->trigger();
        QCoreApplication::processEvents();
        QVERIFY2(
            loglib::AcceptsEverything(mWindow->ActiveSession()->View().expression),
            "triggering the re-enabled action must clear the loaded Advanced tree"
        );
    }

    // Regression: a follow-up simple-mode edit after the user commits
    // an Advanced `Or` / `Not` tree must not clobber that tree. The
    // trigger is `SyncSessionView`, which runs on
    // every `AddLogFilter` / `ClearFilter`; before the fix it read
    // the existing root, saw non-`And`, and dropped the whole subtree.
    void TestSimpleFilterEditPreservesAdvancedRoot()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;

        // Install a `NOT msg:m1` Advanced tree exactly as
        // `OpenAdvancedFilter` would after user commit.
        const loglib::FilterExpression advancedTree = loglib::MakeNot(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"},
                }
            )
        );
        mWindow->ActiveSession()->Filters().SetExpression(advancedTree);

        // A filter from the filter editor must keep the advanced tree.
        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("simple-after-advanced"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m2"}
        );
        QCoreApplication::processEvents();

        const auto &current = mWindow->ActiveSession()->View().expression;
        const auto *asAnd = std::get_if<loglib::FilterExpression::And>(&current.node);
        QVERIFY2(asAnd != nullptr, "root must be And after simple-mode edit");
        bool sawAdvancedNot = false;
        bool sawSimpleLeaf = false;
        for (const auto &child : asAnd->children)
        {
            if (const auto *notNode = std::get_if<loglib::FilterExpression::Not>(&child.node); notNode != nullptr)
            {
                QVERIFY(notNode->child != nullptr);
                QVERIFY(*notNode->child == *std::get<loglib::FilterExpression::Not>(advancedTree.node).child);
                sawAdvancedNot = true;
            }
            else if (const auto *leaf = std::get_if<loglib::FilterExpression::Leaf>(&child.node); leaf != nullptr)
            {
                sawSimpleLeaf = true;
                QVERIFY(std::holds_alternative<loglib::TextCondition>(leaf->condition.test));
                QCOMPARE(std::get<loglib::TextCondition>(leaf->condition.test).pattern, std::string("m2"));
            }
        }
        QVERIFY2(sawAdvancedNot, "Advanced NOT subtree must be preserved through the mirror");
        QVERIFY2(sawSimpleLeaf, "Newly submitted simple leaf must be present alongside it");
    }

    // Regression: `Exactly ""` is a valid string predicate that matches
    // genuinely empty values. Once extracted into the simple-mode surface,
    // its title must remain distinguishable from a missing payload.
    void TestAdvancedExactEmptyStringHasAccurateFilterTitle()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;

        loglib::FilterCondition exactEmpty;
        exactEmpty.test = loglib::TextCondition{.match = loglib::TextMatch::Exactly, .pattern = ""};
        exactEmpty.columnKeys = msgKeys;
        mWindow->ActiveSession()->Filters().SetExpression(loglib::MakeLeaf(std::move(exactEmpty)));
        QCoreApplication::processEvents();

        QCOMPARE(static_cast<int>(mWindow->ActiveSession()->Filters().ById().size()), 1);
        const auto *filtersMenu = mWindow->findChild<QMenu *>(QStringLiteral("menuFilters"));
        QVERIFY2(filtersMenu != nullptr, "MainWindow must expose its Filters menu");
        bool foundExactEmptyTitle = false;
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior `QVERIFY2` aborts on null.
        for (const QAction *action : filtersMenu->actions())
        {
            if (action->menu() != nullptr && action->text() == QStringLiteral("\"\""))
            {
                foundExactEmptyTitle = true;
                break;
            }
        }
        QVERIFY2(foundExactEmptyTitle, "exact-empty filter menu entry must render as two quotes");

        const QString tooltip = model->headerData(msgCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(
            tooltip.contains(QStringLiteral("&quot;&quot;")),
            "column tooltip must contain the HTML-escaped exact-empty title"
        );
        QVERIFY2(
            !tooltip.contains(QStringLiteral("(unset)")), "exact-empty filter must not look like a missing payload"
        );
    }

    // Companion to the button-visibility fix: removing the last
    // simple-mode leaf via `ClearFilter` used to count Filters-menu
    // entries and disable `actionClearAllFilters` when the count hit
    // zero, ignoring any Advanced-mode subtree still installed on
    // `LogConfiguration::expression`. That left the action disabled
    // (and, via the shared trigger, the status-bar button wired to a
    // no-op) even though rows stayed filtered by the Advanced Or/Not
    // remainder. The fix gates on `AcceptsEverything(expression)` post-Mirror.
    void TestClearFilterKeepsActionEnabledWithAdvancedRemainder()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;

        auto *clearAction = mWindow->findChild<QAction *>(QStringLiteral("actionClearAllFilters"));
        QVERIFY2(clearAction != nullptr, "MainWindow must own actionClearAllFilters");
        auto *button = mWindow->findChild<QPushButton *>(QStringLiteral("clearFiltersStatusButton"));
        QVERIFY2(button != nullptr, "MainWindow must own the clear-filters status button");

        // Commit a mixed tree: one simple leaf + one Or subtree.
        // After `ApplyAdvancedFilterResult` this is one entry in
        // `mFilters` (the Leaf) plus one Or child on the wire
        // expression -- the same shape a user would produce by
        // typing `msg:m1 AND (msg:m2 OR msg:m3)` in the editor.
        std::vector<loglib::FilterExpression> orChildren;
        orChildren.push_back(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m2"},
                }
            )
        );
        orChildren.push_back(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m3"},
                }
            )
        );
        std::vector<loglib::FilterExpression> andChildren;
        andChildren.push_back(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"},
                }
            )
        );
        andChildren.push_back(loglib::MakeOr(std::move(orChildren)));
        mWindow->ActiveSession()->Filters().SetExpression(loglib::MakeAnd(std::move(andChildren)));
        QCoreApplication::processEvents();

        QCOMPARE(static_cast<int>(mWindow->ActiveSession()->Filters().ById().size()), 1);
        QVERIFY2(clearAction->isEnabled(), "precondition: action must be enabled with a mixed Advanced tree");
        QVERIFY2(!button->isHidden(), "precondition: button must be visible with a mixed Advanced tree");

        // Remove the sole simple leaf. `mFilters` empties, but
        // the Or child stays on the expression -- the action / button
        // must not react as if all filters are gone.
        const QString simpleLeafId = QString::fromStdString(mWindow->ActiveSession()->Filters().ById().begin()->first);
        mWindow->ActiveSession()->Filters().Remove(simpleLeafId.toStdString());
        QCoreApplication::processEvents();

        QVERIFY2(mWindow->ActiveSession()->Filters().ById().empty(), "simple leaf must be gone after ClearFilter");
        QVERIFY2(
            !loglib::AcceptsEverything(mWindow->ActiveSession()->View().expression),
            "the Advanced Or subtree must survive ClearFilter of the sibling simple leaf"
        );
        QVERIFY2(
            clearAction->isEnabled(),
            "actionClearAllFilters must stay enabled while the Advanced Or subtree is still filtering rows"
        );
        QVERIFY2(
            !button->isHidden(),
            "clear-filters status button must stay visible while the Advanced Or subtree is still filtering rows"
        );
    }

    // Regression: `Clear All Filters` is the user's explicit signal
    // that they want every row visible. Before the fix,
    // `ClearAllFilters` cleared `mFilters` and then called
    // `SyncSessionView`, which preserves any
    // pre-existing Advanced-mode Or/Not root -- so an Advanced tree
    // committed via the editor stayed active with no UI cue (menu
    // showed "(no filters)", funnel decorations were gone, yet rows
    // were still being filtered out). The fix resets the whole
    // expression before mirroring; the Advanced editor must be
    // reopened to reintroduce a boolean tree.
    void TestClearAllFiltersDropsAdvancedTree()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        const std::vector<std::string> msgKeys = model->Layout().Columns()[static_cast<size_t>(msgCol)].keys;

        // Install a `NOT msg:m1` Advanced tree exactly as
        // `OpenAdvancedFilter` would after user commit.
        const loglib::FilterExpression advancedTree = loglib::MakeNot(
            loglib::MakeLeaf(
                loglib::FilterCondition{
                    .columnKeys = msgKeys,
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"},
                }
            )
        );
        mWindow->ActiveSession()->Filters().SetExpression(advancedTree);
        QCoreApplication::processEvents();
        QVERIFY2(
            !loglib::AcceptsEverything(mWindow->ActiveSession()->View().expression),
            "precondition: Advanced tree must be live before ClearAllFilters"
        );

        mWindow->ActiveSession()->Filters().Clear();
        QCoreApplication::processEvents();

        QVERIFY2(
            loglib::AcceptsEverything(mWindow->ActiveSession()->View().expression),
            "ClearAllFilters must reset the expression to match-all even when the "
            "root is an Advanced Or/Not/And-with-non-Leaf subtree"
        );
        QVERIFY2(mWindow->ActiveSession()->Filters().ById().empty(), "simple-mode leaves must be drained too");
    }

    // With no active filter, the header has no decoration and no
    // "Filters:" tooltip section. Baseline for the tests below.
    void TestHeaderFilterIndicatorAbsentWithoutFilters()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        QVERIFY2(mWindow->ActiveSession()->Filters().ById().empty(), "no filters submitted; baseline state");
        // Fixture precondition: `msg` is type-clean (every cell is
        // a string), so no warning glyph competes for the slot.
        const auto msgHealth = model->ColumnHealth(msgCol);
        const size_t mismatched = (msgHealth.has_value() && msgHealth->presentSlots > msgHealth->matchingSlots)
                                      ? msgHealth->presentSlots - msgHealth->matchingSlots
                                      : 0;
        QVERIFY2(mismatched == 0, "fixture precondition: msg column must be type-clean (no warning decoration)");

        const QVariant decoration = model->headerData(msgCol, Qt::Horizontal, Qt::DecorationRole);
        // A null `QVariant` and an empty `QIcon` both mean "no
        // decoration"; accept either.
        if (decoration.canConvert<QIcon>())
        {
            QVERIFY2(decoration.value<QIcon>().isNull(), "decoration must be empty when no filter is active");
        }

        const QVariant tooltip = model->headerData(msgCol, Qt::Horizontal, Qt::ToolTipRole);
        QVERIFY(tooltip.canConvert<QString>());
        QVERIFY2(
            !tooltip.toString().contains(QStringLiteral("Filters:")),
            "tooltip must not advertise a Filters section when no filter is active"
        );
    }

    // Submitting a String filter installs the funnel decoration
    // and adds a "Filters:" bullet listing the filter title.
    void TestHeaderFilterIndicatorAppearsOnAddFilter()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        const QString filterId = QStringLiteral("hf-single");
        const QString needle = QStringLiteral("m42");
        SetFilter(
            mWindow->ActiveSession(),
            filterId,
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = needle.toStdString()}
        );
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));

        const QVariant decoration = model->headerData(msgCol, Qt::Horizontal, Qt::DecorationRole);
        QVERIFY(decoration.canConvert<QIcon>());
        QVERIFY2(
            !decoration.value<QIcon>().isNull(), "filtered column header must surface a (themed funnel) decoration"
        );

        const QString tooltip = model->headerData(msgCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(tooltip.contains(QStringLiteral("Filters:")), "tooltip must include a Filters section");
        QVERIFY2(tooltip.contains(needle), "tooltip must list the submitted filter title");
    }

    // Two filters on the same column render as bullets in
    // alphabetical order regardless of insertion order. Pins the
    // sort in `MainWindow::SyncColumnFilterIndicators` against
    // `mFilters`'s unordered iteration.
    void TestHeaderFilterTooltipListsMultipleFiltersSortedAlphabetically()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Insert deliberately reverse-sorted to prove the sort runs.
        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("hf-zebra"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "zebra"}
        );
        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("hf-apple"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "apple"}
        );
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(2));

        const QString tooltip = model->headerData(msgCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        const qsizetype applePos = tooltip.indexOf(QStringLiteral("apple"));
        const qsizetype zebraPos = tooltip.indexOf(QStringLiteral("zebra"));
        QVERIFY2(applePos >= 0 && zebraPos >= 0, "tooltip must mention both filter titles");
        QVERIFY2(applePos < zebraPos, "tooltip must list filter titles in alphabetical order");
    }

    // `ClearAllFilters` returns the header to the no-filter
    // baseline: no decoration, no "Filters:" section. Catches the
    // missing trailing `SyncColumnFilterIndicators()` regression.
    void TestHeaderFilterIndicatorClearsOnClearAll()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "level column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("hf-temporary"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"}
        );
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        QVERIFY2(HeaderShowsFilter(*model, msgCol), "precondition: filter recorded on msg column");

        mWindow->ActiveSession()->Filters().Clear();
        QCoreApplication::processEvents();

        QVERIFY2(mWindow->ActiveSession()->Filters().ById().empty(), "ClearAllFilters must drain mFilters");
        QVERIFY2(!HeaderShowsFilter(*model, msgCol), "ClearAllFilters must remove the filter from the header");

        const QVariant decoration = model->headerData(msgCol, Qt::Horizontal, Qt::DecorationRole);
        if (decoration.canConvert<QIcon>())
        {
            QVERIFY2(decoration.value<QIcon>().isNull(), "decoration must be empty after ClearAllFilters");
        }
        const QString tooltip = model->headerData(msgCol, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(
            !tooltip.contains(QStringLiteral("Filters:")),
            "tooltip must not advertise a Filters section after ClearAllFilters"
        );
    }

    // A palette flip must re-tint the funnel decoration. Pins
    // that the header notices the new color, because it keeps
    // the icon that it drew last.
    void TestHeaderFilterFunnelRetintsAfterPaletteChange()
    {
        const int levelCol = StreamFixtureForColumnTests();
        QVERIFY2(levelCol >= 0, "category column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        SetFilter(
            mWindow->ActiveSession(),
            QStringLiteral("hf-palette"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m2"}
        );
        QCoreApplication::processEvents();

        auto opaquePixelCount = [](const QIcon &icon, QRgb expected) -> int {
            const QSize size{16, 16};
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

        // `QApplication::setPalette` is process-global; the
        // per-test fixture only resets `mWindow`, so we save and
        // restore the app palette ourselves.
        const QPalette savedAppPalette = QApplication::palette();
        const QPalette savedWindowPalette = mWindow->palette();
        const auto paletteGuard = qScopeGuard([&] {
            QApplication::setPalette(savedAppPalette);
            mWindow->setPalette(savedWindowPalette);
            QCoreApplication::processEvents();
        });

        // The funnel tints from `QApplication::palette()`, so we
        // must flip the app palette (not just the window's) for
        // the re-render to pick up the new colour.
        QPalette redPalette = QApplication::palette();
        redPalette.setColor(QPalette::Active, QPalette::WindowText, QColor(255, 0, 0));
        redPalette.setColor(QPalette::Inactive, QPalette::WindowText, QColor(255, 0, 0));
        QApplication::setPalette(redPalette);
        mWindow->setPalette(redPalette);
        QCoreApplication::processEvents();

        const QVariant redVariant = model->headerData(msgCol, Qt::Horizontal, Qt::DecorationRole);
        QVERIFY(redVariant.canConvert<QIcon>());
        const auto redIcon = redVariant.value<QIcon>();
        QVERIFY2(!redIcon.isNull(), "funnel decoration must be present under the red palette");
        const int redPixels = opaquePixelCount(redIcon, qRgb(255, 0, 0));
        QVERIFY2(redPixels > 0, "funnel must paint in the red WindowText colour after the first palette flip");

        // Flip to blue. The header must not show the red icon again.
        QPalette bluePalette = QApplication::palette();
        bluePalette.setColor(QPalette::Active, QPalette::WindowText, QColor(0, 0, 255));
        bluePalette.setColor(QPalette::Inactive, QPalette::WindowText, QColor(0, 0, 255));
        QApplication::setPalette(bluePalette);
        mWindow->setPalette(bluePalette);
        QCoreApplication::processEvents();

        const QVariant blueVariant = model->headerData(msgCol, Qt::Horizontal, Qt::DecorationRole);
        QVERIFY(blueVariant.canConvert<QIcon>());
        const auto blueIcon = blueVariant.value<QIcon>();
        QVERIFY2(!blueIcon.isNull(), "funnel decoration must be present under the blue palette");
        const int bluePixels = opaquePixelCount(blueIcon, qRgb(0, 0, 255));
        QVERIFY2(bluePixels > 0, "funnel must repaint in the blue WindowText colour after a palette flip");
    }

    // The Sort menu has a submenu for each direction that lists the
    // visible columns by name, and Clear Sort at the end. There is one
    // sort at a time, so at most one entry is checked.
    void TestSortMenuShapeAndCheckmarks()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY(categoryCol >= 0);
        auto *const menu = mWindow->findChild<QMenu *>(QStringLiteral("menuSort"));
        mWindow->findChild<LogTableView *>()->sortByColumn(categoryCol, Qt::AscendingOrder);
        QCoreApplication::processEvents();

        emit menu->aboutToShow();
        const QList<QAction *> entries = menu->actions();
        QCOMPARE(entries.size(), 4);
        QCOMPARE(entries[0]->menu()->objectName(), QStringLiteral("sortAscendingMenu"));
        QCOMPARE(entries[1]->menu()->objectName(), QStringLiteral("sortDescendingMenu"));
        QVERIFY(entries[2]->isSeparator());
        QCOMPARE(entries[3]->objectName(), QStringLiteral("actionClearSort"));
        QVERIFY(entries[3]->isEnabled());

        QStringList checked;
        for (const QAction *const submenu : {entries[0], entries[1]})
        {
            for (const QAction *const entry : submenu->menu()->actions())
            {
                QVERIFY(entry->isCheckable());
                if (entry->isChecked())
                {
                    checked.append(submenu->menu()->objectName() + entry->text());
                }
            }
        }
        QCOMPARE(checked, QStringList{QStringLiteral("sortAscendingMenucategory")});
    }

    // Header right-click on a sorted column must mark the
    // matching Sort asc/desc entry as checked, and the shared
    // `actionClearSort` must reflect its global enabled state.
    void TestHeaderContextMenuSortEntries()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "fixture must expose `category` column");

        // Without a sort, the shared `actionClearSort` is
        // disabled and neither direction is checked. Identify
        // the Clear entry by `objectName` so a future label
        // tweak doesn't need a test edit.
        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(categoryCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        // `QScopeGuard` covers any QVERIFY2-driven early
        // return; reset before building a second menu.
        const QScopeGuard freeMenu1([&built] { built->deleteLater(); });

        const auto findSortBlock = [](QMenu *menu) -> std::tuple<QAction *, QAction *, QAction *> {
            QAction *clearSort = nullptr;
            QAction *asc = nullptr;
            QAction *desc = nullptr;
            for (QAction *act : menu->actions())
            {
                if (act == nullptr || act->isSeparator())
                {
                    continue;
                }
                if (act->objectName() == QStringLiteral("actionClearSort"))
                {
                    clearSort = act;
                }
                else if (act->text().startsWith(QStringLiteral("Sort Ascending")))
                {
                    asc = act;
                }
                else if (act->text().startsWith(QStringLiteral("Sort Descending")))
                {
                    desc = act;
                }
            }
            return {clearSort, asc, desc};
        };

        auto [clearSortNoSort, ascNoSort, descNoSort] = findSortBlock(built);
        QVERIFY2(
            clearSortNoSort != nullptr && ascNoSort != nullptr && descNoSort != nullptr,
            "header menu must always include the Sort block"
        );
        QVERIFY2(!clearSortNoSort->isEnabled(), "shared actionClearSort must be disabled when no sort is active");
        QVERIFY2(!ascNoSort->isChecked() && !descNoSort->isChecked(), "neither direction is checked without a sort");

        // With a desc sort on `category`, the matching entry is
        // checked and the shared `actionClearSort` is enabled.
        mWindow->findChild<LogTableView *>()->sortByColumn(categoryCol, Qt::DescendingOrder);
        QCoreApplication::processEvents();
        QMenu *const built2 = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(categoryCol);
        QVERIFY2(built2 != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard freeMenu2([&built2] { built2->deleteLater(); });

        auto [clearSortActive, ascActive, descActive] = findSortBlock(built2);
        QVERIFY2(
            clearSortActive != nullptr && ascActive != nullptr && descActive != nullptr,
            "header menu must always include the Sort block"
        );
        QVERIFY2(clearSortActive->isEnabled(), "shared actionClearSort must be enabled when a sort is active");
        QVERIFY2(!ascActive->isChecked(), "non-active asc entry must be unchecked under a desc sort");
        QVERIFY2(descActive->isChecked(), "active desc entry must be checked");

        // The same `actionClearSort` instance is reused across
        // every Sort surface; verify pointer identity so an
        // accidental clone would trip the test.
        auto *globalClearSort = mWindow->findChild<QAction *>(QStringLiteral("actionClearSort"));
        QCOMPARE(clearSortActive, globalClearSort);

        // Triggering the entry drops the proxy's sort.
        clearSortActive->trigger();
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->FilterProxy()->SortColumn(), -1);
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Columns whose data doesn't match their configured type
    // sort via the wrong comparator, so the Sort menu must
    // disable both Asc and Desc on them and surface a tooltip
    // pointing at Configuration Diagnostics. Type-clean
    // columns stay enabled (control).
    void TestSortMenuDisablesAscDescOnTypeMismatch()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "fixture must expose `category` column");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "fixture must expose `msg` column");

        // Pin `msg` (string-only) to `Integer` to force a
        // type mismatch and re-snapshot health. Same pattern as
        // `TestColumnHealthFlagsMismatchedType`.
        model->Table().SetColumnType(static_cast<size_t>(msgCol), loglib::ColumnType::Integer, false);
        model->RefreshColumnHealth();
        QCoreApplication::processEvents();

        const auto msgHealth = model->ColumnHealth(msgCol);
        QVERIFY2(msgHealth.has_value(), "ColumnHealth must yield a snapshot after Refresh");
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): asserted above.
        QVERIFY2(
            msgHealth->presentSlots > msgHealth->matchingSlots,
            "fixture precondition: msg column must report a type mismatch after the Integer pin"
        );

        const auto findRow = [](const QMenu *menu, const QString &column, const QString &submenu) -> QAction * {
            for (QAction *act : menu->findChild<QMenu *>(submenu)->actions())
            {
                if (act->text() == column)
                {
                    return act;
                }
            }
            return nullptr;
        };
        const QString ascending = QStringLiteral("sortAscendingMenu");
        const QString descending = QStringLiteral("sortDescendingMenu");

        auto *splitMenu = mWindow->findChild<QMenu *>(QStringLiteral("sortBySplitMenu"));
        QVERIFY2(splitMenu != nullptr, "sort split menu must exist");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        emit splitMenu->aboutToShow();

        const QAction *msgAsc = findRow(splitMenu, QStringLiteral("msg"), ascending);
        const QAction *msgDesc = findRow(splitMenu, QStringLiteral("msg"), descending);
        QVERIFY2(msgAsc != nullptr && msgDesc != nullptr, "sort dropdown must carry msg asc/desc rows");
        QVERIFY2(!msgAsc->isEnabled(), "asc row must be disabled on a type-mismatched column");
        QVERIFY2(!msgDesc->isEnabled(), "desc row must be disabled on a type-mismatched column");
        QVERIFY2(
            msgAsc->toolTip().contains(QStringLiteral("does not match")),
            "disabled asc row must explain the type-mismatch cause via tooltip"
        );
        QVERIFY2(
            msgDesc->toolTip().contains(QStringLiteral("does not match")),
            "disabled desc row must explain the type-mismatch cause via tooltip"
        );
        QVERIFY2(
            splitMenu->findChild<QMenu *>(ascending)->toolTipsVisible(),
            "sort dropdown must opt into per-action tooltips"
        );

        const QAction *categoryAsc = findRow(splitMenu, QStringLiteral("category"), ascending);
        const QAction *categoryDesc = findRow(splitMenu, QStringLiteral("category"), descending);
        QVERIFY2(
            categoryAsc != nullptr && categoryDesc != nullptr,
            "sort dropdown must carry category asc/desc rows (control)"
        );
        QVERIFY2(categoryAsc->isEnabled(), "asc must remain enabled on a type-clean column");
        QVERIFY2(categoryDesc->isEnabled(), "desc must remain enabled on a type-clean column");

        // Top-level Sort menu carries the same gate (shared
        // core, but pin both surfaces in case of a future
        // split).
        auto *sortMenu = mWindow->findChild<QMenu *>(QStringLiteral("menuSort"));
        QVERIFY2(sortMenu != nullptr, "Sort menu must exist");
        emit sortMenu->aboutToShow();
        const QAction *sortMsgAsc = findRow(sortMenu, QStringLiteral("msg"), ascending);
        const QAction *sortMsgDesc = findRow(sortMenu, QStringLiteral("msg"), descending);
        QVERIFY2(
            sortMsgAsc != nullptr && sortMsgDesc != nullptr, "top-level Sort menu must also carry the msg asc/desc rows"
        );
        QVERIFY2(!sortMsgAsc->isEnabled(), "top-level Sort menu asc must be disabled on mismatch");
        QVERIFY2(!sortMsgDesc->isEnabled(), "top-level Sort menu desc must be disabled on mismatch");
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Header right-click must apply the same type-mismatch
    // gate as the Sort menu. The right-click path doesn't
    // share `AppendSortByEntries`, so pin it independently.
    void TestHeaderContextMenuDisablesSortOnTypeMismatch()
    {
        const int categoryCol = StreamFixtureForColumnTests();
        QVERIFY2(categoryCol >= 0, "fixture must expose `category` column");
        auto *model = mWindow->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "fixture must expose `msg` column");

        model->Table().SetColumnType(static_cast<size_t>(msgCol), loglib::ColumnType::Integer, false);
        model->RefreshColumnHealth();
        QCoreApplication::processEvents();

        QMenu *const built = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(msgCol);
        QVERIFY2(built != nullptr, "CreateHeaderMenu must return a menu");
        // NOLINTBEGIN(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        const QScopeGuard freeMenu([&built] { built->deleteLater(); });

        const QAction *asc = nullptr;
        const QAction *desc = nullptr;
        for (const QAction *act : built->actions())
        {
            if (act == nullptr || act->isSeparator())
            {
                continue;
            }
            if (act->text().startsWith(QStringLiteral("Sort Ascending")))
            {
                asc = act;
            }
            else if (act->text().startsWith(QStringLiteral("Sort Descending")))
            {
                desc = act;
            }
        }
        QVERIFY2(asc != nullptr && desc != nullptr, "header menu must include Sort asc/desc entries");
        QVERIFY2(!asc->isEnabled(), "header right-click Sort Ascending must be disabled on a type-mismatched column");
        QVERIFY2(!desc->isEnabled(), "header right-click Sort Descending must be disabled on a type-mismatched column");
        QVERIFY2(
            asc->toolTip().contains(QStringLiteral("does not match")),
            "disabled header Sort Ascending must explain the type-mismatch cause via tooltip"
        );
        QVERIFY2(
            desc->toolTip().contains(QStringLiteral("does not match")),
            "disabled header Sort Descending must explain the type-mismatch cause via tooltip"
        );
        QVERIFY2(built->toolTipsVisible(), "header menu must opt into per-action tooltips");

        // Control: a type-clean column keeps Asc / Desc enabled
        // on the same right-click path.
        QMenu *const controlBuilt = mWindow->findChild<ColumnMenus *>()->CreateHeaderMenu(categoryCol);
        QVERIFY2(controlBuilt != nullptr, "CreateHeaderMenu must return a menu");
        const QScopeGuard freeControl([&controlBuilt] { controlBuilt->deleteLater(); });

        const QAction *controlAsc = nullptr;
        const QAction *controlDesc = nullptr;
        for (const QAction *act : controlBuilt->actions())
        {
            if (act == nullptr || act->isSeparator())
            {
                continue;
            }
            if (act->text().startsWith(QStringLiteral("Sort Ascending")))
            {
                controlAsc = act;
            }
            else if (act->text().startsWith(QStringLiteral("Sort Descending")))
            {
                controlDesc = act;
            }
        }
        QVERIFY2(
            controlAsc != nullptr && controlDesc != nullptr,
            "header menu on a type-clean column must include Sort asc/desc entries"
        );
        QVERIFY2(controlAsc->isEnabled(), "Sort Ascending must stay enabled on a type-clean column");
        QVERIFY2(controlDesc->isEnabled(), "Sort Descending must stay enabled on a type-clean column");
        // NOLINTEND(clang-analyzer-core.CallAndMessage)
    }

    // Moving a filtered column re-aligns the funnel with the new
    // section index. Pins the `SyncColumnFilterIndicators` call
    // reached via `OnSourceColumnsMoved -> ApplyColumnVisibility`.
    void TestHeaderFilterIndicatorFollowsColumnMove()
    {
        const int levelColBefore = StreamFixtureForColumnTests();
        QVERIFY2(levelColBefore >= 0, "category column must exist after streaming");
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY2(model->columnCount() >= 2, "fixture must have at least two columns for a move");

        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");

        // Filter on `msg`; the funnel must follow the column to
        // its new section index after the move below.
        const QString filterId = QStringLiteral("hf-move");
        SetFilter(
            mWindow->ActiveSession(),
            filterId,
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "m1"}
        );
        QCoreApplication::processEvents();
        QVERIFY2(HeaderShowsFilter(*model, msgCol), "precondition: filter installed on msg column");

        // Move `msg` past `category` (or vice versa). The filter
        // follows the column by its keys.
        const int src = msgCol;
        const int dest = (msgCol == 0) ? model->columnCount() - 1 : 0;
        QVERIFY2(model->MoveColumn(src, dest), "MoveColumn must succeed");
        QCoreApplication::processEvents();

        const int msgColAfter = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgColAfter >= 0, "msg column must still exist after move");
        QVERIFY2(msgColAfter != src, "fixture sanity: msg must have actually moved sections");

        QVERIFY2(
            HeaderShowsFilter(*model, msgColAfter), "funnel cache must follow the moved column to its new section index"
        );
        QVERIFY2(!HeaderShowsFilter(*model, src), "funnel must not be left stranded at the pre-move section");

        const QVariant decoration = model->headerData(msgColAfter, Qt::Horizontal, Qt::DecorationRole);
        QVERIFY(decoration.canConvert<QIcon>());
        QVERIFY2(!decoration.value<QIcon>().isNull(), "funnel decoration must render at the post-move section index");
    }
};

QTEST_MAIN(ColumnMenusWindowTest)
#include "column_menus_window_test.moc"
