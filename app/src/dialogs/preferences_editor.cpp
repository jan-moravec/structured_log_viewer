#include "dialogs/preferences_editor.hpp"

#include "dialogs/log_font_picker.hpp"
#include "settings/app_settings.hpp"
#include "support/close_on_escape.hpp"
#include "support/content_window.hpp"
#include "support/user_prompts.hpp"
#include "theme/theme_control.hpp"

#include <loglib/core/stream_line_source.hpp>
#include <loglib/support/theme.hpp>

#include <QCloseEvent>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QStackedWidget>
#include <QStringList>
#include <QVBoxLayout>
#include <QVariant>

#include <algorithm>
#include <cstddef>
#include <exception>

namespace
{
constexpr int RETENTION_LINES_SPIN_SINGLE_STEP = 1000;
constexpr int THEME_STATUS_CLEAR_MS = 5000;

/** The space around the texts in the list of pages, in letters and lines. */
constexpr int PAGE_NAME_PADDING_LETTERS = 3;
constexpr double PAGE_NAME_HEIGHT_LINES = 1.8;

/** The page to open with. The dialog comes back to where the user left it while the program runs. */
int &LastPage()
{
    static int page = 0;
    return page;
}

QString DescribeThemeKind(loglib::ThemeKind kind)
{
    switch (kind)
    {
    case loglib::ThemeKind::Light:
        return PreferencesEditor::tr("light");
    case loglib::ThemeKind::Dark:
        return PreferencesEditor::tr("dark");
    }
    return QStringLiteral("?");
}
} // namespace

PreferencesEditor::PreferencesEditor(AppSettings &settings, UserPrompts &prompts, ThemeControl *theme, QWidget *parent)
    : QWidget{parent}, mSettings(settings), mPrompts(prompts), mTheme(theme)
{
    setWindowFlags(Qt::Window);
    setWindowTitle(tr("Preferences"));

    mThemeComboBox = new QComboBox(this);
    mThemeComboBox->setObjectName(QStringLiteral("themeCombo"));
    mThemeComboBox->setToolTip(
        tr("The colors and icons of the program. Auto is light or dark like the system. A theme in your themes "
           "folder replaces a built-in one with the same name.")
    );

    mThemePreviewLabel = new QLabel(this);
    mThemePreviewLabel->setObjectName(QStringLiteral("themeDescription"));
    mThemePreviewLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mThemePreviewLabel->setWordWrap(true);

    // Transient status line for Duplicate / Reload actions. Auto-
    // clears after `THEME_STATUS_CLEAR_MS`; the timer resets on
    // every `ShowThemeStatus` call to debounce rapid clicks.
    mThemeStatusLabel = new QLabel(this);
    mThemeStatusLabel->setObjectName(QStringLiteral("themeStatus"));
    mThemeStatusLabel->setWordWrap(true);
    mThemeStatusClearTimer = new QTimer(this);
    mThemeStatusClearTimer->setSingleShot(true);
    connect(mThemeStatusClearTimer, &QTimer::timeout, this, [this] { ShowThemeStatus(QString()); });

    auto *openThemesButton = new QPushButton(tr("Open Themes &Folder"), this);
    openThemesButton->setObjectName(QStringLiteral("openThemesFolderButton"));
    openThemesButton->setToolTip(tr("Show your themes folder in the file manager."));
    connect(openThemesButton, &QPushButton::clicked, this, [this]() {
        // Surface failure (unwritable AppData, no file manager
        // registered for file:// URLs, etc.) instead of silently
        // no-op'ing.
        if (!ThemeControl::RevealUserThemesDir())
        {
            ShowThemeStatus(tr("Could not open the user themes folder. The folder is at: %1")
                                .arg(ThemeControl::UserThemesDir().absolutePath()));
        }
    });

    auto *duplicateThemeButton = new QPushButton(tr("D&uplicate Active Theme"), this);
    duplicateThemeButton->setObjectName(QStringLiteral("duplicateThemeButton"));
    duplicateThemeButton->setToolTip(
        tr("Save a copy of the theme in your themes folder and show the folder, so that you can edit the copy.")
    );
    connect(duplicateThemeButton, &QPushButton::clicked, this, [this]() {
        if (mTheme == nullptr)
        {
            return;
        }
        try
        {
            const loglib::Theme &active = mTheme->Active();
            QString baseName = QString::fromStdString(active.name);
            if (baseName.isEmpty())
            {
                baseName = QStringLiteral("Theme");
            }
            // Find the first unused `-copy` suffix so repeated
            // clicks don't overwrite.
            QString candidate = baseName + QStringLiteral("-copy");
            int suffix = 2;
            while (mTheme->Load(candidate).has_value())
            {
                candidate = baseName + QStringLiteral("-copy ") + QString::number(suffix);
                ++suffix;
            }
            // `SaveUserTheme` refreshes the index; we just need to
            // re-render the combo and reveal the file for editing.
            mTheme->SaveUserTheme(candidate, active);
            RepopulateThemeCombo();
            ThemeControl::RevealUserThemesDir();
            ShowThemeStatus(tr("Saved as \"%1\". Edit the file in your themes folder, then "
                               "click \"Reload Themes\" to apply.")
                                .arg(candidate));
        }
        catch (const std::exception &ex)
        {
            mPrompts.Show(this, UserPrompts::Severity::Warning, tr("Duplicate theme"), QString::fromUtf8(ex.what()));
        }
    });

    auto *reloadThemesButton = new QPushButton(tr("&Reload Themes"), this);
    reloadThemesButton->setObjectName(QStringLiteral("reloadThemesButton"));
    reloadThemesButton->setToolTip(
        tr("Read the theme files again and apply the active theme. Use this after you edited a theme file.")
    );
    connect(reloadThemesButton, &QPushButton::clicked, this, [this]() {
        if (mTheme == nullptr)
        {
            return;
        }
        // Detect "active theme was deleted on disk" so the silent
        // coercion to Auto gets explicit feedback.
        const QString preReloadSelection = mTheme->ActiveSelection();
        mTheme->ReloadAll();
        RepopulateThemeCombo();
        RefreshThemePreview();
        const QString postReloadSelection = mTheme->ActiveSelection();
        if (!preReloadSelection.isEmpty() && postReloadSelection.isEmpty())
        {
            ShowThemeStatus(
                tr("Reloaded themes. Active theme \"%1\" is gone from disk; reverted to Auto.").arg(preReloadSelection)
            );
        }
        else
        {
            ShowThemeStatus(tr("Reloaded themes from disk."));
        }
    });

    // Wire to `activated` (not `currentIndexChanged`) so arrow-
    // key browsing doesn't trigger a full apply per intermediate
    // item.
    connect(mThemeComboBox, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (idx < 0)
        {
            return;
        }
        RememberLook();
        mSettings.SetTheme(mThemeComboBox->itemData(idx).toString());
        RefreshThemePreview();
    });

    // Keep combo + preview fresh on external theme changes (OS
    // flip while the dialog is open, etc.).
    if (mTheme != nullptr)
    {
        connect(mTheme, &ThemeControl::themeChanged, this, [this]() {
            RepopulateThemeCombo();
            RefreshThemePreview();
            RefreshLevelIconsCheckboxAvailability();
            RefreshHighContrastCheckboxAvailability();
        });
    }

    mLogFontPicker = new LogFontPicker(mTheme, this);
    connect(mLogFontPicker, &LogFontPicker::chosen, this, [this](const LogFontChoice &choice) {
        RememberLook();
        mSettings.SetLogFont(choice);
    });

    mStreamRetentionSpinBox = new QSpinBox(this);
    mStreamRetentionSpinBox->setObjectName(QStringLiteral("retentionLines"));
    mStreamNewestFirstCheckBox = new QCheckBox(tr("Show &newest lines first"), this);
    mStreamNewestFirstCheckBox->setObjectName(QStringLiteral("streamNewestFirst"));
    mStaticNewestFirstCheckBox = new QCheckBox(tr("Show &newest lines first"), this);
    mStaticNewestFirstCheckBox->setObjectName(QStringLiteral("fileNewestFirst"));
    mShowLevelIconsCheckBox = new QCheckBox(tr("Show level &icons"), this);
    mShowLevelIconsCheckBox->setObjectName(QStringLiteral("showLevelIcons"));
    connect(mShowLevelIconsCheckBox, &QCheckBox::toggled, this, [this](bool on) {
        RememberLook();
        mSettings.SetShowLevelIcons(on);
    });

    mHighContrastLevelsCheckBox = new QCheckBox(tr("High &contrast levels"), this);
    mHighContrastLevelsCheckBox->setObjectName(QStringLiteral("highContrastLevels"));
    connect(mHighContrastLevelsCheckBox, &QCheckBox::toggled, this, [this](bool on) {
        RememberLook();
        mSettings.SetHighContrastLevels(on);
    });

    mOverviewRailWidthComboBox = new QComboBox(this);
    mOverviewRailWidthComboBox->setObjectName(QStringLiteral("overviewRailWidthCombo"));
    mOverviewRailWidthComboBox->setToolTip(
        tr("The width of the strip beside the log table that shows where errors, warnings and matches are.")
    );
    mOverviewRailWidthComboBox->addItem(tr("Narrow"), static_cast<int>(OverviewRailWidthMode::Narrow));
    mOverviewRailWidthComboBox->addItem(tr("Medium"), static_cast<int>(OverviewRailWidthMode::Medium));
    mOverviewRailWidthComboBox->addItem(tr("Wide"), static_cast<int>(OverviewRailWidthMode::Wide));
    connect(mOverviewRailWidthComboBox, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (idx < 0)
        {
            return;
        }
        RememberLook();
        mSettings.SetOverviewRailWidth(
            static_cast<OverviewRailWidthMode>(mOverviewRailWidthComboBox->itemData(idx).toInt())
        );
    });

    mRestoreLastSessionCheckBox = new QCheckBox(tr("&Restore the last session at start"), this);
    mRestoreLastSessionCheckBox->setObjectName(QStringLiteral("restoreLastSession"));
    mRestoreLastSessionCheckBox->setToolTip(tr(
        "Open the tabs from last time again. This is skipped if the program is started with a file, or runs already."
    ));

    mListenAgainCheckBox = new QCheckBox(tr("&Listen again at start"), this);
    mListenAgainCheckBox->setObjectName(QStringLiteral("listenAgainAtStart"));
    mListenAgainCheckBox->setToolTip(
        tr("Restored tabs with a network stream listen on their addresses again at once. Otherwise they come back with "
           "their filters and a Start Listening button.")
    );
    // Without a restored session there is no tab that could listen.
    connect(mRestoreLastSessionCheckBox, &QCheckBox::toggled, mListenAgainCheckBox, &QWidget::setEnabled);

    mRecentSessionsMaxSpinBox = new QSpinBox(this);
    mRecentSessionsMaxSpinBox->setObjectName(QStringLiteral("maxRecentSessions"));
    mRecentSessionsMaxSpinBox->setRange(
        AppSettings::LOWEST_MAX_RECENT_SESSIONS, AppSettings::HIGHEST_MAX_RECENT_SESSIONS
    );
    mRecentSessionsMaxSpinBox->setToolTip(
        tr("How many sessions the Recent Sessions menu keeps. A new one removes the oldest.")
    );

    mStreamRetentionSpinBox->setRange(
        static_cast<int>(loglib::MIN_RETENTION_LINES), static_cast<int>(loglib::MAX_RETENTION_LINES)
    );
    mStreamRetentionSpinBox->setSingleStep(RETENTION_LINES_SPIN_SINGLE_STEP);
    mStreamRetentionSpinBox->setToolTip(
        tr("How many lines of a stream stay in the table. A new line removes the oldest. More lines need more memory.")
    );
    mStreamNewestFirstCheckBox->setToolTip(
        tr("Show new lines of a stream at the top of the table. Follow Newest then stays at the top.")
    );
    mStaticNewestFirstCheckBox->setToolTip(
        tr("Show the last line of a file at the top of the table and the first line at the bottom.")
    );

    // One page at a time, chosen in the list beside it. The buttons stay below, so they are always visible.
    mPageList = new QListWidget(this);
    mPageList->setObjectName(QStringLiteral("preferencesPages"));
    mPageList->setAccessibleName(tr("Pages"));
    mPageList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mPageList->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    mPageStack = new QStackedWidget(this);
    connect(mPageList, &QListWidget::currentRowChanged, this, [this](int row) {
        // A click beside the entries selects none.
        if (row >= 0)
        {
            mPageStack->setCurrentIndex(row);
            LastPage() = row;
        }
    });
    const auto labelFor = [](QWidget *field, const QString &text) {
        auto *const label = new QLabel(text);
        label->setBuddy(field);
        return label;
    };

    QVBoxLayout *const appearance = AddPage(tr("Appearance"));
    appearance->addWidget(labelFor(mThemeComboBox, tr("&Theme:")));
    appearance->addWidget(mThemeComboBox);
    appearance->addWidget(mThemePreviewLabel);
    auto *const themeButtons = new QHBoxLayout();
    themeButtons->addWidget(openThemesButton);
    themeButtons->addWidget(duplicateThemeButton);
    themeButtons->addWidget(reloadThemesButton);
    appearance->addLayout(themeButtons);
    appearance->addWidget(mThemeStatusLabel);
    appearance->addWidget(mLogFontPicker);
    appearance->addWidget(mShowLevelIconsCheckBox);
    appearance->addWidget(mHighContrastLevelsCheckBox);
    appearance->addWidget(labelFor(mOverviewRailWidthComboBox, tr("Overview rail &width:")));
    appearance->addWidget(mOverviewRailWidthComboBox);

    QVBoxLayout *const streaming = AddPage(tr("Streaming"));
    streaming->addWidget(labelFor(mStreamRetentionSpinBox, tr("Lines to &keep:")));
    streaming->addWidget(mStreamRetentionSpinBox);
    streaming->addWidget(mStreamNewestFirstCheckBox);

    QVBoxLayout *const files = AddPage(tr("Files"));
    files->addWidget(mStaticNewestFirstCheckBox);

    QVBoxLayout *const sessions = AddPage(tr("Sessions"));
    sessions->addWidget(mRestoreLastSessionCheckBox);
    sessions->addWidget(mListenAgainCheckBox);
    sessions->addWidget(labelFor(mRecentSessionsMaxSpinBox, tr("&Number of recent sessions:")));
    sessions->addWidget(mRecentSessionsMaxSpinBox);

    for (QVBoxLayout *const page : {appearance, streaming, files, sessions})
    {
        page->addStretch(1);
    }

    logapp::CloseOnEscape(this);

    auto *const buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    QPushButton *const okButton = buttons->button(QDialogButtonBox::Ok);
    okButton->setObjectName(QStringLiteral("preferencesOkButton"));
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        Accept();
        close();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QWidget::close);

    auto *const pages = new QHBoxLayout();
    pages->addWidget(mPageList);
    pages->addWidget(mPageStack, 1);
    auto *const layout = new QVBoxLayout(this);
    layout->addLayout(pages, 1);
    layout->addWidget(buttons);
    FitPageList();
    mPageList->setCurrentRow(std::min(LastPage(), mPageList->count() - 1));

    UpdateFields();
}

QVBoxLayout *PreferencesEditor::AddPage(const QString &name)
{
    auto *const area = new logapp::ContentScrollArea(mPageStack);
    area->setObjectName(QStringLiteral("preferencesScrollArea"));
    area->setFrameShape(QFrame::NoFrame);
    auto *const content = new QWidget(area);
    auto *const layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    area->setWidget(content);
    mPageStack->addWidget(area);
    mPageList->addItem(name);
    return layout;
}

void PreferencesEditor::FitPageList()
{
    // The list would ask for the same width whatever it contains.
    const QFontMetrics metrics = mPageList->fontMetrics();
    int widest = 0;
    for (int row = 0; row < mPageList->count(); ++row)
    {
        QListWidgetItem *const page = mPageList->item(row);
        widest = std::max(widest, metrics.horizontalAdvance(page->text()));
        page->setSizeHint(QSize(0, qRound(metrics.height() * PAGE_NAME_HEIGHT_LINES)));
    }
    mPageList->setFixedWidth(widest + (metrics.averageCharWidth() * PAGE_NAME_PADDING_LETTERS));
}

void PreferencesEditor::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    // The event can arrive before the constructor is done.
    if (event->type() == QEvent::FontChange && layout() != nullptr)
    {
        FitPageList();
    }
}

PreferencesEditor::~PreferencesEditor()
{
    RestoreLook();
}

void PreferencesEditor::RememberLook()
{
    if (!mLookBefore.has_value())
    {
        mLookBefore = Look{
            .theme = mSettings.Theme(),
            .logFont = mSettings.LogFont(),
            .showLevelIcons = mSettings.ShowLevelIcons(),
            .highContrastLevels = mSettings.HighContrastLevels(),
            .railWidth = mSettings.OverviewRailWidth(),
        };
    }
}

void PreferencesEditor::RestoreLook()
{
    if (!mLookBefore.has_value())
    {
        return;
    }
    const Look look = *mLookBefore;
    mLookBefore.reset();
    mSettings.SetTheme(look.theme);
    mSettings.SetLogFont(look.logFont);
    mSettings.SetShowLevelIcons(look.showLevelIcons);
    mSettings.SetHighContrastLevels(look.highContrastLevels);
    mSettings.SetOverviewRailWidth(look.railWidth);
}

void PreferencesEditor::Accept()
{
    mLookBefore.reset();
    mSettings.SetRetentionLines(static_cast<std::size_t>(mStreamRetentionSpinBox->value()));
    mSettings.SetStreamNewestFirst(mStreamNewestFirstCheckBox->isChecked());
    mSettings.SetFileNewestFirst(mStaticNewestFirstCheckBox->isChecked());
    mSettings.SetRestoreLastSession(mRestoreLastSessionCheckBox->isChecked());
    mSettings.SetListenAgainAtStart(mListenAgainCheckBox->isChecked());
    mSettings.SetMaxRecentSessions(mRecentSessionsMaxSpinBox->value());
}

void PreferencesEditor::UpdateFields()
{
    mStreamRetentionSpinBox->setValue(static_cast<int>(mSettings.RetentionLines()));
    mStreamNewestFirstCheckBox->setChecked(mSettings.StreamNewestFirst());
    mStaticNewestFirstCheckBox->setChecked(mSettings.FileNewestFirst());
    mRestoreLastSessionCheckBox->setChecked(mSettings.RestoreLastSession());
    mListenAgainCheckBox->setChecked(mSettings.ListenAgainAtStart());
    mListenAgainCheckBox->setEnabled(mSettings.RestoreLastSession());
    mRecentSessionsMaxSpinBox->setValue(mSettings.MaxRecentSessions());
    {
        // Filling in a value is not a change by the user.
        const QSignalBlocker iconsBlocker(mShowLevelIconsCheckBox);
        const QSignalBlocker contrastBlocker(mHighContrastLevelsCheckBox);
        mShowLevelIconsCheckBox->setChecked(mSettings.ShowLevelIcons());
        mHighContrastLevelsCheckBox->setChecked(mSettings.HighContrastLevels());
    }
    mOverviewRailWidthComboBox->setCurrentIndex(
        mOverviewRailWidthComboBox->findData(static_cast<int>(mSettings.OverviewRailWidth()))
    );
    mLogFontPicker->SetChoice(mSettings.LogFont());
    RepopulateThemeCombo();
    RefreshThemePreview();
    RefreshLevelIconsCheckboxAvailability();
    RefreshHighContrastCheckboxAvailability();
    ShowThemeStatus(QString());
}

void PreferencesEditor::RefreshLevelIconsCheckboxAvailability()
{
    const bool hasIcons = (mTheme != nullptr) && mTheme->HasLevelColumnOverride();
    mShowLevelIconsCheckBox->setEnabled(hasIcons);
    mShowLevelIconsCheckBox->setToolTip(
        hasIcons ? tr("Show colored icons instead of the level text. Copy and Find still use the text.")
                 : tr("This theme has no level icons. All built-in themes have them.")
    );
}

void PreferencesEditor::RefreshHighContrastCheckboxAvailability()
{
    const bool hasStrongColors = (mTheme != nullptr) && mTheme->HasLevelsHighContrast();
    mHighContrastLevelsCheckBox->setEnabled(hasStrongColors);
    mHighContrastLevelsCheckBox->setToolTip(
        hasStrongColors ? tr("Use strong row colors for warnings and errors, so that they stand out more.")
                        : tr("This theme has no strong level colors. All built-in themes have them.")
    );
}

void PreferencesEditor::RepopulateThemeCombo()
{
    // Block signals so the rebuild doesn't fire a spurious
    // selection-change mid-clear.
    const QSignalBlocker blocker(mThemeComboBox);
    mThemeComboBox->clear();
    // Its data is not a name, so a theme can have the same name.
    mThemeComboBox->addItem(tr("Auto (follow system)"), QString::fromLatin1(ThemeControl::AUTO_TOKEN));

    if (mTheme == nullptr)
    {
        mThemeComboBox->setCurrentIndex(0);
        return;
    }

    const QList<ThemeControl::ThemeListing> themes = mTheme->AvailableThemes();
    for (const ThemeControl::ThemeListing &t : themes)
    {
        const QString label =
            (t.fromUser ? tr("%1 (%2, your theme)") : tr("%1 (%2)")).arg(t.name, DescribeThemeKind(t.kind));
        mThemeComboBox->addItem(label, t.name);
    }

    // `ActiveSelection()` is guaranteed valid here: stale picks
    // are already coerced to Auto in `ResolveAndApplyActive`.
    const QString selection = mTheme->ActiveSelection();
    int matchIdx = 0;
    for (int i = 1; i < mThemeComboBox->count(); ++i)
    {
        if (mThemeComboBox->itemData(i).toString() == selection)
        {
            matchIdx = i;
            break;
        }
    }
    mThemeComboBox->setCurrentIndex(matchIdx);
}

void PreferencesEditor::RefreshThemePreview()
{
    if (mTheme == nullptr)
    {
        mThemePreviewLabel->clear();
        return;
    }
    const loglib::Theme &active = mTheme->Active();
    QStringList lines{tr("Active: %1 (%2)").arg(QString::fromStdString(active.name), DescribeThemeKind(active.kind))};
    const bool hasFamily = active.app.fontFamily.has_value() && !active.app.fontFamily->empty();
    const QString family = hasFamily ? QString::fromStdString(*active.app.fontFamily) : QString();
    if (hasFamily && active.app.fontSize.has_value())
    {
        lines.append(tr("Font: %1 %2 pt").arg(family).arg(*active.app.fontSize));
    }
    else if (hasFamily)
    {
        lines.append(tr("Font: %1").arg(family));
    }
    else if (active.app.fontSize.has_value())
    {
        lines.append(tr("Font size: %1 pt").arg(*active.app.fontSize));
    }
    mThemePreviewLabel->setText(lines.join(QLatin1Char('\n')));
}

void PreferencesEditor::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (!mSizedToScreen)
    {
        mSizedToScreen = true;
        logapp::FitToContent(*this);
    }
}

void PreferencesEditor::ShowThemeStatus(const QString &message)
{
    mThemeStatusLabel->setText(message);
    mThemeStatusLabel->setVisible(!message.isEmpty());
    if (message.isEmpty())
    {
        mThemeStatusClearTimer->stop();
        return;
    }
    mThemeStatusClearTimer->start(THEME_STATUS_CLEAR_MS);
}

void PreferencesEditor::closeEvent(QCloseEvent *event)
{
    RestoreLook();
    QWidget::closeEvent(event);
}
