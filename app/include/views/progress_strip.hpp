/**
 * @brief The line under a table that shows how far loading or exporting is, with a way to cancel it.
 *
 * LogSessionView has one for each tab, so a tab in the background can cancel its own operation. ProgressPresenter
 * decides what it shows.
 */
#pragma once

#include <QWidget>

class QLabel;
class QProgressBar;
class QPushButton;
class QString;

namespace logapp
{

/** @brief A text, a progress bar and a Cancel button. It starts hidden. */
class ProgressStrip : public QWidget
{
    Q_OBJECT

public:
    explicit ProgressStrip(QWidget *parent = nullptr);

    /**
     * @brief Shows the strip with this text and this progress.
     *
     * @param percent From 0 through 100, or a negative value if the end is not known.
     */
    void ShowProgress(const QString &label, int percent);

    /** @brief Hides the strip and forgets the progress, so the next operation does not start from it. */
    void HideProgress();

    /** @brief The button that cancels the operation. */
    [[nodiscard]] QPushButton *CancelButton() const noexcept
    {
        return mCancel;
    }

signals:
    /** @brief The user wants to cancel the operation. */
    void cancelRequested();

private:
    QLabel *mLabel;
    QProgressBar *mBar;
    QPushButton *mCancel;
};

} // namespace logapp
