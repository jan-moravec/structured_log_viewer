/**
 * @brief The filters of one tab, and the expression that they and the advanced editor make together.
 *
 * SessionFilters keeps the filters that the Filters menu lists and the parts of the expression that only the advanced
 * editor can show. It writes both into the view of its session, compiles them for the columns of the log and gives the
 * result to the proxy that shows the rows. It compiles them again when the columns or their dictionaries change.
 *
 * LogSession owns one. FilterController changes it for the user.
 */
#pragma once

#include "models/log_model.hpp"
#include "session/filter_validation.hpp"
#include "session/session_filter.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/session_view.hpp>

#include <QObject>

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace logapp
{

class LogFilterModel;

/** @brief The filters of one session. */
class SessionFilters : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief Filters the rows of a proxy for the columns of a model.
     *
     * @param model The log whose columns the filters name.
     * @param shownRows The proxy that hides the rows.
     * @param view The view that keeps the expression and the filters that are switched off. It must outlive this.
     */
    SessionFilters(LogModel &model, LogFilterModel &shownRows, loglib::SessionView &view, QObject *parent);

    /** @brief The filters of the Filters menu by their id. Order has their order. */
    [[nodiscard]] const std::unordered_map<std::string, SessionFilter> &ById() const noexcept
    {
        return mFilters;
    }

    [[nodiscard]] const std::vector<std::string> &Order() const noexcept
    {
        return mOrder;
    }

    /**
     * @brief Adds a filter to the Filters menu, or replaces the one with the same id. A replaced filter moves to the
     * end. The filter is switched on.
     *
     * Like the other functions that change the filters, it compiles and applies them and emits changed.
     */
    void Set(const std::string &id, SessionFilter filter);

    /** @brief Removes one filter of the Filters menu. An unknown id removes nothing. */
    void Remove(const std::string &id);

    /**
     * @brief Switches one filter of the Filters menu on or off.
     *
     * A filter that is off stays in the menu and is saved, but it hides nothing and the advanced editor does not show
     * it.
     */
    void SetEnabled(const std::string &id, bool enabled);

    [[nodiscard]] bool IsEnabled(const std::string &id) const
    {
        return !mDisabled.contains(id);
    }

    /**
     * @brief Whether the expression has parts that the Filters menu cannot list, such as an Or. Only the advanced
     * editor shows them.
     */
    [[nodiscard]] bool HasAdvancedConditions() const;

    /** @brief Whether there is any filter, listed or not. */
    [[nodiscard]] bool HasAny() const
    {
        return !mFilters.empty() || HasAdvancedConditions();
    }

    /** @brief Removes the parts that the menu cannot list. The filters of the menu stay. */
    void RemoveAdvancedConditions();

    /** @brief Removes every filter, also the ones that only the advanced editor can show. */
    void Clear();

    /** @brief Like Clear, but does not count as a change by the user. */
    void Reset();

    /**
     * @brief Replaces every filter with an expression from the advanced editor.
     *
     * The conditions that the filter editor can show go to the Filters menu, negated ones as filters that hide their
     * matches. The rest of the expression is kept as it is. Filters that are switched off stay, because the editor did
     * not show them.
     */
    void SetExpression(loglib::FilterExpression expression);

    /**
     * @brief Applies the filters of the view, once the columns of the same configuration are in place.
     *
     * It does not count as a change by the user. Returns the filters that were dropped because they do not fit the
     * columns.
     */
    [[nodiscard]] std::vector<FilterValidationFailure> Restore();

    /**
     * @brief Compiles the expression of the view again and gives it to the proxy, for rows that were replaced.
     *
     * A compiled filter holds column positions and values of the dictionaries.
     */
    void Recompile();

signals:
    /** @brief The filters changed and are applied. byUser is false after Reset and Restore. */
    void changed(bool byUser);

private:
    /** @brief Adds a filter at the end of the menu, without applying it. */
    void Append(const std::string &id, SessionFilter filter, bool enabled);

    /** @brief Removes a filter from the menu, without applying that. */
    void Erase(const std::string &id);

    /** @brief Forgets every filter of the menu, without applying that. */
    void EraseAll();

    /** @brief Writes the listed filters and the other parts into the view, then compiles and announces them. */
    void Install(std::vector<loglib::FilterExpression> advanced, bool byUser);

    void OnEnumColumnsChanged(EnumColumnsChangeReason reason, int columnIndex);

    LogModel &mModel;
    LogFilterModel &mShownRows;
    loglib::SessionView &mView;

    // The filters of the Filters menu by id, and the order in which it lists them.
    std::unordered_map<std::string, SessionFilter> mFilters;
    std::vector<std::string> mOrder;
    // The ones that are switched off.
    std::unordered_set<std::string> mDisabled;

    // Set while the filter follows a dictionary, so that a nested signal does not see a half-updated filter.
    bool mFollowingDictionary = false;
    // The filter was compiled while one of its columns did not exist, so it has to be compiled again for new columns.
    bool mMissesColumns = false;
};

} // namespace logapp
