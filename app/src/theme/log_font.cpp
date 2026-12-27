#include "theme/log_font.hpp"

#include "settings/app_settings.hpp"

#include <loglib/support/theme.hpp>

#include <QFontDatabase>
#include <QLatin1String>
#include <QStringList>
#include <QtGlobal>

#include <string>

namespace
{

/** Loads the font files and returns their family, or an empty name if there are none. */
QString LoadIncludedFont()
{
    QString family;
    for (const char *const file : {":/fonts/RobotoMono-Regular.ttf", ":/fonts/RobotoMono-Bold.ttf"})
    {
        const int id = QFontDatabase::addApplicationFont(QLatin1String(file));
        const QStringList families = id >= 0 ? QFontDatabase::applicationFontFamilies(id) : QStringList();
        if (family.isEmpty() && !families.isEmpty())
        {
            family = families.front();
        }
    }
    return family;
}

/** Returns a font of the family in the size of another font. */
QFont WithSizeOf(const QString &family, const QFont &other)
{
    QFont font(family);
    // Only one of the two sizes is set.
    if (other.pointSizeF() > 0)
    {
        font.setPointSizeF(other.pointSizeF());
    }
    else
    {
        font.setPixelSize(other.pixelSize());
    }
    return font;
}

/** A log shows what is in the file, so an operator such as != must not become a single symbol. */
void TurnLigaturesOff(QFont &font)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    font.setFeature("calt", 0);
    font.setFeature("liga", 0);
#else
    Q_UNUSED(font);
#endif
}

} // namespace

QString log_font::IncludedFamily()
{
    static const QString FAMILY = LoadIncludedFont();
    return !FAMILY.isEmpty() ? FAMILY : QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
}

QString log_font::FamilyOf(const loglib::Theme &theme)
{
    return QString::fromStdString(theme.app.fontFamily.value_or(std::string()));
}

bool log_font::IsInstalled(const QString &family)
{
    return family == IncludedFamily() || QFontDatabase::hasFamily(family);
}

QFont log_font::Resolve(const LogFontChoice &choice, const loglib::Theme &theme, const QFont &appFont)
{
    const bool useAppFont =
        choice.kind == LogFontKind::Interface || (choice.kind == LogFontKind::Default && !FamilyOf(theme).isEmpty());
    QFont font = appFont;
    if (!useAppFont)
    {
        const bool useChosen = choice.kind == LogFontKind::Custom && IsInstalled(choice.family);
        font = WithSizeOf(useChosen ? choice.family : IncludedFamily(), appFont);
        // Letters that the font lacks come from another one, which should be a fixed-width font too.
        font.setStyleHint(QFont::Monospace);
    }
    if (choice.pointSize > 0)
    {
        font.setPointSize(choice.pointSize);
    }
    TurnLigaturesOff(font);
    return font;
}
