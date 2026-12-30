#include "window/session_archive.hpp"

#include "models/anchor_manager.hpp"
#include "session/log_session.hpp"
#include "session/log_session_presentation.hpp"
#include "session/session_history_manager.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "settings/remembered_state.hpp"
#include "support/qstring_path.hpp"
#include "support/user_prompts.hpp"
#include "window/highlight_rules_dialog.hpp"
#include "window/session_tabs.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QWidget>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <utility>

namespace
{

/** Whether something was saved about the session of a tab. */
bool WasSaved(const logapp::persistence::WorkspaceTab &tab)
{
    const bool hasSource = tab.sourceMode != SessionSourceMode::Empty && tab.sourceMode != SessionSourceMode::Stdin;
    return tab.restorePolicy != logapp::persistence::RestorePolicy::Skip && !tab.sessionUuid.isEmpty() && hasSource;
}

void RestoreNames(LogSession &session, const logapp::persistence::WorkspaceTab &tab)
{
    if (!tab.customLabel.isEmpty())
    {
        session.SetCustomTabLabel(tab.customLabel);
    }
    else if (!tab.label.isEmpty())
    {
        session.SetFallbackTabLabel(tab.label);
    }
}

} // namespace

SessionArchive::SessionArchive(
    SessionTabs *tabs, const HighlightRulesDialog *highlightRules, WindowServices services, QWidget *window
)
    : QObject(window), mTabs(tabs), mHighlightRules(highlightRules), mServices(std::move(services)), mWindow(window)
{
}

bool SessionArchive::PrepareClose(LogSession *session)
{
    mHighlightRules->StoreEdits(session);
    bool mayClose = true;
    switch (session->CloseDecision())
    {
    case SessionCloseDecision::Silent:
        if (session->HasLiveEntryToUpdate())
        {
            // The user changed nothing, so it does not matter much if this fails.
            static_cast<void>(session->SaveSnapshot(/*publishOpenWindow=*/false));
        }
        break;
    case SessionCloseDecision::Autosave:
        mayClose = session->SaveSnapshot(/*publishOpenWindow=*/false);
        if (!mayClose)
        {
            mServices.prompts.Show(
                mWindow,
                UserPrompts::Severity::Warning,
                tr("Could Not Save Session"),
                tr("The session could not be saved, so it was not closed. "
                   "Check that the sessions folder is writable and try again.")
            );
        }
        break;
    case SessionCloseDecision::Prompt:
        mayClose = AskBeforeClose(session);
        break;
    }
    if (mayClose)
    {
        // The session object may be used again for another log.
        session->ClearHighlightEditorDraft();
    }
    return mayClose;
}

bool SessionArchive::PrepareConfiguration(LogSession *session, const QString &fileName)
{
    mHighlightRules->StoreEdits(session);

    const auto filters = static_cast<int>(session->Filters().size()) + (session->HasAdvancedConditions() ? 1 : 0);
    auto rules = static_cast<int>(session->View().highlightRules.size());
    if (const auto &draft = session->HighlightEditorDraft(); draft.has_value() && draft->isDirty())
    {
        rules = std::max(rules, static_cast<int>(draft->localRules.size()));
    }
    const auto anchors = static_cast<int>(session->Anchors()->Entries().size());

    QStringList replaced;
    if (filters > 0)
    {
        replaced.append(tr("%n filters", nullptr, filters));
    }
    if (rules > 0)
    {
        replaced.append(tr("%n highlight rules", nullptr, rules));
    }
    if (anchors > 0)
    {
        replaced.append(tr("%n anchors", nullptr, anchors));
    }
    if (replaced.isEmpty())
    {
        return true;
    }

    const UserPrompts::Answer answer = mServices.prompts.Ask(
        mWindow,
        {
            .severity = UserPrompts::Severity::Warning,
            .title = tr("Load Configuration"),
            .text = tr("Load \"%1\"? It replaces %2 of this tab. The rows stay.")
                        .arg(fileName, QLocale().createSeparatedList(replaced)),
            .explanation = session->CanPersistRestorableSnapshot()
                               ? QString()
                               : tr("They cannot be brought back. To keep them, cancel and save the session first."),
            .accept = tr("Load"),
        }
    );
    if (answer != UserPrompts::Answer::Accept)
    {
        return false;
    }
    if (!session->SaveSnapshot(/*publishOpenWindow=*/false))
    {
        mServices.prompts.Show(
            mWindow,
            UserPrompts::Severity::Warning,
            tr("Could Not Save Session"),
            tr("The session could not be saved, so the configuration was not loaded. "
               "Check that the sessions folder is writable and try again.")
        );
        return false;
    }
    session->ClearHighlightEditorDraft();
    return true;
}

bool SessionArchive::PrepareCloseAll()
{
    return std::ranges::all_of(mTabs->Sessions(), [this](LogSession *session) { return PrepareClose(session); });
}

QString SessionArchive::CloseExplanation(const LogSession &session)
{
    if (session.IsFileTail())
    {
        return tr(
            "Save writes the columns, the filters and the highlights, and which file to follow. The lines are read "
            "from the file again when the session is opened."
        );
    }
    if (session.IsNetworkStream())
    {
        return tr(
            "Save writes the columns, the filters and the highlights, and where to listen. The lines are not "
            "saved. To keep them, export the session as a bundle."
        );
    }
    if (loglib::CanReopen(session.CurrentSource()))
    {
        return {};
    }
    if (session.SavesColumnsOnly())
    {
        return tr(
            "Save writes the columns only. The filters, highlights and rows are lost, because standard input "
            "cannot be read again."
        );
    }
    return tr("Save writes session settings such as columns, filters, and highlights.");
}

bool SessionArchive::AskBeforeClose(LogSession *session)
{
    const SessionPresentationSnapshot snapshot = session->PresentationSnapshot();
    QString name = snapshot.sourceLabel.isEmpty() ? snapshot.shortLabel : snapshot.sourceLabel;
    if (name.isEmpty())
    {
        name = tr("this session");
    }
    const UserPrompts::Answer answer = mServices.prompts.Ask(
        mWindow,
        {
            .severity = UserPrompts::Severity::Warning,
            .title = tr("Close Session"),
            .text = tr("%1 has unsaved changes.").arg(name),
            .explanation = CloseExplanation(*session),
            .accept = tr("Save"),
            .discard = tr("Discard"),
        }
    );
    if (answer == UserPrompts::Answer::Accept)
    {
        return SaveSession(session);
    }
    return answer == UserPrompts::Answer::Discard;
}

bool SessionArchive::SaveSession(LogSession *session)
{
    const bool columnsOnly = session->SavesColumnsOnly();
    if (columnsOnly)
    {
        const UserPrompts::Answer answer = mServices.prompts.Ask(
            mWindow,
            {
                .title = tr("Save Session (stdin)"),
                .text =
                    tr("This session was read from standard input, which cannot be reopened later. "
                       "The columns can still be saved so they apply to a future run."
                       "\n\nSave the columns only?"),
                .accept = tr("Save"),
                .acceptIsDefault = true,
            }
        );
        if (answer != UserPrompts::Answer::Accept)
        {
            return false;
        }
    }

    const QString path = mServices.prompts.ChooseFileToSave(
        mWindow,
        {
            .title = tr("Save Session"),
            .folder = mServices.remembered.OpenFolder(),
            .filter = tr("JSON (*.json);;All Files (*)"),
        }
    );
    if (path.isEmpty())
    {
        return false;
    }
    mServices.remembered.RememberOpenFolderOf(path);
    try
    {
        session->SaveToFile(path, columnsOnly ? loglib::SaveScope::Columns : loglib::SaveScope::Full);
    }
    catch (const std::exception &error)
    {
        mServices.prompts.Show(
            mWindow, UserPrompts::Severity::Warning, tr("Error Saving Session"), QString::fromUtf8(error.what())
        );
        return false;
    }
    // Nothing more of it can be saved, so there is no reason to ask again.
    session->ClearFiltersDirty();
    const QString message = columnsOnly ? tr("Saved the columns to '%1'.") : tr("Saved the session to '%1'.");
    session->ShowStatus(message.arg(QDir::toNativeSeparators(path)));
    return true;
}

void SessionArchive::SaveColumns(LogSession *session)
{
    const QString path = mServices.prompts.ChooseFileToSave(
        mWindow,
        {
            .title = tr("Save Configuration"),
            .folder = mServices.remembered.OpenFolder(),
            .filter = tr("JSON (*.json);;All Files (*)"),
        }
    );
    if (path.isEmpty())
    {
        return;
    }
    mServices.remembered.RememberOpenFolderOf(path);
    try
    {
        session->SaveToFile(path, loglib::SaveScope::Columns);
        session->ShowStatus(tr("Saved the columns to '%1'.").arg(QDir::toNativeSeparators(path)));
    }
    catch (const std::exception &error)
    {
        mServices.prompts.Show(
            mWindow, UserPrompts::Severity::Warning, tr("Error Saving Configuration"), QString::fromUtf8(error.what())
        );
    }
}

void SessionArchive::SaveForRestart()
{
    for (LogSession *const session : mTabs->Sessions())
    {
        static_cast<void>(session->SaveSnapshot(/*publishOpenWindow=*/false));
    }
}

void SessionArchive::SaveOnClose()
{
    for (LogSession *const session : mTabs->Sessions())
    {
        if (loglib::CanReopen(session->CurrentSource()))
        {
            static_cast<void>(session->SaveSnapshot(/*publishOpenWindow=*/false));
        }
    }
}

std::vector<logapp::persistence::WorkspaceTab> SessionArchive::CaptureTabs() const
{
    std::vector<logapp::persistence::WorkspaceTab> tabs;
    for (const LogSession *const session : mTabs->Sessions())
    {
        tabs.push_back({
            .sessionUuid = session->RestorableSessionUuid(),
            .label = session->PresentationSnapshot().shortLabel,
            .customLabel = session->CustomTabLabel(),
            .sourceMode = session->SourceMode(),
        });
    }
    return tabs;
}

QStringList SessionArchive::RestoreTabs(
    const std::vector<logapp::persistence::WorkspaceTab> &tabs, const QString &snapshotFolder
)
{
    QStringList problems;
    for (std::size_t i = 0; i < tabs.size(); ++i)
    {
        LogSession *const session = i == 0 ? mTabs->SessionAt(0) : mTabs->AddTab(/*select=*/false);
        // Without a source the tab stays empty, but it keeps its name.
        RestoreNames(*session, tabs[i]);
        if (!WasSaved(tabs[i]))
        {
            continue;
        }
        if (const QString problem = RestoreTab(*session, tabs[i], snapshotFolder); !problem.isEmpty())
        {
            problems.append(tr("Tab %1: %2").arg(i + 1).arg(problem));
        }
        // Opening a session clears the names.
        RestoreNames(*session, tabs[i]);
    }
    return problems;
}

QString SessionArchive::RestoreTab(
    const LogSession &session, const logapp::persistence::WorkspaceTab &tab, const QString &snapshotFolder
) const
{
    QString path = logapp::persistence::WorkspacePersistence::SessionSnapshotPath(snapshotFolder, tab.sessionUuid);
    if (!QFileInfo::exists(path))
    {
        path = mServices.session.history.PathForUuid(tab.sessionUuid);
    }
    if (!QFileInfo::exists(path))
    {
        return tr("saved session %1 was not found.").arg(tab.sessionUuid);
    }
    try
    {
        loglib::LogConfiguration saved = loglib::LoadConfiguration(logapp::QStringToFsPath(path));
        if (tab.sourceMode == SessionSourceMode::LiveTailFile && saved.source.has_value())
        {
            // Saved windows can know this although the session does not say it.
            saved.source->follow = true;
        }
        session.Loader()->OpenSession(
            std::move(saved),
            path,
            tab.sessionUuid,
            mServices.session.settings.ListenAgainAtStart() ? SessionLoader::Listening::Start
                                                            : SessionLoader::Listening::Wait
        );
    }
    catch (const std::exception &error)
    {
        return QString::fromUtf8(error.what());
    }
    return {};
}
