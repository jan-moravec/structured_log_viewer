/**
 * @brief The dialog behind View, Manage columns.
 *
 * It lists every column of one LogModel. ColumnMenus creates it and closes it when another tab becomes active, so the
 * dialog always works on the model it was created with. It moves columns in the model itself. Hiding and editing also
 * change the header, the menus and the status bar, so it asks the window to do them.
 */
#pragma once

#include <QDialog>
#include <QPointer>

class QLabel;
class QLayout;
class QVBoxLayout;
class QPushButton;
class QTableWidget;
class QTableWidgetItem;

namespace logapp
{

class LogModel;

/**
 * @brief Lists the columns, with buttons to move and edit them and a checkbox to show or hide each one.
 *
 * Every change applies at once, so there is only a Close button. The list follows changes made elsewhere, such as a
 * dragged header, a type found while loading, or a loaded configuration.
 */
class ColumnsManagerDialog : public QDialog
{
    Q_OBJECT

public:
    /** @brief Creates the dialog for a model, which may be deleted before the dialog. */
    explicit ColumnsManagerDialog(LogModel *model, QWidget *parent = nullptr);

    /** @brief Fills the whole list from the model. */
    void Refresh();

    /** @brief Fills the rows of columns firstColumn to lastColumn, or the whole list if the column count changed. */
    void RefreshRange(int firstColumn, int lastColumn);

    /** @brief Moves the selected column up. Does nothing at the top. */
    void MoveSelectedUp();

    /** @brief Moves the selected column down. Does nothing at the bottom. */
    void MoveSelectedDown();

    /** @brief Asks for the editor of the selected column, if there is a selection. */
    void EditSelected();

    /** @brief Gives the intro text the muted color of the current palette. Call it after the theme changes. */
    void RefreshPalette();

signals:
    /** @brief The user wants to show or hide a column. The receiver changes it. */
    void columnVisibilityChangeRequested(int columnIndex, bool visible);

    /** @brief The user wants to edit a column. The receiver opens the editor. */
    void columnEditRequested(int columnIndex);

private slots:
    /** @brief Handles the Visible checkbox, the only cell that can change. */
    void OnItemChanged(QTableWidgetItem *item);

private:
    /** @brief Creates the list of columns, empty. */
    void CreateTable();

    /** @brief Creates the buttons beside the list, which act on the selected column. */
    [[nodiscard]] QLayout *CreateSideButtons();

    /** @brief Adds the line and the Close button below everything. */
    void CreateFooter(QVBoxLayout *layout);

    /** @brief Connects the buttons, the list and the model. */
    void ConnectSignals();

    void RebuildRow(int row);
    [[nodiscard]] int CurrentRow() const;

    QPointer<LogModel> mModel;
    QTableWidget *mTable = nullptr;
    QPushButton *mMoveUpButton = nullptr;
    QPushButton *mMoveDownButton = nullptr;
    QPushButton *mEditButton = nullptr;
    QPushButton *mCloseButton = nullptr;
    QLabel *mIntroLabel = nullptr;

    /** @brief Set while the list is filled, so that OnItemChanged ignores the checkboxes. */
    bool mUpdatingProgrammatically = false;
};

} // namespace logapp
