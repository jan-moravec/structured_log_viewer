#include "session/find_matches.hpp"

#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"

#include <QAbstractItemModel>
#include <QList>
#include <QModelIndex>

#include <utility>

namespace logapp
{

FindMatches::FindMatches(const LogFilterModel &shownRows, QObject *parent)
    : QObject(parent)
{
    connect(&shownRows, &QAbstractItemModel::rowsInserted, this, &FindMatches::Invalidate);
    connect(&shownRows, &QAbstractItemModel::rowsRemoved, this, &FindMatches::Invalidate);
    connect(&shownRows, &QAbstractItemModel::layoutChanged, this, &FindMatches::Invalidate);
    connect(&shownRows, &QAbstractItemModel::modelReset, this, &FindMatches::Invalidate);
    connect(&shownRows, &QAbstractItemModel::columnsInserted, this, &FindMatches::Invalidate);
    connect(&shownRows, &QAbstractItemModel::columnsRemoved, this, &FindMatches::Invalidate);
    connect(&shownRows, &QAbstractItemModel::columnsMoved, this, &FindMatches::Invalidate);
    connect(
        &shownRows,
        &QAbstractItemModel::dataChanged,
        this,
        [this](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
            if (!LogModel::IsStyleOnlyRoleChange(roles))
            {
                Invalidate();
            }
        }
    );
}

void FindMatches::SetLastQuery(FindQuery query) noexcept
{
    mQuery = std::move(query);
}

const FindMatches::Result &FindMatches::Keep(Result result) noexcept
{
    return mResult.emplace(std::move(result));
}

void FindMatches::Invalidate()
{
    mResult.reset();
    emit outdated();
}

} // namespace logapp
