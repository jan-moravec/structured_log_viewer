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

/// Modal text editor for boolean filter expressions
/// (`loglib::ParseQuery` grammar).
///
/// Every keystroke re-parses; the status label says that the query
/// is valid, or what is wrong and where, and OK is enabled only on a
/// clean parse. A column that the log does not have gives a warning. Callers seed the field via `LoadFromExpression`
/// before `exec()` and read `Result()` on `Accepted`.
class AdvancedFilterEditor : public QDialog
{
    Q_OBJECT

public:
    /// @p timeZone is the zone in which the query text reads times that carry no offset.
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

    /// Seed the field from @p expression via `FormatExpression`.
    /// Match-all renders as the empty string.
    void LoadFromExpression(const loglib::FilterExpression &expression);

    /// Last successfully-parsed expression, or `nullopt` before any
    /// clean parse.
    [[nodiscard]] std::optional<loglib::FilterExpression> Result() const;

    /// Direct text setter/getter for tests and pre-stringified callers.
    void SetQueryText(const QString &text);
    [[nodiscard]] QString QueryText() const;

protected:
    /** @brief Keeps the help text and the colors of the query readable when the theme changes. */
    void changeEvent(QEvent *event) override;

private:
    void SetupLayout();
    /** @brief Makes the dialog high enough for the whole help text. */
    void GrowToFitHelp();
    /// `textChanged` slot: reparse and refresh status label + OK button.
    void ReparseAndUpdate();
    /// Wavy-underline the character at @p byteOffset (a
    /// `ValidationError::offset`) so the offender is visible in the
    /// text field, not just the status line.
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
