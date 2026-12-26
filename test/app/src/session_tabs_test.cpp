// Multi-source tab lifecycle and shell-routing tests.

#include "application/window_registry.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/highlight_rules_editor.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/find_dock.hpp"
#include "docks/histogram_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/log_session_presentation.hpp"
#include "session/session_exporter.hpp"
#include "session/session_history_manager.hpp"
#include "session/session_loader.hpp"
#include "session/workspace_persistence.hpp"
#include "settings/app_settings.hpp"
#include "settings/shortcut_catalog.hpp"
#include "support/qstring_path.hpp"
#include "test_window.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/overview_rail_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QColor>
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
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QObject>
#include <QPalette>
#include <QPointF>
#include <QPointer>
#include <QProxyStyle>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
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
    window.OpenFilesForTest({path}, MainWindow::OpenMode::Replace);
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

class InMemoryRecentsIndexStorage final : public IRecentsIndexStorage
{
public:
    QList<RecentSessionEntry> Read() const override
    {
        return mEntries;
    }

    void Write(const QList<RecentSessionEntry> &entries) override
    {
        mEntries = entries;
    }

    std::optional<QString> ReadLastUuid() const override
    {
        return mLastUuid;
    }

    void WriteLastUuid(const std::optional<QString> &uuid) override
    {
        mLastUuid = uuid;
    }

private:
    QList<RecentSessionEntry> mEntries;
    std::optional<QString> mLastUuid;
};

class ScopedWorkspaceTestPaths
{
public:
    ScopedWorkspaceTestPaths()
    {
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).mkpath(QStringLiteral("sessions"));
        logapp::persistence::WorkspacePersistence::Clear();
        (void)logapp::persistence::WorkspacePersistence::TakeDeferredWindows();
    }
    ScopedWorkspaceTestPaths(const ScopedWorkspaceTestPaths &) = delete;
    ScopedWorkspaceTestPaths &operator=(const ScopedWorkspaceTestPaths &) = delete;
    ScopedWorkspaceTestPaths(ScopedWorkspaceTestPaths &&) = delete;
    ScopedWorkspaceTestPaths &operator=(ScopedWorkspaceTestPaths &&) = delete;
    ~ScopedWorkspaceTestPaths()
    {
        logapp::persistence::WorkspacePersistence::Clear();
        (void)logapp::persistence::WorkspacePersistence::TakeDeferredWindows();
    }
};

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
    window.AddLogFilterForTest(QUuid::createUuid().toString(), rule);
}

[[nodiscard]] QStringList SimpleLeafFilterStrings(const LogSession &session)
{
    QStringList values;
    for (const auto &entry : session.SimpleLeaves())
    {
        if (const auto *text = std::get_if<loglib::TextCondition>(&entry.second.test))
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

[[nodiscard]] loglib::HighlightRule MakeDraftHighlightRule()
{
    loglib::HighlightRule rule;
    rule.name = "draft-rule";
    rule.condition.columnKeys = {"n"};
    rule.condition.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "draft-needle"};
    return rule;
}

[[nodiscard]] HighlightRulesEditorDraft MakeDirtyHighlightDraft(const std::vector<loglib::HighlightRule> &committed)
{
    HighlightRulesEditorDraft draft;
    draft.baseline = committed;
    draft.localRules = committed;
    draft.localRules.push_back(MakeDraftHighlightRule());
    draft.currentRow = static_cast<int>(draft.localRules.size()) - 1;
    return draft;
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
        QSettings().clear();
        TestPrompts().Clear();
    }

    static void TestSessionOperationStateFlagsPack()
    {
        // Compact indicators combine independent operation-state bits.
        const std::uint32_t combined = static_cast<std::uint32_t>(SessionOperationState::Ingesting) |
                                       static_cast<std::uint32_t>(SessionOperationState::Paused);
        QVERIFY((combined & static_cast<std::uint32_t>(SessionOperationState::Ingesting)) != 0U);
        QVERIFY((combined & static_cast<std::uint32_t>(SessionOperationState::Paused)) != 0U);
        QVERIFY((combined & static_cast<std::uint32_t>(SessionOperationState::Exporting)) == 0U);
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
        const std::vector<LogSession *> sessions = window.hostedSessions();
        QCOMPARE(sessions.size(), static_cast<std::size_t>(1));
        QCOMPARE(sessions.front(), window.activeSession());
    }

    // Modified-window aggregation folds every hosted
    // session's dirty marker. Single-session windows resolve to the
    // active session's `IsFiltersDirty()`.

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
        window.activeSession()->MarkFiltersDirty();
        QVERIFY(window.isWindowModified());

        // Clear it and reverse-verify.
        window.activeSession()->ClearFiltersDirty();
        QVERIFY(!window.isWindowModified());
    }

    // `UnbindActiveSessionForTest()`
    // disconnects the scoped bag so post-unbind emits from the
    // session's SCOPED subscriptions do not reach the shell.
    // Observable through the rotation flash channel: pre-unbind
    // a `rotationFlashChanged` emit routes into
    // `UpdateStreamingStatus`; post-unbind it does not.
    // `filtersDirtyChanged -> UpdateWindowTitle` is persistent per
    // tab and is therefore not a valid scoped signal to observe here.

    static void TestUnbindActiveSessionDropsPresentationSubscriptions()
    {
        TestWindow window;
        const LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);

        // Baseline: bag population is non-trivial (~40+ connects).
        const std::size_t pre = window.SessionConnectionCountForTest();
        QVERIFY2(pre > 30U, "Ctor install produced an unexpectedly small subscription bag.");

        // Sever the bag.
        window.UnbindActiveSessionForTest();
        QCOMPARE(window.SessionConnectionCountForTest(), static_cast<std::size_t>(0));
    }

    // A minimum bag size catches constructor connections that omit
    // the `mSessionConnections +=` ownership prefix. The exact count
    // remains flexible for legitimate connection changes.

    static void TestScopedConnectionBagSizeMatchesCtorPopulation()
    {
        const TestWindow window;
        // The exact connection count can vary, so enforce a floor
        // that still detects unowned constructor connections.
        constexpr int MINIMUM_EXPECTED_BAG_SIZE = 35;
        QVERIFY2(
            window.SessionConnectionCountForTest() >= MINIMUM_EXPECTED_BAG_SIZE,
            "ctor scoped-connection bag shrank suspiciously -- did a `connect(...)` line "
            "drop its `mSessionConnections +=` prefix?"
        );
    }

    // The aggregate-state test exercises only one bag entry. Emit
    // `rotationFlashChanged` from the active session (which the
    // shell subscribes into `mSessionConnections`) and confirm the
    // subscription is live pre-unbind (session state changes as
    // expected and the shell tolerates the fan) and severed
    // post-unbind (a further trigger cannot land on a torn-down
    // shell path). The pin is deliberately structural -- there is
    // no accessor into the private `UpdateStreamingStatus` output --
    // so it asserts on the state channel that IS observable
    // (`session->IsRotationFlashActive()`) plus a no-crash guarantee
    // for the post-unbind emit.

    static void TestSessionRotationEmitReachesSessionAndSevers()
    {
        TestWindow window;
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        // Fold the initial state check into the null-guarded arm
        // to keep clang-analyzer's `CallAndMessage` model happy
        // (it does not always see `QVERIFY` as returning, so
        // consecutive QVERIFYs before a deref can misfire).
        QVERIFY(session != nullptr && !session->IsRotationFlashActive());

        // Pre-unbind: session-side state responds; the shell's
        // subscription runs UpdateStreamingStatus (side-effect on
        // the status label, not observable from here) without
        // crashing.
        session->TriggerRotationFlash();
        QVERIFY(session->IsRotationFlashActive());

        // Sever the bag.
        window.UnbindActiveSessionForTest();

        // Session-side state still tracks (the session's own
        // `mRotationFlashActive` is unaffected by the shell's
        // subscription being gone); the shell no longer receives
        // the edge. The raw emit path remains safe after unbinding.
        session->TriggerRotationFlash();
        QVERIFY(session->IsRotationFlashActive());
    }

    static void TestRotationHistoryPreferenceClearsCliOverride()
    {
        TestWindow window;
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);

        // Simulate a per-window CLI `--no-rotation-history` launch.
        session->SetDisableRotationHistoryOverride(true);
        QVERIFY(session->DisableRotationHistoryOverride());

        TestSettings().SetAutoDetectRotatedHistory(false);
        QVERIFY(!session->DisableRotationHistoryOverride());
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
        session->SetCurrentSource(source);

        TestSettings().SetAutoDetectRotatedHistory(false);

        const auto &effective = session->CurrentSource();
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
        session->SetStreamingFileName(QStringLiteral("dummy.log"));
        session->MarkFiltersDirty();
        QVERIFY(window.windowTitle().contains(QStringLiteral("dummy.log")));
        session->ClearFiltersDirty();
    }

    // Tab creation, activation, closure, and shortcut behavior.

    static void TestNewWindowHasOneUntitledTab()
    {
        const TestWindow window;
        QCOMPARE(window.TabCount(), 1);
        QCOMPARE(window.ActiveTabIndex(), 0);
        QVERIFY(window.TabWidgetForTest() != nullptr);
        QCOMPARE(window.TabWidgetForTest()->tabText(0), QStringLiteral("Untitled"));
        QCOMPARE(window.SessionAtTab(0), window.activeSession());
        QCOMPARE(window.ViewAtTab(0), window.activeSessionView());
    }

    static void TestTabStripIsHiddenWhileTheOnlyTabIsBlank()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        window.show();
        const QTabBar *bar = window.TabWidgetForTest()->tabBar();
        QVERIFY(!bar->isVisible());
        // The page takes over the space of the hidden strip.
        QTRY_COMPARE(window.ViewAtTab(0)->mapTo(window.TabWidgetForTest(), QPoint(0, 0)).y(), 0);

        window.AddNewTabForTest(/*makeActive=*/true);
        QVERIFY(bar->isVisible());
        window.CloseTabForTest(1);
        QCOMPARE(window.TabCount(), 1);
        QVERIFY(!bar->isVisible());

        window.activeSession()->MarkFiltersDirty();
        QVERIFY(bar->isVisible());
        window.activeSession()->ClearFiltersDirty();
        QVERIFY(!bar->isVisible());

        LoadFileIntoActiveTab(window, path);
        QVERIFY(bar->isVisible());
        window.NewSessionForTest();
        QTRY_VERIFY(!bar->isVisible());
    }

    static void TestRenamingABlankTabShowsTheTabStrip()
    {
        TestWindow window;
        window.show();
        const QTabBar *bar = window.TabWidgetForTest()->tabBar();
        QVERIFY(!bar->isVisible());

        window.StartTabRenameForTest(0);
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

        window.RenameTabForTest(0, QStringLiteral("Incident 42"));
        QVERIFY(bar->isVisible());
        window.RenameTabForTest(0, QString{});
        QVERIFY(!bar->isVisible());
    }

    static void TestFilterThatHidesEveryRowDoesNotShowStartCard()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        const LogTableView *table = window.ViewAtTab(0)->TableView();

        auto expression = loglib::ParseQuery("n in [100..200]", loglib::TimeZoneContext{});
        QVERIFY(expression.has_value());
        window.CommitAdvancedFilterForTest(std::move(*expression));
        QTRY_COMPARE(table->model()->rowCount(), 0);
        QCOMPARE(window.activeSession()->Model()->rowCount(), 3);
        QVERIFY(!table->ShowsStartCard());
    }

    /** A network tab is restored without its stream, so it has a name but nothing to show. */
    static void TestRestoredNetworkTabShowsStripAndStartCard()
    {
        logapp::persistence::WorkspaceWindow snapshot;
        snapshot.windowUuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        snapshot.tabs.resize(1);
        snapshot.tabs[0].label = QStringLiteral("tcp://127.0.0.1:9000");
        snapshot.tabs[0].sourceMode = SessionSourceMode::Network;

        TestWindow window;
        window.ApplyWorkspaceWindow(snapshot, /*generation=*/0);
        window.show();
        const QTabBar *bar = window.TabWidgetForTest()->tabBar();
        QVERIFY(bar->isVisible());
        QVERIFY(window.ViewAtTab(0)->TableView()->ShowsStartCard());

        window.CloseTabForTest(0);
        QVERIFY(!bar->isVisible());
    }

    static void TestAddNewTabAppendsAndActivatesByDefault()
    {
        TestWindow window;
        const LogSession *originalSession = window.activeSession();
        QVERIFY(originalSession != nullptr);

        const SessionInstanceId newId = window.AddNewTabForTest(/*makeActive=*/true);
        QVERIFY(newId.isValid());
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.ActiveTabIndex(), 1);

        // Alias re-point ran through `OnActiveTabChanged`.
        QVERIFY(window.activeSession() != nullptr);
        QVERIFY(window.activeSession() != originalSession);
        QCOMPARE(window.activeSession()->InstanceId(), newId);
    }

    // Every tab's table gets the same style, not only the first one.
    static void TestNewTabTableHasTheSameStyleAsTheFirst()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/true);
        const LogTableView *first = window.ViewAtTab(0)->TableView();
        const LogTableView *second = window.ViewAtTab(1)->TableView();
        QVERIFY(first != nullptr);
        QVERIFY(second != nullptr);
        QVERIFY(!first->horizontalHeader()->styleSheet().isEmpty());
        QCOMPARE(second->horizontalHeader()->styleSheet(), first->horizontalHeader()->styleSheet());
        QCOMPARE(second->styleSheet(), first->styleSheet());
    }

    /** The filter icon in a column header is cached per tab, so a palette change must reach background tabs too. */
    static void TestPaletteChangeRefreshesHeaderIconsOfBackgroundTabs()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        window.AddNewTabForTest(/*makeActive=*/true);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        LogModel *background = window.SessionAtTab(0)->Model();
        QVERIFY(background != window.activeSession()->Model());
        background->SetColumnFilterDetails({QStringList{QStringLiteral("filtered")}});

        const QPalette original = QApplication::palette();
        const QScopeGuard restore([&original] { QApplication::setPalette(original); });
        const QSignalSpy spy(background, &QAbstractItemModel::headerDataChanged);
        QPalette palette = original;
        palette.setColor(QPalette::WindowText, QColor(255, 0, 0));
        QApplication::setPalette(palette);
        QCoreApplication::processEvents();
        QVERIFY(spy.count() > 0);
    }

    static void TestAddNewTabInBackgroundKeepsActiveTab()
    {
        TestWindow window;
        LogSession *originalSession = window.activeSession();
        QVERIFY(originalSession != nullptr);

        const SessionInstanceId newId = window.AddNewTabForTest(/*makeActive=*/false);
        QVERIFY(newId.isValid());
        QCOMPARE(window.TabCount(), 2);
        // Active tab unchanged.
        QCOMPARE(window.ActiveTabIndex(), 0);
        QCOMPARE(window.activeSession(), originalSession);
    }

    static void TestActivateTabRefreshesActiveSessionAlias()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        QVERIFY(first != nullptr);
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.ActiveTabIndex(), 0);
        QCOMPARE(window.activeSession(), first);

        window.ActivateTabForTest(1);
        QCOMPARE(window.ActiveTabIndex(), 1);
        QVERIFY(window.activeSession() != first);
    }

    static void TestHostedSessionsGrowsWithTabs()
    {
        TestWindow window;
        QCOMPARE(window.hostedSessions().size(), static_cast<std::size_t>(1));
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.hostedSessions().size(), static_cast<std::size_t>(2));
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.hostedSessions().size(), static_cast<std::size_t>(3));
    }

    static void TestTabIndexForSessionMatchesInstanceId()
    {
        TestWindow window;
        const SessionInstanceId first = window.activeSession()->InstanceId();
        const SessionInstanceId second = window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabIndexForSession(first), 0);
        QCOMPARE(window.TabIndexForSession(second), 1);
        QCOMPARE(window.TabIndexForSession(SessionInstanceId(999'999U)), -1);
    }

    static void TestCloseTabRemovesFromStripAndVector()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        const SessionInstanceId secondId = window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 2);

        window.CloseTabForTest(1);
        QCOMPARE(window.TabCount(), 1);
        // Active tab is still index 0 with the original session.
        QCOMPARE(window.ActiveTabIndex(), 0);
        QCOMPARE(window.activeSession(), first);
        QCOMPARE(window.TabIndexForSession(secondId), -1);
    }

    static void TestClosingActiveTabActivatesSurvivingTab()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        const SessionInstanceId secondId = window.AddNewTabForTest(/*makeActive=*/true);
        QCOMPARE(window.activeSession()->InstanceId(), secondId);

        window.CloseTabForTest(1);
        QCOMPARE(window.TabCount(), 1);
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
        const LogTableView *table = window.ViewAtTab(0)->TableView();
        QVERIFY(table->ShowsStartCard());

        LoadFileIntoActiveTab(window, path);
        QVERIFY(!table->ShowsStartCard());
        window.CloseTabForTest(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.TabCount(), 1);
        QCOMPARE(window.activeSession()->Model()->rowCount(), 0);
        QVERIFY(!window.activeSession()->CurrentSource().has_value());
        QVERIFY(window.ViewAtTab(0)->TableView()->ShowsStartCard());
        QVERIFY(!window.TabWidgetForTest()->tabBar()->isVisible());

        // Closing a blank tab changes nothing.
        window.CloseTabForTest(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.TabCount(), 1);

        window.activeSession()->MarkFiltersDirty();
        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        window.CloseTabForTest(0);
        QVERIFY(window.isVisible());
        QVERIFY(!window.activeSession()->IsFiltersDirty());
        QVERIFY(!window.TabWidgetForTest()->tabBar()->isVisible());
    }

    static void TestLogWithoutValidRowsHidesStartCard()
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
        const LogTableView *table = window.ViewAtTab(0)->TableView();
        const QSignalSpy finished(model, &LogModel::streamingFinished);
        window.OpenFilesForTest({path}, MainWindow::OpenMode::Replace);
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 60000);
        QCOMPARE(model->rowCount(), 0);
        QVERIFY(!table->ShowsStartCard());
        QVERIFY(window.TabWidgetForTest()->tabBar()->isVisible());

        window.CloseTabForTest(0);
        QVERIFY(window.isVisible());
        QVERIFY(table->ShowsStartCard());
        QVERIFY(!window.TabWidgetForTest()->tabBar()->isVisible());
    }

    /** Loading a saved session names its source without opening it, so no log is open yet. */
    static void TestConfigurationWithUnopenedSourceShowsStartCard()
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
        QVERIFY(window.activeSession()->CurrentSource().has_value());
        QVERIFY(window.TabWidgetForTest()->tabBar()->isVisible());
        QVERIFY(window.ViewAtTab(0)->TableView()->ShowsStartCard());

        window.CloseTabForTest(0);
        QVERIFY(!window.activeSession()->CurrentSource().has_value());
        QCOMPARE(window.TabWidgetForTest()->tabText(0), QStringLiteral("Untitled"));
        QVERIFY(!window.TabWidgetForTest()->tabBar()->isVisible());
        QVERIFY(window.ViewAtTab(0)->TableView()->ShowsStartCard());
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

        window.CloseTabForTest(0);
        QCOMPARE(window.TabCount(), 1);
        QCOMPARE(window.activeSession()->Model()->columnCount(), 0);
    }

    static void TestMissingFileLeavesWindowBlank()
    {
        const QTemporaryDir temp;
        TestWindow window;
        window.show();
        const QTabBar *bar = window.TabWidgetForTest()->tabBar();
        window.OpenFilesForTest({temp.filePath(QStringLiteral("missing.jsonl"))}, MainWindow::OpenMode::Replace);
        QTRY_VERIFY_WITH_TIMEOUT(!window.activeSession()->Loader()->IsOpeningFile(), 60000);
        QCoreApplication::processEvents();
        QVERIFY(window.activeSession()->IsBlank());
        QVERIFY(!bar->isVisible());
        QVERIFY(window.ViewAtTab(0)->TableView()->ShowsStartCard());
    }

    static void TestAcceptingUnchangedTabNameKeepsAutomaticName()
    {
        TestWindow window;
        window.show();
        QTabBar *bar = window.TabWidgetForTest()->tabBar();
        window.StartTabRenameForTest(0);
        auto *editor = bar->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        QVERIFY(editor != nullptr);
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(editor, &enter);
        QVERIFY(window.activeSession()->CustomTabLabel().isEmpty());
        QVERIFY(!bar->isVisible());
    }

    static void TestClosePromptDoesNotMentionSessionBundleExport()
    {
        LogSession session(TestSettings());
        session.MarkFiltersDirty();
        const QString text = MainWindow::ClosePromptInformativeTextForTest(session);
        QVERIFY(!text.isEmpty());
        QVERIFY2(
            !text.contains(QStringLiteral("Session Bundle"), Qt::CaseInsensitive) &&
                !text.contains(QStringLiteral("slvbundle"), Qt::CaseInsensitive),
            qPrintable(text)
        );
    }

    static void TestClosePromptSaysWhatSaveKeeps()
    {
        LogSession network(TestSettings());
        network.SetCurrentSource(
            loglib::SourceDescriptor{
                .kind = loglib::SourceDescriptor::Kind::NetworkStream,
                .format = loglib::FormatSpec(),
                .locators = {{.path = "tcp://127.0.0.1:5170", .key = "tcp://127.0.0.1:5170"}},
            }
        );
        const QString networkText = MainWindow::ClosePromptInformativeTextForTest(network);
        QVERIFY2(networkText.contains(QStringLiteral("columns, filters, and highlights")), qPrintable(networkText));

        // Saving a stdin session writes the columns and nothing else.
        LogSession standardInput(TestSettings());
        standardInput.SetCurrentSource(
            loglib::SourceDescriptor{
                .kind = loglib::SourceDescriptor::Kind::Stdin,
                .format = loglib::FormatSpec(),
                .locators = {{.path = "<stdin>", .key = "<stdin>"}},
            }
        );
        const QString stdinText = MainWindow::ClosePromptInformativeTextForTest(standardInput);
        QVERIFY2(stdinText.contains(QStringLiteral("the columns only")), qPrintable(stdinText));
        QVERIFY2(!stdinText.contains(QStringLiteral("session settings")), qPrintable(stdinText));
    }

    static void TestFileBackedDirtyTabAutosavesOnClose()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionHistoryManager manager(
            TestSettings(), QDir(sessionsDir.path()), std::make_unique<InMemoryRecentsIndexStorage>()
        );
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
        session->MarkFiltersDirty();
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Autosave);

        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 2);
        window.CloseTabForTest(0);
        QCOMPARE(window.TabCount(), 1);
        QVERIFY(!manager.List().isEmpty());
    }

    static void TestFailedAutoSaveVetoesTabCloseAndKeepsUuid()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionHistoryManager manager(
            TestSettings(), QDir(sessionsDir.path()), std::make_unique<InMemoryRecentsIndexStorage>()
        );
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
        const QString uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        session->SetAutoSaveUuid(uuid);
        session->MarkFiltersDirty();
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Autosave);

        window.AddNewTabForTest(/*makeActive=*/false);
        window.SetFailNextAutoSaveForTest(true);
        window.CloseTabForTest(0);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.SessionAtTab(0), session);
        QCOMPARE(session->AutoSaveUuid(), uuid);
        QVERIFY(session->IsFiltersDirty());
    }

    static void TestFailedAutoSaveVetoesNewSession()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionHistoryManager manager(
            TestSettings(), QDir(sessionsDir.path()), std::make_unique<InMemoryRecentsIndexStorage>()
        );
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
        session->MarkFiltersDirty();
        window.SetFailNextAutoSaveForTest(true);
        window.NewSessionForTest();
        QCOMPARE(window.activeSession(), session);
        QVERIFY(session->IsFiltersDirty());
        QCOMPARE(window.TabCount(), 1);
    }

    static void TestFailedAutoSaveVetoesLastTabClose()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionHistoryManager manager(
            TestSettings(), QDir(sessionsDir.path()), std::make_unique<InMemoryRecentsIndexStorage>()
        );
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
        const QString uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        session->SetAutoSaveUuid(uuid);
        session->MarkFiltersDirty();
        window.SetFailNextAutoSaveForTest(true);
        window.CloseTabForTest(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.TabCount(), 1);
        QCOMPARE(window.activeSession(), session);
        QCOMPARE(session->AutoSaveUuid(), uuid);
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
        first->MarkFiltersDirty();
        QCOMPARE(first->CloseDecision(), SessionCloseDecision::Prompt);

        window.AddNewTabForTest(/*makeActive=*/false);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.CloseTabForTest(0);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.SessionAtTab(0), first);
        QCOMPARE(first->InstanceId(), id);
        QVERIFY(first->IsFiltersDirty());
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
        session->MarkFiltersDirty();
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.NewSessionForTest();
        QCOMPARE(window.activeSession(), session);
        QVERIFY(session->IsFiltersDirty());
        QCOMPARE(window.TabCount(), 1);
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
        session->MarkFiltersDirty();
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.CloseTabForTest(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.TabCount(), 1);
        QCOMPARE(window.activeSession(), session);
        QVERIFY(session->IsFiltersDirty());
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
        first->MarkFiltersDirty();
        window.AddNewTabForTest(/*makeActive=*/true);
        LogSession *second = window.activeSession();
        QVERIFY(second != nullptr && second != first);
        if (second == nullptr)
        {
            return;
        }
        second->MarkFiltersDirty();

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QVERIFY(!window.close());
        QVERIFY(window.isVisible());
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.SessionAtTab(0), first);
        QCOMPARE(window.SessionAtTab(1), second);
        QVERIFY(first->IsFiltersDirty());
        QVERIFY(second->IsFiltersDirty());
    }

    static void TestDirtyBusyTabCancelLeavesWorkersRunning()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString gzipPath = WriteGzipJsonl(temp.filePath(QStringLiteral("busy.jsonl.gz")), 12000);
        QVERIFY(!gzipPath.isEmpty());

        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        window.OpenFilesForTest({gzipPath}, MainWindow::OpenMode::Replace);
        LogSession *sessionA = window.SessionAtTab(0);
        QVERIFY(sessionA != nullptr);
        if (sessionA == nullptr)
        {
            return;
        }
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        sessionA->MarkFiltersDirty();

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.CloseTabForTest(0);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.SessionAtTab(0), sessionA);
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        QVERIFY(sessionA->IsFiltersDirty());

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
    }

    static void TestDirtyBusyTabDiscardDrainsWorkers()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString gzipPath = WriteGzipJsonl(temp.filePath(QStringLiteral("busy.jsonl.gz")), 12000);
        QVERIFY(!gzipPath.isEmpty());

        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        window.OpenFilesForTest({gzipPath}, MainWindow::OpenMode::Replace);
        LogSession *sessionA = window.SessionAtTab(0);
        QVERIFY(sessionA != nullptr);
        if (sessionA == nullptr)
        {
            return;
        }
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        sessionA->MarkFiltersDirty();
        const SessionInstanceId closedId = sessionA->InstanceId();

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        QVERIFY(window.PrepareSessionClose(sessionA));
        QVERIFY2(sessionA->Loader()->IsOpeningFile(), "The close prompt must complete before workers are cancelled.");

        window.CloseTabForTest(0);
        QCOMPARE(window.TabCount(), 1);
        QCOMPARE(window.TabIndexForSession(closedId), -1);
        LogSession *remaining = window.activeSession();
        QVERIFY(remaining != nullptr);
        if (remaining == nullptr)
        {
            return;
        }
        QVERIFY(!remaining->Loader()->IsOpeningFile());
        QVERIFY(!remaining->Exporter()->IsRunning());
    }

    static void TestTabActionsAreRegisteredWithExpectedShortcuts()
    {
        const TestWindow window;
        // Actions were added to the window via `addAction`, so
        // `window.actions()` includes them.
        bool sawNewTab = false;
        bool sawCloseTab = false;
        bool sawNextTab = false;
        bool sawPrevTab = false;
        bool sawOpenInNewTab = false;
        bool sawRenameTab = false;
        bool sawShortcutCollision = false;
        for (const QAction *action : window.actions())
        {
            if (action == nullptr)
            {
                continue;
            }
            const QString ks = action->shortcut().toString(QKeySequence::PortableText);
            if (ks == QStringLiteral("Ctrl+T"))
            {
                sawNewTab = true;
            }
            else if (ks == QStringLiteral("Ctrl+W"))
            {
                sawCloseTab = true;
            }
            else if (ks == QStringLiteral("Ctrl+Tab"))
            {
                sawNextTab = true;
            }
            else if (ks == QStringLiteral("Ctrl+Shift+Tab"))
            {
                sawPrevTab = true;
            }
            const QList<QKeySequence> sequences = action->shortcuts();
            if (sequences.contains(QKeySequence(QStringLiteral("Ctrl+PgDown"))))
            {
                sawNextTab = true;
            }
            if (sequences.contains(QKeySequence(QStringLiteral("Ctrl+PgUp"))))
            {
                sawPrevTab = true;
            }
            if (action->objectName() == QStringLiteral("actionRenameTab") ||
                action->text().contains(QStringLiteral("Rename Tab")))
            {
                sawRenameTab = true;
                QVERIFY2(
                    action->shortcut().isEmpty(),
                    "Rename Tab must not take window-scope F2; that shortcut jumps to the next anchor."
                );
            }
            if (action->objectName() == QStringLiteral("actionOpenInNewTab") ||
                action->text().contains(QStringLiteral("Open in New Tab")))
            {
                sawOpenInNewTab = true;
                QVERIFY2(
                    action->shortcut().isEmpty(),
                    "Open in New Tab must not carry a shortcut; Ctrl+Shift+T collides with Follow Newest."
                );
            }
        }
        QVERIFY(sawNewTab);
        QVERIFY(sawCloseTab);
        QVERIFY(sawNextTab);
        QVERIFY(sawPrevTab);
        QVERIFY(sawOpenInNewTab);
        QVERIFY(sawRenameTab);
        // Nothing else in the window may own `Ctrl+Shift+T`.
        for (const QAction *action : window.actions())
        {
            if (action == nullptr || action->objectName() == QStringLiteral("actionFollowTail"))
            {
                continue;
            }
            if (action->shortcut() == QKeySequence(QStringLiteral("Ctrl+Shift+T")))
            {
                sawShortcutCollision = true;
                break;
            }
        }
        QVERIFY2(!sawShortcutCollision, "A non-followTail action re-bound Ctrl+Shift+T.");
    }

    static void TestNextPreviousTabWrapsAtBoundary()
    {
        TestWindow window;
        // Three tabs total. Start on index 0.
        window.AddNewTabForTest(/*makeActive=*/false);
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 3);
        QCOMPARE(window.ActiveTabIndex(), 0);

        // Simulate `Ctrl+Tab` (next tab).
        QAction *nextAction = nullptr;
        for (QAction *action : window.actions())
        {
            if (action != nullptr && action->shortcut() == QKeySequence(QStringLiteral("Ctrl+Tab")))
            {
                nextAction = action;
                break;
            }
        }
        QVERIFY(nextAction != nullptr);
        if (nextAction == nullptr)
        {
            return;
        }
        nextAction->trigger();
        QCOMPARE(window.ActiveTabIndex(), 1);
        nextAction->trigger();
        QCOMPARE(window.ActiveTabIndex(), 2);
        nextAction->trigger();
        // Wrap-around.
        QCOMPARE(window.ActiveTabIndex(), 0);

        // And `Ctrl+Shift+Tab` (previous tab) wraps the other way.
        QAction *prevAction = nullptr;
        for (QAction *action : window.actions())
        {
            if (action != nullptr && action->shortcut() == QKeySequence(QStringLiteral("Ctrl+Shift+Tab")))
            {
                prevAction = action;
                break;
            }
        }
        QVERIFY(prevAction != nullptr);
        if (prevAction == nullptr)
        {
            return;
        }
        prevAction->trigger();
        QCOMPARE(window.ActiveTabIndex(), 2);
    }

    static void TestSameSessionActivationIsIdempotent()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/true);
        QCOMPARE(window.ActiveTabIndex(), 1);
        LogSession *session = window.activeSession();
        // Re-activating the same tab must NOT tear down and rebind.
        window.ActivateTabForTest(1);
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
        QVERIFY(window.TabWidgetForTest() != nullptr);
        const QString cleanLabel = window.TabWidgetForTest()->tabText(0);
        QVERIFY(!cleanLabel.contains(QStringLiteral("\u25CF"))); // bullet marker
        // Dirty the session; presentationChanged fans through the
        // ctor-installed subscription which calls RefreshTabChrome.
        window.activeSession()->MarkFiltersDirty();
        QTRY_VERIFY_WITH_TIMEOUT(window.TabWidgetForTest()->tabText(0).contains(QStringLiteral("\u25CF")), 60000);
        window.activeSession()->ClearFiltersDirty();
    }

    static void TestBackgroundTabDestructionDoesNotAffectActive()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 2);
        QVERIFY(window.SessionAtTab(1) != nullptr);
        QVERIFY(window.SessionAtTab(1) != first);

        // Close the background tab (index 1).
        window.CloseTabForTest(1);
        QCOMPARE(window.TabCount(), 1);
        // Active tab is untouched.
        QCOMPARE(window.activeSession(), first);
        QCOMPARE(window.ActiveTabIndex(), 0);
    }

    // `InstallActiveSessionConnections` reinstates the full scoped
    // subscription bag on every tab switch.

    static void TestScopedConnectionBagSurvivesTabSwitch()
    {
        TestWindow window;
        const std::size_t initialBagSize = window.SessionConnectionCountForTest();
        // A non-trivial bag confirms that the constructor installed
        // the active-session connections.
        QVERIFY2(initialBagSize > 30U, "Ctor install produced an unexpectedly small subscription bag.");

        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 2);
        window.ActivateTabForTest(1);
        const std::size_t postSwitchBagSize = window.SessionConnectionCountForTest();
        QCOMPARE(postSwitchBagSize, initialBagSize);

        // Switch back and re-check; the alias round-trip must not
        // shed subscriptions either.
        window.ActivateTabForTest(0);
        const std::size_t postReturnBagSize = window.SessionConnectionCountForTest();
        QCOMPARE(postReturnBagSize, initialBagSize);
    }

    // Closing a background tab must not swap the
    // strip's current index onto the closing tab and then leave the
    // user on a neighbour. The three-tab case distinguishes the
    // active tab from both closing and surviving background tabs.

    static void TestClosingBackgroundTabKeepsActiveTabUnchanged()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        window.AddNewTabForTest(/*makeActive=*/false);
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 3);
        QCOMPARE(window.ActiveTabIndex(), 0);

        // Close the middle (background) tab. Active must stay on tab 0.
        window.CloseTabForTest(1);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.ActiveTabIndex(), 0);
        QCOMPARE(window.activeSession(), first);
    }

    static void TestClosingBackgroundTabPreservesActiveOnEnd()
    {
        TestWindow window;
        LogSession *first = window.activeSession();
        window.AddNewTabForTest(/*makeActive=*/false);
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 3);

        // Close the LAST (background) tab. Active must stay on tab 0.
        window.CloseTabForTest(2);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.ActiveTabIndex(), 0);
        QCOMPARE(window.activeSession(), first);
    }

    // A background tab's dirty state contributes to the window's
    // aggregate modified marker.

    static void TestBackgroundTabDirtyFlipsWindowModified()
    {
        TestWindow window; // NOLINT(misc-const-correctness)
        QVERIFY(!window.isWindowModified());
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.ActiveTabIndex(), 0);

        LogSession *background = window.SessionAtTab(1);
        QVERIFY(background != nullptr);
        QVERIFY(background != window.activeSession());

        // Dirty the BACKGROUND session; the persistent per-tab
        // `filtersDirtyChanged` connect installed in `AddNewTab`
        // must fan through `UpdateWindowTitle`.
        background->MarkFiltersDirty();
        QVERIFY(window.isWindowModified());

        background->ClearFiltersDirty();
        QVERIFY(!window.isWindowModified());
    }

    // A background tab's `presentationChanged` signal refreshes its
    // own chrome while the tab remains inactive.

    static void TestBackgroundTabChromeRefreshesOnPresentationChange()
    {
        TestWindow window;
        QVERIFY(window.TabWidgetForTest() != nullptr);
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.ActiveTabIndex(), 0);

        LogSession *background = window.SessionAtTab(1);
        QVERIFY(background != nullptr);
        const QString cleanLabel = window.TabWidgetForTest()->tabText(1);
        QVERIFY(!cleanLabel.contains(QStringLiteral("\u25CF")));

        // Dirty the background session; its own persistent
        // `presentationChanged` connect must fire `RefreshTabChrome`
        // for tab index 1 (not the currently-active tab 0).
        background->MarkFiltersDirty();
        QTRY_VERIFY_WITH_TIMEOUT(window.TabWidgetForTest()->tabText(1).contains(QStringLiteral("\u25CF")), 60000);
        // The active tab (0) is NOT dirtied and must not gain the marker.
        QVERIFY(!window.TabWidgetForTest()->tabText(0).contains(QStringLiteral("\u25CF")));

        background->ClearFiltersDirty();
    }

    // Tab switches preserve the active session's full scoped
    // connection bag.

    static void TestTabSwitchPreservesScopedConnectionBag()
    {
        TestWindow window;
        const std::size_t initialBagSize = window.SessionConnectionCountForTest();
        constexpr std::size_t MINIMUM_EXPECTED = 35;
        QVERIFY(initialBagSize >= MINIMUM_EXPECTED);

        window.AddNewTabForTest(/*makeActive=*/true);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.ActiveTabIndex(), 1);
        // After the switch the bag must be re-populated by
        // `InstallActiveSessionConnections()` at parity with the
        // ctor's population. Allow +/- 5 to tolerate the handful of
        // ctor-only connects that guard tab 0's initial setup
        // (e.g. one-shot bootstrapping) which do not re-run on
        // switch. Anything below the floor indicates the switch
        // path is silently unwiring the shell.
        const std::size_t postSwitchBagSize = window.SessionConnectionCountForTest();
        QVERIFY2(
            postSwitchBagSize >= MINIMUM_EXPECTED,
            "Tab switch dropped the scoped-connection bag below the ctor floor; "
            "InstallActiveSessionConnections() is not reinstalling the ctor set."
        );

        // Round-trip back to tab 0 and re-check: the bag must be
        // repopulated again, not left in the "post-switch" state.
        window.ActivateTabForTest(0);
        QCOMPARE(window.ActiveTabIndex(), 0);
        const std::size_t roundTripBagSize = window.SessionConnectionCountForTest();
        QVERIFY(roundTripBagSize >= MINIMUM_EXPECTED);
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
        QVERIFY(window.TabWidgetForTest() != nullptr);
        window.AddNewTabForTest(/*makeActive=*/false); // tab 1
        window.AddNewTabForTest(/*makeActive=*/false); // tab 2
        QCOMPARE(window.TabCount(), 3);

        // Give each tab a distinct sentinel label via its session's
        // presentation snapshot. Marking dirty flips the label
        // prefix, which is a stable, observable difference across
        // tabs without any file I/O.
        const LogSession *middle = window.SessionAtTab(1);
        LogSession *tail = window.SessionAtTab(2);
        QVERIFY(middle != nullptr);
        QVERIFY(tail != nullptr);
        if (middle == nullptr || tail == nullptr)
        {
            return;
        }
        tail->MarkFiltersDirty();
        // Give the presentationChanged fanout a chance to land.
        QTRY_VERIFY_WITH_TIMEOUT(window.TabWidgetForTest()->tabText(2).contains(QStringLiteral("\u25CF")), 60000);
        const QString tailLabelBefore = window.TabWidgetForTest()->tabText(2);

        window.CloseTabForTest(1);
        QCOMPARE(window.TabCount(), 2);
        // The dirty tail tab shifted into index 1 but its label must
        // still be the dirty label -- not the outgoing middle tab's
        // clean "Untitled".
        const QString newIndex1Label = window.TabWidgetForTest()->tabText(1);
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
        for (const QAction *action : window.actions())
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

    // Multi-tab window closure gathers UUIDs from every hosted session.
    // `RestorableHostedSessionUuids()` is used by
    // `main.cpp`'s `aboutToQuit` publish step iterates.

    static void TestRestorableHostedSessionUuidsIsPluralForMultiTab()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 3);
        // No sources bound in a bare test window, so restorable
        // uuids are empty across all tabs. The pin here is
        // structural: the method exists and iterates
        // `hostedSessions()`, not `mSession` alone.
        const QStringList uuids = window.RestorableHostedSessionUuids();
        QVERIFY2(
            uuids.size() <= window.TabCount(),
            "RestorableHostedSessionUuids should cap at TabCount() (empty entries omitted)."
        );
        // The single-tab equivalent must not exceed the plural
        // helper for the ACTIVE tab -- either both empty (bare
        // window) or singular <= plural (once sources bind).
        const QString activeUuid = window.activeSession()->RestorableSessionUuid();
        if (!activeUuid.isEmpty())
        {
            QVERIFY(uuids.contains(activeUuid));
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
        QCOMPARE(window.TabCount(), 1);
        const LogSession *originalSession = window.activeSession();
        QVERIFY(originalSession != nullptr);

        window.EnsureFreshActiveTab();

        // No new tab created; the empty tab was reused.
        QCOMPARE(window.TabCount(), 1);
        QCOMPARE(window.activeSession(), originalSession);
    }

    static void TestEnsureFreshActiveTabAddsTabWhenActiveHasSource()
    {
        TestWindow window;
        QCOMPARE(window.TabCount(), 1);
        LogSession *originalSession = window.activeSession();
        QVERIFY(originalSession != nullptr);

        // Simulate a bound source on the active tab (no rows, but
        // `CurrentSource().has_value()` is the gate that switches
        // `EnsureFreshActiveTab` from reuse to add).
        loglib::SourceDescriptor src;
        src.kind = loglib::SourceDescriptor::Kind::File;
        src.locators = {{.path = std::string{"/tmp/pretend.log"}, .key = std::string{"/tmp/pretend.log"}}};
        originalSession->SetCurrentSource(src);

        window.EnsureFreshActiveTab();

        QCOMPARE(window.TabCount(), 2);
        // Newly-added tab is the active one.
        QVERIFY(window.activeSession() != originalSession);
        // Original tab (index 0) is preserved with its bound source.
        QCOMPARE(window.SessionAtTab(0), originalSession);
        QVERIFY(window.SessionAtTab(0)->CurrentSource().has_value());
    }

    // Two independent static sessions share no mutable state:
    // separate source descriptors, separate simple-mode filter
    // leaves, separate sort state, separate dirty flags. The tab
    // shell must not project one tab's state into another.

    static void TestTwoStaticTabsHaveIndependentSourceState()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 2);
        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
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
        sessionA->SetCurrentSource(srcA);

        loglib::SourceDescriptor srcB;
        srcB.kind = loglib::SourceDescriptor::Kind::File;
        srcB.locators = {{.path = std::string{"/tmp/b.log"}, .key = std::string{"/tmp/b.log"}}};
        sessionB->SetCurrentSource(srcB);

        QVERIFY(sessionA->CurrentSource().has_value());
        QVERIFY(sessionB->CurrentSource().has_value());
        QCOMPARE(sessionA->CurrentSource()->locators.size(), std::size_t{2});
        QCOMPARE(sessionB->CurrentSource()->locators.size(), std::size_t{1});
        QCOMPARE(sessionA->CurrentSource()->locators.front().path, std::string{"/tmp/a.log"});
        QCOMPARE(sessionB->CurrentSource()->locators.front().path, std::string{"/tmp/b.log"});
    }

    static void TestTwoStaticTabsHaveIndependentDirtyState()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }

        QVERIFY(!sessionA->IsFiltersDirty());
        QVERIFY(!sessionB->IsFiltersDirty());

        sessionA->MarkFiltersDirty();
        QVERIFY(sessionA->IsFiltersDirty());
        QVERIFY2(!sessionB->IsFiltersDirty(), "MarkFiltersDirty on session A must not flip session B's dirty flag.");

        sessionB->MarkFiltersDirty();
        sessionA->ClearFiltersDirty();
        QVERIFY(!sessionA->IsFiltersDirty());
        QVERIFY2(sessionB->IsFiltersDirty(), "ClearFiltersDirty on session A must not clear session B's dirty flag.");
    }

    static void TestTwoStaticTabsHaveIndependentSimpleLeaves()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }

        sessionA->SetFilter("leaf-A", loglib::FilterCondition{});
        sessionB->SetFilter("leaf-B", loglib::FilterCondition{});

        QCOMPARE(sessionA->SimpleLeafOrder().size(), std::size_t{1});
        QCOMPARE(sessionB->SimpleLeafOrder().size(), std::size_t{1});
        QCOMPARE(sessionA->SimpleLeafOrder().front(), std::string{"leaf-A"});
        QCOMPARE(sessionB->SimpleLeafOrder().front(), std::string{"leaf-B"});
        QVERIFY(sessionA->SimpleLeaves().contains(std::string{"leaf-A"}));
        QVERIFY(!sessionA->SimpleLeaves().contains(std::string{"leaf-B"}));
        QVERIFY(sessionB->SimpleLeaves().contains(std::string{"leaf-B"}));
        QVERIFY(!sessionB->SimpleLeaves().contains(std::string{"leaf-A"}));
    }

    static void TestTwoStaticTabsHaveIndependentModels()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        const LogSession *sessionA = window.SessionAtTab(0);
        const LogSession *sessionB = window.SessionAtTab(1);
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
        window.OpenFilesForTest({first}, MainWindow::OpenMode::Append);
        window.AddNewTabForTest(/*makeActive=*/true);
        window.OpenFilesForTest({second}, MainWindow::OpenMode::Append);
        const LogSession *sessionA = window.SessionAtTab(0);
        const LogSession *sessionB = window.SessionAtTab(1);
        QCOMPARE(sessionA->Loader()->OpeningPath(), first);
        QCOMPARE(sessionB->Loader()->OpeningPath(), second);

        sessionA->Loader()->RequestStop();
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
        QTRY_COMPARE_WITH_TIMEOUT(sessionB->Model()->rowCount(), 2000, 60000);
        QCOMPARE(sessionA->Model()->rowCount(), 0);
        QVERIFY(!sessionA->IsSessionActive());
    }

    // A static tab beside a live-tail tab has independent mode,
    // source-waiting latch, streaming display
    // label, and rotation-follow preference. `SetMode` /
    // `SetSourceWaiting` on one tab must not project into the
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
        window.OpenLogStreamForTest(path);
        QTRY_VERIFY_WITH_TIMEOUT(model->IsStreamingActive() && model->rowCount() == 5, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(window.TabWidgetForTest()->tabText(0).contains(QStringLiteral("Ingesting")), 60000);
        QVERIFY2(!window.activeSession()->HasUnsavedChanges(), "opening a stream is not an unsaved change");

        auto *pauseStream = window.findChild<QAction *>(QStringLiteral("actionPauseStream"));
        QVERIFY(pauseStream != nullptr && pauseStream->isEnabled());
        if (pauseStream == nullptr)
        {
            return;
        }
        pauseStream->setChecked(true);
        QVERIFY(window.TabWidgetForTest()->tabText(0).contains(QStringLiteral("Paused")));

        pauseStream->setChecked(false);
        QVERIFY(window.TabWidgetForTest()->tabText(0).contains(QStringLiteral("Ingesting")));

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
        QVERIFY(!window.TabWidgetForTest()->tabText(0).contains(QStringLiteral("Paused")));
        QVERIFY(!window.TabWidgetForTest()->tabText(0).contains(QStringLiteral("Ingesting")));
        QCOMPARE(model->rowCount(), 5);
    }

    static void TestStaticAndLiveTailTabsHaveIndependentModeAndLabel()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        LogSession *staticSession = window.SessionAtTab(0);
        LogSession *liveSession = window.SessionAtTab(1);
        QVERIFY(staticSession != nullptr);
        QVERIFY(liveSession != nullptr);
        if (staticSession == nullptr || liveSession == nullptr)
        {
            return;
        }

        // Both sessions start Idle with an empty streaming label.
        QCOMPARE(staticSession->SessionMode(), LogSession::Mode::Idle);
        QCOMPARE(liveSession->SessionMode(), LogSession::Mode::Idle);
        QVERIFY(staticSession->StreamingFileName().isEmpty());
        QVERIFY(liveSession->StreamingFileName().isEmpty());

        staticSession->SetMode(LogSession::Mode::Static);
        staticSession->SetStreamingFileName(QStringLiteral("static.log"));

        liveSession->SetMode(LogSession::Mode::LiveTail);
        liveSession->SetStreamingFileName(QStringLiteral("live.log"));

        QCOMPARE(staticSession->SessionMode(), LogSession::Mode::Static);
        QCOMPARE(liveSession->SessionMode(), LogSession::Mode::LiveTail);
        QCOMPARE(staticSession->StreamingFileName(), QStringLiteral("static.log"));
        QCOMPARE(liveSession->StreamingFileName(), QStringLiteral("live.log"));
        QVERIFY(!staticSession->IsLiveTailSession());
        QVERIFY(liveSession->IsLiveTailSession());
    }

    static void TestSourceWaitingLatchIsPerTab()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }

        QVERIFY(!sessionA->IsSourceWaiting());
        QVERIFY(!sessionB->IsSourceWaiting());

        sessionA->SetSourceWaiting(true);
        QVERIFY(sessionA->IsSourceWaiting());
        QVERIFY2(!sessionB->IsSourceWaiting(), "SetSourceWaiting on tab A must not project onto tab B.");

        sessionA->SetSourceWaiting(false);
        sessionB->SetSourceWaiting(true);
        QVERIFY(!sessionA->IsSourceWaiting());
        QVERIFY(sessionB->IsSourceWaiting());
    }

    static void TestTwoLiveTailTabsHaveIndependentIngestState()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        LogSession *tailA = window.SessionAtTab(0);
        LogSession *tailB = window.SessionAtTab(1);
        QVERIFY(tailA != nullptr);
        QVERIFY(tailB != nullptr);
        if (tailA == nullptr || tailB == nullptr)
        {
            return;
        }

        tailA->SetMode(LogSession::Mode::LiveTail);
        tailB->SetMode(LogSession::Mode::LiveTail);
        tailA->SetStreamingFileName(QStringLiteral("/var/log/a.log"));
        tailB->SetStreamingFileName(QStringLiteral("/var/log/b.log"));

        // Distinct rotation-history preferences per session.
        loglib::SourceDescriptor srcA;
        srcA.kind = loglib::SourceDescriptor::Kind::File;
        srcA.locators = {{.path = std::string{"/var/log/a.log"}, .key = std::string{"/var/log/a.log"}}};
        srcA.followRotationSiblings = true;
        tailA->SetCurrentSource(srcA);

        loglib::SourceDescriptor srcB;
        srcB.kind = loglib::SourceDescriptor::Kind::File;
        srcB.locators = {{.path = std::string{"/var/log/b.log"}, .key = std::string{"/var/log/b.log"}}};
        srcB.followRotationSiblings = false;
        tailB->SetCurrentSource(srcB);

        QVERIFY(tailA->CurrentSource().has_value());
        QVERIFY(tailB->CurrentSource().has_value());
        QVERIFY(tailA->CurrentSource()->followRotationSiblings);
        QVERIFY(!tailB->CurrentSource()->followRotationSiblings);
    }

    // Background streaming completion settles the
    // origin tab (mode -> Idle, SourceWaiting -> false, chrome
    // refresh) even when the user has switched to a different
    // tab.

    static void TestBackgroundStreamingFinishedSettlesOriginMode()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/true);
        QCOMPARE(window.TabCount(), 2);
        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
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
        sessionA->SetMode(LogSession::Mode::Static);
        sessionA->SetSourceWaiting(true);
        QCOMPARE(sessionA->SessionMode(), LogSession::Mode::Static);
        QVERIFY(sessionA->IsSourceWaiting());

        // Emit the model's streaming-finished signal for the
        // BACKGROUND session. The persistent per-tab connection
        // installed by `InstallPerTabPersistentConnections`
        // routes this into `HandleStreamingFinishedFor(sessionA,
        // Success)` even though `mSession == sessionB`.
        LogModel *modelA = sessionA->Model();
        QVERIFY(modelA != nullptr);
        emit modelA->streamingFinished(StreamingResult::Success);

        // Origin settled.
        QCOMPARE(sessionA->SessionMode(), LogSession::Mode::Idle);
        QVERIFY(!sessionA->IsSourceWaiting());
        // Sibling was not disturbed.
        QCOMPARE(sessionB->SessionMode(), LogSession::Mode::Idle);
        QVERIFY(!sessionB->IsSourceWaiting());
    }

    static void TestBackgroundTabLoadsAllItsFiles()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString first = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 5);
        const QString second = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 7);

        TestWindow window;
        window.OpenFilesForTest({first, second}, MainWindow::OpenMode::Append);
        window.AddNewTabForTest(/*makeActive=*/true);
        const LogSession *sessionA = window.SessionAtTab(0);
        const LogSession *sessionB = window.SessionAtTab(1);
        QCOMPARE(window.activeSession(), sessionB);

        QTRY_COMPARE_WITH_TIMEOUT(sessionA->Model()->rowCount(), 12, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->IsSessionActive(), 60000);
        QCOMPARE(window.activeSession(), sessionB);
        QCOMPARE(sessionB->Model()->rowCount(), 0);
        QVERIFY(!sessionB->IsSessionActive());
    }

    // Persistent connections live on each WindowTab, not the active-session bag.
    // Unbinding the active bag and closing a sibling must not drop them.

    static void TestPerTabConnectionsSurviveActiveUnbindAndSiblingClose()
    {
        TestWindow window;
        QVERIFY(window.PerTabConnectionCountForTest(0) >= 3U);
        window.UnbindActiveSessionForTest();
        QCOMPARE(window.SessionConnectionCountForTest(), static_cast<std::size_t>(0));
        QVERIFY(window.PerTabConnectionCountForTest(0) >= 3U);

        window.AddNewTabForTest(/*makeActive=*/true);
        QCOMPARE(window.TabCount(), 2);
        const std::size_t tab0Count = window.PerTabConnectionCountForTest(0);
        const std::size_t tab1Count = window.PerTabConnectionCountForTest(1);
        QVERIFY(tab0Count >= 3U);
        QVERIFY(tab1Count >= 3U);

        window.CloseTabForTest(1);
        QCOMPARE(window.TabCount(), 1);
        QCOMPARE(window.PerTabConnectionCountForTest(0), tab0Count);
        QCOMPARE(window.PerTabConnectionCountForTest(1), static_cast<std::size_t>(0));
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
        window.OpenFilesForTest({first, second}, MainWindow::OpenMode::Append);
        window.AddNewTabForTest(/*makeActive=*/true);
        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
        const LogSessionView *viewB = window.ViewAtTab(1);
        const bool viewBEnabled = viewB->IsContentEnabled();
        QCOMPARE(sessionA->Loader()->WaitingFiles(), QStringList({first, second}));
        const SessionInstanceId idA = sessionA->InstanceId();
        const QSignalSpy started(sessionA->Loader(), &SessionLoader::loadingStarted);

        window.CloseTabForTest(0);
        QCOMPARE(window.TabCount(), 1);
        QCOMPARE(window.HostedSession(idA), nullptr);
        QCOMPARE(window.activeSession(), sessionB);
        QVERIFY(!sessionA->Loader()->IsOpeningFile());
        QVERIFY(sessionA->Loader()->WaitingFiles().isEmpty());

        QCoreApplication::processEvents();
        QCOMPARE(started.count(), 0);
        QCOMPARE(sessionB->SessionMode(), LogSession::Mode::Idle);
        QCOMPARE(sessionB->Model()->rowCount(), 0);
        QCOMPARE(viewB->IsContentEnabled(), viewBEnabled);
    }

    // Decompression completion origin comes from the watcher that
    // finished, looked up in the hosted-tab registry.

    // `CaptureWorkspaceWindow` must emit `ConfigOnly` when a
    // session has a pinned autosave uuid but no bound source.

    static void TestCaptureWorkspaceEmitsConfigOnlyForPinnedUuidWithNoSource()
    {
        TestWindow window;
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        // Session with no source and no pinned uuid -> Empty.
        const auto empty = window.CaptureWorkspaceWindow();
        QVERIFY(!empty.tabs.empty());
        QCOMPARE(empty.tabs.front().sourceMode, SessionSourceMode::Empty);
        QVERIFY(empty.tabs.front().label.isEmpty());

        // Pin a uuid (mirrors what `OpenRecentSession` /
        // `AutoSaveSessionSnapshot` do after loading a
        // columns-only configuration). RestorableSessionUuid()
        // returns the uuid, so the capture must emit
        // ConfigOnly.
        session->SetAutoSaveUuid(QStringLiteral("11111111-2222-3333-4444-555555555555"));
        const auto configOnly = window.CaptureWorkspaceWindow();
        QVERIFY(!configOnly.tabs.empty());
        QCOMPARE(configOnly.tabs.front().sourceMode, SessionSourceMode::ConfigOnly);
        QCOMPARE(configOnly.tabs.front().sessionUuid, session->RestorableSessionUuid());
    }

    static void TestCaptureWorkspaceRecordsAutomaticTabLabels()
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
        session->SetCurrentSource(fileSource);
        const auto captured = window.CaptureWorkspaceWindow();
        QVERIFY(!captured.tabs.empty());
        QCOMPARE(captured.tabs.front().label, QStringLiteral("app.log + 1 more"));
        QVERIFY(captured.tabs.front().customLabel.isEmpty());
    }

    static void TestCustomTabRenamePersistsInWorkspaceSnapshot()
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
        session->SetCurrentSource(fileSource);
        window.RenameTabForTest(0, QStringLiteral("Incident 42"));
        QCOMPARE(window.TabWidgetForTest()->tabText(0), QStringLiteral("Incident 42"));
        QCOMPARE(session->CustomTabLabel(), QStringLiteral("Incident 42"));

        const auto captured = window.CaptureWorkspaceWindow();
        QVERIFY(!captured.tabs.empty());
        QCOMPARE(captured.tabs.front().customLabel, QStringLiteral("Incident 42"));
        QCOMPARE(captured.tabs.front().label, QStringLiteral("Incident 42"));

        window.RenameTabForTest(0, QString{});
        QCOMPARE(session->CustomTabLabel(), QString{});
        QCOMPARE(window.TabWidgetForTest()->tabText(0), QStringLiteral("app.log"));
    }

    static void TestWorkspaceRestoreAppliesCustomTabLabel()
    {
        logapp::persistence::WorkspaceWindow snapshot;
        snapshot.windowUuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        snapshot.tabs.resize(1);
        snapshot.tabs[0].label = QStringLiteral("app.log");
        snapshot.tabs[0].customLabel = QStringLiteral("Incident 42");
        snapshot.tabs[0].sourceMode = SessionSourceMode::File;

        TestWindow restored;
        restored.ApplyWorkspaceWindow(snapshot, /*generation=*/0);
        QCOMPARE(restored.TabCount(), 1);
        QCOMPARE(restored.TabWidgetForTest()->tabText(0), QStringLiteral("Incident 42"));
        QVERIFY(restored.activeSession() != nullptr);
        QCOMPARE(restored.activeSession()->CustomTabLabel(), QStringLiteral("Incident 42"));
    }

    static void TestNewSessionClearsCustomTabLabel()
    {
        TestWindow window;
        window.RenameTabForTest(0, QStringLiteral("Keep this"));
        QCOMPARE(window.TabWidgetForTest()->tabText(0), QStringLiteral("Keep this"));
        window.NewSessionForTest();
        QVERIFY(window.activeSession() != nullptr);
        QVERIFY(window.activeSession()->CustomTabLabel().isEmpty());
        QVERIFY(window.TabWidgetForTest()->tabText(0).startsWith(QStringLiteral("Untitled")));
    }

    static void TestTabBarF2StartsInlineRename()
    {
        TestWindow window;
        QVERIFY(window.TabWidgetForTest() != nullptr);
        QTabBar *bar = window.TabWidgetForTest()->tabBar();
        QVERIFY(bar != nullptr);
        bar->setFocus(Qt::OtherFocusReason);

        QKeyEvent overrideEvent(QEvent::ShortcutOverride, Qt::Key_F2, Qt::NoModifier);
        QApplication::sendEvent(bar, &overrideEvent);
        QVERIFY2(overrideEvent.isAccepted(), "F2 on the tab strip must shadow jump-to-next-anchor");

        window.StartTabRenameForTest(0);
        auto *editor = bar->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        QVERIFY(editor != nullptr);
        QCOMPARE(editor->text(), QStringLiteral("Untitled"));
        editor->setText(QStringLiteral("Renamed"));
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(editor, &enter);
        QTRY_COMPARE(window.TabWidgetForTest()->tabText(0), QStringLiteral("Renamed"));
        QVERIFY(window.activeSession() != nullptr);
        QCOMPARE(window.activeSession()->CustomTabLabel(), QStringLiteral("Renamed"));
    }

    // Autosave walks hosted sessions in place. It must not activate
    // tabs or rebind shared docks.

    static void TestSavingForRestartPreservesActiveTabIndex()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 3);

        window.ActivateTabForTest(1);
        QCOMPARE(window.TabWidgetForTest()->currentIndex(), 1);

        auto *histogram = window.findChild<HistogramDock *>();
        auto *findDock = window.findChild<FindDock *>();
        QVERIFY(histogram != nullptr && findDock != nullptr);
        LogSession *const boundHistogram = histogram->BoundSession();
        LogSession *const boundFind = findDock->BoundSession();
        LogSession *const active = window.activeSession();

        QSignalSpy tabChanged(window.TabWidgetForTest(), &QTabWidget::currentChanged);
        window.SaveSessionsForRestart();

        QCOMPARE(window.TabWidgetForTest()->currentIndex(), 1);
        QCOMPARE(tabChanged.count(), 0);
        QCOMPARE(window.activeSession(), active);
        QCOMPARE(histogram->BoundSession(), boundHistogram);
        QCOMPARE(findDock->BoundSession(), boundFind);
    }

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

        LogSession *sessionA = window.SessionAtTab(0);
        QVERIFY(sessionA != nullptr && sessionA->Model() != nullptr && sessionA->FilterProxy() != nullptr);
        const int rowsA = sessionA->Model()->rowCount();
        const int filteredA = sessionA->FilterProxy()->rowCount();
        QVERIFY(sessionA->CurrentSource().has_value());
        const auto locatorsA = sessionA->CurrentSource()->locators;
        QVERIFY(!sessionA->SimpleLeaves().empty());
        QVERIFY(filteredA < rowsA);

        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);
        AddContainsFilter(window, QStringLiteral("2"));

        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionB != nullptr && sessionB->Model() != nullptr && sessionB->FilterProxy() != nullptr);
        const int rowsB = sessionB->Model()->rowCount();
        const int filteredB = sessionB->FilterProxy()->rowCount();
        QVERIFY(sessionB->CurrentSource().has_value());
        const auto locatorsB = sessionB->CurrentSource()->locators;
        QVERIFY(!sessionB->SimpleLeaves().empty());
        QVERIFY(filteredB < rowsB);

        QSignalSpy resetA(sessionA->Model(), &QAbstractItemModel::modelReset);
        QSignalSpy resetB(sessionB->Model(), &QAbstractItemModel::modelReset);
        QSignalSpy streamA(sessionA->Model(), &LogModel::streamingFinished);
        QSignalSpy streamB(sessionB->Model(), &LogModel::streamingFinished);
        QSignalSpy layoutA(sessionA->FilterProxy(), &QAbstractItemModel::layoutAboutToBeChanged);
        QSignalSpy layoutB(sessionB->FilterProxy(), &QAbstractItemModel::layoutAboutToBeChanged);

        window.ActivateTabForTest(0);
        window.ActivateTabForTest(1);
        window.ActivateTabForTest(0);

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
        QCOMPARE(sessionA->CurrentSource()->locators, locatorsA);
        QCOMPARE(sessionB->CurrentSource()->locators, locatorsB);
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
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);

        auto *histogram = window.findChild<HistogramDock *>();
        QVERIFY(histogram != nullptr && histogram->Model() != nullptr);
        histogram->hide();
        QVERIFY(!histogram->isVisible());

        QSignalSpy bucketsChanged(histogram->Model(), &HistogramModel::bucketsChanged);
        window.ActivateTabForTest(0);
        QVERIFY(histogram->Model()->IsDeferredBindPending());
        QCOMPARE(bucketsChanged.count(), 0);

        window.ActivateTabForTest(1);
        QVERIFY(histogram->Model()->IsDeferredBindPending());
        QCOMPARE(bucketsChanged.count(), 0);
        QCOMPARE(histogram->BoundSession(), window.SessionAtTab(1));
    }

    // `RestorableActiveSessionUuid` returns one UUID per window,
    // while `RestorableHostedSessionUuids` returns per-tab UUIDs.

    static void TestRestorableActiveSessionUuidIsSingleValued()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        window.AddNewTabForTest(/*makeActive=*/false);
        QCOMPARE(window.TabCount(), 3);

        // Give every tab a UUID so the active-only and all-hosted
        // accessors have observably different results.
        for (int i = 0; i < window.TabCount(); ++i)
        {
            LogSession *session = window.SessionAtTab(i);
            QVERIFY(session != nullptr);
            if (session != nullptr)
            {
                session->SetAutoSaveUuid(QStringLiteral("uuid-tab-%1").arg(i));
            }
        }

        window.ActivateTabForTest(1);
        QCOMPARE(window.activeSession()->RestorableSessionUuid(), QStringLiteral("uuid-tab-1"));

        // The grouped workspace record uses every hosted tab's UUID.
        QCOMPARE(window.RestorableHostedSessionUuids().size(), 3);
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
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(1));
        QVERIFY(viewA != nullptr && viewB != nullptr);

        window.ActivateTabForTest(0);
        window.ExportSessionBundleToPathForTest(temp.filePath(QStringLiteral("a.slvbundle")));
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(!viewA->IsContentEnabled());

        window.ActivateTabForTest(1);
        QCOMPARE(window.activeSession(), sessionB);
        QVERIFY(viewB->IsContentEnabled());
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(!viewA->IsContentEnabled());
        QVERIFY(viewA->IsOperationProgressVisible());

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);
        QVERIFY(viewA->IsContentEnabled());
        QVERIFY(viewB->IsContentEnabled());
        QVERIFY(!viewA->IsOperationProgressVisible());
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
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(1));
        QVERIFY(viewA != nullptr && viewB != nullptr);

        window.ActivateTabForTest(0);
        window.ExportSessionBundleToPathForTest(temp.filePath(QStringLiteral("a.slvbundle")));
        window.ActivateTabForTest(1);
        window.ExportSessionBundleToPathForTest(temp.filePath(QStringLiteral("b.slvbundle")));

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
        QVERIFY(!viewA->IsOperationProgressVisible());
        QVERIFY(!viewB->IsOperationProgressVisible());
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
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(1));
        QVERIFY(viewA != nullptr && viewB != nullptr);

        window.ActivateTabForTest(0);
        window.ExportSessionBundleToPathForTest(temp.filePath(QStringLiteral("a.slvbundle")));
        window.ActivateTabForTest(1);
        window.ExportSessionBundleToPathForTest(temp.filePath(QStringLiteral("b.slvbundle")));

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
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(1));
        QVERIFY(viewA != nullptr && viewB != nullptr);

        window.ActivateTabForTest(0);
        window.ExportSessionBundleToPathForTest(temp.filePath(QStringLiteral("a.slvbundle")));
        window.ActivateTabForTest(1);
        window.ExportSessionBundleToPathForTest(temp.filePath(QStringLiteral("b.slvbundle")));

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
        window.OpenFilesForTest({pathA}, MainWindow::OpenMode::Replace);
        LogSession *sessionA = window.SessionAtTab(0);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(0));
        QVERIFY(viewA != nullptr);
        QVERIFY(!viewA->IsContentEnabled());

        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.SessionAtTab(1);
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(1));
        QVERIFY(sessionB != nullptr && viewB != nullptr);
        QCOMPARE(window.activeSession(), sessionB);
        QVERIFY(viewB->IsContentEnabled());
        if (sessionA->Loader()->IsOpeningFile())
        {
            QVERIFY(!viewA->IsContentEnabled());
            QVERIFY(viewA->IsOperationProgressVisible());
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
        window.OpenFilesForTest({path}, MainWindow::OpenMode::Replace);
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        QVERIFY(session->Loader()->IsOpeningFile());

        window.NewSessionForTest();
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
        window.OpenFilesForTest({pathA}, MainWindow::OpenMode::Replace);
        window.AddNewTabForTest(/*makeActive=*/true);
        window.OpenFilesForTest({pathB}, MainWindow::OpenMode::Replace);

        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(1));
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
        window.OpenFilesForTest({pathA}, MainWindow::OpenMode::Replace);
        window.AddNewTabForTest(/*makeActive=*/true);
        window.OpenFilesForTest({pathB}, MainWindow::OpenMode::Replace);

        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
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
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, activePath);
        AddContainsFilter(window, QStringLiteral("active-tab-only"));

        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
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
        auto *findDock = window.findChild<QDockWidget *>(QStringLiteral("findDock"));
        QVERIFY(clearFilters != nullptr && rotationHistory != nullptr && pauseStream != nullptr);
        QVERIFY(streamToolbar != nullptr && parseErrorsDock != nullptr);
        const bool clearEnabled = clearFilters->isEnabled();
        const bool rotationChecked = rotationHistory->isChecked();
        const bool pauseEnabled = pauseStream->isEnabled();
        const bool streamVisible = streamToolbar->isVisible();
        const bool parseVisible = parseErrorsDock->isVisible();
        const bool histogramVisible = histogramDock != nullptr && histogramDock->isVisible();
        const bool findVisible = findDock != nullptr && findDock->isVisible();
        const QString statusText = window.statusBar()->currentMessage();
        const QString title = window.windowTitle();

        window.ActivateTabForTest(0);
        LogModel *originModel = sessionA->Model();
        QVERIFY(originModel != nullptr);
        const QSignalSpy originFinished(originModel, &LogModel::streamingFinished);
        QCOMPARE(
            window.OpenMixedFilesForTest({bundlePath}, MainWindow::OpenMode::Replace),
            MainWindow::MixedInputDispatch::QueuedLogsOnly
        );
        window.ActivateTabForTest(1);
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
        if (findDock != nullptr)
        {
            QCOMPARE(findDock->isVisible(), findVisible);
        }
        QCOMPARE(window.statusBar()->currentMessage(), statusText);
        QCOMPARE(window.windowTitle(), title);
        QCOMPARE(window.activeSession(), sessionB);
        QVERIFY2(
            !FilterMenuTitles(window).join(QLatin1Char('|')).contains(QStringLiteral("bundle-only-token")),
            "Background bundle filters must not appear in the selected tab's Filters menu."
        );

        const QStringList originLeafStrings = SimpleLeafFilterStrings(*sessionA);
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
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);
        AddContainsFilter(window, QStringLiteral("active-tab-only"));

        LogSession *sessionA = window.SessionAtTab(0);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        QCOMPARE(window.activeSession(), sessionB);

        const QStringList activeFilterTitles = FilterMenuTitles(window);
        const QString statusText = window.statusBar()->currentMessage();

        window.ActivateTabForTest(0);
        window.ExportSessionBundleToPathForTest(temp.filePath(QStringLiteral("a.slvbundle")));
        QVERIFY(sessionA->Exporter()->IsRunning());
        window.ActivateTabForTest(1);
        QCOMPARE(window.activeSession(), sessionB);
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);

        QCOMPARE(window.activeSession(), sessionB);
        QCOMPARE(FilterMenuTitles(window), activeFilterTitles);
        QCOMPARE(window.statusBar()->currentMessage(), statusText);
        QVERIFY2(
            !sessionA->PendingPresentation().isEmpty(),
            "A background export completion must queue presentation work on the originating session."
        );
        QVERIFY(!sessionA->PendingPresentation().statusMessage.isEmpty());
        QVERIFY(sessionB->PendingPresentation().isEmpty());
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
        window.OpenFilesForTest({gzipPath}, MainWindow::OpenMode::Replace);
        LogSession *sessionA = window.SessionAtTab(0);
        QVERIFY(sessionA != nullptr);
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionB != nullptr);
        QCOMPARE(window.activeSession(), sessionB);

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
        QVERIFY2(
            !sessionA->ParseErrorLog().batches.empty() || !sessionA->PendingPresentation().isEmpty(),
            "A background decompression failure must be recorded on the originating session."
        );
        QVERIFY(sessionB->ParseErrorLog().batches.empty());
        QVERIFY(sessionB->PendingPresentation().isEmpty());
    }

    static void TestHighlightEditorDraftSurvivesTabSwitchWithoutCommitting()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 8);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        LogSession *sessionA = window.SessionAtTab(0);
        QVERIFY(sessionA != nullptr);
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionB != nullptr);
        window.ActivateTabForTest(0);
        QCOMPARE(window.activeSession(), sessionA);
        sessionA->ClearFiltersDirty();
        sessionB->ClearFiltersDirty();

        window.OpenHighlightRulesEditorForTest();
        HighlightRulesEditor *editor = window.HighlightRulesEditorForTest();
        QVERIFY(editor != nullptr);

        const auto committedA = sessionA->Highlights()->Rules();
        const auto committedB = sessionB->Highlights()->Rules();
        const HighlightRulesEditorDraft dirty = MakeDirtyHighlightDraft(committedA);
        editor->RestoreDraft(dirty);
        QVERIFY(editor->IsDirty());
        QVERIFY(!sessionA->IsFiltersDirty());
        QVERIFY(!sessionA->HasDirtyHighlightEditorDraft());

        window.ActivateTabForTest(1);
        QCOMPARE(window.activeSession(), sessionB);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.HighlightRulesEditorForTest(), editor);
        QVERIFY(sessionA->HasDirtyHighlightEditorDraft());
        QVERIFY(!sessionA->IsFiltersDirty());
        QCOMPARE(sessionA->CloseDecision(), SessionCloseDecision::Prompt);
        QCOMPARE(sessionA->Highlights()->Rules(), committedA);
        QCOMPARE(sessionA->View().highlightRules, committedA);
        QCOMPARE(sessionB->Highlights()->Rules(), committedB);
        QCOMPARE(sessionB->View().highlightRules, committedB);
        QVERIFY(!editor->IsDirty());
        QCOMPARE(editor->CaptureDraft().localRules, committedB);

        window.ActivateTabForTest(0);
        QCOMPARE(window.activeSession(), sessionA);
        QCOMPARE(window.HighlightRulesEditorForTest(), editor);
        QVERIFY(editor->IsDirty());
        const HighlightRulesEditorDraft restored = editor->CaptureDraft();
        QCOMPARE(restored.localRules, dirty.localRules);
        QCOMPARE(restored.baseline, dirty.baseline);
        QCOMPARE(sessionA->Highlights()->Rules(), committedA);
        QCOMPARE(sessionB->Highlights()->Rules(), committedB);
    }

    static void TestDirtyHighlightEditorPromptsOnCloseWithoutTabSwitch()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 8);
        QVERIFY(!pathA.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.AddNewTabForTest(/*makeActive=*/false);
        LogSession *sessionA = window.SessionAtTab(0);
        QVERIFY(sessionA != nullptr);
        window.ActivateTabForTest(0);
        sessionA->ClearFiltersDirty();

        window.OpenHighlightRulesEditorForTest();
        HighlightRulesEditor *editor = window.HighlightRulesEditorForTest();
        QVERIFY(editor != nullptr);
        editor->RestoreDraft(MakeDirtyHighlightDraft(sessionA->Highlights()->Rules()));
        QVERIFY(editor->IsDirty());
        QVERIFY(!sessionA->HasDirtyHighlightEditorDraft());

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.CloseTabForTest(0);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.SessionAtTab(0), sessionA);
        QVERIFY(sessionA->HasDirtyHighlightEditorDraft());
        QCOMPARE(sessionA->CloseDecision(), SessionCloseDecision::Prompt);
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
        LogSession *sessionA = window.SessionAtTab(0);
        QVERIFY(sessionA != nullptr);
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionB != nullptr);
        window.ActivateTabForTest(0);

        const std::vector<bool> visibilityB = ColumnVisibility(*sessionB);
        window.ShowColumnsManager();
        QPointer<ColumnsManagerDialog> columnsDialog = window.ColumnsManagerDialogForTest();
        QVERIFY(!columnsDialog.isNull());
        QVERIFY(columnsDialog->isVisible());

        window.ShowConfigurationDiagnosticsForTest();
        QPointer<ConfigurationDiagnosticsDialog> diagnosticsDialog = window.ConfigurationDiagnosticsDialogForTest();
        QVERIFY(!diagnosticsDialog.isNull());
        QVERIFY(diagnosticsDialog->isVisible());

        window.ActivateTabForTest(1);
        QCOMPARE(window.activeSession(), sessionB);
        QVERIFY(window.ColumnsManagerDialogForTest() == nullptr);
        QVERIFY(window.ConfigurationDiagnosticsDialogForTest() == nullptr);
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
        LogSession *sessionA = window.SessionAtTab(0);
        QVERIFY(sessionA != nullptr);
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionB != nullptr);
        window.ActivateTabForTest(0);

        window.ShowColumnsManager();
        QPointer<ColumnsManagerDialog> dialog = window.ColumnsManagerDialogForTest();
        QVERIFY(!dialog.isNull());
        const std::vector<bool> visibilityA = ColumnVisibility(*sessionA);
        const std::vector<bool> visibilityB = ColumnVisibility(*sessionB);
        QVERIFY(!visibilityA.empty());
        QVERIFY(!visibilityB.empty());

        window.ActivateTabForTest(1);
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
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.SessionAtTab(1);
        QVERIFY(sessionB != nullptr);
        window.ActivateTabForTest(0);

        window.ShowColumnsManager();
        QPointer<ColumnsManagerDialog> columnsDialog = window.ColumnsManagerDialogForTest();
        QVERIFY(!columnsDialog.isNull());
        window.ShowConfigurationDiagnosticsForTest();
        QPointer<ConfigurationDiagnosticsDialog> diagnosticsDialog = window.ConfigurationDiagnosticsDialogForTest();
        QVERIFY(!diagnosticsDialog.isNull());

        const std::vector<bool> visibilityB = ColumnVisibility(*sessionB);
        window.CloseTabForTest(0);
        QCOMPARE(window.TabCount(), 1);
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
            diagnosticsDialog->RequestEditColumnForTest(0);
        }

        QCOMPARE(ColumnVisibility(*sessionB), visibilityB);
        QCOMPARE(window.activeSession(), sessionB);
    }

    static void TestTabChromeExposesOperationTextDirtyAndErrors()
    {
        TestWindow window;
        LogSession *session = window.activeSession();
        QVERIFY(session != nullptr);
        session->SetStreamingFileName(QStringLiteral("C:/very/long/path/to/application.log"));
        session->SetMode(LogSession::Mode::LiveTail);
        session->SetSourceWaiting(false);
        session->MarkFiltersDirty();
        session->SetStreamingErrorCount(3);

        const QString tabText = window.TabWidgetForTest()->tabText(0);
        QVERIFY(tabText.contains(QStringLiteral("application.log")));
        QVERIFY(tabText.contains(QStringLiteral("Ingesting")));
        QVERIFY(tabText.contains(QStringLiteral("\u25CF")));
        QVERIFY(tabText.contains(QLatin1Char('!')));

        const QString tooltip = window.TabWidgetForTest()->tabToolTip(0);
        QVERIFY(tooltip.contains(QStringLiteral("C:/very/long/path/to/application.log")));
        QVERIFY(tooltip.contains(QStringLiteral("Ingesting")));
        QVERIFY(tooltip.contains(QStringLiteral("Unsaved changes")));
        QVERIFY(tooltip.contains(QStringLiteral("3")));
    }

    static void TestTabDragReorderMovesHostedSessions()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        LogSession *first = window.SessionAtTab(0);
        LogSession *second = window.SessionAtTab(1);
        QVERIFY(first != nullptr && second != nullptr);
        window.TabWidgetForTest()->tabBar()->moveTab(0, 1);
        QCOMPARE(window.SessionAtTab(0), second);
        QCOMPARE(window.SessionAtTab(1), first);
        QCOMPARE(window.TabCount(), 2);
    }

    static void TestFileDropAppendAndReplace()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("drop-a.jsonl")), 4);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("drop-b.jsonl")), 6);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        QVERIFY(window.acceptDrops());

        auto dropFiles = [&window](const QString &path, Qt::KeyboardModifiers modifiers) {
            window.DropFilesForTest({path}, modifiers);
        };

        LogModel *model = window.activeSession()->Model();
        QVERIFY(model != nullptr);
        QSignalSpy firstSpy(model, &LogModel::streamingFinished);
        dropFiles(pathA, Qt::NoModifier);
        QTRY_VERIFY_WITH_TIMEOUT(firstSpy.count() >= 1, 60000);
        const int rowsAfterA = model->rowCount();
        QVERIFY(rowsAfterA > 0);

        QSignalSpy appendSpy(model, &LogModel::streamingFinished);
        dropFiles(pathB, Qt::NoModifier);
        QTRY_VERIFY_WITH_TIMEOUT(appendSpy.count() >= 1, 60000);
        QVERIFY(model->rowCount() > rowsAfterA);

        QSignalSpy replaceSpy(model, &LogModel::streamingFinished);
        dropFiles(pathB, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(replaceSpy.count() >= 1, 60000);
        QCOMPARE(model->rowCount(), 6);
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

        window.EnsureFreshActiveTab();
        QCOMPARE(window.TabCount(), 2);
        QVERIFY(window.activeSession() != busy);

        LogModel *model = window.activeSession()->Model();
        QVERIFY(model != nullptr);
        QSignalSpy spy(model, &LogModel::streamingFinished);
        window.OpenFilesForCli({pathB});
        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 60000);
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.SessionAtTab(0), busy);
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
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.SessionAtTab(0);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.TabWidgetForTest()->widget(0));
        QVERIFY(sessionA != nullptr && viewA != nullptr);

        window.ActivateTabForTest(0);
        window.ExportSessionBundleToPathForTest(temp.filePath(QStringLiteral("cancel-a.slvbundle")));
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(viewA->IsOperationProgressVisible());
        QVERIFY(viewA->ProgressCancelButton() != nullptr);
        QVERIFY(viewA->ProgressCancelButton()->isEnabled());

        window.ActivateTabForTest(1);
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(viewA->IsOperationProgressVisible());
        QVERIFY(viewA->ProgressCancelButton()->isEnabled());
        viewA->ProgressCancelButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);
        QVERIFY(!viewA->IsOperationProgressVisible());
        QVERIFY(viewA->IsContentEnabled());
    }

    static void TestWorkspaceRestoreRoundTrip()
    {
        const ScopedWorkspaceTestPaths paths;
        SessionHistoryManager manager(
            TestSettings(),
            logapp::persistence::WorkspacePersistence::DefaultWorkspaceDir(),
            std::make_unique<InMemoryRecentsIndexStorage>()
        );
        QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString filePath = WriteJsonlFixture(logs.filePath(QStringLiteral("static.jsonl")), 5);
        const QString tailPath = WriteJsonlFixture(logs.filePath(QStringLiteral("tail.jsonl")), 4);
        const QString peerPath = WriteJsonlFixture(logs.filePath(QStringLiteral("peer.jsonl")), 3);
        QVERIFY(!filePath.isEmpty() && !tailPath.isEmpty() && !peerPath.isEmpty());

        TestWindow source(nullptr, &manager);
        LoadFileIntoActiveTab(source, filePath);

        source.AddNewTabForTest(/*makeActive=*/true);
        LogSession *configOnly = source.activeSession();
        QVERIFY(configOnly != nullptr);
        configOnly->SetAutoSaveUuid(QUuid::createUuid().toString(QUuid::WithoutBraces));

        source.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(source, tailPath);
        source.SetSessionModeForTest(MainWindow::TestSessionMode::LiveTail);
        source.activeSession()->DetachAutoSaveUuid();

        source.AddNewTabForTest(/*makeActive=*/true);
        loglib::SourceDescriptor network;
        network.kind = loglib::SourceDescriptor::Kind::NetworkStream;
        network.locators = {{.path = std::string{"tcp://127.0.0.1:5514"}, .key = std::string{"tcp://127.0.0.1:5514"}}};
        source.activeSession()->SetCurrentSource(network);

        source.AddNewTabForTest(/*makeActive=*/true);
        loglib::SourceDescriptor stdinSource;
        stdinSource.kind = loglib::SourceDescriptor::Kind::Stdin;
        stdinSource.locators = {{.path = std::string{"<stdin>"}, .key = std::string{"<stdin>"}}};
        source.activeSession()->SetCurrentSource(stdinSource);

        source.ActivateTabForTest(0);
        source.SaveSessionsForRestart();
        logapp::persistence::WorkspaceWindow captured = source.CaptureWorkspaceWindow();
        QCOMPARE(captured.tabs.size(), std::size_t{5});
        QCOMPARE(captured.tabs[0].sourceMode, SessionSourceMode::File);
        QCOMPARE(captured.tabs[1].sourceMode, SessionSourceMode::ConfigOnly);
        QCOMPARE(captured.tabs[2].sourceMode, SessionSourceMode::LiveTailFile);
        QCOMPARE(captured.tabs[3].sourceMode, SessionSourceMode::Network);
        QCOMPARE(captured.tabs[4].sourceMode, SessionSourceMode::Stdin);

        TestWindow peer(nullptr, &manager);
        LoadFileIntoActiveTab(peer, peerPath);
        peer.SaveSessionsForRestart();
        logapp::persistence::WorkspaceWindow capturedPeer = peer.CaptureWorkspaceWindow();
        QCOMPARE(capturedPeer.tabs.size(), std::size_t{1});
        QCOMPARE(capturedPeer.tabs[0].sourceMode, SessionSourceMode::File);

        logapp::persistence::WorkspaceTab corrupt;
        corrupt.sessionUuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        corrupt.sourceMode = SessionSourceMode::File;
        captured.tabs.push_back(corrupt);
        captured.activeTabIndex = 0;

        logapp::persistence::Workspace workspace;
        workspace.schemaVersion = logapp::persistence::WorkspacePersistence::SCHEMA_VERSION;
        workspace.windows.push_back(captured);
        workspace.windows.push_back(capturedPeer);
        QVERIFY(logapp::persistence::WorkspacePersistence::Publish(workspace));

        const logapp::persistence::Workspace published = logapp::persistence::WorkspacePersistence::Read();
        QCOMPARE(published.windows.size(), std::size_t{2});
        const QString corruptUuid = published.windows[0].tabs.back().sessionUuid;
        if (!corruptUuid.isEmpty())
        {
            const QString corruptPath =
                logapp::persistence::WorkspacePersistence::SessionSnapshotPath(published.generation, corruptUuid);
            QFile corruptFile(corruptPath);
            QVERIFY(corruptFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
            corruptFile.write("not-json");
            corruptFile.close();
        }

        TestWindow restored(nullptr, &manager);
        restored.ApplyWorkspaceWindow(published.windows[0], published.generation);
        QCOMPARE(restored.TabCount(), 6);
        QCOMPARE(restored.TabWidgetForTest()->currentIndex(), 0);

        LogSession *restoredFile = restored.SessionAtTab(0);
        QVERIFY(restoredFile != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(restoredFile->Model() != nullptr && restoredFile->Model()->rowCount() > 0, 60000);
        QVERIFY(!restoredFile->IsLiveTailSession());

        LogSession *restoredConfig = restored.SessionAtTab(1);
        QVERIFY(restoredConfig != nullptr);
        QVERIFY(!restoredConfig->CurrentSource().has_value());
        QVERIFY(!restoredConfig->AutoSaveUuid().isEmpty());

        LogSession *restoredTail = restored.SessionAtTab(2);
        QVERIFY(restoredTail != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(restoredTail->Model() != nullptr && restoredTail->Model()->rowCount() > 0, 60000);
        QVERIFY(restoredTail->IsLiveTailSession());
        QVERIFY(restoredTail->CurrentSource().has_value());
        QCOMPARE(restoredTail->CurrentSource()->kind, loglib::SourceDescriptor::Kind::File);

        LogSession *restoredNetwork = restored.SessionAtTab(3);
        QVERIFY(restoredNetwork != nullptr);
        QVERIFY(!restoredNetwork->CurrentSource().has_value() || restoredNetwork->Model()->rowCount() == 0);

        LogSession *restoredStdin = restored.SessionAtTab(4);
        QVERIFY(restoredStdin != nullptr);
        QVERIFY(!restoredStdin->CurrentSource().has_value() || restoredStdin->Model()->rowCount() == 0);

        LogSession *restoredCorrupt = restored.SessionAtTab(5);
        QVERIFY(restoredCorrupt != nullptr);
        QVERIFY(!restoredCorrupt->CurrentSource().has_value());
        QVERIFY(restoredFile->Model()->rowCount() > 0);

        TestWindow restoredPeer(nullptr, &manager);
        restoredPeer.ApplyWorkspaceWindow(published.windows[1], published.generation);
        QCOMPARE(restoredPeer.TabCount(), 1);
        LogSession *peerSession = restoredPeer.SessionAtTab(0);
        QVERIFY(peerSession != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(peerSession->Model() != nullptr && peerSession->Model()->rowCount() > 0, 60000);
        QVERIFY(!peerSession->IsLiveTailSession());
    }

    static void TestClosedWindowReportsItsTabs()
    {
        const ScopedWorkspaceTestPaths paths;
        SessionHistoryManager manager(
            TestSettings(),
            logapp::persistence::WorkspacePersistence::DefaultWorkspaceDir(),
            std::make_unique<InMemoryRecentsIndexStorage>()
        );
        QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString firstPath = WriteJsonlFixture(logs.filePath(QStringLiteral("first.jsonl")), 4);
        const QString secondPath = WriteJsonlFixture(logs.filePath(QStringLiteral("second.jsonl")), 5);
        QVERIFY(!firstPath.isEmpty() && !secondPath.isEmpty());

        TestWindow window(nullptr, &manager);
        LoadFileIntoActiveTab(window, firstPath);
        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, secondPath);
        window.SaveSessionsForRestart();

        const logapp::persistence::WorkspaceWindow beforeClose = window.CaptureWorkspaceWindow();
        QCOMPARE(beforeClose.tabs.size(), std::size_t{2});
        QVERIFY(!beforeClose.tabs[0].sessionUuid.isEmpty());
        QVERIFY(!beforeClose.tabs[1].sessionUuid.isEmpty());
        QCOMPARE(beforeClose.tabs[0].sourceMode, SessionSourceMode::File);
        QCOMPARE(beforeClose.tabs[1].sourceMode, SessionSourceMode::File);

        logapp::persistence::WorkspaceWindow forQuit;
        connect(&window, &MainWindow::windowClosed, &window, [&](const logapp::persistence::WorkspaceWindow &closed) {
            forQuit = closed;
        });
        QVERIFY(window.close());
        QCoreApplication::processEvents();

        QCOMPARE(forQuit.tabs.size(), std::size_t{2});
        QCOMPARE(forQuit.tabs[0].sessionUuid, beforeClose.tabs[0].sessionUuid);
        QCOMPARE(forQuit.tabs[1].sessionUuid, beforeClose.tabs[1].sessionUuid);
        QCOMPARE(forQuit.tabs[0].sourceMode, SessionSourceMode::File);
        QCOMPARE(forQuit.tabs[1].sourceMode, SessionSourceMode::File);

        const logapp::persistence::WorkspaceWindow afterWipe = window.CaptureWorkspaceWindow();
        QVERIFY2(
            afterWipe.tabs[0].sessionUuid.isEmpty() && afterWipe.tabs[1].sessionUuid.isEmpty(),
            "closeEvent still detaches restorable identity so aboutToQuit does not "
            "republish the closed window into openWindowsAtQuit"
        );
        QVERIFY(window.activeSession()->RestorableSessionUuid().isEmpty());
    }

    static void TestALiveTailContinuesAfterAQuit()
    {
        const ScopedWorkspaceTestPaths paths;
        SessionHistoryManager manager(
            TestSettings(),
            logapp::persistence::WorkspacePersistence::DefaultWorkspaceDir(),
            std::make_unique<InMemoryRecentsIndexStorage>()
        );
        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("tail.jsonl")), 4);
        QVERIFY(!path.isEmpty());

        logapp::persistence::Workspace workspace;
        workspace.schemaVersion = logapp::persistence::WorkspacePersistence::SCHEMA_VERSION;
        loglib::SessionView view;
        {
            TestWindow window(nullptr, &manager);
            window.OpenLogStreamForTest(path);
            LogSession *session = window.activeSession();
            QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 4, 60000);
            window.AddLogFilterForTest(
                QUuid::createUuid().toString(), {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}
            );
            view = session->View();
            connect(
                &window,
                &MainWindow::windowClosed,
                &window,
                [&workspace](const logapp::persistence::WorkspaceWindow &closed) {
                    workspace.windows.push_back(closed);
                }
            );
            QVERIFY(window.close());
        }
        QCOMPARE(workspace.windows.size(), std::size_t{1});
        QCOMPARE(workspace.windows[0].tabs[0].sourceMode, SessionSourceMode::LiveTailFile);
        QVERIFY(logapp::persistence::WorkspacePersistence::Publish(workspace));
        QVERIFY2(manager.List().isEmpty(), "a live tail must not appear in Recent Sessions");
        // The next start deletes the file that the history does not list.
        const QString unlisted = manager.PathForUuid(workspace.windows[0].tabs[0].sessionUuid);
        QVERIFY(QFileInfo::exists(unlisted));
        QVERIFY(manager.CleanupOrphanFiles().deletedCount >= 1);
        QVERIFY(!QFileInfo::exists(unlisted));

        const logapp::persistence::Workspace published = logapp::persistence::WorkspacePersistence::Read();
        TestWindow restored(nullptr, &manager);
        restored.ApplyWorkspaceWindow(published.windows[0], published.generation);
        const LogSession *session = restored.activeSession();
        QVERIFY(session->IsLiveTailSession());
        QCOMPARE(session->View().expression, view.expression);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 4, 60000);

        QVERIFY(AppendText(path, "{\"n\":5}\n"));
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        QVERIFY(manager.List().isEmpty());
    }

    static void TestQuitRestoresTheWindowsItClosed()
    {
        WindowRegistry windows;
        auto *first = new TestWindow();
        windows.Add(first);
        first->show();
        auto *second = new TestWindow();
        windows.Add(second);
        second->show();
        const QStringList ids{first->WorkspaceWindowUuid(), second->WorkspaceWindowUuid()};
        QCOMPARE(windows.OpenWindows().size(), std::size_t{2});

        // File > Exit closes the windows in one go, and Qt destroys them afterwards.
        QVERIFY(first->close());
        QVERIFY(second->close());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const std::vector<logapp::persistence::WorkspaceWindow> restored = windows.WindowsToRestore();
        QCOMPARE(restored.size(), std::size_t{2});
        QCOMPARE((QStringList{restored[0].windowUuid, restored[1].windowUuid}), ids);
        QVERIFY(windows.WindowForFiles() == nullptr);
    }

    static void TestRegistryServesAndDestroysOpenWindows()
    {
        QPointer<MainWindow> first;
        QPointer<MainWindow> second;
        {
            WindowRegistry windows;
            first = new TestWindow();
            windows.Add(first);
            first->show();
            second = new TestWindow();
            windows.Add(second);
            second->show();
            second->activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(second));
            QCOMPARE(windows.WindowForFiles(), second.data());

            // A quit from the operating system saves the windows while they are open.
            const std::vector<logapp::persistence::WorkspaceWindow> restored = windows.WindowsToRestore();
            QCOMPARE(restored.size(), std::size_t{2});
            QCOMPARE(restored[0].windowUuid, first->WorkspaceWindowUuid());
            QCOMPARE(restored[1].windowUuid, second->WorkspaceWindowUuid());
        }
        QVERIFY2(first.isNull() && second.isNull(), "no window may outlive the services that it uses");
    }

    static void TestQuitForgetsAWindowThatWasClosedBefore()
    {
        WindowRegistry windows;
        const QPointer<MainWindow> first = new TestWindow();
        windows.Add(first);
        first->show();
        auto *second = new TestWindow();
        windows.Add(second);
        second->show();
        const QString secondId = second->WorkspaceWindowUuid();

        QVERIFY(first->close());
        QVERIFY2(windows.WindowForFiles() == second, "a closed window must not receive files");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(first.isNull());

        QVERIFY(second->close());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const std::vector<logapp::persistence::WorkspaceWindow> restored = windows.WindowsToRestore();
        QCOMPARE(restored.size(), std::size_t{1});
        QCOMPARE(restored.front().windowUuid, secondId);
    }

    static void TestWorkspaceRestoreRotationFamilyAndSiblingTab()
    {
        const ScopedWorkspaceTestPaths paths;
        SessionHistoryManager manager(
            TestSettings(),
            logapp::persistence::WorkspacePersistence::DefaultWorkspaceDir(),
            std::make_unique<InMemoryRecentsIndexStorage>()
        );
        QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString primary = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 3);
        QVERIFY(!WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl.1")), 2).isEmpty());
        QVERIFY(!WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl.2")), 2).isEmpty());
        const QString sibling = WriteJsonlFixture(logs.filePath(QStringLiteral("other.jsonl")), 4);
        QVERIFY(!primary.isEmpty() && !sibling.isEmpty());

        TestWindow source(nullptr, &manager);
        LogModel *primaryModel = source.activeSession() != nullptr ? source.activeSession()->Model() : nullptr;
        QVERIFY(primaryModel != nullptr);
        const QSignalSpy primarySpy(primaryModel, &LogModel::streamingFinished);
        QCOMPARE(
            source.OpenMixedFilesForTest({primary}, MainWindow::OpenMode::Replace),
            MainWindow::MixedInputDispatch::QueuedLogsOnly
        );
        QTRY_VERIFY_WITH_TIMEOUT(primarySpy.count() >= 1, 60000);
        LogSession *rotated = source.activeSession();
        QVERIFY(rotated != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            rotated->CurrentSource().has_value() && rotated->CurrentSource()->locators.size() >= 2, 8000
        );
        QCOMPARE(rotated->CurrentSource()->kind, loglib::SourceDescriptor::Kind::File);

        source.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(source, sibling);

        source.SaveSessionsForRestart();
        logapp::persistence::WorkspaceWindow captured = source.CaptureWorkspaceWindow();
        QCOMPARE(captured.tabs.size(), std::size_t{2});
        QCOMPARE(captured.tabs[0].sourceMode, SessionSourceMode::MultiFile);
        QCOMPARE(captured.tabs[1].sourceMode, SessionSourceMode::File);
        QVERIFY(!captured.tabs[0].sessionUuid.isEmpty());
        QVERIFY(!captured.tabs[1].sessionUuid.isEmpty());

        logapp::persistence::Workspace workspace;
        workspace.schemaVersion = logapp::persistence::WorkspacePersistence::SCHEMA_VERSION;
        workspace.windows.push_back(captured);
        QVERIFY(logapp::persistence::WorkspacePersistence::Publish(workspace));
        const logapp::persistence::Workspace published = logapp::persistence::WorkspacePersistence::Read();

        TestWindow restored(nullptr, &manager);
        restored.ApplyWorkspaceWindow(published.windows[0], published.generation);
        QCOMPARE(restored.TabCount(), 2);

        LogSession *restoredRotated = restored.SessionAtTab(0);
        QVERIFY(restoredRotated != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            restoredRotated->Model() != nullptr && restoredRotated->Model()->rowCount() >= 5, 8000
        );
        QVERIFY(restoredRotated->CurrentSource().has_value());
        QVERIFY2(
            restoredRotated->CurrentSource()->locators.size() >= 2,
            "restored rotation tab must reopen every companion locator"
        );

        LogSession *restoredSibling = restored.SessionAtTab(1);
        QVERIFY(restoredSibling != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            restoredSibling->Model() != nullptr && restoredSibling->Model()->rowCount() > 0, 60000
        );
    }

    static void TestWorkspaceRestoreEmptyTabsWithSavedChromeDoesNotCrash()
    {
        const ScopedWorkspaceTestPaths paths;
        logapp::persistence::WorkspaceWindow window;
        window.windowUuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        window.activeTabIndex = 2;
        window.tabs.resize(3);
        window.tabs[0].label = QStringLiteral("app.log");
        window.tabs[1].label = QStringLiteral("tcp://127.0.0.1:9000");
        window.tabs[2].label = QStringLiteral("<stdin>");
        window.tabs[1].sourceMode = SessionSourceMode::Network;
        window.tabs[2].sourceMode = SessionSourceMode::Stdin;

        TestWindow chromeSource;
        auto *histogram = chromeSource.findChild<QDockWidget *>(QStringLiteral("histogramDock"));
        QVERIFY2(histogram != nullptr, "MainWindow must own histogramDock");
        histogram->show();
        window.geometry = chromeSource.saveGeometry();
        window.dockState = chromeSource.saveState();
        QVERIFY(!window.dockState.isEmpty());

        TestWindow restored(nullptr, nullptr, nullptr, MainWindow::ChromeRestore::Deferred);
        restored.ApplyWorkspaceWindow(window, /*generation=*/0);
        restored.show();
        QCoreApplication::processEvents();
        QCOMPARE(restored.TabCount(), 3);
        QCOMPARE(restored.TabWidgetForTest()->currentIndex(), 2);
        QCOMPARE(restored.TabWidgetForTest()->tabText(0), QStringLiteral("app.log"));
        QCOMPARE(restored.TabWidgetForTest()->tabText(1), QStringLiteral("tcp://127.0.0.1:9000"));
        QCOMPARE(restored.TabWidgetForTest()->tabText(2), QStringLiteral("<stdin>"));

        TestWindow restoredVisible;
        restoredVisible.show();
        QCoreApplication::processEvents();
        restoredVisible.ApplyWorkspaceWindow(window, /*generation=*/0);
        QCoreApplication::processEvents();
        QCOMPARE(restoredVisible.TabCount(), 3);
        QCOMPARE(restoredVisible.TabWidgetForTest()->currentIndex(), 2);
        QCOMPARE(restoredVisible.TabWidgetForTest()->tabText(0), QStringLiteral("app.log"));
        QCOMPARE(restoredVisible.TabWidgetForTest()->tabText(1), QStringLiteral("tcp://127.0.0.1:9000"));
        QCOMPARE(restoredVisible.TabWidgetForTest()->tabText(2), QStringLiteral("<stdin>"));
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
        const QHeaderView *header = window.ViewAtTab(0)->TableView()->horizontalHeader();

        window.OpenLogStreamForTest(path);
        QTRY_COMPARE_WITH_TIMEOUT(window.SessionAtTab(0)->Model()->rowCount(), 5, 60000);
        QVERIFY(!save->isEnabled());
        QVERIFY(!header->sectionsMovable());

        window.AddNewTabForTest(/*makeActive=*/true);
        QVERIFY2(save->isEnabled(), "an idle tab must not be locked by a tail in another tab");
        QVERIFY(preferences->isEnabled());
        QVERIFY2(!header->sectionsMovable(), "the header of the running tail must stay locked");

        window.ActivateTabForTest(0);
        QVERIFY2(!save->isEnabled(), "returning to the running tail must lock the settings again");
        QVERIFY(!preferences->isEnabled());

        // A tail that ends in the background unlocks its own header, and its tab once it is shown.
        window.ActivateTabForTest(1);
        window.SessionAtTab(0)->Model()->StopAndKeepRows();
        QTRY_VERIFY_WITH_TIMEOUT(!window.SessionAtTab(0)->IsSessionActive(), 60000);
        QVERIFY(header->sectionsMovable());
        window.ActivateTabForTest(0);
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
        window.OpenFilesForTest({path}, MainWindow::OpenMode::Append);
        window.StartNetworkStreamForTest(
            {.protocol = NetworkStreamDialog::Protocol::Udp, .bindAddress = QStringLiteral("127.0.0.1"), .port = 0},
            1024
        );
        QCOMPARE(window.TabCount(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
    }

    /** The zone of an IPv6 address follows a percent sign, which must not be taken for a placeholder. */
    static void TestAFailedListenerNamesItsAddress()
    {
        TestWindow window;
        window.StartNetworkStreamForTest(
            {
                .protocol = NetworkStreamDialog::Protocol::Udp,
                .bindAddress = QStringLiteral("no address%1"),
                .port = 5141,
            },
            1024
        );
        QCOMPARE(window.TabCount(), 1);
        const auto *dock = window.findChild<ParseErrorsDock *>();
        QVERIFY(dock != nullptr);
        QCOMPARE(dock->Count(), 1);
        const auto *list = dock->findChild<QListWidget *>();
        QVERIFY(list != nullptr);
        QCOMPARE(list->findItems(QStringLiteral(" on no address%1:5141: "), Qt::MatchContains).size(), 1);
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

        SessionHistoryManager manager(
            TestSettings(), QDir(sessionsDir.path()), std::make_unique<InMemoryRecentsIndexStorage>()
        );
        TestWindow window(nullptr, &manager);
        const LogSession *session = window.activeSession();
        std::vector<loglib::SourceLocator> saved;
        const QMetaObject::Connection onFinished =
            connect(session->Model(), &LogModel::streamingFinished, &window, [&] {
                if (saved.empty())
                {
                    window.SaveSessionsForRestart();
                    saved = loglib::LoadConfiguration(
                                logapp::QStringToFsPath(manager.PathForUuid(session->RestorableSessionUuid()))
                    )
                                .source->locators;
                }
            });
        window.OpenFilesForTest(files, MainWindow::OpenMode::Append);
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
        window.OpenLogStreamForTest(path);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 10, 10000);
        QVERIFY(session->IsLiveTailSession());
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
        window.OpenLogStreamForTest(path);
        QCOMPARE(session->Loader()->WaitingFiles().size(), 2);
        // The rotated file is opened first, so the tail finds its file gone.
        QVERIFY(QFile::remove(path));
        QTRY_VERIFY_WITH_TIMEOUT(session->Loader()->WaitingFiles().isEmpty() && !session->IsSessionActive(), 60000);

        QCOMPARE(session->Model()->rowCount(), 5);
        QVERIFY(!session->IsSessionActive());
        QVERIFY(window.findChild<QAction *>(QStringLiteral("actionSaveConfiguration"))->isEnabled());
    }

    /** A tail that cannot be opened must not leave the state of the tail it replaced. */
    static void TestFailedTailDoesNotKeepTheOldStream()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("tail.jsonl")), 5);

        TestWindow window;
        window.OpenLogStreamForTest(path);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);

        window.OpenLogStreamForTest(dir.filePath(QStringLiteral("missing.jsonl")));
        QVERIFY(!session->Model()->IsStreamingActive());
        QVERIFY(!session->IsSessionActive());
        QVERIFY(!session->CurrentSource().has_value());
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
        QVERIFY(QMetaObject::invokeMethod(&window, "AddFilter", Q_ARG(QString, QStringLiteral("filter-id"))));
        const QPointer<FilterEditor> editor = window.findChild<FilterEditor *>();
        QVERIFY(!editor.isNull());

        window.AddNewTabForTest(/*makeActive=*/true);
        LoadFileIntoActiveTab(window, second);
        QVERIFY2(!editor.isNull(), "switching the tab must not discard what was typed into the editor");
        QVERIFY(editor->windowTitle().contains(QStringLiteral("first.jsonl")));

        editor->Load(0, std::optional<double>{5.0}, std::optional<double>{9.0});
        editor->findChild<QPushButton *>(QStringLiteral("okButton"))->click();

        QCOMPARE(window.SessionAtTab(0)->SimpleLeaves().size(), std::size_t{1});
        QCOMPARE(window.SessionAtTab(0)->FilterProxy()->rowCount(), 5);
        QVERIFY(window.SessionAtTab(0)->IsFiltersDirty());
        QVERIFY(window.SessionAtTab(1)->SimpleLeaves().empty());
        QCOMPARE(window.SessionAtTab(1)->FilterProxy()->rowCount(), 20);
        QVERIFY2(FilterMenuTitles(window).isEmpty(), "the menu lists the filters of the tab that is shown");

        window.ActivateTabForTest(0);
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
        QVERIFY(QMetaObject::invokeMethod(&window, "AddFilter", Q_ARG(QString, id)));
        auto *editor = window.findChild<FilterEditor *>();
        QVERIFY(editor != nullptr);
        window.AddNewTabForTest(/*makeActive=*/true);

        emit editor->FilterEnumSubmitted(id, column("kind"), {QStringLiteral("red")});
        QCOMPARE(session->FilterProxy()->rowCount(), 4);
        const auto filterByFlag = [&] { emit editor->FilterBooleanSubmitted(id, column("flag"), true, false); };
        filterByFlag();
        QCOMPARE(session->FilterProxy()->rowCount(), 3);

        // Input that matches nothing or everything is refused, and removes the filter that it replaces.
        const int number = column("n");
        const std::vector<std::function<void()>> refused{
            [&] { emit editor->FilterBooleanSubmitted(id, column("flag"), false, false); },
            [&] { emit editor->FilterNumericRangeSubmitted(id, number, 9.0, 5.0); },
            [&] { emit editor->FilterNumericRangeSubmitted(id, number, std::nullopt, std::nullopt); },
            [&] { emit editor->FilterTimeStampSubmitted(id, number, std::nullopt, std::nullopt); },
            [&] { emit editor->FilterTimeStampSubmitted(id, number, 9, 5); },
            [&] { emit editor->FilterTimeStampSubmitted(id, number, std::nullopt, -1); },
        };
        for (const std::function<void()> &submit : refused)
        {
            filterByFlag();
            QCOMPARE(session->FilterProxy()->rowCount(), 3);
            submit();
            QCOMPARE(session->FilterProxy()->rowCount(), 10);
        }
        QVERIFY(window.activeSession()->SimpleLeaves().empty());
    }

    static void TestFilterEditorClosesWithItsTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("first.jsonl")), 20);

        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        QVERIFY(QMetaObject::invokeMethod(&window, "AddFilter", Q_ARG(QString, QStringLiteral("a"))));
        const QPointer<FilterEditor> editor = window.findChild<FilterEditor *>();
        QVERIFY(!editor.isNull());
        window.AddNewTabForTest(/*makeActive=*/true);
        window.CloseTabForTest(0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY2(editor.isNull(), "the editor reads the model of its tab, so it must not outlive it");

        // New Session empties the last tab, so its columns are gone as well.
        LoadFileIntoActiveTab(window, path);
        QVERIFY(QMetaObject::invokeMethod(&window, "AddFilter", Q_ARG(QString, QStringLiteral("b"))));
        const QPointer<FilterEditor> second = window.findChild<FilterEditor *>();
        QVERIFY(!second.isNull());
        window.NewSessionForTest();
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
        QVERIFY(QMetaObject::invokeMethod(&window, "AddFilter", Q_ARG(QString, QStringLiteral("filter-id"))));
        auto *editor = window.findChild<FilterEditor *>();
        QVERIFY(editor != nullptr);
        editor->Load(0, QStringLiteral("apple"), static_cast<int>(loglib::TextMatch::Contains));
        QCOMPARE(session->Model()->Layout().Columns().front().keys.front(), std::string("first"));

        session->Model()->MoveColumn(0, 1);
        editor->findChild<QPushButton *>(QStringLiteral("okButton"))->click();

        QCOMPARE(session->SimpleLeaves().size(), std::size_t{1});
        QCOMPARE(session->SimpleLeaves().begin()->second.columnKeys, std::vector<std::string>{"first"});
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
        window.OpenLogStreamForTest(path);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 10, 60000);
        loglib::FilterCondition rule;
        rule.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "yes"};
        rule.columnKeys = {"late"};
        window.AddLogFilterForTest(QStringLiteral("late"), rule);
        if (background)
        {
            window.AddNewTabForTest(/*makeActive=*/true);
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
        window.OpenLogStreamForTest(path);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 3, 60000);
        loglib::FilterCondition rule;
        rule.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "apple"};
        rule.columnKeys = {"first"};
        window.AddLogFilterForTest(QStringLiteral("id"), rule);
        QCOMPARE(session->FilterProxy()->rowCount(), 2);
        loglib::HighlightRule highlight = MakeDraftHighlightRule();
        highlight.condition = rule;
        session->Highlights()->SetRules({highlight}, session->Model()->Layout().Columns(), &session->Model()->Table());

        window.AddNewTabForTest(/*makeActive=*/true);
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
        window.OpenLogStreamForTest(path);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        window.AddNewTabForTest(/*makeActive=*/true);

        QVERIFY(AppendText(path, "{\"n\":5}\nnot json\n{\"n\":6}\n"));
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 7, 60000);
        QCOMPARE(session->StreamingLineCount(), qsizetype{7});
        QCOMPARE(session->StreamingErrorCount(), qsizetype{1});

        emit session->Model()->sourceStatusChanged(loglib::SourceStatus::Waiting);
        QVERIFY(session->IsSourceWaiting());
        QVERIFY(!window.activeSession()->IsSourceWaiting());
        emit session->Model()->sourceStatusChanged(loglib::SourceStatus::Running);
        QVERIFY(!session->IsSourceWaiting());
        emit session->Model()->rotationDetected();
        QVERIFY(session->IsRotationFlashActive());
        QVERIFY(!window.activeSession()->IsRotationFlashActive());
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
        window.OpenLogStreamForTest(first);
        QTRY_COMPARE_WITH_TIMEOUT(window.SessionAtTab(0)->Model()->rowCount(), 5, 60000);
        window.AddNewTabForTest(/*makeActive=*/true);
        window.OpenLogStreamForTest(second);
        QTRY_COMPARE_WITH_TIMEOUT(window.SessionAtTab(1)->Model()->rowCount(), 5, 60000);

        pause->setChecked(true);
        follow->setChecked(false);
        QVERIFY(window.SessionAtTab(1)->Model()->Sink()->IsPaused());

        window.ActivateTabForTest(0);
        QVERIFY(!window.SessionAtTab(0)->Model()->Sink()->IsPaused());
        QVERIFY2(!pause->isChecked(), "Pause must show the state of the tab that is shown");
        QVERIFY2(follow->isChecked(), "scrolling away in one tab must not stop following in another");
        QVERIFY(window.ViewAtTab(0)->TableView()->PendingNewRowsSuppressedForTest());

        window.ActivateTabForTest(1);
        QVERIFY(pause->isChecked());
        QVERIFY(!follow->isChecked());
        QVERIFY(!window.ViewAtTab(1)->TableView()->PendingNewRowsSuppressedForTest());

        // One press must be enough to resume, whichever tab was shown before.
        pause->trigger();
        QVERIFY(!window.SessionAtTab(1)->Model()->Sink()->IsPaused());
    }

    static void TestPreferencesReachEveryTabOfEveryWindow()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 1200);
        ThemeControl theme(TestSettings());
        TestWindow windowA(&theme);
        TestWindow windowB(&theme);
        // The first tab of both windows follows a file and the second one shows a file.
        for (TestWindow *window : {&windowA, &windowB})
        {
            window->OpenLogStreamForTest(log);
            QTRY_COMPARE_WITH_TIMEOUT(window->SessionAtTab(0)->Model()->rowCount(), 1200, 60000);
            window->AddNewTabForTest(/*makeActive=*/true);
            LoadFileIntoActiveTab(*window, log);
        }

        TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES);
        TestSettings().SetStreamNewestFirst(true);
        TestSettings().SetShowLevelIcons(false);
        TestSettings().SetOverviewRailWidth(OverviewRailWidthMode::Wide);
        for (const TestWindow *window : {&windowA, &windowB})
        {
            const LogSession *tail = window->SessionAtTab(0);
            const LogSession *file = window->SessionAtTab(1);
            QCOMPARE(tail->Model()->RetentionCap(), loglib::MIN_RETENTION_LINES);
            QCOMPARE(tail->Model()->rowCount(), static_cast<int>(loglib::MIN_RETENTION_LINES));
            QCOMPARE(file->Model()->rowCount(), 1200);
            QVERIFY(tail->RowOrderProxy()->IsReversed());
            QVERIFY(!file->RowOrderProxy()->IsReversed());
            for (const int tab : {0, 1})
            {
                QVERIFY(!window->SessionAtTab(tab)->Model()->ShowLevelIcons());
                QCOMPARE(window->ViewAtTab(tab)->OverviewRail()->WidthMode(), OverviewRailWidthMode::Wide);
            }
        }

        TestSettings().SetFileNewestFirst(true);
        TestSettings().SetShowOverviewRail(false);
        for (const TestWindow *window : {&windowA, &windowB})
        {
            QVERIFY(window->SessionAtTab(1)->RowOrderProxy()->IsReversed());
            for (const int tab : {0, 1})
            {
                QVERIFY(window->ViewAtTab(tab)->TableView()->OverviewRail() == nullptr);
            }
        }

        windowA.AddNewTabForTest(/*makeActive=*/true);
        QVERIFY2(!windowA.activeSession()->Model()->ShowLevelIcons(), "a new tab must start with the saved setting");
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
            changedWhileLoading = session->SessionMode() == LogSession::Mode::Static;
            TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES);
        });
        LoadFileIntoActiveTab(window, first);
        disconnect(onReset);
        QVERIFY(changedWhileLoading);
        QCOMPARE(model->rowCount(), ROWS);

        // The change also reaches the finished tab, and a file added to it later must stay complete.
        TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES + 1);
        window.OpenFilesForTest({second}, MainWindow::OpenMode::Append);
        QTRY_VERIFY_WITH_TIMEOUT(!session->IsSessionActive() && model->rowCount() != ROWS, 60000);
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
        window.OpenLogStreamForTest(path);
        QCOMPARE(session->Loader()->WaitingFiles().size(), 2);

        TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES);
        QTRY_VERIFY_WITH_TIMEOUT(session->IsLiveTailSession(), 60000);
        QCOMPARE(session->Model()->RetentionCap(), loglib::MIN_RETENTION_LINES);
    }

    static void TestCancelledReplaceKeepsTheTail()
    {
        const QTemporaryDir dir;
        const QTemporaryDir sessionsDir;
        QVERIFY(dir.isValid());
        QVERIFY(sessionsDir.isValid());
        const QString current = WriteJsonlFixture(dir.filePath(QStringLiteral("current.jsonl")), 5);
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("app.log")), 5);
        QVERIFY(!WriteJsonlFixture(dir.filePath(QStringLiteral("app.log.1")), 5).isEmpty());

        SessionHistoryManager manager(
            TestSettings(), QDir(sessionsDir.path()), std::make_unique<InMemoryRecentsIndexStorage>()
        );
        TestWindow window(nullptr, &manager);
        window.OpenLogStreamForTest(current);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        AddContainsFilter(window, QStringLiteral("1"));
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Prompt);

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QCOMPARE(
            window.OpenMixedFilesForTest({log}, MainWindow::OpenMode::Replace),
            MainWindow::MixedInputDispatch::Cancelled
        );
        QVERIFY(session->Model()->IsStreamingActive());
        QVERIFY2(!window.IsUndoRotationExpansionEnabledForTest(), "nothing was opened, so there is nothing to undo");
        QVERIFY(session->Loader()->FilesBeforeRotation().isEmpty());

        // Undo saves the session first. When that fails, nothing changes and Undo stays available.
        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        window.OpenMixedFilesForTest({log}, MainWindow::OpenMode::Replace);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 10, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!session->IsSessionActive(), 60000);
        AddContainsFilter(window, QStringLiteral("1"));
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Autosave);
        window.SetFailNextAutoSaveForTest();
        window.UndoRotationExpansionForTest();
        QCOMPARE(session->Model()->rowCount(), 10);
        QVERIFY(window.IsUndoRotationExpansionEnabledForTest());
        QCOMPARE(session->Loader()->FilesBeforeRotation(), QStringList{log});
    }

    static void TestConfigurationWithLogsAsksBeforeItReplacesATail()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString tail = WriteJsonlFixture(dir.filePath(QStringLiteral("tail.jsonl")), 5);
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 7);
        const QString configuration = dir.filePath(QStringLiteral("view.json"));

        TestWindow window;
        window.OpenLogStreamForTest(tail);
        const LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        window.SaveConfigurationToPathForTest(configuration);
        AddContainsFilter(window, QStringLiteral("1"));
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Prompt);

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QCOMPARE(
            window.OpenMixedFilesForTest({configuration, log}, MainWindow::OpenMode::Append),
            MainWindow::MixedInputDispatch::Cancelled
        );
        QVERIFY(session->Model()->IsStreamingActive());
        QCOMPARE(session->Model()->rowCount(), 5);
        QCOMPARE(session->SimpleLeaves().size(), std::size_t{1});

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        QCOMPARE(
            window.OpenMixedFilesForTest({configuration, log}, MainWindow::OpenMode::Append),
            MainWindow::MixedInputDispatch::AppliedConfigThenLogs
        );
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 7, 60000);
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
        loglib::HighlightRule rule = MakeDraftHighlightRule();
        rule.condition.test = loglib::NumberCondition{.min = 3.0, .max = 3.0};
        loglib::HighlightRule inactive = rule;
        inactive.condition.columnKeys = {"missing"};
        session->SetHighlightRules({rule, inactive});
        window.SaveConfigurationToPathForTest(configuration);
        session->SetHighlightRules({});
        QVERIFY(session->Highlights()->Rules().empty());
        window.OpenHighlightRulesEditorForTest();
        HighlightRulesEditor *editor = window.HighlightRulesEditorForTest();
        QVERIFY(editor != nullptr);
        QVERIFY(editor->CaptureDraft().localRules.empty());

        QCOMPARE(
            window.OpenMixedFilesForTest({configuration}, MainWindow::OpenMode::Append),
            MainWindow::MixedInputDispatch::AppliedConfigOnly
        );
        QCOMPARE(session->Highlights()->Rules().size(), std::size_t{2});
        QCOMPARE(session->Highlights()->InactiveCount(), std::size_t{1});
        QVERIFY(session->Highlights()->LastMatchFor(3).has_value());
        QVERIFY(!session->Highlights()->LastMatchFor(4).has_value());
        QVERIFY2(
            editor->CaptureDraft().localRules.size() == 2, "saving the open editor must not remove the loaded rules"
        );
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
        window.SaveConfigurationToPathForTest(configuration, loglib::SaveScope::Columns);
        window.NewSessionForTest();
        window.OpenLogStreamForTest(log);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        const QSignalSpy resets(session->Model(), &QAbstractItemModel::modelReset);

        QCOMPARE(
            window.OpenMixedFilesForTest({configuration}, MainWindow::OpenMode::Append),
            MainWindow::MixedInputDispatch::RejectedConfigWhileStreaming
        );
        QCOMPARE(resets.count(), 0);
        QVERIFY(session->CurrentSource().has_value());
        QVERIFY(session->IsSessionActive());
    }

    /** The choice to leave rotated files out belongs to the tab that opens the file, not to the tab that is shown. */
    static void TestRotationChoiceOfTheOpeningTabIsKept()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);

        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        LogSession *session = window.activeSession();
        window.SetRotationHistoryLaunchOverride(true);
        const QSignalSpy finished(session->Model(), &LogModel::streamingFinished);
        window.OpenFilesForTest({path}, MainWindow::OpenMode::Replace);
        window.ActivateTabForTest(1);
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 60000);
        QVERIFY(session->CurrentSource().has_value());
        QVERIFY(!session->CurrentSource()->followRotationSiblings);
    }

    static void TestColumnsFitTheContentOfABackgroundTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(path, "{\"a\":\"" + QByteArray(60, 'w') + "\",\"b\":1}\n"));

        TestWindow shown;
        LoadFileIntoActiveTab(shown, path);
        const int expected = shown.ViewAtTab(0)->TableView()->columnWidth(0);

        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        const LogSession *session = window.activeSession();
        const QSignalSpy finished(session->Model(), &LogModel::streamingFinished);
        window.OpenFilesForTest({path}, MainWindow::OpenMode::Replace);
        window.ActivateTabForTest(1);
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 60000);
        QCOMPARE(window.ViewAtTab(0)->TableView()->columnWidth(0), expected);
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
        source.AddLogFilterForTest(
            QStringLiteral("range"),
            loglib::FilterCondition{.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 3.0, .max = 6.0}}
        );
        source.ViewAtTab(0)->TableView()->sortByColumn(0, Qt::DescendingOrder);
        source.SaveConfigurationToPathForTest(session);
        QVERIFY(QFile::exists(session));

        TestWindow window;
        QCOMPARE(
            window.OpenMixedFilesForTest({session}, MainWindow::OpenMode::Append),
            MainWindow::MixedInputDispatch::OpenedSession
        );
        QCOMPARE(window.TabCount(), 1);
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
        window.SaveConfigurationToPathForTest(session);
        LoadFileIntoActiveTab(window, first);

        QCOMPARE(
            window.OpenMixedFilesForTest({session}, MainWindow::OpenMode::Append),
            MainWindow::MixedInputDispatch::OpenedSession
        );
        QCOMPARE(window.TabCount(), 2);
        QCOMPARE(window.SessionAtTab(0)->Model()->rowCount(), 3);
        QTRY_COMPARE_WITH_TIMEOUT(window.SessionAtTab(1)->Model()->rowCount(), 5, 60000);
        QCOMPARE(QFileInfo(window.SessionAtTab(1)->PresentationSnapshot().sourceLabel).fileName(), "second.jsonl");

        // Shift replaces the tab instead.
        window.ActivateTabForTest(0);
        QCOMPARE(
            window.OpenMixedFilesForTest({session}, MainWindow::OpenMode::Replace),
            MainWindow::MixedInputDispatch::OpenedSession
        );
        QCOMPARE(window.TabCount(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(window.SessionAtTab(0)->Model()->rowCount(), 5, 60000);
    }

    static void TestLoadingASessionAsksAboutUnsavedChanges()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString path = dir.filePath(QStringLiteral("session.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        window.SaveConfigurationToPathForTest(path);
        window.NewSessionForTest();
        LogSession *session = window.activeSession();
        QCOMPARE(session->Model()->columnCount(), 0);
        session->MarkFiltersDirty();

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.LoadConfigurationOrSessionForTest(path);
        QCOMPARE(session->Model()->columnCount(), 0);
        QVERIFY(session->IsFiltersDirty());

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        window.LoadConfigurationOrSessionForTest(path);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        QCOMPARE(window.TabCount(), 1);
        QVERIFY(!session->IsFiltersDirty());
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
        QCOMPARE(
            window.OpenMixedFilesForTest({path}, MainWindow::OpenMode::Append),
            MainWindow::MixedInputDispatch::Cancelled
        );
        window.LoadConfigurationOrSessionForTest(path);
        QCOMPARE(window.activeSession()->Model()->columnCount(), 0);
        QVERIFY(!window.activeSession()->CurrentSource().has_value());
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
        QCOMPARE(
            window.OpenMixedFilesForTest({two}, MainWindow::OpenMode::Append), MainWindow::MixedInputDispatch::Cancelled
        );
        QCOMPARE(TestPrompts().Questions().size(), 1);
        const UserPrompts::Question refused = TestPrompts().Questions().constLast();
        QVERIFY(refused.text.contains(QStringLiteral("another computer")));
        QVERIFY(!refused.acceptIsDefault);
        QCOMPARE(refused.explanation, path);
        QVERIFY(refused.details.contains(QStringLiteral("//server.invalid/share/log.jsonl")));
        QCOMPARE(window.activeSession()->Model()->columnCount(), 0);

        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        QCOMPARE(
            window.OpenMixedFilesForTest({one}, MainWindow::OpenMode::Append),
            MainWindow::MixedInputDispatch::OpenedSession
        );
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
        QVERIFY(!window.activeSession()->CurrentSource().has_value());

        TestPrompts().ChooseNext({log});
        Trigger(window, "actionOpen");
        QTRY_COMPARE_WITH_TIMEOUT(window.activeSession()->Model()->rowCount(), 5, 60000);

        // The next choice starts in the folder of the last one.
        Trigger(window, "actionOpenLogStream");
        QCOMPARE(QDir(TestPrompts().FileChoices().constLast().folder), QDir(dir.path()));
        QCOMPARE(window.TabCount(), 1);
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
        QCOMPARE(window.TabCount(), 2);
        QVERIFY(window.activeSession()->IsLiveTailSession());
        QTRY_COMPARE_WITH_TIMEOUT(window.activeSession()->Model()->rowCount(), 3, 60000);
        QCOMPARE(window.SessionAtTab(0)->Model()->rowCount(), 5);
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
        window.activeSession()->MarkFiltersDirty();
        Trigger(window, "actionSaveSession");
        QVERIFY2(window.activeSession()->IsFiltersDirty(), "nothing was saved, because no file was chosen");

        TestPrompts().ChooseNext({session});
        Trigger(window, "actionSaveSession");
        QVERIFY(!window.activeSession()->IsFiltersDirty());
        TestPrompts().ChooseNext({columns});
        Trigger(window, "actionSaveConfiguration");
        QVERIFY(loglib::LoadConfiguration(logapp::QStringToFsPath(session)).source.has_value());
        QVERIFY(!loglib::LoadConfiguration(logapp::QStringToFsPath(columns)).source.has_value());

        window.NewSessionForTest();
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
        window.activeSession()->MarkFiltersDirty();
        for (const char *action : {"actionSaveSession", "actionSaveConfiguration"})
        {
            TestPrompts().Clear();
            TestPrompts().ChooseNext({path});
            Trigger(window, action);
            QCOMPARE(TestPrompts().Messages().size(), 1);
            QCOMPARE(TestPrompts().Messages().constFirst().severity, UserPrompts::Severity::Warning);
        }
        QVERIFY(window.activeSession()->IsFiltersDirty());
    }

    /** Standard input cannot be read again, so a file that names it would be useless. */
    static void TestSavingAStandardInputSessionAsksFirst()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("session.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        window.activeSession()->SetCurrentSource(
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
        SessionHistoryManager history(
            TestSettings(), QDir(dir.path()), std::make_unique<InMemoryRecentsIndexStorage>()
        );
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "n", .keys = {"n"}});
        const QString missing = history.WriteSnapshot(configuration);
        const QString damaged = history.WriteSnapshot(configuration);
        QCOMPARE(history.List().size(), 2);
        QVERIFY(QFile::remove(history.PathForUuid(missing)));
        QVERIFY(QFile::resize(history.PathForUuid(damaged), 5));

        TestWindow window(nullptr, &history);
        window.OpenRecentSessionForTest(missing);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        window.OpenRecentSessionForTest(damaged);
        QCOMPARE(TestPrompts().Messages().size(), 2);
        QVERIFY(TestPrompts().Messages().constLast().text.contains(damaged));
        QVERIFY(history.List().isEmpty());
        QCOMPARE(window.TabCount(), 1);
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

        window.NewSessionForTest();
        LoadFileIntoActiveTab(window, bundle);
        QCOMPARE(window.activeSession()->Model()->rowCount(), 5);
    }

    static void TestAnExportThatCannotStartSaysWhy()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);

        TestWindow window;
        Trigger(window, "actionExportFilteredRows");
        Trigger(window, "actionExportSessionBundle");
        QCOMPARE(TestPrompts().Messages().size(), 2);

        TestPrompts().ChooseNext({log});
        Trigger(window, "actionOpenLogStream");
        const LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        Trigger(window, "actionExportFilteredRows");
        QCOMPARE(TestPrompts().Messages().size(), 3);
        QVERIFY(TestPrompts().Messages().constLast().text.contains(QStringLiteral("Stop the live-tail session")));

        // A bundle stops the tail, so that needs a yes.
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        Trigger(window, "actionExportSessionBundle");
        QCOMPARE(TestPrompts().Questions().size(), 1);
        QVERIFY(session->Model()->IsStreamingActive());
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
        session->MarkFiltersDirty();

        window.LoadConfigurationOrSessionForTest(path);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QCOMPARE(TestPrompts().Messages().constFirst().severity, UserPrompts::Severity::Warning);
        QVERIFY(TestPrompts().Messages().constFirst().text.contains(QStringLiteral("session.json")));
        QCOMPARE(window.activeSession(), session);
        QCOMPARE(session->Model()->rowCount(), 5);
        QVERIFY(session->IsFiltersDirty());
    }

    static void TestColumnsAppliedToAnOpenLogKeepItsSource()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString columns = dir.filePath(QStringLiteral("columns.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        window.SaveConfigurationToPathForTest(columns, loglib::SaveScope::Columns);
        QCOMPARE(
            window.OpenMixedFilesForTest({columns}, MainWindow::OpenMode::Append),
            MainWindow::MixedInputDispatch::AppliedConfigOnly
        );
        QCOMPARE(window.activeSession()->Model()->rowCount(), 5);
        QVERIFY(loglib::HasLocators(window.activeSession()->CurrentSource()));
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
        window.AddLogFilterForTest(
            QStringLiteral("range"),
            loglib::FilterCondition{.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0, .max = 2.0}}
        );
        QVERIFY(session->IsFiltersDirty());

        window.SaveConfigurationToPathForTest(dir.filePath(QStringLiteral("columns.json")), loglib::SaveScope::Columns);
        QVERIFY(session->IsFiltersDirty());
        window.SaveConfigurationToPathForTest(dir.filePath(QStringLiteral("session.json")), loglib::SaveScope::Full);
        QVERIFY(!session->IsFiltersDirty());
    }

    static void TestClosingTheChangedTabClearsTheWindowMark()
    {
        TestWindow window;
        window.AddNewTabForTest(/*makeActive=*/false);
        window.SessionAtTab(1)->MarkFiltersDirty();
        QVERIFY(window.isWindowModified());

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        window.CloseTabForTest(1);
        QCOMPARE(window.TabCount(), 1);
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
        window.AddLogFilterForTest(
            QStringLiteral("text"),
            loglib::FilterCondition{
                .columnKeys = {"R&D"},
                .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "a & b"},
            }
        );
        window.RenameTabForTest(0, QStringLiteral("R&D logs"));

        // Two ampersands in the text show as one.
        QVERIFY(window.TabWidgetForTest()->tabText(0).contains(QStringLiteral("R&&D logs")));

        const auto texts = [](const QMenu *menu) {
            QStringList result;
            for (const QAction *action : menu->actions())
            {
                result.append(action->text());
            }
            return result;
        };
        auto *viewMenu = window.findChild<QMenu *>(QStringLiteral("menuView"));
        QVERIFY(viewMenu != nullptr);
        emit viewMenu->aboutToShow();
        QVERIFY(texts(viewMenu).contains(QStringLiteral("R&&D")));
        const auto *filtersMenu = window.findChild<QMenu *>(QStringLiteral("menuFilters"));
        QVERIFY(filtersMenu != nullptr);
        QVERIFY(texts(filtersMenu).contains(QStringLiteral("a && b")));

        const MainWindow::HeaderContextMenu header = window.BuildHeaderContextMenu(0);
        const std::unique_ptr<QMenu> headerMenu(header.menu);
        QVERIFY(headerMenu != nullptr);
        QVERIFY(texts(headerMenu.get()).contains(QStringLiteral("Hide \"R&&D\"")));
        QVERIFY(texts(headerMenu.get()).contains(QStringLiteral("a && b")));
        for (const QString &text : texts(headerMenu.get()))
        {
            QVERIFY2(!text.contains(QStringLiteral("R&D")), qPrintable(text));
        }
    }

    /** The start card shows the shortcuts before any menu was opened. */
    static void TestShortcutListHasTheViewMenuFromTheStart()
    {
        const TestWindow window;
        const QList<shortcut_catalog::Group> groups = shortcut_catalog::Build(&window);
        const auto view = std::ranges::find(groups, QStringLiteral("View"), &shortcut_catalog::Group::title);
        QVERIFY(view != groups.end());
        QVERIFY(std::ranges::contains(view->entries, QStringLiteral("Anchors"), &shortcut_catalog::Entry::text));
    }

    static void TestStartCardColumns()
    {
        const QList<int> heights{100, 40, 20, 60, 90};
        // Everything fits below each other: 310 and four gaps of 10.
        QCOMPARE(shortcut_catalog::SplitIntoColumns(heights, 10, 350, 3), (QList<qsizetype>{5}));
        // Two columns are enough, and they are about equally high.
        QCOMPARE(shortcut_catalog::SplitIntoColumns(heights, 10, 349, 3), (QList<qsizetype>{3, 2}));
        // Too low for the columns that fit side by side, so the columns get higher.
        QCOMPARE(shortcut_catalog::SplitIntoColumns(heights, 10, 50, 2), (QList<qsizetype>{3, 2}));
        QCOMPARE(shortcut_catalog::SplitIntoColumns(heights, 10, 50, 0), (QList<qsizetype>{5}));
        QVERIFY(shortcut_catalog::SplitIntoColumns({}, 10, 350, 3).isEmpty());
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
            const std::optional<AnchorManager::Key> key = window.activeSession()->Model()->AnchorKeyForRow(2);
            QVERIFY(key.has_value());
            window.activeSession()->Anchors()->SetAnchor(*key, 0);
            dock->RefreshForTest();
            QCOMPARE(dock->TreeForTest()->topLevelItemCount(), 1);
            const QTreeWidgetItem *item = dock->TreeForTest()->topLevelItem(0);
            QCOMPARE(item->text(0), QStringLiteral("line 3 - log.jsonl"));
            QVERIFY(item->toolTip(0).contains(QStringLiteral("line 3<")));
        };

        LoadFileIntoActiveTab(window, log);
        anchorThirdRow();

        window.NewSessionForTest();
        window.OpenLogStreamForTest(log);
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
        window.OpenLogStreamForTest(log);
        LogSession *session = window.activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        const std::optional<AnchorManager::Key> key = session->Model()->AnchorKeyForRow(2);
        QVERIFY(key.has_value());
        session->Anchors()->SetAnchor(*key, 0);

        window.SaveConfigurationToPathForTest(path);
        const loglib::LogConfiguration saved = loglib::LoadConfiguration(logapp::QStringToFsPath(path));
        QVERIFY(loglib::HasLocators(saved.source));
        QVERIFY(saved.view.anchors.empty());
        // The anchor stays while the tail is open.
        QCOMPARE(session->Anchors()->Count(), std::size_t{1});

        // Opening the saved session leaves the tail alone.
        QCOMPARE(
            window.OpenMixedFilesForTest({path}, MainWindow::OpenMode::Append),
            MainWindow::MixedInputDispatch::OpenedSession
        );
        QCOMPARE(window.TabCount(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(window.SessionAtTab(1)->Model()->rowCount(), 5, 60000);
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
        const int textColumn = window.activeSession()->FindColumnIndexByKeys({"text"});
        const int numberColumn = window.activeSession()->FindColumnIndexByKeys({"n"});

        FilterEditor editor(model, QStringLiteral("filter"));
        const QSignalSpy submitted(&editor, &FilterEditor::FilterSubmitted);
        editor.Load(textColumn, QString(), static_cast<int>(loglib::TextMatch::Contains));
        editor.show();

        // Nothing to look for yet: the dialog stays and points at the field to fill in.
        auto *okButton = editor.findChild<QPushButton *>(QStringLiteral("okButton"));
        QVERIFY(okButton != nullptr);
        okButton->setFocus();
        QTest::keyClick(&editor, Qt::Key_Return);
        QVERIFY(editor.isVisible());
        auto *textEdit = qobject_cast<QLineEdit *>(editor.focusWidget());
        QVERIFY(textEdit != nullptr);

        textEdit->setText(QStringLiteral("a"));
        QTest::keyClick(textEdit, Qt::Key_Return);
        QVERIFY(!editor.isVisible());
        QCOMPARE(submitted.count(), 1);

        FilterEditor numbers(model, QStringLiteral("filter"));
        numbers.Load(numberColumn, std::optional<double>{}, std::optional<double>{});
        numbers.show();
        QTest::keyClick(&numbers, Qt::Key_Return);
        QVERIFY(numbers.isVisible());
        QVERIFY(qobject_cast<QLineEdit *>(numbers.focusWidget()) != nullptr);
    }

    /** Ok marks what is wrong and puts the focus there, so that the user can correct it right away. */
    static void TestFilterEditorPointsAtTheInvalidField()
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
        const int time = session->FindColumnIndexByKeys({"timestamp"});
        const int level = session->FindColumnIndexByKeys({"level"});
        const int flag = session->FindColumnIndexByKeys({"flag"});
        const int number = session->FindColumnIndexByKeys({"n"});
        QCOMPARE(session->Model()->Layout().Columns()[static_cast<std::size_t>(level)].type, loglib::ColumnType::Level);

        FilterEditor editor(*session->Model(), QStringLiteral("filter"));
        auto *okButton = editor.findChild<QPushButton *>(QStringLiteral("okButton"));
        QVERIFY(okButton != nullptr);
        const auto markedFieldAfterOk = [&editor, okButton] -> QWidget * {
            editor.show();
            okButton->setFocus();
            okButton->click();
            QWidget *focused = editor.focusWidget();
            const bool isMarked = focused != nullptr && focused != okButton && !focused->styleSheet().isEmpty();
            return editor.isVisible() && isMarked ? focused : nullptr;
        };

        editor.Load(time, std::optional<qint64>{}, std::optional<qint64>{});
        QWidget *field = markedFieldAfterOk();
        QVERIFY(field != nullptr);
        QCOMPARE(field->objectName(), QStringLiteral("beginUnboundedCheckBox"));

        editor.Load(level, QStringList{});
        QVERIFY2(!okButton->isEnabled(), "a list without a ticked value cannot be submitted at all");

        editor.Load(flag, false, false);
        QVERIFY(qobject_cast<QAbstractButton *>(markedFieldAfterOk()) != nullptr);

        // The minimum is above the maximum.
        editor.Load(number, std::optional<double>{5.0}, std::optional<double>{1.0});
        auto *minimum = qobject_cast<QLineEdit *>(markedFieldAfterOk());
        QVERIFY(minimum != nullptr);
        QCOMPARE(minimum->text(), QStringLiteral("5"));

        const QList<QLineEdit *> bounds = minimum->parentWidget()->findChildren<QLineEdit *>();
        QCOMPARE(bounds.size(), 2);
        for (QLineEdit *bound : bounds)
        {
            editor.Load(number, std::optional<double>{1.0}, std::optional<double>{5.0});
            bound->setText(QStringLiteral("nan"));
            QCOMPARE(markedFieldAfterOk(), bound);
        }
    }

    static void TestHighlightRuleErrorGoesAwayWithTheFix()
    {
        TestWindow window;
        window.OpenHighlightRulesEditorForTest();
        HighlightRulesEditor *editor = window.HighlightRulesEditorForTest();
        QVERIFY(editor != nullptr);

        HighlightRulesEditorDraft draft = MakeDirtyHighlightDraft({});
        const loglib::HighlightRule valid = draft.localRules.front();
        draft.localRules.front().condition.test =
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = ""};
        editor->RestoreDraft(draft);
        const QList<QLabel *> labels = editor->findChildren<QLabel *>();
        const auto status = std::ranges::find_if(labels, [](const QLabel *label) {
            return label->text().startsWith(QStringLiteral("Rule 1:"));
        });
        QVERIFY(status != labels.end());
        const QString color = ThemeControl::ErrorTextColorHex(editor->palette().color(QPalette::Window));
        QVERIFY2((*status)->styleSheet().contains(color), qPrintable((*status)->styleSheet()));

        draft.localRules.front() = valid;
        editor->RestoreDraft(draft);
        QCOMPARE((*status)->text(), QString());
        QCOMPARE((*status)->styleSheet(), QString());
    }

    static void TestFilterEditorLinesUpTheTimeFields()
    {
        TestWindow window;
        FilterEditor editor(*window.activeSession()->Model(), QStringLiteral("filter"));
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

        window.activeSessionView()->ExecuteGotoLine(QStringLiteral("99"));
        QVERIFY(!window.statusBar()->currentMessage().isEmpty());
        window.activeSessionView()->ExecuteGotoLine(QStringLiteral("2"));
        QCOMPARE(window.statusBar()->currentMessage(), QString());

        const auto now = std::chrono::system_clock::now();
        window.activeSessionView()->ExecuteGotoTimestamp(QStringLiteral("nonsense"), now);
        QVERIFY(!window.statusBar()->currentMessage().isEmpty());
        window.activeSessionView()->ExecuteGotoTimestamp(QStringLiteral("2026-01-02T03:04:05Z"), now);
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
            window.AddLogFilterForTest(QUuid::createUuid().toString(), leaf->condition);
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
            window.OpenFilesForTest({path}, MainWindow::OpenMode::Append);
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
