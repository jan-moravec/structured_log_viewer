/**
 * @brief The dialog for the settings of one column.
 *
 * The user sets its name, its type and whether the table shows it. ColumnMenus opens it, from the menus and from the
 * other dialogs about columns.
 */
#pragma once

#include "models/log_model.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QDialog>
#include <QPointer>

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;

namespace logapp
{

/**
 * @brief Edits the header, type and visibility of one column of a model.
 *
 * The keys are shown but cannot be changed, because they come from the log. One entry of the type list stands for a
 * type that is detected from the values.
 */
class ColumnEditor : public QDialog
{
    Q_OBJECT

public:
    /** @brief Creates the dialog for a column. The index must be that of a column of the model. */
    ColumnEditor(LogModel *model, int columnIndex, QWidget *parent = nullptr);

    /** @brief Writes the fields to the model and accepts the dialog. OK does this. */
    void Apply();

    /** @brief Returns the index of the column. */
    [[nodiscard]] int ColumnIndex() const noexcept
    {
        return mColumnIndex;
    }

private:
    void Populate();
    void WriteBack();

    QPointer<LogModel> mModel;
    int mColumnIndex = -1;

    QLineEdit *mHeaderEdit = nullptr;
    QLabel *mKeysLabel = nullptr;
    QComboBox *mTypeCombo = nullptr;
    QCheckBox *mVisibleCheck = nullptr;
    QLabel *mHealthLabel = nullptr;
    QDialogButtonBox *mButtonBox = nullptr;

    /**
     * @brief The entry of the type list at the start. The type is only written if the user picked another one, so that
     * a detected type stays detected.
     */
    int mInitialTypeChoiceIndex = -1;
};

} // namespace logapp
