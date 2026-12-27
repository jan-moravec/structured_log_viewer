#include "models/header_appearance.hpp"

#include "support/column_type_name.hpp"
#include "theme/icon_loader.hpp"
#include "theme/theme_control.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/table/column_type_health.hpp>

#include <QApplication>
#include <QColor>
#include <QPalette>
#include <QString>
#include <QStyle>
#include <QToolTip>

#include <algorithm>
#include <cstddef>
#include <string>

namespace
{

std::size_t CountMismatches(const std::optional<loglib::ColumnTypeHealth> &health)
{
    return health.has_value() && health->presentSlots > health->matchingSlots
               ? health->presentSlots - health->matchingSlots
               : 0;
}

QString TypeName(const loglib::Column &column, bool isAwaitingDetection)
{
    if (column.autoDetect && column.type == loglib::ColumnType::Any)
    {
        // Detection leaves a column as Any if its values are of more than one kind.
        return isAwaitingDetection ? QStringLiteral("Any (autodetect)") : QStringLiteral("Any (mixed values)");
    }
    return logapp::ColumnTypeName(column.type);
}

/** The name, the keys and the type of a column, as far as it has them. */
QString DescribeColumn(const loglib::Column &column, bool isAwaitingDetection)
{
    QStringList lines;
    if (!column.header.empty())
    {
        lines << QStringLiteral("<b>%1</b>").arg(QString::fromStdString(column.header).toHtmlEscaped());
    }
    if (!column.keys.empty())
    {
        QStringList keys;
        for (const std::string &key : column.keys)
        {
            keys << QString::fromStdString(key).toHtmlEscaped();
        }
        lines << QStringLiteral("keys: %1").arg(keys.join(QStringLiteral(", ")));
    }
    lines << QStringLiteral("type: %1").arg(TypeName(column, isAwaitingDetection));
    return lines.join(QStringLiteral("<br/>"));
}

} // namespace

HeaderAppearance::HeaderAppearance(
    const loglib::LogTable &table, const LevelColumn &levelColumn, const ThemeControl *theme
)
    : mTable(table), mLevelColumn(levelColumn), mTheme(theme)
{
}

std::optional<std::pair<int, int>> HeaderAppearance::SetFilterTitles(std::vector<QStringList> titles)
{
    titles.resize(mTable.ColumnCount());
    mFilterTitles.resize(titles.size());
    std::optional<std::pair<int, int>> changed;
    for (std::size_t column = 0; column < titles.size(); ++column)
    {
        if (titles[column] != mFilterTitles[column])
        {
            const int index = static_cast<int>(column);
            changed = {changed.has_value() ? changed->first : index, index};
        }
    }
    mFilterTitles = std::move(titles);
    return changed;
}

bool HeaderAppearance::HasFilter(int column) const noexcept
{
    return column >= 0 && std::cmp_less(column, mFilterTitles.size()) &&
           !mFilterTitles[static_cast<std::size_t>(column)].isEmpty();
}

QVariant HeaderAppearance::Value(int column, int role, const std::optional<loglib::ColumnTypeHealth> &health) const
{
    switch (role)
    {
    case Qt::DisplayRole:
        return Text(column);
    case Qt::TextAlignmentRole:
        // An icon that stands alone is centered above the icons of the cells.
        return mLevelColumn.ShowsIconsIn(column) && !mTheme->LevelColumnHeaderTextOverride().has_value() &&
                       !mTheme->LevelColumnHeaderIcon().isNull()
                   ? QVariant(static_cast<int>(Qt::AlignCenter))
                   : QVariant();
    case Qt::ToolTipRole:
        return ToolTip(column, health);
    case Qt::DecorationRole:
        return Icon(column, health);
    default:
        return {};
    }
}

QVariant HeaderAppearance::Text(int column) const
{
    // The theme decides what the header above the icons shows: a text, which may be empty, or only an icon.
    if (mLevelColumn.ShowsIconsIn(column))
    {
        if (const std::optional<QString> text = mTheme->LevelColumnHeaderTextOverride(); text.has_value())
        {
            return *text;
        }
        if (!mTheme->LevelColumnHeaderIcon().isNull())
        {
            return QString();
        }
    }
    return QString::fromStdString(mTable.ColumnHeader(static_cast<std::size_t>(column)));
}

QVariant HeaderAppearance::Icon(int column, const std::optional<loglib::ColumnTypeHealth> &health) const
{
    if (CountMismatches(health) > 0)
    {
        return QApplication::style()->standardIcon(QStyle::SP_MessageBoxWarning);
    }
    if (HasFilter(column))
    {
        return Funnel();
    }
    const QIcon icon = mLevelColumn.ShowsIconsIn(column) ? mTheme->LevelColumnHeaderIcon() : QIcon();
    return icon.isNull() ? QVariant() : QVariant(icon);
}

const QIcon &HeaderAppearance::Funnel() const
{
    const QColor color = QApplication::palette().color(QPalette::Active, QPalette::WindowText);
    const FunnelLook look{
        .color = color.rgba(),
        .size = QApplication::style()->pixelMetric(QStyle::PM_SmallIconSize),
        .scale = qApp->devicePixelRatio(),
    };
    // Draw it in the size of the header, so that it is not scaled whenever the header is painted.
    if (mFunnelLook != look)
    {
        mFunnel = icon_loader::MakeThemedIcon(QStringLiteral(":/icons/funnel.svg"), color, look.size, look.scale);
        mFunnelLook = look;
    }
    return mFunnel;
}

QString HeaderAppearance::ToolTip(int column, const std::optional<loglib::ColumnTypeHealth> &health) const
{
    const auto index = static_cast<std::size_t>(column);
    QString text = DescribeColumn(mTable.Layout().Columns()[index], mTable.IsAwaitingDetection(index));
    if (HasFilter(column))
    {
        text += QStringLiteral("<br/><b>Filters:</b>");
        for (const QString &title : mFilterTitles[index])
        {
            text += QStringLiteral("<br/>&bull; %1").arg(title.toHtmlEscaped());
        }
    }
    if (const std::size_t mismatches = CountMismatches(health); health.has_value() && mismatches > 0)
    {
        text += QStringLiteral(
                    "<br/><span style=\"color:%3;\"><b>"
                    "%1 of %2 values do not match the configured type.</b></span>"
                    "<br/>Open Configuration Diagnostics to inspect or change the type."
        )
                    .arg(static_cast<qulonglong>(mismatches))
                    .arg(static_cast<qulonglong>(health->presentSlots))
                    .arg(ThemeControl::ErrorTextColorHex(QToolTip::palette().color(QPalette::ToolTipBase)));
    }
    return text;
}
