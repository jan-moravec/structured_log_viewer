#include "dialogs/preferences_editor.hpp"

#include "dialogs/log_font_picker.hpp"
#include "dialogs/theme_fields.hpp"
#include "settings/app_settings.hpp"
#include "settings/remembered_state.hpp"
#include "support/close_on_escape.hpp"
#include "support/content_window.hpp"
#include "theme/theme_control.hpp"

#include <loglib/core/stream_line_source.hpp>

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
#include <QVBoxLayout>

#include <algorithm>
#include <cstddef>

namespace logapp
{

namespace
{
constexpr int RETENTION_LINES_SPIN_SINGLE_STEP = 1000;

/** The space around the texts in the list of pages, in letters and lines. */
constexpr int PAGE_NAME_PADDING_LETTERS = 3;
constexpr double PAGE_NAME_HEIGHT_LINES = 1.8;

/** Adds a field with its label above it. */
void AddLabeled(QVBoxLayout *layout, const QString &text, QWidget *field)
{
    auto *const label = new QLabel(text);
    label->setBuddy(field);
    layout->addWidget(label);
    layout->addWidget(field);
}
} // namespace

PreferencesEditor::PreferencesEditor(
    AppSettings &settings, UserPrompts &prompts, RememberedState &remembered, ThemeControl &theme, QWidget *parent
)
    : QWidget{parent}, mSettings(settings), mRemembered(remembered), mTheme(&theme)
{
    setWindowFlags(Qt::Window);
    setWindowTitle(tr("Preferences"));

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
            mRemembered.SetPreferencesPage(row);
        }
    });

    CreateAppearancePage(prompts);
    CreateStreamingPage();
    CreateFilesPage();
    CreateSessionsPage();

    CloseOnEscape(this);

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
    // The dialog comes back to where the user left it.
    mPageList->setCurrentRow(std::min(mRemembered.PreferencesPage(), mPageList->count() - 1));

    UpdateFields();
}

void PreferencesEditor::CreateAppearancePage(UserPrompts &prompts)
{
    mThemeFields = new ThemeFields(*mTheme, prompts, this);
    connect(mThemeFields, &ThemeFields::chosen, this, [this](const QString &name) {
        RememberLook();
        mSettings.SetTheme(name);
    });
    connect(mTheme, &ThemeControl::themeChanged, this, [this] {
        RefreshLevelIconsCheckboxAvailability();
        RefreshHighContrastCheckboxAvailability();
    });

    mLogFontPicker = new LogFontPicker(*mTheme, this);
    connect(mLogFontPicker, &LogFontPicker::chosen, this, [this](const LogFontChoice &choice) {
        RememberLook();
        mSettings.SetLogFont(choice);
    });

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
    connect(mOverviewRailWidthComboBox, &QComboBox::activated, this, [this](int index) {
        if (index < 0)
        {
            return;
        }
        RememberLook();
        mSettings.SetOverviewRailWidth(
            static_cast<OverviewRailWidthMode>(mOverviewRailWidthComboBox->itemData(index).toInt())
        );
    });

    QVBoxLayout *const page = AddPage(tr("Appearance"));
    page->addWidget(mThemeFields);
    page->addWidget(mLogFontPicker);
    page->addWidget(mShowLevelIconsCheckBox);
    page->addWidget(mHighContrastLevelsCheckBox);
    AddLabeled(page, tr("Overview rail &width:"), mOverviewRailWidthComboBox);
    page->addStretch(1);
}

void PreferencesEditor::CreateStreamingPage()
{
    mStreamRetentionSpinBox = new QSpinBox(this);
    mStreamRetentionSpinBox->setObjectName(QStringLiteral("retentionLines"));
    mStreamRetentionSpinBox->setRange(
        static_cast<int>(loglib::MIN_RETENTION_LINES), static_cast<int>(loglib::MAX_RETENTION_LINES)
    );
    mStreamRetentionSpinBox->setSingleStep(RETENTION_LINES_SPIN_SINGLE_STEP);
    mStreamRetentionSpinBox->setToolTip(
        tr("How many lines of a stream stay in the table. A new line removes the oldest. More lines need more memory.")
    );

    mStreamNewestFirstCheckBox = new QCheckBox(tr("Show &newest lines first"), this);
    mStreamNewestFirstCheckBox->setObjectName(QStringLiteral("streamNewestFirst"));
    mStreamNewestFirstCheckBox->setToolTip(
        tr("Show new lines of a stream at the top of the table. Follow Newest then stays at the top.")
    );

    QVBoxLayout *const page = AddPage(tr("Streaming"));
    AddLabeled(page, tr("Lines to &keep:"), mStreamRetentionSpinBox);
    page->addWidget(mStreamNewestFirstCheckBox);
    page->addStretch(1);
}

void PreferencesEditor::CreateFilesPage()
{
    mStaticNewestFirstCheckBox = new QCheckBox(tr("Show &newest lines first"), this);
    mStaticNewestFirstCheckBox->setObjectName(QStringLiteral("fileNewestFirst"));
    mStaticNewestFirstCheckBox->setToolTip(
        tr("Show the last line of a file at the top of the table and the first line at the bottom.")
    );

    QVBoxLayout *const page = AddPage(tr("Files"));
    page->addWidget(mStaticNewestFirstCheckBox);
    page->addStretch(1);
}

void PreferencesEditor::CreateSessionsPage()
{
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

    QVBoxLayout *const page = AddPage(tr("Sessions"));
    page->addWidget(mRestoreLastSessionCheckBox);
    page->addWidget(mListenAgainCheckBox);
    AddLabeled(page, tr("&Number of recent sessions:"), mRecentSessionsMaxSpinBox);
    page->addStretch(1);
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
    mThemeFields->Refresh();
    RefreshLevelIconsCheckboxAvailability();
    RefreshHighContrastCheckboxAvailability();
}

void PreferencesEditor::RefreshLevelIconsCheckboxAvailability()
{
    const bool hasIcons = mTheme->Style().HasLevelColumnOverride();
    mShowLevelIconsCheckBox->setEnabled(hasIcons);
    mShowLevelIconsCheckBox->setToolTip(
        hasIcons ? tr("Show colored icons instead of the level text. Copy and Find still use the text.")
                 : tr("This theme has no level icons. All built-in themes have them.")
    );
}

void PreferencesEditor::RefreshHighContrastCheckboxAvailability()
{
    const bool hasStrongColors = mTheme->Style().HasLevelsHighContrast();
    mHighContrastLevelsCheckBox->setEnabled(hasStrongColors);
    mHighContrastLevelsCheckBox->setToolTip(
        hasStrongColors ? tr("Use strong row colors for warnings and errors, so that they stand out more.")
                        : tr("This theme has no strong level colors. All built-in themes have them.")
    );
}

void PreferencesEditor::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (!mSizedToScreen)
    {
        mSizedToScreen = true;
        FitToContent(*this);
    }
}

void PreferencesEditor::closeEvent(QCloseEvent *event)
{
    RestoreLook();
    QWidget::closeEvent(event);
}

} // namespace logapp
