#include "commands/highlight_rules_controller.hpp"

#include "dialogs/highlight_rules_editor.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "views/log_session_view.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QWidget>

#include <optional>
#include <utility>
#include <vector>

namespace logapp
{

HighlightRulesController::HighlightRulesController(const ThemeControl &theme, QWidget *window)
    : QObject(window), mTheme(&theme), mWindow(window)
{
}

void HighlightRulesController::Bind(LogSession *session, LogSessionView *view)
{
    mConnections.Clear();
    mSession = session;
    mView = view;
    // The editor must let go of the log of the previous tab, which may be closing.
    if (!mEditor.isNull())
    {
        mEditor->SetModel(session != nullptr ? session->Model() : nullptr);
    }
    if (session == nullptr)
    {
        return;
    }
    // Both replace the rules, so the editor must not keep the old ones.
    const auto showAgain = [this] {
        if (!mEditor.isNull() && mEditor->isVisible())
        {
            ShowRules();
        }
    };
    mConnections += connect(session, &LogSession::configurationApplied, this, showAgain);
    mConnections += connect(session, &LogSession::cleared, this, showAgain);
    showAgain();
}

void HighlightRulesController::Open()
{
    if (mSession.isNull() || mView.isNull())
    {
        return;
    }
    if (mEditor.isNull())
    {
        CreateEditor();
    }
    mEditor->show();
    ShowRules();
    mEditor->raise();
    mEditor->activateWindow();
}

void HighlightRulesController::CreateEditor()
{
    mEditor = new HighlightRulesEditor(*mTheme, mWindow);
    mEditor->SetModel(mSession->Model());
    connect(
        mEditor.data(),
        &HighlightRulesEditor::rulesEdited,
        this,
        [this](const std::vector<loglib::HighlightRule> &rules) {
            if (!mSession.isNull())
            {
                mSession->SetHighlightRules(rules);
            }
        }
    );
    connect(mEditor.data(), &HighlightRulesEditor::ruleSelected, this, [this](int row) {
        if (!mView.isNull())
        {
            mView->UiState().highlightRule = row;
        }
    });
    connect(mEditor.data(), &HighlightRulesEditor::closed, this, [this] {
        ForgetRulesBeforeEditing();
        // The user looks at the table again now.
        if (!mSession.isNull())
        {
            mSession->ApplyPendingHighlightRules();
        }
    });
}

void HighlightRulesController::ShowRules()
{
    const std::vector<loglib::HighlightRule> &rules = mSession->View().highlightRules;
    TabUiState &state = mView->UiState();
    if (!state.rulesBeforeEditing.has_value())
    {
        state.rulesBeforeEditing = rules;
        mViewsWithRules.append(mView);
    }
    mEditor->ShowRules(rules, *state.rulesBeforeEditing, state.highlightRule);
}

void HighlightRulesController::ForgetRulesBeforeEditing()
{
    for (const QPointer<LogSessionView> &view : std::as_const(mViewsWithRules))
    {
        if (!view.isNull())
        {
            view->UiState().rulesBeforeEditing.reset();
        }
    }
    mViewsWithRules.clear();
}

} // namespace logapp
