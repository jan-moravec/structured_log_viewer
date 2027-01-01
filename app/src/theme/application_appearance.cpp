#include "theme/application_appearance.hpp"

#include "theme/dark_outline_style.hpp"
#include "theme/theme_control.hpp"
#include "theme/theme_palette.hpp"

#include <loglib/support/theme.hpp>

#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QIcon>
#include <QMetaObject>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>

namespace logapp
{

ApplicationAppearance::ApplicationAppearance(ThemeControl &theme, QObject *parent)
    : QObject(parent), mTheme(theme), mStartupStyle(StyleName(QApplication::style()))
{
    connect(&mTheme, &ThemeControl::themeChanged, this, &ApplicationAppearance::Apply);
    Apply();
    qApp->installEventFilter(this);
}

bool ApplicationAppearance::eventFilter(QObject *watched, QEvent *event)
{
    switch (event->type())
    {
    case QEvent::ApplicationPaletteChange:
    case QEvent::ThemeChange:
    case QEvent::ApplicationFontChange:
        if (!mCheckWaits)
        {
            mCheckWaits = true;
            QMetaObject::invokeMethod(this, &ApplicationAppearance::CheckDesktop, Qt::QueuedConnection);
        }
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

void ApplicationAppearance::Apply()
{
    // The order matters: the style decides what its standard palette is, and so does the color scheme, which the theme
    // has set before it announced itself.
    ApplyStyle();
    QApplication::setPalette(ThemePalette(mTheme.Active(), QApplication::style()->standardPalette()));
    ApplyFont();
    // The icon that stands out from the theme.
    const bool isLight = mTheme.Active().kind == loglib::ThemeKind::Light;
    QApplication::setWindowIcon(
        QIcon(isLight ? QStringLiteral(":/icon-black.png") : QStringLiteral(":/icon-white.png"))
    );
}

void ApplicationAppearance::ApplyStyle()
{
    const loglib::Theme &theme = mTheme.Active();
    const QString name = theme.app.qtStyle.has_value() && !theme.app.qtStyle->empty()
                             ? QString::fromStdString(*theme.app.qtStyle)
                             : mStartupStyle;
    if (name.compare(QStringLiteral("fusion"), Qt::CaseInsensitive) == 0)
    {
        // The startup style can be a plain Fusion, so compare the type and not the name.
        if (dynamic_cast<const DarkOutlineStyle *>(QApplication::style()) == nullptr)
        {
            QApplication::setStyle(new DarkOutlineStyle());
        }
    }
    else if (!name.isEmpty() && StyleName(QApplication::style()).compare(name, Qt::CaseInsensitive) != 0)
    {
        if (QStyle *const style = QStyleFactory::create(name); style != nullptr)
        {
            QApplication::setStyle(style);
        }
    }
    // QApplication takes a new style over, which the analyzer cannot see.
    // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks)
}

void ApplicationAppearance::ApplyFont()
{
    if (QApplication::font() != mTheme.ApplicationFont())
    {
        QApplication::setFont(mTheme.ApplicationFont());
    }
    mFont = QApplication::font();
}

void ApplicationAppearance::CheckDesktop()
{
    mCheckWaits = false;
    if (const QFont font = QApplication::font(); font != mFont)
    {
        mTheme.SetDesktopFont(font);
        // Qt does not tell the widgets about a new font of the desktop. This is the event that it sends after setFont,
        // which cannot be used here, because Qt then keeps that font and ignores the next one of the desktop.
        QEvent change(QEvent::ApplicationFontChange);
        QCoreApplication::sendEvent(qApp, &change);
    }
    // Does nothing if the theme stays the same.
    mTheme.Reevaluate();
    // A theme with a font of its own keeps it over a new font of the desktop.
    ApplyFont();
}

} // namespace logapp
