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
#include "models/highlight_rule_set.hpp"
#include "models/histogram_model.hpp"
#include "models/log_model.hpp"
#include "models/parse_error_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_description.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session_edits.hpp"
#include "session_tabs_helpers.hpp"
#include "settings/remembered_state.hpp"
#include "settings/shortcut_catalog.hpp"
#include "support/qstring_path.hpp"
#include "tabs/session_archive.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "views/column_view.hpp"
#include "views/find_bar.hpp"
#include "views/goto_navigator.hpp"
#include "views/log_session_view.hpp"
#include "views/overview_rail_widget.hpp"
#include "views/progress_strip.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/table/log_table.hpp>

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

#include <exception>
#include <memory>
#include <string>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

namespace
{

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

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionExporterWindowTest : public QObject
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
        ExportBundle(*window.ActiveSession(), temp.filePath(QStringLiteral("a.slvbundle")));
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(!viewA->IsContentEnabled());

        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.ActiveSession(), sessionB);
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
        ExportBundle(*window.ActiveSession(), temp.filePath(QStringLiteral("a.slvbundle")));
        window.Tabs()->setCurrentIndex(1);
        ExportBundle(*window.ActiveSession(), temp.filePath(QStringLiteral("b.slvbundle")));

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
        ExportBundle(*window.ActiveSession(), temp.filePath(QStringLiteral("a.slvbundle")));
        window.Tabs()->setCurrentIndex(1);
        ExportBundle(*window.ActiveSession(), temp.filePath(QStringLiteral("b.slvbundle")));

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
        ExportBundle(*window.ActiveSession(), temp.filePath(QStringLiteral("a.slvbundle")));
        window.Tabs()->setCurrentIndex(1);
        ExportBundle(*window.ActiveSession(), temp.filePath(QStringLiteral("b.slvbundle")));

        QTRY_VERIFY_WITH_TIMEOUT(!sessionB->Exporter()->IsRunning(), 60000);
        QVERIFY(viewB->IsContentEnabled());
        if (sessionA->Exporter()->IsRunning())
        {
            QVERIFY(!viewA->IsContentEnabled());
        }
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);
        QVERIFY(viewA->IsContentEnabled());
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
        QCOMPARE(window.ActiveSession(), sessionB);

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
        QCOMPARE(window.ActiveSession(), sessionB);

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
        QCOMPARE(window.ActiveSession(), sessionB);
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
        QCOMPARE(window.ActiveSession(), sessionB);

        const QStringList activeFilterTitles = FilterMenuTitles(window);
        const QString statusText = window.statusBar()->currentMessage();

        window.Tabs()->setCurrentIndex(0);
        ExportBundle(*window.ActiveSession(), temp.filePath(QStringLiteral("a.slvbundle")));
        QVERIFY(sessionA->Exporter()->IsRunning());
        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.ActiveSession(), sessionB);
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);

        QCOMPARE(window.ActiveSession(), sessionB);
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
        QCOMPARE(window.ActiveSession(), sessionB);

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
        QVERIFY2(
            !sessionA->Loader()->OpenFailures().empty(),
            "A background decompression failure must be recorded on the originating session."
        );
        QVERIFY(sessionB->Loader()->OpenFailures().empty());
        QCOMPARE(sessionB->ParseErrors()->rowCount(), 0);
        QVERIFY(window.Tabs()->Notices().Of(sessionB->InstanceId()).IsEmpty());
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
        const SessionExporter *exporter = window.ActiveSession()->Exporter();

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
        QCOMPARE(window.ActiveSession()->Model()->rowCount(), 5);
    }

    static void TestHiddenColumnsAreExportedOnRequest()
    {
        const QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const QString log = folder.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(log, "{\"n\":0,\"msg\":\"a\"}\n"));
        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        const LogSession *const session = window.ActiveSession();
        window.ActiveView()->Columns().SetVisible(FindColumnByKeys(*session->Model(), {"msg"}), false);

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
};

QTEST_MAIN(SessionExporterWindowTest)
#include "session_exporter_window_test.moc"
