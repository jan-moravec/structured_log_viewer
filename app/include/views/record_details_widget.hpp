/**
 * @brief The fields of one record of a log.
 *
 * The panel of the record and the windows of single records show this widget. BuildRecordDetailsContent copies a row
 * into RecordDetailsContent, so the widget itself knows nothing about the log.
 */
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

/**
 * @brief A cell of the fields whose value is empty has this role set. It tells the dash for it apart from a value that
 * is a dash.
 */
constexpr int RECORD_DETAILS_EMPTY_PLACEHOLDER_ROLE = Qt::UserRole + 1;

/**
 * @brief What the widget shows about one record, or a text to show in its place.
 *
 * All of it is copied, so it stays the same when the log changes or is closed. The panel of the record makes it again
 * after a change.
 */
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

/** @brief Copies a row of the model of a session. A row that does not exist gives a text in place of a record. */
[[nodiscard]] RecordDetailsContent BuildRecordDetailsContent(const LogModel &model, int sourceRow);

/** @brief Returns the text that asks the user to select a row. */
[[nodiscard]] QString DefaultRecordDetailsPlaceholder();

/** @brief Returns the text that says that the chosen record is no longer in the log. */
[[nodiscard]] QString EvictedRecordPlaceholder();

/** @brief Shows a summary line, the fields of a record in a table and, behind a check box, its original line. */
class RecordDetailsWidget : public QWidget
{
    Q_OBJECT

public:
    explicit RecordDetailsWidget(RememberedState &remembered, QWidget *parent = nullptr);

    /** @brief Shows another record. */
    void SetContent(const RecordDetailsContent &content);

    [[nodiscard]] const RecordDetailsContent &Content() const noexcept
    {
        return mContent;
    }

    /** @brief Shows or hides the button that opens the record in a window of its own. It is shown at first. */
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

    /** @brief Takes the colors of the current palette. */
    void RefreshPalette();

signals:
    /** @brief Emitted when the user asks for the record in a window of its own. */
    void openInNewWindowRequested();

    /** @brief The menu of a field opens. Listeners can add entries. The fields are in the order of the columns. */
    void fieldMenuOpening(QMenu *menu, int field);

protected:
    /** @brief Fits the rows to their text again after the width changed. */
    void resizeEvent(QResizeEvent *event) override;

private slots:
    void ShowFieldMenu(const QPoint &position);
    void CopyAsJsonClicked() const;
    void CopyAsKeyValueClicked() const;
    /** @brief Copies the selected cells as text with tabs between the columns. An empty value is copied as nothing. */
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

    /** @brief Gives the line about the anchor the muted color of the current palette. */
    void ApplyAnchorNoteLabelPalette();

    RecordDetailsContent mContent;

    /** @brief The font of log text. It is the font of the menus until SetLogFont is called. */
    QFont mLogFont;

    QLabel *mSummaryLabel = nullptr;
    /** @brief The line below the summary that says that the record has an anchor, with its note. */
    QLabel *mAnchorNoteLabel = nullptr;
    QLabel *mPlaceholderLabel = nullptr;
    QTableWidget *mFieldsTable = nullptr;
    FieldNameColumn *mNameColumn = nullptr;
    QCheckBox *mRawCheckBox = nullptr;
    QPlainTextEdit *mRawEdit = nullptr;
    QPushButton *mCopyJsonButton = nullptr;
    QPushButton *mCopyKvButton = nullptr;
    QPushButton *mOpenInNewWindowButton = nullptr;

    /**
     * @brief Whether the user wants to see the original line. A record without one unchecks the box and leaves this as
     * it is.
     */
    bool mUserPrefersRawExpanded = false;
    bool mSuppressRawToggleHandler = false;
    bool mHasAccessKeys = false;

    /** @brief Fits the rows to their text once after the width has stopped changing. */
    QTimer *mResizeReflowTimer = nullptr;
};

} // namespace logapp
