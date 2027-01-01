#pragma once

#include <QFont>
#include <QList>
#include <QPair>
#include <QString>
#include <QWidget>
#include <Qt>

#include <cstdint>
#include <optional>

class QCheckBox;
class QLabel;
class QMenu;
class QPlainTextEdit;
class QPoint;
class QPushButton;
class QResizeEvent;
class QTableWidget;
class QTimer;
class QVBoxLayout;

namespace logapp
{

class FieldNameColumn;
class LogModel;
class RememberedState;

/// Item-data role flagging the muted em-dash "empty value"
/// placeholder so consumers can tell a synthetic placeholder from a
/// real value that happens to be an em-dash. Exported so tests don't
/// hand-spell `Qt::UserRole + 1`.
constexpr int RECORD_DETAILS_EMPTY_PLACEHOLDER_ROLE = Qt::UserRole + 1;

/// Data for one record-detail view. `valid == false` means the view
/// shows `placeholderText` instead.
///
/// `rawJson` is the on-disk line bytes (UTF-8 decoded) -- "Copy raw
/// JSON" pushes this verbatim. `formattedJson` is the pretty-printed
/// rendering shown in the widget.
///
/// `anchorColorIndex` / `anchorNote` describe an anchor on the row
/// (if any). Both are captured at snapshot time:
///   - `anchorColorIndex == nullopt` : row has no anchor.
///   - `anchorColorIndex.value()`    : palette slot.
///   - `anchorNote`                  : one-line note (empty if unset).
///
/// Live vs. snapshot: the on-screen dock re-runs
/// `BuildRecordDetailsContent` on every anchor signal, so its
/// subline and "Copy as key/value" payload track the manager in
/// real time. Popped-out snapshot windows hold a frozen copy by
/// design (they're for side-by-side comparison), so their subline
/// reflects pin-time state -- re-open to refresh.
///
/// All strings are owned, so a snapshot keeps rendering after the
/// underlying `LogModel` mutates or goes away.
struct RecordDetailsContent
{
    QString summary;
    QList<QPair<QString, QString>> fields;
    QString rawJson;
    QString formattedJson;
    bool valid = false;
    QString placeholderText;
    std::optional<std::uint8_t> anchorColorIndex;
    QString anchorNote;
};

/// Snapshot @p sourceRow of @p model. Out-of-range rows produce an
/// invalid content with `placeholderText` set.
[[nodiscard]] RecordDetailsContent BuildRecordDetailsContent(const LogModel &model, int sourceRow);

/// Default "select a row" placeholder. Single source of truth so the
/// three call sites (dock, snapshot window, builder) stay in sync.
[[nodiscard]] QString DefaultRecordDetailsPlaceholder();

/// Placeholder for a pinned record that has been evicted from the
/// model (streaming FIFO). Distinct from the default placeholder so
/// the user can tell "never picked anything" from "what I picked is
/// gone".
[[nodiscard]] QString EvictedRecordPlaceholder();

/// Renders one `RecordDetailsContent` as a summary label, a key/value
/// table, and the raw JSON that a check box shows. The widget itself knows
/// nothing about `LogModel`: the dock refreshes it on selection
/// change, snapshot windows feed it a frozen content, and tests can
/// drive it with a hand-built one.
class RecordDetailsWidget : public QWidget
{
    Q_OBJECT

public:
    explicit RecordDetailsWidget(RememberedState &remembered, QWidget *parent = nullptr);

    /// Replace the displayed content. Idempotent.
    void SetContent(const RecordDetailsContent &content);

    [[nodiscard]] const RecordDetailsContent &Content() const noexcept
    {
        return mContent;
    }

    /// Show / hide the "Open in new window" button. Defaults to
    /// visible; snapshot windows hide it.
    void SetOpenInNewWindowVisible(bool visible);

    /**
     * @brief Gives the check box and the buttons access keys.
     *
     * Only a window of its own should do this. In a panel of the main window, the keys would get in the way of those of
     * the menus.
     */
    void UseAccessKeys();

    /** @brief Sets the font of the field values and of the raw record. Everything else keeps the font of the menus. */
    void SetLogFont(const QFont &font);

    /// Re-render the displayed content against the current
    /// palette. Cell brushes are snapshotted at `SetContent` time
    /// (placeholder rows stash `QPalette::PlaceholderText` on the
    /// item), so theme changes need this nudge. Idempotent.
    void RefreshPalette();

signals:
    /// User clicked "Open in new window". The owner builds a snapshot
    /// `RecordDetailsWindow`.
    void openInNewWindowRequested();

    /** @brief The menu of a field opens. Listeners can add entries. The fields are in the order of the columns. */
    void fieldMenuOpening(QMenu *menu, int field);

protected:
    /// Reflow wrapped row heights when the value column's width
    /// changes; otherwise long messages clip to one row.
    void resizeEvent(QResizeEvent *event) override;

private slots:
    void ShowFieldMenu(const QPoint &position);
    void CopyAsJsonClicked() const;
    void CopyAsKeyValueClicked() const;
    /// Ctrl+C inside the fields table. Writes selected cells as TSV,
    /// reading the underlying field text so the em-dash placeholder
    /// for empty values isn't copied verbatim.
    void CopyFieldsSelectionToClipboard() const;

private:
    /** @brief Creates the lines above the fields: the summary, the anchor and what to do when there is no record. */
    void CreateLabels(QVBoxLayout *layout);

    /** @brief Creates the table of the fields, with its copy shortcut and its menu. */
    void CreateFieldsTable(RememberedState &remembered);

    /** @brief Creates the check box for the original line, and the line itself. */
    void CreateRawText(QVBoxLayout *layout);

    void CreateButtons(QVBoxLayout *layout);

    /** @brief Creates the timer that fits the rows to their text again after the width changed. */
    void CreateReflowTimer();

    void PopulateUi();

    /** @brief Says whether the record has an anchor, and shows its note. */
    void ShowAnchorLine();

    void FillFieldsTable();

    /** @brief Shows the original line, if the record still has it and the user wants to see it. */
    void ShowRawText();

    /** @brief Writes the texts of the check box and the buttons, with their access keys if they have some. */
    void UpdateTexts();

    /// Recompute the muted italic foreground for the anchor-note
    /// subline from the current app palette. Called from the ctor
    /// and from `RefreshPalette` so the colour tracks theme flips.
    void ApplyAnchorNoteLabelPalette();

    RecordDetailsContent mContent;

    /** @brief The font of log text. It is the font of the menus until SetLogFont is called. */
    QFont mLogFont;

    QLabel *mSummaryLabel = nullptr;
    /// Italic subline under the summary that shows the anchor note.
    /// Hidden when the pinned row isn't anchored; anchored-without-
    /// note shows a low-key "Anchored" so the status is legible.
    QLabel *mAnchorNoteLabel = nullptr;
    QLabel *mPlaceholderLabel = nullptr;
    QTableWidget *mFieldsTable = nullptr;
    FieldNameColumn *mNameColumn = nullptr;
    QCheckBox *mRawCheckBox = nullptr;
    QPlainTextEdit *mRawEdit = nullptr;
    QPushButton *mCopyJsonButton = nullptr;
    QPushButton *mCopyKvButton = nullptr;
    QPushButton *mOpenInNewWindowButton = nullptr;

    /// User's preferred expand/collapse state, kept separate from
    /// `mRawCheckBox->isChecked()` so a record with no raw bytes (forced
    /// unchecked) doesn't overwrite the user's intent. Restored on
    /// the next record that has raw bytes. `mSuppressRawToggleHandler`
    /// gates programmatic toggles so they don't update the preference.
    bool mUserPrefersRawExpanded = false;
    bool mSuppressRawToggleHandler = false;
    bool mHasAccessKeys = false;

    /// Debounces `resizeRowsToContents` (O(rows * cells)) during a
    /// horizontal drag, which can emit dozens of resize events per
    /// frame. Single-shot per resize burst.
    QTimer *mResizeReflowTimer = nullptr;
};

} // namespace logapp
