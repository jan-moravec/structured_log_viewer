/**
 * @brief Draws the cells of the level column as icons.
 *
 * LogSessionView installs the delegate on the level column while the preference for level icons is on and the theme has
 * icons.
 */
#pragma once

#include "views/log_cell_delegate.hpp"

class QAbstractItemModel;

namespace logapp
{

class LogModel;
class ThemeControl;

/**
 * @brief Paints a level as an icon on a pill of its color.
 *
 * The text of the cell stays in the model, so that copying and Find still work with it. A cell is drawn as text if the
 * model shows no level icons or is not that of a log.
 */
class LevelCellDelegate : public LogCellDelegate
{
    Q_OBJECT

public:
    explicit LevelCellDelegate(const ThemeControl &theme, QObject *parent = nullptr);

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;

    /** @brief Returns the width of the icon, with room for the sort arrow of the header. */
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;

private:
    /** @brief Returns the LogModel under a chain of proxy models, or null if there is none. */
    [[nodiscard]] const LogModel *ResolveLogModel(const QAbstractItemModel *model) const noexcept;

    /** @brief The theme with the icons and colors. It is not owned. */
    const ThemeControl *mTheme;
};

} // namespace logapp
