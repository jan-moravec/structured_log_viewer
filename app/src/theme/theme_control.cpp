#include "theme/theme_control.hpp"

#include "settings/app_settings.hpp"
#include "theme/icon_loader.hpp"
#include "theme/log_font.hpp"

#include <loglib/support/theme.hpp>

#include <QDebug>
#include <QString>
#include <QtGlobal>

#include <algorithm>
#include <string>
#include <utility>

namespace
{

constexpr char BUILTIN_LIGHT_NAME[] = "Light";
constexpr char BUILTIN_DARK_NAME[] = "Dark";

/** An empty name counts as none. */
bool NamesFontFamily(const loglib::Theme &theme)
{
    return !log_font::FamilyOf(theme).isEmpty();
}

/** A size that cannot be used counts as none. */
bool NamesFontSize(const loglib::Theme &theme)
{
    return theme.app.fontSize.value_or(0) > 0;
}

} // namespace

ThemeControl::ThemeControl(
    const AppSettings &settings,
    QDir themesFolder,
    const QFont &desktopFont,
    std::unique_ptr<SystemColorScheme> systemColorScheme,
    QObject *parent
)
    : QObject(parent),
      mSettings(settings),
      mThemes(std::move(themesFolder)),
      mHighContrast(settings.HighContrastLevels()),
      mDesktopFont(desktopFont),
      mSystemColorScheme(std::move(systemColorScheme))
{
    mActiveSelection = mSettings.Theme();
    ResolveAndApplyActive(/*emitWhenUnchanged=*/false);
    // The log font may be the same as before, and then nothing has applied the saved zoom yet.
    UpdateTableFont();
    connect(&mSettings, &AppSettings::themeChanged, this, &ThemeControl::SetActiveSelection);
    connect(&mSettings, &AppSettings::highContrastLevelsChanged, this, &ThemeControl::SetHighContrast);
    connect(&mSettings, &AppSettings::logFontChanged, this, &ThemeControl::UpdateLogFont);
    connect(&mSettings, &AppSettings::tableZoomChanged, this, &ThemeControl::UpdateTableFont);
}

void ThemeControl::Reevaluate()
{
    // A theme that the user chose stays, whatever the desktop does.
    if (!mActiveSelection.isEmpty())
    {
        return;
    }
    ResolveAndApplyActive(/*emitWhenUnchanged=*/false);
}

void ThemeControl::ReloadAll()
{
    mThemes.Reload();
    // The chosen theme may be back after it was missing.
    mActiveSelection = mSettings.Theme();
    ResolveAndApplyActive(/*emitWhenUnchanged=*/true);
}

const loglib::Theme &ThemeControl::Active() const
{
    return mActive;
}

const ThemeStyle &ThemeControl::Style() const
{
    if (!mStyle.has_value())
    {
        mStyle = BuildThemeStyle(mActive, mHighContrast, mActiveSourceDir, mActiveFromUser);
    }
    return *mStyle;
}

const QFont &ThemeControl::LogFont() const noexcept
{
    return mLogFont;
}

QFont ThemeControl::ApplicationFont() const
{
    QFont font = mDesktopFont;
    if (NamesFontFamily(mActive))
    {
        font.setFamily(log_font::FamilyOf(mActive));
    }
    if (NamesFontSize(mActive))
    {
        font.setPointSize(*mActive.app.fontSize);
    }
    return font;
}

void ThemeControl::SetDesktopFont(const QFont &font)
{
    if (font == mDesktopFont)
    {
        return;
    }
    mDesktopFont = font;
    UpdateLogFont();
}

void ThemeControl::UpdateLogFont()
{
    if (TakeLogFont())
    {
        emit logFontChanged();
        UpdateTableFont();
    }
}

bool ThemeControl::TakeLogFont()
{
    const QFont font = log_font::Resolve(mSettings.LogFont(), mActive, ApplicationFont());
    if (font == mLogFont)
    {
        return false;
    }
    mLogFont = font;
    return true;
}

const QFont &ThemeControl::TableFont() const noexcept
{
    return mTableFont;
}

qreal ThemeControl::TableZoom() const noexcept
{
    return mTableZoom;
}

void ThemeControl::UpdateTableFont()
{
    if (TakeTableFont())
    {
        emit tableFontChanged();
    }
}

bool ThemeControl::TakeTableFont()
{
    constexpr qreal PERCENT = 100.0;
    mTableZoom = mSettings.TableZoom() / PERCENT;
    QFont font = mLogFont;
    // A font has its size in points or in pixels, and gives a negative value for the other one.
    if (font.pointSizeF() > 0)
    {
        font.setPointSizeF(font.pointSizeF() * mTableZoom);
    }
    else
    {
        font.setPixelSize(std::max(1, qRound(font.pixelSize() * mTableZoom)));
    }
    if (font == mTableFont)
    {
        return false;
    }
    mTableFont = std::move(font);
    return true;
}

void ThemeControl::SetHighContrast(bool on)
{
    if (mHighContrast == on)
    {
        return;
    }
    mHighContrast = on;
    // Without strong colors in the theme, nothing looks different, and the next theme picks the preference up.
    if (mActive.levelsHighContrast.empty())
    {
        return;
    }
    mStyle.reset();
    emit themeChanged();
}

QString ThemeControl::ActiveSelection() const
{
    return mActiveSelection;
}

void ThemeControl::SetActiveSelection(const QString &nameOrAuto)
{
    if (nameOrAuto == mActiveSelection)
    {
        return;
    }
    mActiveSelection = nameOrAuto;
    ResolveAndApplyActive(/*emitWhenUnchanged=*/false);
}

const ThemeStore &ThemeControl::Themes() const noexcept
{
    return mThemes;
}

void ThemeControl::SaveUserTheme(const QString &name, loglib::Theme theme)
{
    mThemes.Save(name, std::move(theme));

    // The new content of the active theme takes effect at once.
    if (name == mActiveName)
    {
        ResolveAndApplyActive(/*emitWhenUnchanged=*/true);
    }
}

void ThemeControl::ResolveAndApplyActive(bool emitWhenUnchanged)
{
    const ThemeStore::Entry *found = nullptr;
    if (!mActiveSelection.isEmpty())
    {
        found = mThemes.Find(mActiveSelection);
        if (found == nullptr)
        {
            // The theme was deleted, or the preferences come from another machine. The preference stays, because
            // only the user changes it.
            qInfo("Theme selection %s no longer exists; reverting to Auto.", qUtf8Printable(mActiveSelection));
            mActiveSelection.clear();
        }
    }
    if (found == nullptr)
    {
        // Auto: pick by the scheme of the desktop. Release a pin of the previous theme first, because it hides that
        // scheme.
        mSystemColorScheme->Release();
        const bool isDark = mSystemColorScheme->Current() == Qt::ColorScheme::Dark;
        found = mThemes.Find(QString::fromLatin1(isDark ? BUILTIN_DARK_NAME : BUILTIN_LIGHT_NAME));
    }
    if (found == nullptr)
    {
        // Keeps the program usable if it is installed without a theme of this name.
        found = mThemes.First();
    }
    if (found == nullptr)
    {
        return;
    }

    loglib::Theme chosen = found->entry;
    const QString chosenSourceDir = found->sourceDir;
    const bool chosenFromUser = found->fromUser;
    const QString newName = QString::fromStdString(chosen.name);
    const bool unchanged = (newName == mActiveName);

    // A Force<->Auto flip with the same resolved name still needs
    // `ApplyColorSchemeHint` to pin or release the scheme of the desktop.
    const bool selectionModeChanged = mActiveSelection.isEmpty() != mAppliedSelection.isEmpty();

    // A theme of the same name is not announced again.
    if (unchanged && !emitWhenUnchanged)
    {
        if (selectionModeChanged)
        {
            // Only the colour-scheme hint needs updating; palette
            // and caches are still valid.
            ApplyColorSchemeHint(mActive);
            mAppliedSelection = mActiveSelection;
        }
        return;
    }

    // ReloadAll fast-path: byte-equal theme means nothing to do.
    if (unchanged && emitWhenUnchanged && chosen == mActive && !selectionModeChanged)
    {
        return;
    }

    mActive = std::move(chosen);
    mActiveName = newName;
    mActiveSourceDir = chosenSourceDir;
    mActiveFromUser = chosenFromUser;
    mAppliedSelection = mActiveSelection;
    // Built again when something asks for it.
    mStyle.reset();
    // Whoever applies the theme needs the scheme of the desktop to be set, and the fonts have to be right by then.
    ApplyColorSchemeHint(mActive);
    const bool logFontIsNew = TakeLogFont();
    const bool tableFontIsNew = TakeTableFont();
    emit themeChanged();
    // The widgets take the fonts after the application has the look of the theme.
    if (logFontIsNew)
    {
        emit logFontChanged();
    }
    if (tableFontIsNew)
    {
        emit tableFontChanged();
    }
}

void ThemeControl::ApplyColorSchemeHint(const loglib::Theme &theme)
{
    // Auto mode leaves the scheme unset, so that Qt tracks the
    // desktop and reports when it changes.
    if (mActiveSelection.isEmpty())
    {
        mSystemColorScheme->Release();
        return;
    }
    mSystemColorScheme->Pin(theme.kind == loglib::ThemeKind::Dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
}
