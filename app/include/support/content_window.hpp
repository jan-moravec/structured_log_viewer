/**
 * @brief Gives windows with a long form the size of their content, as far as the screen allows.
 *
 * QScrollArea limits its size hints, whatever it shows, so a window around one opens too small and can be made too
 * narrow for its fields. ContentScrollArea reports what the form needs instead, and FitToContent uses it to choose the
 * first size of a window. Preferences and the regex templates editor use both.
 */
#pragma once

#include <QScrollArea>
#include <QSize>

class QEvent;
class QObject;
class QWidget;

namespace logapp
{

/**
 * @brief A scroll area that scrolls only from top to bottom and asks for the size of its content.
 *
 * It is never narrower than its content allows, also after the font changes. So there is no horizontal scroll bar.
 */
class ContentScrollArea : public QScrollArea
{
    Q_OBJECT

public:
    explicit ContentScrollArea(QWidget *parent = nullptr);

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    /** @brief The width of the frame and the vertical scroll bar, with the height of the frame. */
    [[nodiscard]] QSize Extra() const;
};

/**
 * @brief Resizes a window to its content and centers it over its owner. Call it when the window is first shown.
 *
 * The window stays within the screen of its owner. It gets the comfortable size if the content needs less.
 */
void FitToContent(QWidget &window, QSize comfortable = {});

} // namespace logapp
