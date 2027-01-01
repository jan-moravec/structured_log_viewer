#pragma once

#include "views/record_details_widget.hpp"

#include <QFont>
#include <QWidget>

namespace logapp
{

/// Top-level snapshot window for one log record. Holds a frozen
/// `RecordDetailsContent`; the widget never re-reads from the model,
/// so the snapshot survives FIFO eviction, `modelReset`, and even
/// the model itself being destroyed. Multiple windows can coexist
/// for side-by-side comparison. `Qt::WA_DeleteOnClose`; owners hold
/// `QPointer<RecordDetailsWindow>` for self-cleaning lists.
class RecordDetailsWindow : public QWidget
{
    Q_OBJECT

public:
    /// Construct a frozen snapshot view. The "Open in new window"
    /// button is hidden -- this *is* a new window.
    RecordDetailsWindow(const RecordDetailsContent &content, RememberedState &remembered, QWidget *parent = nullptr);

    /** @brief Sets the font of the field values and of the raw record. */
    void SetLogFont(const QFont &font);

    /// Re-render against the current palette. Called by
    /// `MainWindow`'s theme-change broadcast. Idempotent.
    void RefreshPalette();

private:
    RecordDetailsWidget *mWidget = nullptr;
};

} // namespace logapp
