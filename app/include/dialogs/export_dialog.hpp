/**
 * @brief The dialog of File, Export Filtered Rows.
 *
 * It asks for the format and the file. ExportActions opens it and then runs the export itself.
 */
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

/** @brief Collects where and how to export. It does not write the file. */
class ExportDialog : public QDialog
{
    Q_OBJECT

public:
    struct Config
    {
        loglib::ExportFormat format = loglib::ExportFormat::JsonLines;
        QString destination;
        /** @brief Export only the selected rows. It is false if no row is selected. */
        bool selectionOnly = false;
        /** @brief Write a row with the column names, for CSV and Markdown. */
        bool includeHeaderRow = true;
        /** @brief Also write the hidden columns, for CSV and Markdown. The other formats have every field anyway. */
        bool includeHiddenColumns = false;
    };

    /**
     * @brief Creates the dialog with the choices of the last export.
     *
     * @param rowCountFiltered How many rows the filter shows.
     * @param rowCountSelected How many rows are selected.
     * @param defaultStem The name of the log, from which the proposed file name comes.
     * @param defaultDir The folder of the proposed file, where browsing starts too.
     * @param isLiveTail Whether the log is live, which the dialog then has a note about.
     */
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

    /** @brief Returns the choices. Use it after the dialog was accepted. */
    [[nodiscard]] Config Configuration() const;

    /** @brief Returns the translated name of a format, for the list and for messages. */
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

    /** @brief Says how many rows will be exported, and warns if that is a lot for the format. */
    void RefreshPreview();

    /** @brief Gives the file the extension of the selected format, if it has that of another format. Others stay. */
    void UpdateExtensionSuggestion();

    /** @brief Enables the options that apply to the selected format. */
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
