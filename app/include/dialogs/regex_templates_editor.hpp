/**
 * @brief The window in which the user manages the regular expressions that read log formats.
 *
 * The templates belong to RegexTemplateRegistry. MainWindow opens the window from the Settings menu.
 */
#pragma once

#include "loglib/parse/regex_templates.hpp"

#include <QFont>
#include <QWidget>

class QCheckBox;
class QCloseEvent;
class QComboBox;
class QFormLayout;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTimer;

namespace logapp
{

class RegexTemplateRegistry;
class UserPrompts;

/**
 * @brief Lists the templates of the program and of the user, and edits one of them.
 *
 * The templates of the program can only be read. Duplicate makes a copy that the user can change. The window is not
 * deleted when it is closed, so the selection is still there when it is opened again.
 */
class RegexTemplatesEditor : public QWidget
{
    Q_OBJECT

public:
    /** @brief Creates the window. The templates that it reads and writes are not owned and must outlive it. */
    RegexTemplatesEditor(RegexTemplateRegistry &templates, UserPrompts &prompts, QWidget *parent = nullptr);

    /** @brief Sets the font of the expressions and the sample lines. */
    void SetLogFont(const QFont &font);

    /** @brief Fills the list again and keeps the selection by name. */
    void RefreshList();

protected:
    /** @brief Asks before unsaved changes are lost. */
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    /** @brief Creates the buttons above the list, which act on the list and on the folder of templates. */
    [[nodiscard]] QHBoxLayout *CreateTopBar();

    void CreateList(QWidget *parent);

    /** @brief Creates the fields of the selected template, with the buttons for them below. */
    [[nodiscard]] QWidget *CreateFormPane(QWidget *parent);

    /** @brief Adds the rows for the name and the source. */
    void AddIdentityRows(QFormLayout *formLayout);

    /** @brief Adds the rows for the pattern, the sample lines and the part in auto-detection. */
    void AddPatternRows(QFormLayout *formLayout);

    /** @brief Adds the rows for records of several lines. */
    void AddContinuationRows(QFormLayout *formLayout);

    void AddDescriptionRow(QFormLayout *formLayout);

    /** @brief Creates the line below the form, with the messages and the button that closes. */
    [[nodiscard]] QHBoxLayout *CreateStatusBar();

    /** @brief Connects the buttons and fields, after all of them exist and have their first values. */
    void ConnectSignals();

    /** @brief Makes the list as wide as its longest name, up to a share of the dialog. */
    void FitListWidth();

private slots:
    void OnSelectionChanged();
    void OnFieldEdited();
    void OnNewClicked();
    void OnDuplicateClicked();
    void OnSaveClicked();
    void OnRevertClicked();
    void OnDeleteClicked();
    void OnValidateClicked();
    void OnOpenFolderClicked();
    void OnReloadClicked();

private:
    /**
     * @brief The text of a list entry, which says whether the template is of the user and whether it is left out of
     * auto-detection.
     */
    [[nodiscard]] static QString FormatListLabel(const QString &name, bool fromUser, bool autoDetect);

    /** @brief Shows a template in the fields. An empty name empties them. */
    void LoadIntoForm(const QString &name);

    /** @brief Puts all of a template but its name into the fields. */
    void FillFields(const loglib::RegexTemplate &shown);

    /** @brief Lets the user change the fields, or only read them. */
    void SetFieldsEditable(bool editable);

    /**
     * @brief Returns the template that the fields describe. Its name can still be empty.
     *
     * @throws std::runtime_error If the pattern is empty.
     */
    [[nodiscard]] loglib::RegexTemplate GatherForm() const;

    /** @brief Records that there are unsaved changes, or that there are none. */
    void MarkDirty();
    void MarkClean();

    /** @brief Shows a message below the form. A message that is no error goes away after a few seconds. */
    void ShowStatus(const QString &message, bool isError = false);

    /** @brief Whether the fields can be changed: a template of the user is selected, or a new one is being written. */
    [[nodiscard]] bool IsCurrentEditable() const;

    /** @brief Enables the field for the start of a record only if it can be changed and the mode uses it. */
    void SyncHeaderAnchorEnabled();

    /** @brief Asks whether unsaved changes may be lost, and returns true to go on. It does not ask if there are none.
     */
    [[nodiscard]] bool ConfirmDiscardEdits();

    UserPrompts &mPrompts;
    RegexTemplateRegistry *mRegistry;

    QListWidget *mListWidget = nullptr;

    QLineEdit *mNameEdit = nullptr;
    QPlainTextEdit *mPatternEdit = nullptr;
    QPlainTextEdit *mSampleLinesEdit = nullptr;
    QCheckBox *mAutoDetectCheck = nullptr;
    QSpinBox *mPrioritySpin = nullptr;
    /** @brief How a line that continues a record is recognized. */
    QComboBox *mContinuationModeCombo = nullptr;
    /** @brief The pattern for the first line of a record, for the mode that needs one. */
    QLineEdit *mHeaderAnchorEdit = nullptr;
    /** @brief Takes several lines, for a description of the format and its origin. */
    QPlainTextEdit *mDescriptionEdit = nullptr;
    QLabel *mSourceLabel = nullptr;

    QPushButton *mNewButton = nullptr;
    QPushButton *mDuplicateButton = nullptr;
    QPushButton *mSaveButton = nullptr;
    QPushButton *mRevertButton = nullptr;
    QPushButton *mDeleteButton = nullptr;
    QPushButton *mValidateButton = nullptr;
    QPushButton *mOpenFolderButton = nullptr;
    QPushButton *mReloadButton = nullptr;

    QLabel *mStatusLabel = nullptr;
    QTimer *mStatusClearTimer = nullptr;

    /** @brief The name of the selected template, or empty for a new one. */
    QString mCurrentName;

    /** @brief Whether the fields hold a new template that was not saved yet. */
    bool mIsNewDraft = false;

    /** @brief Whether the fields differ from the saved template. */
    bool mDirty = false;

    /** @brief Set while the editor fills the fields itself, so that this does not count as a change by the user. */
    bool mSuppressDirtySignals = false;

    bool mSizedToContent = false;
};

} // namespace logapp
