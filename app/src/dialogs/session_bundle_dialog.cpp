#include "dialogs/session_bundle_dialog.hpp"

#include "settings/remembered_state.hpp"
#include "support/user_prompts.hpp"

#include <loglib/config/session_bundle_format.hpp>

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>

namespace logapp
{

namespace
{

constexpr int MIN_ZSTD_LEVEL = 1;
constexpr int MAX_ZSTD_LEVEL = 22;
constexpr int DEFAULT_ZSTD_LEVEL = 3;
constexpr int MAX_WORKER_THREADS = 64;
constexpr int WORKER_THREAD_CAP = 8;
constexpr int DIALOG_PREFERRED_WIDTH = 560;
/// Align the advanced form with the checkbox label.
constexpr int ADVANCED_FORM_INDENT_PX = 16;

/** Uses up to WORKER_THREAD_CAP workers, and one thread on a computer with a single core. */
int DefaultWorkerThreads() noexcept
{
    const int ideal = QThread::idealThreadCount();
    if (ideal <= 1)
    {
        return 0;
    }
    return std::min(ideal, WORKER_THREAD_CAP);
}

QString BundleFileFilter()
{
    return QStringLiteral("Session bundle (*%1);;All Files (*)").arg(loglib::SESSION_BUNDLE_EXTENSION);
}

/// Append `.slvbundle` when needed, preserving empty input.
QString AppendBundleExtensionIfMissing(QString path)
{
    if (path.isEmpty())
    {
        return path;
    }
    const QString ext = QString::fromLatin1(loglib::SESSION_BUNDLE_EXTENSION);
    if (!path.endsWith(ext, Qt::CaseInsensitive))
    {
        path.append(ext);
    }
    return path;
}

/** A saved number, or the default if the number is out of range. */
int InRangeOr(int saved, int lowest, int highest, int defaultValue)
{
    return saved >= lowest && saved <= highest ? saved : defaultValue;
}

} // namespace

SessionBundleDialog::SessionBundleDialog(
    UserPrompts &prompts,
    RememberedState &remembered,
    std::size_t rowCount,
    const QString &defaultStem,
    QString defaultDir,
    bool isLiveTail,
    QWidget *parent
)
    : QDialog(parent), mPrompts(prompts), mRemembered(remembered), mDefaultDir(std::move(defaultDir))
{
    setWindowTitle(tr("Export Session Bundle"));
    setModal(true);

    auto *form = new QFormLayout;
    auto *destinationRow = new QHBoxLayout;
    mDestinationEdit = new QLineEdit(this);
    mDestinationEdit->setToolTip(
        tr("Destination file. The .slvbundle extension is appended automatically if missing.")
    );
    mBrowseButton = new QPushButton(tr("&Browse\u2026"), this);
    connect(mBrowseButton, &QPushButton::clicked, this, &SessionBundleDialog::OnBrowseClicked);
    destinationRow->addWidget(mDestinationEdit, 1);
    destinationRow->addWidget(mBrowseButton);
    auto *destinationLabel = new QLabel(tr("&Destination:"), this);
    destinationLabel->setBuddy(mDestinationEdit);
    form->addRow(destinationLabel, destinationRow);

    // Seed the destination with `<default-dir>/<stem>.slvbundle`.
    const RememberedState::BundleChoices saved = mRemembered.LoadBundleChoices({
        .compressionLevel = DEFAULT_ZSTD_LEVEL,
        .workerThreads = DefaultWorkerThreads(),
        .folder = mDefaultDir,
    });
    const QString seedName =
        QStringLiteral("%1%2").arg(defaultStem, QString::fromLatin1(loglib::SESSION_BUNDLE_EXTENSION));
    mDestinationEdit->setText(QDir(saved.folder).filePath(seedName));

    mPreviewLabel = new QLabel(this);
    mPreviewLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mPreviewLabel->setText(tr("Exports %L1 rows with the current filter, sort, anchors, and highlight rules.")
                               .arg(static_cast<qulonglong>(rowCount)));
    mPreviewLabel->setWordWrap(true);
    form->addRow(mPreviewLabel);

    mLiveTailNote = new QLabel(this);
    mLiveTailNote->setText(
        tr("The stream stands still during the export. Lines that arrive meanwhile are not in the bundle.")
    );
    mLiveTailNote->setObjectName(QStringLiteral("bundleLiveTailNote"));
    mLiveTailNote->setWordWrap(true);
    mLiveTailNote->setVisible(isLiveTail);
    form->addRow(mLiveTailNote);

    // A sibling container collapses without `QGroupBox` title padding.
    mAdvancedToggle = new QCheckBox(tr("&Advanced options"), this);
    mAdvancedToggle->setChecked(false);

    mAdvancedContainer = new QWidget(this);
    auto *advancedForm = new QFormLayout(mAdvancedContainer);
    // Visually nest the form under the disclosure checkbox.
    advancedForm->setContentsMargins(ADVANCED_FORM_INDENT_PX, 0, 0, 0);

    mCompressionLevelSpin = new QSpinBox(mAdvancedContainer);
    mCompressionLevelSpin->setRange(MIN_ZSTD_LEVEL, MAX_ZSTD_LEVEL);
    mCompressionLevelSpin->setValue(
        InRangeOr(saved.compressionLevel, MIN_ZSTD_LEVEL, MAX_ZSTD_LEVEL, DEFAULT_ZSTD_LEVEL)
    );
    mCompressionLevelSpin->setToolTip(
        tr("zstd compression level. 1 = fastest / worst compression, 22 = slowest / best. "
           "3 matches zstd's balanced default and is a good choice for interactive sharing.")
    );
    advancedForm->addRow(tr("Compression &level:"), mCompressionLevelSpin);

    mWorkersSpin = new QSpinBox(mAdvancedContainer);
    mWorkersSpin->setRange(0, MAX_WORKER_THREADS);
    mWorkersSpin->setSpecialValueText(tr("Single-threaded"));
    mWorkersSpin->setValue(InRangeOr(saved.workerThreads, 0, MAX_WORKER_THREADS, DefaultWorkerThreads()));
    mWorkersSpin->setToolTip(
        tr("zstd worker threads for the single bundle frame. "
           "Single-threaded compresses on one thread; positive values enable zstd multi-threading.")
    );
    advancedForm->addRow(tr("&Worker threads:"), mWorkersSpin);

    mAdvancedContainer->setVisible(false);

    connect(mAdvancedToggle, &QCheckBox::toggled, this, [this](bool checked) {
        mAdvancedContainer->setVisible(checked);
        // Refresh the height immediately while preserving user-set width.
        if (auto *lay = layout())
        {
            lay->activate();
        }
        resize(width(), sizeHint().height());
    });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Export"));
    connect(buttons, &QDialogButtonBox::accepted, this, &SessionBundleDialog::OnAccept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(mAdvancedToggle);
    layout->addWidget(mAdvancedContainer);
    layout->addWidget(buttons);

    resize(DIALOG_PREFERRED_WIDTH, sizeHint().height());
}

SessionBundleDialog::Config SessionBundleDialog::Configuration() const
{
    Config cfg;
    cfg.destination = AppendBundleExtensionIfMissing(mDestinationEdit->text().trimmed());
    cfg.compressionLevel = mCompressionLevelSpin->value();
    // The spin box shows zero as single-threaded, which the bundle writer asks for with a negative number.
    cfg.totalWorkers = mWorkersSpin->value() == 0 ? -1 : mWorkersSpin->value();
    return cfg;
}

void SessionBundleDialog::OnBrowseClicked()
{
    const QString seed = mDestinationEdit->text().trimmed();
    const QString startPath =
        seed.isEmpty()
            ? QDir(mDefaultDir)
                  .filePath(QStringLiteral("session%1").arg(QString::fromLatin1(loglib::SESSION_BUNDLE_EXTENSION)))
            : seed;
    // `OnAccept` handles overwrite confirmation for all paths.
    const QString chosen = mPrompts.ChooseFileToSave(
        this,
        {
            .title = tr("Export Session Bundle"),
            .folder = startPath,
            .filter = BundleFileFilter(),
            .confirmOverwrite = false,
        }
    );
    if (chosen.isEmpty())
    {
        return;
    }
    mDestinationEdit->setText(AppendBundleExtensionIfMissing(chosen));
}

void SessionBundleDialog::OnAccept()
{
    // Validate before appending the extension.
    const QString trimmed = mDestinationEdit->text().trimmed();
    if (trimmed.isEmpty())
    {
        mPrompts.Show(
            this, UserPrompts::Severity::Warning, tr("Export Session Bundle"), tr("Please choose a destination file.")
        );
        return;
    }
    const QString dest = AppendBundleExtensionIfMissing(trimmed);
    // Confirm both browsed and manually entered destinations here.
    const QFileInfo destInfo(dest);
    if (destInfo.exists())
    {
        const UserPrompts::Answer answer = mPrompts.Ask(
            this,
            {
                .title = tr("Overwrite File?"),
                .text = tr("'%1' already exists. Overwrite?").arg(destInfo.fileName()),
                .accept = tr("Overwrite"),
            }
        );
        if (answer != UserPrompts::Answer::Accept)
        {
            return;
        }
    }

    mRemembered.SaveBundleChoices({
        .compressionLevel = mCompressionLevelSpin->value(),
        .workerThreads = mWorkersSpin->value(),
        .folder = destInfo.absolutePath(),
    });

    mDestinationEdit->setText(dest);
    accept();
}

} // namespace logapp
