// Multi-source tab lifecycle and shell-routing tests.

#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/highlight_rules_dialog.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/highlight_rules_editor.hpp"
#include "dialogs/network_stream_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/histogram_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "fake_source.hpp"
#include "filter_conditions.hpp"
#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/parse_error_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/log_session_presentation.hpp"
#include "session/session_database.hpp"
#include "session/session_description.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "session_edits.hpp"
#include "settings/app_settings.hpp"
#include "settings/remembered_state.hpp"
#include "settings/shortcut_catalog.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"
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
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/table/log_table.hpp>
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

#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace apptest_support;

namespace
{

QString WriteJsonlFixture(const QString &path, int rowCount)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
    {
        return {};
    }
    QTextStream out(&file);
    for (int i = 0; i < rowCount; ++i)
    {
        out << "{\"n\":" << i << "}\n";
    }
    return path;
}

/** Exports a session with the settings that the dialog offers first. */
void ExportBundle(const LogSession &session, const QString &path)
{
    constexpr int COMPRESSION_LEVEL = 3;
    session.Exporter()->ExportBundle(path, COMPRESSION_LEVEL, /*totalWorkers=*/0);
}

/** Adds text to the end of a file, which a running tail then reads. */
bool AppendText(const QString &path, const QByteArray &text)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Append) && file.write(text) == text.size();
}

void LoadFileIntoActiveTab(MainWindow &window, const QString &path)
{
    LogModel *model = window.activeSession() != nullptr ? window.activeSession()->Model() : nullptr;
    QVERIFY(model != nullptr);
    if (model == nullptr)
    {
        return;
    }
    const QSignalSpy spy(model, &LogModel::streamingFinished);
    window.Opener()->Open({path});
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 60000);
    QVERIFY(model->rowCount() > 0);
}

QByteArray GzipCompress(const QByteArray &bytes)
{
    z_stream strm{};
    const int initRc = ::deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY);
    if (initRc != Z_OK)
    {
        qFatal("zlib deflateInit2 must succeed (rc=%d)", initRc);
    }
    QByteArray out;
    out.resize(static_cast<qsizetype>(::deflateBound(&strm, static_cast<uLong>(bytes.size()))));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    strm.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(bytes.constData()));
    strm.avail_in = static_cast<uInt>(bytes.size());
    strm.next_out = reinterpret_cast<Bytef *>(out.data());
    strm.avail_out = static_cast<uInt>(out.size());
    const int rc = ::deflate(&strm, Z_FINISH);
    if (rc != Z_STREAM_END)
    {
        ::deflateEnd(&strm);
        qFatal("zlib deflate(Z_FINISH) must consume the fixture (rc=%d)", rc);
    }
    out.resize(static_cast<qsizetype>(strm.total_out));
    ::deflateEnd(&strm);
    return out;
}

QString WriteGzipJsonl(const QString &path, int rowCount)
{
    QByteArray uncompressed;
    for (int i = 0; i < rowCount; ++i)
    {
        uncompressed += QByteArray("{\"n\":") + QByteArray::number(i) + "}\n";
    }
    const QByteArray gzipped = GzipCompress(uncompressed);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return {};
    }
    if (file.write(gzipped) != gzipped.size())
    {
        return {};
    }
    return path;
}

QString WriteBundleFixture(const QString &path, int rowCount, const QString &filterToken)
{
    const QString jsonlPath = path + QStringLiteral(".jsonl");
    QFile jsonl(jsonlPath);
    if (!jsonl.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
    {
        return {};
    }
    QTextStream out(&jsonl);
    for (int i = 0; i < rowCount; ++i)
    {
        out << "{\"msg\":\"row-" << i << "\"}\n";
    }
    jsonl.close();
    try
    {
        const loglib::LoadResult loaded = loglib::LoadFile(logapp::QStringToFsPath(jsonlPath));
        const loglib::LogTable &table = loaded.table;
        loglib::LogConfiguration configuration{.columns = table.Layout().Columns()};
        if (configuration.columns.empty())
        {
            return {};
        }
        loglib::FilterCondition rule;
        rule.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = filterToken.toStdString()};
        rule.columnKeys = configuration.columns.front().keys;
        configuration.view.expression = loglib::MakeAnd({loglib::MakeLeaf(std::move(rule))});
        loglib::WriteSessionBundle(table, configuration, logapp::QStringToFsPath(path));
        return path;
    }
    catch (const std::exception &e)
    {
        qWarning().noquote() << "WriteBundleFixture failed:" << e.what();
        return {};
    }
}

/** Saved sessions in a folder of their own. */
struct SavedState
{
    const QTemporaryDir folder;
    SessionStore sessions{TestSettings(), folder.filePath(QStringLiteral("sessions-v1.sqlite"))};
};

/** Saves every tab of a window, as the program does when something has changed. */
void SaveTabs(const MainWindow &window)
{
    for (LogSession *const session : window.Tabs()->Sessions())
    {
        QVERIFY(session->SaveSnapshot(SessionStore::Listing::Unchanged));
    }
}

QStringList FilterMenuTitles(const MainWindow &window)
{
    const auto *menu = window.findChild<QMenu *>(QStringLiteral("menuFilters"));
    QStringList titles;
    if (menu == nullptr)
    {
        return titles;
    }
    const auto actions = menu->actions();
    for (const QAction *action : actions)
    {
        if (action != nullptr && !action->data().toString().isNull())
        {
            titles.append(action->text());
        }
    }
    return titles;
}

/** Chooses a command from the menus of the window. */
void Trigger(const MainWindow &window, const char *action)
{
    auto *command = window.findChild<QAction *>(QLatin1String(action));
    QVERIFY2(command != nullptr, action);
    command->trigger();
}

/** Accepts the next dialog that asks where to save. The dialog blocks its caller, so call this first. */
void AcceptNextDialogWith(const QString &destination)
{
    QTimer::singleShot(0, qApp, [destination] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog != nullptr);
        auto *edit = dialog->findChild<QLineEdit *>(QString(), Qt::FindDirectChildrenOnly);
        const auto *buttons = dialog->findChild<QDialogButtonBox *>();
        if (edit != nullptr && buttons != nullptr)
        {
            edit->setText(destination);
            buttons->button(QDialogButtonBox::Ok)->click();
        }
        if (dialog->isVisible())
        {
            dialog->reject();
            QFAIL("the dialog did not accept the destination");
        }
    });
}

void AddContainsFilter(MainWindow &window, const QString &token)
{
    loglib::FilterCondition rule;
    rule.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = token.toStdString()};
    rule.columnKeys = {"n"};
    window.activeSession()->Filters().Set(QUuid::createUuid().toString().toStdString(), {.condition = rule});
}

[[nodiscard]] QStringList FilterStrings(const LogSession &session)
{
    QStringList values;
    for (const auto &entry : session.Filters().ById())
    {
        if (const auto *text = std::get_if<loglib::TextCondition>(&entry.second.condition.test))
        {
            values.append(QString::fromStdString(text->pattern));
        }
    }
    return values;
}

[[nodiscard]] bool ExpressionContainsFilterString(const loglib::FilterExpression &expression, const std::string &needle)
{
    const auto visit = [&](const loglib::FilterExpression &node, const auto &self) -> bool {
        if (const auto *leaf = std::get_if<loglib::FilterExpression::Leaf>(&node.node); leaf != nullptr)
        {
            const auto *text = std::get_if<loglib::TextCondition>(&leaf->condition.test);
            return text != nullptr && text->pattern == needle;
        }
        if (const auto *asAnd = std::get_if<loglib::FilterExpression::And>(&node.node); asAnd != nullptr)
        {
            for (const auto &child : asAnd->children)
            {
                if (self(child, self))
                {
                    return true;
                }
            }
        }
        else if (const auto *asOr = std::get_if<loglib::FilterExpression::Or>(&node.node); asOr != nullptr)
        {
            for (const auto &child : asOr->children)
            {
                if (self(child, self))
                {
                    return true;
                }
            }
        }
        else if (
            const auto *asNot = std::get_if<loglib::FilterExpression::Not>(&node.node);
            asNot != nullptr && asNot->child != nullptr
        )
        {
            return self(*asNot->child, self);
        }
        return false;
    };
    return visit(expression, visit);
}

[[nodiscard]] loglib::HighlightRule MakeHighlightRule()
{
    loglib::HighlightRule rule;
    rule.name = "needle-rule";
    rule.condition.columnKeys = {"n"};
    rule.condition.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "needle"};
    return rule;
}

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
class SessionTabsTest : public QObject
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

    // Active-session accessors return the constructed pair.

    static void TestActiveSessionAccessorReturnsConstructedSession()
    {
        const TestWindow window;
        QVERIFY(window.activeSession() != nullptr);
    }

    static void TestActiveSessionViewAccessorReturnsConstructedView()
    {
        const TestWindow window;
        QVERIFY(window.activeSessionView() != nullptr);
        QCOMPARE(window.activeSessionView()->Session(), window.activeSession());
    }

    // `hostedSessions()` is the collection every
    // window-wide operation (modified aggregation, close preflight,
    // and preference broadcast) walks.

    static void TestHostedSessionsContainsExactlyTheActiveSession()
    {
        const TestWindow window;
        const std::vector<LogSession *> sessions = window.Tabs()->Sessions();
        QCOMPARE(sessions.size(), static_cast<std::size_t>(1));
        QCOMPARE(sessions.front(), window.activeSession());
    }

    // Modified-window aggregation folds every hosted
    // session's dirty marker. Single-session windows resolve to the
    // active session's `HasUnsavedChanges()`.

    static void TestAggregateWindowModifiedFollowsActiveSessionDirty()
    {
        // Non-`const` because the test observably mutates
        // `window` state via `setWindowModified` through the
        // signal fan, even though the mutation ROUTE goes through
        // `activeSession()->MarkFiltersDirty()`. Marking `window`
        // const would satisfy `misc-const-correctness` (since
        // `activeSession()` is a const method returning a non-
        // const pointer) but would lie about the test's intent.
        TestWindow window; // NOLINT(misc-const-correctness)
        QVERIFY(!window.isWindowModified());

        // Mark dirty on the active session; the ctor-installed
        // `filtersDirtyChanged` connection fans through
        // `AggregateWindowModified` -> `setWindowModified(true)`.
        MakeUnsavedChange(*window.activeSession());
        QVERIFY(window.isWindowModified());

        // Clear it and reverse-verify.
        window.activeSession()->ClearFiltersDirty();
        QVERIFY(!window.isWindowModified());
    }

    /** A file that is dropped on the tab later has to follow the new preference. */
    static void TestRotationHistoryPreferenceMirrorsIntoSource()
    {
        TestWindow window;
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);

        loglib::SourceDescriptor source;
        source.kind = loglib::SourceDescriptor::Kind::File;
        source.locators = {{.path = "/tmp/example.log", .key = "/tmp/example.log"}};
        source.followRotationSiblings = true;
        FakeSource(*session).Describe(source);

        TestSettings().SetAutoDetectRotatedHistory(false);

        const auto &effective = session->Source().Descriptor();
        QVERIFY(effective.has_value());
        QVERIFY(!effective->followRotationSiblings);
    }

    // The window title is projected from the active
    // session's streaming file name / source descriptor. Empty
    // session -> app-name-only title; assigning a file name and
    // firing a presentation refresh (via `filtersDirtyChanged` -->
    // shell `UpdateWindowTitle` connection) lifts it into the title.
    // Not asserting the exact separator glyphs (they are u2014 EM
    // DASH etc.) -- only the source-label substring is invariant.

    static void TestWindowTitleProjectsFromActiveSessionSourceLabel()
    {
        // Non-`const` because the test drives
        // `UpdateWindowTitle` via the ctor-installed signal fan
        // triggered by `MarkFiltersDirty`, which observably
        // mutates `windowTitle()` on `window`. See the identical
        // rationale on
        // `TestAggregateWindowModifiedFollowsActiveSessionDirty`
        // above.
        TestWindow window; // NOLINT(misc-const-correctness)
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);

        const QString appName = QStringLiteral("Structured Log Viewer");
        // Empty session: title starts with the app name (Qt appends
        // "[*]" at the end for the modified-marker placeholder).
        QVERIFY(window.windowTitle().contains(appName));

        // Populate the session's streaming file name, then drive
        // `UpdateWindowTitle` via the ctor-installed
        // `filtersDirtyChanged` connection (session bump ->
        // aggregator + title refresh). `MarkFiltersDirty` / then
        // `ClearFiltersDirty` restores the modified marker so the
        // pin does not leak dirt into subsequent tests within the
        // same process.
        FakeSource(*session).StartStream(QStringLiteral("dummy.log"));
        MakeUnsavedChange(*session);
        QVERIFY(window.windowTitle().contains(QStringLiteral("dummy.log")));
        session->ClearFiltersDirty();
    }

    // Tab creation, activation, closure, and shortcut behavior.

    static void TestNewWindowHasOneUntitledTab()
    {
        const TestWindow window;
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QVERIFY(window.Tabs() != nullptr);
        QCOMPARE(window.Tabs()->tabText(0), QStringLiteral("Untitled"));
        QCOMPARE(window.Tabs()->SessionAt(0), window.activeSession());
        QCOMPARE(window.Tabs()->ViewAt(0), window.activeSessionView());
    }

    static void TestTabStripIsHiddenWhileTheOnlyTabIsBlank()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        window.show();
        const QTabBar *bar = window.Tabs()->tabBar();
        QVERIFY(!bar->isVisible());
        // The page takes over the space of the hidden strip.
        QTRY_COMPARE(window.Tabs()->ViewAt(0)->mapTo(window.Tabs(), QPoint(0, 0)).y(), 0);

        window.Tabs()->AddTab();
        QVERIFY(bar->isVisible());
        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 1);
        QVERIFY(!bar->isVisible());

        MakeUnsavedChange(*window.activeSession());
        QVERIFY(bar->isVisible());
        window.activeSession()->ClearFiltersDirty();
        QVERIFY(!bar->isVisible());

        LoadFileIntoActiveTab(window, path);
        QVERIFY(bar->isVisible());
        window.Trigger("actionNewSession");
        QTRY_VERIFY(!bar->isVisible());
    }

    static void TestRenamingABlankTabShowsTheTabStrip()
    {
        TestWindow window;
        window.show();
        const QTabBar *bar = window.Tabs()->tabBar();
        QVERIFY(!bar->isVisible());

        window.Tabs()->StartRename(0);
        QVERIFY(bar->isVisible());
        QPointer<QLineEdit> editor = bar->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        QVERIFY(editor != nullptr);
        QVERIFY(editor->isVisible());
        QCOMPARE(editor->geometry(), bar->tabRect(0));
        QVERIFY(bar->rect().contains(editor->geometry()));
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(editor, &escape);
        QVERIFY(!bar->isVisible());
        QTRY_VERIFY(editor.isNull());

        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QStringLiteral("Incident 42"));
        QVERIFY(bar->isVisible());
        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QString{});
        QVERIFY(!bar->isVisible());
    }

    static void TestFilterThatHidesEveryRowDoesNotShowStartPage()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        const LogTableView *table = window.Tabs()->ViewAt(0)->TableView();

        auto expression = loglib::ParseQuery("n in [100..200]", loglib::TimeZoneContext{});
        QVERIFY(expression.has_value());
        window.activeSession()->Filters().SetExpression(std::move(*expression));
        QTRY_COMPARE(table->model()->rowCount(), 0);
        QCOMPARE(window.activeSession()->Model()->rowCount(), 3);
        QVERIFY(!table->ShowsStartPage());
    }

    /** A network tab is restored without its stream, so it has a name but nothing to show. */
    static void TestRestoredNetworkTabShowsStripAndStartPage()
    {
        SavedWindow snapshot;
        snapshot.tabs = {{.session = {}, .title = QStringLiteral("tcp://127.0.0.1:9000"), .customTitle = {}}};

        TestWindow window;
        QVERIFY(window.RestoreWindow(snapshot).isEmpty());
        window.show();
        const QTabBar *bar = window.Tabs()->tabBar();
        QVERIFY(bar->isVisible());
        QVERIFY(window.Tabs()->ViewAt(0)->TableView()->ShowsStartPage());

        window.CloseTab(0);
        QVERIFY(!bar->isVisible());
    }

    static void TestAddNewTabAppendsAndActivatesByDefault()
    {
        TestWindow window;
        const LogSession *originalSession = window.activeSession();
        QVERIFY(originalSession != nullptr);

        const SessionInstanceId newId = window.Tabs()->AddTab()->InstanceId();
        QVERIFY(newId.isValid());
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->currentIndex(), 1);

        // Alias re-point ran through `OnActiveTabChanged`.
        QVERIFY(window.activeSession() != nullptr);
        QVERIFY(window.activeSession() != originalSession);
        QCOMPARE(window.activeSession()->InstanceId(), newId);
    }

    // Every tab's table gets the same style, not only the first one.
    static void TestNewTabTableHasTheSameStyleAsTheFirst()
    {
        TestWindow window;
        window.Tabs()->AddTab();
        const LogTableView *first = window.Tabs()->ViewAt(0)->TableView();
        const LogTableView *second = window.Tabs()->ViewAt(1)->TableView();
        QVERIFY(first != nullptr);
        QVERIFY(second != nullptr);
        QVERIFY(!first->horizontalHeader()->styleSheet().isEmpty());
        QCOMPARE(second->horizontalHeader()->styleSheet(), first->horizontalHeader()->styleSheet());
        QCOMPARE(second->styleSheet(), first->styleSheet());
    }

    /** Each tab keeps the filter icon that it drew last, so it has to notice a new color, also in the background. */
    static void TestPaletteChangeReachesHeaderIconsOfBackgroundTabs()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        window.Tabs()->AddTab();
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        LogModel *background = window.Tabs()->SessionAt(0)->Model();
        QVERIFY(background != window.activeSession()->Model());
        background->SetColumnFilterDetails({QStringList{QStringLiteral("filtered")}});

        const QPalette original = QApplication::palette();
        const QScopeGuard restore([&original] { QApplication::setPalette(original); });
        const auto icon = [background] {
            return background->headerData(0, Qt::Horizontal, Qt::DecorationRole).value<QIcon>().pixmap(16).toImage();
        };
        const QImage before = icon();
        QVERIFY(!before.isNull());
        QPalette palette = original;
        palette.setColor(QPalette::WindowText, QColor(255, 0, 0));
        QApplication::setPalette(palette);
        QCoreApplication::processEvents();
        QVERIFY(icon() != before);
    }

    static void TestAddNewTabInBackgroundKeepsActiveTab()
    {
        TestWindow window;
        LogSession *originalSession = window.activeSession();
        QVERIFY(originalSession != nullptr);

        const SessionInstanceId newId = window.Tabs()->AddTab(/*select=*/false)->InstanceId();
        QVERIFY(newId.isValid());
        QCOMPARE(window.Tabs()->count(), 2);
        // Active tab unchanged.
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QCOMPARE(window.activeSession(), originalSession);
    }

    static void TestActivateTabRefreshesActiveSessionAlias()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        QVERIFY(first != nullptr);
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QCOMPARE(window.activeSession(), first);

        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.Tabs()->currentIndex(), 1);
        QVERIFY(window.activeSession() != first);
    }

    static void TestHostedSessionsGrowsWithTabs()
    {
        TestWindow window;
        QCOMPARE(window.Tabs()->Sessions().size(), static_cast<std::size_t>(1));
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->Sessions().size(), static_cast<std::size_t>(2));
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->Sessions().size(), static_cast<std::size_t>(3));
    }

    static void TestATabIsFoundByItsSession()
    {
        TestWindow window;
        const LogSession *const first = window.activeSession();
        const LogSession *const second = window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->IndexOf(first), 0);
        QCOMPARE(window.Tabs()->IndexOf(second), 1);
        QCOMPARE(window.Tabs()->IndexOf(nullptr), -1);
    }

    static void TestCloseTabRemovesFromStripAndVector()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        const LogSession *const second = window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);

        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 1);
        // Active tab is still index 0 with the original session.
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QCOMPARE(window.activeSession(), first);
        QCOMPARE(window.Tabs()->IndexOf(second), -1);
    }

    static void TestClosingActiveTabActivatesSurvivingTab()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        const SessionInstanceId secondId = window.Tabs()->AddTab()->InstanceId();
        QCOMPARE(window.activeSession()->InstanceId(), secondId);

        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 1);
        // Active tab falls back to the original.
        QCOMPARE(window.activeSession(), first);
    }

    static void TestClosingLastTabKeepsWindowOpenAndBlank()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const LogTableView *table = window.Tabs()->ViewAt(0)->TableView();
        QVERIFY(table->ShowsStartPage());

        LoadFileIntoActiveTab(window, path);
        QVERIFY(!table->ShowsStartPage());
        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.activeSession()->Model()->rowCount(), 0);
        QVERIFY(!window.activeSession()->Source().Descriptor().has_value());
        QVERIFY(window.Tabs()->ViewAt(0)->TableView()->ShowsStartPage());
        QVERIFY(!window.Tabs()->tabBar()->isVisible());

        // Closing a blank tab changes nothing.
        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.Tabs()->count(), 1);

        MakeUnsavedChange(*window.activeSession());
        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QVERIFY(!window.activeSession()->HasUnsavedChanges());
        QVERIFY(!window.Tabs()->tabBar()->isVisible());
    }

    static void TestLogWithoutValidRowsHidesStartPage()
    {
        const QTemporaryDir temp;
        const QString path = temp.filePath(QStringLiteral("broken.jsonl"));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{\"level\": \n{\"level\" \"info\"\n{broken\n");
        }
        TestWindow window;
        window.show();
        LogModel *model = window.activeSession()->Model();
        const LogTableView *table = window.Tabs()->ViewAt(0)->TableView();
        const QSignalSpy finished(model, &LogModel::streamingFinished);
        window.Opener()->Open({path});
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 60000);
        QCOMPARE(model->rowCount(), 0);
        QVERIFY(!table->ShowsStartPage());
        QVERIFY(window.Tabs()->tabBar()->isVisible());

        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QVERIFY(table->ShowsStartPage());
        QVERIFY(!window.Tabs()->tabBar()->isVisible());
    }

    /** Loading a saved session names its source without opening it, so no log is open yet. */
    static void TestConfigurationWithUnopenedStreamOffersToListen()
    {
        const QTemporaryDir temp;
        const QString path = temp.filePath(QStringLiteral("network_session.json"));
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "Message", .keys = {"message"}});
        configuration.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::NetworkStream,
            .locators = {{.path = "tcp://127.0.0.1:9000", .key = "tcp://127.0.0.1:9000"}},
        };
        loglib::SaveConfiguration(configuration, path.toStdString(), loglib::SaveScope::Full);

        TestWindow window;
        window.show();
        window.activeSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(path)), path
        );
        QVERIFY(window.activeSession()->Source().Descriptor().has_value());
        QVERIFY(window.Tabs()->tabBar()->isVisible());
        QVERIFY2(
            !window.Tabs()->ViewAt(0)->TableView()->ShowsStartPage(), "the tab offers to listen instead of to open logs"
        );

        window.CloseTab(0);
        QVERIFY(!window.activeSession()->Source().Descriptor().has_value());
        QCOMPARE(window.Tabs()->tabText(0), QStringLiteral("Untitled"));
        QVERIFY(!window.Tabs()->tabBar()->isVisible());
        QVERIFY(window.Tabs()->ViewAt(0)->TableView()->ShowsStartPage());
    }

    static void TestClosingLastTabClearsLoadedConfiguration()
    {
        const QTemporaryDir temp;
        const QString path = temp.filePath(QStringLiteral("columns.json"));
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "Message", .keys = {"message"}});
        loglib::SaveConfiguration(configuration, path.toStdString(), loglib::SaveScope::Full);

        TestWindow window;
        window.activeSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(path)), path
        );
        QCOMPARE(window.activeSession()->Model()->columnCount(), 1);

        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.activeSession()->Model()->columnCount(), 0);
    }

    static void TestMissingFileLeavesWindowBlank()
    {
        const QTemporaryDir temp;
        TestWindow window;
        window.show();
        const QTabBar *bar = window.Tabs()->tabBar();
        window.Opener()->Open({temp.filePath(QStringLiteral("missing.jsonl"))});
        QTRY_VERIFY_WITH_TIMEOUT(!window.activeSession()->Loader()->IsOpeningFile(), 60000);
        QCoreApplication::processEvents();
        QVERIFY(window.activeSession()->IsBlank());
        QVERIFY(!bar->isVisible());
        QVERIFY(window.Tabs()->ViewAt(0)->TableView()->ShowsStartPage());
    }

    static void TestAcceptingUnchangedTabNameKeepsAutomaticName()
    {
        TestWindow window;
        window.show();
        QTabBar *bar = window.Tabs()->tabBar();
        window.Tabs()->StartRename(0);
        auto *editor = bar->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        QVERIFY(editor != nullptr);
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(editor, &enter);
        QVERIFY(window.activeSession()->CustomTabLabel().isEmpty());
        QVERIFY(!bar->isVisible());
    }

    static void TestClosePromptDoesNotMentionSessionBundleExport()
    {
        LogSession session(Services().Session());
        MakeUnsavedChange(session);
        const QString text = SessionArchive::CloseExplanation(session);
        QVERIFY(!text.isEmpty());
        QVERIFY2(
            !text.contains(QStringLiteral("Session Bundle"), Qt::CaseInsensitive) &&
                !text.contains(QStringLiteral("slvbundle"), Qt::CaseInsensitive),
            qPrintable(text)
        );
    }

    static void TestClosePromptSaysWhatSaveKeeps()
    {
        LogSession network(Services().Session());
        FakeSource(network).Describe(
            loglib::SourceDescriptor{
                .kind = loglib::SourceDescriptor::Kind::NetworkStream,
                .format = loglib::FormatSpec(),
                .locators = {{.path = "tcp://127.0.0.1:5170", .key = "tcp://127.0.0.1:5170"}},
            }
        );
        const QString networkText = SessionArchive::CloseExplanation(network);
        QVERIFY2(networkText.contains(QStringLiteral("where to listen")), qPrintable(networkText));

        QVERIFY2(networkText.contains(QStringLiteral("export the session as a bundle")), qPrintable(networkText));

        // Saving a stdin session writes the columns and nothing else.
        LogSession standardInput(Services().Session());
        FakeSource(standardInput)
            .Describe(
                loglib::SourceDescriptor{
                    .kind = loglib::SourceDescriptor::Kind::Stdin,
                    .format = loglib::FormatSpec(),
                    .locators = {{.path = "<stdin>", .key = "<stdin>"}},
                }
            );
        const QString stdinText = SessionArchive::CloseExplanation(standardInput);
        QVERIFY2(stdinText.contains(QStringLiteral("the columns only")), qPrintable(stdinText));
        QVERIFY2(!stdinText.contains(QStringLiteral("session settings")), qPrintable(stdinText));
    }

    static void TestFileBackedDirtyTabAutosavesOnClose()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);

        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 8);
        QVERIFY(!path.isEmpty());
        LoadFileIntoActiveTab(window, path);

        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*session);
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Autosave);

        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QVERIFY(!manager.Recent().isEmpty());
    }

    static void TestFailedAutoSaveVetoesTabCloseAndKeepsTheSession()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);

        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 8);
        QVERIFY(!path.isEmpty());
        LoadFileIntoActiveTab(window, path);

        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        const QString id = session->SessionId();
        QVERIFY(!id.isEmpty());
        MakeUnsavedChange(*session);
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Autosave);

        window.Tabs()->AddTab(/*select=*/false);
        const SaveBlocker blocker(manager.DatabasePath());
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0), session);
        QCOMPARE(session->SessionId(), id);
        QVERIFY(session->HasUnsavedChanges());
    }

    static void TestFailedAutoSaveVetoesNewSession()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);

        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 8);
        QVERIFY(!path.isEmpty());
        LoadFileIntoActiveTab(window, path);

        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*session);
        const SaveBlocker blocker(manager.DatabasePath());
        window.Trigger("actionNewSession");
        QCOMPARE(window.activeSession(), session);
        QVERIFY(session->HasUnsavedChanges());
        QCOMPARE(window.Tabs()->count(), 1);
    }

    static void TestFailedAutoSaveVetoesLastTabClose()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 8);
        QVERIFY(!path.isEmpty());
        LoadFileIntoActiveTab(window, path);

        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        const QString id = session->SessionId();
        QVERIFY(!id.isEmpty());
        MakeUnsavedChange(*session);
        const SaveBlocker blocker(manager.DatabasePath());
        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.activeSession(), session);
        QCOMPARE(session->SessionId(), id);
    }

    static void TestCancelCloseTabPreservesSessionIdentity()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        QVERIFY(first != nullptr);
        if (first == nullptr)
        {
            return;
        }
        const SessionInstanceId id = first->InstanceId();
        MakeUnsavedChange(*first);
        QCOMPARE(first->CloseDecision(), SessionCloseDecision::Prompt);

        window.Tabs()->AddTab(/*select=*/false);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0), first);
        QCOMPARE(first->InstanceId(), id);
        QVERIFY(first->HasUnsavedChanges());
    }

    static void TestCancelNewSessionLeavesCurrentSessionSelected()
    {
        TestWindow window;
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*session);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.Trigger("actionNewSession");
        QCOMPARE(window.activeSession(), session);
        QVERIFY(session->HasUnsavedChanges());
        QCOMPARE(window.Tabs()->count(), 1);
    }

    static void TestCancelLastTabCloseKeepsSession()
    {
        TestWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*session);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.activeSession(), session);
        QVERIFY(session->HasUnsavedChanges());
    }

    static void TestCancelSecondPromptAbortsWholeQuit()
    {
        TestWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        LogSession *first = window.activeSession();
        QVERIFY(first != nullptr);
        if (first == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*first);
        window.Tabs()->AddTab();
        LogSession *second = window.activeSession();
        QVERIFY(second != nullptr && second != first);
        if (second == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*second);

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QVERIFY(!window.close());
        QVERIFY(window.isVisible());
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0), first);
        QCOMPARE(window.Tabs()->SessionAt(1), second);
        QVERIFY(first->HasUnsavedChanges());
        QVERIFY(second->HasUnsavedChanges());
    }

    static void TestDirtyBusyTabCancelLeavesWorkersRunning()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString gzipPath = WriteGzipJsonl(temp.filePath(QStringLiteral("busy.jsonl.gz")), 12000);
        QVERIFY(!gzipPath.isEmpty());

        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        window.Opener()->Open({gzipPath});
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr);
        if (sessionA == nullptr)
        {
            return;
        }
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        MakeUnsavedChange(*sessionA);

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0), sessionA);
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        QVERIFY(sessionA->HasUnsavedChanges());

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
    }

    static void TestDirtyBusyTabDiscardDrainsWorkers()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString gzipPath = WriteGzipJsonl(temp.filePath(QStringLiteral("busy.jsonl.gz")), 12000);
        QVERIFY(!gzipPath.isEmpty());

        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        window.Opener()->Open({gzipPath});
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr);
        if (sessionA == nullptr)
        {
            return;
        }
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        MakeUnsavedChange(*sessionA);

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        QVERIFY(window.Archive()->PrepareClose(sessionA));
        QVERIFY2(sessionA->Loader()->IsOpeningFile(), "The close prompt must complete before workers are cancelled.");

        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.Tabs()->IndexOf(sessionA), -1);
        LogSession *remaining = window.activeSession();
        QVERIFY(remaining != nullptr);
        if (remaining == nullptr)
        {
            return;
        }
        QVERIFY(!remaining->Loader()->IsOpeningFile());
        QVERIFY(!remaining->Exporter()->IsRunning());
    }

    static void TestTabActionsHaveTheirShortcuts()
    {
        const TestWindow window;
        const auto shortcuts = [&window](const char *name) {
            return QKeySequence::listToString(window.Action(name)->shortcuts(), QKeySequence::PortableText);
        };
        QCOMPARE(shortcuts("actionNewTab"), QStringLiteral("Ctrl+T; Ctrl+N"));
        QCOMPARE(shortcuts("actionNewSession"), QString());
        QCOMPARE(shortcuts("actionCloseTab"), QStringLiteral("Ctrl+W"));
        QCOMPARE(shortcuts("actionNextTab"), QStringLiteral("Ctrl+Tab; Ctrl+PgDown"));
        QCOMPARE(shortcuts("actionPreviousTab"), QStringLiteral("Ctrl+Shift+Tab; Ctrl+PgUp"));
        QCOMPARE(shortcuts("actionRenameTab"), QStringLiteral("F2"));
        // Ctrl+Shift+T follows the newest row.
    }

    static void TestNextPreviousTabWrapsAtBoundary()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 3);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        for (const int expected : {1, 2, 0})
        {
            window.Trigger("actionNextTab");
            QCOMPARE(window.Tabs()->currentIndex(), expected);
        }
        window.Trigger("actionPreviousTab");
        QCOMPARE(window.Tabs()->currentIndex(), 2);
    }

    static void TestSameSessionActivationIsIdempotent()
    {
        TestWindow window;
        window.Tabs()->AddTab();
        QCOMPARE(window.Tabs()->currentIndex(), 1);
        LogSession *session = window.activeSession();
        // Re-activating the same tab must NOT tear down and rebind.
        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.activeSession(), session);
    }

    static void TestTabChromeReflectsDirtyMarker()
    {
        // Non-`const` because the test observably mutates `window` state
        // through `activeSession()->MarkFiltersDirty()`. Marking
        // `window` const would satisfy `misc-const-correctness`
        // (since `activeSession()` is a const method returning a
        // non-const pointer) but would encode a false claim.
        TestWindow window; // NOLINT(misc-const-correctness)
        QVERIFY(window.Tabs() != nullptr);
        const QString cleanLabel = window.Tabs()->tabText(0);
        QVERIFY(!cleanLabel.contains(QStringLiteral("\u25CF"))); // bullet marker
        // Dirty the session; presentationChanged fans through the
        // ctor-installed subscription which calls RefreshTabChrome.
        MakeUnsavedChange(*window.activeSession());
        QTRY_VERIFY_WITH_TIMEOUT(window.Tabs()->tabText(0).contains(QStringLiteral("\u25CF")), 60000);
        window.activeSession()->ClearFiltersDirty();
    }

    static void TestBackgroundTabDestructionDoesNotAffectActive()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);
        QVERIFY(window.Tabs()->SessionAt(1) != nullptr);
        QVERIFY(window.Tabs()->SessionAt(1) != first);

        // Close the background tab (index 1).
        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 1);
        // Active tab is untouched.
        QCOMPARE(window.activeSession(), first);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
    }

    // Closing a background tab must not swap the
    // strip's current index onto the closing tab and then leave the
    // user on a neighbour. The three-tab case distinguishes the
    // active tab from both closing and surviving background tabs.

    static void TestClosingBackgroundTabKeepsActiveTabUnchanged()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        window.Tabs()->AddTab(/*select=*/false);
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 3);
        QCOMPARE(window.Tabs()->currentIndex(), 0);

        // Close the middle (background) tab. Active must stay on tab 0.
        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QCOMPARE(window.activeSession(), first);
    }

    static void TestClosingBackgroundTabPreservesActiveOnEnd()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        window.Tabs()->AddTab(/*select=*/false);
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 3);

        // Close the LAST (background) tab. Active must stay on tab 0.
        window.CloseTab(2);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QCOMPARE(window.activeSession(), first);
    }

    // A background tab's dirty state contributes to the window's
    // aggregate modified marker.

    static void TestBackgroundTabDirtyFlipsWindowModified()
    {
        TestWindow window; // NOLINT(misc-const-correctness)
        QVERIFY(!window.isWindowModified());
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->currentIndex(), 0);

        LogSession *background = window.Tabs()->SessionAt(1);
        QVERIFY(background != nullptr);
        QVERIFY(background != window.activeSession());

        // Dirty the BACKGROUND session; the persistent per-tab
        // `filtersDirtyChanged` connect installed in `AddNewTab`
        // must fan through `UpdateWindowTitle`.
        MakeUnsavedChange(*background);
        QVERIFY(window.isWindowModified());

        background->ClearFiltersDirty();
        QVERIFY(!window.isWindowModified());
    }

    // A background tab's `presentationChanged` signal refreshes its
    // own chrome while the tab remains inactive.

    static void TestBackgroundTabChromeRefreshesOnPresentationChange()
    {
        TestWindow window;
        QVERIFY(window.Tabs() != nullptr);
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->currentIndex(), 0);

        LogSession *background = window.Tabs()->SessionAt(1);
        QVERIFY(background != nullptr);
        const QString cleanLabel = window.Tabs()->tabText(1);
        QVERIFY(!cleanLabel.contains(QStringLiteral("\u25CF")));

        // Dirty the background session; its own persistent
        // `presentationChanged` connect must fire `RefreshTabChrome`
        // for tab index 1 (not the currently-active tab 0).
        MakeUnsavedChange(*background);
        QTRY_VERIFY_WITH_TIMEOUT(window.Tabs()->tabText(1).contains(QStringLiteral("\u25CF")), 60000);
        // The active tab (0) is NOT dirtied and must not gain the marker.
        QVERIFY(!window.Tabs()->tabText(0).contains(QStringLiteral("\u25CF")));

        background->ClearFiltersDirty();
    }

    // `Ctrl+Shift+T` is owned by
    // `actionFollowTail` (`main_window.ui:401`). Any other window
    // action binding the same sequence would trigger Qt's "ambiguous
    // shortcut overload" the moment follow-tail was enabled.

    static void TestCtrlShiftTIsNotStolenFromFollowTail()
    {
        const TestWindow window;
        const QKeySequence followTailKey(QStringLiteral("Ctrl+Shift+T"));
        int owners = 0;
        for (const QAction *action : window.actions())
        {
            if (action != nullptr && action->shortcut() == followTailKey)
            {
                ++owners;
            }
        }
        // Also search descendant actions (menu items live on child
        // menus, not directly on the window's action list).
        for (const QAction *action : window.findChildren<QAction *>())
        {
            if (action != nullptr && action->shortcut() == followTailKey)
            {
                if (action->objectName() != QStringLiteral("actionFollowTail"))
                {
                    QFAIL(qPrintable(
                        QStringLiteral("Non-followTail action `%1` bound Ctrl+Shift+T.").arg(action->objectName())
                    ));
                }
            }
        }
        // Sanity: `actionFollowTail` itself must still own the sequence.
        auto *followTail = window.findChild<QAction *>(QStringLiteral("actionFollowTail"));
        QVERIFY(followTail != nullptr);
        QCOMPARE(followTail->shortcut(), followTailKey);
        Q_UNUSED(owners);
    }

    // `CloseTabAtIndex` must
    // cancel workers BEFORE it mutates `mTabs` so any
    // `presentationChanged` fired by cancel-side effects (see
    // `ClearApplyEmbeddedBundleConfig`) resolves through
    // `TabIndexForSession` against a consistent `mTabs` <->
    // `mTabWidget` mirror -- otherwise the outgoing label writes onto
    // a shifted neighbour tab.
    // A real decompression cancel is not required to verify that
    // after closing a middle
    // tab the remaining labels are stable (no neighbour got the
    // closed tab's label spliced in).

    static void TestClosingMiddleTabDoesNotStompNeighbourLabels()
    {
        TestWindow window;
        QVERIFY(window.Tabs() != nullptr);
        window.Tabs()->AddTab(/*select=*/false); // tab 1
        window.Tabs()->AddTab(/*select=*/false); // tab 2
        QCOMPARE(window.Tabs()->count(), 3);

        // Give each tab a distinct sentinel label via its session's
        // presentation snapshot. Marking dirty flips the label
        // prefix, which is a stable, observable difference across
        // tabs without any file I/O.
        const LogSession *middle = window.Tabs()->SessionAt(1);
        LogSession *tail = window.Tabs()->SessionAt(2);
        QVERIFY(middle != nullptr);
        QVERIFY(tail != nullptr);
        if (middle == nullptr || tail == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*tail);
        // Give the presentationChanged fanout a chance to land.
        QTRY_VERIFY_WITH_TIMEOUT(window.Tabs()->tabText(2).contains(QStringLiteral("\u25CF")), 60000);
        const QString tailLabelBefore = window.Tabs()->tabText(2);

        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 2);
        // The dirty tail tab shifted into index 1 but its label must
        // still be the dirty label -- not the outgoing middle tab's
        // clean "Untitled".
        const QString newIndex1Label = window.Tabs()->tabText(1);
        QVERIFY2(
            newIndex1Label.contains(QStringLiteral("\u25CF")),
            "Neighbour tab lost its dirty marker after middle tab close (cancel-before-erase regression)."
        );
        QCOMPARE(newIndex1Label, tailLabelBefore);
    }

    // Tab-management shortcuts use `Qt::WindowShortcut`, not
    // `Qt::ApplicationShortcut`. Application scope makes identical
    // shortcuts across multiple `MainWindow`s ambiguous the moment
    // the user opens a second window and presses Ctrl+T / Ctrl+W.

    static void TestTabShortcutsUseWindowScope()
    {
        const TestWindow window;
        const std::vector<QString> tabActionNames = {
            QStringLiteral("actionNewTab"),
            QStringLiteral("actionCloseTab"),
            QStringLiteral("actionNextTab"),
            QStringLiteral("actionPreviousTab"),
        };
        for (const QAction *action : window.findChildren<QAction *>())
        {
            if (action == nullptr)
            {
                continue;
            }
            const QString name = action->objectName();
            // Match either by object name or by shortcut text --
            // some code paths assign both.
            const QString ks = action->shortcut().toString(QKeySequence::PortableText);
            const bool isTabAction = ks == QStringLiteral("Ctrl+T") || ks == QStringLiteral("Ctrl+W") ||
                                     ks == QStringLiteral("Ctrl+Tab") || ks == QStringLiteral("Ctrl+Shift+Tab");
            if (!isTabAction)
            {
                continue;
            }
            QVERIFY2(
                action->shortcutContext() == Qt::WindowShortcut,
                qPrintable(QStringLiteral(
                               "Tab action `%1` (%2) must use Qt::WindowShortcut to avoid ambiguity "
                               "across multiple MainWindows."
                )
                               .arg(name, ks))
            );
        }
    }

    // Destructive-open paths (stdin, network, log
    // stream, Recent Sessions) must NOT clobber a tab that has
    // content. They route through `EnsureFreshActiveTab`, which
    // adds a new foreground tab when the active tab is non-empty.
    // Only a truly empty active tab (no source, no rows) is reused.

    static void TestEnsureFreshActiveTabReusesEmptyTab()
    {
        TestWindow window;
        // Fresh window: single Untitled tab, no source, no rows.
        QCOMPARE(window.Tabs()->count(), 1);
        const LogSession *originalSession = window.activeSession();
        QVERIFY(originalSession != nullptr);

        window.Opener()->SelectEmptyTab();

        // No new tab created; the empty tab was reused.
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.activeSession(), originalSession);
    }

    static void TestEnsureFreshActiveTabAddsTabWhenActiveHasSource()
    {
        TestWindow window;
        QCOMPARE(window.Tabs()->count(), 1);
        LogSession *originalSession = window.activeSession();
        QVERIFY(originalSession != nullptr);

        // Simulate a bound source on the active tab (no rows, but
        // `Source().Descriptor().has_value()` is the gate that switches
        // `EnsureFreshActiveTab` from reuse to add).
        loglib::SourceDescriptor src;
        src.kind = loglib::SourceDescriptor::Kind::File;
        src.locators = {{.path = std::string{"/tmp/pretend.log"}, .key = std::string{"/tmp/pretend.log"}}};
        FakeSource(*originalSession).Describe(src);

        window.Opener()->SelectEmptyTab();

        QCOMPARE(window.Tabs()->count(), 2);
        // Newly-added tab is the active one.
        QVERIFY(window.activeSession() != originalSession);
        // Original tab (index 0) is preserved with its bound source.
        QCOMPARE(window.Tabs()->SessionAt(0), originalSession);
        QVERIFY(window.Tabs()->SessionAt(0)->Source().Descriptor().has_value());
    }

    // Two independent static sessions share no mutable state:
    // separate source descriptors, separate simple-mode filter
    // leaves, separate sort state, separate dirty flags. The tab
    // shell must not project one tab's state into another.

    static void TestTwoStaticTabsHaveIndependentSourceState()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }
        QVERIFY(sessionA != sessionB);

        // Distinct locator sets: no dedup key should collide across
        // sessions and no locator should leak.
        loglib::SourceDescriptor srcA;
        srcA.kind = loglib::SourceDescriptor::Kind::File;
        srcA.locators = {
            {.path = std::string{"/tmp/a.log"}, .key = std::string{"/tmp/a.log"}},
            {.path = std::string{"/tmp/a.log.1"}, .key = std::string{"/tmp/a.log.1"}},
        };
        FakeSource(*sessionA).Describe(srcA);

        loglib::SourceDescriptor srcB;
        srcB.kind = loglib::SourceDescriptor::Kind::File;
        srcB.locators = {{.path = std::string{"/tmp/b.log"}, .key = std::string{"/tmp/b.log"}}};
        FakeSource(*sessionB).Describe(srcB);

        QVERIFY(sessionA->Source().Descriptor().has_value());
        QVERIFY(sessionB->Source().Descriptor().has_value());
        QCOMPARE(sessionA->Source().Descriptor()->locators.size(), std::size_t{2});
        QCOMPARE(sessionB->Source().Descriptor()->locators.size(), std::size_t{1});
        QCOMPARE(sessionA->Source().Descriptor()->locators.front().path, std::string{"/tmp/a.log"});
        QCOMPARE(sessionB->Source().Descriptor()->locators.front().path, std::string{"/tmp/b.log"});
    }

    static void TestTwoStaticTabsHaveIndependentDirtyState()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }

        QVERIFY(!sessionA->HasUnsavedChanges());
        QVERIFY(!sessionB->HasUnsavedChanges());

        MakeUnsavedChange(*sessionA);
        QVERIFY(sessionA->HasUnsavedChanges());
        QVERIFY2(!sessionB->HasUnsavedChanges(), "MarkFiltersDirty on session A must not flip session B's dirty flag.");

        MakeUnsavedChange(*sessionB);
        sessionA->ClearFiltersDirty();
        QVERIFY(!sessionA->HasUnsavedChanges());
        QVERIFY2(
            sessionB->HasUnsavedChanges(), "ClearFiltersDirty on session A must not clear session B's dirty flag."
        );
    }

    static void TestTwoStaticTabsHaveIndependentFilters()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }

        sessionA->Filters().Set("leaf-A", {});
        sessionB->Filters().Set("leaf-B", {});

        QCOMPARE(sessionA->Filters().Order().size(), std::size_t{1});
        QCOMPARE(sessionB->Filters().Order().size(), std::size_t{1});
        QCOMPARE(sessionA->Filters().Order().front(), std::string{"leaf-A"});
        QCOMPARE(sessionB->Filters().Order().front(), std::string{"leaf-B"});
        QVERIFY(sessionA->Filters().ById().contains(std::string{"leaf-A"}));
        QVERIFY(!sessionA->Filters().ById().contains(std::string{"leaf-B"}));
        QVERIFY(sessionB->Filters().ById().contains(std::string{"leaf-B"}));
        QVERIFY(!sessionB->Filters().ById().contains(std::string{"leaf-A"}));
    }

    static void TestTwoStaticTabsHaveIndependentModels()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        const LogSession *sessionA = window.Tabs()->SessionAt(0);
        const LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }
        QVERIFY(sessionA->Model() != nullptr);
        QVERIFY(sessionB->Model() != nullptr);
        QVERIFY2(
            sessionA->Model() != sessionB->Model(),
            "Each tab must own a distinct LogModel; sharing one would collapse "
            "rows/columns/streaming across the tab strip."
        );
        QVERIFY2(sessionA->Anchors() != sessionB->Anchors(), "Each tab must own a distinct AnchorManager.");
        QVERIFY2(sessionA->Highlights() != sessionB->Highlights(), "Each tab must own a distinct HighlightRuleSet.");
        QVERIFY2(sessionA->FilterProxy() != sessionB->FilterProxy(), "Each tab must own a distinct LogFilterModel.");
    }

    // Every tab opens its own files, so a cancel in one tab must not stop the other one.

    static void TestCancelInOneTabDoesNotStopTheOther()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString first = WriteGzipJsonl(temp.filePath(QStringLiteral("a.jsonl.gz")), 2000);
        const QString second = WriteGzipJsonl(temp.filePath(QStringLiteral("b.jsonl.gz")), 2000);

        TestWindow window;
        window.Opener()->Open({first}, SessionOpener::Mode::AddToTab);
        window.Tabs()->AddTab();
        window.Opener()->Open({second}, SessionOpener::Mode::AddToTab);
        const LogSession *sessionA = window.Tabs()->SessionAt(0);
        const LogSession *sessionB = window.Tabs()->SessionAt(1);
        QCOMPARE(sessionA->Loader()->OpeningPath(), first);
        QCOMPARE(sessionB->Loader()->OpeningPath(), second);

        sessionA->Loader()->RequestStop();
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
        QTRY_COMPARE_WITH_TIMEOUT(sessionB->Model()->rowCount(), 2000, 60000);
        QCOMPARE(sessionA->Model()->rowCount(), 0);
        QVERIFY(!sessionA->Source().IsActive());
    }

    // A static tab beside a live-tail tab has independent mode,
    // source-waiting latch, streaming display
    // label, and rotation-follow preference. A change on one tab must not project into the
    // sibling.

    static void TestPausingALiveTailUpdatesTheTabLabel()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("live.jsonl")), 5);
        QVERIFY(!path.isEmpty());

        TestWindow window;
        LogModel *model = window.activeSession() != nullptr ? window.activeSession()->Model() : nullptr;
        QVERIFY(model != nullptr);
        if (model == nullptr)
        {
            return;
        }
        window.activeSession()->Loader()->OpenLiveTail(path);
        QTRY_VERIFY_WITH_TIMEOUT(model->IsStreamingActive() && model->rowCount() == 5, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(window.Tabs()->tabText(0).contains(QStringLiteral("Live")), 60000);
        QVERIFY2(!window.activeSession()->HasUnsavedChanges(), "opening a stream is not an unsaved change");

        auto *pauseStream = window.findChild<QAction *>(QStringLiteral("actionPauseStream"));
        QVERIFY(pauseStream != nullptr && pauseStream->isEnabled());
        if (pauseStream == nullptr)
        {
            return;
        }
        pauseStream->setChecked(true);
        QVERIFY(window.Tabs()->tabText(0).contains(QStringLiteral("Paused")));

        pauseStream->setChecked(false);
        QVERIFY(window.Tabs()->tabText(0).contains(QStringLiteral("Live")));

        // Stopping while paused ends the pause too.
        pauseStream->setChecked(true);
        auto *stopStream = window.findChild<QAction *>(QStringLiteral("actionStopStream"));
        QVERIFY(stopStream != nullptr);
        if (stopStream == nullptr)
        {
            return;
        }
        stopStream->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!model->IsStreamingActive(), 60000);
        QCoreApplication::processEvents();
        QVERIFY(!window.Tabs()->tabText(0).contains(QStringLiteral("Paused")));
        QVERIFY(!window.Tabs()->tabText(0).contains(QStringLiteral("Live")));
        QCOMPARE(model->rowCount(), 5);
    }

    static void TestStaticAndLiveTailTabsHaveIndependentModeAndLabel()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *staticSession = window.Tabs()->SessionAt(0);
        LogSession *liveSession = window.Tabs()->SessionAt(1);
        QVERIFY(staticSession != nullptr);
        QVERIFY(liveSession != nullptr);
        if (staticSession == nullptr || liveSession == nullptr)
        {
            return;
        }

        // Both sessions start Idle with an empty streaming label.
        QVERIFY(!staticSession->Source().IsActive());
        QVERIFY(!liveSession->Source().IsActive());
        QVERIFY(staticSession->Source().Name().isEmpty());
        QVERIFY(liveSession->Source().Name().isEmpty());

        FakeSource(*staticSession).StartFile(loglib::SourceDescriptor(), QStringLiteral("static.log"));
        FakeSource(*liveSession).StartStream(QStringLiteral("live.log"));

        QCOMPARE(staticSession->Source().State(), SourceState::Loading);
        QCOMPARE(liveSession->Source().State(), SourceState::Live);
        QCOMPARE(staticSession->Source().Name(), QStringLiteral("static.log"));
        QCOMPARE(liveSession->Source().Name(), QStringLiteral("live.log"));
        QVERIFY(!staticSession->Source().IsLive());
        QVERIFY(liveSession->Source().IsLive());
    }

    static void TestSourceWaitingLatchIsPerTab()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }

        QVERIFY(!sessionA->Source().IsWaiting());
        QVERIFY(!sessionB->Source().IsWaiting());

        FakeSource(*sessionA).SetWaiting(true);
        QVERIFY(sessionA->Source().IsWaiting());
        QVERIFY2(!sessionB->Source().IsWaiting(), "Waiting on tab A must not project onto tab B.");

        FakeSource(*sessionA).SetWaiting(false);
        FakeSource(*sessionB).SetWaiting(true);
        QVERIFY(!sessionA->Source().IsWaiting());
        QVERIFY(sessionB->Source().IsWaiting());
    }

    static void TestTwoLiveTailTabsHaveIndependentIngestState()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *tailA = window.Tabs()->SessionAt(0);
        LogSession *tailB = window.Tabs()->SessionAt(1);
        QVERIFY(tailA != nullptr);
        QVERIFY(tailB != nullptr);
        if (tailA == nullptr || tailB == nullptr)
        {
            return;
        }

        FakeSource(*tailA).StartStream(QStringLiteral("/var/log/a.log"));
        FakeSource(*tailB).StartStream(QStringLiteral("/var/log/b.log"));

        // Distinct rotation-history preferences per session.
        loglib::SourceDescriptor srcA;
        srcA.kind = loglib::SourceDescriptor::Kind::File;
        srcA.locators = {{.path = std::string{"/var/log/a.log"}, .key = std::string{"/var/log/a.log"}}};
        srcA.followRotationSiblings = true;
        FakeSource(*tailA).Describe(srcA);

        loglib::SourceDescriptor srcB;
        srcB.kind = loglib::SourceDescriptor::Kind::File;
        srcB.locators = {{.path = std::string{"/var/log/b.log"}, .key = std::string{"/var/log/b.log"}}};
        srcB.followRotationSiblings = false;
        FakeSource(*tailB).Describe(srcB);

        QVERIFY(tailA->Source().Descriptor().has_value());
        QVERIFY(tailB->Source().Descriptor().has_value());
        QVERIFY(tailA->Source().Descriptor()->followRotationSiblings);
        QVERIFY(!tailB->Source().Descriptor()->followRotationSiblings);
    }

    // Background streaming completion settles the
    // origin tab (mode -> Idle, SourceWaiting -> false, chrome
    // refresh) even when the user has switched to a different
    // tab.

    static void TestBackgroundStreamingFinishedSettlesOriginMode()
    {
        TestWindow window;
        window.Tabs()->AddTab();
        QCOMPARE(window.Tabs()->count(), 2);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }
        // Sanity: after activating the new tab, B is the active
        // session and A is the background one.
        QCOMPARE(window.activeSession(), sessionB);

        // Simulate Session A having an in-flight parse.
        FakeSource(*sessionA).StartOpening();
        FakeSource(*sessionA).SetWaiting(true);
        QCOMPARE(sessionA->Source().State(), SourceState::Loading);
        QVERIFY(sessionA->Source().IsWaiting());

        // Emit the model's streaming-finished signal for the
        // BACKGROUND session. The persistent per-tab connection
        // installed by `InstallPerTabPersistentConnections`
        // routes this into `HandleStreamingFinishedFor(sessionA,
        // Success)` even though `mSession == sessionB`.
        LogModel *modelA = sessionA->Model();
        QVERIFY(modelA != nullptr);
        emit modelA->streamingFinished(StreamingResult::Success);

        // Origin settled.
        QVERIFY(!sessionA->Source().IsActive());
        QVERIFY(!sessionA->Source().IsWaiting());
        // Sibling was not disturbed.
        QVERIFY(!sessionB->Source().IsActive());
        QVERIFY(!sessionB->Source().IsWaiting());
    }

    static void TestBackgroundTabLoadsAllItsFiles()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString first = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 5);
        const QString second = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 7);

        TestWindow window;
        window.Opener()->Open({first, second}, SessionOpener::Mode::AddToTab);
        window.Tabs()->AddTab();
        const LogSession *sessionA = window.Tabs()->SessionAt(0);
        const LogSession *sessionB = window.Tabs()->SessionAt(1);
        QCOMPARE(window.activeSession(), sessionB);

        QTRY_COMPARE_WITH_TIMEOUT(sessionA->Model()->rowCount(), 12, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Source().IsActive(), 60000);
        QCOMPARE(window.activeSession(), sessionB);
        QCOMPARE(sessionB->Model()->rowCount(), 0);
        QVERIFY(!sessionB->Source().IsActive());
    }

    // Closing a tab with a queued follow-up file must not start that file
    // and must not mutate the surviving session or view.

    static void TestClosingTabDoesNotStartQueuedFileOrMutateSurvivor()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString first = WriteGzipJsonl(temp.filePath(QStringLiteral("a.jsonl.gz")), 2000);
        const QString second = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 7);

        TestWindow window;
        window.Opener()->Open({first, second}, SessionOpener::Mode::AddToTab);
        window.Tabs()->AddTab();
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        const LogSessionView *viewB = window.Tabs()->ViewAt(1);
        const bool viewBEnabled = viewB->IsContentEnabled();
        QCOMPARE(sessionA->Loader()->WaitingFiles(), QStringList({first, second}));
        const QSignalSpy started(sessionA->Loader(), &SessionLoader::loadingStarted);

        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.Tabs()->IndexOf(sessionA), -1);
        QCOMPARE(window.activeSession(), sessionB);
        QVERIFY(!sessionA->Loader()->IsOpeningFile());
        QVERIFY(sessionA->Loader()->WaitingFiles().isEmpty());

        QCoreApplication::processEvents();
        QCOMPARE(started.count(), 0);
        QVERIFY(!sessionB->Source().IsActive());
        QCOMPARE(sessionB->Model()->rowCount(), 0);
        QCOMPARE(viewB->IsContentEnabled(), viewBEnabled);
    }

    // Decompression completion origin comes from the watcher that
    // finished, looked up in the hosted-tab registry.

    static void TestACapturedWindowHasTheAutomaticTabTitles()
    {
        TestWindow window;
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }

        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {
            {.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}},
            {.path = std::string{"C:/logs/app.log.1"}, .key = std::string{"C:/logs/app.log.1"}},
        };
        FakeSource(*session).Describe(fileSource);
        const SavedWindow captured = window.CaptureWindow();
        QVERIFY(!captured.tabs.empty());
        QCOMPARE(captured.tabs.front().title, QStringLiteral("app.log + 1 more"));
        QVERIFY(captured.tabs.front().customTitle.isEmpty());
    }

    static void TestACapturedWindowHasTheCustomTabTitle()
    {
        TestWindow window;
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }

        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}}};
        FakeSource(*session).Describe(fileSource);
        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QStringLiteral("Incident 42"));
        QCOMPARE(window.Tabs()->tabText(0), QStringLiteral("Incident 42"));
        QCOMPARE(session->CustomTabLabel(), QStringLiteral("Incident 42"));

        const SavedWindow captured = window.CaptureWindow();
        QVERIFY(!captured.tabs.empty());
        QCOMPARE(captured.tabs.front().customTitle, QStringLiteral("Incident 42"));

        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QString{});
        QCOMPARE(session->CustomTabLabel(), QString{});
        QCOMPARE(window.Tabs()->tabText(0), QStringLiteral("app.log"));
    }

    static void TestARestoredWindowHasTheCustomTabTitle()
    {
        SavedWindow snapshot;
        snapshot.tabs = {
            {.session = {}, .title = QStringLiteral("app.log"), .customTitle = QStringLiteral("Incident 42")},
        };

        TestWindow restored;
        QVERIFY(restored.RestoreWindow(snapshot).isEmpty());
        QCOMPARE(restored.Tabs()->count(), 1);
        QCOMPARE(restored.Tabs()->tabText(0), QStringLiteral("Incident 42"));
        QVERIFY(restored.activeSession() != nullptr);
        QCOMPARE(restored.activeSession()->CustomTabLabel(), QStringLiteral("Incident 42"));
    }

    static void TestNewSessionClearsCustomTabLabel()
    {
        TestWindow window;
        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QStringLiteral("Keep this"));
        QCOMPARE(window.Tabs()->tabText(0), QStringLiteral("Keep this"));
        window.Trigger("actionNewSession");
        QVERIFY(window.activeSession() != nullptr);
        QVERIFY(window.activeSession()->CustomTabLabel().isEmpty());
        QVERIFY(window.Tabs()->tabText(0).startsWith(QStringLiteral("Untitled")));
    }

    static void TestATabIsRenamedInItsPlace()
    {
        TestWindow window;
        QVERIFY(window.Tabs() != nullptr);
        QTabBar *bar = window.Tabs()->tabBar();
        QVERIFY(bar != nullptr);

        window.Trigger("actionRenameTab");
        auto *editor = bar->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        QVERIFY(editor != nullptr);
        QCOMPARE(editor->text(), QStringLiteral("Untitled"));
        editor->setText(QStringLiteral("Renamed"));
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(editor, &enter);
        QTRY_COMPARE(window.Tabs()->tabText(0), QStringLiteral("Renamed"));
        QVERIFY(window.activeSession() != nullptr);
        QCOMPARE(window.activeSession()->CustomTabLabel(), QStringLiteral("Renamed"));
    }

    static void TestOnlyOneTabIsRenamedAtATime()
    {
        TestWindow window;
        window.Tabs()->AddTab();
        QTabBar *const bar = window.Tabs()->tabBar();
        const auto editor = [bar] {
            const QList<QLineEdit *> editors = bar->findChildren<QLineEdit *>(QStringLiteral("tabRenameEditor"));
            return editors.isEmpty() ? nullptr : editors.back();
        };
        window.Trigger("actionRenameTab");
        QLineEdit *const first = editor();
        QVERIFY(first != nullptr);
        first->setText(QStringLiteral("Unfinished"));
        // The same tab keeps its editor, and the text is selected again.
        window.Tabs()->StartRename(1);
        QCOMPARE(editor(), first);
        QCOMPARE(first->selectedText(), QStringLiteral("Unfinished"));

        window.Tabs()->StartRename(0);
        QVERIFY(editor() != first);
        QVERIFY(window.Tabs()->SessionAt(1)->CustomTabLabel().isEmpty());
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QTRY_VERIFY(editor() == nullptr);
    }

    static void TestTabMenuRenamesTheTabUnderThePointer()
    {
        TestWindow window;
        window.Tabs()->AddTab();
        QTabBar *const bar = window.Tabs()->tabBar();
        emit bar->customContextMenuRequested(bar->tabRect(0).center());
        auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu != nullptr);
        menu->setActiveAction(menu->actions().constFirst());
        QTest::keyClick(menu, Qt::Key_Return);
        auto *const editor = bar->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        QVERIFY(editor != nullptr);
        editor->setText(QStringLiteral("First"));
        QTest::keyClick(editor, Qt::Key_Return);
        QCOMPARE(window.Tabs()->SessionAt(0)->CustomTabLabel(), QStringLiteral("First"));
        QVERIFY(window.Tabs()->SessionAt(1)->CustomTabLabel().isEmpty());
    }

    static void TestMessagesOfABackgroundTabWaitForIt()
    {
        TestWindow window;
        LogSession *const background = window.activeSession();
        window.Tabs()->AddTab();
        background->ShowFailure(QStringLiteral("Export Failed"), QStringLiteral("The disk is full."));
        background->ShowStatus(QStringLiteral("Something happened."));
        QVERIFY(TestPrompts().Messages().isEmpty());

        window.Tabs()->setCurrentIndex(0);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QCOMPARE(TestPrompts().Messages().first().title, QStringLiteral("Export Failed"));
        QCOMPARE(TestPrompts().Messages().first().text, QStringLiteral("The disk is full."));
        QCOMPARE(window.statusBar()->currentMessage(), QStringLiteral("Something happened."));

        // They are shown once.
        window.Tabs()->setCurrentIndex(1);
        window.Tabs()->setCurrentIndex(0);
        QCOMPARE(TestPrompts().Messages().size(), 1);
    }

    static void TestTabsThatCannotComeBackAreReported()
    {
        const QTemporaryDir logs;
        const QTemporaryDir sessions;
        QVERIFY(logs.isValid() && sessions.isValid());
        const QString database = sessions.filePath(QStringLiteral("sessions-v1.sqlite"));
        SessionStore store(TestSettings(), database);
        const QString damaged = SaveListedSession(store, {});
        static_cast<void>(SessionDatabase(database).Run(
            QStringLiteral("UPDATE session SET configuration = '{\"columns\": [' WHERE id = ?"), {damaged}
        ));
        SavedWindow saved;
        {
            TestWindow window(nullptr, &store);
            LoadFileIntoActiveTab(window, WriteJsonlFixture(logs.filePath(QStringLiteral("log.jsonl")), 5));
            saved = window.CaptureWindow();
        }
        QCOMPARE(saved.tabs.size(), std::size_t{1});
        saved.tabs.insert(saved.tabs.begin(), {.session = damaged, .title = {}, .customTitle = {}});
        saved.tabs.push_back({.session = QStringLiteral("gone"), .title = {}, .customTitle = {}});

        TestWindow window(nullptr, &store);
        window.ShowRestoreProblems(window.RestoreWindow(saved));
        QCOMPARE(window.Tabs()->count(), 3);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        const RecordingPrompts::Message &message = TestPrompts().Messages().first();
        QCOMPARE(message.title, QStringLiteral("Could Not Restore All Tabs"));
        QVERIFY(message.text.contains(QStringLiteral("Tab 1:")));
        QVERIFY(!message.text.contains(QStringLiteral("Tab 2:")));
        QVERIFY(message.text.contains(QStringLiteral("Tab 3:")));
        // The tab in between is not affected.
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(1)->Model()->rowCount(), 5, 60000);
    }

    // Autosave walks hosted sessions in place. It must not activate
    // tabs or rebind shared docks.

    static void TestTabSwitchPreservesSessionRowsFiltersAndSources()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 200);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 300);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        AddContainsFilter(window, QStringLiteral("1"));

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr && sessionA->Model() != nullptr && sessionA->FilterProxy() != nullptr);
        const int rowsA = sessionA->Model()->rowCount();
        const int filteredA = sessionA->FilterProxy()->rowCount();
        QVERIFY(sessionA->Source().Descriptor().has_value());
        const auto locatorsA = sessionA->Source().Descriptor()->locators;
        QVERIFY(!sessionA->Filters().ById().empty());
        QVERIFY(filteredA < rowsA);

        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);
        AddContainsFilter(window, QStringLiteral("2"));

        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionB != nullptr && sessionB->Model() != nullptr && sessionB->FilterProxy() != nullptr);
        const int rowsB = sessionB->Model()->rowCount();
        const int filteredB = sessionB->FilterProxy()->rowCount();
        QVERIFY(sessionB->Source().Descriptor().has_value());
        const auto locatorsB = sessionB->Source().Descriptor()->locators;
        QVERIFY(!sessionB->Filters().ById().empty());
        QVERIFY(filteredB < rowsB);

        QSignalSpy resetA(sessionA->Model(), &QAbstractItemModel::modelReset);
        QSignalSpy resetB(sessionB->Model(), &QAbstractItemModel::modelReset);
        QSignalSpy streamA(sessionA->Model(), &LogModel::streamingFinished);
        QSignalSpy streamB(sessionB->Model(), &LogModel::streamingFinished);
        QSignalSpy layoutA(sessionA->FilterProxy(), &QAbstractItemModel::layoutAboutToBeChanged);
        QSignalSpy layoutB(sessionB->FilterProxy(), &QAbstractItemModel::layoutAboutToBeChanged);

        window.Tabs()->setCurrentIndex(0);
        window.Tabs()->setCurrentIndex(1);
        window.Tabs()->setCurrentIndex(0);

        QCOMPARE(resetA.count(), 0);
        QCOMPARE(resetB.count(), 0);
        QCOMPARE(streamA.count(), 0);
        QCOMPARE(streamB.count(), 0);
        QCOMPARE(layoutA.count(), 0);
        QCOMPARE(layoutB.count(), 0);
        QCOMPARE(sessionA->Model()->rowCount(), rowsA);
        QCOMPARE(sessionB->Model()->rowCount(), rowsB);
        QCOMPARE(sessionA->FilterProxy()->rowCount(), filteredA);
        QCOMPARE(sessionB->FilterProxy()->rowCount(), filteredB);
        QCOMPARE(sessionA->Source().Descriptor()->locators, locatorsA);
        QCOMPARE(sessionB->Source().Descriptor()->locators, locatorsB);
    }

    static void TestTabSwitchDefersHiddenHistogramRebuild()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("hist-a.jsonl")), 80);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("hist-b.jsonl")), 90);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);

        auto *histogram = window.findChild<HistogramDock *>();
        QVERIFY(histogram != nullptr && histogram->Model() != nullptr);
        histogram->hide();
        QVERIFY(!histogram->isVisible());

        QSignalSpy bucketsChanged(histogram->Model(), &HistogramModel::bucketsChanged);
        window.Tabs()->setCurrentIndex(0);
        QVERIFY(histogram->Model()->IsDeferredBindPending());
        QCOMPARE(bucketsChanged.count(), 0);

        window.Tabs()->setCurrentIndex(1);
        QVERIFY(histogram->Model()->IsDeferredBindPending());
        QCOMPARE(bucketsChanged.count(), 0);
        QCOMPARE(histogram->BoundSession(), window.Tabs()->SessionAt(1));
    }

    static void TestExportingTabKeepsOwnershipAfterSwitch()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 4000);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.Tabs()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.Tabs()->widget(1));
        QVERIFY(viewA != nullptr && viewB != nullptr);

        window.Tabs()->setCurrentIndex(0);
        ExportBundle(*window.activeSession(), temp.filePath(QStringLiteral("a.slvbundle")));
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(!viewA->IsContentEnabled());

        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.activeSession(), sessionB);
        QVERIFY(viewB->IsContentEnabled());
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(!viewA->IsContentEnabled());
        QVERIFY(!viewA->Progress().isHidden());

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);
        QVERIFY(viewA->IsContentEnabled());
        QVERIFY(viewB->IsContentEnabled());
        QVERIFY(viewA->Progress().isHidden());
    }

    static void TestConcurrentExportsLockOnlyTheirOwnViews()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 6000);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 6000);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.Tabs()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.Tabs()->widget(1));
        QVERIFY(viewA != nullptr && viewB != nullptr);

        window.Tabs()->setCurrentIndex(0);
        ExportBundle(*window.activeSession(), temp.filePath(QStringLiteral("a.slvbundle")));
        window.Tabs()->setCurrentIndex(1);
        ExportBundle(*window.activeSession(), temp.filePath(QStringLiteral("b.slvbundle")));

        QVERIFY(sessionA->Exporter()->IsRunning() || sessionB->Exporter()->IsRunning());
        if (sessionA->Exporter()->IsRunning())
        {
            QVERIFY(!viewA->IsContentEnabled());
        }
        if (sessionB->Exporter()->IsRunning())
        {
            QVERIFY(!viewB->IsContentEnabled());
        }
        if (sessionA->Exporter()->IsRunning() && sessionB->Exporter()->IsRunning())
        {
            QVERIFY(!viewA->IsContentEnabled());
            QVERIFY(!viewB->IsContentEnabled());
        }

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning() && !sessionB->Exporter()->IsRunning(), 60000);
        QVERIFY(viewA->IsContentEnabled());
        QVERIFY(viewB->IsContentEnabled());
        QVERIFY(viewA->Progress().isHidden());
        QVERIFY(viewB->Progress().isHidden());
    }

    static void TestConcurrentExportCompletionOrderAThenB()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 200);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8000);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.Tabs()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.Tabs()->widget(1));
        QVERIFY(viewA != nullptr && viewB != nullptr);

        window.Tabs()->setCurrentIndex(0);
        ExportBundle(*window.activeSession(), temp.filePath(QStringLiteral("a.slvbundle")));
        window.Tabs()->setCurrentIndex(1);
        ExportBundle(*window.activeSession(), temp.filePath(QStringLiteral("b.slvbundle")));

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);
        QVERIFY(viewA->IsContentEnabled());
        if (sessionB->Exporter()->IsRunning())
        {
            QVERIFY(!viewB->IsContentEnabled());
        }
        QTRY_VERIFY_WITH_TIMEOUT(!sessionB->Exporter()->IsRunning(), 60000);
        QVERIFY(viewB->IsContentEnabled());
    }

    static void TestConcurrentExportCompletionOrderBThenA()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 8000);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 200);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.Tabs()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.Tabs()->widget(1));
        QVERIFY(viewA != nullptr && viewB != nullptr);

        window.Tabs()->setCurrentIndex(0);
        ExportBundle(*window.activeSession(), temp.filePath(QStringLiteral("a.slvbundle")));
        window.Tabs()->setCurrentIndex(1);
        ExportBundle(*window.activeSession(), temp.filePath(QStringLiteral("b.slvbundle")));

        QTRY_VERIFY_WITH_TIMEOUT(!sessionB->Exporter()->IsRunning(), 60000);
        QVERIFY(viewB->IsContentEnabled());
        if (sessionA->Exporter()->IsRunning())
        {
            QVERIFY(!viewA->IsContentEnabled());
        }
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);
        QVERIFY(viewA->IsContentEnabled());
    }

    static void TestDecompressingTabKeepsOwnershipAfterSwitch()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteGzipJsonl(temp.filePath(QStringLiteral("a.jsonl.gz")), 8000);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        window.Opener()->Open({pathA});
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.Tabs()->widget(0));
        QVERIFY(viewA != nullptr);
        QVERIFY(!viewA->IsContentEnabled());

        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.Tabs()->widget(1));
        QVERIFY(sessionB != nullptr && viewB != nullptr);
        QCOMPARE(window.activeSession(), sessionB);
        QVERIFY(viewB->IsContentEnabled());
        if (sessionA->Loader()->IsOpeningFile())
        {
            QVERIFY(!viewA->IsContentEnabled());
            QVERIFY(!viewA->Progress().isHidden());
        }

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
        QVERIFY(viewA->IsContentEnabled());
        QVERIFY(viewB->IsContentEnabled());
    }

    static void TestNewSessionCancelsDecompressionBeforeModelReset()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString path = WriteGzipJsonl(temp.filePath(QStringLiteral("in-flight.jsonl.gz")), 12000);
        QVERIFY(!path.isEmpty());

        TestWindow window;
        window.Opener()->Open({path});
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        QVERIFY(session->Loader()->IsOpeningFile());

        window.Trigger("actionNewSession");
        QVERIFY(!session->Loader()->IsOpeningFile());
        QVERIFY(session->Model() != nullptr);
        QCOMPARE(session->Model()->rowCount(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!session->Loader()->IsOpeningFile(), 60000);
        QCOMPARE(session->Model()->rowCount(), 0);
    }

    static void TestConcurrentDecompressionLocksOnlyOwnViews()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteGzipJsonl(temp.filePath(QStringLiteral("a.jsonl.gz")), 12000);
        const QString pathB = WriteGzipJsonl(temp.filePath(QStringLiteral("b.jsonl.gz")), 12000);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        window.Opener()->Open({pathA});
        window.Tabs()->AddTab();
        window.Opener()->Open({pathB});

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.Tabs()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.Tabs()->widget(1));
        QVERIFY(viewA != nullptr && viewB != nullptr);

        QVERIFY(sessionA->Loader()->IsOpeningFile() || sessionB->Loader()->IsOpeningFile());
        if (sessionA->Loader()->IsOpeningFile())
        {
            QVERIFY(!viewA->IsContentEnabled());
        }
        if (sessionB->Loader()->IsOpeningFile())
        {
            QVERIFY(!viewB->IsContentEnabled());
        }

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile() && !sessionB->Loader()->IsOpeningFile(), 60000);
        QVERIFY(viewA->IsContentEnabled());
        QVERIFY(viewB->IsContentEnabled());
    }

    static void TestConcurrentStreamCompletionAcrossTabs()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 20000);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 20000);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        window.Opener()->Open({pathA});
        window.Tabs()->AddTab();
        window.Opener()->Open({pathB});

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogModel *modelA = sessionA->Model();
        LogModel *modelB = sessionB->Model();
        QVERIFY(modelA != nullptr && modelB != nullptr);

        QTRY_VERIFY_WITH_TIMEOUT(modelA->rowCount() > 0 && modelB->rowCount() > 0, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!modelA->IsStreamingActive() && !modelB->IsStreamingActive(), 60000);
        QCOMPARE(window.activeSession(), sessionB);
    }

    static void TestBackgroundBundleCompletionDoesNotMutateActiveShellUi()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString bundlePath = WriteBundleFixture(
            temp.filePath(QStringLiteral("origin.slvbundle")), 200, QStringLiteral("bundle-only-token")
        );
        const QString activePath = WriteJsonlFixture(temp.filePath(QStringLiteral("active.jsonl")), 12);
        QVERIFY(!bundlePath.isEmpty());
        QVERIFY(!activePath.isEmpty());

        TestWindow window;
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, activePath);
        AddContainsFilter(window, QStringLiteral("active-tab-only"));

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        QCOMPARE(window.activeSession(), sessionB);

        const QStringList activeFilterTitles = FilterMenuTitles(window);
        QVERIFY2(
            activeFilterTitles.join(QLatin1Char('|')).contains(QStringLiteral("active-tab-only")),
            "The selected tab must own a distinctive Filters menu entry before background completion."
        );
        auto *clearFilters = window.findChild<QAction *>(QStringLiteral("actionClearAllFilters"));
        auto *rotationHistory = window.findChild<QAction *>(QStringLiteral("actionAutoDetectRotationHistory"));
        auto *pauseStream = window.findChild<QAction *>(QStringLiteral("actionPauseStream"));
        auto *streamToolbar = window.findChild<QToolBar *>(QStringLiteral("streamToolbar"));
        auto *parseErrorsDock = window.findChild<QDockWidget *>(QStringLiteral("parseErrorsDock"));
        auto *histogramDock = window.findChild<QDockWidget *>(QStringLiteral("histogramDock"));
        auto *findBar = window.findChild<FindBar *>();
        QVERIFY(clearFilters != nullptr && rotationHistory != nullptr && pauseStream != nullptr);
        QVERIFY(streamToolbar != nullptr && parseErrorsDock != nullptr);
        const bool clearEnabled = clearFilters->isEnabled();
        const bool rotationChecked = rotationHistory->isChecked();
        const bool pauseEnabled = pauseStream->isEnabled();
        const bool streamVisible = streamToolbar->isVisible();
        const bool parseVisible = parseErrorsDock->isVisible();
        const bool histogramVisible = histogramDock != nullptr && histogramDock->isVisible();
        const bool findVisible = findBar != nullptr && findBar->isVisible();
        const QString statusText = window.statusBar()->currentMessage();
        const QString title = window.windowTitle();

        window.Tabs()->setCurrentIndex(0);
        LogModel *originModel = sessionA->Model();
        QVERIFY(originModel != nullptr);
        const QSignalSpy originFinished(originModel, &LogModel::streamingFinished);
        QCOMPARE(window.Opener()->Open({bundlePath}), SessionOpener::Outcome::OpenedLogs);
        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.activeSession(), sessionB);

        QTRY_VERIFY_WITH_TIMEOUT(originFinished.count() >= 1, 60000);
        QVERIFY(originModel->rowCount() > 0);

        QCOMPARE(FilterMenuTitles(window), activeFilterTitles);
        QCOMPARE(clearFilters->isEnabled(), clearEnabled);
        QCOMPARE(rotationHistory->isChecked(), rotationChecked);
        QCOMPARE(pauseStream->isEnabled(), pauseEnabled);
        QCOMPARE(streamToolbar->isVisible(), streamVisible);
        QCOMPARE(parseErrorsDock->isVisible(), parseVisible);
        if (histogramDock != nullptr)
        {
            QCOMPARE(histogramDock->isVisible(), histogramVisible);
        }
        if (findBar != nullptr)
        {
            QCOMPARE(findBar->isVisible(), findVisible);
        }
        QCOMPARE(window.statusBar()->currentMessage(), statusText);
        QCOMPARE(window.windowTitle(), title);
        QCOMPARE(window.activeSession(), sessionB);
        QVERIFY2(
            !FilterMenuTitles(window).join(QLatin1Char('|')).contains(QStringLiteral("bundle-only-token")),
            "Background bundle filters must not appear in the selected tab's Filters menu."
        );

        const QStringList originLeafStrings = FilterStrings(*sessionA);
        const bool originHasBundleFilter =
            originLeafStrings.contains(QStringLiteral("bundle-only-token")) ||
            ExpressionContainsFilterString(sessionA->View().expression, "bundle-only-token");
        QVERIFY2(
            originHasBundleFilter,
            qPrintable(QStringLiteral(
                           "The originating session must still receive the bundle's embedded filters. "
                           "simpleLeaves=[%1] matchAll=%2 dropped=%3 rows=%4"
            )
                           .arg(originLeafStrings.join(QLatin1Char(',')))
                           .arg(loglib::AcceptsEverything(sessionA->View().expression))
                           .arg(TestPrompts().Messages().size())
                           .arg(originModel->rowCount()))
        );
    }

    static void TestBackgroundExportCompletionQueuesStatusOnOrigin()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 4000);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);
        AddContainsFilter(window, QStringLiteral("active-tab-only"));

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        QCOMPARE(window.activeSession(), sessionB);

        const QStringList activeFilterTitles = FilterMenuTitles(window);
        const QString statusText = window.statusBar()->currentMessage();

        window.Tabs()->setCurrentIndex(0);
        ExportBundle(*window.activeSession(), temp.filePath(QStringLiteral("a.slvbundle")));
        QVERIFY(sessionA->Exporter()->IsRunning());
        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.activeSession(), sessionB);
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);

        QCOMPARE(window.activeSession(), sessionB);
        QCOMPARE(FilterMenuTitles(window), activeFilterTitles);
        QCOMPARE(window.statusBar()->currentMessage(), statusText);
        TabNotices &notices = window.Tabs()->Notices();
        QVERIFY2(
            !notices.Of(sessionA->InstanceId()).statusMessage.isEmpty(),
            "A background export completion must wait for the tab that it belongs to."
        );
        QVERIFY(notices.Of(sessionB->InstanceId()).IsEmpty());
    }

    static void TestBackgroundFailureIsRecordedOnOriginatingTab()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString gzipPath = WriteGzipJsonl(temp.filePath(QStringLiteral("corrupt.jsonl.gz")), 8000);
        QVERIFY(!gzipPath.isEmpty());
        QFile gzipFile(gzipPath);
        QVERIFY(gzipFile.open(QIODevice::ReadWrite));
        QVERIFY(gzipFile.resize(24));
        gzipFile.close();

        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8);
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        window.Opener()->Open({gzipPath});
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionB != nullptr);
        QCOMPARE(window.activeSession(), sessionB);

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
        QVERIFY2(
            !sessionA->Loader()->OpenFailures().empty(),
            "A background decompression failure must be recorded on the originating session."
        );
        QVERIFY(sessionB->Loader()->OpenFailures().empty());
        QCOMPARE(sessionB->ParseErrors()->rowCount(), 0);
        QVERIFY(window.Tabs()->Notices().Of(sessionB->InstanceId()).IsEmpty());
    }

    /** The message above the table is not visible in a tab that is not selected, so the tab itself has to say it. */
    static void TestARestoredTabSaysThatItsLogCannotBeOpened()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("missing.jsonl"));
        loglib::LogConfiguration saved;
        saved.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::File,
            .locators = {{.path = path.toStdString(), .key = logapp::PathKeyOf(path)}},
        };

        TestWindow window;
        SessionTabs *const tabs = window.Tabs();
        tabs->AddTab();
        LogSession *const session = tabs->SessionAt(0);
        session->Loader()->OpenSession(saved, {});
        QTRY_VERIFY2_WITH_TIMEOUT(
            tabs->tabText(0).contains(QStringLiteral("Failed")), qPrintable(tabs->tabText(0)), 60000
        );
        session->Loader()->ClearOpenFailures();
        QCOMPARE(tabs->tabText(0), QStringLiteral("missing.jsonl"));
    }

    static void TestAFailureWaitsForItsTabAndMarksIt()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        TestWindow window;
        SessionTabs *const tabs = window.Tabs();
        LogSession *const first = tabs->SessionAt(0);
        tabs->AddTab();

        emit first->failed(QStringLiteral("Export Failed"), QStringLiteral("disk full"));

        QVERIFY(TestPrompts().Messages().isEmpty());
        QVERIFY2(tabs->tabText(0).contains(QStringLiteral("Failed")), qPrintable(tabs->tabText(0)));
        // The only tab with a failure that nobody has seen does not look empty either.
        tabs->RemoveTab(1);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QCOMPARE(TestPrompts().Messages().first().title, QStringLiteral("Export Failed"));
        QVERIFY2(!tabs->tabText(0).contains(QStringLiteral("Failed")), qPrintable(tabs->tabText(0)));

        tabs->AddTab();
        tabs->setCurrentIndex(0);
        tabs->setCurrentIndex(1);
        QCOMPARE(TestPrompts().Messages().size(), 1);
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

        window.findChild<HighlightRulesDialog *>()->Open();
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
        QCOMPARE(window.activeSession(), sessionB);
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
        QCOMPARE(window.activeSession(), sessionB);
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
        QCOMPARE(window.activeSession(), sessionB);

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
        QCOMPARE(window.activeSession(), sessionB);
    }

    static void TestTabChromeExposesOperationTextDirtyAndErrors()
    {
        TestWindow window;
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        FakeSource(*session).StartStream(QStringLiteral("C:/very/long/path/to/application.log"));
        MakeUnsavedChange(*session);
        emit session->Model()->errorCountChanged(3);

        const QString tabText = window.Tabs()->tabText(0);
        QVERIFY(tabText.contains(QStringLiteral("application.log")));
        QVERIFY(tabText.contains(QStringLiteral("Live")));
        QVERIFY(tabText.contains(QStringLiteral("\u25CF")));
        QVERIFY(!window.Tabs()->tabIcon(0).isNull());

        const QString tooltip = window.Tabs()->tabToolTip(0);
        QVERIFY(tooltip.contains(QStringLiteral("C:/very/long/path/to/application.log")));
        QVERIFY(tooltip.contains(QStringLiteral("Live")));
        QVERIFY(tooltip.contains(QStringLiteral("Unsaved changes")));
        QVERIFY(tooltip.contains(QStringLiteral("3")));
    }

    static void TestTabDragReorderMovesHostedSessions()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *first = window.Tabs()->SessionAt(0);
        LogSession *second = window.Tabs()->SessionAt(1);
        QVERIFY(first != nullptr && second != nullptr);
        window.Tabs()->tabBar()->moveTab(0, 1);
        QCOMPARE(window.Tabs()->SessionAt(0), second);
        QCOMPARE(window.Tabs()->SessionAt(1), first);
        QCOMPARE(window.Tabs()->count(), 2);
    }

    static void TestEachDropAreaOpensItsOwnWay()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("drop-a.jsonl")), 4);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("drop-b.jsonl")), 6);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        QVERIFY(window.acceptDrops());

        const LogSession *const first = window.activeSession();
        window.Drop({pathA});
        QTRY_COMPARE_WITH_TIMEOUT(first->Model()->rowCount(), 4, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!first->Source().IsActive(), 60000);
        QCOMPARE(window.Tabs()->count(), 1);

        window.Drop({pathB}, SessionOpener::Mode::AddToTab);
        QTRY_COMPARE_WITH_TIMEOUT(first->Model()->rowCount(), 10, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!first->Source().IsActive(), 60000);
        QCOMPARE(window.Tabs()->count(), 1);

        window.Drop({pathB});
        QCOMPARE(window.Tabs()->count(), 2);
        QVERIFY(window.activeSession() != first);
        QTRY_COMPARE_WITH_TIMEOUT(window.activeSession()->Model()->rowCount(), 6, 60000);
        QCOMPARE(first->Model()->rowCount(), 10);
    }

    static void TestOsFileOpenUsesEnsureFreshActiveTab()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("cli-a.jsonl")), 4);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("cli-b.jsonl")), 7);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        LogSession *busy = window.activeSession();
        QVERIFY(busy != nullptr);

        window.Opener()->SelectEmptyTab();
        QCOMPARE(window.Tabs()->count(), 2);
        QVERIFY(window.activeSession() != busy);

        LogModel *model = window.activeSession()->Model();
        QVERIFY(model != nullptr);
        QSignalSpy spy(model, &LogModel::streamingFinished);
        window.Opener()->OpenFromOutside({pathB});
        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 60000);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0), busy);
        QCOMPARE(model->rowCount(), 7);
    }

    static void TestUnselectedTabProgressCancelStaysAuthoritative()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("export-a.jsonl")), 4000);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("export-b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.Tabs()->widget(0));
        QVERIFY(sessionA != nullptr && viewA != nullptr);

        window.Tabs()->setCurrentIndex(0);
        ExportBundle(*window.activeSession(), temp.filePath(QStringLiteral("cancel-a.slvbundle")));
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(!viewA->Progress().isHidden());
        QVERIFY(viewA->Progress().CancelButton()->isEnabled());

        window.Tabs()->setCurrentIndex(1);
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(!viewA->Progress().isHidden());
        QVERIFY(viewA->Progress().CancelButton()->isEnabled());
        viewA->Progress().CancelButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);
        QVERIFY(viewA->Progress().isHidden());
        QVERIFY(viewA->IsContentEnabled());
    }

    static void TestWorkspaceRestoreRoundTrip()
    {
        SavedState state;
        QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString filePath = WriteJsonlFixture(logs.filePath(QStringLiteral("static.jsonl")), 5);
        const QString tailPath = WriteJsonlFixture(logs.filePath(QStringLiteral("tail.jsonl")), 4);
        QVERIFY(!filePath.isEmpty() && !tailPath.isEmpty());

        SavedWindow captured;
        {
            TestWindow source(nullptr, &state.sessions);
            LoadFileIntoActiveTab(source, filePath);
            source.Tabs()->AddTab();

            source.Tabs()->AddTab();
            source.activeSession()->Loader()->OpenLiveTail(tailPath);
            QTRY_COMPARE_WITH_TIMEOUT(source.activeSession()->Model()->rowCount(), 4, 60000);

            source.Tabs()->AddTab();
            loglib::SourceDescriptor network;
            network.kind = loglib::SourceDescriptor::Kind::NetworkStream;
            network.locators = {{.path = std::string{"tcp://127.0.0.1:0"}, .key = std::string{"tcp://127.0.0.1:0"}}};
            FakeSource(*source.activeSession()).Describe(network);

            source.Tabs()->AddTab();
            loglib::SourceDescriptor stdinSource;
            stdinSource.kind = loglib::SourceDescriptor::Kind::Stdin;
            stdinSource.locators = {{.path = std::string{"<stdin>"}, .key = std::string{"<stdin>"}}};
            FakeSource(*source.activeSession()).Describe(stdinSource);

            source.Tabs()->setCurrentIndex(0);
            SaveTabs(source);
            captured = source.CaptureWindow();
            // The window keeps the sessions that are not in Recent Sessions.
            QVERIFY(state.sessions.SaveWindows({captured}));
        }
        QCOMPARE(captured.tabs.size(), std::size_t{5});
        QVERIFY(!captured.tabs[0].session.isEmpty());
        QVERIFY(captured.tabs[1].session.isEmpty());
        QVERIFY(!captured.tabs[2].session.isEmpty());
        QVERIFY(!captured.tabs[3].session.isEmpty());
        // The other end of standard input is gone, so only the name of such a tab is kept.
        QVERIFY(captured.tabs[4].session.isEmpty());
        captured.tabs.push_back({.session = QStringLiteral("gone"), .title = {}, .customTitle = {}});

        TestWindow restored(nullptr, &state.sessions);
        const QStringList problems = restored.RestoreWindow(captured);
        QVERIFY2(problems.size() == 1, qPrintable(problems.join(QLatin1Char('\n'))));
        QCOMPARE(restored.Tabs()->count(), 6);
        QCOMPARE(restored.Tabs()->currentIndex(), 0);

        LogSession *restoredFile = restored.Tabs()->SessionAt(0);
        QVERIFY(restoredFile != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(restoredFile->Model() != nullptr && restoredFile->Model()->rowCount() > 0, 60000);
        QVERIFY(!restoredFile->Source().IsLive());

        QVERIFY(!restored.Tabs()->SessionAt(1)->Source().Descriptor().has_value());

        LogSession *restoredTail = restored.Tabs()->SessionAt(2);
        QVERIFY(restoredTail != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(restoredTail->Model() != nullptr && restoredTail->Model()->rowCount() > 0, 60000);
        QVERIFY(restoredTail->Source().IsLive());
        QVERIFY(restoredTail->Source().Descriptor().has_value());
        QCOMPARE(restoredTail->Source().Descriptor()->kind, loglib::SourceDescriptor::Kind::File);

        LogSession *restoredNetwork = restored.Tabs()->SessionAt(3);
        QVERIFY(restoredNetwork != nullptr);
        QVERIFY(restoredNetwork->Source().IsNetworkStream());
        QVERIFY(restoredNetwork->Model()->IsStreamingActive());
        QCOMPARE(restoredNetwork->Model()->rowCount(), 0);

        QVERIFY(!restored.Tabs()->SessionAt(4)->Source().Descriptor().has_value());
        QVERIFY(!restored.Tabs()->SessionAt(5)->Source().Descriptor().has_value());
    }

    static void TestClosedWindowReportsItsTabs()
    {
        SavedState state;
        QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString firstPath = WriteJsonlFixture(logs.filePath(QStringLiteral("first.jsonl")), 4);
        const QString secondPath = WriteJsonlFixture(logs.filePath(QStringLiteral("second.jsonl")), 5);
        QVERIFY(!firstPath.isEmpty() && !secondPath.isEmpty());

        TestWindow window(nullptr, &state.sessions);
        LoadFileIntoActiveTab(window, firstPath);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, secondPath);

        const SavedWindow beforeClose = window.CaptureWindow();
        QCOMPARE(beforeClose.tabs.size(), std::size_t{2});
        QVERIFY(!beforeClose.tabs[0].session.isEmpty());
        QVERIFY(!beforeClose.tabs[1].session.isEmpty());

        SavedWindow closed;
        connect(&window, &MainWindow::windowClosed, &window, [&closed](const SavedWindow &snapshot) {
            closed = snapshot;
        });
        QVERIFY(window.close());
        QCoreApplication::processEvents();

        QCOMPARE(closed.tabs.size(), std::size_t{2});
        QCOMPARE(closed.tabs[0].session, beforeClose.tabs[0].session);
        QCOMPARE(closed.tabs[1].session, beforeClose.tabs[1].session);
        // The closed window no longer has them, so it is not saved with them again.
        QVERIFY(window.activeSession()->SessionId().isEmpty());
    }

    static void TestALiveTailContinuesAfterAQuit()
    {
        SavedState state;
        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("tail.jsonl")), 4);
        QVERIFY(!path.isEmpty());

        SavedWindow closed;
        loglib::SessionView view;
        {
            TestWindow window(nullptr, &state.sessions);
            window.activeSession()->Loader()->OpenLiveTail(path);
            LogSession *session = window.activeSession();
            QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 4, 60000);
            window.activeSession()->Filters().Set(
                "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
            );
            view = session->View();
            connect(&window, &MainWindow::windowClosed, &window, [&closed](const SavedWindow &snapshot) {
                closed = snapshot;
            });
            QVERIFY(window.close());
        }
        QCOMPARE(closed.tabs.size(), std::size_t{1});
        QCOMPARE(state.sessions.Recent().size(), 1);
        QCOMPARE(state.sessions.Recent().front().id, closed.tabs[0].session);

        TestWindow restored(nullptr, &state.sessions);
        QVERIFY(restored.RestoreWindow(closed).isEmpty());
        const LogSession *session = restored.activeSession();
        QVERIFY(session->Source().IsLive());
        QCOMPARE(session->View().expression, view.expression);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 4, 60000);

        QVERIFY(AppendText(path, "{\"n\":5}\n"));
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        QCOMPARE(state.sessions.Recent().size(), 1);
    }

    static void TestWorkspaceRestoreRotationFamilyAndSiblingTab()
    {
        SavedState state;
        QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString primary = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 3);
        QVERIFY(!WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl.1")), 2).isEmpty());
        QVERIFY(!WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl.2")), 2).isEmpty());
        const QString sibling = WriteJsonlFixture(logs.filePath(QStringLiteral("other.jsonl")), 4);
        QVERIFY(!primary.isEmpty() && !sibling.isEmpty());

        SavedWindow captured;
        {
            TestWindow source(nullptr, &state.sessions);
            LogModel *primaryModel = source.activeSession() != nullptr ? source.activeSession()->Model() : nullptr;
            QVERIFY(primaryModel != nullptr);
            const QSignalSpy primarySpy(primaryModel, &LogModel::streamingFinished);
            QCOMPARE(source.Opener()->Open({primary}), SessionOpener::Outcome::OpenedLogs);
            QTRY_VERIFY_WITH_TIMEOUT(primarySpy.count() >= 1, 60000);
            LogSession *rotated = source.activeSession();
            QVERIFY(rotated != nullptr);
            QTRY_VERIFY_WITH_TIMEOUT(
                rotated->Source().Descriptor().has_value() && rotated->Source().Descriptor()->locators.size() >= 2, 8000
            );
            QCOMPARE(rotated->Source().Descriptor()->kind, loglib::SourceDescriptor::Kind::File);

            source.Tabs()->AddTab();
            LoadFileIntoActiveTab(source, sibling);

            captured = source.CaptureWindow();
        }
        QCOMPARE(captured.tabs.size(), std::size_t{2});
        QVERIFY(!captured.tabs[0].session.isEmpty());
        QVERIFY(!captured.tabs[1].session.isEmpty());

        TestWindow restored(nullptr, &state.sessions);
        QVERIFY(restored.RestoreWindow(captured).isEmpty());
        QCOMPARE(restored.Tabs()->count(), 2);

        LogSession *restoredRotated = restored.Tabs()->SessionAt(0);
        QVERIFY(restoredRotated != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            restoredRotated->Model() != nullptr && restoredRotated->Model()->rowCount() >= 5, 8000
        );
        QVERIFY(restoredRotated->Source().Descriptor().has_value());
        QVERIFY2(
            restoredRotated->Source().Descriptor()->locators.size() >= 2,
            "restored rotation tab must reopen every companion locator"
        );

        LogSession *restoredSibling = restored.Tabs()->SessionAt(1);
        QVERIFY(restoredSibling != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            restoredSibling->Model() != nullptr && restoredSibling->Model()->rowCount() > 0, 60000
        );
    }

    static void TestWorkspaceRestoreEmptyTabsWithSavedChromeDoesNotCrash()
    {
        SavedWindow window;
        window.activeTab = 2;
        window.tabs = {
            {.session = {}, .title = QStringLiteral("app.log"), .customTitle = {}},
            {.session = {}, .title = QStringLiteral("tcp://127.0.0.1:9000"), .customTitle = {}},
            {.session = {}, .title = QStringLiteral("<stdin>"), .customTitle = {}},
        };

        TestWindow chromeSource;
        auto *histogram = chromeSource.findChild<QDockWidget *>(QStringLiteral("histogramDock"));
        QVERIFY2(histogram != nullptr, "MainWindow must own histogramDock");
        histogram->show();
        window.geometry = chromeSource.saveGeometry();
        window.dockState = chromeSource.saveState();
        QVERIFY(!window.dockState.isEmpty());

        TestWindow restored(nullptr, nullptr, nullptr, MainWindow::ChromeRestore::Deferred);
        QVERIFY(restored.RestoreWindow(window).isEmpty());
        restored.show();
        QCoreApplication::processEvents();
        QCOMPARE(restored.Tabs()->count(), 3);
        QCOMPARE(restored.Tabs()->currentIndex(), 2);
        QCOMPARE(restored.Tabs()->tabText(0), QStringLiteral("app.log"));
        QCOMPARE(restored.Tabs()->tabText(1), QStringLiteral("tcp://127.0.0.1:9000"));
        QCOMPARE(restored.Tabs()->tabText(2), QStringLiteral("<stdin>"));

        TestWindow restoredVisible;
        restoredVisible.show();
        QCoreApplication::processEvents();
        QVERIFY(restoredVisible.RestoreWindow(window).isEmpty());
        QCoreApplication::processEvents();
        QCOMPARE(restoredVisible.Tabs()->count(), 3);
        QCOMPARE(restoredVisible.Tabs()->currentIndex(), 2);
        QCOMPARE(restoredVisible.Tabs()->tabText(0), QStringLiteral("app.log"));
        QCOMPARE(restoredVisible.Tabs()->tabText(1), QStringLiteral("tcp://127.0.0.1:9000"));
        QCOMPARE(restoredVisible.Tabs()->tabText(2), QStringLiteral("<stdin>"));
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

        window.activeSession()->Loader()->OpenLiveTail(path);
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

    /** A tab that is still opening its first file is in use, although it has neither a source nor rows yet. */
    static void TestAStreamDoesNotTakeOverATabThatIsOpeningAFile()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("app.jsonl")), 5);

        TestWindow window;
        const LogSession *session = window.activeSession();
        window.Opener()->Open({path}, SessionOpener::Mode::AddToTab);
        window.Opener()->OpenNetworkStream(
            {.protocol = NetworkStreamDialog::Protocol::Udp, .bindAddress = QStringLiteral("127.0.0.1"), .port = 0},
            1024
        );
        QCOMPARE(window.Tabs()->count(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
    }

    /** The zone of an IPv6 address follows a percent sign, which must not be taken for a placeholder. */
    static void TestAFailedListenerNamesItsAddress()
    {
        TestWindow window;
        window.Opener()->OpenNetworkStream(
            {
                .protocol = NetworkStreamDialog::Protocol::Udp,
                .bindAddress = QStringLiteral("no address%1"),
                .port = 5141,
            },
            1024
        );
        QCOMPARE(window.Tabs()->count(), 1);
        const auto *const label = window.activeSessionView()->findChild<QLabel *>(QStringLiteral("openFailureLabel"));
        QVERIFY(label != nullptr);
        QVERIFY2(
            label->text().startsWith(QStringLiteral("Could not listen on no address%1:5141: ")),
            qPrintable(label->text())
        );
    }

    /** Quitting while files load must save the one that is opening, not only those before and after it. */
    static void TestASessionSavedWhileItLoadsNamesTheFileBeingOpened()
    {
        const QTemporaryDir dir;
        const QTemporaryDir sessionsDir;
        QVERIFY(dir.isValid());
        QVERIFY(sessionsDir.isValid());
        QStringList files;
        for (const QString &name : {QStringLiteral("a.jsonl"), QStringLiteral("b.jsonl"), QStringLiteral("c.jsonl")})
        {
            files.append(WriteJsonlFixture(dir.filePath(name), 5));
        }

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);
        const LogSession *session = window.activeSession();
        std::vector<loglib::SourceLocator> saved;
        const QMetaObject::Connection onFinished =
            connect(session->Model(), &LogModel::streamingFinished, &window, [&] {
                if (saved.empty())
                {
                    QVERIFY(window.activeSession()->SaveSnapshot(SessionStore::Listing::Unchanged));
                    saved = SavedConfiguration(manager, session->SessionId()).source->locators;
                }
            });
        window.Opener()->Open(files, SessionOpener::Mode::AddToTab);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 15, 60000);
        disconnect(onFinished);
        QCOMPARE(saved.size(), std::size_t{3});
    }

    /** The live file still follows when one of its rotated files cannot be opened. */
    static void TestATailStartsAfterItsLastRotatedFileFailed()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("app.log")), 5);
        QVERIFY(!WriteJsonlFixture(dir.filePath(QStringLiteral("app.log.2")), 5).isEmpty());
        QFile unknown(dir.filePath(QStringLiteral("app.log.1")));
        QVERIFY(unknown.open(QIODevice::WriteOnly));
        unknown.write("no format matches this line\nand not this one either\n");
        unknown.close();

        TestWindow window;
        window.activeSession()->Loader()->OpenLiveTail(path);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 10, 10000);
        QVERIFY(session->Source().IsLive());
    }

    /** A failed switch from the rotated files to the live file leaves a finished session, not one that seems busy. */
    static void TestFailedTailAfterRotatedFilesEndsTheSession()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("app.log")), 5);
        QVERIFY(!WriteJsonlFixture(dir.filePath(QStringLiteral("app.log.1")), 5).isEmpty());

        TestWindow window;
        const LogSession *session = window.activeSession();
        window.activeSession()->Loader()->OpenLiveTail(path);
        QCOMPARE(session->Loader()->WaitingFiles().size(), 2);
        // The rotated file is opened first, so the tail finds its file gone.
        QVERIFY(QFile::remove(path));
        QTRY_VERIFY_WITH_TIMEOUT(session->Loader()->WaitingFiles().isEmpty() && !session->Source().IsActive(), 60000);

        QCOMPARE(session->Model()->rowCount(), 5);
        QVERIFY(!session->Source().IsActive());
        QVERIFY(window.findChild<QAction *>(QStringLiteral("actionSaveConfiguration"))->isEnabled());
    }

    /** A tail that cannot be opened must not leave the state of the tail it replaced. */
    static void TestFailedTailDoesNotKeepTheOldStream()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("tail.jsonl")), 5);

        TestWindow window;
        window.activeSession()->Loader()->OpenLiveTail(path);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);

        window.activeSession()->Loader()->OpenLiveTail(dir.filePath(QStringLiteral("missing.jsonl")));
        QVERIFY(!session->Model()->IsStreamingActive());
        QVERIFY(!session->Source().IsActive());
        QVERIFY(!session->Source().Descriptor().has_value());
        QVERIFY(window.findChild<QAction *>(QStringLiteral("actionSaveConfiguration"))->isEnabled());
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
        const LogSession *session = window.activeSession();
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
        QVERIFY(window.activeSession()->Filters().ById().empty());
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
        LogSession *session = window.activeSession();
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
        window.activeSession()->Loader()->OpenLiveTail(path);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 10, 60000);
        loglib::FilterCondition rule;
        rule.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "yes"};
        rule.columnKeys = {"late"};
        window.activeSession()->Filters().Set("late", {.condition = rule});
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
        window.activeSession()->Loader()->OpenLiveTail(path);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 3, 60000);
        loglib::FilterCondition rule;
        rule.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "apple"};
        rule.columnKeys = {"first"};
        window.activeSession()->Filters().Set("id", {.condition = rule});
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

    static void TestBackgroundTailKeepsItsState()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("tail.jsonl")), 5);

        TestWindow window;
        window.activeSession()->Loader()->OpenLiveTail(path);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        window.Tabs()->AddTab();

        QVERIFY(AppendText(path, "{\"n\":5}\nnot json\n{\"n\":6}\n"));
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 7, 60000);
        QCOMPARE(session->StreamingLineCount(), qsizetype{7});
        QCOMPARE(session->StreamingErrorCount(), qsizetype{1});

        emit session->Model()->sourceStatusChanged(loglib::SourceStatus::Waiting);
        QVERIFY(session->Source().IsWaiting());
        QVERIFY(!window.activeSession()->Source().IsWaiting());
        emit session->Model()->sourceStatusChanged(loglib::SourceStatus::Running);
        QVERIFY(!session->Source().IsWaiting());
    }

    static void TestPauseAndFollowBelongToATab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString first = WriteJsonlFixture(dir.filePath(QStringLiteral("first.jsonl")), 5);
        const QString second = WriteJsonlFixture(dir.filePath(QStringLiteral("second.jsonl")), 5);

        TestWindow window;
        auto *pause = window.findChild<QAction *>(QStringLiteral("actionPauseStream"));
        auto *follow = window.findChild<QAction *>(QStringLiteral("actionFollowTail"));
        QVERIFY(pause != nullptr);
        QVERIFY(follow != nullptr);
        window.activeSession()->Loader()->OpenLiveTail(first);
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(0)->Model()->rowCount(), 5, 60000);
        window.Tabs()->AddTab();
        window.activeSession()->Loader()->OpenLiveTail(second);
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(1)->Model()->rowCount(), 5, 60000);

        pause->setChecked(true);
        follow->setChecked(false);
        QVERIFY(window.Tabs()->SessionAt(1)->Model()->Sink()->IsPaused());

        window.Tabs()->setCurrentIndex(0);
        QVERIFY(!window.Tabs()->SessionAt(0)->Model()->Sink()->IsPaused());
        QVERIFY2(!pause->isChecked(), "Pause must show the state of the tab that is shown");
        QVERIFY2(follow->isChecked(), "scrolling away in one tab must not stop following in another");
        QVERIFY(window.Tabs()->ViewAt(0)->TableView()->PendingNewRowsSuppressed());

        window.Tabs()->setCurrentIndex(1);
        QVERIFY(pause->isChecked());
        QVERIFY(!follow->isChecked());
        QVERIFY(!window.Tabs()->ViewAt(1)->TableView()->PendingNewRowsSuppressed());

        // One press must be enough to resume, whichever tab was shown before.
        pause->trigger();
        QVERIFY(!window.Tabs()->SessionAt(1)->Model()->Sink()->IsPaused());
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
            window->activeSession()->Loader()->OpenLiveTail(log);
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
            !windowA.activeSession()->Model()->LevelColumnInfo().WantsIcons(),
            "a new tab must start with the saved setting"
        );
    }

    static void TestRetentionDoesNotTrimFiles()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        constexpr int ROWS = 1200;
        const QString first = WriteJsonlFixture(dir.filePath(QStringLiteral("first.jsonl")), ROWS);
        const QString second = WriteJsonlFixture(dir.filePath(QStringLiteral("second.jsonl")), ROWS);
        TestWindow window;
        const LogSession *session = window.activeSession();
        LogModel *model = session->Model();

        // The model is reset right before the rows of the file arrive.
        bool changedWhileLoading = false;
        const QMetaObject::Connection onReset = connect(model, &LogModel::modelReset, &window, [&] {
            changedWhileLoading = session->Source().State() == SourceState::Loading;
            TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES);
        });
        LoadFileIntoActiveTab(window, first);
        disconnect(onReset);
        QVERIFY(changedWhileLoading);
        QCOMPARE(model->rowCount(), ROWS);

        // The change also reaches the finished tab, and a file added to it later must stay complete.
        TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES + 1);
        window.Opener()->Open({second}, SessionOpener::Mode::AddToTab);
        QTRY_VERIFY_WITH_TIMEOUT(!session->Source().IsActive() && model->rowCount() != ROWS, 60000);
        QCOMPARE(model->rowCount(), 2 * ROWS);
    }

    static void TestRetentionReachesATailThatStillLoadsItsHistory()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("app.log")), 5);
        QVERIFY(!WriteJsonlFixture(dir.filePath(QStringLiteral("app.log.1")), 5).isEmpty());

        TestWindow window;
        const LogSession *session = window.activeSession();
        window.activeSession()->Loader()->OpenLiveTail(path);
        QCOMPARE(session->Loader()->WaitingFiles().size(), 2);

        TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES);
        QTRY_VERIFY_WITH_TIMEOUT(session->Source().IsLive(), 60000);
        QCOMPARE(session->Model()->RetentionCap(), loglib::MIN_RETENTION_LINES);
    }

    static void TestUndoKeepsTheRotatedFilesIfSavingFails()
    {
        const QTemporaryDir dir;
        const QTemporaryDir sessionsDir;
        QVERIFY(dir.isValid());
        QVERIFY(sessionsDir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("app.log")), 5);
        QVERIFY(!WriteJsonlFixture(dir.filePath(QStringLiteral("app.log.1")), 5).isEmpty());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);
        const LogSession *const session = window.activeSession();
        window.Opener()->Open({log});
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 10, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!session->Source().IsActive(), 60000);
        AddContainsFilter(window, QStringLiteral("1"));
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Autosave);

        // Undo saves the session first. When that fails, nothing changes and Undo stays available.
        const SaveBlocker blocker(manager.DatabasePath());
        window.Trigger("actionUndoRotationExpansion");
        QCOMPARE(session->Model()->rowCount(), 10);
        QVERIFY(window.Action("actionUndoRotationExpansion")->isEnabled());
        QCOMPARE(session->Loader()->FilesBeforeRotation(), QStringList{log});
    }

    static void TestAConfigurationWithLogsLeavesATailRunning()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString tail = WriteJsonlFixture(dir.filePath(QStringLiteral("tail.jsonl")), 5);
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 7);
        const QString configuration = dir.filePath(QStringLiteral("view.json"));

        TestWindow window;
        window.activeSession()->Loader()->OpenLiveTail(tail);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        window.activeSession()->SaveToFile(configuration, loglib::SaveScope::Full);
        AddContainsFilter(window, QStringLiteral("1"));

        // The log goes into a tab of its own, so there is nothing to ask and the tail goes on.
        QCOMPARE(window.Opener()->Open({configuration, log}), SessionOpener::Outcome::AppliedConfigurationToLogs);
        QVERIFY(TestPrompts().Questions().isEmpty());
        QCOMPARE(window.Tabs()->count(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(window.activeSession()->Model()->rowCount(), 7, 60000);
        QVERIFY(session->Source().IsLive());
        QCOMPARE(session->Model()->rowCount(), 5);
        QCOMPARE(session->Filters().ById().size(), std::size_t{1});
    }

    static void TestDroppedConfigurationAppliesItsHighlights()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 10);
        const QString configuration = dir.filePath(QStringLiteral("rules.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        LogSession *session = window.activeSession();
        loglib::HighlightRule rule = MakeHighlightRule();
        rule.condition.test = loglib::NumberCondition{.min = 3.0, .max = 3.0};
        loglib::HighlightRule inactive = rule;
        inactive.condition.columnKeys = {"missing"};
        session->SetHighlightRules({rule, inactive});
        session->ApplyPendingHighlightRules();
        window.activeSession()->SaveToFile(configuration, loglib::SaveScope::Full);
        session->SetHighlightRules({});
        session->ApplyPendingHighlightRules();
        QVERIFY(session->Highlights()->Rules().empty());
        window.findChild<HighlightRulesDialog *>()->Open();
        HighlightRulesEditor *editor = window.findChild<HighlightRulesEditor *>();
        QVERIFY(editor != nullptr);
        QVERIFY(editor->Rules().empty());

        QCOMPARE(
            window.Opener()->Open({configuration}, SessionOpener::Mode::AddToTab),
            SessionOpener::Outcome::AppliedConfiguration
        );
        QCOMPARE(session->Highlights()->Rules().size(), std::size_t{2});
        QCOMPARE(session->Highlights()->InactiveCount(), std::size_t{1});
        QVERIFY(session->Highlights()->LastMatchFor(3).has_value());
        QVERIFY(!session->Highlights()->LastMatchFor(4).has_value());
        QVERIFY2(editor->Rules().size() == 2, "the open editor must show the loaded rules");
    }

    /** The parser of a running stream was set up for the current columns, so they cannot be replaced under it. */
    static void TestDroppedConfigurationIsRefusedDuringAStream()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString configuration = dir.filePath(QStringLiteral("columns.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        window.activeSession()->SaveToFile(configuration, loglib::SaveScope::Columns);
        window.Trigger("actionNewSession");
        window.activeSession()->Loader()->OpenLiveTail(log);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        const QSignalSpy resets(session->Model(), &QAbstractItemModel::modelReset);

        QCOMPARE(
            window.Opener()->Open({configuration}, SessionOpener::Mode::AddToTab),
            SessionOpener::Outcome::RejectedWhileReading
        );
        QCOMPARE(resets.count(), 0);
        QVERIFY(session->Source().Descriptor().has_value());
        QVERIFY(session->Source().IsActive());
    }

    /** The choice to leave rotated files out belongs to the tab that opens the file, not to the tab that is shown. */
    static void TestRotationChoiceOfTheOpeningTabIsKept()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);

        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *session = window.activeSession();
        const QSignalSpy finished(session->Model(), &LogModel::streamingFinished);
        window.Opener()->Open({path}, SessionOpener::Mode::NewTab, SessionLoader::RotatedHistory::Off);
        window.Tabs()->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 60000);
        QVERIFY(session->Source().Descriptor().has_value());
        QVERIFY(!session->Source().Descriptor()->followRotationSiblings);
    }

    static void TestColumnsFitTheContentOfABackgroundTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(path, "{\"a\":\"" + QByteArray(60, 'w') + "\",\"b\":1}\n"));

        TestWindow shown;
        LoadFileIntoActiveTab(shown, path);
        const int expected = shown.Tabs()->ViewAt(0)->TableView()->columnWidth(0);

        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        const LogSession *session = window.activeSession();
        const QSignalSpy finished(session->Model(), &LogModel::streamingFinished);
        window.Opener()->Open({path});
        window.Tabs()->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 60000);
        QCOMPARE(window.Tabs()->ViewAt(0)->TableView()->columnWidth(0), expected);
    }

    /** The folder name has letters outside the code page of a Western Windows, and the session file is in it too. */
    static void TestSavedSessionOpensItsLog()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString folder = dir.filePath(QStringLiteral("\u017Eurn\u00E1l & \u65E5\u672C"));
        QVERIFY(QDir().mkpath(folder));
        const QString log = WriteJsonlFixture(QDir(folder).filePath(QStringLiteral("log.jsonl")), 10);
        const QString session = QDir(folder).filePath(QStringLiteral("session.json"));

        TestWindow source;
        LoadFileIntoActiveTab(source, log);
        source.activeSession()->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 3.0, .max = 6.0}}}
        );
        source.Tabs()->ViewAt(0)->TableView()->sortByColumn(0, Qt::DescendingOrder);
        source.activeSession()->SaveToFile(session, loglib::SaveScope::Full);
        QVERIFY(QFile::exists(session));

        TestWindow window;
        QCOMPARE(
            window.Opener()->Open({session}, SessionOpener::Mode::AddToTab), SessionOpener::Outcome::OpenedSession
        );
        QCOMPARE(window.Tabs()->count(), 1);
        const LogSession *opened = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(opened->Model()->rowCount(), 10, 60000);
        QTRY_COMPARE_WITH_TIMEOUT(opened->FilterProxy()->rowCount(), 4, 60000);
        QTRY_COMPARE_WITH_TIMEOUT(opened->FilterProxy()->SortColumn(), 0, 60000);
        QCOMPARE(opened->FilterProxy()->SortOrder(), Qt::DescendingOrder);
    }

    static void TestSavedSessionKeepsTheLogOfABusyTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString first = WriteJsonlFixture(dir.filePath(QStringLiteral("first.jsonl")), 3);
        const QString second = WriteJsonlFixture(dir.filePath(QStringLiteral("second.jsonl")), 5);
        const QString session = dir.filePath(QStringLiteral("session.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, second);
        window.activeSession()->SaveToFile(session, loglib::SaveScope::Full);
        window.activeSession()->Clear();
        LoadFileIntoActiveTab(window, first);

        QCOMPARE(window.Opener()->Open({session}), SessionOpener::Outcome::OpenedSession);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0)->Model()->rowCount(), 3);
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(1)->Model()->rowCount(), 5, 60000);
        QCOMPARE(QFileInfo(LabelsOf(*window.Tabs()->SessionAt(1)).sourceLabel).fileName(), "second.jsonl");
    }

    static void TestLoadingASessionAsksAboutUnsavedChanges()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString path = dir.filePath(QStringLiteral("session.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        window.activeSession()->SaveToFile(path, loglib::SaveScope::Full);
        window.Trigger("actionNewSession");
        LogSession *session = window.activeSession();
        QCOMPARE(session->Model()->columnCount(), 0);
        MakeUnsavedChange(*session);

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.Opener()->LoadConfiguration(path);
        QCOMPARE(session->Model()->columnCount(), 0);
        QVERIFY(session->HasUnsavedChanges());

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        window.Opener()->LoadConfiguration(path);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        QCOMPARE(window.Tabs()->count(), 1);
        QVERIFY(!session->HasUnsavedChanges());
    }

    /** Opening a file on another computer signs in to it, so a session file must not do that without asking. */
    static void TestSessionWithNetworkFilesIsNotOpenedUnasked()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("session.json"));
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "Message", .keys = {"message"}});
        configuration.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::File,
            .locators = {{.path = "//server.invalid/share/log.jsonl", .key = "//server.invalid/share/log.jsonl"}},
        };
        loglib::SaveConfiguration(configuration, logapp::QStringToFsPath(path), loglib::SaveScope::Full);

        TestWindow window;
        // Suppressed dialogs answer with No.
        QCOMPARE(window.Opener()->Open({path}, SessionOpener::Mode::AddToTab), SessionOpener::Outcome::Cancelled);
        window.Opener()->LoadConfiguration(path);
        QCOMPARE(window.activeSession()->Model()->columnCount(), 0);
        QVERIFY(!window.activeSession()->Source().Descriptor().has_value());
    }

    /** The path only looks like one on another computer, so the test needs no network. */
    static void TestNetworkFilesOpenAfterTheQuestionIsAnswered()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
#ifdef Q_OS_WIN
        const QString path = QStringLiteral("//./") + log;
#else
        const QString path = QStringLiteral("/") + log;
#endif
        QVERIFY(QFile::exists(path));
        const QString one = dir.filePath(QStringLiteral("one.json"));
        const QString two = dir.filePath(QStringLiteral("two.json"));
        const loglib::SourceLocator locator{.path = path.toStdString(), .key = path.toStdString()};
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "n", .keys = {"n"}});
        configuration.source =
            loglib::SourceDescriptor{.kind = loglib::SourceDescriptor::Kind::File, .locators = {locator}};
        loglib::SaveConfiguration(configuration, logapp::QStringToFsPath(one), loglib::SaveScope::Full);
        configuration.source->locators.push_back(
            {.path = "//server.invalid/share/log.jsonl", .key = "//server.invalid/share/log.jsonl"}
        );
        loglib::SaveConfiguration(configuration, logapp::QStringToFsPath(two), loglib::SaveScope::Full);

        TestWindow window;
        QCOMPARE(window.Opener()->Open({two}, SessionOpener::Mode::AddToTab), SessionOpener::Outcome::Cancelled);
        QCOMPARE(TestPrompts().Questions().size(), 1);
        const UserPrompts::Question refused = TestPrompts().Questions().constLast();
        QVERIFY(refused.text.contains(QStringLiteral("another computer")));
        QVERIFY(!refused.acceptIsDefault);
        QCOMPARE(refused.explanation, path);
        QVERIFY(refused.details.contains(QStringLiteral("//server.invalid/share/log.jsonl")));
        QCOMPARE(window.activeSession()->Model()->columnCount(), 0);

        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        QCOMPARE(window.Opener()->Open({one}, SessionOpener::Mode::AddToTab), SessionOpener::Outcome::OpenedSession);
        QCOMPARE(TestPrompts().Questions().constLast().explanation, path);
        QTRY_COMPARE_WITH_TIMEOUT(window.activeSession()->Model()->rowCount(), 5, 60000);
    }

    static void TestFilesAreOpenedFromTheMenu()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);

        TestWindow window;
        Trigger(window, "actionOpen");
        QCOMPARE(TestPrompts().FileChoices().size(), 1);
        QVERIFY(!window.activeSession()->Source().Descriptor().has_value());

        TestPrompts().ChooseNext({log});
        Trigger(window, "actionOpen");
        QTRY_COMPARE_WITH_TIMEOUT(window.activeSession()->Model()->rowCount(), 5, 60000);

        // The next choice starts in the folder of the last one.
        Trigger(window, "actionOpenLogStream");
        QCOMPARE(QDir(TestPrompts().FileChoices().constLast().folder), QDir(dir.path()));
        QCOMPARE(window.Tabs()->count(), 1);
    }

    static void TestAStreamFromTheMenuKeepsTheOpenLog()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString followed = WriteJsonlFixture(dir.filePath(QStringLiteral("followed.jsonl")), 3);

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        TestPrompts().ChooseNext({followed});
        Trigger(window, "actionOpenLogStream");
        QCOMPARE(window.Tabs()->count(), 2);
        QVERIFY(window.activeSession()->Source().IsLive());
        QTRY_COMPARE_WITH_TIMEOUT(window.activeSession()->Model()->rowCount(), 3, 60000);
        QCOMPARE(window.Tabs()->SessionAt(0)->Model()->rowCount(), 5);
    }

    static void TestASessionIsSavedAndLoadedFromTheMenu()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString session = dir.filePath(QStringLiteral("session.json"));
        const QString columns = dir.filePath(QStringLiteral("columns.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        MakeUnsavedChange(*window.activeSession());
        Trigger(window, "actionSaveSession");
        QVERIFY2(window.activeSession()->HasUnsavedChanges(), "nothing was saved, because no file was chosen");

        TestPrompts().ChooseNext({session});
        Trigger(window, "actionSaveSession");
        QVERIFY(!window.activeSession()->HasUnsavedChanges());
        TestPrompts().ChooseNext({columns});
        Trigger(window, "actionSaveConfiguration");
        QVERIFY(loglib::LoadConfiguration(logapp::QStringToFsPath(session)).source.has_value());
        QVERIFY(!loglib::LoadConfiguration(logapp::QStringToFsPath(columns)).source.has_value());

        window.Trigger("actionNewSession");
        QCOMPARE(window.activeSession()->Model()->rowCount(), 0);
        TestPrompts().ChooseNext({session});
        Trigger(window, "actionLoadConfiguration");
        QTRY_COMPARE_WITH_TIMEOUT(window.activeSession()->Model()->rowCount(), 5, 60000);
        QVERIFY(TestPrompts().Messages().isEmpty());
    }

    static void TestAFailedSaveIsReportedAndKeepsTheChanges()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("no such folder/session.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        MakeUnsavedChange(*window.activeSession());
        for (const char *action : {"actionSaveSession", "actionSaveConfiguration"})
        {
            TestPrompts().Clear();
            TestPrompts().ChooseNext({path});
            Trigger(window, action);
            QCOMPARE(TestPrompts().Messages().size(), 1);
            QCOMPARE(TestPrompts().Messages().constFirst().severity, UserPrompts::Severity::Warning);
        }
        QVERIFY(window.activeSession()->HasUnsavedChanges());
    }

    /** Standard input cannot be read again, so a file that names it would be useless. */
    static void TestSavingAStandardInputSessionAsksFirst()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("session.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        FakeSource(*window.activeSession())
            .Describe(
                loglib::SourceDescriptor{
                    .kind = loglib::SourceDescriptor::Kind::Stdin,
                    .format = loglib::FormatSpec(),
                    .locators = {{.path = "<stdin>", .key = "<stdin>"}},
                }
            );
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        Trigger(window, "actionSaveSession");
        QCOMPARE(TestPrompts().Questions().size(), 1);
        QVERIFY(TestPrompts().FileChoices().isEmpty());

        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        TestPrompts().ChooseNext({path});
        Trigger(window, "actionSaveSession");
        const loglib::LogConfiguration saved = loglib::LoadConfiguration(logapp::QStringToFsPath(path));
        QCOMPARE(saved.columns.size(), static_cast<std::size_t>(1));
        QVERIFY(!saved.source.has_value());
    }

    static void TestABrokenRecentSessionLeavesTheList()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString database = dir.filePath(QStringLiteral("sessions-v1.sqlite"));
        SessionStore store(TestSettings(), database);
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "n", .keys = {"n"}});
        const QString damaged = SaveListedSession(store, configuration);
        static_cast<void>(SessionDatabase(database).Run(QStringLiteral("UPDATE session SET configuration = '{'")));

        TestWindow window(nullptr, &store);
        window.Opener()->OpenRecent(QStringLiteral("gone"));
        QCOMPARE(TestPrompts().Messages().size(), 1);
        window.Opener()->OpenRecent(damaged);
        QCOMPARE(TestPrompts().Messages().size(), 2);
        QVERIFY(store.Recent().isEmpty());
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.activeSession()->Model()->columnCount(), 0);
    }

    static void TestRowsAndBundlesAreExportedFromTheMenu()
    {
        const QTemporaryDir logs;
        const QTemporaryDir exports;
        QVERIFY(logs.isValid() && exports.isValid());
        const QString rows = exports.filePath(QStringLiteral("rows.jsonl"));
        const QString bundle = exports.filePath(QStringLiteral("all.slvbundle"));

        TestWindow window;
        LoadFileIntoActiveTab(window, WriteJsonlFixture(logs.filePath(QStringLiteral("log.jsonl")), 5));
        const SessionExporter *exporter = window.activeSession()->Exporter();

        AcceptNextDialogWith(rows);
        Trigger(window, "actionExportFilteredRows");
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(rows) && !exporter->IsRunning(), 60000);
        QFile file(rows);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll().count('\n'), 5);

        AcceptNextDialogWith(bundle);
        Trigger(window, "actionExportSessionBundle");
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(bundle) && !exporter->IsRunning(), 60000);
        QVERIFY(TestPrompts().Messages().isEmpty());

        window.Trigger("actionNewSession");
        LoadFileIntoActiveTab(window, bundle);
        QCOMPARE(window.activeSession()->Model()->rowCount(), 5);
    }

    static void TestHiddenColumnsAreExportedOnRequest()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const QString log = folder.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(log, "{\"n\":0,\"msg\":\"a\"}\n"));
        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        const LogSession *const session = window.activeSession();
        window.activeSessionView()->Columns().SetVisible(FindColumnByKeys(*session->Model(), {"msg"}), false);

        for (const bool includeHidden : {false, true})
        {
            // The dialog starts with the choices of the last export.
            TestRemembered().SaveExportChoices(
                {.format = static_cast<int>(loglib::ExportFormat::Csv), .includeHidden = includeHidden}
            );
            const QString path =
                folder.filePath(includeHidden ? QStringLiteral("all.csv") : QStringLiteral("some.csv"));
            AcceptNextDialogWith(path);
            Trigger(window, "actionExportFilteredRows");
            QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path) && !session->Exporter()->IsRunning(), 60000);
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QByteArrayList header = file.readLine().trimmed().split(',');
            QVERIFY(header.contains("n"));
            QCOMPARE(header.contains("msg"), includeHidden);
        }
        TestRemembered().SaveExportChoices({.format = static_cast<int>(loglib::ExportFormat::JsonLines)});
    }

    static void TestAnExportThatCannotStartSaysWhy()
    {
        TestWindow window;
        Trigger(window, "actionExportFilteredRows");
        Trigger(window, "actionExportSessionBundle");
        QCOMPARE(TestPrompts().Messages().size(), 2);
        QVERIFY(TestPrompts().Messages().constLast().text.contains(QStringLiteral("No rows")));
    }

    static void TestDamagedSessionKeepsTheTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString path = dir.filePath(QStringLiteral("session.json"));
        QVERIFY(AppendText(path, "{\"version\": 1, \"columns\": ["));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        LogSession *session = window.activeSession();
        MakeUnsavedChange(*session);

        window.Opener()->LoadConfiguration(path);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QCOMPARE(TestPrompts().Messages().constFirst().severity, UserPrompts::Severity::Warning);
        QVERIFY(TestPrompts().Messages().constFirst().text.contains(QStringLiteral("session.json")));
        QCOMPARE(window.activeSession(), session);
        QCOMPARE(session->Model()->rowCount(), 5);
        QVERIFY(session->HasUnsavedChanges());
    }

    static void TestColumnsAppliedToAnOpenLogKeepItsSource()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString columns = dir.filePath(QStringLiteral("columns.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        window.activeSession()->SaveToFile(columns, loglib::SaveScope::Columns);
        QCOMPARE(
            window.Opener()->Open({columns}, SessionOpener::Mode::AddToTab),
            SessionOpener::Outcome::AppliedConfiguration
        );
        QCOMPARE(window.activeSession()->Model()->rowCount(), 5);
        QVERIFY(loglib::HasLocators(window.activeSession()->Source().Descriptor()));
        QVERIFY(window.windowTitle().contains(QStringLiteral("log.jsonl")));
    }

    /** Filters are not part of a configuration, so writing one must not make the tab look saved. */
    static void TestSavingColumnsLeavesFiltersUnsaved()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        TestWindow window;
        LoadFileIntoActiveTab(window, WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        LogSession *session = window.activeSession();
        window.activeSession()->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0, .max = 2.0}}}
        );
        QVERIFY(session->HasUnsavedChanges());

        window.activeSession()->SaveToFile(dir.filePath(QStringLiteral("columns.json")), loglib::SaveScope::Columns);
        QVERIFY(session->HasUnsavedChanges());
        window.activeSession()->SaveToFile(dir.filePath(QStringLiteral("session.json")), loglib::SaveScope::Full);
        QVERIFY(!session->HasUnsavedChanges());
    }

    static void TestClosingTheChangedTabClearsTheWindowMark()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        MakeUnsavedChange(*window.Tabs()->SessionAt(1));
        QVERIFY(window.isWindowModified());

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 1);
        QVERIFY(!window.isWindowModified());
    }

    static void TestMenusAndTabsShowAmpersands()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(log, "{\"R&D\":\"a & b\"}\n{\"R&D\":\"c\"}\n"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        window.activeSession()->Filters().Set(
            "text",
            {
                .condition = {
                    .columnKeys = {"R&D"},
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "a & b"},
                },
            }
        );
        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QStringLiteral("R&D logs"));

        // Two ampersands in the text show as one.
        QVERIFY(window.Tabs()->tabText(0).contains(QStringLiteral("R&&D logs")));

        const auto texts = [](const QMenu *menu) {
            QStringList result;
            for (const QAction *action : menu->actions())
            {
                result.append(action->text());
            }
            return result;
        };
        const auto *filtersMenu = window.findChild<QMenu *>(QStringLiteral("menuFilters"));
        QVERIFY(filtersMenu != nullptr);
        QVERIFY(texts(filtersMenu).contains(QStringLiteral("a && b")));

        const std::unique_ptr<QMenu> headerMenu(window.findChild<ColumnMenus *>()->CreateHeaderMenu(0));
        QVERIFY(headerMenu != nullptr);
        QVERIFY(texts(headerMenu.get()).contains(QStringLiteral("Hide \"R&&D\"")));
        QVERIFY(texts(headerMenu.get()).contains(QStringLiteral("a && b")));
        for (const QString &text : texts(headerMenu.get()))
        {
            QVERIFY2(!text.contains(QStringLiteral("R&D")), qPrintable(text));
        }
    }

    /** The list has the shortcuts before any menu was opened. */
    static void TestShortcutListHasTheViewMenuFromTheStart()
    {
        const TestWindow window;
        const QList<shortcut_catalog::Group> groups = shortcut_catalog::Build(&window);
        const auto view = std::ranges::find(groups, QStringLiteral("View"), &shortcut_catalog::Group::title);
        QVERIFY(view != groups.end());
        QVERIFY(std::ranges::contains(view->entries, QStringLiteral("Anchors"), &shortcut_catalog::Entry::text));

        const auto anchors = std::ranges::find(groups, QStringLiteral("Anchors"), &shortcut_catalog::Group::title);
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
            const std::optional<AnchorManager::Key> key = window.activeSession()->Model()->Anchors().KeyOf(2);
            QVERIFY(key.has_value());
            window.activeSession()->Anchors()->SetAnchor(*key, 0);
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
        window.activeSession()->Loader()->OpenLiveTail(log);
        QTRY_COMPARE_WITH_TIMEOUT(window.activeSession()->Model()->rowCount(), 5, 60000);
        anchorThirdRow();
    }

    /** The first line of a tail is not the first line of its file, so an anchor would come back on another line. */
    static void TestLiveTailAnchorsAreNotSaved()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString path = dir.filePath(QStringLiteral("session.json"));

        TestWindow window;
        window.activeSession()->Loader()->OpenLiveTail(log);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        const std::optional<AnchorManager::Key> key = session->Model()->Anchors().KeyOf(2);
        QVERIFY(key.has_value());
        session->Anchors()->SetAnchor(*key, 0);

        window.activeSession()->SaveToFile(path, loglib::SaveScope::Full);
        const loglib::LogConfiguration saved = loglib::LoadConfiguration(logapp::QStringToFsPath(path));
        QVERIFY(loglib::HasLocators(saved.source));
        QVERIFY(saved.view.anchors.empty());
        // The anchor stays while the tail is open.
        QCOMPARE(session->Anchors()->Count(), std::size_t{1});

        // Opening the saved session leaves the tail alone.
        QCOMPARE(window.Opener()->Open({path}, SessionOpener::Mode::AddToTab), SessionOpener::Outcome::OpenedSession);
        QCOMPARE(window.Tabs()->count(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(1)->Model()->rowCount(), 5, 60000);
    }

    static void TestFilterEditorAcceptsWithEnter()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(log, "{\"text\":\"a b\",\"n\":1}\n{\"text\":\"c d\",\"n\":2}\n"));
        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        const LogModel &model = *window.activeSession()->Model();
        const int textColumn = FindColumnByKeys(*window.activeSession()->Model(), {"text"});
        const int numberColumn = FindColumnByKeys(*window.activeSession()->Model(), {"n"});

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
        const LogSession *session = window.activeSession();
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
        window.findChild<HighlightRulesDialog *>()->Open();
        auto *const editor = window.findChild<HighlightRulesEditor *>();
        QVERIFY(editor != nullptr);
        editor->findChild<QPushButton *>(QStringLiteral("highlightRuleNew"))->click();
        const auto offered = [editor, &window] {
            const auto *const columns = editor->findChild<QComboBox *>(QStringLiteral("conditionColumn"));
            return columns != nullptr && columns->count() == window.activeSession()->Model()->columnCount();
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
        window.findChild<HighlightRulesDialog *>()->Open();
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
        FilterEditor editor(*window.activeSession()->Model(), QStringLiteral("filter"), Services().theme);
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
        LogModel *model = window.activeSession()->Model();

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

        window.activeSessionView()->Navigator().ExecuteGotoLine(QStringLiteral("99"));
        QVERIFY(!window.statusBar()->currentMessage().isEmpty());
        window.activeSessionView()->Navigator().ExecuteGotoLine(QStringLiteral("2"));
        QCOMPARE(window.statusBar()->currentMessage(), QString());

        const auto now = std::chrono::system_clock::now();
        window.activeSessionView()->Navigator().ExecuteGotoTimestamp(QStringLiteral("nonsense"), now);
        QVERIFY(!window.statusBar()->currentMessage().isEmpty());
        window.activeSessionView()->Navigator().ExecuteGotoTimestamp(QStringLiteral("2026-01-02T03:04:05Z"), now);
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
            window.activeSession()->Filters().Set(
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

    static void TestFileWithoutLogLinesIsReported()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString empty = dir.filePath(QStringLiteral("empty.log"));
        QVERIFY(AppendText(empty, {}));
        TestWindow window;
        const QSignalSpy finished(window.activeSession()->Model(), &LogModel::streamingFinished);
        const auto open = [&window, &finished](const QString &path) {
            window.statusBar()->clearMessage();
            const qsizetype before = finished.count();
            window.Opener()->Open({path}, SessionOpener::Mode::AddToTab);
            QTRY_VERIFY_WITH_TIMEOUT(finished.count() > before, 60000);
        };

        open(empty);
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("empty.log")));
        open(WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        QCOMPARE(window.activeSession()->Model()->rowCount(), 5);
        QVERIFY(!window.statusBar()->currentMessage().contains(QStringLiteral("no log lines")));
        // The rows that are already loaded must not hide that this file added none.
        const QString second = dir.filePath(QStringLiteral("second.log"));
        QVERIFY(AppendText(second, {}));
        open(second);
        QCOMPARE(window.activeSession()->Model()->rowCount(), 5);
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("second.log")));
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

QTEST_MAIN(SessionTabsTest)
#include "session_tabs_test.moc"
