#include "window/highlight_rules_dialog.hpp"

#include "dialogs/highlight_rules_editor.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "views/log_session_view.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>

#include <QWidget>

#include <optional>
#include <utility>
#include <vector>

HighlightRulesDialog::HighlightRulesDialog(const ThemeControl &theme, QWidget *window)
    : QObject(window), mTheme(&theme), mWindow(window)
{
}

void HighlightRulesDialog::Bind(LogSession *session, LogSessionView *view)
{
    mConnections.Clear();
    mSession = session;
    mView = view;
    if (session == nullptr)
    {
        return;
    }
    const auto offerColumns = [this] {
        if (!mEditor.isNull())
        {
            mEditor->SetColumns(mSession->Model()->Layout().Columns());
        }
    };
    mConnections += connect(session->Model(), &QAbstractItemModel::columnsInserted, this, offerColumns);
    mConnections += connect(session->Model(), &QAbstractItemModel::columnsMoved, this, offerColumns);
    mConnections += connect(session->Model(), &LogModel::columnEdited, this, offerColumns);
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

void HighlightRulesDialog::Open()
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

void HighlightRulesDialog::CreateEditor()
{
    mEditor = new HighlightRulesEditor(mSession->Model()->Layout().Columns(), *mTheme, mWindow);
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

void HighlightRulesDialog::ShowRules()
{
    const std::vector<loglib::HighlightRule> &rules = mSession->View().highlightRules;
    TabUiState &state = mView->UiState();
    if (!state.rulesBeforeEditing.has_value())
    {
        state.rulesBeforeEditing = rules;
        mViewsWithRules.append(mView);
    }
    // Changing the columns shows the rules of the previous tab once more, so read the selected row first.
    const int selected = state.highlightRule;
    mEditor->SetColumns(mSession->Model()->Layout().Columns());
    mEditor->ShowRules(rules, *state.rulesBeforeEditing, selected);
}

void HighlightRulesDialog::ForgetRulesBeforeEditing()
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
