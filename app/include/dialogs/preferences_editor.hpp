/**
 * @brief The Preferences dialog.
 *
 * It shows the values of AppSettings on four pages and changes them there. It does not know who uses a value, because
 * everything that depends on a preference listens to AppSettings itself. Regular expression templates have a dialog of
 * their own.
 */
#pragma once

#include "settings/app_settings.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QSpinBox>
#include <QTimer>
#include <QWidget>

#include <optional>

class LogFontPicker;
class QCloseEvent;
class QListWidget;
class QShowEvent;
class QStackedWidget;
class QVBoxLayout;
class ThemeControl;
class RememberedState;
class UserPrompts;

/**
 * @brief Edits the preferences.
 *
 * The look of the table changes while the user tries it out: the theme, the log font, the level icons, the high
 * contrast and the width of the overview rail. Unless the user accepts with Ok, the old look comes back when the dialog
 * closes. All other values are saved with Ok only, because for example a smaller limit of a live tail removes rows for
 * good.
 */
class PreferencesEditor : public QWidget
{
    Q_OBJECT

public:
    /**
     * @param settings Not owned, and must outlive the dialog.
     * @param remembered Keeps the page that was shown last. Not owned, and must outlive the dialog.
     * @param theme Tells which themes there are. Not owned. Without it, only Auto can be chosen.
     */
    PreferencesEditor(
        AppSettings &settings,
        UserPrompts &prompts,
        RememberedState &remembered,
        ThemeControl *theme = nullptr,
        QWidget *parent = nullptr
    );

    /** @brief Brings the old look back if the program ends while the dialog is open. */
    ~PreferencesEditor() override;

    PreferencesEditor(const PreferencesEditor &) = delete;
    PreferencesEditor &operator=(const PreferencesEditor &) = delete;
    PreferencesEditor(PreferencesEditor &&) = delete;
    PreferencesEditor &operator=(PreferencesEditor &&) = delete;

    /** @brief Fills the dialog with the saved values. Call it before the dialog is shown again. */
    void UpdateFields();

protected:
    /** @brief Treats closing the window like Cancel, unless the user has accepted. */
    void closeEvent(QCloseEvent *event) override;

    /**
     * @brief Sizes the window to its content on the first show.
     *
     * It stays within the screen, so Ok and Cancel are always visible. The settings above them scroll.
     */
    void showEvent(QShowEvent *event) override;

    void changeEvent(QEvent *event) override;

private:
    /** @brief The preferences that change while the user tries them out. */
    struct Look
    {
        QString theme;
        LogFontChoice logFont;
        bool showLevelIcons = true;
        bool highContrastLevels = false;
        OverviewRailWidthMode railWidth = OverviewRailWidthMode::Medium;
    };

    /** @brief Adds an empty page with an entry in the list, and returns the layout for its settings. */
    [[nodiscard]] QVBoxLayout *AddPage(const QString &name);

    /** @brief Makes the list of pages as wide as its entries. */
    void FitPageList();

    /** @brief Remembers the look before the first change, so that it can come back. */
    void RememberLook();

    /** @brief Brings back the look from before the first change, if there was one. */
    void RestoreLook();

    /** @brief Saves the values that are not saved yet, and keeps the look. */
    void Accept();

    /** @brief Fills the list of themes and selects the active one. Auto is the first entry. */
    void RepopulateThemeCombo();

    /** @brief Describes the active theme below the list. */
    void RefreshThemePreview();

    /** @brief Shows a message below the theme buttons for a few seconds. An empty message removes the current one. */
    void ShowThemeStatus(const QString &message);

    /** @brief Disables the box for level icons if the active theme has none, and says why in the tooltip. */
    void RefreshLevelIconsCheckboxAvailability();

    /** @brief Disables the box for high contrast if the active theme has no strong colors, and says why. */
    void RefreshHighContrastCheckboxAvailability();

    AppSettings &mSettings;
    UserPrompts &mPrompts;
    RememberedState &mRemembered;

    /** @brief Not owned. Null in tests without a theme. */
    ThemeControl *mTheme;

    QComboBox *mThemeComboBox;
    QLabel *mThemePreviewLabel;
    LogFontPicker *mLogFontPicker;
    QLabel *mThemeStatusLabel;
    QTimer *mThemeStatusClearTimer;
    QSpinBox *mStreamRetentionSpinBox;
    QCheckBox *mStreamNewestFirstCheckBox;
    QCheckBox *mStaticNewestFirstCheckBox;
    QCheckBox *mShowLevelIconsCheckBox;
    QCheckBox *mHighContrastLevelsCheckBox;
    QComboBox *mOverviewRailWidthComboBox;
    QCheckBox *mRestoreLastSessionCheckBox;
    QCheckBox *mListenAgainCheckBox;
    QSpinBox *mRecentSessionsMaxSpinBox;
    QListWidget *mPageList;
    QStackedWidget *mPageStack;

    bool mSizedToScreen = false;

    /** @brief The look before the first change. Empty if nothing changed, or the change was accepted. */
    std::optional<Look> mLookBefore;
};
