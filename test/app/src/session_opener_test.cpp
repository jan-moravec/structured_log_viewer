/** Tests for which tab a source goes to, and for what the user is told about it. */

#include "models/anchor_manager.hpp"
#include "models/log_model.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "tabs/session_opener.hpp"
#include "test_services.hpp"
#include "test_session_tabs.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/error.hpp>

#include <QAbstractButton>
#include <QDir>
#include <QFile>
#include <QHeaderView>
#include <QLabel>
#include <QMimeData>
#include <QSignalSpy>
#include <QTest>
#include <QUrl>

#include <optional>
#include <system_error>

using namespace logapp;

using namespace apptest_support;
using Mode = SessionOpener::Mode;
using Outcome = SessionOpener::Outcome;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionOpenerTest : public QObject
{
    Q_OBJECT

private:
    std::optional<TestSessionTabs> mTest;
    SessionOpener *mOpener = nullptr;

    [[nodiscard]] LogSession *Session() const
    {
        return mTest->tabs->ActiveSession();
    }

    /** Opens a log and saves the session of it to a file. Returns the path of that file. */
    [[nodiscard]] QString SaveSessionOf(const QString &log, int rows) const
    {
        mOpener->Open({log});
        if (!TestSessionTabs::WaitForRows(Session(), rows))
        {
            return {};
        }
        const QString path = mTest->Path(QStringLiteral("session.json"));
        Session()->SaveToFile(path, loglib::SaveScope::Full);
        return path;
    }

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        TestPrompts().Clear();
        mTest.emplace();
        mOpener = new SessionOpener(mTest->tabs, mTest->archive, mTest->services, &mTest->window);
    }

    void cleanup()
    {
        mTest.reset();
    }

    void TestASecondLogGetsATabOfItsOwn()
    {
        const QString first = mTest->WriteLog(QStringLiteral("a.jsonl"), 3);
        const QString second = mTest->WriteLog(QStringLiteral("b.jsonl"), 5);
        QCOMPARE(mOpener->Open({first}), Outcome::OpenedLogs);
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        QCOMPARE(mOpener->Open({second}), Outcome::OpenedLogs);
        QCOMPARE(mTest->tabs->count(), 2);
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 5));
        QCOMPARE(mTest->tabs->SessionAt(0)->Model()->rowCount(), 3);

        TestPrompts().ChooseNext({first});
        mOpener->ChooseFilesToAdd();
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 8));
        QCOMPARE(mTest->tabs->count(), 2);
    }

    void TestALogOpenedOverAStreamLeavesItRunning()
    {
        Session()->Loader()->OpenLiveTail(mTest->WriteLog(QStringLiteral("tail.jsonl"), 3));
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 3, TestSessionTabs::TIMEOUT_MS);
        LogSession *const stream = Session();
        // A stream cannot take files, also if a caller asks for it.
        QCOMPARE(mOpener->Open({mTest->WriteLog(QStringLiteral("a.jsonl"), 5)}, Mode::AddToTab), Outcome::OpenedLogs);
        QCOMPARE(mTest->tabs->count(), 2);
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 5));
        QVERIFY(stream->Source().IsLive());
        QCOMPARE(stream->Model()->rowCount(), 3);
    }

    void TestADropOpensLocalFilesOnly()
    {
        QMimeData data;
        QVERIFY(!SessionOpener::AcceptsDrop(data));
        data.setUrls({QUrl(QStringLiteral("https://example.com/a.jsonl"))});
        QVERIFY(!SessionOpener::AcceptsDrop(data));
        data.setUrls({QUrl::fromLocalFile(mTest->WriteLog(QStringLiteral("a.jsonl"), 3))});
        QVERIFY(SessionOpener::AcceptsDrop(data));
        mOpener->OpenDropped(data);
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        QCOMPARE(mTest->tabs->count(), 1);
        mOpener->OpenDropped(data);
        QCOMPARE(mTest->tabs->count(), 2);
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
    }

    void TestAConfigurationFromTheMenuKeepsTheRows()
    {
        mOpener->Open({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        mOpener->LoadConfiguration(WriteConfiguration());
        QCOMPARE(mTest->tabs->count(), 1);
        QCOMPARE(Session()->Model()->rowCount(), 3);
    }

    /** Writes a log with a column that no other log has. */
    [[nodiscard]] QString WriteLogWithKey(const QString &name, const QByteArray &key) const
    {
        QFile file(mTest->Path(name));
        const QByteArray line = "{\"" + key + "\":1}\n";
        return file.open(QIODevice::WriteOnly) && file.write(line) == line.size() ? file.fileName() : QString();
    }

    [[nodiscard]] QStringList ThreeLogs() const
    {
        return {
            WriteLogWithKey(QStringLiteral("c.jsonl"), "c"),
            WriteLogWithKey(QStringLiteral("a.jsonl"), "a"),
            WriteLogWithKey(QStringLiteral("b.jsonl"), "b"),
        };
    }

    void TestSeveralLogsCanBeGivenTabsOfTheirOwn()
    {
        mOpener->Open(ThreeLogs());
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        QCOMPARE(Session()->Loader()->MergedLogs().size(), std::size_t{3});
        const auto *const notice = mTest->tabs->ActiveView()->findChild<QWidget *>(QStringLiteral("mergedLogsNotice"));
        QVERIFY(notice != nullptr && !notice->isHidden());

        LogSession *const first = Session();
        mOpener->OpenInSeparateTabs(first);
        QCOMPARE(mTest->tabs->count(), 3);
        QCOMPARE(mTest->tabs->currentIndex(), 0);
        const QStringList keys{QStringLiteral("c"), QStringLiteral("a"), QStringLiteral("b")};
        for (int i = 0; i < 3; ++i)
        {
            LogSession *const session = mTest->tabs->SessionAt(i);
            QVERIFY(TestSessionTabs::WaitForRows(session, 1));
            QCOMPARE(session->Model()->columnCount(), 1);
            QCOMPARE(session->Model()->headerData(0, Qt::Horizontal).toString(), keys[i]);
            QVERIFY(session->Loader()->MergedLogs().empty());
        }
        QVERIFY(notice->isHidden());
    }

    /** Logs with a time are sorted when they have loaded, which is not something the user did. */
    void TestLogsWithATimeCanBeGivenTabsOfTheirOwn()
    {
        QStringList logs;
        for (const char *const name : {"late.jsonl", "early.jsonl"})
        {
            QFile file(mTest->Path(QString::fromLatin1(name)));
            QVERIFY(file.open(QIODevice::WriteOnly));
            const QByteArray hour = file.fileName().contains(QStringLiteral("late")) ? "12" : "09";
            file.write("{\"msg\":\"x\",\"timestamp\":\"2026-01-02T" + hour + ":00:00Z\",\"level\":\"info\"}\n");
            logs.append(file.fileName());
        }
        mOpener->Open(logs);
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 2));
        QTRY_VERIFY(!Session()->Source().IsActive());
        QCOMPARE(Session()->Loader()->MergedLogs().size(), std::size_t{2});
    }

    void TestALogThatCannotBeOpenedIsNotCounted()
    {
        QStringList logs = ThreeLogs();
        logs.insert(1, mTest->Path(QStringLiteral("missing.jsonl")));
        mOpener->Open(logs);
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        QTRY_COMPARE(Session()->Loader()->OpenFailures().size(), std::size_t{1});
        QCOMPARE(Session()->Loader()->MergedLogs().size(), std::size_t{3});

        // One log alone needs no tab of its own.
        mOpener->Open({logs.first(), mTest->Path(QStringLiteral("missing.jsonl"))});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 1));
        QTRY_COMPARE(Session()->Loader()->OpenFailures().size(), std::size_t{1});
        QVERIFY(Session()->Loader()->MergedLogs().empty());

        mOpener->Open({mTest->Path(QStringLiteral("missing.jsonl")), mTest->Path(QStringLiteral("gone.jsonl"))});
        QTRY_COMPARE(Session()->Loader()->OpenFailures().size(), std::size_t{2});
        QVERIFY(Session()->Loader()->MergedLogs().empty());
    }

    void TestRotatedPartsAreOneLog()
    {
        const QString log = mTest->WriteLog(QStringLiteral("app.log"), 2);
        const QString older = mTest->WriteLog(QStringLiteral("app.log.1"), 3);
        mOpener->Open({older, log});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 5));
        QVERIFY(Session()->Loader()->MergedLogs().empty());
    }

    void TestTheOfferEndsWithTheFirstThingThatWouldBeLost_data()
    {
        QTest::addColumn<QString>("change");
        for (const char *const change : {"filter", "highlight rule", "sort", "moved column", "name", "anchor"})
        {
            QTest::newRow(change) << QString::fromLatin1(change);
        }
    }

    void TestTheOfferEndsWithTheFirstThingThatWouldBeLost()
    {
        QFETCH(const QString, change);
        mOpener->Open(ThreeLogs());
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        QTRY_VERIFY(!Session()->Source().IsActive());
        QVERIFY(!Session()->Loader()->MergedLogs().empty());
        LogTableView *const table = mTest->tabs->ActiveView()->TableView();
        if (change == QStringLiteral("filter"))
        {
            Session()->Filters().Set(
                "range", {.condition = {.columnKeys = {"a"}, .test = loglib::NumberCondition{.min = 0.0}}}
            );
        }
        else if (change == QStringLiteral("highlight rule"))
        {
            Session()->SetHighlightRules({{.name = "rule"}});
        }
        else if (change == QStringLiteral("sort"))
        {
            table->sortByColumn(0, Qt::AscendingOrder);
        }
        else if (change == QStringLiteral("moved column"))
        {
            table->horizontalHeader()->moveSection(0, 1);
        }
        else if (change == QStringLiteral("name"))
        {
            Session()->SetCustomTabLabel(QStringLiteral("merged"));
        }
        else
        {
            QVERIFY(Session()->Anchors()->SetAnchor(*Session()->Model()->Anchors().KeyOf(0), 1));
        }
        QVERIFY(Session()->Loader()->MergedLogs().empty());
    }

    void TestATabWithAViewGetsNoOffer()
    {
        mOpener->LoadConfiguration(WriteConfiguration());
        mOpener->Open(ThreeLogs());
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        QCOMPARE(mTest->tabs->count(), 1);
        QVERIFY(Session()->Loader()->MergedLogs().empty());
    }

    void TestASessionOpensItsLogsInAnEmptyTab()
    {
        const QString session = SaveSessionOf(mTest->WriteLog(QStringLiteral("a.jsonl"), 3), 3);
        QVERIFY(!session.isEmpty());
        // This tab shows the log already, so only the view is applied.
        QCOMPARE(mOpener->Open({session}), Outcome::AppliedConfiguration);
        QCOMPARE(mTest->tabs->count(), 1);

        Session()->Clear();
        mOpener->Open({mTest->WriteLog(QStringLiteral("b.jsonl"), 5)});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 5));
        QCOMPARE(mOpener->Open({session}), Outcome::OpenedSession);
        QCOMPARE(mTest->tabs->count(), 2);
        QCOMPARE(mTest->tabs->currentIndex(), 1);
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
    }

    void TestAConfigurationIsUsedForTheLogsNextToIt()
    {
        const QString log = mTest->WriteLog(QStringLiteral("a.jsonl"), 3);
        const QString session = SaveSessionOf(log, 3);
        const QString other = mTest->WriteLog(QStringLiteral("b.jsonl"), 5);
        QCOMPARE(mOpener->Open({session, other}), Outcome::AppliedConfigurationToLogs);
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 5));

        QCOMPARE(mOpener->Open({session, session, other}), Outcome::RejectedSeveralConfigurations);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QCOMPARE(Session()->Model()->rowCount(), 5);
    }

    void TestAConfigurationWaitsForALiveTail()
    {
        Session()->Loader()->OpenLiveTail(mTest->WriteLog(QStringLiteral("tail.jsonl"), 3));
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 3, TestSessionTabs::TIMEOUT_MS);
        const QString columns = mTest->Path(QStringLiteral("columns.json"));
        Session()->SaveToFile(columns, loglib::SaveScope::Columns);
        QCOMPARE(mOpener->Open({columns}), Outcome::RejectedWhileReading);
        QVERIFY(Session()->Source().IsLive());
    }

    void TestOnlyAnEmptyTabIsUsedAgain()
    {
        mOpener->SelectEmptyTab();
        QCOMPARE(mTest->tabs->count(), 1);
        mOpener->Open({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        mOpener->SelectEmptyTab();
        QCOMPARE(mTest->tabs->count(), 2);
        QCOMPARE(Session()->Model()->rowCount(), 0);
    }

    void TestChosenFilesOpenInANewTab()
    {
        mOpener->Open({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        // Without a choice there is no new tab.
        mOpener->ChooseFiles();
        QCOMPARE(TestPrompts().FileChoices().size(), 1);
        QCOMPARE(mTest->tabs->count(), 1);

        TestPrompts().ChooseNext({mTest->WriteLog(QStringLiteral("b.jsonl"), 5)});
        mOpener->ChooseFiles();
        QCOMPARE(mTest->tabs->count(), 2);
        QCOMPARE(mTest->tabs->currentIndex(), 1);
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 5));
        QCOMPARE(mTest->tabs->SessionAt(0)->Model()->rowCount(), 3);
    }

    void TestASessionOfAPipeOpensWithoutRows()
    {
        const QString path = SaveSessionOf(mTest->WriteLog(QStringLiteral("a.jsonl"), 3), 3);
        loglib::LogConfiguration session = loglib::LoadConfiguration(path.toStdString());
        session.source.emplace();
        session.source->kind = loglib::SourceDescriptor::Kind::Stdin;
        session.source->locators = {{.path = "<stdin>", .key = "<stdin>"}};
        loglib::SaveConfiguration(session, path.toStdString(), loglib::SaveScope::Full);

        mOpener->LoadConfiguration(path);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QCOMPARE(TestPrompts().Messages().first().title, QStringLiteral("Standard Input Session"));
        QCOMPARE(Session()->Model()->rowCount(), 0);
        QVERIFY(FindColumnByKeys(*Session()->Model(), {"n"}) >= 0);
    }

    /** Saves a configuration with the column of the logs and returns its path. */
    [[nodiscard]] QString WriteConfiguration() const
    {
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "number", .keys = {"n"}});
        const QString path = mTest->Path(QStringLiteral("view.json"));
        loglib::SaveConfiguration(configuration, path.toStdString(), loglib::SaveScope::Columns);
        return path;
    }

    void TestAConfigurationAsksBeforeItReplacesTheView()
    {
        const QString configuration = WriteConfiguration();
        mOpener->Open({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        QVERIFY(Session()->Anchors()->SetAnchor({.locator = "a", .lineId = 0}, 1));
        const qsizetype entries = mTest->sessions.Recent().size();

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QCOMPARE(mOpener->Open({configuration}), Outcome::Cancelled);
        QCOMPARE(TestPrompts().Questions().size(), 1);
        QVERIFY(TestPrompts().Questions().front().text.contains(QStringLiteral("view.json")));
        QVERIFY(TestPrompts().Questions().front().text.contains(QStringLiteral("1 anchor of this tab")));
        QCOMPARE(Session()->Anchors()->Entries().size(), 1);
        QCOMPARE(Session()->Model()->headerData(0, Qt::Horizontal).toString(), QStringLiteral("n"));
        QCOMPARE(mTest->sessions.Recent().size(), entries);
        const QString earlier = Session()->SessionId();

        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        QCOMPARE(mOpener->Open({configuration}), Outcome::AppliedConfiguration);
        QVERIFY(Session()->Anchors()->Entries().empty());
        QCOMPARE(Session()->Model()->rowCount(), 3);
        QCOMPARE(Session()->Model()->headerData(0, Qt::Horizontal).toString(), QStringLiteral("number"));
        // The earlier view is in the recent sessions, and the tab does not write over it.
        QVERIFY(!mTest->sessions.Recent().isEmpty());
        QVERIFY(!earlier.isEmpty() || mTest->sessions.Recent().size() > entries);
        QVERIFY(Session()->SessionId().isEmpty());
    }

    /** A tab without a log can have filters that were never saved. */
    void TestAConfigurationAsksBeforeItReplacesTheFiltersOfAnEmptyTab()
    {
        const QString configuration = WriteConfiguration();
        QCOMPARE(mOpener->Open({configuration}), Outcome::AppliedConfiguration);
        Session()->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 0.0}}}
        );

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QCOMPARE(mOpener->Open({configuration}), Outcome::Cancelled);
        QCOMPARE(TestPrompts().Questions().size(), 1);
        QCOMPARE(Session()->Filters().ById().size(), std::size_t{1});
    }

    void TestAConfigurationAsksNothingWithoutAView()
    {
        const QString configuration = WriteConfiguration();
        mOpener->Open({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        QCOMPARE(mOpener->Open({configuration}), Outcome::AppliedConfiguration);
        QVERIFY(TestPrompts().Questions().isEmpty());
    }

    void TestASessionOfTheShownLogsAsksToo()
    {
        const QString path = SaveSessionOf(mTest->WriteLog(QStringLiteral("a.jsonl"), 3), 3);
        QVERIFY(Session()->Anchors()->SetAnchor({.locator = "a", .lineId = 0}, 1));
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QCOMPARE(mOpener->Open({path}), Outcome::Cancelled);
        QCOMPARE(TestPrompts().Questions().size(), 1);
        QCOMPARE(mTest->tabs->count(), 1);
    }

    void TestAPortThatIsTakenAddsNoTab()
    {
        mOpener->Open({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        NetworkStreamDialog::Config stream;
        stream.bindAddress = QStringLiteral("not an address");
        mOpener->OpenNetworkStream(stream);
        QCOMPARE(mTest->tabs->count(), 1);
        QCOMPARE(Session()->Model()->rowCount(), 3);
        QCOMPARE(Session()->Loader()->OpenFailures().size(), std::size_t{1});
        QCOMPARE(Session()->Loader()->OpenFailures().front().kind, OpenFailure::Kind::Listener);
        const auto *const strip = mTest->tabs->ActiveView()->findChild<QWidget *>(QStringLiteral("openFailureStrip"));
        QVERIFY(strip != nullptr && !strip->isHidden());
    }

    static void TestAFailureToListenSaysWhy_data()
    {
        QTest::addColumn<std::errc>("code");
        QTest::addColumn<int>("port");
        QTest::addColumn<QString>("reason");
        QTest::newRow("taken") << std::errc::address_in_use << 5000 << QStringLiteral("uses this port");
        QTest::newRow("low port") << std::errc::permission_denied << 80 << QStringLiteral("special rights");
        QTest::newRow("denied") << std::errc::permission_denied << 5000 << QStringLiteral("may not listen there");
        QTest::newRow("no address") << std::errc::address_not_available << 5000
                                    << QStringLiteral("does not have this address");
        QTest::newRow("other") << std::errc::timed_out << 5000 << QStringLiteral("bind:");
    }

    static void TestAFailureToListenSaysWhy()
    {
        QFETCH(const std::errc, code);
        QFETCH(const int, port);
        QFETCH(const QString, reason);
        NetworkStreamDialog::Config stream;
        stream.bindAddress = QStringLiteral("::1");
        stream.port = static_cast<std::uint16_t>(port);
        const OpenFailure failure =
            OpenFailure::OfListener(stream, loglib::IoError("bind", std::make_error_code(code)));
        QVERIFY2(failure.Text().contains(reason), qPrintable(failure.Text()));
        QVERIFY(failure.Text().contains(QStringLiteral("[::1]:%1").arg(port)));
    }

    static void TestAFolderIsNamed()
    {
        // Some file managers end the path of a folder with a slash.
        const QString folder = QDir::tempPath() + QStringLiteral("/logs/");
        QCOMPARE(OpenFailure::OfFile(OpenFailure::Kind::File, folder, {}).name, QStringLiteral("logs"));
    }

    static void TestAFailureOfStandardInputIsASentence()
    {
        QCOMPARE(
            OpenFailure::OfStandardInput(QStringLiteral("it is closed")).Text(),
            QStringLiteral("Could not read from standard input: it is closed.")
        );
    }

    void TestManyFailuresAreCounted()
    {
        QStringList missing;
        for (int i = 0; i < 20; ++i)
        {
            missing.append(mTest->Path(QStringLiteral("missing%1.jsonl").arg(i)));
        }
        mOpener->Open(missing);
        const QSignalSpy changed(Session()->Loader(), &SessionLoader::openFailuresChanged);
        QTRY_COMPARE(Session()->Loader()->OpenFailures().size(), std::size_t{20});
        // A screen reader speaks each change.
        QCOMPARE(changed.count(), 1);
        const auto *const strip = mTest->tabs->ActiveView()->findChild<QWidget *>(QStringLiteral("openFailureStrip"));
        QVERIFY(strip != nullptr);
        QString text;
        for (const QLabel *const label : strip->findChildren<QLabel *>())
        {
            text += label->text();
        }
        QVERIFY2(text.contains(QStringLiteral("more")), qPrintable(text));
        strip->findChild<QAbstractButton *>(QStringLiteral("openFailureCloseButton"))->click();
        QVERIFY(strip->isHidden());
        QVERIFY(Session()->Loader()->OpenFailures().empty());
    }

    void TestSeparateTabsNeedAnOffer()
    {
        mOpener->Open({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 3));
        mOpener->OpenInSeparateTabs(Session());
        QCOMPARE(mTest->tabs->count(), 1);
        QCOMPARE(Session()->Model()->rowCount(), 3);
    }
};

QTEST_MAIN(SessionOpenerTest)

#include "session_opener_test.moc"
