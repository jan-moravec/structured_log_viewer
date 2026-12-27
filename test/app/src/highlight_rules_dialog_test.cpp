/** Tests for how the window with the highlight rules works on the rules of the selected tab. */

#include "dialogs/highlight_rules_editor.hpp"
#include "filter_conditions.hpp"
#include "models/highlight_rule_set.hpp"
#include "test_tab.hpp"
#include "window/highlight_rules_dialog.hpp"

#include <loglib/config/highlight_rule.hpp>

#include <QApplication>
#include <QMessageBox>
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
        mTab.emplace();
        QVERIFY(mTab->Open(LINES));
        mWindow.emplace();
        mDialog = new HighlightRulesDialog(nullptr, &*mWindow);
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
        QVERIFY(status.first().first().toString().startsWith(QStringLiteral("1 highlight rule(s) inactive")));
    }

    void TestDiscardedEditsDoNotComeBack()
    {
        mDialog->Open();
        AddUnsaved(RuleOn("n", "one"));
        mDialog->StoreEdits(&mTab->session);
        QVERIFY(mTab->session.HasDirtyHighlightEditorDraft());

        QTimer::singleShot(0, qApp, [] {
            const auto *const question = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(question != nullptr);
            question->button(QMessageBox::Discard)->click();
        });
        QVERIFY(Editor()->close());
        QVERIFY(!mTab->session.HasDirtyHighlightEditorDraft());
        mDialog->Open();
        QVERIFY(!Editor()->IsDirty());
        QVERIFY(Editor()->CaptureDraft().localRules.empty());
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
