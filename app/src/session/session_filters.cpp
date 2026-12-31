#include "session/session_filters.hpp"

#include "models/log_filter_model.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/query/filter_compile.hpp>

#include <QScopeGuard>
#include <QUuid>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>
#include <variant>

namespace
{

/** Whether a condition of the expression names a column that does not exist. */
// NOLINTNEXTLINE(misc-no-recursion): calls itself for the children of And, Or and Not
[[nodiscard]] bool HasUnresolvedLeaves(
    const loglib::FilterExpression &expression, const std::vector<loglib::Column> &columns
)
{
    return std::visit(
        // NOLINTBEGIN(misc-no-recursion): the visitor recurses back through HasUnresolvedLeaves
        // for And/Or/Not; the recursion is structural and bounded by the parse-tree depth.
        [&columns]<class N>(const N &node) -> bool {
            if constexpr (std::is_same_v<N, loglib::FilterExpression::Leaf>)
            {
                return !loglib::FindColumnByKeys(node.condition.columnKeys, columns).has_value();
            }
            else if constexpr (
                std::is_same_v<N, loglib::FilterExpression::And> || std::is_same_v<N, loglib::FilterExpression::Or>
            )
            {
                return std::ranges::any_of(node.children, [&columns](const loglib::FilterExpression &child) {
                    return HasUnresolvedLeaves(child, columns);
                });
            }
            else if constexpr (std::is_same_v<N, loglib::FilterExpression::Not>)
            {
                if (node.child == nullptr)
                {
                    return false;
                }
                return HasUnresolvedLeaves(*node.child, columns);
            }
            else
            {
                return false;
            }
        },
        // NOLINTEND(misc-no-recursion)
        expression.node
    );
}

/**
 * Whether the installed filter already finds every selected value in the dictionary, so that a grown dictionary cannot
 * improve it.
 */
[[nodiscard]] bool EnumFilterFullyResolved(const LogModel &model, const loglib::FilterCondition &condition)
{
    const auto *selection = std::get_if<loglib::EnumerationCondition>(&condition.test);
    if (selection == nullptr)
    {
        return true;
    }
    const auto &columns = model.Layout().Columns();
    const std::optional<std::size_t> column = loglib::FindColumnByKeys(condition.columnKeys, columns);
    if (!column.has_value())
    {
        // Without a column the filter does nothing.
        return true;
    }
    const loglib::EnumDictionary *dictionary = model.Table().ResolveEnumColumn(*column).dictionary;
    if (dictionary == nullptr)
    {
        return false;
    }
    // The name of a level selects all its spellings, and a new value may be one of them.
    if (columns[*column].type == loglib::ColumnType::Level)
    {
        return false;
    }
    return std::ranges::all_of(selection->values, [dictionary](const std::string &value) {
        return dictionary->Find(value) != loglib::INVALID_ENUM_VALUE_ID;
    });
}

/** Whether any condition of an expression passes a test. */
// NOLINTNEXTLINE(misc-no-recursion): bounded by the depth of the expression.
template <class Test> [[nodiscard]] bool AnyCondition(const loglib::FilterExpression &expression, const Test &test)
{
    return std::visit(
        // NOLINTBEGIN(misc-no-recursion): bounded by the depth of the expression.
        [&test]<class N>(const N &node) -> bool {
            if constexpr (std::is_same_v<N, loglib::FilterExpression::Leaf>)
            {
                return test(node.condition);
            }
            else if constexpr (std::is_same_v<N, loglib::FilterExpression::Not>)
            {
                return node.child != nullptr && AnyCondition(*node.child, test);
            }
            else
            {
                return std::ranges::any_of(node.children, [&test](const loglib::FilterExpression &child) {
                    return AnyCondition(child, test);
                });
            }
        },
        // NOLINTEND(misc-no-recursion)
        expression.node
    );
}

/** Returns the parts that an expression combines with And. An expression of another kind is its only part. */
[[nodiscard]] std::vector<loglib::FilterExpression> TopLevelParts(loglib::FilterExpression expression)
{
    if (auto *root = std::get_if<loglib::FilterExpression::And>(&expression.node); root != nullptr)
    {
        return std::move(root->children);
    }
    std::vector<loglib::FilterExpression> parts;
    parts.push_back(std::move(expression));
    return parts;
}

/**
 * The parts of an expression that the Filters menu cannot list, which are the top-level parts that are neither a
 * condition nor a negated one. An edit of a listed filter has to keep them.
 */
[[nodiscard]] std::vector<loglib::FilterExpression> AdvancedParts(const loglib::FilterExpression &expression)
{
    std::vector<loglib::FilterExpression> parts = TopLevelParts(expression);
    std::erase_if(parts, [](const loglib::FilterExpression &part) {
        return logapp::ExpressionToFilter(part).has_value();
    });
    return parts;
}

/**
 * Wraps a part that looks like a filter but does not fit its column, so that AdvancedParts keeps it instead of taking
 * it for a filter of the menu.
 */
[[nodiscard]] loglib::FilterExpression AsAdvancedPart(loglib::FilterExpression part)
{
    std::vector<loglib::FilterExpression> wrapped;
    wrapped.push_back(std::move(part));
    return loglib::MakeAnd(std::move(wrapped));
}

/** A key that no filter of the menu has yet. */
[[nodiscard]] std::string NewFilterId()
{
    return QUuid::createUuid().toString().toStdString();
}

} // namespace

SessionFilters::SessionFilters(LogModel &model, LogFilterModel &shownRows, loglib::SessionView &view, QObject *parent)
    : QObject(parent), mModel(model), mShownRows(shownRows), mView(view)
{
    // A compiled filter holds column positions, so it has to follow new and moved columns.
    connect(&mModel, &QAbstractItemModel::columnsInserted, this, [this] {
        if (mMissesColumns)
        {
            Recompile();
        }
    });
    connect(&mModel, &QAbstractItemModel::columnsMoved, this, &SessionFilters::Recompile);
    connect(&mModel, &LogModel::enumColumnsChanged, this, &SessionFilters::OnEnumColumnsChanged);
}

void SessionFilters::Append(const std::string &id, SessionFilter filter, bool enabled)
{
    mOrder.push_back(id);
    if (!enabled)
    {
        mDisabled.insert(id);
    }
    mFilters.insert_or_assign(id, std::move(filter));
}

void SessionFilters::Erase(const std::string &id)
{
    mFilters.erase(id);
    std::erase(mOrder, id);
    mDisabled.erase(id);
}

void SessionFilters::EraseAll()
{
    mFilters.clear();
    mOrder.clear();
    mDisabled.clear();
}

void SessionFilters::Set(const std::string &id, SessionFilter filter)
{
    Erase(id);
    Append(id, std::move(filter), true);
    Install(AdvancedParts(mView.expression), true);
}

void SessionFilters::Remove(const std::string &id)
{
    Erase(id);
    Install(AdvancedParts(mView.expression), true);
}

void SessionFilters::SetEnabled(const std::string &id, bool enabled)
{
    if (!mFilters.contains(id) || enabled == IsEnabled(id))
    {
        return;
    }
    if (enabled)
    {
        mDisabled.erase(id);
    }
    else
    {
        mDisabled.insert(id);
    }
    Install(AdvancedParts(mView.expression), true);
}

bool SessionFilters::HasAdvancedConditions() const
{
    return !AdvancedParts(mView.expression).empty();
}

void SessionFilters::RemoveAdvancedConditions()
{
    Install({}, true);
}

void SessionFilters::Clear()
{
    EraseAll();
    Install({}, true);
}

void SessionFilters::Reset()
{
    EraseAll();
    Install({}, false);
}

void SessionFilters::SetExpression(loglib::FilterExpression expression)
{
    // The editor did not show the ones that are switched off, so the user did not remove them.
    std::erase_if(mFilters, [this](const auto &filter) { return IsEnabled(filter.first); });
    std::erase_if(mOrder, [this](const std::string &id) { return IsEnabled(id); });

    const auto &columns = mModel.Layout().Columns();
    std::vector<loglib::FilterExpression> advanced;
    for (loglib::FilterExpression &part : TopLevelParts(std::move(expression)))
    {
        std::optional<SessionFilter> filter = logapp::ExpressionToFilter(part);
        if (!filter.has_value())
        {
            advanced.push_back(std::move(part));
            continue;
        }
        // The query language accepts conditions that the filter editor cannot show, such as a text test on an
        // enumeration column.
        if (ValidateFilterAgainstColumns(filter->condition, mModel.Table()).has_value())
        {
            advanced.push_back(AsAdvancedPart(std::move(part)));
            continue;
        }
        // The query names one key of the column. Take all of them, so that the filter still finds the column after one
        // of its keys is removed.
        if (const auto column = loglib::FindColumnByKeys(filter->condition.columnKeys, columns); column.has_value())
        {
            filter->condition.columnKeys = columns[*column].keys;
        }
        Append(NewFilterId(), std::move(*filter), true);
    }
    Install(std::move(advanced), true);
}

std::vector<FilterValidationFailure> SessionFilters::Restore()
{
    EraseAll();

    std::vector<FilterValidationFailure> dropped;
    std::vector<loglib::FilterExpression> advanced;
    const auto restore = [&](SessionFilter filter, bool enabled) {
        if (auto failure = ValidateFilterAgainstColumns(filter.condition, mModel.Table()); failure.has_value())
        {
            dropped.push_back(std::move(*failure));
            return;
        }
        Append(NewFilterId(), std::move(filter), enabled);
    };
    for (loglib::FilterExpression &part : TopLevelParts(mView.expression))
    {
        std::optional<SessionFilter> filter = logapp::ExpressionToFilter(part);
        if (!filter.has_value())
        {
            advanced.push_back(std::move(part));
        }
        // Dropping a condition that hides rows would show them again, so it stays for the advanced editor.
        else if (filter->hidesMatches && ValidateFilterAgainstColumns(filter->condition, mModel.Table()).has_value())
        {
            advanced.push_back(AsAdvancedPart(std::move(part)));
        }
        else
        {
            restore(std::move(*filter), true);
        }
    }
    // Install writes this list again, so go through a copy.
    for (const loglib::FilterExpression &part : std::vector(mView.disabledFilters))
    {
        if (std::optional<SessionFilter> filter = logapp::ExpressionToFilter(part); filter.has_value())
        {
            restore(std::move(*filter), false);
        }
    }
    Install(std::move(advanced), false);
    return dropped;
}

void SessionFilters::Install(std::vector<loglib::FilterExpression> advanced, bool byUser)
{
    loglib::FilterExpression::And root;
    root.children.reserve(mOrder.size() + advanced.size());
    mView.disabledFilters.clear();
    for (const std::string &id : mOrder)
    {
        if (!IsEnabled(id))
        {
            mView.disabledFilters.push_back(logapp::FilterToExpression(mFilters.at(id)));
            continue;
        }
        root.children.push_back(logapp::FilterToExpression(mFilters.at(id)));
    }
    std::ranges::move(advanced, std::back_inserter(root.children));
    mView.expression.node = std::move(root);
    Recompile();
    emit changed(byUser);
}

void SessionFilters::Recompile()
{
    loglib::CompiledFilterExpression compiled = loglib::CompileFilter(mView.expression, mModel.Table());
    mMissesColumns = HasUnresolvedLeaves(mView.expression, mModel.Layout().Columns());
    mShownRows.SetFilterExpression(std::move(compiled));
}

void SessionFilters::OnEnumColumnsChanged(EnumColumnsChangeReason reason, int columnIndex)
{
    // What has to be done depends on the reason:
    //   - Demoted: the cached pointer to the dictionary may dangle, or a Level column became an Enumeration. Drop the
    //     cached ranks and compile the filter again. Without a dictionary it compares text.
    //   - Promoted: the column got a dictionary. A filter compiled before that compares text, and compiling it again
    //     makes it fast. An Enumeration column that became Level needs it too, because the selected values now stand
    //     for levels.
    //   - Grew: the filter still works. Compiling it again only helps if one of its values was not in the dictionary.
    if (mFollowingDictionary)
    {
        return;
    }
    mFollowingDictionary = true;
    const auto guard = qScopeGuard([this] { mFollowingDictionary = false; });

    const auto &columns = mModel.Layout().Columns();
    // A negative index means that any column may have changed.
    const auto isAffected = [columnIndex, &columns](const loglib::FilterCondition &condition) {
        if (!std::holds_alternative<loglib::EnumerationCondition>(condition.test))
        {
            return false;
        }
        if (columnIndex < 0)
        {
            return true;
        }
        const std::optional<std::size_t> resolved = loglib::FindColumnByKeys(condition.columnKeys, columns);
        return resolved.has_value() && std::cmp_equal(*resolved, columnIndex);
    };

    if (reason == EnumColumnsChangeReason::Demoted)
    {
        mShownRows.InvalidateOrdering();
    }

    // Also the conditions inside an Or or a Not, which are not listed filters.
    const bool rebuild = AnyCondition(mView.expression, [&](const loglib::FilterCondition &condition) {
        return isAffected(condition) &&
               (reason != EnumColumnsChangeReason::Grew || !EnumFilterFullyResolved(mModel, condition));
    });
    // The installed filter can also test the column by something else than selected values.
    if (rebuild || (reason != EnumColumnsChangeReason::Grew && mShownRows.FiltersByColumn(columnIndex)))
    {
        Recompile();
    }
    else if (reason != EnumColumnsChangeReason::Grew)
    {
        mShownRows.ResortIfSortedBy(columnIndex);
    }
}
