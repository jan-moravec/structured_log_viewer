#include "dialogs/preferences_editor.hpp"

#include "dialogs/log_font_picker.hpp"
#include "settings/app_settings.hpp"
#include "support/close_on_escape.hpp"
#include "support/user_prompts.hpp"
#include "theme/theme_control.hpp"

#include <loglib/core/stream_line_source.hpp>
#include <loglib/support/theme.hpp>

#include <QApplication>
#include <QCloseEvent>
#include <QDebug>
#include <QFile>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStringList>
#include <QVBoxLayout>
#include <QVariant>

#include <algorithm>
#include <cstddef>
#include <exception>

namespace
{
constexpr int PREFERENCES_MIN_WIDTH_PX = 300;
constexpr int RETENTION_LINES_SPIN_SINGLE_STEP = 1000;
constexpr int THEME_STATUS_CLEAR_MS = 5000;
/// Largest share of the screen's available height the first show uses.
constexpr double PREFERENCES_MAX_SCREEN_HEIGHT_FRACTION = 0.9;

/// Label for the synthetic "Auto" combo entry. The entry's user
/// data carries `ThemeControl::AUTO_TOKEN` (an empty string) so a
/// real theme literally named "Auto..." still round-trips.
constexpr char THEME_AUTO_LABEL[] = "Auto (follow system)";

QString DescribeThemeKind(loglib::ThemeKind kind)
{
    switch (kind)
    {
    case loglib::ThemeKind::Light:
        return QStringLiteral("light");
    case loglib::ThemeKind::Dark:
        return QStringLiteral("dark");
    }
    return QStringLiteral("?");
}
} // namespace

PreferencesEditor::PreferencesEditor(AppSettings &settings, UserPrompts &prompts, ThemeControl *theme, QWidget *parent)
    : QWidget{parent}, mSettings(settings), mPrompts(prompts), mTheme(theme)
{
    setWindowFlags(Qt::Window);
    setWindowTitle(tr("Preferences"));
    setMinimumWidth(PREFERENCES_MIN_WIDTH_PX);

    mThemeComboBox = new QComboBox(this);
    mThemeComboBox->setObjectName(QStringLiteral("themeCombo"));
    mThemeComboBox->setToolTip(
        tr("Active theme. `Auto (follow system)` picks Light or Dark based on the OS "
           "palette. User themes live in <AppData>/themes/*.json and shadow built-ins "
           "with the same name.")
    );

    mThemePreviewLabel = new QLabel(this);
    mThemePreviewLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mThemePreviewLabel->setWordWrap(true);

    // Transient status line for Duplicate / Reload actions. Auto-
    // clears after `THEME_STATUS_CLEAR_MS`; the timer resets on
    // every `ShowThemeStatus` call to debounce rapid clicks.
    mThemeStatusLabel = new QLabel(this);
    mThemeStatusLabel->setWordWrap(true);
    mThemeStatusClearTimer = new QTimer(this);
    mThemeStatusClearTimer->setSingleShot(true);
    connect(mThemeStatusClearTimer, &QTimer::timeout, this, [this]() { mThemeStatusLabel->clear(); });

    auto *openThemesButton = new QPushButton(tr("Open Themes Folder"), this);
    openThemesButton->setToolTip(tr("Reveal the user themes folder in the OS file manager."));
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

    auto *duplicateThemeButton = new QPushButton(tr("Duplicate Active Theme"), this);
    duplicateThemeButton->setToolTip(
        tr("Copy the currently resolved theme into a new file under <AppData>/themes/ "
           "as `<active>-copy.json`, then open the user themes folder so it can be edited.")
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
                               "click \"Reload Themes from Disk\" to apply.")
                                .arg(candidate));
        }
        catch (const std::exception &ex)
        {
            mPrompts.Show(this, UserPrompts::Severity::Warning, tr("Duplicate theme"), QString::fromUtf8(ex.what()));
        }
    });

    auto *reloadThemesButton = new QPushButton(tr("Reload Themes from Disk"), this);
    reloadThemesButton->setToolTip(
        tr("Re-scan the user themes folder and the built-in themes, then re-apply the "
           "active theme. Use after editing a theme JSON file outside the app.")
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
    mStreamNewestFirstCheckBox = new QCheckBox(tr("Show newest lines first"), this);
    mStaticNewestFirstCheckBox = new QCheckBox(tr("Show newest lines first"), this);
    mShowLevelIconsCheckBox = new QCheckBox(tr("Show level icons"), this);
    // Default tooltip; `RefreshLevelIconsCheckboxAvailability`
    // swaps in a disabled-state explanation when the theme has no
    // `levelColumnOverride`.
    mShowLevelIconsCheckBox->setToolTip(
        tr("When enabled, the level column renders themed glyphs inside a colored pill instead of "
           "the plain level text. Themes opt in by shipping a `levelColumnOverride` block; every "
           "built-in theme does. The raw level text is still available for copy and Find searches.")
    );
    connect(mShowLevelIconsCheckBox, &QCheckBox::toggled, this, [this](bool on) {
        RememberLook();
        mSettings.SetShowLevelIcons(on);
    });

    mHighContrastLevelsCheckBox = new QCheckBox(tr("High contrast levels"), this);
    // Default tooltip; `RefreshHighContrastCheckboxAvailability`
    // swaps in the disabled-state variant when the theme has no
    // `levelsHighContrast` block.
    mHighContrastLevelsCheckBox->setToolTip(
        tr("When enabled, the level row backgrounds use the theme's loud `levelsHighContrast` colors "
           "instead of the subtle defaults. Useful for triage screens where Warn/Error/Fatal rows need "
           "to jump out. Themes opt in by shipping a `levelsHighContrast` block; every built-in does.")
    );
    connect(mHighContrastLevelsCheckBox, &QCheckBox::toggled, this, [this](bool on) {
        RememberLook();
        mSettings.SetHighContrastLevels(on);
    });

    mOverviewRailWidthComboBox = new QComboBox(this);
    mOverviewRailWidthComboBox->setObjectName(QStringLiteral("overviewRailWidthCombo"));
    mOverviewRailWidthComboBox->setToolTip(
        tr("Width of the overview rail next to the log table. All sizes scale with the system "
           "scrollbar / DPI; Narrow is the compact strip, Medium is the default, Wide maximizes "
           "severity-band readability.")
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

    mRestoreLastSessionCheckBox = new QCheckBox(tr("Restore last session on launch"), this);
    mRestoreLastSessionCheckBox->setToolTip(
        tr("When enabled, the most recent auto-saved session is reopened automatically on startup. "
           "Only applies to the primary instance on first launch with no command-line files.")
    );

    mListenAgainCheckBox = new QCheckBox(tr("Listen again at start"), this);
    mListenAgainCheckBox->setObjectName(QStringLiteral("listenAgainAtStart"));
    mListenAgainCheckBox->setToolTip(
        tr("When enabled, the restored tabs of network streams listen on their addresses again at once. "
           "Otherwise, they come back with their filters and a Start Listening button.")
    );
    // Without a restored session there is no tab that could listen.
    connect(mRestoreLastSessionCheckBox, &QCheckBox::toggled, mListenAgainCheckBox, &QWidget::setEnabled);

    mRecentSessionsMaxSpinBox = new QSpinBox(this);
    mRecentSessionsMaxSpinBox->setRange(
        AppSettings::LOWEST_MAX_RECENT_SESSIONS, AppSettings::HIGHEST_MAX_RECENT_SESSIONS
    );
    mRecentSessionsMaxSpinBox->setToolTip(
        tr("Maximum number of entries kept in the Recent Sessions submenu. Older entries are evicted "
           "automatically as new sessions are saved.")
    );

    mStreamRetentionSpinBox->setRange(
        static_cast<int>(loglib::MIN_RETENTION_LINES), static_cast<int>(loglib::MAX_RETENTION_LINES)
    );
    mStreamRetentionSpinBox->setSingleStep(RETENTION_LINES_SPIN_SINGLE_STEP);
    mStreamRetentionSpinBox->setToolTip(
        tr("Maximum number of streamed lines kept in memory. Oldest lines are dropped when the cap "
           "is reached. Higher values use more memory.")
    );
    mStreamNewestFirstCheckBox->setToolTip(
        tr("When enabled, new lines appear at the top of the stream view (oldest at the bottom). "
           "Follow Newest then keeps the top of the view pinned to the most recent line.")
    );
    mStaticNewestFirstCheckBox->setToolTip(
        tr("When enabled, files opened in static (file) mode are displayed with the last line "
           "at the top and the first line at the bottom.")
    );

    // Stream retention is applied transactionally on Ok: the spinbox
    // does not push live updates, so Cancel reverts cleanly.

    // The groups scroll and the buttons stay below them, so Ok and Cancel
    // remain reachable when the content is taller than the screen.
    auto *layout = new QVBoxLayout(this);
    auto *scrollArea = new QScrollArea(this);
    mScrollArea = scrollArea;
    scrollArea->setObjectName(QStringLiteral("preferencesScrollArea"));
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setWidgetResizable(true);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    auto *content = new QWidget(scrollArea);
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);

    auto *appearanceGroup = new QGroupBox(tr("Theme"), this);
    auto *appearanceLayout = new QVBoxLayout(appearanceGroup);
    appearanceLayout->addWidget(new QLabel(tr("Active theme:")));
    appearanceLayout->addWidget(mThemeComboBox);
    appearanceLayout->addWidget(mThemePreviewLabel);
    auto *themeButtonLayout = new QHBoxLayout();
    themeButtonLayout->addWidget(openThemesButton);
    themeButtonLayout->addWidget(duplicateThemeButton);
    themeButtonLayout->addWidget(reloadThemesButton);
    appearanceLayout->addLayout(themeButtonLayout);
    appearanceLayout->addWidget(mLogFontPicker);
    appearanceLayout->addWidget(mShowLevelIconsCheckBox);
    appearanceLayout->addWidget(mHighContrastLevelsCheckBox);
    appearanceLayout->addWidget(new QLabel(tr("Overview rail width:")));
    appearanceLayout->addWidget(mOverviewRailWidthComboBox);
    appearanceLayout->addWidget(mThemeStatusLabel);

    auto *streamingGroup = new QGroupBox(tr("Streaming"), this);
    auto *streamingLayout = new QVBoxLayout(streamingGroup);
    streamingLayout->addWidget(new QLabel(tr("Stream retention (lines):")));
    streamingLayout->addWidget(mStreamRetentionSpinBox);
    streamingLayout->addWidget(mStreamNewestFirstCheckBox);

    auto *staticGroup = new QGroupBox(tr("Static (file mode)"), this);
    auto *staticLayout = new QVBoxLayout(staticGroup);
    staticLayout->addWidget(mStaticNewestFirstCheckBox);

    auto *sessionGroup = new QGroupBox(tr("Session History"), this);
    auto *sessionLayout = new QVBoxLayout(sessionGroup);
    sessionLayout->addWidget(mRestoreLastSessionCheckBox);
    sessionLayout->addWidget(mListenAgainCheckBox);
    sessionLayout->addWidget(new QLabel(tr("Maximum Recent Sessions entries:")));
    sessionLayout->addWidget(mRecentSessionsMaxSpinBox);

    // Regex template CRUD lives in `RegexTemplatesEditor`
    // (`Settings -> Regex templates...`), not in Preferences.

    contentLayout->addWidget(appearanceGroup);
    contentLayout->addWidget(streamingGroup);
    contentLayout->addWidget(staticGroup);
    contentLayout->addWidget(sessionGroup);
    contentLayout->addStretch(1);
    scrollArea->setWidget(content);
    layout->addWidget(scrollArea, 1);

    logapp::CloseOnEscape(this);

    auto *okButton = new QPushButton(tr("OK"), this);
    okButton->setObjectName(QStringLiteral("preferencesOkButton"));
    auto *cancelButton = new QPushButton(tr("Cancel"), this);

    connect(okButton, &QPushButton::clicked, this, [this]() {
        Accept();
        close();
    });
    connect(cancelButton, &QPushButton::clicked, this, &QWidget::close);

    auto *buttonLayout = new QHBoxLayout();
    buttonLayout->addWidget(okButton);
    buttonLayout->addWidget(cancelButton);
    layout->addLayout(buttonLayout);

    UpdateFields();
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
    // Disable + retooltip when the theme has no
    // `levelColumnOverride`, so the user can tell a no-op toggle
    // apart from a stuck checkbox. `nullptr` (no-theme test
    // fixture) is treated as "no override".
    const bool hasOverride = (mTheme != nullptr) && mTheme->HasLevelColumnOverride();
    mShowLevelIconsCheckBox->setEnabled(hasOverride);
    if (hasOverride)
    {
        mShowLevelIconsCheckBox->setToolTip(
            tr("When enabled, the level column renders themed glyphs inside a colored pill instead of "
               "the plain level text. Themes opt in by shipping a `levelColumnOverride` block; every "
               "built-in theme does. The raw level text is still available for copy and Find searches.")
        );
    }
    else
    {
        mShowLevelIconsCheckBox->setToolTip(
            tr("The active theme does not ship a `levelColumnOverride` block, so there are no icons "
               "to render for the level column. Pick a theme that supplies the block (every built-in "
               "theme does) to enable this toggle.")
        );
    }
}

void PreferencesEditor::RefreshHighContrastCheckboxAvailability()
{
    // Same pattern as `RefreshLevelIconsCheckboxAvailability`,
    // gated on a non-empty `levelsHighContrast` block.
    const bool hasOverride = (mTheme != nullptr) && mTheme->HasLevelsHighContrast();
    mHighContrastLevelsCheckBox->setEnabled(hasOverride);
    if (hasOverride)
    {
        mHighContrastLevelsCheckBox->setToolTip(
            tr("When enabled, the level row backgrounds use the theme's loud `levelsHighContrast` colors "
               "instead of the subtle defaults. Useful for triage screens where Warn/Error/Fatal rows need "
               "to jump out. Themes opt in by shipping a `levelsHighContrast` block; every built-in does.")
        );
    }
    else
    {
        mHighContrastLevelsCheckBox->setToolTip(
            tr("The active theme does not ship a `levelsHighContrast` block, so the boosted colors "
               "have nothing to swap in. Pick a theme that supplies the block (every built-in theme "
               "does) to enable this toggle.")
        );
    }
}

void PreferencesEditor::RepopulateThemeCombo()
{
    // Block signals so the rebuild doesn't fire a spurious
    // selection-change mid-clear.
    const QSignalBlocker blocker(mThemeComboBox);
    mThemeComboBox->clear();
    mThemeComboBox->addItem(QString::fromLatin1(THEME_AUTO_LABEL), QString::fromLatin1(ThemeControl::AUTO_TOKEN));

    if (mTheme == nullptr)
    {
        mThemeComboBox->setCurrentIndex(0);
        return;
    }

    const QList<ThemeControl::ThemeListing> themes = mTheme->AvailableThemes();
    for (const ThemeControl::ThemeListing &t : themes)
    {
        QString label = t.name + QStringLiteral(" (") + DescribeThemeKind(t.kind) + QStringLiteral(")");
        if (t.fromUser)
        {
            label += QStringLiteral(" [user]");
        }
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
    QString preview =
        QStringLiteral("Active: %1 (%2)").arg(QString::fromStdString(active.name), DescribeThemeKind(active.kind));
    if (active.app.qtStyle.has_value() && !active.app.qtStyle->empty())
    {
        preview += QStringLiteral("\nStyle: ") + QString::fromStdString(*active.app.qtStyle);
    }
    if (active.app.fontFamily.has_value() && !active.app.fontFamily->empty())
    {
        preview += QStringLiteral("\nFont: ") + QString::fromStdString(*active.app.fontFamily);
        if (active.app.fontSize.has_value())
        {
            preview += QStringLiteral(" ") + QString::number(*active.app.fontSize) + QStringLiteral(" pt");
        }
    }
    else if (active.app.fontSize.has_value())
    {
        preview += QStringLiteral("\nFont size: ") + QString::number(*active.app.fontSize) + QStringLiteral(" pt");
    }
    mThemePreviewLabel->setText(preview);
}

void PreferencesEditor::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (mSizedToScreen)
    {
        return;
    }
    mSizedToScreen = true;
    // Use the owner's screen: on the first show this window may still be on another one.
    const QWidget *owner = parentWidget() != nullptr ? parentWidget()->window() : nullptr;
    const QScreen *currentScreen = owner != nullptr ? owner->screen() : screen();
    if (currentScreen == nullptr)
    {
        return;
    }
    const QRect available = currentScreen->availableGeometry();
    const int maxHeight = static_cast<int>(available.height() * PREFERENCES_MAX_SCREEN_HEIGHT_FRACTION);
    // `QScrollArea` caps its size hint, so ask the content instead. The
    // horizontal scroll bar is off, so a narrow area would cut the content.
    const int scrollBarWidth = mScrollArea->verticalScrollBar()->sizeHint().width();
    // Set this first, as the size hints of this window depend on it.
    mScrollArea->setMinimumWidth(mScrollArea->widget()->minimumSizeHint().width() + scrollBarWidth);
    const QSize contentSize = mScrollArea->widget()->sizeHint();
    QSize size = sizeHint() + (contentSize - mScrollArea->sizeHint()).expandedTo(QSize(0, 0));
    size = size.expandedTo(minimumSizeHint());
    if (size.height() > maxHeight)
    {
        size.setHeight(maxHeight);
        // The vertical scroll bar now takes width from the content.
        size.setWidth(size.width() + scrollBarWidth);
    }
    resize(size);

    const int frameExtra = frameGeometry().height() - geometry().height();
    const int maxTop = available.bottom() - size.height() - frameExtra;
    // Center over the owner. `pos()` is still the origin here on X11,
    // where the window manager has not placed the window yet.
    QPoint wanted = pos();
    if (owner != nullptr)
    {
        const QRect ownerFrame = owner->frameGeometry();
        wanted = ownerFrame.center() - QPoint(size.width() / 2, (size.height() + frameExtra) / 2);
    }
    const int top = std::max(available.top(), std::min(wanted.y(), maxTop));
    const int left = std::max(available.left(), std::min(wanted.x(), available.right() - size.width()));
    move(left, top);
}

void PreferencesEditor::ShowThemeStatus(const QString &message)
{
    mThemeStatusLabel->setText(message);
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
