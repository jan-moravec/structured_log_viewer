#include "window/highlight_rules_dialog.hpp"

#include "dialogs/highlight_rules_editor.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>

#include <QWidget>

#include <optional>
#include <utility>
#include <vector>

HighlightRulesDialog::HighlightRulesDialog(UserPrompts &prompts, const ThemeControl &theme, QWidget *window)
    : QObject(window), mPrompts(prompts), mTheme(&theme), mWindow(window)
{
}

void HighlightRulesDialog::Bind(LogSession *session)
{
    if (session != mSession)
    {
        StoreEdits(mSession);
    }
    mConnections.Clear();
    mSession = session;
    if (session == nullptr)
    {
        return;
    }
    mConnections += connect(session->Model(), &QAbstractItemModel::columnsInserted, this, [this] {
        if (!mEditor.isNull())
        {
            mEditor->SetColumns(mSession->Model()->Layout().Columns());
        }
    });
    mConnections += connect(session, &LogSession::configurationApplied, this, [this] {
        if (!mEditor.isNull())
        {
            mEditor->SetColumns(mSession->Model()->Layout().Columns());
            mEditor->SetRules(mSession->View().highlightRules);
            // The editor stored its old rules as changes when it got the new ones.
            mSession->ClearHighlightEditorDraft();
        }
    });
    if (!mEditor.isNull())
    {
        ShowRules();
    }
}

void HighlightRulesDialog::StoreEdits(LogSession *session) const
{
    if (!mEditor.isNull() && session != nullptr && session == mSession)
    {
        session->SetHighlightEditorDraft(mEditor->CaptureDraft());
    }
}

void HighlightRulesDialog::Open()
{
    if (mSession.isNull())
    {
        return;
    }
    if (mEditor.isNull())
    {
        CreateEditor();
    }
    ShowRules();
    mEditor->show();
    mEditor->raise();
    mEditor->activateWindow();
}

void HighlightRulesDialog::CreateEditor()
{
    mEditor = new HighlightRulesEditor(
        mSession->View().highlightRules, mSession->Model()->Layout().Columns(), mPrompts, *mTheme, mWindow
    );
    mEditor->setWindowFlag(Qt::Window, true);
    connect(mEditor.data(), &HighlightRulesEditor::rulesSaved, this, [this](std::vector<loglib::HighlightRule> rules) {
        if (mSession.isNull())
        {
            return;
        }
        mSession->SetHighlightRules(std::move(rules));
        if (const std::size_t inactive = mSession->Highlights()->InactiveCount(); inactive > 0)
        {
            mSession->ShowStatus(
                tr("%n highlight rules inactive against current columns.", nullptr, static_cast<int>(inactive))
            );
        }
        mSession->SetHighlightEditorDraft(mEditor->CaptureDraft());
    });
    connect(mEditor.data(), &HighlightRulesEditor::editsDiscarded, this, [this] {
        if (!mSession.isNull())
        {
            mSession->ClearHighlightEditorDraft();
        }
    });
}

void HighlightRulesDialog::ShowRules()
{
    mEditor->SetColumns(mSession->Model()->Layout().Columns());
    if (const std::optional<HighlightRulesEditorDraft> &draft = mSession->HighlightEditorDraft(); draft.has_value())
    {
        mEditor->RestoreDraft(*draft);
        return;
    }
    const std::vector<loglib::HighlightRule> &rules = mSession->View().highlightRules;
    HighlightRulesEditorDraft saved;
    saved.localRules = rules;
    saved.baseline = rules;
    saved.currentRow = rules.empty() ? -1 : 0;
    mEditor->RestoreDraft(saved);
}
