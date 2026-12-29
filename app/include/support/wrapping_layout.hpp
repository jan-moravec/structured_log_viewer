/**
 * @brief A row of widgets that continues in the next row when the window is too narrow.
 *
 * QHBoxLayout makes a panel at least as wide as all of its buttons together, which takes the space from the log table.
 * With WrappingLayout the widest button decides. Record Details uses it for its buttons, whose width depends on the
 * font and the language.
 */
#pragma once

#include <QLayout>
#include <QLayoutItem>
#include <QList>
#include <QRect>
#include <QSize>

class QWidget;

namespace logapp
{

/**
 * @brief Places widgets at their preferred size from the start of the line, in as many rows as they need.
 *
 * Hidden widgets take no space. The rows start at the right in a right-to-left language.
 */
class WrappingLayout : public QLayout
{
    Q_OBJECT

public:
    /**
     * @brief Creates an empty layout.
     * @param parent The widget to arrange, or nullptr if this layout is added to another one.
     */
    explicit WrappingLayout(QWidget *parent = nullptr);
    ~WrappingLayout() override;

    WrappingLayout(const WrappingLayout &) = delete;
    WrappingLayout &operator=(const WrappingLayout &) = delete;
    WrappingLayout(WrappingLayout &&) = delete;
    WrappingLayout &operator=(WrappingLayout &&) = delete;

    void addItem(QLayoutItem *item) override;
    [[nodiscard]] int count() const override;
    [[nodiscard]] QLayoutItem *itemAt(int index) const override;
    QLayoutItem *takeAt(int index) override;
    [[nodiscard]] Qt::Orientations expandingDirections() const override;
    [[nodiscard]] bool hasHeightForWidth() const override;
    [[nodiscard]] int heightForWidth(int width) const override;

    /** @brief The size of the widest widget. The height for more rows comes from heightForWidth. */
    [[nodiscard]] QSize minimumSize() const override;

    /** @brief The size with all widgets in one row. */
    [[nodiscard]] QSize sizeHint() const override;
    void setGeometry(const QRect &area) override;

private:
    /** @brief Goes through the rows and returns their height. Moves the widgets only if move is true. */
    int Arrange(const QRect &area, bool move) const;

    QList<QLayoutItem *> mItems;
};

} // namespace logapp
