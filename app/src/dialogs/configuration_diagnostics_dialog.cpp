#include "dialogs/configuration_diagnostics_dialog.hpp"

#include "models/log_model.hpp"
#include "support/column_type_mismatch.hpp"
#include "support/column_type_name.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/table/log_table.hpp>

#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QDialogButtonBox>
#include <QEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QPushButton>
#include <QStringList>
#include <QStyle>
#include <QStyleHints>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <utility>

namespace logapp
{

namespace
{
constexpr int DIALOG_INITIAL_WIDTH = 720;
constexpr int DIALOG_INITIAL_HEIGHT = 480;
/** Below this lightness of the base color the theme counts as dark, if the desktop reports no color scheme. */
constexpr int BASE_LUMA_DARK_THRESHOLD = 128;
/** The alpha of the red behind a warning row, low enough that the alternating row colors show through. */
constexpr int WARNING_TINT_ALPHA = 64;
/** The saturation of that red. A dark theme needs a stronger one. */
constexpr int WARNING_HSV_SATURATION_DARK = 200;
constexpr int WARNING_HSV_SATURATION_LIGHT = 110;
/** The lowest value of that red, so that it can be seen on a nearly black surface. */
constexpr int WARNING_HSV_VALUE_FLOOR = 40;
/** How far the text of a warning row moves toward red on a dark and on a light theme. */
constexpr int WARNING_FG_RED_BIAS_DARK = 40;
constexpr int WARNING_FG_GREEN_BLUE_DARK = 200;
constexpr int WARNING_FG_RED_FLOOR_LIGHT = 100;
constexpr int COL_HEADER = 0;
constexpr int COL_TYPE = 1;
constexpr int COL_AUTODETECT = 2;
constexpr int COL_TOTAL = 3;
constexpr int COL_PRESENT = 4;
constexpr int COL_MATCHING = 5;
constexpr int COL_MISMATCHED = 6;
constexpr int COL_PERCENT = 7;

QString FormatColumnHeader(const loglib::Column &column)
{
    QString text = QString::fromStdString(column.header);
    if (column.keys.size() > 1)
    {
        QStringList keys;
        keys.reserve(static_cast<int>(column.keys.size()));
        for (const auto &k : column.keys)
        {
            keys.append(QString::fromStdString(k));
        }
        text += QStringLiteral(" [%1]").arg(keys.join(QStringLiteral(",")));
    }
    else if (column.keys.size() == 1 && QString::fromStdString(column.keys.front()) != text)
    {
        text += QStringLiteral(" [%1]").arg(QString::fromStdString(column.keys.front()));
    }
    return text;
}

QTableWidgetItem *MakeReadOnlyItem(const QString &text)
{
    auto *item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

/** An item that sorts by the number in Qt::UserRole, so that 10 comes after 2. */
class NumericTableWidgetItem : public QTableWidgetItem
{
public:
    NumericTableWidgetItem(const QString &display, double sortValue)
        : QTableWidgetItem(display)
    {
        setFlags(flags() & ~Qt::ItemIsEditable);
        setData(Qt::UserRole, sortValue);
        setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    }

    [[nodiscard]] bool operator<(const QTableWidgetItem &other) const override
    {
        const QVariant lhs = data(Qt::UserRole);
        const QVariant rhs = other.data(Qt::UserRole);
        if (lhs.isValid() && rhs.isValid())
        {
            return lhs.toDouble() < rhs.toDouble();
        }
        return QTableWidgetItem::operator<(other);
    }
};

QTableWidgetItem *MakeNumericItem(qulonglong value)
{
    return new NumericTableWidgetItem(QString::number(value), static_cast<double>(value));
}

QTableWidgetItem *MakePercentItem(double value)
{
    return new NumericTableWidgetItem(QStringLiteral("%1").arg(value, 0, 'f', 1), value);
}
/** How the row of a column with a problem looks. */
struct RowBrushes
{
    QBrush background;
    QBrush foreground;
};

/** Colors for a warning on the surface of the palette, so that the themes of the user work too. */
RowBrushes WarningBrushes(const QPalette &palette)
{
    // The color scheme tells whether this is dark. The lightness decides on desktops that report none.
    Qt::ColorScheme scheme = Qt::ColorScheme::Unknown;
    if (const QStyleHints *hints = QGuiApplication::styleHints(); hints != nullptr)
    {
        scheme = hints->colorScheme();
    }
    const bool darkMode =
        (scheme == Qt::ColorScheme::Dark) ||
        (scheme == Qt::ColorScheme::Unknown && palette.color(QPalette::Base).lightness() < BASE_LUMA_DARK_THRESHOLD);
    // Based on the surface of the palette, so that the tint fits the theme.
    const QColor surface = palette.color(QPalette::Base);
    QColor warningBg = QColor::fromHsv(
        /*h=*/0,
        darkMode ? WARNING_HSV_SATURATION_DARK : WARNING_HSV_SATURATION_LIGHT,
        std::max(surface.value(), WARNING_HSV_VALUE_FLOOR)
    );
    warningBg.setAlpha(WARNING_TINT_ALPHA);
    const QColor textColor = palette.color(QPalette::Text);
    const QColor warningFg = darkMode ? QColor(
                                            std::min(textColor.red() + WARNING_FG_RED_BIAS_DARK, 255),
                                            WARNING_FG_GREEN_BLUE_DARK,
                                            WARNING_FG_GREEN_BLUE_DARK
                                        )
                                      : QColor(std::max(textColor.red() / 2, WARNING_FG_RED_FLOOR_LIGHT), 0, 0);
    return RowBrushes{.background = QBrush(warningBg), .foreground = QBrush(warningFg)};
}

} // namespace

ConfigurationDiagnosticsDialog::ConfigurationDiagnosticsDialog(LogModel *model, QWidget *parent)
    : QDialog(parent), mModel(model)
{
    setWindowTitle(tr("Configuration Diagnostics"));
    setObjectName(QStringLiteral("ConfigurationDiagnosticsDialog"));
    resize(DIALOG_INITIAL_WIDTH, DIALOG_INITIAL_HEIGHT);

    auto *layout = new QVBoxLayout(this);

    mSummaryLabel = new QLabel(this);
    mSummaryLabel->setWordWrap(true);
    layout->addWidget(mSummaryLabel);

    mTable = new QTableWidget(this);
    mTable->setAccessibleName(tr("Columns"));
    mTable->setObjectName(QStringLiteral("diagnosticsTable"));
    const QStringList headers{
        tr("Column"),
        tr("Configured type"),
        tr("Auto-detect"),
        tr("Total"),
        tr("Present"),
        tr("Matching"),
        tr("Mismatched"),
        tr("Mismatch %"),
    };
    mTable->setColumnCount(static_cast<int>(headers.size()));
    mTable->setHorizontalHeaderLabels(headers);
    mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mTable->verticalHeader()->setVisible(false);
    mTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    mTable->horizontalHeader()->setStretchLastSection(false);
    mTable->setSortingEnabled(true);
    layout->addWidget(mTable, 1);

    auto *buttonRow = new QHBoxLayout();
    mRefreshButton = new QPushButton(tr("&Refresh"), this);
    mRefreshButton->setObjectName(QStringLiteral("refreshButton"));
    buttonRow->addWidget(mRefreshButton);
    buttonRow->addStretch(1);
    mCloseButton = new QPushButton(tr("Close"), this);
    mCloseButton->setObjectName(QStringLiteral("closeButton"));
    mCloseButton->setDefault(true);
    buttonRow->addWidget(mCloseButton);
    layout->addLayout(buttonRow);

    connect(mRefreshButton, &QPushButton::clicked, this, [this]() {
        // The counting emits columnHealthChanged, which calls Refresh.
        if (mModel)
        {
            mModel->RefreshColumnHealth();
        }
        else
        {
            Refresh();
        }
    });
    connect(mCloseButton, &QPushButton::clicked, this, &QDialog::close);

    // A double click opens the editor of the column. The first item of the row keeps the index, because the user can
    // sort the rows.
    connect(mTable, &QTableWidget::cellDoubleClicked, this, [this](int row, int /*col*/) {
        if (auto *item = mTable->item(row, COL_HEADER); item != nullptr)
        {
            const QVariant payload = item->data(Qt::UserRole);
            bool ok = false;
            const int columnIndex = payload.toInt(&ok);
            if (ok && columnIndex >= 0)
            {
                emit editColumnRequested(columnIndex);
            }
        }
    });

    if (mModel)
    {
        // Streaming changes the health often, so a hidden dialog does not fill its table.
        connect(mModel, &LogModel::columnHealthChanged, this, [this]() {
            if (isVisible())
            {
                Refresh();
            }
        });
    }

    Refresh();
}

void ConfigurationDiagnosticsDialog::Refresh()
{
    if (!mModel)
    {
        return;
    }

    const auto &columns = mModel->Layout().Columns();
    const auto wasSorting = mTable->isSortingEnabled();
    mTable->setSortingEnabled(false);
    mTable->clearContents();
    mTable->setRowCount(static_cast<int>(columns.size()));

    const RowBrushes warning = WarningBrushes(palette());
    int mismatchedColumns = 0;
    for (int i = 0; std::cmp_less(i, columns.size()); ++i)
    {
        if (!FillRow(i))
        {
            continue;
        }
        ++mismatchedColumns;
        for (int c = 0; c < mTable->columnCount(); ++c)
        {
            if (auto *item = mTable->item(i, c); item != nullptr)
            {
                item->setBackground(warning.background);
                item->setForeground(warning.foreground);
            }
        }
    }

    mTable->setSortingEnabled(wasSorting);

    if (mismatchedColumns == 0)
    {
        mSummaryLabel->setText(
            tr("No configuration mismatches detected. The values match every type that was chosen for a column.")
        );
    }
    else
    {
        mSummaryLabel->setText(
            tr("%n columns have values that do not match the configured type. "
               "Either change the column's type in the Column Editor or leave auto-detect enabled.",
               nullptr,
               mismatchedColumns)
        );
    }
}

bool ConfigurationDiagnosticsDialog::FillRow(int i)
{
    const auto &column = mModel->Layout().Columns()[static_cast<size_t>(i)];
    const auto healthOpt = mModel->ColumnHealth(i);
    const auto health = healthOpt.value_or(loglib::ColumnTypeHealth{});

    const qulonglong total = health.totalSlots;
    const qulonglong present = health.presentSlots;
    const qulonglong matching = health.matchingSlots;
    const qulonglong mismatched = present > matching ? present - matching : 0;
    const double mismatchPct =
        present == 0 ? 0.0 : 100.0 * static_cast<double>(mismatched) / static_cast<double>(present);

    // The counts of a detected type are only information.
    const bool isProblem = HasTypeMismatch(column, healthOpt);
    auto *headerItem = MakeReadOnlyItem(FormatColumnHeader(column));
    if (isProblem)
    {
        headerItem->setIcon(QApplication::style()->standardIcon(QStyle::SP_MessageBoxWarning));
    }
    // The index of the column, which sorting the rows would otherwise lose.
    headerItem->setData(Qt::UserRole, i);
    mTable->setItem(i, COL_HEADER, headerItem);
    mTable->setItem(i, COL_TYPE, MakeReadOnlyItem(ColumnTypeName(column.type)));
    mTable->setItem(i, COL_AUTODETECT, MakeReadOnlyItem(column.autoDetect ? tr("Yes") : tr("No")));
    mTable->setItem(i, COL_TOTAL, MakeNumericItem(total));
    mTable->setItem(i, COL_PRESENT, MakeNumericItem(present));
    mTable->setItem(i, COL_MATCHING, MakeNumericItem(matching));
    mTable->setItem(i, COL_MISMATCHED, MakeNumericItem(mismatched));

    mTable->setItem(i, COL_PERCENT, MakePercentItem(mismatchPct));
    return isProblem;
}

int ConfigurationDiagnosticsDialog::MismatchedColumnCount(const LogModel &model)
{
    const auto &columns = model.Layout().Columns();
    int mismatched = 0;
    for (int i = 0; std::cmp_less(i, columns.size()); ++i)
    {
        if (HasTypeMismatch(columns[static_cast<std::size_t>(i)], model.ColumnHealth(i)))
        {
            ++mismatched;
        }
    }
    return mismatched;
}

void ConfigurationDiagnosticsDialog::changeEvent(QEvent *event)
{
    if (event != nullptr)
    {
        const QEvent::Type type = event->type();
        if (type == QEvent::PaletteChange || type == QEvent::StyleChange || type == QEvent::ApplicationPaletteChange ||
            type == QEvent::ThemeChange)
        {
            // The warning rows take the colors of the new palette.
            if (mModel != nullptr)
            {
                Refresh();
            }
        }
    }
    QDialog::changeEvent(event);
}

} // namespace logapp
