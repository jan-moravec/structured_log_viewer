/**
 * @brief The find bar: one line above the table, which all tabs of a window share.
 *
 * FindBar puts FindRecordWidget and a close button into a line and keeps the search of every tab. SessionTabs places it
 * between the tabs and the table, and FindController opens and closes it and does the search.
 */
#pragma once

#include <QPointer>
#include <QWidget>

class QEvent;
class QToolButton;

namespace logapp
{

class FindRecordWidget;
class LogSession;

/** @brief The line with the search field. It starts hidden, and showing or hiding it opens and closes it. */
class FindBar : public QWidget
{
    Q_OBJECT

public:
    explicit FindBar(QWidget *parent = nullptr);

    [[nodiscard]] FindRecordWidget *Widget() const noexcept
    {
        return mWidget;
    }

    /** @brief Shows the bar and puts the cursor into the search field. */
    void RevealAndFocus();

    /**
     * @brief Shows the search of a session, and saves the one that is shown now in the session it belongs to.
     *
     * The matches of the new search are counted a moment later. Without a session, the bar becomes empty.
     */
    void Bind(LogSession *session);

    /** @brief The session that the search belongs to, or null. */
    [[nodiscard]] LogSession *BoundSession() const noexcept;

signals:
    /** @brief The user wants to close the bar, with its button or with Escape. */
    void closeRequested();

    /** @brief The bar was hidden. This does not happen when only the window is hidden. */
    void closed();

    /** @brief The bar was shown. This does not happen when only the window is shown. */
    void revealed();

protected:
    bool event(QEvent *event) override;

private:
    void RefreshCloseIcon();

    FindRecordWidget *mWidget;
    QToolButton *mCloseButton;
    QPointer<LogSession> mBoundSession;
};

} // namespace logapp
