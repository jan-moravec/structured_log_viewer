/**
 * @brief What tabs, windows and questions say about a session.
 *
 * A tab shows a name, a mark for what the session is doing, and a tooltip with more. These functions put that together
 * from the public state of a LogSession, so the session knows nothing about how it is shown.
 */
#pragma once

#include <QString>

#include <cstdint>

namespace logapp
{

class LogSession;

/** @brief What a session is doing that a tab has to show. If several apply, the first one in this order counts. */
enum class SessionActivity : std::uint8_t
{
    /** @brief Something failed and the user has not seen the message, or a file could not be opened. */
    Failed,
    /** @brief The program that wrote to the standard input is gone. */
    Disconnected,
    /** @brief A port is open and nothing has connected yet. */
    Listening,
    Paused,
    /** @brief A live source is running and available. */
    Live,
    /** @brief A worker is opening a file. */
    Decompressing,
    Exporting,
    /** @brief A file is being read and has not delivered a row yet. */
    Parsing,
    /** @brief A followed file is not there at the moment. */
    Waiting,
    /** @brief None of the others. */
    Idle,
};

/** @brief The names of a session. All are empty for a new tab. */
struct SessionLabels
{
    /** @brief The name without a path: the one that the user gave, of the file or stream, or from a saved window. */
    QString shortLabel;
    /** @brief The full path or address. */
    QString tooltip;
    /** @brief Like tooltip. The question before closing uses it to name the source. */
    QString sourceLabel;
};

/** @brief How a tab shows its session. */
struct SessionDescription
{
    /** @brief The text of the tab: a symbol, the name, the activity in a word, and a dot for unsaved changes. */
    QString title;
    /** @brief Several lines: the full name, the activity, unsaved changes, parse errors and dropped data. */
    QString tooltip;
    /** @brief The activity in a word. */
    QString state;
    bool hasParseErrors = false;
};

/**
 * @brief What a session is doing.
 *
 * @param session The session to look at.
 * @param hasFailureNotice Whether a message about a failure waits for the tab, which the session does not know.
 */
[[nodiscard]] SessionActivity ActivityOf(const LogSession &session, bool hasFailureNotice = false);

[[nodiscard]] SessionLabels LabelsOf(const LogSession &session);

/** @brief The name of a session, or a word for one that has none. */
[[nodiscard]] QString NameOf(const LogSession &session);

/**
 * @brief Title, tooltip and activity of a session.
 *
 * A session also counts as failed if it names a source that could not be opened, until the user closes the message.
 *
 * @param session The session to describe.
 * @param hasFailureNotice See ActivityOf.
 */
[[nodiscard]] SessionDescription DescribeSession(const LogSession &session, bool hasFailureNotice = false);

/** @brief Tells the user why a network stream has lost bytes. */
[[nodiscard]] QString NetworkDropExplanation();

} // namespace logapp
