/**
 * @brief The panel with the histogram of the selected tab.
 *
 * It holds a HistogramModel and the HistogramWidget that paints it, and passes on what the user clicks there.
 * WindowDocks creates the dock and binds it to the selected tab.
 */
#pragma once

#include "models/histogram_model.hpp"

#include <QDockWidget>
#include <QPointer>

#include <cstddef>

class QCloseEvent;
class QShowEvent;

namespace logapp
{

class HistogramWidget;
class LogSession;
class LogSessionView;
class ThemeControl;
struct SessionBindContext;

/** @brief Shows how many rows of each level fall into each time span. */
class HistogramDock : public QDockWidget
{
    Q_OBJECT

public:
    /** @brief Creates a dock without a session. Bind gives it one. */
    explicit HistogramDock(const ThemeControl &theme, QWidget *parent = nullptr);

    /** @brief Returns the model of the histogram, which the dock owns. */
    [[nodiscard]] HistogramModel *Model() const noexcept
    {
        return mModel;
    }

    /**
     * @brief Shows the histogram of the session of a context.
     *
     * It takes over the bucket size that the view of the tab remembers. A hidden dock counts the rows when it is shown.
     * Nothing happens for the session that is shown already. The dock owns nothing of the context.
     */
    void Bind(const SessionBindContext &context);

    /** @brief Empties the histogram and lets go of the session. */
    void Unbind();

    /** @brief Returns the session that is shown, or null. */
    [[nodiscard]] LogSession *BoundSession() const noexcept;

signals:
    /** @brief Emitted when the user clicks a bar, with the index of its bucket. */
    void bucketClicked(std::size_t bucketIndex);

    /**
     * @brief Emitted when the user clicks the mark of an anchor, with the first anchored row of that place in the
     * model of the session.
     */
    void anchorClicked(int sourceRow);

    /** @brief Emitted when the user selects a time range. Both ends belong to it. */
    void timeRangeSelected(qint64 fromEpochMicros, qint64 toEpochMicros);

    /** @brief Emitted when the user closes the dock. */
    void closed();

protected:
    /** @brief Emits closed if the close goes through. */
    void closeEvent(QCloseEvent *event) override;
    /** @brief Counts the rows that arrived while the dock was hidden. */
    void showEvent(QShowEvent *event) override;

private:
    /** @brief Writes the bucket size that the user chose into the view of the tab. */
    void RememberBucketSize();

    QPointer<HistogramModel> mModel;
    HistogramWidget *mWidget = nullptr;

    // The session that the sources belong to.
    QPointer<LogSession> mBoundSession;

    // The view that keeps the choices of the user for that session.
    QPointer<LogSessionView> mView;

    // Defers a full rebuild until a hidden dock becomes visible.
    bool mDeferredRebuildOnShow = false;
};

} // namespace logapp
