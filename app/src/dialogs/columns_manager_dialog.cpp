#include "dialogs/columns_manager_dialog.hpp"

#include "models/log_model.hpp"
#include "support/column_type_name.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QApplication>
#include <QDialog>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <utility>

namespace logapp
{

namespace
{
constexpr int DIALOG_INITIAL_WIDTH = 720;
constexpr int DIALOG_INITIAL_HEIGHT = 440;
constexpr int COL_HEADER = 0;
constexpr int COL_KEYS = 1;
constexpr int COL_TYPE = 2;
constexpr int COL_AUTODETECT = 3;
constexpr int COL_VISIBLE = 4;
constexpr int COL_COUNT = 5;
// Visual spacing tokens; matches Qt's stock dialog dressing.
constexpr int OUTER_MARGIN = 16;
constexpr int SECTION_SPACING = 12;
constexpr int BUTTON_SPACING = 8;
constexpr int ROW_VERTICAL_PADDING = 8;

QString FormatType(const loglib::Column &column)
{
    return column.autoDetect && column.type == loglib::ColumnType::Any ? QStringLiteral("Auto-detect")
                                                                       : ColumnTypeName(column.type);
}

QString FormatKeys(const std::vector<std::string> &keys)
{
    QStringList out;
    out.reserve(static_cast<int>(keys.size()));
    for (const auto &k : keys)
    {
        out.append(QString::fromStdString(k));
    }
    return out.join(QStringLiteral(", "));
}

QTableWidgetItem *MakeReadOnlyItem(const QString &text)
{
    auto *item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

QTableWidgetItem *MakeReadOnlyCenteredItem(const QString &text)
{
    auto *item = MakeReadOnlyItem(text);
    item->setTextAlignment(Qt::AlignCenter);
    return item;
}
} // namespace

ColumnsManagerDialog::ColumnsManagerDialog(LogModel *model, QWidget *parent)
    : QDialog(parent), mModel(model)
{
    setWindowTitle(tr("Manage Columns"));
    setObjectName(QStringLiteral("ColumnsManagerDialog"));
    resize(DIALOG_INITIAL_WIDTH, DIALOG_INITIAL_HEIGHT);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(OUTER_MARGIN, OUTER_MARGIN, OUTER_MARGIN, OUTER_MARGIN);
    layout->setSpacing(SECTION_SPACING);

    mIntroLabel = new QLabel(tr("Uncheck a column to hide it."), this);
    mIntroLabel->setObjectName(QStringLiteral("introLabel"));
    mIntroLabel->setWordWrap(true);
    // Muted helper text via `PlaceholderText`. `RefreshPalette`
    // re-applies it on theme change.
    RefreshPalette();
    layout->addWidget(mIntroLabel);

    auto *body = new QHBoxLayout();
    body->setSpacing(SECTION_SPACING);
    layout->addLayout(body, 1);
    CreateTable();
    body->addWidget(mTable, 1);
    body->addLayout(CreateSideButtons());
    CreateFooter(layout);
    ConnectSignals();

    Refresh();
}

void ColumnsManagerDialog::CreateTable()
{
    mTable = new QTableWidget(this);
    mTable->setAccessibleName(tr("Columns"));
    mTable->setObjectName(QStringLiteral("columnsTable"));
    mTable->setColumnCount(COL_COUNT);
    const QStringList headers{
        tr("Header"),
        tr("Keys"),
        tr("Type"),
        tr("Auto-detect"),
        tr("Visible"),
    };
    mTable->setHorizontalHeaderLabels(headers);
    mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mTable->setAlternatingRowColors(true);
    mTable->setShowGrid(false);
    mTable->verticalHeader()->setVisible(false);

    // Bold + left-aligned header labels so they don't blend with
    // the data rows on dark themes.
    QHeaderView *hHeader = mTable->horizontalHeader();
    QFont headerFont = hHeader->font();
    headerFont.setBold(true);
    hHeader->setFont(headerFont);
    hHeader->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    hHeader->setHighlightSections(false);

    // Stretch the wide `Keys` column to fill leftover width; pin
    // the categorical columns to their content.
    hHeader->setSectionResizeMode(COL_HEADER, QHeaderView::Interactive);
    hHeader->setSectionResizeMode(COL_KEYS, QHeaderView::Stretch);
    hHeader->setSectionResizeMode(COL_TYPE, QHeaderView::ResizeToContents);
    hHeader->setSectionResizeMode(COL_AUTODETECT, QHeaderView::ResizeToContents);
    hHeader->setSectionResizeMode(COL_VISIBLE, QHeaderView::ResizeToContents);
    hHeader->setStretchLastSection(false);

    // Row height derived from font metrics so DPI / font-size
    // changes scale with it.
    const int derivedRowHeight = mTable->fontMetrics().height() + (ROW_VERTICAL_PADDING * 2);
    mTable->verticalHeader()->setDefaultSectionSize(derivedRowHeight);
}

QLayout *ColumnsManagerDialog::CreateSideButtons()
{
    auto *buttons = new QVBoxLayout();
    buttons->setSpacing(BUTTON_SPACING);
    mMoveUpButton = new QPushButton(tr("Move &Up"), this);
    mMoveUpButton->setObjectName(QStringLiteral("moveUpButton"));
    mMoveDownButton = new QPushButton(tr("Move &Down"), this);
    mMoveDownButton->setObjectName(QStringLiteral("moveDownButton"));
    mEditButton = new QPushButton(tr("&Edit\u2026"), this);
    mEditButton->setObjectName(QStringLiteral("editButton"));
    // Uniform minimum width so the right-rail buttons line up.
    buttons->addWidget(mMoveUpButton);
    buttons->addWidget(mMoveDownButton);
    buttons->addWidget(mEditButton);
    buttons->addStretch(1);
    return buttons;
}

void ColumnsManagerDialog::CreateFooter(QVBoxLayout *layout)
{
    // Separator above the footer so the lone Close button is
    // visually anchored rather than floating.
    auto *separator = new QFrame(this);
    separator->setObjectName(QStringLiteral("footerSeparator"));
    separator->setFrameShape(QFrame::HLine);
    separator->setFrameShadow(QFrame::Sunken);
    layout->addWidget(separator);

    auto *closeRow = new QHBoxLayout();
    closeRow->addStretch(1);
    mCloseButton = new QPushButton(tr("Close"), this);
    mCloseButton->setObjectName(QStringLiteral("closeButton"));
    mCloseButton->setDefault(true);
    closeRow->addWidget(mCloseButton);
    layout->addLayout(closeRow);
}

void ColumnsManagerDialog::ConnectSignals()
{
    connect(mMoveUpButton, &QPushButton::clicked, this, &ColumnsManagerDialog::MoveSelectedUp);
    connect(mMoveDownButton, &QPushButton::clicked, this, &ColumnsManagerDialog::MoveSelectedDown);
    connect(mEditButton, &QPushButton::clicked, this, &ColumnsManagerDialog::EditSelected);
    connect(mCloseButton, &QPushButton::clicked, this, &QDialog::close);

    // Double-click a row to open the editor (mirrors the
    // diagnostics dialog drill-down).
    connect(mTable, &QTableWidget::cellDoubleClicked, this, [this](int, int) { EditSelected(); });

    connect(mTable, &QTableWidget::itemChanged, this, &ColumnsManagerDialog::OnItemChanged);

    if (mModel)
    {
        connect(mModel, &LogModel::modelReset, this, &ColumnsManagerDialog::Refresh);
        // Per-column re-render so a single column edit doesn't
        // rebuild every row.
        connect(mModel, &LogModel::headerDataChanged, this, [this](Qt::Orientation orientation, int first, int last) {
            if (orientation != Qt::Horizontal)
            {
                return;
            }
            RefreshRange(first, last);
        });
        // Reorders only fire `columnsMoved`; without this hook the
        // manager would keep showing the pre-move order.
        connect(mModel, &QAbstractItemModel::columnsMoved, this, [this]() { Refresh(); });
        // Skip rebuilds while hidden so frequent promote/demote
        // events during streaming don't churn an invisible widget.
        connect(mModel, &LogModel::columnHealthChanged, this, [this]() {
            if (isVisible())
            {
                Refresh();
            }
        });
    }
}

void ColumnsManagerDialog::Refresh()
{
    if (!mModel)
    {
        return;
    }
    const auto &columns = mModel->Layout().Columns();
    mUpdatingProgrammatically = true;
    mTable->clearContents();
    mTable->setRowCount(static_cast<int>(columns.size()));
    for (int i = 0; std::cmp_less(i, columns.size()); ++i)
    {
        RebuildRow(i);
    }
    mUpdatingProgrammatically = false;
}

void ColumnsManagerDialog::RefreshRange(int firstColumn, int lastColumn)
{
    if (!mModel)
    {
        return;
    }
    const auto &columns = mModel->Layout().Columns();
    const int rowCount = static_cast<int>(columns.size());
    if (mTable->rowCount() != rowCount)
    {
        // Shape changed (column added / removed) -- the range
        // signal alone can't grow / shrink the layout.
        Refresh();
        return;
    }
    const int first = std::max(0, firstColumn);
    const int last = std::min(rowCount - 1, lastColumn);
    if (first > last)
    {
        return;
    }
    mUpdatingProgrammatically = true;
    for (int i = first; i <= last; ++i)
    {
        RebuildRow(i);
    }
    mUpdatingProgrammatically = false;
}

void ColumnsManagerDialog::RebuildRow(int row)
{
    if (!mModel)
    {
        return;
    }
    const auto &columns = mModel->Layout().Columns();
    if (row < 0 || std::cmp_greater_equal(row, columns.size()))
    {
        return;
    }
    const auto &column = columns[static_cast<size_t>(row)];

    mTable->setItem(row, COL_HEADER, MakeReadOnlyItem(QString::fromStdString(column.header)));
    mTable->setItem(row, COL_KEYS, MakeReadOnlyItem(FormatKeys(column.keys)));
    mTable->setItem(row, COL_TYPE, MakeReadOnlyItem(FormatType(column)));
    mTable->setItem(row, COL_AUTODETECT, MakeReadOnlyCenteredItem(column.autoDetect ? tr("Yes") : tr("No")));

    auto *visibleItem = new QTableWidgetItem();
    visibleItem->setFlags((visibleItem->flags() & ~Qt::ItemIsEditable) | Qt::ItemIsUserCheckable);
    visibleItem->setCheckState(column.visible ? Qt::Checked : Qt::Unchecked);
    visibleItem->setTextAlignment(Qt::AlignCenter);
    mTable->setItem(row, COL_VISIBLE, visibleItem);
}

void ColumnsManagerDialog::OnItemChanged(QTableWidgetItem *item)
{
    if (mUpdatingProgrammatically || !mModel || item == nullptr || item->column() != COL_VISIBLE)
    {
        return;
    }
    const int row = item->row();
    const auto &columns = mModel->Layout().Columns();
    if (row < 0 || std::cmp_greater_equal(row, columns.size()))
    {
        return;
    }
    emit columnVisibilityChangeRequested(row, item->checkState() == Qt::Checked);
}

int ColumnsManagerDialog::CurrentRow() const
{
    if (mTable == nullptr)
    {
        return -1;
    }
    auto *const selection = mTable->selectionModel();
    if (selection == nullptr || !selection->hasSelection())
    {
        return -1;
    }
    const auto rows = selection->selectedRows();
    if (rows.isEmpty())
    {
        return -1;
    }
    return rows.first().row();
}

void ColumnsManagerDialog::MoveSelectedUp()
{
    if (!mModel)
    {
        return;
    }
    const int row = CurrentRow();
    if (row <= 0)
    {
        return;
    }
    if (mModel->MoveColumn(row, row - 1))
    {
        Refresh();
        mTable->selectRow(row - 1);
    }
}

void ColumnsManagerDialog::MoveSelectedDown()
{
    if (!mModel)
    {
        return;
    }
    const int row = CurrentRow();
    const int total = static_cast<int>(mModel->Layout().Columns().size());
    if (row < 0 || row >= total - 1)
    {
        return;
    }
    if (mModel->MoveColumn(row, row + 1))
    {
        Refresh();
        mTable->selectRow(row + 1);
    }
}

void ColumnsManagerDialog::RefreshPalette()
{
    if (mIntroLabel == nullptr)
    {
        return;
    }
    // Read `PlaceholderText` from the app palette, not the label's
    // own -- a prior override on the label can shadow theme
    // changes via the resolve mask.
    QPalette introPalette = mIntroLabel->palette();
    introPalette.setColor(mIntroLabel->foregroundRole(), qApp->palette().color(QPalette::PlaceholderText));
    mIntroLabel->setPalette(introPalette);
}

void ColumnsManagerDialog::EditSelected()
{
    if (!mModel)
    {
        return;
    }
    const int row = CurrentRow();
    if (row >= 0)
    {
        emit columnEditRequested(row);
    }
}

} // namespace logapp
