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

/// Modeless editor for the merged regex-template catalog. Shows a
/// list of every built-in + user template alongside an inline form
/// for the selected entry's fields (`name`, `pattern`, `sampleLines`,
/// `autoDetect`, `priority`, `description`). Built-ins are
/// read-only — the `Duplicate` button is the path to customise
/// them — while user templates can be created, edited, validated,
/// saved, and deleted in place.
///
/// Opened from `MainWindow` via `Settings -> Regex templates...`.
/// Constructed lazily; deleted-on-close is intentionally **not**
/// set so selection and half-typed edits survive close/reopen
/// (mirrors `PreferencesEditor`).
///
/// Built programmatically (not from a `.ui` file): the layout is
/// small and the built-in vs user enablement logic is awkward in
/// static XML.
class RegexTemplatesEditor : public QWidget
{
    Q_OBJECT

public:
    /** @param templates The templates that the editor reads and writes. Not owned, and must outlive the widget. */
    RegexTemplatesEditor(RegexTemplateRegistry &templates, UserPrompts &prompts, QWidget *parent = nullptr);

    /** @brief Sets the font of the expressions and the sample lines. */
    void SetLogFont(const QFont &font);

    /// Repopulate the list after an external `registry->Reload()`
    /// or a `templatesChanged()` signal. Preserves the current
    /// selection by name if the entry still exists.
    void RefreshList();

protected:
    /// Warn before discarding unsaved edits when the user closes
    /// via Esc / X / Alt+F4.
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
    /// Build the list row label. Includes `(user)` / `(manual only)`
    /// badges so the source is visible without opening the form.
    [[nodiscard]] static QString FormatListLabel(const QString &name, bool fromUser, bool autoDetect);

    /// Populate the form from the registry entry @p name. An empty
    /// name clears the form (e.g. after Delete or in "New template"
    /// mode). Controls are disabled for built-ins and enabled for
    /// user entries and new drafts.
    void LoadIntoForm(const QString &name);

    /** @brief Puts all of a template but its name into the fields. */
    void FillFields(const loglib::RegexTemplate &shown);

    /** @brief Lets the user change the fields, or only read them. */
    void SetFieldsEditable(bool editable);

    /// Read the form's current state as a `RegexTemplate`. Throws
    /// on malformed input (empty name, etc.) so callers can surface
    /// a status message instead of writing garbage.
    [[nodiscard]] loglib::RegexTemplate GatherForm() const;

    /// Mark the form dirty; enables Save / Revert. Idempotent;
    /// called by every field's change signal.
    void MarkDirty();
    void MarkClean();

    /// Show a transient status message at the bottom of the dialog
    /// (auto-clears after a few seconds).
    void ShowStatus(const QString &message, bool isError = false);

    /// True iff the current form is editable — a user template is
    /// selected or a new draft is being authored. Built-ins are
    /// read-only.
    [[nodiscard]] bool IsCurrentEditable() const;

    /// Keep the header-anchor field usable only when the current
    /// template is editable and its continuation mode uses it.
    void SyncHeaderAnchorEnabled();

    /// Prompt "discard unsaved edits?" and return true to proceed.
    /// Returns true immediately when there are no unsaved edits.
    [[nodiscard]] bool ConfirmDiscardEdits();

    UserPrompts &mPrompts;
    RegexTemplateRegistry *mRegistry;

    QListWidget *mListWidget = nullptr;

    QLineEdit *mNameEdit = nullptr;
    QPlainTextEdit *mPatternEdit = nullptr;
    QPlainTextEdit *mSampleLinesEdit = nullptr;
    QCheckBox *mAutoDetectCheck = nullptr;
    QSpinBox *mPrioritySpin = nullptr;
    /// Controls how continuation lines join the previous record.
    QComboBox *mContinuationModeCombo = nullptr;
    /// Optional record-header pattern for `UntilNextHeader` mode.
    QLineEdit *mHeaderAnchorEdit = nullptr;
    /// Multi-line so descriptions can hold a paragraph covering
    /// the format and an optional upstream attribution.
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

    /// Selected entry's name. Empty in "New template..." mode
    /// (no list row backs it).
    QString mCurrentName;

    /// True when authoring an unsaved new template (no list row
    /// backs it). Controls Save's create-vs-overwrite semantics
    /// and the close-without-saving confirmation.
    bool mIsNewDraft = false;

    /// True when the form has unsaved edits relative to the loaded
    /// template. Drives Save / Revert enablement and the close
    /// confirmation.
    bool mDirty = false;

    /// Re-entrancy guard: programmatic form fills via
    /// `LoadIntoForm` must not be misread as user edits by field
    /// change signals.
    bool mSuppressDirtySignals = false;

    bool mSizedToContent = false;
};

} // namespace logapp
