/**
 * @brief The menus and dialogs of a window that sort, hide and edit columns.
 *
 * ColumnMenus fills the Sort menu and the menu of the table header, and opens the columns manager and the column
 * editor. All of them act on the tab that is selected. The view of the tab shows and hides its columns, and
 * FilterController adds the filter entries.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <loglib/config/column.hpp>

#include <QObject>
#include <QPointer>
#include <QString>

#include <cstddef>

class QAction;
class QMenu;
class QPoint;
class QWidget;

namespace logapp
{

class ColumnsManagerDialog;
class ConfigurationDiagnosticsDialog;
class FilterController;
class LogSession;
class LogSessionView;
class ThemeControl;

/** @brief Everything in a window that sorts, hides or edits a column. */
class ColumnMenus : public QObject
{
    Q_OBJECT

public:
    /** @brief Creates the menus for a window. The new object fills sortMenu, and enables and handles clearSort. */
    ColumnMenus(
        QMenu *sortMenu, QAction *clearSort, FilterController *filters, const ThemeControl &theme, QWidget *window
    );

    /** @brief Acts on a tab until the next call. This closes dialogs that show the columns of another tab. */
    void Bind(LogSession *session, LogSessionView *view);

    /** @brief Fills a menu with a submenu for each direction. Both list the visible columns. */
    void FillSortMenu(QMenu *menu);

    /** @brief Creates the menu for the header of a column. The caller deletes it. Returns null if there is no column.
     */
    [[nodiscard]] QMenu *CreateHeaderMenu(int column);

    /** @brief Opens the list of all columns. */
    void ShowManager();

    /** @brief Opens the table that shows how well the values fit the type of each column. */
    void ShowDiagnostics();

    /**
     * @brief Lets the user edit a column, and returns when the editor is closed.
     *
     * While rows are read or exported the columns must not change, so the user only gets a message then.
     */
    void EditColumn(int column);

signals:
    /** @brief Reports that the user has changed a column in the editor, for example its type. */
    void columnEdited();

private:
    /** @brief Returns why the columns must not change now, or an empty text if they may. */
    [[nodiscard]] QString ReasonNotToEdit() const;

    void ShowHeaderMenu(const QPoint &position);

    void AppendSortMenus(QMenu *menu);
    void AppendSortMenu(QMenu *menu, Qt::SortOrder order, const QString &name, const QString &text);

    /** @brief Adds an entry that sorts by a column. It is off if the values do not have the type chosen for it. */
    void AppendSortEntry(QMenu *menu, std::size_t column, Qt::SortOrder order, const QString &text);

    /** @brief Runs an action on a column when the user picks an entry, wherever the column is by then. */
    template <class Action> void OnTriggered(QAction *entry, const loglib::Column &column, const Action &action);

    QAction *mClearSort;
    FilterController *mFilters;
    const ThemeControl *mTheme;
    QWidget *mWindow;

    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
    QPointer<ColumnsManagerDialog> mManager;
    QPointer<ConfigurationDiagnosticsDialog> mDiagnostics;
    ScopedConnections mConnections;
};

} // namespace logapp
