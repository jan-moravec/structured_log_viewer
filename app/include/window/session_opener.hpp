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
#include "window/window_services.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QObject>
#include <QString>
#include <QStringList>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>

class LogSession;
class QMimeData;
class QWidget;
class SessionArchive;
class SessionTabs;

/** @brief Opens everything that a window can show. */
class SessionOpener : public QObject
{
    Q_OBJECT

public:
    /** @brief What happens to the files that the selected tab already shows. */
    enum class Mode : std::uint8_t
    {
        /** @brief New files are added to them. A stream is replaced anyway. */
        Append,
        Replace,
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

    SessionOpener(SessionTabs *tabs, SessionArchive *archive, const WindowServices &services, QWidget *window);

    /** @brief Whether a drop contains files. */
    [[nodiscard]] static bool AcceptsDrop(const QMimeData &data);
    void OpenDropped(const QMimeData &data, Qt::KeyboardModifiers modifiers);

    /**
     * @brief Opens logs, a configuration, or a configuration together with the logs it is for.
     *
     * A saved session opens its own logs, in a tab of its own if this one is in use.
     */
    Outcome Open(const QStringList &files, Mode mode = Mode::Append);

    /** @brief Opens files from the command line or another program, and says how a configuration was used. */
    void OpenFromOutside(const QStringList &files);

    /** @brief Opens files that the user chooses. With Shift they replace the current ones. */
    void ChooseFiles();
    void ChooseFilesForNewTab();

    /** @brief Follows a file that the user chooses. */
    void ChooseFileToFollow();

    /** @brief Loads a configuration or a session that the user chooses into this tab. */
    void ChooseConfiguration();
    void LoadConfiguration(const QString &path);

    /** @brief Listens on a port that the user enters. */
    void ChooseNetworkStream();

    /** @brief Listens on a port. The size of the buffer for lines that were not read yet has a default. */
    void OpenNetworkStream(
        const NetworkStreamDialog::Config &stream, std::optional<std::size_t> maxQueueBytes = std::nullopt
    );
    void OpenStandardInput();

    /** @brief Opens a session from the history. One that cannot be opened is removed from the history. */
    void OpenRecent(const QString &uuid);

    /** @brief Opens the session of the last run in this tab. Does nothing if the file is gone. */
    void OpenLastSession(const QString &path);

    /** @brief Adds a tab, unless the selected one is empty. */
    void SelectEmptyTab();

private:
    [[nodiscard]] LogSession &Session() const;
    [[nodiscard]] bool IsTabEmpty() const;
    [[nodiscard]] QStringList AskForFiles();

    bool OpenLogs(const QStringList &files, Mode mode);

    /** @brief Handles a configuration without logs. */
    Outcome OpenConfigurationAlone(const QString &path, Mode mode);

    /** @brief Opens a session that names its own logs. */
    Outcome OpenSessionWithLogs(loglib::LogConfiguration session, const QString &path, Mode mode);

    /** @brief Opens a session in the selected tab if that is empty, and in a new one otherwise. */
    void OpenInEmptyTab(loglib::LogConfiguration session, const QString &path, const QString &uuid = {});

    /** @brief Opens a session in the selected tab. Tells the user if it was a stream, which has to be opened again. */
    void OpenInThisTab(loglib::LogConfiguration session, const QString &path, const QString &uuid = {});

    /** @brief Asks before files of another computer are opened, because that can send the login of the user there. */
    [[nodiscard]] bool ConfirmNetworkFiles(const loglib::SourceDescriptor &source);

    /** @brief Reads a configuration, or shows why that failed. */
    [[nodiscard]] std::optional<loglib::LogConfiguration> Read(const QString &path);

    /**
     * @brief Opens a stream in this tab or a new one. If it fails, the error goes to this tab and no tab is added.
     *
     * @param errorText What failed, without the reason.
     */
    bool OpenLiveStream(
        bool reusesTab,
        const std::function<LiveStream(const jspdlog::json_logger &)> &open,
        const QString &errorTitle,
        const QString &errorText
    );

    SessionTabs *mTabs;
    SessionArchive *mArchive;
    WindowServices mServices;
    QWidget *mWindow;
};
