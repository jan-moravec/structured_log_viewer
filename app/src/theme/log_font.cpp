#include "theme/log_font.hpp"

#include <loglib/support/theme.hpp>

#include <QFontDatabase>
#include <QLatin1String>
#include <QStringList>
#include <QtGlobal>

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

QFont log_font::Resolve(const loglib::Theme &theme, const QFont &appFont)
{
    const bool themeHasFont = theme.app.fontFamily.has_value() && !theme.app.fontFamily->empty();
    QFont font = themeHasFont ? appFont : WithSizeOf(IncludedFamily(), appFont);
    if (!themeHasFont)
    {
        // Letters that the font lacks come from another one, which should be a fixed-width font too.
        font.setStyleHint(QFont::Monospace);
    }
    TurnLigaturesOff(font);
    return font;
}
