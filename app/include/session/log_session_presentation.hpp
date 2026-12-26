/**
 * @brief Small types that describe a session to the rest of the app.
 *
 * They are plain values without Qt widgets or models. Most of them keep the content of a dock for a tab that is not
 * selected. LogSession stores them, the docks and the window read and write them, and WorkspacePersistence saves the
 * kind of source.
 */
#pragma once

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/row_batch.hpp>

#include <QString>

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

/**
 * @brief Tells sessions apart while the program runs.
 *
 * It is not saved. The id that finds a session again after a restart is the one of SessionHistoryManager.
 */
class SessionInstanceId
{
public:
    using Value = std::uint64_t;

    /** @brief Stands for no session. */
    SessionInstanceId() = default;

    /** @brief Wraps a number, where zero stands for no session. */
    constexpr explicit SessionInstanceId(Value value) noexcept
        : mValue(value)
    {
    }

    [[nodiscard]] constexpr Value value() const noexcept
    {
        return mValue;
    }

    /** @brief Whether this stands for a session. */
    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return mValue != 0;
    }

    friend constexpr bool operator==(SessionInstanceId lhs, SessionInstanceId rhs) noexcept = default;

    friend constexpr auto operator<=>(SessionInstanceId lhs, SessionInstanceId rhs) noexcept = default;

    /** @brief Gives an identity that no session had before. Safe to call from any thread. */
    [[nodiscard]] static SessionInstanceId Next() noexcept;

private:
    Value mValue = 0;
};

/**
 * @brief Kind of source behind a session.
 *
 * A saved workspace stores the numbers. Keep them, and add new kinds at the end.
 */
enum class SessionSourceMode : std::uint8_t
{
    /** @brief A new tab without a source. */
    Empty = 0,

    /** @brief One file that is read once. */
    File = 1,

    /** @brief Several files that are read one after another. */
    MultiFile = 2,

    /** @brief A file that is still being opened, for example unpacked. */
    Compressed = 3,

    /** @brief A session bundle that is still being opened and brings its own configuration. */
    Bundle = 4,

    /** @brief A file that is followed while it grows. */
    LiveTailFile = 5,

    /** @brief A TCP or UDP port. */
    Network = 6,

    /** @brief Standard input. */
    Stdin = 7,

    /** @brief A saved configuration without a source. */
    ConfigOnly = 8,
};

/** @brief What a session is doing. Several of these can be true at once, so they are bits. */
enum class SessionOperationState : std::uint32_t
{
    Idle = 0,
    /** @brief A file is being read and has not delivered a row yet. */
    Parsing = 1U << 0,
    /** @brief A worker is opening a file. */
    Decompressing = 1U << 1,
    Exporting = 1U << 2,
    /** @brief A live source is running and available. */
    Ingesting = 1U << 3,
    Paused = 1U << 4,
    /** @brief A followed file is not there at the moment. */
    SourceWaiting = 1U << 5,
    /** @brief The program that wrote to the standard input is gone. */
    Disconnected = 1U << 6,
    /** @brief Something failed and the user has not seen the message yet. */
    Failed = 1U << 7,
    /** @brief A port is open and nothing has connected yet. */
    Listening = 1U << 8,
};

/** @brief What has to happen before a session is closed or replaced. */
enum class SessionCloseDecision : std::uint8_t
{
    /** @brief There is nothing to save. */
    Silent,
    /** @brief The session is saved without asking, because its files can be opened again. */
    Autosave,
    /** @brief The user has to choose between saving, discarding and keeping the tab open. */
    Prompt,
};

/**
 * @brief The rules in the highlight rules editor that were not applied yet.
 *
 * All tabs share one editor. When another tab is selected, its content is kept here, so that nothing is lost or applied
 * by accident.
 */
struct HighlightRulesEditorDraft
{
    /** @brief The rules as the user edited them. */
    std::vector<loglib::HighlightRule> localRules;
    /** @brief The rules when the editor last applied or loaded them. */
    std::vector<loglib::HighlightRule> baseline;
    /** @brief The selected rule, or -1. */
    int currentRow = -1;

    [[nodiscard]] bool isDirty() const
    {
        return localRules != baseline;
    }
};

/** @brief What the find bar contains. */
struct SessionFindQueryState
{
    QString query;
    bool wildcards = false;
    bool regex = false;
};

/** @brief Errors that the parse errors dock shows under one heading. */
struct SessionParseErrorBatch
{
    QString title;
    /**
     * @brief Path of the source the lines of the errors belong to, as LineSource reports it. Empty if there is no
     * single one. A jump to a line then searches every source.
     */
    QString source;
    std::vector<loglib::ParseError> errors;
};

/** @brief Wraps plain messages as errors without a line, for failures that do not belong to a parsed line. */
[[nodiscard]] inline std::vector<loglib::ParseError> MessagesAsParseErrors(const std::vector<std::string> &messages)
{
    std::vector<loglib::ParseError> errors;
    errors.reserve(messages.size());
    for (const std::string &message : messages)
    {
        errors.push_back(loglib::ParseError{.message = message});
    }
    return errors;
}

/** @brief The content of the parse errors dock for one session. */
struct SessionParseErrorLog
{
    /** @brief Number of errors kept for a session. Older ones are dropped and only counted. */
    static constexpr int MAX_ERRORS = 1000;

    std::vector<SessionParseErrorBatch> batches;

    /** @brief How many errors were left out because of the limit. */
    int droppedCount = 0;

    /** @brief Whether the dock already came to the front for the first error. It does so only once per source. */
    bool hasSeenFirstBatch = false;

    /** @brief Adds a batch and drops the oldest errors beyond the limit. */
    void Append(SessionParseErrorBatch batch);
};

/** @brief The bucket size that the user chose in the histogram. */
struct SessionHistogramState
{
    /** @brief False if the histogram picks the size on its own. */
    bool bucketSizePinned = false;

    /** @brief A HistogramBucketSize as a number, so that this header does not need the histogram. */
    std::optional<std::uint8_t> bucketSize;
};

/** @brief The anchor that is selected in the anchors dock. No locator and line 0 mean none. */
struct SessionAnchorsSelection
{
    std::string keyLocator;
    std::uint64_t keyLineId = 0;
};

/**
 * @brief The record that the detail dock shows.
 *
 * The key finds it again after rows were removed. A row of -1 means that there is none, and everPinned then tells
 * whether the record is gone or was never chosen.
 */
struct SessionRecordDetailPin
{
    /** @brief The row in the source model, for a record without a key. */
    int pinnedSourceRow = -1;
    bool everPinned = false;

    std::string keyLocator;
    std::uint64_t keyLineId = 0;
};

/** @brief What a tab shows about its session. LogSession puts it together on request. */
struct SessionPresentationSnapshot
{
    /** @brief The SessionOperationState bits. */
    std::uint32_t operations = 0;

    /** @brief The title of the tab, without a path. Empty for a new tab. */
    QString shortLabel;
    /** @brief The full path or address. */
    QString tooltip;
    /** @brief Like tooltip. The question before closing uses it to name the source. */
    QString sourceLabel;
    /** @brief The most important operation in words. */
    QString statusSummary;

    /** @brief The number of rows, including the filtered ones. */
    qsizetype rowCount = 0;
    qsizetype errorCount = 0;
};

/**
 * @brief Messages of a session whose tab was not selected.
 *
 * A dialog about a hidden tab would be confusing, so the window shows these when the user selects the tab.
 */
struct SessionPendingPresentation
{
    QString statusMessage;
    int statusTimeoutMs = 0;
    /** @brief The title of an error dialog. Empty if there is none. */
    QString failureTitle;
    QString failureMessage;
    /** @brief Whether to bring the parse errors dock to the front. */
    bool raiseParseErrors = false;

    [[nodiscard]] bool isEmpty() const noexcept
    {
        return statusMessage.isEmpty() && failureTitle.isEmpty() && failureMessage.isEmpty() && !raiseParseErrors;
    }
};
