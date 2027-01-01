/**
 * @brief The dialog that shows how well the values of each column fit its type.
 *
 * It helps to find a column whose type is wrong. ColumnMenus opens it from the menus, and StatusPanel uses its count of
 * such columns.
 */
#pragma once

#include "models/log_model.hpp"

#include <QDialog>
#include <QPointer>
#include <QString>

class QLabel;
class QPushButton;
class QTableWidget;

namespace logapp
{

/**
 * @brief Shows how well the values of each column fit its type, with one row per column.
 *
 * A column is highlighted if its type was chosen by the user or a configuration and some values do not fit. For a
 * detected type the counts are only information. The dialog changes nothing itself. It asks for the column editor, and
 * it follows LogModel::columnHealthChanged.
 */
class ConfigurationDiagnosticsDialog : public QDialog
{
    Q_OBJECT

public:
    explicit ConfigurationDiagnosticsDialog(LogModel *model, QWidget *parent = nullptr);

    /** @brief Fills the table again from the health of the columns. It also happens when that changes. */
    void Refresh();

    /** @brief Counts the columns with values that do not fit the type chosen for them. The status bar shows it. */
    [[nodiscard]] static int MismatchedColumnCount(const LogModel &model);

protected:
    /** @brief Takes the colors of the warning rows from a new theme. */
    void changeEvent(QEvent *event) override;

signals:
    /** @brief Emitted when the user double-clicks a row, to open the editor of its column. */
    void editColumnRequested(int columnIndex);

private:
    /** @brief Fills the row of a column, and says whether its values do not match the chosen type. */
    bool FillRow(int column);

    QPointer<LogModel> mModel;
    QLabel *mSummaryLabel = nullptr;
    QTableWidget *mTable = nullptr;
    QPushButton *mRefreshButton = nullptr;
    QPushButton *mCloseButton = nullptr;
};

} // namespace logapp
