/**
 * @brief Opens logs, streams and saved sessions in the tabs of a window.
 *
 * SessionOpener decides which tab a source goes to, and asks the user where that is needed: which file to open, whether
 * a session on another computer is fine, and through SessionArchive what happens to the session that is replaced. The
 * SessionLoader of the chosen tab then does the work.
 */
#pragma once

#include "dialogs/network_stream_dialog.hpp"
#include "session/live_stream.hpp"
#include "session/open_failure.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "tabs/window_services.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QObject>
#include <QString>
#include <QStringList>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <optional>

class QMimeData;
class QWidget;

namespace logapp
{

class LogSession;
class SessionArchive;
class SessionTabs;

/** @brief Opens everything that a window can show. */
class SessionOpener : public QObject
{
    Q_OBJECT

public:
    /** @brief Where logs go if the selected tab has a log already. An empty tab takes them in both cases. */
    enum class Mode : std::uint8_t
    {
        /** @brief Into a tab of their own, so the log of the selected tab stays as it is. */
        NewTab,
        /** @brief Into the table of the selected tab. A stream cannot take files, so they get a tab of their own. */
        AddToTab,
    };

    /** @brief What Open did. */
    enum class Outcome : std::uint8_t
    {
        OpenedLogs,
        AppliedConfiguration,
        AppliedConfigurationToLogs,
        OpenedSession,
        /** @brief Only one configuration at a time is possible. */
        RejectedSeveralConfigurations,
        /** @brief The columns cannot change while the tab is reading a log. */
        RejectedWhileReading,
        /** @brief The configuration could not be read. */
        Failed,
        /** @brief The user wanted to keep the session of the tab. */
        Cancelled,
    };

    SessionOpener(SessionTabs *tabs, SessionArchive *archive, WindowServices services, QWidget *window);

    /** @brief Whether a drop contains files. */
    [[nodiscard]] static bool AcceptsDrop(const QMimeData &data);

    /** @brief The files of a drop. */
    [[nodiscard]] static QStringList DroppedFiles(const QMimeData &data);

    void OpenDropped(const QMimeData &data, Mode mode = Mode::NewTab);

    /**
     * @brief Whether a tab has no log that opening another one there would take away.
     *
     * Such a tab can still have columns and filters, or name a source that could not be opened.
     */
    [[nodiscard]] static bool HasNoLogToKeep(const LogSession &session);

    /** @brief Whether more files can join the log of a tab. A stream has only one source. */
    [[nodiscard]] static bool TakesMoreFiles(const LogSession &session);

    /**
     * @brief Opens logs, a configuration, or a configuration together with the logs it is for.
     *
     * A saved session opens its own logs, in a tab of its own if this one is in use. The session of a network stream
     * waits there until the user starts it, because a file must not open a port on its own.
     */
    Outcome Open(
        const QStringList &files,
        Mode mode = Mode::NewTab,
        SessionLoader::RotatedHistory history = SessionLoader::RotatedHistory::Add
    );

    /** @brief Opens files from the command line or another program, and says how a configuration was used. */
    void OpenFromOutside(
        const QStringList &files, SessionLoader::RotatedHistory history = SessionLoader::RotatedHistory::Add
    );

    /** @brief Opens files that the user chooses, in a new tab if this one has a log. */
    void ChooseFiles();

    /**
     * @brief Reads the logs of a tab again, each in a tab of its own. The first one stays in this tab.
     *
     * Does nothing if the tab does not offer it, see LogSession::MergedLogs.
     */
    void OpenInSeparateTabs(LogSession *session);

    /** @brief Adds files that the user chooses to the log of this tab. */
    void ChooseFilesToAdd();

    /** @brief Follows a file that the user chooses. */
    void ChooseFileToFollow();

    /** @brief Loads a configuration or a session that the user chooses, as a drop of the file does. */
    void ChooseConfiguration();
    void LoadConfiguration(const QString &path);

    /** @brief Listens on a port that the user enters. */
    void ChooseNetworkStream();

    /**
     * @brief Lets the user change where and how the network stream of this tab listens, and starts it again there.
     *
     * The filters stay and the rows go, so it asks first if there are any. Does nothing for any other tab.
     */
    void ChangeAddress();

    /**
     * @brief Shows the choices of the network stream that could not start, and opens it with the ones the user takes.
     *
     * The tab can have a stream of its own, which this leaves alone. Does nothing without such a failure.
     */
    void ChangeFailedAddress();

    /** @brief Listens on a port. The size of the buffer for lines that were not read yet has a default. */
    void OpenNetworkStream(
        const NetworkStreamDialog::Config &stream, std::optional<std::size_t> maxQueueBytes = std::nullopt
    );
    void OpenStandardInput();

    /** @brief Opens a session from Recent Sessions. One that cannot be read any more is removed from the list. */
    void OpenRecent(const QString &id);

    /** @brief Adds a tab, unless the selected one is empty. */
    void SelectEmptyTab();

    /** @brief Makes a session that the program did not save itself wait for the user before it listens. */
    static void AskBeforeListening(loglib::LogConfiguration &session);

private:
    [[nodiscard]] LogSession &Session() const;

    /** @brief Whether the selected tab has neither a log nor a source, so a session can open in it. */
    [[nodiscard]] bool IsTabEmpty() const;

    /** @brief Whether a stream can open in this tab. It then keeps the columns and filters that were loaded there. */
    [[nodiscard]] bool TakesStream() const;

    [[nodiscard]] QStringList AskForFiles();

    void OpenLogs(const QStringList &files, Mode mode, SessionLoader::RotatedHistory history);

    /** @brief Handles a configuration without logs. */
    Outcome OpenConfigurationAlone(const QString &path, SessionLoader::RotatedHistory history);

    /** @brief Opens a session that names its own logs. */
    Outcome OpenSessionWithLogs(
        loglib::LogConfiguration session, const QString &path, SessionLoader::RotatedHistory history
    );

    /**
     * @brief Opens a session in the selected tab if that is empty, and in a new one otherwise. Tells the user if it was
     * standard input, which is gone.
     *
     * @param path Where the user's file of the session is, for messages. Empty for a session from the store.
     * @param saved The handle of a session from the store.
     */
    void OpenInEmptyTab(
        loglib::LogConfiguration session,
        const QString &path,
        SavedSession saved = {},
        SessionLoader::RotatedHistory history = SessionLoader::RotatedHistory::Add
    );

    /** @brief Asks before files of another computer are opened, because that can send the login of the user there. */
    [[nodiscard]] bool ConfirmNetworkFiles(const loglib::SourceDescriptor &source);

    /** @brief Reads a configuration, or shows why that failed. */
    [[nodiscard]] std::optional<loglib::LogConfiguration> Read(const QString &path);

    /**
     * @brief Opens a stream in this tab or a new one. If it fails, this tab says why and no tab is added.
     *
     * @param describeFailure Turns the exception into what the tab says.
     */
    bool OpenLiveStream(
        bool reusesTab,
        const std::function<LiveStream(const jspdlog::json_logger &)> &open,
        const std::function<OpenFailure(const std::exception &)> &describeFailure
    );

    SessionTabs *mTabs;
    SessionArchive *mArchive;
    WindowServices mServices;
    QWidget *mWindow;
};

} // namespace logapp
