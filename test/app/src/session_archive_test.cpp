/** Tests for what happens to sessions when they are closed, saved and restored. */

#include "fake_source.hpp"
#include "models/highlight_rule_set.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session_edits.hpp"
#include "tabs/session_archive.hpp"
#include "test_services.hpp"
#include "test_session_tabs.hpp"

#include <QFileInfo>
#include <QTest>

#include <optional>
#include <vector>

using namespace logapp;

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionArchiveTest : public QObject
{
    Q_OBJECT

private:
    std::optional<TestSessionTabs> mTest;

    /** Lets a tab look as if it had shown something from standard input. */
    static void ShowStandardInput(LogSession *session)
    {
        FakeSource(*session).Describe(
            loglib::SourceDescriptor{.kind = loglib::SourceDescriptor::Kind::Stdin, .locators = {{.path = "stdin"}}}
        );
        MakeUnsavedChange(*session);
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
    }

    void cleanup()
    {
        mTest.reset();
    }

    void TestAnEmptyTabClosesWithoutAQuestion()
    {
        QVERIFY(mTest->archive->PrepareCloseAll());
        QVERIFY(TestPrompts().Questions().isEmpty());
        QVERIFY(mTest->sessions.Recent().isEmpty());
    }

    void TestALogIsSavedBeforeItCloses()
    {
        LogSession *const session = mTest->tabs->ActiveSession();
        session->Loader()->OpenFiles({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(TestSessionTabs::WaitForRows(session, 3));
        QVERIFY(mTest->archive->PrepareClose(session));
        QVERIFY(TestPrompts().Questions().isEmpty());
        QCOMPARE(mTest->sessions.Recent().size(), 1);

        MakeUnsavedChange(*session);
        const SaveBlocker blocker(mTest->sessions.DatabasePath());
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QVERIFY(!mTest->archive->PrepareClose(session));
        QCOMPARE(TestPrompts().Questions().size(), 1);
        QCOMPARE(TestPrompts().Questions().first().title, QStringLiteral("Could Not Save Session"));

        // Otherwise, a full disk would keep the program open.
        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        QVERIFY(mTest->archive->PrepareClose(session));
    }

    void TestTheAnswerDecidesWhetherASessionCloses()
    {
        LogSession *const session = mTest->tabs->ActiveSession();
        ShowStandardInput(session);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QVERIFY(!mTest->archive->PrepareClose(session));
        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        QVERIFY(mTest->archive->PrepareClose(session));

        // Without a file name nothing was saved, so the session stays.
        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        QVERIFY(!mTest->archive->PrepareClose(session));

        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        const QString path = mTest->Path(QStringLiteral("saved.json"));
        TestPrompts().ChooseNext({path});
        QVERIFY(mTest->archive->PrepareClose(session));
        QVERIFY(QFileInfo::exists(path));
        QVERIFY(!session->HasUnsavedChanges());
    }

    void TestAConfigurationAsksBeforeItReplacesTheView()
    {
        LogSession *const session = mTest->tabs->ActiveSession();
        session->Loader()->OpenFiles({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(TestSessionTabs::WaitForRows(session, 3));
        QTRY_VERIFY(!session->Source().IsActive());
        const QString name = QStringLiteral("view.json");
        QVERIFY(mTest->archive->PrepareConfiguration(session, name));
        QVERIFY(TestPrompts().Questions().isEmpty());

        session->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
        );
        session->SetHighlightRules({{.name = "rule"}, {.name = "other"}});
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QVERIFY(!mTest->archive->PrepareConfiguration(session, name));
        const QString question = TestPrompts().Questions().last().text;
        QVERIFY2(question.contains(QStringLiteral("filter")), qPrintable(question));
        QVERIFY2(question.contains(QStringLiteral("2 highlight rule")), qPrintable(question));

        {
            const SaveBlocker blocker(mTest->sessions.DatabasePath());
            TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
            QVERIFY(!mTest->archive->PrepareConfiguration(session, name));
            QCOMPARE(TestPrompts().Messages().last().title, QStringLiteral("Could Not Save Session"));
            QCOMPARE(session->View().highlightRules.size(), std::size_t{2});
        }
        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        QVERIFY(mTest->archive->PrepareConfiguration(session, name));
    }

    void TestAHighlightRuleIsSavedWithoutWaitingForItsColors()
    {
        LogSession *const session = mTest->tabs->ActiveSession();
        session->Loader()->OpenFiles({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(TestSessionTabs::WaitForRows(session, 3));
        QTRY_VERIFY(!session->Source().IsActive());

        session->SetHighlightRules({{.name = "rule"}});
        QVERIFY(session->Highlights()->Rules().empty());
        QVERIFY(mTest->archive->PrepareClose(session));

        QVERIFY(TestPrompts().Questions().isEmpty());
        const std::optional<SessionStore::Opened> saved = mTest->sessions.Open(session->SessionId());
        QVERIFY(saved.has_value());
        QCOMPARE(saved->configuration.view.highlightRules.size(), std::size_t{1});
    }

    void TestCancellingKeepsAllTabs()
    {
        ShowStandardInput(mTest->tabs->ActiveSession());
        ShowStandardInput(mTest->tabs->AddTab(/*select=*/false));
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QVERIFY(!mTest->archive->PrepareCloseAll());
        // The second tab is not asked about any more.
        QCOMPARE(TestPrompts().Questions().size(), 1);
    }

    void TestAFailedSaveIsReported()
    {
        LogSession *const session = mTest->tabs->ActiveSession();
        const QString missing = mTest->Path(QStringLiteral("missing/saved.json"));
        TestPrompts().ChooseNext({missing});
        QVERIFY(!mTest->archive->SaveSession(session));
        TestPrompts().ChooseNext({missing});
        mTest->archive->SaveColumns(session);
        QCOMPARE(TestPrompts().Messages().size(), 2);
        QCOMPARE(TestPrompts().Messages().first().title, QStringLiteral("Error Saving Session"));
        QCOMPARE(TestPrompts().Messages().last().title, QStringLiteral("Error Saving Configuration"));
    }

    void TestTabsComeBackAfterARestart()
    {
        LogSession *const first = mTest->tabs->ActiveSession();
        first->Loader()->OpenFiles({mTest->WriteLog(QStringLiteral("a.jsonl"), 3)});
        LogSession *const second = mTest->tabs->AddTab(/*select=*/false);
        second->Loader()->OpenFiles({mTest->WriteLog(QStringLiteral("b.jsonl"), 5)});
        QVERIFY(TestSessionTabs::WaitForRows(first, 3));
        QVERIFY(TestSessionTabs::WaitForRows(second, 5));
        second->SetCustomTabLabel(QStringLiteral("Second"));
        mTest->tabs->AddTab(/*select=*/false)->SetCustomTabLabel(QStringLiteral("Empty"));
        std::vector<SavedTab> saved = mTest->archive->CaptureTabs();
        QCOMPARE(saved.size(), std::size_t{3});
        saved.push_back({.session = QStringLiteral("gone"), .title = QStringLiteral("gone.jsonl"), .customTitle = {}});

        QWidget window;
        auto *const tabs = new SessionTabs(mTest->services, &window);
        SessionArchive archive(tabs, mTest->services, &window);
        const QStringList problems = archive.RestoreTabs(saved);
        QCOMPARE(problems.size(), 1);
        QVERIFY(problems.first().startsWith(QStringLiteral("Tab 4:")));
        QCOMPARE(tabs->count(), 4);
        // The tab that the user looks at stays selected while the others load.
        QCOMPARE(tabs->currentIndex(), 0);
        QVERIFY(TestSessionTabs::WaitForRows(tabs->SessionAt(0), 3));
        QVERIFY(TestSessionTabs::WaitForRows(tabs->SessionAt(1), 5));
        QCOMPARE(tabs->SessionAt(1)->CustomTabLabel(), QStringLiteral("Second"));
        QCOMPARE(tabs->SessionAt(2)->CustomTabLabel(), QStringLiteral("Empty"));
    }
};

QTEST_MAIN(SessionArchiveTest)

#include "session_archive_test.moc"
