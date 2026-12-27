/**
 * @brief The menus and dialogs of a window that sort, hide and edit columns.
 *
 * ColumnMenus fills the Sort menu, the column part of the View menu and the menu of the table header, and opens the
 * columns manager and the column editor. All of them act on the tab that is selected. The view of the tab shows and
 * hides its columns, and FilterController adds the filter entries.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <loglib/config/column.hpp>

#include <QObject>
#include <QPointer>
#include <QString>

#include <cstddef>

class ColumnsManagerDialog;
class ConfigurationDiagnosticsDialog;
class FilterController;
class LogSession;
class LogSessionView;
class QAction;
class QMenu;
class QPoint;
class QWidget;
class ThemeControl;

/** @brief Everything in a window that sorts, hides or edits a column. */
class ColumnMenus : public QObject
{
    Q_OBJECT

public:
    /** @brief Creates the menus for a window. The new object fills sortMenu, and enables and handles clearSort. */
    ColumnMenus(QMenu *sortMenu, QAction *clearSort, FilterController *filters, ThemeControl *theme, QWidget *window);

    /** @brief Acts on a tab until the next call. This closes dialogs that show the columns of another tab. */
    void Bind(LogSession *session, LogSessionView *view);

    /** @brief Fills a menu with an ascending and a descending entry for each visible column. */
    void FillSortMenu(QMenu *menu);

    /** @brief Adds an entry per column that shows or hides it. */
    void AppendColumnToggles(QMenu *menu);

    /** @brief Creates the menu for the header of a column. The caller deletes it. Returns null if there is no column.
     */
    [[nodiscard]] QMenu *CreateHeaderMenu(int column);

    /** @brief Opens the list of all columns. */
    void ShowManager();

    /** @brief Opens the table that shows how well the values fit the type of each column. */
    void ShowDiagnostics();

    /** @brief Lets the user edit a column, and returns when the editor is closed. */
    void EditColumn(int column);

signals:
    /** @brief Reports that the user has changed a column in the editor, for example its type. */
    void columnEdited();

private:
    void ShowHeaderMenu(const QPoint &position);

    void AppendSortEntries(QMenu *menu);

    /** @brief Adds an entry that sorts by a column. It is off if the values do not have the type of the column. */
    void AppendSortEntry(QMenu *menu, std::size_t column, Qt::SortOrder order, const QString &text);

    /** @brief Runs an action on a column when the user picks an entry, wherever the column is by then. */
    template <class Action> void OnTriggered(QAction *entry, const loglib::Column &column, const Action &action);

    QAction *mClearSort;
    FilterController *mFilters;
    ThemeControl *mTheme;
    QWidget *mWindow;

    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
    QPointer<ColumnsManagerDialog> mManager;
    QPointer<ConfigurationDiagnosticsDialog> mDiagnostics;
    ScopedConnections mConnections;
};
