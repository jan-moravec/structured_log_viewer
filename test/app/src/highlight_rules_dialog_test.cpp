/** Tests for how the window with the highlight rules works on the rules of the selected tab. */

#include "dialogs/highlight_rules_editor.hpp"
#include "filter_conditions.hpp"
#include "models/highlight_rule_set.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "window/highlight_rules_dialog.hpp"

#include <loglib/config/highlight_rule.hpp>

#include <QApplication>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QWidget>

#include <optional>
#include <string>
#include <utility>

using namespace apptest_support;

namespace
{

constexpr auto LINES = "{\"n\":0}\n{\"n\":1}\n";

loglib::HighlightRule RuleOn(const std::string &key, const std::string &name)
{
    loglib::HighlightRule rule;
    rule.name = name;
    rule.condition = {.columnKeys = {key}, .test = loglib::NumberCondition{.min = 1}};
    rule.style.backgroundIndex = 1;
    return rule;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class HighlightRulesDialogTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] HighlightRulesEditor *Editor() const
    {
        return mWindow->findChild<HighlightRulesEditor *>();
    }

    /** Adds a rule in the editor, as an edit that is not saved yet. */
    void AddUnsaved(loglib::HighlightRule rule) const
    {
        HighlightRulesEditorDraft draft = Editor()->CaptureDraft();
        draft.localRules.push_back(std::move(rule));
        draft.currentRow = static_cast<int>(draft.localRules.size()) - 1;
        Editor()->RestoreDraft(draft);
        QVERIFY(Editor()->IsDirty());
    }

    void Save() const
    {
        const QList<QPushButton *> buttons = Editor()->findChildren<QPushButton *>();
        for (QPushButton *const button : buttons)
        {
            if (button->text() == QStringLiteral("&Save"))
            {
                QVERIFY(button->isEnabled());
                button->click();
                return;
            }
        }
        QFAIL("the editor has no button to save");
    }

    std::optional<TestTab> mTab;
    std::optional<QWidget> mWindow;
    HighlightRulesDialog *mDialog = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        mTab.emplace();
        QVERIFY(mTab->Open(LINES));
        mWindow.emplace();
        mDialog = new HighlightRulesDialog(TestPrompts(), Services().theme, &*mWindow);
        mDialog->Bind(&mTab->session);
    }

    void cleanup()
    {
        mWindow.reset();
        mTab.reset();
    }

    void TestSavedRulesReachTheTab()
    {
        mDialog->Open();
        AddUnsaved(RuleOn("n", "one"));
        QVERIFY(mTab->session.Highlights()->Rules().empty());

        const QSignalSpy status(&mTab->session, &LogSession::statusMessage);
        Save();
        QCOMPARE(mTab->session.Highlights()->Rules().size(), std::size_t{1});
        QVERIFY(!Editor()->IsDirty());
        QVERIFY(!mTab->session.HasDirtyHighlightEditorDraft());
        QCOMPARE(status.count(), 0);

        // A rule for a column that this log does not have is kept, and the user is told.
        AddUnsaved(RuleOn("missing", "two"));
        Save();
        QCOMPARE(mTab->session.Highlights()->Rules().size(), std::size_t{2});
        QCOMPARE(status.count(), 1);
        QVERIFY(status.first().first().toString().startsWith(QStringLiteral("1 highlight rule inactive")));
    }

    void TestDiscardedEditsDoNotComeBack()
    {
        mDialog->Open();
        AddUnsaved(RuleOn("n", "one"));
        mDialog->StoreEdits(&mTab->session);
        QVERIFY(mTab->session.HasDirtyHighlightEditorDraft());

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QVERIFY(!Editor()->close());
        QVERIFY(Editor()->IsDirty());
        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        QVERIFY(Editor()->close());
        QVERIFY(!mTab->session.HasDirtyHighlightEditorDraft());
        mDialog->Open();
        QVERIFY(!Editor()->IsDirty());
        QVERIFY(Editor()->CaptureDraft().localRules.empty());
    }

    void TestANewRuleHasAColorAndIsNamedAfterItsText()
    {
        mDialog->Open();
        auto *const add = Editor()->findChild<QPushButton *>(QStringLiteral("highlightRuleNew"));
        auto *const name = Editor()->findChild<QLineEdit *>(QStringLiteral("highlightRuleName"));
        auto *const text = Editor()->findChild<QLineEdit *>(QStringLiteral("highlightRuleText"));
        QVERIFY(add != nullptr && name != nullptr && text != nullptr);

        add->click();
        QCOMPARE(name->text(), QStringLiteral("New rule"));
        QTest::keyClicks(text, QStringLiteral("time"));
        QCOMPARE(name->text(), QStringLiteral("Contains \"time\""));
        add->click();
        const std::vector<loglib::HighlightRule> rules = Editor()->CaptureDraft().localRules;
        QCOMPARE(rules.size(), std::size_t{2});
        QVERIFY(rules[0].style.backgroundIndex != 0);
        QVERIFY(rules[1].style.backgroundIndex != 0);
        QVERIFY(rules[0].style.backgroundIndex != rules[1].style.backgroundIndex);
        QTest::keyClicks(text, QStringLiteral("late"));
        Save();
        QVERIFY(Editor()->close());

        // The rule does not say who named it, so the name still follows the text after it was stored.
        mDialog->Open();
        QCOMPARE(name->text(), QStringLiteral("Contains \"late\""));
        QTest::keyClicks(text, QStringLiteral("r"));
        QCOMPARE(name->text(), QStringLiteral("Contains \"later\""));

        name->selectAll();
        QTest::keyClicks(name, QStringLiteral("Slow"));
        QTest::keyClicks(text, QStringLiteral("s"));
        QCOMPARE(name->text(), QStringLiteral("Slow"));
    }

    void TestAWindowWithoutATabHasNoRules()
    {
        mDialog->Bind(nullptr);
        mDialog->Open();
        QCOMPARE(Editor(), nullptr);
    }
};

QTEST_MAIN(HighlightRulesDialogTest)

#include "highlight_rules_dialog_test.moc"
