#include "support/column_labels.hpp"

#include <QCoreApplication>
#include <QLatin1Char>
#include <QStringList>

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace logapp
{

namespace
{

QString Label(const loglib::Column &column, bool headerIsUnique)
{
    QString header = QString::fromStdString(column.header);
    if (headerIsUnique)
    {
        return header;
    }
    QStringList keys;
    keys.reserve(static_cast<qsizetype>(column.keys.size()));
    for (const std::string &key : column.keys)
    {
        keys.append(QString::fromStdString(key));
    }
    // A key can contain a comma, so the keys are not separated by one.
    return QStringLiteral("%1 [%2]").arg(std::move(header), keys.join(QLatin1Char('|')));
}

} // namespace

std::vector<QString> ColumnLabels(const std::vector<loglib::Column> &columns)
{
    std::unordered_map<std::string_view, int> uses;
    for (const loglib::Column &column : columns)
    {
        ++uses[column.header];
    }
    std::vector<QString> labels;
    labels.reserve(columns.size());
    for (const loglib::Column &column : columns)
    {
        labels.push_back(Label(column, uses.at(column.header) == 1));
    }
    return labels;
}

QString ColumnLabel(const std::vector<loglib::Column> &columns, std::size_t index)
{
    if (index >= columns.size())
    {
        return {};
    }
    const loglib::Column &column = columns[index];
    return Label(column, std::ranges::count(columns, column.header, &loglib::Column::header) == 1);
}

QString NoVisibleColumnNote(const std::vector<loglib::Column> &columns)
{
    if (columns.empty())
    {
        return QCoreApplication::translate("ColumnLabels", "(no columns yet)");
    }
    if (std::ranges::none_of(columns, &loglib::Column::visible))
    {
        return QCoreApplication::translate(
            "ColumnLabels", "(every column is hidden, use View \u25B8 Manage Columns\u2026)"
        );
    }
    return {};
}

} // namespace logapp
