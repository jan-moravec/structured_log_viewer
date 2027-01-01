/**
 * @brief Keeps the rows of a live tail as they are while something reads them.
 *
 * An export reads the table on a worker thread, without a lock, so nothing may add or remove rows meanwhile. A
 * StreamPauseScope pauses a running live tail, and the stream goes on when the scope ends, on every path out of the
 * code. ExportActions keeps one while its dialog is open, so that the counts there stay true, and SessionExporter keeps
 * one until its worker has ended. The two may overlap.
 *
 * QtStreamingLogSink does the work and describes how rows wait. LogSession passes the calls on and tells the window.
 */
#pragma once

#include <QPointer>

#include <cstdint>
#include <optional>

namespace logapp
{

class LogSession;

/** @brief Pauses the live tail of a session for as long as this object exists. Use it on the GUI thread. */
class StreamPauseScope
{
public:
    /** @brief Pauses the session if it is a running live tail. Otherwise there is nothing to do. */
    explicit StreamPauseScope(LogSession &session);

    /** @brief Lets the stream go on, unless the user has paused it or somebody else still needs the pause. */
    ~StreamPauseScope();

    StreamPauseScope(const StreamPauseScope &) = delete;
    StreamPauseScope &operator=(const StreamPauseScope &) = delete;
    StreamPauseScope(StreamPauseScope &&) = delete;
    StreamPauseScope &operator=(StreamPauseScope &&) = delete;

    /**
     * @brief Whether the rows are still the ones from the start of the scope, and stay as they are.
     *
     * This ends when the tab is closed, when the stream is stopped, or when another source starts to load.
     */
    [[nodiscard]] bool IsIntact() const;

    /** @brief How many rows were lost because more arrived during the pause than the row limit allows. */
    [[nodiscard]] std::uint64_t DroppedRows() const;

    /** @brief Leaves the stream paused. For a session that is about to be deleted. */
    void Abandon() noexcept;

private:
    /** @brief The tab can close while the scope exists. */
    QPointer<LogSession> mSession;
    /** @brief What LogSession::HoldRows returned. Empty if there was no live tail to pause. */
    std::optional<std::uint64_t> mHold;
};

} // namespace logapp
