#pragma once

#include "models/log_model.hpp"

#include <QDialog>
#include <QPointer>
#include <QString>

class QLabel;
class QPushButton;
class QTableWidget;

/// Modeless dialog showing per-column type-health diagnostics from
/// `LogTable::ComputeColumnTypeHealth`. One row per column, with
/// total / present / matching / mismatched slot counts and the
/// configured type. Read-only; edits go through the column editor
/// and refresh here on the next `LogModel::columnHealthChanged`.
class ConfigurationDiagnosticsDialog : public QDialog
{
    Q_OBJECT

public:
    explicit ConfigurationDiagnosticsDialog(LogModel *model, QWidget *parent = nullptr);

    /// Repopulate from `LogModel::ColumnHealth`. Auto-invoked on
    /// `columnHealthChanged`.
    void Refresh();

    /// Count of columns whose configured type does not match the
    /// data. Shared between the status-bar summary and the dialog.
    [[nodiscard]] static int MismatchedColumnCount(const LogModel &model);

#ifdef LOGAPP_BUILD_TESTING
    /**
     * @brief Emits `editColumnRequested` for tests.
     *
     * @param columnIndex Logical column index to request.
     */
    void RequestEditColumnForTest(int columnIndex)
    {
        emit editColumnRequested(columnIndex);
    }
#endif

protected:
    /// Re-render so the warning-row tint follows Light <-> Dark
    /// switches while the dialog is open.
    void changeEvent(QEvent *event) override;

signals:
    /// Emitted when the user double-clicks a row. `MainWindow` opens
    /// the column editor in response.
    void editColumnRequested(int columnIndex);

private:
    QPointer<LogModel> mModel;
    QLabel *mSummaryLabel = nullptr;
    QTableWidget *mTable = nullptr;
    QPushButton *mRefreshButton = nullptr;
    QPushButton *mCloseButton = nullptr;
};
