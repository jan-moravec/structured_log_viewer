#include "theme/icon_loader.hpp"

#include <QApplication>
#include <QByteArray>
#include <QColor>
#include <QFile>
#include <QIODevice>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QSize>
#include <QStyle>
#include <QSvgRenderer>
#include <QToolBar>
#include <QWidget>
#include <QtGlobal>

namespace logapp
{

namespace
{

/** The smallest edge at which a drawing can still be seen. A style may also report no size. */
constexpr int MIN_ICON_PX = 12;

/** The edge if the style gives none, which is a usual large icon size. */
constexpr int FALLBACK_ICON_PX = 20;

/**
 * Reads a drawing and gives it a fixed color where it says currentColor, or returns nothing if it cannot be read.
 *
 * Qt does not know that keyword, and what it paints instead is not documented. The color itself does not matter,
 * because the mask replaces it, but the pixels must be opaque.
 */
[[nodiscard]] QByteArray LoadSvgWithResolvedCurrentColor(const QString &resourcePath)
{
    QFile file(resourcePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return {};
    }
    QByteArray data = file.readAll();
    // The drawings only use this spelling.
    data.replace("currentColor", "#000000");
    return data;
}

} // namespace

IconRenderParams ResolveAnchorIconParams(const QWidget *anchor)
{
    IconRenderParams params;
    const QPalette palette = (anchor != nullptr) ? anchor->palette() : QApplication::palette();
    params.tint = palette.color(QPalette::Active, QPalette::WindowText);
    params.devicePixelRatio = (anchor != nullptr) ? anchor->devicePixelRatioF() : qApp->devicePixelRatio();

    params.sizePx = FALLBACK_ICON_PX;
    // The size of the toolbar, so that Qt does not have to scale the icon down.
    if (const auto *toolbar = qobject_cast<const QToolBar *>(anchor); toolbar != nullptr)
    {
        if (const QSize iconSize = toolbar->iconSize(); iconSize.width() > 0)
        {
            params.sizePx = iconSize.width();
        }
    }
    else if (const QStyle *style = (anchor != nullptr) ? anchor->style() : QApplication::style(); style != nullptr)
    {
        if (const int metric = style->pixelMetric(QStyle::PM_LargeIconSize, nullptr, anchor); metric > 0)
        {
            params.sizePx = metric;
        }
    }
    return params;
}

QPixmap MakeThemedPixmap(const QString &resourcePath, const QColor &tintColor, int sizePx, qreal devicePixelRatio)
{
    const QByteArray svgData = LoadSvgWithResolvedCurrentColor(resourcePath);
    if (svgData.isEmpty())
    {
        return {};
    }
    QSvgRenderer renderer(svgData);
    if (!renderer.isValid())
    {
        return {};
    }

    const int edge = qMax(sizePx, MIN_ICON_PX);
    const qreal dpr = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;

    QPixmap pix(QSize(edge, edge) * dpr);
    pix.setDevicePixelRatio(dpr);
    pix.fill(Qt::transparent);

    QPainter painter(&pix);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    // In logical pixels. The rectangle of the pixmap counts device pixels, and would fill too little below a ratio
    // of 1.
    const QRectF logicalRect(0.0, 0.0, static_cast<qreal>(edge), static_cast<qreal>(edge));
    renderer.render(&painter, logicalRect);
    // Replaces the color of every pixel of the drawing and keeps its transparency.
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(logicalRect, tintColor);
    painter.end();

    return pix;
}

QIcon MakeThemedIcon(const QString &resourcePath, const QColor &tintColor, int sizePx, qreal devicePixelRatio)
{
    const QPixmap pix = MakeThemedPixmap(resourcePath, tintColor, sizePx, devicePixelRatio);
    if (pix.isNull())
    {
        return {};
    }
    return QIcon{pix};
}

QIcon MakeThemedIcon(const QString &resourcePath, const QWidget *anchor)
{
    const IconRenderParams params = ResolveAnchorIconParams(anchor);
    return MakeThemedIcon(resourcePath, params.tint, params.sizePx, params.devicePixelRatio);
}

} // namespace logapp
