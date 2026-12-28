#include "dialogs/export_dialog.hpp"

#include "settings/remembered_state.hpp"
#include "support/user_prompts.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPushButton>
#include <QVBoxLayout>

#include <array>
#include <utility>

namespace
{

/// Soft warning threshold: Markdown renderers slow down badly
/// past this many rows.
constexpr std::size_t MARKDOWN_SOFT_WARNING_ROWS = 10000;

using loglib::ExportFormat;

/// Per-format catalogue entry. Labels are translated here so the
/// dialog, completion toast, and file-dialog filter share `tr()`.
/// Extensions come from `loglib::FileExtension`.
struct FormatEntry
{
    ExportFormat format = ExportFormat::JsonLines;
    QString label;      // "JSON Lines"
    QString extension;  // "jsonl" (no leading dot)
    QString fileFilter; // "JSON Lines (*.jsonl);;All Files (*)"
};

/// Wide enough to show the folder and the file name of a typical path.
constexpr int DESTINATION_MIN_WIDTH_PX = 420;

std::array<FormatEntry, 4> BuildFormatEntries()
{
    constexpr std::array<ExportFormat, 4> ORDER = {
        ExportFormat::JsonLines,
        ExportFormat::Csv,
        ExportFormat::RawLines,
        ExportFormat::Markdown,
    };
    std::array<FormatEntry, 4> entries;
    for (std::size_t i = 0; i < ORDER.size(); ++i)
    {
        const auto fmt = ORDER[i];
        const QString label = ExportDialog::FormatLabel(fmt);
        const std::string_view extension = loglib::FileExtension(fmt);
        const QString ext = QString::fromLatin1(extension.data(), static_cast<qsizetype>(extension.size()));
        entries[i] = FormatEntry{
            .format = fmt,
            .label = label,
            .extension = ext,
            .fileFilter = QStringLiteral("%1 (*.%2);;All Files (*)").arg(label, ext),
        };
    }
    return entries;
}

const std::array<FormatEntry, 4> &FormatEntries()
{
    static const std::array<FormatEntry, 4> ENTRIES = BuildFormatEntries();
    return ENTRIES;
}

const FormatEntry &EntryFor(ExportFormat format)
{
    for (const auto &entry : FormatEntries())
    {
        if (entry.format == format)
        {
            return entry;
        }
    }
    return FormatEntries().front();
}

bool StripKnownExtension(QString &path)
{
    for (const auto &entry : FormatEntries())
    {
        const QString suffix = QStringLiteral(".") + entry.extension;
        if (path.endsWith(suffix, Qt::CaseInsensitive))
        {
            path.chop(suffix.size());
            return true;
        }
    }
    return false;
}

/** Gives a label the color of muted text. It asks the program, because the label may still have the old color. */
void UseMutedColor(QLabel *label)
{
    const QColor muted = QApplication::palette().color(QPalette::PlaceholderText);
    // Setting a palette sends the event that this answers, so stop when the color is right.
    if (label->palette().color(label->foregroundRole()) == muted)
    {
        return;
    }
    QPalette palette = label->palette();
    palette.setColor(label->foregroundRole(), muted);
    label->setPalette(palette);
}

void ShowAsNote(QLabel *label)
{
    QFont font = label->font();
    font.setItalic(true);
    label->setFont(font);
    UseMutedColor(label);
}

} // namespace

QString ExportDialog::FormatLabel(loglib::ExportFormat format)
{
    switch (format)
    {
    case loglib::ExportFormat::JsonLines:
        return tr("JSON Lines");
    case loglib::ExportFormat::Csv:
        return tr("CSV");
    case loglib::ExportFormat::RawLines:
        return tr("Source snapshot");
    case loglib::ExportFormat::Markdown:
        return tr("Markdown table");
    }
    return tr("JSON Lines");
}

ExportDialog::ExportDialog(
    UserPrompts &prompts,
    std::size_t rowCountFiltered,
    std::size_t rowCountSelected,
    QString defaultStem,
    QString defaultDir,
    bool isLiveTail,
    QWidget *parent
)
    : QDialog(parent),
      mPrompts(prompts),
      mRowCountFiltered(rowCountFiltered),
      mRowCountSelected(rowCountSelected),
      mDefaultDir(std::move(defaultDir))
{
    setWindowTitle(tr("Export Filtered Rows"));
    setWindowModality(Qt::WindowModal);

    auto *layout = new QVBoxLayout(this);

    // Form: destination + format
    auto *form = new QFormLayout;
    layout->addLayout(form);

    mFormatCombo = new QComboBox(this);
    const remembered::ExportChoices saved = remembered::LoadExportChoices(
        {.format = static_cast<int>(ExportFormat::JsonLines), .includeHeader = true, .includeHidden = false}
    );
    int selectedIndex = 0;
    const auto &entries = FormatEntries();
    for (size_t i = 0; i < entries.size(); ++i)
    {
        const auto &entry = entries[i];
        // Combo entry reads "JSON Lines (*.jsonl)" -- shows the
        // suggested extension before the user opens Browse.
        const QString displayLabel = QStringLiteral("%1 (*.%2)").arg(entry.label, entry.extension);
        mFormatCombo->addItem(displayLabel, static_cast<int>(entry.format));
        if (static_cast<int>(entry.format) == saved.format)
        {
            selectedIndex = static_cast<int>(i);
        }
    }
    mFormatCombo->setCurrentIndex(selectedIndex);
    form->addRow(tr("&Format:"), mFormatCombo);

    // Destination path row: line edit + browse button
    auto *destRow = new QHBoxLayout;
    mDestinationEdit = new QLineEdit(this);
    if (defaultStem.isEmpty())
    {
        defaultStem = QStringLiteral("export");
    }
    else
    {
        // The stem and the directory come from the source log, so without
        // a suffix the default could name the log itself.
        defaultStem += QStringLiteral("-export");
    }
    const auto &initialEntry = EntryFor(static_cast<ExportFormat>(mFormatCombo->currentData().toInt()));
    QString initialPath = mDefaultDir;
    if (!initialPath.isEmpty() && !initialPath.endsWith(QDir::separator()) && !initialPath.endsWith(QLatin1Char('/')))
    {
        initialPath += QDir::separator();
    }
    initialPath += defaultStem + QStringLiteral(".") + initialEntry.extension;
    mDestinationEdit->setText(QDir::toNativeSeparators(initialPath));
    mDestinationEdit->setMinimumWidth(DESTINATION_MIN_WIDTH_PX);
    destRow->addWidget(mDestinationEdit);
    mBrowseButton = new QPushButton(tr("&Browse\u2026"), this);
    destRow->addWidget(mBrowseButton);
    // A layout field gives the form no buddy, so the label needs one to turn & into a mnemonic.
    auto *destinationLabel = new QLabel(tr("&Destination:"), this);
    destinationLabel->setBuddy(mDestinationEdit);
    form->addRow(destinationLabel, destRow);

    // Options
    auto *optionsLayout = new QVBoxLayout;
    layout->addLayout(optionsLayout);

    mSelectionOnly = new QCheckBox(tr("Export selection only"), this);
    mSelectionOnly->setChecked(false);
    if (rowCountSelected == 0)
    {
        mSelectionOnly->setEnabled(false);
        mSelectionOnly->setToolTip(tr("No rows are currently selected."));
    }
    optionsLayout->addWidget(mSelectionOnly);

    mIncludeHeader = new QCheckBox(tr("Include header row"), this);
    mIncludeHeader->setChecked(saved.includeHeader);
    mIncludeHeader->setToolTip(tr("Applies to CSV and Markdown output."));
    optionsLayout->addWidget(mIncludeHeader);

    mIncludeHidden = new QCheckBox(tr("Include hidden columns"), this);
    mIncludeHidden->setChecked(saved.includeHidden);
    mIncludeHidden->setToolTip(
        tr("By default, CSV and Markdown emit only visible columns. JSON Lines "
           "and Snapshot always include everything.")
    );
    optionsLayout->addWidget(mIncludeHidden);

    // Preview label
    mPreviewLabel = new QLabel(this);
    mPreviewLabel->setObjectName(QStringLiteral("exportPreviewLabel"));
    mPreviewLabel->setWordWrap(true);
    layout->addWidget(mPreviewLabel);

    mRowSizeWarning = new QLabel(this);
    mRowSizeWarning->setObjectName(QStringLiteral("exportRowSizeWarning"));
    mRowSizeWarning->setWordWrap(true);
    ShowAsNote(mRowSizeWarning);
    mRowSizeWarning->setVisible(false);
    layout->addWidget(mRowSizeWarning);

    // Live-tail exports require Stop, not Pause: a paused sink
    // still buffers producer batches that would flush on resume
    // and race the export worker's `LogTable` read.
    mLiveTailNote = new QLabel(
        tr("Note: live-tail streaming must be stopped (Ctrl+Shift+X) before an "
           "export can start. The exported view is a snapshot of the currently "
           "visible rows."),
        this
    );
    mLiveTailNote->setWordWrap(true);
    mLiveTailNote->setObjectName(QStringLiteral("exportLiveTailNote"));
    ShowAsNote(mLiveTailNote);
    mLiveTailNote->setVisible(isLiveTail);
    layout->addWidget(mLiveTailNote);

    // Buttons
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("&Export"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &ExportDialog::OnAccept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    connect(mFormatCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ExportDialog::OnFormatChanged);
    connect(mBrowseButton, &QPushButton::clicked, this, &ExportDialog::OnBrowseClicked);
    connect(mSelectionOnly, &QCheckBox::toggled, this, &ExportDialog::OnSelectionToggled);

    UpdateOptionVisibility();
    RefreshPreview();
}

void ExportDialog::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    // The event can arrive before the constructor has created the notes.
    if (event->type() == QEvent::PaletteChange && mRowSizeWarning != nullptr && mLiveTailNote != nullptr)
    {
        UseMutedColor(mRowSizeWarning);
        UseMutedColor(mLiveTailNote);
    }
}

ExportDialog::Config ExportDialog::Configuration() const
{
    Config cfg;
    cfg.format = static_cast<ExportFormat>(mFormatCombo->currentData().toInt());
    // Trim whitespace so the returned path matches what `OnAccept`
    // validated. Otherwise a trailing space silently addresses a
    // different (unvalidated) path on POSIX and gets normalised
    // away by the Windows shell.
    cfg.destination = mDestinationEdit->text().trimmed();
    cfg.selectionOnly = mSelectionOnly->isEnabled() && mSelectionOnly->isChecked();
    cfg.includeHeaderRow = mIncludeHeader->isChecked();
    cfg.includeHiddenColumns = mIncludeHidden->isChecked();
    return cfg;
}

void ExportDialog::OnFormatChanged()
{
    UpdateExtensionSuggestion();
    UpdateOptionVisibility();
    RefreshPreview();
}

void ExportDialog::OnSelectionToggled()
{
    RefreshPreview();
}

void ExportDialog::OnBrowseClicked()
{
    const auto &entry = EntryFor(static_cast<ExportFormat>(mFormatCombo->currentData().toInt()));
    QString start = mDestinationEdit->text();
    if (start.isEmpty())
    {
        start = mDefaultDir;
    }
    // OnAccept asks before it overwrites a file, because the user can also type the name.
    const QString chosen = mPrompts.ChooseFileToSave(
        this,
        {
            .title = tr("Choose Export Destination"),
            .folder = start,
            .filter = entry.fileFilter,
            .confirmOverwrite = false,
        }
    );
    if (chosen.isEmpty())
    {
        return;
    }
    mDestinationEdit->setText(QDir::toNativeSeparators(chosen));
}

void ExportDialog::OnAccept()
{
    const auto refuse = [this](const QString &reason) {
        mPrompts.Show(this, UserPrompts::Severity::Warning, tr("Export"), reason);
    };
    QString path = mDestinationEdit->text().trimmed();
    if (path.isEmpty())
    {
        refuse(tr("Choose a destination file."));
        return;
    }
    // Auto-append the format extension only when the user typed
    // *no* suffix. Distinct from `UpdateExtensionSuggestion`,
    // which rewrites known format extensions; unknown user-typed
    // suffixes (`.txt`, `.dat`, ...) are preserved.
    const auto &entry = EntryFor(static_cast<ExportFormat>(mFormatCombo->currentData().toInt()));
    if (QFileInfo(path).suffix().isEmpty())
    {
        path += QStringLiteral(".") + entry.extension;
    }
    // Reflect the normalised path back so what the user sees
    // matches what `Configuration()` will return.
    mDestinationEdit->setText(QDir::toNativeSeparators(path));
    const QFileInfo info(path);
    if (info.isDir())
    {
        refuse(tr("The destination points to a directory."));
        return;
    }
    if (!info.absoluteDir().exists())
    {
        refuse(tr("Destination directory does not exist:\n%1").arg(info.absoluteDir().absolutePath()));
        return;
    }
    if (info.exists())
    {
        const UserPrompts::Answer answer = mPrompts.Ask(
            this,
            {
                .title = tr("Overwrite File?"),
                .text = tr("The file '%1' already exists. Overwrite it?").arg(info.fileName()),
                .accept = tr("Overwrite"),
            }
        );
        if (answer != UserPrompts::Answer::Accept)
        {
            return;
        }
    }

    // Whether only the selection is exported is not remembered, because it depends on what is selected.
    remembered::SaveExportChoices({
        .format = mFormatCombo->currentData().toInt(),
        .includeHeader = mIncludeHeader->isChecked(),
        .includeHidden = mIncludeHidden->isChecked(),
    });
    accept();
}

void ExportDialog::RefreshPreview()
{
    const std::size_t effective =
        (mSelectionOnly->isEnabled() && mSelectionOnly->isChecked()) ? mRowCountSelected : mRowCountFiltered;
    if (mSelectionOnly->isEnabled() && mSelectionOnly->isChecked())
    {
        mPreviewLabel->setText(tr("Will export %Ln rows (%L1 selected of %L2 in the current filter).",
                                  nullptr,
                                  static_cast<int>(effective))
                                   .arg(mRowCountSelected)
                                   .arg(mRowCountFiltered));
    }
    else
    {
        mPreviewLabel->setText(
            tr("Will export %Ln rows matching the current filter.", nullptr, static_cast<int>(effective))
        );
    }

    const auto format = static_cast<ExportFormat>(mFormatCombo->currentData().toInt());
    if (format == ExportFormat::Markdown && effective > MARKDOWN_SOFT_WARNING_ROWS)
    {
        mRowSizeWarning->setText(
            tr("Markdown tables larger than %L1 rows can be slow or unusable in typical Markdown renderers.")
                .arg(MARKDOWN_SOFT_WARNING_ROWS)
        );
        mRowSizeWarning->setVisible(true);
    }
    else
    {
        mRowSizeWarning->setVisible(false);
    }
}

void ExportDialog::UpdateExtensionSuggestion()
{
    QString path = mDestinationEdit->text();
    if (path.isEmpty())
    {
        return;
    }
    if (!StripKnownExtension(path))
    {
        // Unknown or missing suffix: leave the user's text alone.
        return;
    }
    const auto &entry = EntryFor(static_cast<ExportFormat>(mFormatCombo->currentData().toInt()));
    path += QStringLiteral(".") + entry.extension;
    mDestinationEdit->setText(path);
}

void ExportDialog::UpdateOptionVisibility()
{
    const auto format = static_cast<ExportFormat>(mFormatCombo->currentData().toInt());
    const bool isColumnFormat = (format == ExportFormat::Csv || format == ExportFormat::Markdown);
    mIncludeHeader->setEnabled(isColumnFormat);
    mIncludeHidden->setEnabled(isColumnFormat);
    if (!isColumnFormat)
    {
        mIncludeHeader->setToolTip(
            tr("Applies to CSV and Markdown output. JSON Lines emits all fields; Snapshot has no header.")
        );
        mIncludeHidden->setToolTip(
            tr("Applies to CSV and Markdown output. JSON Lines always includes every field; Snapshot is row-level.")
        );
    }
    else
    {
        mIncludeHeader->setToolTip(tr("Applies to CSV and Markdown output."));
        mIncludeHidden->setToolTip(tr("By default, CSV and Markdown emit only visible columns."));
    }
}
