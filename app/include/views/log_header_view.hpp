/**
 * @brief The column headers of the log table.
 *
 * LogTableView gives itself this header. ColumnView follows the widths that the user chooses in it.
 */
#pragma once

#include <QHeaderView>
#include <QIcon>
#include <QRect>
#include <QSize>
#include <QStyleOptionHeader>

#include <vector>

namespace logapp
{

/**
 * @brief A header that keeps its icons and reports the widths that the user chose.
 *
 * A text that does not fit ends with an ellipsis, and the icon stays. An icon without any text is in the center, like
 * the level icons below it. The level column has an icon of its own, so its funnel is drawn after the text. It also
 * tells which widths the user chose, which the signals of QHeaderView do not say.
 */
class LogHeaderView : public QHeaderView
{
    Q_OBJECT

public:
    explicit LogHeaderView(Qt::Orientation orientation, QWidget *parent = nullptr);

    /** @brief Centers the icon if there is no text. By default it would be at the edge of the section. */
    static void CenterIconAlignmentForIconOnlySection(QStyleOptionHeader *option);

signals:
    /** @brief The user gave a column another width, by dragging its border or with a double-click on it. */
    void widthChosen(int column);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void initStyleOptionForIndex(QStyleOptionHeader *option, int logicalIndex) const override;
    void paintSection(QPainter *painter, const QRect &rect, int logicalIndex) const override;
    [[nodiscard]] QSize sectionSizeFromContents(int logicalIndex) const override;

private:
    /** @brief The funnel to draw after the text. It is null for most columns. */
    [[nodiscard]] QIcon FunnelOf(int logicalIndex) const;

    /** @brief Where the icon and the text of a section are. The arrow of a sorted column is outside. */
    [[nodiscard]] QRect LabelArea(QStyleOptionHeader option, const QRect &section) const;

    /** @brief Whether the label has room for the usual icon and the funnel. */
    [[nodiscard]] bool HasRoomForFunnel(const QRect &label) const;

    [[nodiscard]] int IconSize() const;
    [[nodiscard]] int Margin() const;

    /** @brief The widths of all columns, as they are now. */
    [[nodiscard]] std::vector<int> Widths() const;

    /**
     * @brief Reports the columns whose width differs from the given one.
     *
     * The last shown column is left out, because it follows the others.
     */
    void ReportChangedWidths(const std::vector<int> &before);

    /** @brief The widths at the last press of a mouse button. Empty if the press moved a column. */
    std::vector<int> mWidthsAtPress;
};

} // namespace logapp
