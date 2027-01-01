/**
 * @brief The button over the log table that counts the new rows and jumps to them.
 *
 * It appears when rows arrive while the user looks at another part of the log. LogTableView owns it, puts it on its
 * viewport and places it at the edge where new rows arrive.
 */
#pragma once

#include <QToolButton>

class QEvent;
class QGraphicsOpacityEffect;
class QPropertyAnimation;

namespace logapp
{

/**
 * @brief A rounded button with an arrow and the number of new rows.
 *
 * It fades in and out. The arrow points down or up, to the end of the table where new rows arrive.
 */
class JumpToTailPill : public QToolButton
{
    Q_OBJECT

public:
    enum class ArrowDirection
    {
        Down, // New rows arrive at the bottom.
        Up,   // New rows arrive at the top.
    };

    explicit JumpToTailPill(QWidget *parent);

    /**
     * @brief Shows a number of new rows, or hides the button for none.
     *
     * A number above 999 is shown as 999+. It emits contentSizeChanged, so that the button can be placed again.
     */
    void SetCount(int count);

    /** @brief Points the arrow down or up. */
    void SetArrowDirection(ArrowDirection direction);

    [[nodiscard]] ArrowDirection Direction() const noexcept
    {
        return mDirection;
    }

    [[nodiscard]] int Count() const noexcept
    {
        return mCount;
    }

signals:
    /** @brief Emitted when the text has changed, and with it perhaps the size that the button wants. */
    void contentSizeChanged();

protected:
    /** @brief Takes the colors of a new theme or style. */
    void changeEvent(QEvent *event) override;

private:
    /** @brief Sets the text and the accessible name for the current number. */
    void RebuildText();

    /** @brief Paints the arrow in the color of the text, for the resolution of the screen. */
    void RefreshIcon();

    /** @brief Sets the style sheet with the colors of the current palette. */
    void ApplyStyleSheet();

    /** @brief Fades to an opacity, from where a running fade is. */
    void FadeTo(qreal endOpacity);

    QGraphicsOpacityEffect *mOpacity = nullptr;
    QPropertyAnimation *mFade = nullptr;
    int mCount = 0;
    ArrowDirection mDirection = ArrowDirection::Down;

    /**
     * @brief Set while the style sheet is applied. Qt announces a new style then, which would apply it again without
     * end.
     */
    bool mApplyingPalette = false;
};

} // namespace logapp
