#include "views/jump_to_tail_pill.hpp"

#include "theme/icon_loader.hpp"

#include <QEasingCurve>
#include <QEvent>
#include <QGraphicsOpacityEffect>
#include <QIcon>
#include <QLatin1String>
#include <QPalette>
#include <QPixmap>
#include <QPropertyAnimation>
#include <QScopeGuard>
#include <QSize>
#include <QString>
#include <QStringLiteral>
#include <QTransform>

namespace logapp
{

namespace
{
/** The arrow of the Follow Newest action. It is turned around for the top. */
constexpr auto ARROW_SVG_PATH = ":/icons/arrow-down-to-line.svg";

/** The size of the arrow, about the height of a line of text. */
constexpr int ARROW_ICON_PX = 14;

/** Long enough to see the button appear, and short enough not to be in the way. */
constexpr int FADE_DURATION_MS = 150;

/** Larger numbers are shown as this one with a plus, which keeps the button narrow. */
constexpr int DISPLAYED_COUNT_CAP = 999;

/** Below this lightness the theme counts as dark, and the button gets lighter under the mouse instead of darker. */
constexpr qreal LIGHTNESS_DARK_THEME_THRESHOLD = 0.5;
} // namespace

JumpToTailPill::JumpToTailPill(QWidget *parent)
    : QToolButton(parent)
{
    setObjectName(QStringLiteral("jumpToTailPill"));
    setCursor(Qt::PointingHandCursor);
    // The keyboard and screen readers can reach the button.
    setFocusPolicy(Qt::TabFocus);
    // Some Windows styles would drop the icon with another button style.
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    setAutoRaise(false);
    // The description says what the button does. The name has the number and is set in RebuildText.
    setAccessibleDescription(tr("Jump to the newest row and re-engage Follow Newest if streaming."));

    mOpacity = new QGraphicsOpacityEffect(this);
    mOpacity->setOpacity(0.0);
    setGraphicsEffect(mOpacity);

    mFade = new QPropertyAnimation(mOpacity, "opacity", this);
    mFade->setDuration(FADE_DURATION_MS);
    mFade->setEasingCurve(QEasingCurve::OutQuad);
    connect(mFade, &QPropertyAnimation::finished, this, [this]() {
        // A transparent button is hidden, so that it takes no clicks and screen readers skip it.
        if (mOpacity->opacity() <= 0.0)
        {
            QToolButton::setVisible(false);
        }
    });

    ApplyStyleSheet();
    RefreshIcon();
    RebuildText();

    QToolButton::setVisible(false);
}

void JumpToTailPill::SetCount(int count)
{
    const int sanitised = count < 0 ? 0 : count;
    if (sanitised == mCount)
    {
        return;
    }
    mCount = sanitised;
    RebuildText();
    // After the new text, so that the new size is known.
    emit contentSizeChanged();

    if (mCount > 0)
    {
        // A hidden widget does not paint, so show it before it fades in.
        if (!isVisible())
        {
            QToolButton::setVisible(true);
        }
        FadeTo(1.0);
    }
    else
    {
        FadeTo(0.0);
    }
}

void JumpToTailPill::SetArrowDirection(ArrowDirection direction)
{
    if (direction == mDirection)
    {
        return;
    }
    mDirection = direction;
    RefreshIcon();
}

void JumpToTailPill::changeEvent(QEvent *event)
{
    QToolButton::changeEvent(event);
    if (event == nullptr)
    {
        return;
    }
    switch (event->type())
    {
    case QEvent::PaletteChange:
    case QEvent::ApplicationPaletteChange:
        // A new theme. The style sheet of the button itself also sends these events, which the flag ignores.
        if (!mApplyingPalette)
        {
            ApplyStyleSheet();
            RefreshIcon();
        }
        break;
    default:
        break;
    }
}

void JumpToTailPill::RebuildText()
{
    setText(
        mCount > DISPLAYED_COUNT_CAP ? tr("%1+ new lines").arg(DISPLAYED_COUNT_CAP)
                                     : tr("%n new lines", "jump-to-tail pill running count", mCount)
    );

    // Screen readers read the name, so it has the number.
    if (mCount > 0)
    {
        setAccessibleName(tr("Jump to newest row, %n new lines available", nullptr, mCount));
    }
    else
    {
        setAccessibleName(tr("Jump to newest row"));
    }
}

void JumpToTailPill::RefreshIcon()
{
    const QColor tint = palette().color(QPalette::Active, QPalette::HighlightedText);
    const qreal dpr = devicePixelRatioF() > 0.0 ? devicePixelRatioF() : 1.0;

    QPixmap pix = MakeThemedPixmap(QLatin1String(ARROW_SVG_PATH), tint, ARROW_ICON_PX, dpr);
    if (pix.isNull())
    {
        // Without the drawing the button only has its text.
        setIcon(QIcon());
        setIconSize(QSize(ARROW_ICON_PX, ARROW_ICON_PX));
        return;
    }

    if (mDirection == ArrowDirection::Up)
    {
        // The same drawing turned around points up.
        const QTransform xform = QTransform().rotate(180);
        pix = pix.transformed(xform, Qt::SmoothTransformation);
    }

    QIcon icon;
    icon.addPixmap(pix);
    setIcon(icon);
    setIconSize(QSize(ARROW_ICON_PX, ARROW_ICON_PX));
}

void JumpToTailPill::ApplyStyleSheet()
{
    // The flag of changeEvent stops this. If it is missed, stop here instead of recursing until the stack is full.
    Q_ASSERT_X(
        !mApplyingPalette,
        "JumpToTailPill::ApplyStyleSheet",
        "re-entered while the QSS apply is in flight; recursive caller must gate on mApplyingPalette"
    );
    if (mApplyingPalette)
    {
        return;
    }
    mApplyingPalette = true;
    const auto guardRelease = qScopeGuard([this]() { mApplyingPalette = false; });

    // A large radius rounds the ends at every usual font size.
    constexpr int RADIUS_PX = 12;
    constexpr int PADDING_VERTICAL_PX = 6;
    constexpr int PADDING_HORIZONTAL_PX = 12;

    const QColor bg = palette().color(QPalette::Active, QPalette::Highlight);
    const QColor fg = palette().color(QPalette::Active, QPalette::HighlightedText);

    // Under the mouse the button gets lighter on a dark theme and darker on a light one, so that it always stands out.
    const auto adjustForContrast = [](const QColor &c, int factor) {
        return c.lightnessF() < LIGHTNESS_DARK_THEME_THRESHOLD ? c.lighter(factor) : c.darker(factor);
    };
    const QColor hoverBg = adjustForContrast(bg, 110);
    const QColor pressedBg = adjustForContrast(bg, 125);
    // The focus ring has the color of the text.
    const QColor focusRing = fg;

    const QString sheet = QStringLiteral(
                              "QToolButton#jumpToTailPill {"
                              "  background-color: %1;"
                              "  color: %2;"
                              "  border: none;"
                              "  border-radius: %3px;"
                              "  padding: %4px %5px;"
                              "  font-weight: 600;"
                              "}"
                              "QToolButton#jumpToTailPill:hover { background-color: %6; }"
                              "QToolButton#jumpToTailPill:pressed { background-color: %7; }"
                              "QToolButton#jumpToTailPill:focus { outline: 2px solid %8; }"
    )
                              .arg(bg.name(QColor::HexRgb))
                              .arg(fg.name(QColor::HexRgb))
                              .arg(RADIUS_PX)
                              .arg(PADDING_VERTICAL_PX)
                              .arg(PADDING_HORIZONTAL_PX)
                              .arg(hoverBg.name(QColor::HexRgb))
                              .arg(pressedBg.name(QColor::HexRgb))
                              .arg(focusRing.name(QColor::HexRgb));
    // Setting the same style sheet again would still send change events.
    if (sheet == styleSheet())
    {
        return;
    }
    setStyleSheet(sheet);
}

void JumpToTailPill::FadeTo(qreal endOpacity)
{
    // Start from the current opacity, so that a fade that turns around does not jump.
    if (mFade->state() == QAbstractAnimation::Running)
    {
        mFade->stop();
    }
    mFade->setStartValue(mOpacity->opacity());
    mFade->setEndValue(endOpacity);
    mFade->start();
}

} // namespace logapp
