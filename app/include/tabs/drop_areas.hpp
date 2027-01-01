/**
 * @brief The areas to drop files on, shown over a window while files are dragged over it.
 *
 * A drop can open a log in a new tab or add it to the log of the selected one, and the place of the drop says which.
 * MainWindow shows DropAreas when a drag enters it, and DropAreas tells what was dropped and where. It offers only the
 * choices that make sense for the files and the tab. SessionOpener does the opening.
 */
#pragma once

#include "tabs/session_opener.hpp"

#include <QString>
#include <QStringList>
#include <QWidget>

#include <vector>

class QBoxLayout;
class QFrame;
class QLabel;

namespace logapp
{

class LogSession;

/** @brief Covers a window with one or two areas to drop files on. */
class DropAreas : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief Creates the areas, hidden.
     *
     * @param window The window to cover, which owns this widget.
     */
    explicit DropAreas(QWidget *window);

    /**
     * @brief Shows the choices for these files and this tab.
     *
     * @param place Where to be, in the coordinates of the window.
     */
    void Offer(const QStringList &files, const LogSession &session, const QRect &place);

    /** @brief Hides the areas after a drag that left no other trace, and on every other end of a drag. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    /** @brief Files were dropped on an area. */
    void dropped(const QStringList &files, SessionOpener::Mode mode);

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    /** @brief One choice. */
    struct Area
    {
        QFrame *frame = nullptr;
        QLabel *title = nullptr;
        QLabel *note = nullptr;
        SessionOpener::Mode mode = SessionOpener::Mode::NewTab;
    };

    /** @brief The shown area that a point belongs to. Every point belongs to the nearest one. */
    [[nodiscard]] const Area *AreaAt(const QPoint &point) const;

    /** @brief Marks one area as the target of the drop, or none. */
    void Highlight(const Area *target);

    Area mOpen;
    Area mAdd;
    QBoxLayout *mLayout = nullptr;
};

} // namespace logapp
