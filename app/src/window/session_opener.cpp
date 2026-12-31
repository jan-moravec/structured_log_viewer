#include "window/session_opener.hpp"

#include "models/log_model.hpp"
#include "session/input_files.hpp"
#include "session/log_session.hpp"
#include "session/session_history_manager.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "settings/remembered_state.hpp"
#include "support/log_warning.hpp"
#include "support/qstring_path.hpp"
#include "support/user_prompts.hpp"
#include "support/uuid_utils.hpp"
#include "window/session_archive.hpp"
#include "window/session_tabs.hpp"

#include <loglib/core/diagnostic_fields.hpp>
#include <loglib/input/stdin_bytes_producer.hpp>

#include <QChar>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QLatin1Char>
#include <QList>
#include <QMimeData>
#include <QUrl>
#include <QUuid>
#include <QWidget>

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

namespace
{

/**
 * The filter of the dialogs that open logs. It names the compressed variant of every log extension, because the
 * rotated logs that people open are often compressed. Open Log Stream has a filter of its own, as it cannot follow a
 * compressed file.
 */
QString LogFilter()
{
    return SessionOpener::tr(
        "Structured Logs (*.json *.jsonl *.ndjson *.logfmt *.csv *.log *.txt "
        "*.json.gz *.jsonl.gz *.ndjson.gz *.logfmt.gz *.csv.gz *.log.gz *.txt.gz "
        "*.json.bz2 *.jsonl.bz2 *.ndjson.bz2 *.logfmt.bz2 *.csv.bz2 *.log.bz2 *.txt.bz2 "
        "*.json.xz *.jsonl.xz *.ndjson.xz *.logfmt.xz *.csv.xz *.log.xz *.txt.xz "
        "*.json.zst *.jsonl.zst *.ndjson.zst *.logfmt.zst *.csv.zst *.log.zst *.txt.zst "
        "*.gz *.bz2 *.xz *.zst *.slvbundle);;All Files (*.*)"
    );
}

} // namespace

SessionOpener::SessionOpener(SessionTabs *tabs, SessionArchive *archive, WindowServices services, QWidget *window)
    : QObject(window), mTabs(tabs), mArchive(archive), mServices(std::move(services)), mWindow(window)
{
}

LogSession &SessionOpener::Session() const
{
    return *mTabs->ActiveSession();
}

bool SessionOpener::HasNoLogToKeep(const LogSession &session)
{
    return session.HasNoLog() && !session.Loader()->IsOpeningFile();
}

bool SessionOpener::IsTabEmpty() const
{
    return !Session().CurrentSource().has_value() && Session().Model()->rowCount() == 0 &&
           !Session().Loader()->IsOpeningFile();
}

bool SessionOpener::TakesMoreFiles(const LogSession &session)
{
    // A saved session of standard input has only columns, so its tab can still take a file.
    return !session.IsLiveTailSession() && !session.IsNetworkStream() &&
           (!session.SavesColumnsOnly() || session.HasNoLog());
}

bool SessionOpener::TakesStream() const
{
    return Session().HasNoLog() && !Session().Loader()->IsOpeningFile();
}

void SessionOpener::AskBeforeListening(loglib::LogConfiguration &session)
{
    if (session.source.has_value() && session.source->kind == loglib::SourceDescriptor::Kind::NetworkStream)
    {
        // A session without settings for the listener does not say its format reliably.
        if (!session.source->listener.has_value())
        {
            const bool isDetected = session.source->format.format == loglib::LogFormat::Json;
            session.source->listener = loglib::ListenerSettings{.detectFormat = isDetected};
        }
        session.source->listener->askBeforeStart = true;
    }
}

void SessionOpener::SelectEmptyTab()
{
    if (!IsTabEmpty())
    {
        mTabs->AddTab();
    }
}

bool SessionOpener::AcceptsDrop(const QMimeData &data)
{
    const QList<QUrl> urls = data.urls();
    return !urls.isEmpty() && urls.first().isLocalFile();
}

QStringList SessionOpener::DroppedFiles(const QMimeData &data)
{
    QStringList files;
    for (const QUrl &url : data.urls())
    {
        files.append(url.toLocalFile());
    }
    return files;
}

void SessionOpener::OpenDropped(const QMimeData &data, Mode mode)
{
    if (const QStringList files = DroppedFiles(data); !files.isEmpty())
    {
        Open(files, mode);
    }
}

SessionOpener::Outcome SessionOpener::Open(const QStringList &files, Mode mode)
{
    const SortedInputFiles input = SortInputFiles(files);
    if (input.configurations.isEmpty())
    {
        OpenLogs(input.logs, mode);
        return Outcome::OpenedLogs;
    }
    if (input.configurations.size() > 1)
    {
        mServices.prompts.Show(
            mWindow,
            UserPrompts::Severity::Warning,
            tr("Multiple Configurations Selected"),
            tr("Found %n configuration files in the input. Drop or open exactly one configuration "
               "file alongside your log files.\n\nConfigurations:\n%1",
               nullptr,
               static_cast<int>(input.configurations.size()))
                .arg(input.configurations.join(QChar('\n')))
        );
        return Outcome::RejectedSeveralConfigurations;
    }

    const QString &path = input.configurations.front();
    if (input.logs.isEmpty())
    {
        return OpenConfigurationAlone(path);
    }
    std::optional<loglib::LogConfiguration> configuration = Read(path);
    if (!configuration.has_value())
    {
        return Outcome::Failed;
    }
    // The columns of the configuration would not fit the rows of a log that is open.
    if (!HasNoLogToKeep(Session()))
    {
        mTabs->AddTab();
    }
    // An empty tab can still have filters and columns.
    else if (!mArchive->PrepareClose(&Session()))
    {
        return Outcome::Cancelled;
    }
    // If none of the logs can be opened, the session still names its own source.
    AskBeforeListening(*configuration);
    Session().Loader()->ReplaceWithFiles(std::move(*configuration), path, input.logs);
    return Outcome::AppliedConfigurationToLogs;
}

SessionOpener::Outcome SessionOpener::OpenConfigurationAlone(const QString &path)
{
    std::optional<loglib::LogConfiguration> configuration = Read(path);
    if (!configuration.has_value())
    {
        return Outcome::Failed;
    }
    if (const loglib::SourceDescriptor *const files = FileSourceOf(configuration->source); files != nullptr)
    {
        // A session of the logs that this tab shows only changes how they look, unless they are followed.
        const LogSession &session = Session();
        const bool hasRows = session.Model()->rowCount() > 0 || session.IsSessionActive();
        const bool isLiveTail = session.IsFileTail() || files->follow;
        if (!hasRows || isLiveTail || !NamesSameFiles(session.CurrentSource(), configuration->source))
        {
            return OpenSessionWithLogs(std::move(*configuration), path);
        }
    }
    if (configuration->source.has_value() && configuration->source->kind != loglib::SourceDescriptor::Kind::File)
    {
        return OpenSessionWithLogs(std::move(*configuration), path);
    }
    if (Session().IsSessionActive())
    {
        Session().ShowStatus(tr("'%1' was not applied, because this tab is still reading its log. Stop the stream or "
                                "wait for the file to load first.")
                                 .arg(QFileInfo(path).fileName()));
        return Outcome::RejectedWhileReading;
    }
    // An open log keeps its rows, and its view is what the configuration replaces. An empty tab can have unsaved
    // filters.
    if (Session().HasNoLog() ? !mArchive->PrepareClose(&Session())
                             : !mArchive->PrepareConfiguration(&Session(), QFileInfo(path).fileName()))
    {
        return Outcome::Cancelled;
    }
    Session().Loader()->ApplyConfiguration(std::move(*configuration), path);
    return Outcome::AppliedConfiguration;
}

SessionOpener::Outcome SessionOpener::OpenSessionWithLogs(loglib::LogConfiguration session, const QString &path)
{
    if (const loglib::SourceDescriptor *const files = FileSourceOf(session.source);
        files != nullptr && !ConfirmNetworkFiles(*files))
    {
        return Outcome::Cancelled;
    }
    AskBeforeListening(session);
    OpenInEmptyTab(std::move(session), path);
    return Outcome::OpenedSession;
}

void SessionOpener::OpenLogs(const QStringList &files, Mode mode)
{
    if (files.isEmpty())
    {
        return;
    }
    const bool joinsThisTab = mode == Mode::AddToTab && TakesMoreFiles(Session());
    if (!joinsThisTab && !HasNoLogToKeep(Session()))
    {
        mTabs->AddTab();
    }
    // Who adds files to a log asked for one table. Who had a view set up would lose it in separate tabs.
    const bool offersTabs = !joinsThisTab && !Session().HasViewToLose();
    Session().Loader()->OpenFiles(files);
    if (std::vector<QStringList> logs = GroupByLog(files); offersTabs && logs.size() > 1)
    {
        Session().SetMergedLogs(std::move(logs));
    }
    else
    {
        Session().DismissMergedLogs();
    }
}

void SessionOpener::OpenInSeparateTabs(LogSession *session)
{
    const int first = mTabs->IndexOf(session);
    if (first < 0 || session->MergedLogs().size() < 2)
    {
        return;
    }
    // A copy, because clearing the tab ends the offer.
    const std::vector<QStringList> logs = session->MergedLogs();
    if (!mArchive->PrepareClose(session))
    {
        return;
    }
    // Otherwise the columns of the other logs would stay.
    session->Clear();
    session->Loader()->OpenFiles(logs.front());
    for (std::size_t i = 1; i < logs.size(); ++i)
    {
        mTabs->AddTab();
        Session().Loader()->OpenFiles(logs[i]);
    }
    mTabs->setCurrentIndex(first);
}

void SessionOpener::OpenFromOutside(const QStringList &files)
{
    QString message;
    switch (Open(files))
    {
    case Outcome::AppliedConfiguration:
        message = tr("Loaded '%1' as a configuration. Open log files (File \u25B8 Open\u2026) to populate the view.");
        break;
    case Outcome::AppliedConfigurationToLogs:
        message = tr("Loaded '%1' as a configuration; streaming queued log files into it.");
        break;
    default:
        return;
    }
    message = message.arg(SortInputFiles(files).configurations.front());
    Session().ShowStatus(message);
    // Someone who started the program in a terminal looks there.
    qInfo().noquote() << message;
}

QStringList SessionOpener::AskForFiles()
{
    const QStringList files = mServices.prompts.ChooseFilesToOpen(
        mWindow, {.title = tr("Select Log Files"), .folder = mServices.remembered.OpenFolder(), .filter = LogFilter()}
    );
    if (!files.isEmpty())
    {
        mServices.remembered.RememberOpenFolderOf(files.first());
    }
    return files;
}

void SessionOpener::ChooseFiles()
{
    Open(AskForFiles());
}

void SessionOpener::ChooseFilesToAdd()
{
    Open(AskForFiles(), Mode::AddToTab);
}

void SessionOpener::ChooseFileToFollow()
{
    const QString file = mServices.prompts.ChooseFileToOpen(
        mWindow,
        {
            .title = tr("Open Log Stream"),
            .folder = mServices.remembered.OpenFolder(),
            .filter = tr("Structured Logs (*.json *.jsonl *.ndjson *.logfmt *.csv *.log *.txt);;All Files (*.*)"),
        }
    );
    if (file.isEmpty())
    {
        return;
    }
    mServices.remembered.RememberOpenFolderOf(file);
    if (!TakesStream())
    {
        mTabs->AddTab();
    }
    Session().Loader()->OpenLiveTail(file);
}

void SessionOpener::ChooseConfiguration()
{
    const QString file = mServices.prompts.ChooseFileToOpen(
        mWindow,
        {
            .title = tr("Load Configuration"),
            .folder = mServices.remembered.OpenFolder(),
            .filter = tr("JSON (*.json);;All Files (*)"),
        }
    );
    if (!file.isEmpty())
    {
        mServices.remembered.RememberOpenFolderOf(file);
        LoadConfiguration(file);
    }
}

void SessionOpener::LoadConfiguration(const QString &path)
{
    OpenConfigurationAlone(path);
}

void SessionOpener::OpenRecent(const QString &uuid)
{
    if (uuid.isEmpty())
    {
        return;
    }
    const QString path = mServices.session.history.PathForUuid(uuid);
    if (!QFileInfo::exists(path))
    {
        mServices.prompts.Show(
            mWindow,
            UserPrompts::Severity::Warning,
            tr("Recent Session Unavailable"),
            tr("The JSON for this recent session has been removed. Dropping it from the list.")
        );
        mServices.session.history.Remove(uuid);
        return;
    }
    try
    {
        OpenInEmptyTab(loglib::LoadConfiguration(logapp::QStringToFsPath(path)), path, uuid);
    }
    catch (const std::exception &error)
    {
        mServices.prompts.Show(
            mWindow,
            UserPrompts::Severity::Warning,
            tr("Cannot Open Recent Session"),
            tr("Failed to parse '%1':\n%2\n\nDropping this entry from Recent Sessions.")
                .arg(path, QString::fromUtf8(error.what()))
        );
        if (logapp::LooksLikeUuid(uuid))
        {
            mServices.session.history.Remove(uuid);
        }
    }
}

void SessionOpener::OpenLastSession(const QString &path)
{
    if (!QFileInfo::exists(path))
    {
        return;
    }
    std::optional<loglib::LogConfiguration> session = Read(path);
    if (!session.has_value())
    {
        return;
    }
    // Only a file of the history may be written again under its identity.
    const QFileInfo file(path);
    const QString name = file.completeBaseName();
    const bool isFromHistory =
        !QUuid::fromString(name).isNull() && file.absoluteDir() == QDir(mServices.session.history.SessionsDir());
    if (!isFromHistory)
    {
        AskBeforeListening(*session);
    }
    Session().Loader()->OpenSession(
        std::move(*session),
        path,
        isFromHistory ? name : QString(),
        mServices.session.settings.ListenAgainAtStart() ? SessionLoader::Listening::Start
                                                        : SessionLoader::Listening::Wait
    );
}

void SessionOpener::OpenInEmptyTab(loglib::LogConfiguration session, const QString &path, const QString &uuid)
{
    if (!IsTabEmpty())
    {
        mTabs->AddTab();
    }
    else if (mArchive->PrepareClose(&Session()))
    {
        // An empty tab can still have filters and columns.
        Session().Clear();
    }
    else
    {
        return;
    }
    OpenInThisTab(std::move(session), path, uuid);
}

void SessionOpener::OpenInThisTab(loglib::LogConfiguration session, const QString &path, const QString &uuid)
{
    Session().Loader()->OpenSession(std::move(session), path, uuid);
    if (Session().SavesColumnsOnly())
    {
        mServices.prompts.Show(
            mWindow,
            UserPrompts::Severity::Information,
            tr("Standard Input Session"),
            tr("This saved session includes a stdin source; the columns and filters have been restored, but stdin "
               "cannot be reopened. Relaunch with `-` or `--stdin` to read from a new pipe.")
        );
    }
}

bool SessionOpener::ConfirmNetworkFiles(const loglib::SourceDescriptor &source)
{
    const QStringList files = NetworkFilesOf(source);
    if (files.isEmpty())
    {
        return true;
    }
    const UserPrompts::Answer answer = mServices.prompts.Ask(
        mWindow,
        {
            .title = tr("Open Session"),
            .text = tr("This session opens files from another computer. Open them?"),
            .explanation = files.first(),
            .details = files.size() > 1 ? files.join(QLatin1Char('\n')) : QString(),
            .accept = tr("Open"),
        }
    );
    return answer == UserPrompts::Answer::Accept;
}

std::optional<loglib::LogConfiguration> SessionOpener::Read(const QString &path)
{
    try
    {
        return loglib::LoadConfiguration(logapp::QStringToFsPath(path));
    }
    catch (const std::exception &error)
    {
        mServices.prompts.Show(
            mWindow, UserPrompts::Severity::Warning, tr("Error Parsing Configuration"), QString::fromUtf8(error.what())
        );
        return std::nullopt;
    }
}

void SessionOpener::ChooseNetworkStream()
{
    NetworkStreamDialog dialog(mServices.prompts, mServices.remembered, mServices.templates, mWindow);
    if (dialog.exec() == QDialog::Accepted)
    {
        OpenNetworkStream(dialog.Configuration());
    }
}

void SessionOpener::ChangeFailedAddress()
{
    const std::vector<OpenFailure> &failures = Session().OpenFailures();
    const auto failed = std::ranges::find(failures, OpenFailure::Kind::Listener, &OpenFailure::kind);
    // A copy, because opening clears the failures.
    const std::optional<NetworkStreamConfig> listener = failed != failures.end() ? failed->listener : std::nullopt;
    if (!listener.has_value())
    {
        return;
    }
    NetworkStreamDialog dialog(mServices.prompts, mServices.remembered, mServices.templates, mWindow);
    dialog.setWindowTitle(tr("Change Address"));
    dialog.ShowConfiguration(*listener);
    if (dialog.exec() == QDialog::Accepted)
    {
        OpenNetworkStream(dialog.Configuration());
    }
}

void SessionOpener::ChangeAddress()
{
    const LogSession &session = Session();
    if (!session.IsNetworkStream())
    {
        return;
    }
    NetworkStreamDialog dialog(mServices.prompts, mServices.remembered, mServices.templates, mWindow);
    dialog.setWindowTitle(tr("Change Address"));
    if (const std::optional<NetworkStreamConfig> config =
            ListenerConfigOf(session.CurrentSource().value_or(loglib::SourceDescriptor()));
        config.has_value())
    {
        dialog.ShowConfiguration(*config);
    }
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }
    if (const int rows = session.Model()->rowCount(); rows > 0)
    {
        const UserPrompts::Answer answer = mServices.prompts.Ask(
            mWindow,
            {
                .severity = UserPrompts::Severity::Warning,
                .title = tr("Change Address"),
                .text = tr("Changing the address removes the %n lines of this tab.", nullptr, rows),
                .explanation =
                    tr("The filters, the sorting and the highlight rules stay. To keep the lines, cancel "
                       "and export the session as a bundle first."),
                .accept = tr("Change Address"),
            }
        );
        if (answer != UserPrompts::Answer::Accept)
        {
            return;
        }
    }
    session.Loader()->Listen(dialog.Configuration());
}

void SessionOpener::OpenNetworkStream(
    const NetworkStreamDialog::Config &stream, std::optional<std::size_t> maxQueueBytes
)
{
    OpenLiveStream(
        TakesStream(),
        [&](const jspdlog::json_logger &logger) { return OpenNetworkListener(stream, maxQueueBytes, logger); },
        [&stream](const std::exception &error) { return OpenFailure::OfListener(stream, error); }
    );
}

void SessionOpener::OpenStandardInput()
{
    // Reading from a terminal would wait for the user to type.
    if (loglib::IsStdinInteractive())
    {
        Session().ClearOpenFailures();
        OpenFailure failure = OpenFailure::OfStandardInput(
            tr("it is a terminal, not a pipe or a redirected file. Pipe log data into the viewer (e.g. `mysvc | "
               "StructuredLogViewer -`) or redirect from a file (`StructuredLogViewer --stdin < mylog.log`)")
        );
        Session().AddOpenFailures({std::move(failure)});
        return;
    }
    // At the start of the program, standard input replaces a file that is still being opened.
    const bool opened = OpenLiveStream(
        Session().HasNoLog(),
        [](const jspdlog::json_logger &logger) { return ::OpenStandardInput(logger); },
        [](const std::exception &error) { return OpenFailure::OfStandardInput(QString::fromUtf8(error.what())); }
    );
    if (opened)
    {
        Session().ShowStatus(tr("Reading from standard input. This session will not be added to Recent Sessions."));
    }
}

bool SessionOpener::OpenLiveStream(
    bool reusesTab,
    const std::function<LiveStream(const jspdlog::json_logger &)> &open,
    const std::function<OpenFailure(const std::exception &)> &describeFailure
)
{
    Session().ClearOpenFailures();
    // The stream logs under the identity of its session, which may not exist yet.
    const SessionInstanceId id = reusesTab ? Session().InstanceId() : SessionInstanceId::Next();
    LiveStream stream;
    try
    {
        stream = open(mServices.session.loggers.loglib.with({loglib::field::SESSION, id.value()}));
    }
    catch (const std::exception &error)
    {
        OpenFailure failure = describeFailure(error);
        mServices.session.loggers.app.warn(
            std::runtime_error(failure.Text().toStdString()), "opening the stream failed"
        );
        Session().AddOpenFailures({std::move(failure)});
        return false;
    }
    if (!reusesTab)
    {
        mTabs->AddTab(/*select=*/true, id);
    }
    Session().Loader()->OpenLiveStream(std::move(stream));
    return true;
}
