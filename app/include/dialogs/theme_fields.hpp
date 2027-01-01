/**
 * @brief The theme part of the Preferences dialog.
 *
 * It lists the themes, describes the active one, and has the buttons to copy a theme and to read the theme files again.
 * PreferencesEditor contains one and saves the choice, because the editor is what brings the old look back on Cancel.
 */
#pragma once

#include <QString>
#include <QWidget>

class QComboBox;
class QLabel;
class QTimer;

namespace logapp
{

class ThemeControl;
class UserPrompts;

/** @brief A list of themes with what belongs to it. */
class ThemeFields : public QWidget
{
    Q_OBJECT

public:
    /** @brief Neither object is owned, and both must outlive the widget. */
    ThemeFields(ThemeControl &theme, UserPrompts &prompts, QWidget *parent = nullptr);

    /** @brief Lists the themes as they are now, selects the active one and removes the last message. */
    void Refresh();

signals:
    /** @brief The user picked an entry of the list. The name is the one to save in the settings. */
    void chosen(const QString &name);

private:
    /** @brief Fills the list of themes and selects the active one. Auto is the first entry. */
    void RepopulateCombo();

    /** @brief Describes the active theme below the list. */
    void RefreshPreview();

    /** @brief Shows a message below the buttons for a few seconds. An empty message removes the current one. */
    void ShowStatus(const QString &message);

    void OpenFolder();
    void DuplicateActive();
    void Reload();

    ThemeControl &mTheme;
    UserPrompts &mPrompts;

    QComboBox *mCombo = nullptr;
    QLabel *mPreview = nullptr;
    QLabel *mStatus = nullptr;
    QTimer *mStatusTimer = nullptr;
};

} // namespace logapp
