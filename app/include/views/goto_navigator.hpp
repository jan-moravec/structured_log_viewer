/**
 * @brief Goes to a place in the log of a tab: a line, a time, an anchor or the lines of a parse error.
 *
 * Every tab has one. It asks for the input with the dialogs of goto_dialogs, remembers the last input of each and
 * selects the row in the table of the tab. A place that cannot be shown is explained with a message, which the window
 * shows in its status bar.
 */
#pragma once

#include <QObject>
#include <QString>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class QWidget;

namespace logapp
{

class LogSession;
class LogTableView;

/** @brief Moves the selection of one table to where the user wants to go. */
class GotoNavigator : public QObject
{
    Q_OBJECT

public:
    /** @brief A time that the user typed. */
    struct GotoTimestampParse
    {
        /** @brief Microseconds since the epoch. */
        std::int64_t micros = 0;

        /** @brief Set when the text names no time zone, so it is a time of the display zone. */
        bool isNaive = false;
    };

    /** @brief The session and the table must outlive the navigator. The dialogs open over the parent. */
    GotoNavigator(LogSession &session, LogTableView &table, QWidget *parent);

    /** @brief Selects a row of the log and centers it. Says so if the table does not show it. */
    void SelectSourceRow(int sourceRow);

    /** @brief Asks for a line number and goes there. Line 1 is the earliest row that is still there. */
    void PromptGotoLine();

    /** @brief Asks for a time and goes to the first row at or after it. */
    void PromptGotoTimestamp();

    /** @brief Goes to a line, as typed in the dialog. */
    void ExecuteGotoLine(const QString &input);

    /**
     * @brief Goes to a time, as typed in the dialog.
     *
     * @param input A time or a shortcut such as -1h.
     * @param now The time that a shortcut counts from.
     */
    void ExecuteGotoTimestamp(const QString &input, std::chrono::system_clock::time_point now);

    /**
     * @brief Reads a time or a shortcut such as -1h, or nothing if the text is neither.
     *
     * @param input The text of the user.
     * @param columnParseFormats The formats of the time column, which are tried before ISO 8601.
     * @param now The time that a shortcut counts from.
     */
    [[nodiscard]] static std::optional<GotoTimestampParse> ParseGotoTimestampInput(
        const QString &input,
        const std::vector<std::string> &columnParseFormats,
        std::chrono::system_clock::time_point now
    );

    /** @brief The last time that was typed, which the dialog begins with. */
    [[nodiscard]] QString LastGotoTimestampInput() const noexcept
    {
        return mLastGotoTimestampInput;
    }

    /** @brief Forgets the last inputs of both dialogs. */
    void ClearGotoStickyInputs() noexcept
    {
        mLastGotoLineInput.clear();
        mLastGotoTimestampInput.clear();
    }

    /**
     * @brief Selects the first row at or after the first line of a parse error.
     *
     * A line that did not parse has no row, so this selects the row after it. Line numbers restart in every file, so
     * only rows of the named source count.
     *
     * @param source Path of the source of the lines. Empty searches every source of the session.
     * @param firstLine First line of the error, counted from 1.
     * @param lastLine Last line of the error, counted from 1.
     */
    void GotoParseErrorLines(const QString &source, quint64 firstLine, quint64 lastLine);

    /** @brief Selects the next or the previous anchored row that the table shows. */
    void JumpToAnchor(bool forward);

signals:
    /** @brief A message for the status bar. An empty one removes the last one. */
    void statusMessageRequested(const QString &message);

private:
    /** @brief Whether the table shows a row of the log. */
    [[nodiscard]] bool IsShown(int sourceRow) const;

    /** @brief The shown positions of the anchored rows, from top to bottom and each once. */
    [[nodiscard]] std::vector<int> AnchoredProxyRows() const;

    /** @brief Selects a row of the table alone and centers it. */
    void SelectProxyRow(int proxyRow);

    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    LogSession &mSession;
    LogTableView &mTable;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
    QWidget *mDialogParent;
    QString mLastGotoLineInput;
    QString mLastGotoTimestampInput;
};

} // namespace logapp
