/**
 * @brief The dialog for a filter that is written as a query.
 *
 * A query can combine conditions with AND, OR and NOT, which the fields of FilterEditor cannot. FilterController opens
 * the dialog and keeps the filter that it returns.
 */
#pragma once

#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QDialog>
#include <QFont>
#include <QString>

#include <cstddef>
#include <optional>

namespace loglib
{
struct LogConfiguration;
}
class QEvent;
class QLabel;
class QPlainTextEdit;
class QPushButton;

namespace logapp
{

class AdvancedFilterHighlighter;

/**
 * @brief Edits a filter expression as text, in the syntax of loglib::ParseQuery.
 *
 * The query is read again after each change. A line below says that it is valid, or what is wrong and where, and OK
 * works only for a valid one. A column that the log does not have gives a warning. Fill the field with
 * LoadFromExpression, and read Result after the dialog is accepted.
 */
class AdvancedFilterEditor : public QDialog
{
    Q_OBJECT

public:
    /** @brief Creates an empty dialog. Times in the query without an offset are read in the time zone. */
    explicit AdvancedFilterEditor(loglib::TimeZoneContext timeZone, QWidget *parent = nullptr);
    ~AdvancedFilterEditor() override = default;

    AdvancedFilterEditor(const AdvancedFilterEditor &) = delete;
    AdvancedFilterEditor &operator=(const AdvancedFilterEditor &) = delete;
    AdvancedFilterEditor(AdvancedFilterEditor &&) = delete;
    AdvancedFilterEditor &operator=(AdvancedFilterEditor &&) = delete;

    /**
     * @brief Tells the dialog which columns the log has, so that it can warn about others.
     *
     * Call it again when the columns change. Without it, there are no warnings.
     */
    void SetColumns(const loglib::ColumnLayout &columns);

    /** @brief Sets the font of the query. The field keeps room for a few lines of it. */
    void SetLogFont(const QFont &font);

    /** @brief Fills the field with an expression as text. An expression that keeps every row leaves it empty. */
    void LoadFromExpression(const loglib::FilterExpression &expression);

    /** @brief Returns the expression of the last valid query, or no value before there was one. */
    [[nodiscard]] std::optional<loglib::FilterExpression> Result() const;

    /** @brief Sets or returns the text of the field. */
    void SetQueryText(const QString &text);
    [[nodiscard]] QString QueryText() const;

protected:
    /** @brief Keeps the help text and the colors of the query readable when the theme changes. */
    void changeEvent(QEvent *event) override;

private:
    void SetupLayout();
    /** @brief Makes the dialog high enough for the whole help text. */
    void GrowToFitHelp();
    /** @brief Reads the query and updates the line below it and the OK button. */
    void ReparseAndUpdate();
    /** @brief Underlines the character at a byte offset of the query, so that a mistake can be seen in the text. */
    void HighlightErrorAt(const QString &queryText, std::size_t byteOffset);
    void ClearErrorHighlight();

    /** @brief Names the columns of the query that the log does not have. Empty if it has them all. */
    [[nodiscard]] QString DescribeUnknownColumns() const;

    QPlainTextEdit *mQueryEdit = nullptr;
    AdvancedFilterHighlighter *mHighlighter = nullptr;
    QLabel *mStatusLabel = nullptr;
    QLabel *mHelpLabel = nullptr;
    QPushButton *mOkButton = nullptr;
    std::optional<loglib::FilterExpression> mCachedResult;
    std::optional<loglib::ColumnLayout> mColumns;
    loglib::TimeZoneContext mTimeZone;
};

} // namespace logapp
