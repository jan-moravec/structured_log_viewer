#pragma once

#include "settings/remembered_state.hpp"
#include <loglib/output/exports/row_exporter.hpp>

#include <QDialog>
#include <QString>

#include <cstddef>

class QCheckBox;
class QComboBox;
class QEvent;
class QLabel;
class QFormLayout;
class QLineEdit;
class QVBoxLayout;
class QPushButton;

namespace logapp
{

class UserPrompts;

/// Modal-per-window dialog for **File -> Export Filtered Rows...**.
///
/// Collects a destination path, an export format, and a few
/// format-specific toggles. Does NOT run the export itself; the
/// caller reads `Configuration()` after `accept()` and dispatches
/// the async worker (see `MainWindow::ExportFilteredRows`).
///
/// Built programmatically (like `NetworkStreamDialog`) because
/// format-conditional toggles are cleaner in C++ than `.ui` XML.
class ExportDialog : public QDialog
{
    Q_OBJECT

public:
    struct Config
    {
        loglib::ExportFormat format = loglib::ExportFormat::JsonLines;
        QString destination;
        /// Export selection only. Ignored (and toggle disabled)
        /// when no rows are selected.
        bool selectionOnly = false;
        /// Emit CSV / Markdown header row. Ignored by JSON /
        /// Snapshot.
        bool includeHeaderRow = true;
        /// Emit hidden columns in CSV / Markdown. JSON always
        /// includes every field; Snapshot is row-shape.
        bool includeHiddenColumns = false;
    };

    /// @p rowCountFiltered  rows in the current filter proxy (drives
    ///                      the preview label).
    /// @p rowCountSelected  rows in the current selection; zero
    ///                      disables the "selection only" toggle.
    /// @p defaultStem       filename stem used to seed the destination.
    /// @p defaultDir        starting directory for the browse dialog.
    /// @p isLiveTail        show the live-tail snapshot caveat when true.
    ExportDialog(
        UserPrompts &prompts,
        RememberedState &remembered,
        std::size_t rowCountFiltered,
        std::size_t rowCountSelected,
        QString defaultStem,
        QString defaultDir,
        bool isLiveTail,
        QWidget *parent = nullptr
    );

    /// Only meaningful after `exec()` returned `Accepted`.
    [[nodiscard]] Config Configuration() const;

    /**
     * @brief Returns the translated dropdown / toast label for @p format.
     */
    [[nodiscard]] static QString FormatLabel(loglib::ExportFormat format);

protected:
    /** @brief Gives the notes the colors of a new theme. */
    void changeEvent(QEvent *event) override;

private slots:
    void OnFormatChanged();
    void OnSelectionToggled();
    void OnBrowseClicked();
    void OnAccept();

private:
    /** @brief Adds the list of formats, with the format of the last export selected. */
    void CreateFormatRow(QFormLayout *form, int savedFormat);

    /** @brief Adds the path to write to, with a button that browses. The stem names the source. */
    void CreateDestinationRow(QFormLayout *form, QString defaultStem);

    /** @brief Adds the check boxes, as they were left. */
    void CreateOptions(QVBoxLayout *layout, const RememberedState::ExportChoices &saved);

    /** @brief Adds the count of rows and the notes below it. */
    void CreateNotes(QVBoxLayout *layout, bool isLiveTail);

    /// Rebuild the row-count preview label.
    void RefreshPreview();

    /// Swap the destination extension to match the selected
    /// format, but only if the current path ends in a *known*
    /// format extension (so a hand-typed `.txt` is preserved).
    void UpdateExtensionSuggestion();

    /// Enable / disable format-specific toggles.
    void UpdateOptionVisibility();

    UserPrompts &mPrompts;
    RememberedState &mRemembered;
    std::size_t mRowCountFiltered = 0;
    std::size_t mRowCountSelected = 0;
    QString mDefaultDir;

    QComboBox *mFormatCombo = nullptr;
    QLineEdit *mDestinationEdit = nullptr;
    QPushButton *mBrowseButton = nullptr;
    QCheckBox *mSelectionOnly = nullptr;
    QCheckBox *mIncludeHeader = nullptr;
    QCheckBox *mIncludeHidden = nullptr;
    QLabel *mPreviewLabel = nullptr;
    QLabel *mLiveTailNote = nullptr;
    QLabel *mRowSizeWarning = nullptr;
};

} // namespace logapp
