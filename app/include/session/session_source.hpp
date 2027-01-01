/**
 * @brief What one tab has open, and in which state that is.
 *
 * A session is always in exactly one of the states of SourceState. SessionSource keeps the state together with the
 * description of the source, which is saved with the session, the name of what is being read, and whether a live source
 * is available right now. Everything that shows a tab reads it, and names, tooltips and menus follow from it.
 *
 * SessionLoader owns one and is the only one that changes it. The others get it as a constant from LogSession.
 */
#pragma once

#include <loglib/config/log_configuration.hpp>

#include <QElapsedTimer>
#include <QObject>
#include <QString>

#include <cstdint>
#include <optional>
#include <string>

namespace logapp
{

/** @brief What a session does with its source. */
enum class SourceState : std::uint8_t
{
    /** @brief Nothing is described. */
    None,
    /** @brief A configuration or a saved tab names a source that is not open. */
    Named,
    /** @brief Files are being opened or parsed. */
    Loading,
    /** @brief A stream runs. */
    Live,
    /** @brief Everything is read, or the stream ended. */
    Finished,
};

/**
 * @brief The source of one session and its state.
 *
 * Every function that changes it sets all values first and then emits changed once.
 */
class SessionSource : public QObject
{
    Q_OBJECT

public:
    explicit SessionSource(QObject *parent);

    [[nodiscard]] SourceState State() const noexcept
    {
        return mState;
    }

    /** @brief The source as it is saved. It is empty if nothing names one. */
    [[nodiscard]] const std::optional<loglib::SourceDescriptor> &Descriptor() const noexcept
    {
        return mDescriptor;
    }

    /**
     * @brief The name of the file that is being parsed, or of the running stream. It is empty while nothing runs, and
     * while the first file is opened.
     */
    [[nodiscard]] const QString &Name() const noexcept
    {
        return mName;
    }

    /** @brief Whether the source is currently not available, for example because a followed file was deleted. */
    [[nodiscard]] bool IsWaiting() const noexcept
    {
        return mIsWaiting;
    }

    /** @brief Runs since the stream started. */
    [[nodiscard]] const QElapsedTimer &SinceLive() const noexcept
    {
        return mLiveTime;
    }

    /** @brief Whether files are being read or a stream runs. */
    [[nodiscard]] bool IsActive() const noexcept
    {
        return mState == SourceState::Loading || mState == SourceState::Live;
    }

    /** @brief Whether a stream runs. */
    [[nodiscard]] bool IsLive() const noexcept
    {
        return mState == SourceState::Live;
    }

    /**
     * @brief Whether there is no log: no rows, nothing that loads and no load that ended.
     *
     * The session can still have filters and columns, and name a source that is not open.
     */
    [[nodiscard]] bool HasNoLog() const noexcept
    {
        return mState == SourceState::None || mState == SourceState::Named;
    }

    /** @brief Whether the source can be opened again, so that a session with it can be saved. */
    [[nodiscard]] bool CanReopen() const noexcept;

    /** @brief Whether the source is standard input, which cannot be read again. */
    [[nodiscard]] bool IsStandardInput() const noexcept;

    /** @brief Whether the source is a network address, whether or not it listens. */
    [[nodiscard]] bool IsNetworkStream() const noexcept;

    /** @brief Whether the source is a file that is followed, also once it has stopped. */
    [[nodiscard]] bool IsFileTail() const noexcept;

    /**
     * @brief Whether the rows arrive as a stream, from the network, from standard input or from a followed file, also
     * once it has ended.
     */
    [[nodiscard]] bool IsStream() const noexcept;

    /** @brief Names a source without opening it. */
    void Describe(std::optional<loglib::SourceDescriptor> source);

    /** @brief A file is being opened. */
    void StartOpening();

    /**
     * @brief The first file of a load is being parsed.
     *
     * @param source The source that it makes up.
     * @param name The name of the file.
     */
    void StartFile(loglib::SourceDescriptor source, QString name);

    /** @brief Another file is being parsed after the first one. */
    void ContinueWithFile(const std::string &path, const std::string &key, QString name);

    /** @brief A stream runs. The source must be described. */
    void StartStream(QString name);

    /** @brief Everything is read, or the stream ended. */
    void Finish();

    /** @brief Nothing came of opening a file. The state is what it was before. */
    void Abandon();

    /** @brief Forgets that anything was read, because its rows are gone. The source stays named. */
    void Unload();

    /** @brief Forgets the source, and that anything was read. */
    void Forget();

    /** @brief Adds a file to a source of files that does not name it yet, without reading it. */
    void AddFile(const std::string &path, const std::string &key);

    /** @brief The followed file is no longer followed, because other files are added after it. */
    void EndFollowing();

    /** @brief Keeps the format that was found in a stream, so that it is saved. */
    void SetFormat(const loglib::FormatSpec &format);

    /** @brief Records whether opening the saved session looks for rotated files. */
    void SetFollowsRotatedFiles(bool follows);

    void SetWaiting(bool waiting);

signals:
    /**
     * @brief The state or a value changed.
     *
     * @param savedPart Whether the change is one that a saved session has to keep.
     */
    void changed(bool savedPart);

private:
    /** @brief The state of a source that nothing reads. */
    [[nodiscard]] SourceState IdleState() const noexcept;

    SourceState mState = SourceState::None;
    std::optional<loglib::SourceDescriptor> mDescriptor;
    QString mName;
    bool mIsWaiting = false;
    // A load has ended and its rows are still there, if it had any.
    bool mHasRead = false;
    QElapsedTimer mLiveTime;
};

} // namespace logapp
