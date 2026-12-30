#include "models/row_appearance.hpp"

#include "models/column_alignment.hpp"
#include "models/highlight_rule_set.hpp"
#include "theme/theme_control.hpp"

#include <QCoreApplication>
#include <QFont>
#include <QIcon>
#include <QString>
#include <QStringList>

#include <cstddef>

namespace
{

/** Returns the style of the rule that applies to a row, or null. */
const loglib::HighlightStyle *HighlightOf(const HighlightRuleSet *highlights, int row)
{
    if (highlights == nullptr || !highlights->HasActiveRules())
    {
        return nullptr;
    }
    const auto rule = highlights->LastMatchFor(static_cast<std::size_t>(row));
    return rule.has_value() ? &highlights->Rules()[*rule].style : nullptr;
}

} // namespace

RowAppearance::RowAppearance(
    const loglib::LogTable &table,
    const RowAnchors &anchors,
    const LevelColumn &levelColumn,
    const HighlightRuleSet *highlights,
    const ThemeControl *theme
)
    : mTable(table), mAnchors(anchors), mLevelColumn(levelColumn), mHighlights(highlights), mTheme(theme)
{
}

QVariant RowAppearance::Value(int row, int column, int role) const
{
    switch (role)
    {
    case Qt::BackgroundRole:
    case Qt::ForegroundRole:
        return Brush(row, role);
    case Qt::FontRole:
        return Font(row);
    case Qt::DecorationRole:
        return LevelIcon(row, column);
    case Qt::ToolTipRole:
        return ToolTip(row, column);
    case Qt::TextAlignmentRole:
        return ColumnAlignment(mTable, column);
    default:
        return {};
    }
}

QVariant RowAppearance::Brush(int row, int role) const
{
    if (mTheme == nullptr)
    {
        return {};
    }
    if (const QBrush brush = AnchorBrush(row, role); brush.style() != Qt::NoBrush)
    {
        return brush;
    }
    if (const QBrush brush = HighlightBrush(row, role); brush.style() != Qt::NoBrush)
    {
        return brush;
    }
    const std::optional<loglib::LogLevel> level = LevelOf(row);
    if (!level.has_value())
    {
        return {};
    }
    const QBrush brush =
        role == Qt::BackgroundRole ? mTheme->Style().BackgroundFor(*level) : mTheme->Style().ForegroundFor(*level);
    return brush.style() != Qt::NoBrush ? QVariant(brush) : QVariant();
}

QVariant RowAppearance::AnchorColor(int row) const
{
    const QBrush brush = mTheme != nullptr ? AnchorBrush(row, Qt::BackgroundRole) : QBrush();
    return brush.style() != Qt::NoBrush ? QVariant(brush) : QVariant();
}

QBrush RowAppearance::AnchorBrush(int row, int role) const
{
    const auto color = mAnchors.ColorOf(row);
    return color.has_value() ? mTheme->Style().AnchorBrushFor(*color, role) : QBrush();
}

QBrush RowAppearance::HighlightBrush(int row, int role) const
{
    const loglib::HighlightStyle *const style = HighlightOf(mHighlights, row);
    if (style == nullptr)
    {
        return {};
    }
    // Zero stands for no color.
    const auto color = role == Qt::BackgroundRole ? style->backgroundIndex : style->foregroundIndex;
    return color != 0 ? mTheme->Style().HighlightBrushFor(color, role) : QBrush();
}

QVariant RowAppearance::Font(int row) const
{
    const loglib::HighlightStyle *const style = HighlightOf(mHighlights, row);
    const bool isHighlighted = style != nullptr && (style->bold || style->italic);
    // Most themes have no fonts of their own, so do not look up the level for nothing.
    if (!isHighlighted && (mTheme == nullptr || !mTheme->Style().HasAnyFontStyle()))
    {
        return {};
    }
    const std::optional<loglib::LogLevel> level = mTheme != nullptr ? LevelOf(row) : std::nullopt;
    if (!isHighlighted)
    {
        return level.has_value() && mTheme->Style().HasFontStyle(*level) ? QVariant(mTheme->Style().FontFor(*level))
                                                                         : QVariant();
    }
    // The rule adds to the font of the level. What neither sets comes from the table.
    QFont font = level.has_value() ? mTheme->Style().FontFor(*level) : QFont();
    if (style->bold)
    {
        font.setBold(true);
    }
    if (style->italic)
    {
        font.setItalic(true);
    }
    return font;
}

QVariant RowAppearance::LevelIcon(int row, int column) const
{
    if (!mLevelColumn.ShowsIconsIn(column))
    {
        return {};
    }
    // An unknown level gets an icon of its own. A missing one stays blank.
    const std::optional<loglib::LogLevel> level = ShownLevelOf(row);
    const QIcon icon = level.has_value() ? mTheme->Style().IconFor(*level) : QIcon();
    return icon.isNull() ? QVariant() : QVariant(icon);
}

QVariant RowAppearance::ToolTip(int row, int column) const
{
    QStringList lines;
    if (const std::optional<QString> note = mAnchors.NoteOf(row); note.has_value() && !note->isEmpty())
    {
        lines << QCoreApplication::translate("LogModel", "Anchor: %1").arg(note->toHtmlEscaped());
    }
    // The cell shows only an icon, so name the level. In a cell with text this would repeat it.
    if (mLevelColumn.ShowsIconsIn(column))
    {
        if (const std::optional<loglib::LogLevel> level = ShownLevelOf(row); level.has_value())
        {
            const std::string_view name = loglib::CanonicalLevelName(*level);
            lines << QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())).toHtmlEscaped();
        }
    }
    if (lines.isEmpty())
    {
        return {};
    }
    // Qt guesses whether a text is rich text, and guesses wrong for a note with an ampersand. So always say that it is.
    return QStringLiteral("<qt>%1</qt>").arg(lines.join(QStringLiteral("<br/>")));
}

std::optional<loglib::LogLevel> RowAppearance::LevelOf(int row) const noexcept
{
    const int column = mLevelColumn.Index();
    return column >= 0 ? mTable.LevelAt(static_cast<std::size_t>(row), static_cast<std::size_t>(column)) : std::nullopt;
}

std::optional<loglib::LogLevel> RowAppearance::ShownLevelOf(int row) const noexcept
{
    const int column = mLevelColumn.Index();
    return column >= 0 ? mTable.LevelOrUnknownAt(static_cast<std::size_t>(row), static_cast<std::size_t>(column))
                       : std::nullopt;
}
