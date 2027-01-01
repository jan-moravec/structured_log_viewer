/**
 * @brief The filter menus and filter dialogs of a window.
 *
 * FilterController lets the user add, change and remove the filters of the selected tab. It fills the Filters menu and
 * the filter parts of the other menus, opens the filter editors, and marks the filtered columns in the table header.
 * The filters themselves belong to the session, which also applies them.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <loglib/config/filter_expression.hpp>

#include <QObject>
#include <QPointer>
#include <QString>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

class QAction;
class QMenu;
class QWidget;

namespace logapp
{

class LogSession;
class ThemeControl;

/** @brief Everything in a window that adds, changes or removes a filter. */
class FilterController : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief Creates the menus and dialogs for a window.
     *
     * The controller adds a submenu for each filter to filtersMenu, and enables and handles clearAll.
     */
    FilterController(QMenu *filtersMenu, QAction *clearAll, const ThemeControl &theme, QWidget *window);

    /** @brief Puts the submenus of the filters before an entry of the menu, instead of at its end. */
    void ListFiltersBefore(QAction *entry);

    /** @brief Shows and changes the filters of a session until the next call. */
    void Bind(LogSession *session);

    /** @brief Opens an editor for a new filter. A column index selects the column to start with. */
    void AddFilter(std::optional<int> column = std::nullopt);

    /**
     * @brief Opens an editor for a filter of the session.
     *
     * A filter that does not fit its column, because the type of the column has changed, is removed. The editor then
     * starts empty. Before the first row the column can be missing or without a type, so nothing opens and nothing is
     * removed.
     */
    void EditFilter(const QString &id);

    /** @brief Opens the editor for the whole filter as text. */
    void OpenAdvancedEditor();

    /** @brief Hides everything outside a time range. The range replaces the one from the last call. */
    void ShowTimeRange(int column, qint64 fromMicros, qint64 toMicros);

    /** @brief Fills a menu with an entry per column that adds a filter for it. */
    void FillAddMenu(QMenu *menu);

    /** @brief Fills a menu with an entry per filter that removes it. */
    void FillRemoveMenu(QMenu *menu);

    /** @brief Adds the entries for one column: one to add a filter, and a submenu for each filter it has. */
    void AppendColumnEntries(QMenu *menu, int column);

    /** @brief Adds the entries that hide the rows before or after the time of a row. Adds nothing without a time. */
    void AppendTimeEntries(QMenu *menu, int sourceRow);

    /** @brief Adds the entries that show only the rows with the value of a cell, or hide them. */
    void AppendValueEntries(QMenu *menu, int sourceRow, int column);

signals:
    /** @brief Reports why something could not be done. */
    void statusMessage(const QString &message);

private:
    /** @brief A filter as the menus list it. */
    struct Entry
    {
        QString id;
        /** @brief Index of the filtered column, or nothing if the log has no such column. */
        std::optional<std::size_t> column;
        QString title;
    };

    /** @brief Returns the filters of the session, ordered by column and then by title. */
    [[nodiscard]] std::vector<Entry> SortedEntries() const;

    void ShowFilters();
    void RebuildFiltersMenu();
    void MarkFilteredColumns();

    /** @brief Returns why a condition cannot be edited, or an empty text if there are rows to choose values from. */
    [[nodiscard]] QString ReasonWithoutRows() const;

    /** @brief Adds the entries of the submenu that a filter has in every menu, and returns the one that edits it. */
    QAction *AppendFilterEntries(QMenu *menu, const QString &id);

    /** @brief Adds an entry that opens the editor for a column. It finds the column even if it moves before that. */
    void AppendAddEntry(QMenu *menu, const std::vector<std::string> &columnKeys, const QString &label);

    /** @brief Returns whether the log has rows, and otherwise tells the user to open one first. */
    [[nodiscard]] bool HasRowsToFilter();

    /**
     * @brief Opens the editor. The effect of an existing filter is given also without its condition, so that editing
     * never turns a filter that hides rows into one that shows only them.
     */
    void OpenEditor(
        const QString &id, const loglib::FilterCondition *condition, std::optional<int> column, bool hidesMatches
    );

    QMenu *mFiltersMenu = nullptr;
    QAction *mClearAll = nullptr;
    QAction *mAfterFilters = nullptr;
    /** @brief Stands for the conditions without an entry of their own. It is in the menu only while there are some. */
    QAction *mAdvancedEntry = nullptr;
    const ThemeControl *mTheme;
    QWidget *mWindow = nullptr;
    QPointer<LogSession> mSession;
    ScopedConnections mConnections;
};

} // namespace logapp
