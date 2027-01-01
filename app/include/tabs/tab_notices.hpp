/**
 * @brief The messages that wait for tabs which are not selected.
 *
 * A message about one log should not appear while the user looks at another one. MainWindow hands such a message to
 * TabNotices, and takes it back when the user selects the tab. SessionTabs owns the notices, because it marks a tab
 * whose failure nobody has seen yet.
 */
#pragma once

#include "session/log_session_presentation.hpp"

#include <QObject>
#include <QString>

#include <map>

namespace logapp
{

/** @brief What one tab has to tell the user when it is selected. */
struct TabNotice
{
    /** @brief The last message for the status bar, or empty. */
    QString statusMessage;
    /** @brief How long the status bar shows it, in milliseconds. */
    int statusTimeoutMs = 0;
    /** @brief The title of the last message about a failure, or empty. */
    QString failureTitle;
    /** @brief The text of that message. */
    QString failureMessage;
    /** @brief Whether the panel with the parse errors of the tab should be offered. */
    bool offerParseErrors = false;

    /** @brief Whether something failed that the user has not seen yet. */
    [[nodiscard]] bool HasFailure() const noexcept
    {
        return !failureTitle.isEmpty();
    }

    [[nodiscard]] bool IsEmpty() const noexcept
    {
        return statusMessage.isEmpty() && failureTitle.isEmpty() && failureMessage.isEmpty() && !offerParseErrors;
    }
};

/** @brief Keeps a TabNotice for each tab that has one. */
class TabNotices : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

    /** @brief Keeps a message for the status bar. It replaces the one that waits. */
    void AddStatus(SessionInstanceId tab, const QString &message, int timeoutMs);

    /** @brief Keeps a message about a failure. It replaces the one that waits. */
    void AddFailure(SessionInstanceId tab, const QString &title, const QString &message);

    /** @brief Records that the parse errors of a tab are to be offered. */
    void OfferParseErrors(SessionInstanceId tab);

    /** @brief What waits for a tab, which stays. Empty if nothing does. */
    [[nodiscard]] TabNotice Of(SessionInstanceId tab) const;

    /** @brief Gives what waits for a tab and forgets it. */
    [[nodiscard]] TabNotice Take(SessionInstanceId tab);

signals:
    /** @brief Something was added for a tab, or taken. */
    void changed(SessionInstanceId tab);

private:
    std::map<SessionInstanceId, TabNotice> mNotices;
};

} // namespace logapp
