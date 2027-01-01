/**
 * @brief The part of Preferences in which the user chooses the font of the log text.
 *
 * It offers the included font, the font of the menus and the fonts of the system, with a size and a sample line. It
 * saves nothing itself: PreferencesEditor writes the choice to AppSettings, and ThemeControl works out the font from
 * there. log_font.hpp has the rules for which font is used.
 */
#pragma once

#include "settings/app_settings.hpp"

#include <QString>
#include <QStringList>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QSpinBox;

namespace logapp
{

class ThemeControl;

/** @brief Shows and changes the choice of the log font. */
class LogFontPicker : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief Creates the part. The theme names the default font and gives the font of the sample line. It is not
     * owned.
     */
    explicit LogFontPicker(const ThemeControl &theme, QWidget *parent = nullptr);

    /** @brief Shows a choice. This does not count as a change by the user. */
    void SetChoice(const LogFontChoice &choice);

signals:
    /** @brief The user has chosen another font or size. */
    void chosen(const LogFontChoice &choice);

private:
    /** @brief Looks up the fonts of the system if that has not happened yet. This can take almost half a second. */
    void FindFonts();

    /** @brief Fills the list and selects the choice in it. */
    void FillList();

    /** @brief Draws the sample line in the font of the log text. */
    void ShowSample();

    /** @brief Remembers the choice of the user and reports it. */
    void Choose(const LogFontChoice &choice);

    const ThemeControl *mTheme;

    LogFontChoice mChoice;

    /** @brief The fonts that the list offers. Empty until the user opens it. */
    QStringList mFixedWidthFonts;

    /** @brief The fonts that the list offers in addition if the user wants all of them. */
    QStringList mAllFonts;

    QComboBox *mFontCombo;
    QSpinBox *mSizeSpin;
    QCheckBox *mShowAllCheck;
    QLabel *mSample;
};

} // namespace logapp
