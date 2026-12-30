#include "views/field_name_column.hpp"

#include <QEvent>
#include <QHeaderView>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTableWidgetItem>

#include <algorithm>
#include <optional>

namespace
{

constexpr int NAME_COLUMN = 0;
constexpr int PERCENT = 100;

/** A dragged border leaves at least this much of the value column, so that it cannot be lost. */
constexpr int LEAST_VALUE_WIDTH = 40;

/** The width that the user dragged to. All tables share it until the program ends. */
std::optional<int> &DraggedWidth()
{
    static std::optional<int> width;
    return width;
}

/** A name stays on one line and ends with an ellipsis if it does not fit, while values wrap. */
class NameDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        option->features &= ~QStyleOptionViewItem::WrapText;
        option->textElideMode = Qt::ElideRight;
    }
};

} // namespace

FieldNameColumn::FieldNameColumn(QTableWidget *table)
    : QObject(table), mTable(table)
{
    mTable->setItemDelegateForColumn(NAME_COLUMN, new NameDelegate(this));
    mTable->horizontalHeader()->setSectionResizeMode(NAME_COLUMN, QHeaderView::Interactive);
    connect(mTable->horizontalHeader(), &QHeaderView::sectionResized, this, [this](int column, int, int width) {
        OnSectionResized(column, width);
    });
    mTable->viewport()->installEventFilter(this);
}

void FieldNameColumn::Update()
{
    const int available = mTable->viewport()->width();
    int width = 0;
    if (const std::optional<int> dragged = DraggedWidth(); dragged.has_value())
    {
        width = std::min(*dragged, available - LEAST_VALUE_WIDTH);
    }
    else
    {
        // The table view hides this function of its base class.
        const QAbstractItemView &view = *mTable;
        const int longest =
            std::max(view.sizeHintForColumn(NAME_COLUMN), mTable->horizontalHeader()->sectionSizeHint(NAME_COLUMN));
        width = std::min(longest, available * LARGEST_PERCENT / PERCENT);
    }
    mResizing = true;
    mTable->setColumnWidth(NAME_COLUMN, std::max(width, mTable->horizontalHeader()->minimumSectionSize()));
    mResizing = false;
    UpdateTooltips();
}

bool FieldNameColumn::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Resize)
    {
        Update();
    }
    return QObject::eventFilter(watched, event);
}

void FieldNameColumn::OnSectionResized(int column, int width)
{
    if (column != NAME_COLUMN)
    {
        return;
    }
    if (!mResizing)
    {
        DraggedWidth() = width;
        UpdateTooltips();
    }
    emit widthChanged();
}

void FieldNameColumn::UpdateTooltips() const
{
    // The space that the delegate leaves beside the text, on each side.
    const int margin = mTable->style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, mTable) + 1;
    const int room = mTable->columnWidth(NAME_COLUMN) - (2 * margin);
    for (int row = 0; row < mTable->rowCount(); ++row)
    {
        QTableWidgetItem *const item = mTable->item(row, NAME_COLUMN);
        if (item == nullptr)
        {
            continue;
        }
        const bool cut = QFontMetrics(item->font()).horizontalAdvance(item->text()) > room;
        // A name is text of the log, so it must not be read as rich text.
        item->setToolTip(cut ? QStringLiteral("<qt>%1</qt>").arg(item->text().toHtmlEscaped()) : QString());
    }
}
