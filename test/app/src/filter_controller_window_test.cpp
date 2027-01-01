#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/highlight_rules_controller.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/highlight_rules_editor.hpp"
#include "dialogs/network_stream_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/histogram_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "filter_conditions.hpp"
#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_description.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "session_tabs_helpers.hpp"
#include "settings/app_settings.hpp"
#include "settings/shortcut_catalog.hpp"
#include "tabs/session_archive.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "theme/color_math.hpp"
#include "theme/theme_control.hpp"
#include "views/column_view.hpp"
#include "views/find_bar.hpp"
#include "views/goto_navigator.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/overview_rail_widget.hpp"
#include "views/progress_strip.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QDropEvent>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QObject>
#include <QPalette>
#include <QPointF>
#include <QPointer>
#include <QProxyStyle>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyleOptionViewItem>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <QTimer>
#include <QToolBar>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

namespace
{

[[nodiscard]] std::vector<bool> ColumnVisibility(const LogSession &session)
{
    std::vector<bool> visible;
    const LogModel *model = session.Model();
    if (model == nullptr)
    {
        return visible;
    }
    for (const auto &column : model->Layout().Columns())
    {
        visible.push_back(column.visible);
    }
    return visible;
}

/** Measures a bold cell wider than a regular one. The fonts of the offscreen platform have one width for both. */
class BoldIsWiderStyle : public QProxyStyle
{
public:
    static constexpr int REGULAR_WIDTH = 300;
    static constexpr int BOLD_WIDTH = 400;

    [[nodiscard]] QSize sizeFromContents(
        ContentsType type, const QStyleOption *option, const QSize &size, const QWidget *widget
    ) const override
    {
        const auto *cell = qstyleoption_cast<const QStyleOptionViewItem *>(option);
        if (type == CT_ItemViewItem && cell != nullptr)
        {
            return {cell->font.bold() ? BOLD_WIDTH : REGULAR_WIDTH, cell->fontMetrics.height()};
        }
        return QProxyStyle::sizeFromContents(type, option, size, widget);
    }
};

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class FilterControllerWindowTest : public QObject
{
    Q_OBJECT

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    static void init()
    {
        ResetServices();
        TestPrompts().Clear();
    }

    static void TestHighlightEditorShowsAndChangesTheSelectedTab()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 8);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionB != nullptr);
        window.Tabs()->setCurrentIndex(0);
        sessionA->ClearFiltersDirty();
        sessionB->ClearFiltersDirty();

        window.findChild<HighlightRulesController *>()->Open();
        HighlightRulesEditor *editor = window.findChild<HighlightRulesEditor *>();
        QVERIFY(editor != nullptr);
        auto *const add = editor->findChild<QPushButton *>(QStringLiteral("highlightRuleNew"));
        add->click();
        add->click();
        QVERIFY(sessionA->HasUnsavedChanges());
        const auto rulesA = sessionA->View().highlightRules;
        QCOMPARE(rulesA.size(), std::size_t{2});

        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.findChild<HighlightRulesEditor *>(), editor);
        QVERIFY(editor->Rules().empty());
        QVERIFY(!sessionB->HasUnsavedChanges());
        add->click();
        QCOMPARE(sessionB->View().highlightRules.size(), std::size_t{1});
        QCOMPARE(sessionA->View().highlightRules, rulesA);

        window.Tabs()->setCurrentIndex(0);
        QCOMPARE(editor->Rules(), rulesA);
        QVERIFY(editor->findChild<QPushButton *>(QStringLiteral("highlightRulesUndo"))->isEnabled());
    }

    static void TestColumnsManagerAndDiagnosticsCloseOnTabSwitch()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 8);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionB != nullptr);
        window.Tabs()->setCurrentIndex(0);

        const std::vector<bool> visibilityB = ColumnVisibility(*sessionB);
        window.findChild<ColumnMenus *>()->ShowManager();
        QPointer<ColumnsManagerDialog> columnsDialog = window.findChild<ColumnsManagerDialog *>();
        QVERIFY(!columnsDialog.isNull());
        QVERIFY(columnsDialog->isVisible());

        window.findChild<ColumnMenus *>()->ShowDiagnostics();
        QPointer<ConfigurationDiagnosticsDialog> diagnosticsDialog =
            window.findChild<ConfigurationDiagnosticsDialog *>();
        QVERIFY(!diagnosticsDialog.isNull());
        QVERIFY(diagnosticsDialog->isVisible());

        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.ActiveSession(), sessionB);
        QVERIFY(!columnsDialog->isVisible());
        QVERIFY(!diagnosticsDialog->isVisible());
        QCOMPARE(ColumnVisibility(*sessionB), visibilityB);
        QTRY_VERIFY(columnsDialog.isNull());
        QTRY_VERIFY(diagnosticsDialog.isNull());
    }

    static void TestColumnsManagerQueuedChangeDoesNotApplyToNewlySelectedTab()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 8);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionB != nullptr);
        window.Tabs()->setCurrentIndex(0);

        window.findChild<ColumnMenus *>()->ShowManager();
        QPointer<ColumnsManagerDialog> dialog = window.findChild<ColumnsManagerDialog *>();
        QVERIFY(!dialog.isNull());
        const std::vector<bool> visibilityA = ColumnVisibility(*sessionA);
        const std::vector<bool> visibilityB = ColumnVisibility(*sessionB);
        QVERIFY(!visibilityA.empty());
        QVERIFY(!visibilityB.empty());

        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.ActiveSession(), sessionB);
        QVERIFY(!dialog.isNull());
        auto *table = dialog->findChild<QTableWidget *>();
        QVERIFY(table != nullptr);
        constexpr int VISIBLE_COLUMN = 4;
        QTableWidgetItem *item = table->item(0, VISIBLE_COLUMN);
        QVERIFY(item != nullptr);
        item->setCheckState(item->checkState() == Qt::Checked ? Qt::Unchecked : Qt::Checked);

        QCOMPARE(ColumnVisibility(*sessionB), visibilityB);
        QCOMPARE(ColumnVisibility(*sessionA), visibilityA);
        QTRY_VERIFY(dialog.isNull());
    }

    static void TestDialogCallbacksAreNoOpsAfterOriginTabCloses()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 8);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionB != nullptr);
        window.Tabs()->setCurrentIndex(0);

        window.findChild<ColumnMenus *>()->ShowManager();
        QPointer<ColumnsManagerDialog> columnsDialog = window.findChild<ColumnsManagerDialog *>();
        QVERIFY(!columnsDialog.isNull());
        window.findChild<ColumnMenus *>()->ShowDiagnostics();
        QPointer<ConfigurationDiagnosticsDialog> diagnosticsDialog =
            window.findChild<ConfigurationDiagnosticsDialog *>();
        QVERIFY(!diagnosticsDialog.isNull());

        const std::vector<bool> visibilityB = ColumnVisibility(*sessionB);
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.ActiveSession(), sessionB);

        if (!columnsDialog.isNull())
        {
            auto *table = columnsDialog->findChild<QTableWidget *>();
            if (table != nullptr && table->item(0, 4) != nullptr)
            {
                QTableWidgetItem *item = table->item(0, 4);
                item->setCheckState(item->checkState() == Qt::Checked ? Qt::Unchecked : Qt::Checked);
            }
        }
        if (!diagnosticsDialog.isNull())
        {
            emit diagnosticsDialog->editColumnRequested(0);
        }

        QCOMPARE(ColumnVisibility(*sessionB), visibilityB);
        QCOMPARE(window.ActiveSession(), sessionB);
    }

    /** The settings that a running parser must not see change follow the tab that is shown, not the last event. */
    static void TestConfigurationActionsFollowTheActiveTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("tail.jsonl")), 5);

        TestWindow window;
        const auto *save = window.findChild<QAction *>(QStringLiteral("actionSaveConfiguration"));
        const auto *preferences = window.findChild<QAction *>(QStringLiteral("actionPreferences"));
        QVERIFY(save != nullptr);
        QVERIFY(preferences != nullptr);
        const QHeaderView *header = window.Tabs()->ViewAt(0)->TableView()->horizontalHeader();

        window.ActiveSession()->Loader()->OpenLiveTail(path);
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(0)->Model()->rowCount(), 5, 60000);
        QVERIFY(!save->isEnabled());
        QVERIFY(!header->sectionsMovable());

        window.Tabs()->AddTab();
        QVERIFY2(save->isEnabled(), "an idle tab must not be locked by a tail in another tab");
        QVERIFY(preferences->isEnabled());
        QVERIFY2(!header->sectionsMovable(), "the header of the running tail must stay locked");

        window.Tabs()->setCurrentIndex(0);
        QVERIFY2(!save->isEnabled(), "returning to the running tail must lock the settings again");
        QVERIFY2(preferences->isEnabled(), "the preferences do not change the columns, so a tail must not lock them");

        // A tail that ends in the background unlocks its own header, and its tab once it is shown.
        window.Tabs()->setCurrentIndex(1);
        window.Tabs()->SessionAt(0)->Model()->StopAndKeepRows();
        QTRY_VERIFY_WITH_TIMEOUT(!window.Tabs()->SessionAt(0)->Source().IsActive(), 60000);
        QVERIFY(header->sectionsMovable());
        window.Tabs()->setCurrentIndex(0);
        QVERIFY(save->isEnabled());
    }

    static void TestFilterEditorChangesTheTabItWasOpenedFrom()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString first = WriteJsonlFixture(dir.filePath(QStringLiteral("first.jsonl")), 20);
        const QString second = WriteJsonlFixture(dir.filePath(QStringLiteral("second.jsonl")), 20);

        TestWindow window;
        LoadFileIntoActiveTab(window, first);
        window.findChild<FilterController *>()->AddFilter();
        const QPointer<FilterEditor> editor = window.findChild<FilterEditor *>();
        QVERIFY(!editor.isNull());

        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, second);
        QVERIFY2(!editor.isNull(), "switching the tab must not discard what was typed into the editor");
        QVERIFY(editor->windowTitle().contains(QStringLiteral("first.jsonl")));

        editor->Load(
            FilterOn(*window.Tabs()->SessionAt(0)->Model(), 0, loglib::NumberCondition{.min = 5.0, .max = 9.0})
        );
        editor->findChild<QPushButton *>(QStringLiteral("okButton"))->click();

        QCOMPARE(window.Tabs()->SessionAt(0)->Filters().ById().size(), std::size_t{1});
        QCOMPARE(window.Tabs()->SessionAt(0)->FilterProxy()->rowCount(), 5);
        QVERIFY(window.Tabs()->SessionAt(0)->HasUnsavedChanges());
        QVERIFY(window.Tabs()->SessionAt(1)->Filters().ById().empty());
        QCOMPARE(window.Tabs()->SessionAt(1)->FilterProxy()->rowCount(), 20);
        QVERIFY2(FilterMenuTitles(window).isEmpty(), "the menu lists the filters of the tab that is shown");

        window.Tabs()->setCurrentIndex(0);
        QCOMPARE(FilterMenuTitles(window).size(), 1);
    }

    static void TestFilterEditorSendsEveryKindOfFilterToItsTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("first.jsonl"));
        for (int i = 0; i < 10; ++i)
        {
            const QByteArray flag = i < 3 ? "true" : "false";
            const QByteArray kind = i < 4 ? "red" : "blue";
            QVERIFY(AppendText(
                path, "{\"n\":" + QByteArray::number(i) + ",\"flag\":" + flag + ",\"kind\":\"" + kind + "\"}\n"
            ));
        }

        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        const LogSession *session = window.ActiveSession();
        const auto column = [session](const std::string &key) {
            return static_cast<int>(loglib::FindColumnByKeys({key}, session->Model()->Layout().Columns()).value());
        };
        const QString id = QStringLiteral("filter-id");
        window.findChild<FilterController *>()->AddFilter();
        auto *editor = window.findChild<FilterEditor *>();
        QVERIFY(editor != nullptr);
        window.Tabs()->AddTab();

        emit editor->submitted(id, FilterOn(*session->Model(), column("kind"), Values({QStringLiteral("red")})));
        QCOMPARE(session->FilterProxy()->rowCount(), 4);
        emit editor->submitted(
            id,
            FilterOn(
                *session->Model(), column("flag"), loglib::BooleanCondition{.includeTrue = true, .includeFalse = false}
            )
        );
        QCOMPARE(session->FilterProxy()->rowCount(), 3);
        QVERIFY(window.ActiveSession()->Filters().ById().empty());
    }

    static void TestFilterEditorClosesWithItsTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("first.jsonl")), 20);

        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        window.findChild<FilterController *>()->AddFilter();
        const QPointer<FilterEditor> editor = window.findChild<FilterEditor *>();
        QVERIFY(!editor.isNull());
        window.Tabs()->AddTab();
        window.CloseTab(0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY2(editor.isNull(), "the editor reads the model of its tab, so it must not outlive it");

        // New Session empties the last tab, so its columns are gone as well.
        LoadFileIntoActiveTab(window, path);
        window.findChild<FilterController *>()->AddFilter();
        const QPointer<FilterEditor> second = window.findChild<FilterEditor *>();
        QVERIFY(!second.isNull());
        window.Trigger("actionNewSession");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(second.isNull());
    }

    static void TestFilterEditorFollowsItsColumn()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(path, "{\"first\":\"x\",\"second\":\"apple\"}\n{\"first\":\"apple\",\"second\":\"y\"}\n"));

        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        LogSession *session = window.ActiveSession();
        window.findChild<FilterController *>()->AddFilter();
        auto *editor = window.findChild<FilterEditor *>();
        QVERIFY(editor != nullptr);
        editor->Load(FilterOn(
            *session->Model(), 0, loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "apple"}
        ));
        QCOMPARE(session->Model()->Layout().Columns().front().keys.front(), std::string("first"));

        session->Model()->MoveColumn(0, 1);
        editor->findChild<QPushButton *>(QStringLiteral("okButton"))->click();

        QCOMPARE(session->Filters().ById().size(), std::size_t{1});
        QCOMPARE(session->Filters().ById().begin()->second.condition.columnKeys, std::vector<std::string>{"first"});
        QCOMPARE(session->FilterProxy()->rowCount(), 1);
    }

    static void TestFilterOnAColumnThatArrivesLater_data()
    {
        QTest::addColumn<bool>("background");
        QTest::newRow("active tab") << false;
        QTest::newRow("background tab") << true;
    }

    static void TestFilterOnAColumnThatArrivesLater()
    {
        QFETCH(const bool, background);
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("tail.jsonl")), 10);

        TestWindow window;
        window.ActiveSession()->Loader()->OpenLiveTail(path);
        LogSession *session = window.ActiveSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 10, 60000);
        loglib::FilterCondition rule;
        rule.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "yes"};
        rule.columnKeys = {"late"};
        window.ActiveSession()->Filters().Set("late", {.condition = rule});
        if (background)
        {
            window.Tabs()->AddTab();
        }

        QByteArray lines;
        for (int i = 0; i < 20; ++i)
        {
            lines += QByteArray("{\"n\":") + QByteArray::number(i) + ",\"late\":\"" + (i < 8 ? "yes-" : "no-") +
                     QByteArray::number(i) + "\"}\n";
        }
        QVERIFY(AppendText(path, lines));
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 30, 60000);
        QCOMPARE(session->FilterProxy()->rowCount(), 8);
    }

    static void TestMovedColumnKeepsTheFilterOfABackgroundTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(
            path,
            "{\"first\":\"x\",\"second\":\"apple\"}\n{\"first\":\"apple\",\"second\":\"y\"}\n"
            "{\"first\":\"apple\",\"second\":\"z\"}\n"
        ));

        TestWindow window;
        window.ActiveSession()->Loader()->OpenLiveTail(path);
        LogSession *session = window.ActiveSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 3, 60000);
        loglib::FilterCondition rule;
        rule.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "apple"};
        rule.columnKeys = {"first"};
        window.ActiveSession()->Filters().Set("id", {.condition = rule});
        QCOMPARE(session->FilterProxy()->rowCount(), 2);
        loglib::HighlightRule highlight = MakeHighlightRule();
        highlight.condition = rule;
        session->Highlights()->SetRules({highlight}, session->Model()->Layout().Columns(), &session->Model()->Table());

        window.Tabs()->AddTab();
        session->Model()->MoveColumn(0, 1);
        // Rows that arrive after the move must still be tested in the column the rules name.
        QVERIFY(AppendText(path, "{\"first\":\"q\",\"second\":\"apple\"}\n{\"first\":\"apple\",\"second\":\"q\"}\n"));
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        QCOMPARE(session->FilterProxy()->rowCount(), 3);
        QVERIFY(!session->Highlights()->LastMatchFor(3).has_value());
        QVERIFY(session->Highlights()->LastMatchFor(4).has_value());
    }

    static void TestPreferencesReachEveryTabOfEveryWindow()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 1200);
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        TestWindow windowA(&theme);
        TestWindow windowB(&theme);
        // The first tab of both windows follows a file and the second one shows a file.
        for (TestWindow *window : {&windowA, &windowB})
        {
            window->ActiveSession()->Loader()->OpenLiveTail(log);
            QTRY_COMPARE_WITH_TIMEOUT(window->Tabs()->SessionAt(0)->Model()->rowCount(), 1200, 60000);
            window->Tabs()->AddTab();
            LoadFileIntoActiveTab(*window, log);
        }

        TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES);
        TestSettings().SetStreamNewestFirst(true);
        TestSettings().SetShowLevelIcons(false);
        TestSettings().SetOverviewRailWidth(OverviewRailWidthMode::Wide);
        for (const TestWindow *window : {&windowA, &windowB})
        {
            const LogSession *tail = window->Tabs()->SessionAt(0);
            const LogSession *file = window->Tabs()->SessionAt(1);
            QCOMPARE(tail->Model()->RetentionCap(), loglib::MIN_RETENTION_LINES);
            QCOMPARE(tail->Model()->rowCount(), static_cast<int>(loglib::MIN_RETENTION_LINES));
            QCOMPARE(file->Model()->rowCount(), 1200);
            QVERIFY(tail->RowOrderProxy()->IsReversed());
            QVERIFY(!file->RowOrderProxy()->IsReversed());
            for (const int tab : {0, 1})
            {
                QVERIFY(!window->Tabs()->SessionAt(tab)->Model()->LevelColumnInfo().WantsIcons());
                QCOMPARE(window->Tabs()->ViewAt(tab)->OverviewRail()->WidthMode(), OverviewRailWidthMode::Wide);
            }
        }

        TestSettings().SetFileNewestFirst(true);
        TestSettings().SetShowOverviewRail(false);
        for (const TestWindow *window : {&windowA, &windowB})
        {
            QVERIFY(window->Tabs()->SessionAt(1)->RowOrderProxy()->IsReversed());
            for (const int tab : {0, 1})
            {
                QVERIFY(window->Tabs()->ViewAt(tab)->TableView()->OverviewRail() == nullptr);
            }
        }

        windowA.Tabs()->AddTab();
        QVERIFY2(
            !windowA.ActiveSession()->Model()->LevelColumnInfo().WantsIcons(),
            "a new tab must start with the saved setting"
        );
    }

    /** The list has the shortcuts before any menu was opened. */
    static void TestShortcutListHasTheViewMenuFromTheStart()
    {
        const TestWindow window;
        const QList<ShortcutGroup> groups = BuildShortcutGroups(&window);
        const auto view = std::ranges::find(groups, QStringLiteral("View"), &ShortcutGroup::title);
        QVERIFY(view != groups.end());
        QVERIFY(std::ranges::contains(view->entries, QStringLiteral("Anchors"), &ShortcutEntry::text));

        const auto anchors = std::ranges::find(groups, QStringLiteral("Anchors"), &ShortcutGroup::title);
        QVERIFY(anchors != groups.end());
        // The eight colors are one line.
        QCOMPARE(anchors->entries.size(), 6);
        QCOMPARE(anchors->entries.front().text, QStringLiteral("Set Color"));
        // The names of the keys depend on the platform.
        const QString first = QKeySequence(QStringLiteral("Ctrl+1")).toString(QKeySequence::NativeText);
        const QString last = QKeySequence(QStringLiteral("Ctrl+8")).toString(QKeySequence::NativeText);
        QCOMPARE(anchors->entries.front().shortcut, QStringLiteral("%1 \u2026 %2").arg(first, last));
    }

    /** A file counts its lines from zero and a stream from one, but both are shown from one. */
    static void TestAnchorsPanelCountsLinesFromOne()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);

        TestWindow window;
        auto *dock = window.findChild<AnchorsDock *>();
        QVERIFY(dock != nullptr);
        const auto anchorThirdRow = [&window, dock] {
            const std::optional<AnchorManager::Key> key = window.ActiveSession()->Model()->Anchors().KeyOf(2);
            QVERIFY(key.has_value());
            window.ActiveSession()->Anchors()->SetAnchor(*key, 0);
            emit dock->visibilityChanged(true);
            const auto *tree = dock->findChild<QTreeWidget *>();
            QCOMPARE(tree->topLevelItemCount(), 1);
            const QTreeWidgetItem *item = tree->topLevelItem(0);
            QCOMPARE(item->text(0), QStringLiteral("line 3 - log.jsonl"));
            QVERIFY(item->toolTip(0).contains(QStringLiteral("line 3<")));
        };

        LoadFileIntoActiveTab(window, log);
        anchorThirdRow();

        window.Trigger("actionNewSession");
        window.ActiveSession()->Loader()->OpenLiveTail(log);
        QTRY_COMPARE_WITH_TIMEOUT(window.ActiveSession()->Model()->rowCount(), 5, 60000);
        anchorThirdRow();
    }

    static void TestFilterEditorAcceptsWithEnter()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(log, "{\"text\":\"a b\",\"n\":1}\n{\"text\":\"c d\",\"n\":2}\n"));
        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        const LogModel &model = *window.ActiveSession()->Model();
        const int textColumn = FindColumnByKeys(*window.ActiveSession()->Model(), {"text"});
        const int numberColumn = FindColumnByKeys(*window.ActiveSession()->Model(), {"n"});

        FilterEditor editor(model, QStringLiteral("filter"), Services().theme);
        const QSignalSpy submitted(&editor, &FilterEditor::submitted);
        editor.Load(
            FilterOn(model, textColumn, loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = ""})
        );
        editor.show();

        // Nothing to look for yet: Enter does nothing, and the dialog says why.
        auto *okButton = editor.findChild<QPushButton *>(QStringLiteral("okButton"));
        QVERIFY(okButton != nullptr);
        QVERIFY(!okButton->isEnabled());
        QVERIFY(editor.findChild<QLabel *>(QStringLiteral("filterProblem"))->isVisible());
        auto *textEdit = editor.findChild<QLineEdit *>(QStringLiteral("filterText"));
        QVERIFY(textEdit != nullptr);
        textEdit->setFocus();
        QTest::keyClick(textEdit, Qt::Key_Return);
        QVERIFY(editor.isVisible());

        textEdit->setText(QStringLiteral("a"));
        QTest::keyClick(textEdit, Qt::Key_Return);
        QVERIFY(!editor.isVisible());
        QCOMPARE(submitted.count(), 1);

        FilterEditor numbers(model, QStringLiteral("filter"), Services().theme);
        numbers.Load(FilterOn(model, numberColumn, loglib::NumberCondition{.min = std::nullopt, .max = std::nullopt}));
        numbers.show();
        QTest::keyClick(&numbers, Qt::Key_Return);
        QVERIFY(numbers.isVisible());
    }

    /** The dialog says what is wrong while the user edits, and OK waits until it is put right. */
    static void TestFilterEditorSaysWhatIsWrong()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(
            log,
            "{\"timestamp\":\"2026-03-01T00:00:00\",\"level\":\"info\",\"flag\":true,\"n\":1}\n"
            "{\"timestamp\":\"2026-03-01T00:00:01\",\"level\":\"error\",\"flag\":false,\"n\":2}\n"
        ));
        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        const LogSession *session = window.ActiveSession();
        const int time = FindColumnByKeys(*session->Model(), {"timestamp"});
        const int level = FindColumnByKeys(*session->Model(), {"level"});
        const int flag = FindColumnByKeys(*session->Model(), {"flag"});
        const int number = FindColumnByKeys(*session->Model(), {"n"});
        QCOMPARE(session->Model()->Layout().Columns()[static_cast<std::size_t>(level)].type, loglib::ColumnType::Level);

        FilterEditor editor(*session->Model(), QStringLiteral("filter"), Services().theme);
        editor.show();
        auto *okButton = editor.findChild<QPushButton *>(QStringLiteral("okButton"));
        const auto *problem = editor.findChild<QLabel *>(QStringLiteral("filterProblem"));
        QVERIFY(okButton != nullptr && problem != nullptr);
        const auto isRefused = [okButton, problem] { return !okButton->isEnabled() && !problem->text().isEmpty(); };

        editor.Load(
            FilterOn(*session->Model(), time, loglib::TimeCondition{.begin = std::nullopt, .end = std::nullopt})
        );
        QVERIFY(isRefused());
        editor.findChild<QCheckBox *>(QStringLiteral("beginUnboundedCheckBox"))->setChecked(false);
        QVERIFY(okButton->isEnabled());
        QVERIFY(!problem->isVisible());

        editor.Load(FilterOn(*session->Model(), level, Values({})));
        QVERIFY2(isRefused(), "a list without a ticked value cannot be submitted");

        editor.Load(
            FilterOn(*session->Model(), flag, loglib::BooleanCondition{.includeTrue = false, .includeFalse = false})
        );
        QVERIFY(isRefused());

        // The minimum is above the maximum.
        editor.Load(FilterOn(*session->Model(), number, loglib::NumberCondition{.min = 5.0, .max = 1.0}));
        QVERIFY(isRefused());

        for (const char *name : {"numberMin", "numberMax"})
        {
            editor.Load(FilterOn(*session->Model(), number, loglib::NumberCondition{.min = 1.0, .max = 5.0}));
            QVERIFY(okButton->isEnabled());
            editor.findChild<QLineEdit *>(QString::fromLatin1(name))->setText(QStringLiteral("nan"));
            QVERIFY2(isRefused(), name);
        }
    }

    /** The editor has fields for the log of one tab, which must go before the tab does. */
    static void TestHighlightRulesEditorOutlivesClosedTabsAndReplacedLogs()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString numbers = WriteJsonlFixture(dir.filePath(QStringLiteral("numbers.jsonl")), 5);
        const QString words = dir.filePath(QStringLiteral("words.jsonl"));
        QVERIFY(AppendText(words, "{\"word\":\"one\",\"other\":\"two\"}\n"));

        TestWindow window;
        LoadFileIntoActiveTab(window, numbers);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, words);
        window.findChild<HighlightRulesController *>()->Open();
        auto *const editor = window.findChild<HighlightRulesEditor *>();
        QVERIFY(editor != nullptr);
        editor->findChild<QPushButton *>(QStringLiteral("highlightRuleNew"))->click();
        const auto offered = [editor, &window] {
            const auto *const columns = editor->findChild<QComboBox *>(QStringLiteral("conditionColumn"));
            return columns != nullptr && columns->count() == window.ActiveSession()->Model()->columnCount();
        };
        QVERIFY(offered());

        window.CloseTab(1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
        QVERIFY(editor->Rules().empty());
        editor->findChild<QPushButton *>(QStringLiteral("highlightRuleNew"))->click();
        QVERIFY(offered());

        window.Trigger("actionNewSession");
        QCoreApplication::processEvents();
        LoadFileIntoActiveTab(window, words);
        editor->findChild<QPushButton *>(QStringLiteral("highlightRuleNew"))->click();
        QVERIFY(offered());
    }

    static void TestHighlightRuleErrorGoesAwayWithTheFix()
    {
        TestWindow window;
        window.findChild<HighlightRulesController *>()->Open();
        HighlightRulesEditor *editor = window.findChild<HighlightRulesEditor *>();
        QVERIFY(editor != nullptr);

        // A window without a log has no columns, so the new rule says what it lacks.
        editor->findChild<QPushButton *>(QStringLiteral("highlightRuleNew"))->click();
        const auto *status = editor->findChild<QLabel *>(QStringLiteral("highlightRuleStatus"));
        QVERIFY(!status->text().isEmpty());
        const QString color = logapp::ErrorTextColorHex(editor->palette().color(QPalette::Window));
        QVERIFY2(status->styleSheet().contains(color), qPrintable(status->styleSheet()));

        editor->findChild<QPushButton *>(QStringLiteral("highlightRuleDelete"))->click();
        QCOMPARE(status->text(), QString());
        QCOMPARE(status->styleSheet(), QString());
    }

    static void TestFilterEditorLinesUpTheTimeFields()
    {
        TestWindow window;
        FilterEditor editor(*window.ActiveSession()->Model(), QStringLiteral("filter"), Services().theme);
        auto *pages = editor.findChild<QStackedWidget *>();
        QVERIFY(pages != nullptr);
        const auto *begin = editor.findChild<QWidget *>(QStringLiteral("beginDateEdit"));
        const auto *end = editor.findChild<QWidget *>(QStringLiteral("endDateEdit"));
        QVERIFY(begin != nullptr && end != nullptr);
        pages->setCurrentWidget(begin->parentWidget());
        editor.show();
        QCOMPARE(begin->x(), end->x());
        QVERIFY(begin->y() < end->y());
    }

    static void TestColumnKeepsANameWhenTheHeaderIsCleared()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        TestWindow window;
        LoadFileIntoActiveTab(window, WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        LogModel *model = window.ActiveSession()->Model();

        ColumnEditor editor(model, 0);
        auto *header = editor.findChild<QLineEdit *>(QStringLiteral("headerEdit"));
        QVERIFY(header != nullptr);
        header->setText(QStringLiteral("Number"));
        editor.Apply();
        QCOMPARE(model->Layout().Columns().front().header, std::string("Number"));
        header->setText(QStringLiteral("  "));
        editor.Apply();
        QCOMPARE(model->Layout().Columns().front().header, std::string("n"));
    }

    static void TestSuccessfulGotoClearsTheLastError()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(
            AppendText(log, "{\"timestamp\":\"2026-01-02T03:04:05Z\"}\n{\"timestamp\":\"2026-01-02T03:04:06Z\"}\n")
        );
        TestWindow window;
        LoadFileIntoActiveTab(window, log);

        window.ActiveView()->Navigator().ExecuteGotoLine(QStringLiteral("99"));
        QVERIFY(!window.statusBar()->currentMessage().isEmpty());
        window.ActiveView()->Navigator().ExecuteGotoLine(QStringLiteral("2"));
        QCOMPARE(window.statusBar()->currentMessage(), QString());

        const auto now = std::chrono::system_clock::now();
        window.ActiveView()->Navigator().ExecuteGotoTimestamp(QStringLiteral("nonsense"), now);
        QVERIFY(!window.statusBar()->currentMessage().isEmpty());
        window.ActiveView()->Navigator().ExecuteGotoTimestamp(QStringLiteral("2026-01-02T03:04:05Z"), now);
        QCOMPARE(window.statusBar()->currentMessage(), QString());
    }

    static void TestNumberFilterTitleShowsTheBoundAsWritten()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        TestWindow window;
        LoadFileIntoActiveTab(window, WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        const auto add = [&window](std::string_view query) {
            const auto parsed = loglib::ParseQuery(query, loglib::TimeZoneContext{});
            QVERIFY(parsed.has_value());
            const auto *leaf = std::get_if<loglib::FilterExpression::Leaf>(&parsed->node);
            QVERIFY(leaf != nullptr);
            window.ActiveSession()->Filters().Set(
                QUuid::createUuid().toString().toStdString(), {.condition = leaf->condition}
            );
        };
        add("n > 1");
        add("n < 4");
        add("n >= 0.1");
        const QString titles = FilterMenuTitles(window).join(QLatin1Char('|'));
        QVERIFY2(titles.contains(QStringLiteral("(1, +inf]")), qPrintable(titles));
        QVERIFY2(titles.contains(QStringLiteral("[-inf, 4)")), qPrintable(titles));
        QVERIFY2(titles.contains(QStringLiteral("[0.1, +inf]")), qPrintable(titles));
    }

    /** A theme or a highlight rule can make a row bold after the columns were fitted. */
    static void TestFittedColumnsHaveRoomForBoldText()
    {
        QStandardItemModel model(1, 2);
        model.setItem(0, 0, new QStandardItem(QStringLiteral("2026-12-24T20:48:58.888888Z")));
        BoldIsWiderStyle style;
        LogTableView table;
        table.setStyle(&style);
        table.setModel(&model);
        table.resizeColumnToContents(0);
        QVERIFY2(
            table.columnWidth(0) >= BoldIsWiderStyle::BOLD_WIDTH, qPrintable(QString::number(table.columnWidth(0)))
        );
    }

    static void TestMenuEntriesHaveTheirOwnAltLetters()
    {
        TestWindow window;
        const auto check = [](const QString &where, const QList<QAction *> &actions) {
            QHash<QChar, QString> used;
            for (const QAction *action : actions)
            {
                // A text in brackets stands in for an empty list.
                const QString text = action->text();
                if (action->isSeparator() || text.startsWith(QLatin1Char('(')))
                {
                    continue;
                }
                // QKeySequence::mnemonic gives nothing on macOS, so the letter is taken from the text.
                const qsizetype mark = text.indexOf(QLatin1Char('&'));
                QVERIFY2(mark >= 0 && mark + 1 < text.size(), qPrintable(where + QStringLiteral(": ") + text));
                const QChar letter = text.at(mark + 1).toLower();
                QVERIFY2(
                    !used.contains(letter),
                    qPrintable(QStringLiteral("%1: %2 and %3").arg(where, used.value(letter), text))
                );
                used.insert(letter, text);
            }
        };
        const QList<QAction *> menus = window.menuBar()->actions();
        QVERIFY(!menus.isEmpty());
        check(QStringLiteral("menu bar"), menus);
        for (const QAction *menu : menus)
        {
            check(menu->text(), menu->menu()->actions());
        }
    }
};

QTEST_MAIN(FilterControllerWindowTest)
#include "filter_controller_window_test.moc"
