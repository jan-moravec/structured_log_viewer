#include "models/header_appearance.hpp"

#include "models/column_alignment.hpp"
#include "models/log_model.hpp"
#include "support/column_type_mismatch.hpp"
#include "support/column_type_name.hpp"
#include "theme/color_math.hpp"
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
    const loglib::LogTable &table, const LevelColumn &levelColumn, const ThemeControl &theme
)
    : mTable(table), mLevelColumn(levelColumn), mTheme(&theme)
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

QVariant HeaderAppearance::Value(
    int column, int role, const std::optional<loglib::ColumnTypeHealth> &health, bool isReading
) const
{
    switch (role)
    {
    case Qt::DisplayRole:
        return Text(column);
    case Qt::TextAlignmentRole:
        return ColumnAlignment(mTable, column);
    case Qt::ToolTipRole:
        return ToolTip(column, health, isReading);
    case Qt::DecorationRole:
        return Icon(column, health);
    case LogModelItemDataRole::HeaderFunnelRole:
        return HasFilter(column) && HasLevelIcon(column) ? QVariant(Funnel()) : QVariant();
    default:
        return {};
    }
}

QVariant HeaderAppearance::Text(int column) const
{
    // A theme can have another text above the icons, which may be empty.
    const std::optional<QString> themeText =
        mLevelColumn.ShowsIconsIn(column) ? mTheme->Style().LevelColumnHeaderTextOverride() : std::nullopt;
    if (themeText.has_value())
    {
        return *themeText;
    }
    return QString::fromStdString(mTable.ColumnHeader(static_cast<std::size_t>(column)));
}

QVariant HeaderAppearance::Icon(int column, const std::optional<loglib::ColumnTypeHealth> &health) const
{
    if (logapp::HasTypeMismatch(mTable.Layout().Columns()[static_cast<std::size_t>(column)], health))
    {
        return QApplication::style()->standardIcon(QStyle::SP_MessageBoxWarning);
    }
    if (HasLevelIcon(column))
    {
        return mTheme->Style().LevelColumnHeaderIcon();
    }
    return HasFilter(column) ? QVariant(Funnel()) : QVariant();
}

bool HeaderAppearance::HasLevelIcon(int column) const
{
    return mLevelColumn.ShowsIconsIn(column) && !mTheme->Style().LevelColumnHeaderIcon().isNull();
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

QString HeaderAppearance::ToolTip(
    int column, const std::optional<loglib::ColumnTypeHealth> &health, bool isReading
) const
{
    const auto index = static_cast<std::size_t>(column);
    const loglib::Column &described = mTable.Layout().Columns()[index];
    QString text = DescribeColumn(described, mTable.IsAwaitingDetection(index));
    if (HasFilter(column))
    {
        text += QStringLiteral("<br/><b>Filters:</b>");
        for (const QString &title : mFilterTitles[index])
        {
            text += QStringLiteral("<br/>&bull; %1").arg(title.toHtmlEscaped());
        }
    }
    if (health.has_value() && logapp::HasTypeMismatch(described, health))
    {
        text += QStringLiteral(
                    "<br/><span style=\"color:%3;\"><b>"
                    "%1 of %2 values do not match the configured type.</b></span>"
                    "<br/>Open Configuration Diagnostics to inspect or change the type."
        )
                    .arg(static_cast<qulonglong>(health->presentSlots - health->matchingSlots))
                    .arg(static_cast<qulonglong>(health->presentSlots))
                    .arg(logapp::ErrorTextColorHex(QToolTip::palette().color(QPalette::ToolTipBase)));
    }
    if (isReading)
    {
        text += QStringLiteral("<br/>Columns cannot be moved while rows are read.");
    }
    return text;
}
