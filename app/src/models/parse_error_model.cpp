#include "models/parse_error_model.hpp"

#include <QApplication>
#include <QFont>
#include <QIcon>
#include <QStringList>
#include <QStyle>

#include <cstddef>
#include <utility>

namespace logapp
{

ParseErrorModel::ParseErrorModel(QObject *parent)
    : QAbstractListModel(parent)
{
}

int ParseErrorModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
    {
        return 0;
    }
    return static_cast<int>(mRows.size()) + (mDroppedCount > 0 ? 1 : 0);
}

QVariant ParseErrorModel::data(const QModelIndex &index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid))
    {
        return {};
    }
    // The last row is not stored. It counts what was dropped.
    if (static_cast<std::size_t>(index.row()) == mRows.size())
    {
        if (role == Qt::DisplayRole)
        {
            return tr("(\u2026 %Ln earlier errors dropped)", nullptr, mDroppedCount);
        }
        if (role == Qt::FontRole)
        {
            QFont font;
            font.setItalic(true);
            return font;
        }
        return {};
    }

    const Row &row = mRows[static_cast<std::size_t>(index.row())];
    switch (role)
    {
    case Qt::DisplayRole:
        return row.text;
    case Qt::ToolTipRole:
        return row.isError ? QVariant(row.text) : QVariant();
    case Qt::DecorationRole:
        return row.isError ? QVariant(QApplication::style()->standardIcon(QStyle::SP_MessageBoxWarning)) : QVariant();
    case Qt::FontRole:
        if (!row.isError)
        {
            QFont font;
            font.setBold(true);
            return font;
        }
        return {};
    case FirstLineRole:
        return row.firstLine;
    case LastLineRole:
        return row.lastLine;
    case SourceRole:
        return row.source;
    default:
        return {};
    }
}

Qt::ItemFlags ParseErrorModel::flags(const QModelIndex &index) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid))
    {
        return Qt::NoItemFlags;
    }
    const auto row = static_cast<std::size_t>(index.row());
    return row < mRows.size() && mRows[row].isError ? Qt::ItemIsSelectable | Qt::ItemIsEnabled : Qt::ItemIsEnabled;
}

void ParseErrorModel::Append(const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source)
{
    if (errors.empty())
    {
        return;
    }
    emit aboutToAppend();

    // A batch over the limit brings only its newest errors, so that the older ones are never added.
    constexpr auto LIMIT = static_cast<std::size_t>(MAX_ERRORS);
    const std::size_t skipped = errors.size() > LIMIT ? errors.size() - LIMIT : 0;
    const int added = static_cast<int>(errors.size() - skipped);

    // One row more than errors, for the heading.
    const int first = static_cast<int>(mRows.size());
    beginInsertRows({}, first, first + added);
    mRows.push_back({.text = title});
    for (std::size_t i = skipped; i < errors.size(); ++i)
    {
        mRows.push_back({
            .text = QString::fromStdString(loglib::FormatParseError(errors[i])),
            .source = source,
            .firstLine = errors[i].firstLine,
            .lastLine = errors[i].lastLine,
            .isError = true,
        });
    }
    mErrorCount += added;
    endInsertRows();

    CountDropped(static_cast<int>(skipped) + DropOldest());

    emit appended();
    emit countsChanged(mErrorCount, mDroppedCount);
    if (!std::exchange(mHasSeenFirstBatch, true))
    {
        emit firstBatchArrived();
    }
}

int ParseErrorModel::DropOldest()
{
    const int excess = mErrorCount - MAX_ERRORS;
    if (excess <= 0)
    {
        return 0;
    }
    // Find the row after the last error that goes, and the heading that this error is under.
    int end = 0;
    int heading = 0;
    for (int remaining = excess; remaining > 0; ++end)
    {
        if (mRows[static_cast<std::size_t>(end)].isError)
        {
            --remaining;
        }
        else
        {
            heading = end;
        }
    }
    // A batch that keeps some of its errors also keeps its heading.
    if (mRows[static_cast<std::size_t>(end)].isError)
    {
        RemoveRange(heading + 1, end - 1);
        end = heading;
    }
    RemoveRange(0, end - 1);
    mErrorCount -= excess;
    return excess;
}

void ParseErrorModel::RemoveRange(int first, int last)
{
    if (first > last)
    {
        return;
    }
    beginRemoveRows({}, first, last);
    mRows.erase(mRows.begin() + first, mRows.begin() + last + 1);
    endRemoveRows();
}

void ParseErrorModel::CountDropped(int count)
{
    if (count == 0)
    {
        return;
    }
    const int row = static_cast<int>(mRows.size());
    if (mDroppedCount == 0)
    {
        beginInsertRows({}, row, row);
        mDroppedCount = count;
        endInsertRows();
    }
    else
    {
        mDroppedCount += count;
        emit dataChanged(index(row), index(row));
    }
}

void ParseErrorModel::Clear()
{
    if (mRows.empty() && mDroppedCount == 0)
    {
        return;
    }
    beginResetModel();
    mRows.clear();
    mErrorCount = 0;
    mDroppedCount = 0;
    endResetModel();
    emit countsChanged(0, 0);
}

void ParseErrorModel::Reset()
{
    mHasSeenFirstBatch = false;
    Clear();
}

QString ParseErrorModel::TextOf(const QModelIndexList &rows) const
{
    std::vector<bool> chosen(mRows.size());
    for (const QModelIndex &row : rows)
    {
        if (row.isValid() && static_cast<std::size_t>(row.row()) < mRows.size())
        {
            chosen[static_cast<std::size_t>(row.row())] = true;
        }
    }

    QStringList lines;
    const QString *heading = nullptr;
    for (std::size_t i = 0; i < mRows.size(); ++i)
    {
        if (!mRows[i].isError)
        {
            heading = &mRows[i].text;
        }
        else if (chosen[i])
        {
            if (heading != nullptr)
            {
                lines.append(*std::exchange(heading, nullptr));
            }
            lines.append(mRows[i].text);
        }
    }
    // The count of the dropped errors goes with the excerpt.
    if (!lines.isEmpty() && mDroppedCount > 0)
    {
        lines.append(index(static_cast<int>(mRows.size())).data().toString());
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace logapp
