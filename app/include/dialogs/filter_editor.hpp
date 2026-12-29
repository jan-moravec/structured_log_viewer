#pragma once

#include "models/log_model.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/filter_expression.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDate>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QListView>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStringList>
#include <QTime>
#include <QTimeEdit>
#include <QVBoxLayout>

#include <optional>
#include <string>
#include <vector>

class QDialogButtonBox;
class QEvent;
class ThemeControl;

class FilterEditor : public QDialog
{
    Q_OBJECT

public:
    /// @p theme drives the palette-aware warning colour and the
    /// `themeChanged` signal that drops stale warning styles after
    /// a theme flip. `nullptr` is supported for legacy test sites
    /// that construct a `FilterEditor` without a theme; the
    /// palette-derived fallback in `IsDarkBase` still picks a
    /// legible warning colour, and no signal connect is wired.
    FilterEditor(const LogModel &model, QString filterID, ThemeControl *theme = nullptr, QWidget *parent = nullptr);

    /** @brief Shows a filter, so that it can be changed. Ignored if the log has no such column. */
    void Load(const loglib::FilterCondition &condition);

    /** @brief Chooses whether the filter hides the rows that match, or shows only them. A new editor shows them. */
    void SetHidesMatches(bool hidesMatches);

    /// Preselect a column on a fresh editor (no filter payload).
    /// Used by the header right-click "Add filter on ..." entry.
    /// No-op when @p row is out of range or hidden.
    void SetInitialColumn(int row);

    int GetRowToFilter() const;
    QString GetStringToFilter() const;
    int GetMatchType() const;
    QStringList GetSelectedEnumValues() const;
    std::optional<double> GetNumericRangeMin() const;
    std::optional<double> GetNumericRangeMax() const;
    bool GetBooleanIncludeTrue() const;
    bool GetBooleanIncludeFalse() const;

protected:
    void changeEvent(QEvent *event) override;

signals:
    /**
     * @brief Reports the filter that the user confirmed. The dialog closes after it.
     *
     * The dialog refuses what would hide every row or none, such as a range without limits or a regular expression that
     * does not compile. So the condition can be used as it is. hidesMatches says whether the filter hides the rows
     * that match the condition.
     */
    void submitted(const QString &filterId, const loglib::FilterCondition &condition, bool hidesMatches = false);

private:
    const LogModel &mModel;
    const QString mFilterID;

    QStackedWidget *mStackedWidget;
    QComboBox *mEffectComboBox;
    QComboBox *mRowComboBox;
    /** @brief The keys of the listed columns, in the order of the list. */
    std::vector<std::vector<std::string>> mColumnKeys;
    QLineEdit *mStringLineEdit;
    QComboBox *mMatchTypeComboBox;

    QDateEdit *mBeginDateEdit;
    QTimeEdit *mBeginTimeEdit;
    QDateEdit *mEndDateEdit;
    QTimeEdit *mEndTimeEdit;

    /// Time page: when checked, disables the matching date/time edits
    /// and makes `OkClicked` emit `std::nullopt` for that bound. Using
    /// `nullopt` (rather than INT64 sentinels) preserves the open bound
    /// across Edit -> OK round-trips.
    QCheckBox *mBeginUnboundedCheckBox;
    QCheckBox *mEndUnboundedCheckBox;
    /** @brief The exact limits last loaded into the Time page. The edits show them cut to milliseconds. */
    std::optional<qint64> mLoadedBegin;
    std::optional<qint64> mLoadedEnd;

    /// Multi-select picker for `Type::Enumeration` columns. Items are
    /// alphabetised; Select/Clear All operate on visible rows only.
    QListView *mEnumValuesView;
    QStandardItemModel *mEnumValuesModel;
    QSortFilterProxyModel *mEnumValuesProxy;
    QLineEdit *mEnumSearchEdit;
    QPushButton *mEnumSelectAllButton;
    QPushButton *mEnumClearAllButton;
    QLabel *mEnumSelectionCount;
    /// Shown when the dictionary is empty; OK stays disabled while visible.
    QLabel *mEnumEmptyPlaceholder;

    /// Numeric-range page: an empty line edit on either side means
    /// "unbounded" on that side; `OnOkClicked` rejects only the
    /// both-empty case (which would match every numeric row).
    QLineEdit *mNumericMinEdit;
    QLineEdit *mNumericMaxEdit;

    /// Boolean page: one checkbox per side (independent toggles --
    /// user may pick either, both, or neither).
    QCheckBox *mBoolIncludeTrue;
    QCheckBox *mBoolIncludeFalse;

    QPushButton *mOkButton;
    QDialogButtonBox *mButtons;

    /** @brief Asks for the values of a column with yes and no. It names the column. */
    QLabel *mBooleanQuestion;

    /** @brief Says why the pattern cannot be used. Hidden while there is no problem. */
    QLabel *mProblemLabel;

    /** @brief The labels in front of the fields, which get the same width on all pages. */
    QList<QLabel *> mFieldLabels;

    /** @brief What a filter does with a value, as the pages of the dialog describe it. */
    using Test = decltype(loglib::FilterCondition::test);

    /** @brief Reads the page for a column. Marks the wrong field and returns nothing if the input cannot be used. */
    [[nodiscard]] std::optional<Test> ReadPage(const loglib::Column &column);
    [[nodiscard]] std::optional<Test> ReadTimes();
    [[nodiscard]] std::optional<Test> ReadValues(const loglib::Column &column);
    [[nodiscard]] std::optional<Test> ReadNumbers();
    [[nodiscard]] std::optional<Test> ReadBooleans();
    [[nodiscard]] std::optional<Test> ReadText();

    /**
     * @brief Ticks the values of a filter in the list for a column. A value that the list does not offer is skipped.
     *
     * In a column that can hold levels, the name of a level ticks every spelling of it, unless only the exact values
     * are meant, as in EnumerationCondition.
     */
    void TickValues(int row, const QStringList &selectedValues, bool exactValues);

    void SetNumbers(const loglib::NumberCondition &numbers);

    void SetupLayout();
    void AlignFields();

    /** @brief Gives the dialog the height of the page on show. */
    void FitToPage();

    /** @brief Reports a regular expression that cannot be used, while the user types. */
    void CheckPattern();
    void UpdateOkButton();
    /// Push @p begin / @p end into the Time page; `std::nullopt` checks
    /// the matching unbounded checkbox and disables its date/time edits.
    void SetBeginEnd(std::optional<qint64> begin, std::optional<qint64> end);
    /**
     * @brief Returns the time for one side of the range.
     *
     * The edits show local time in milliseconds, which cannot express every time: microseconds are cut, and an hour
     * that occurs twice when the clocks go back looks the same both times. So while the edits still show the loaded
     * time, the loaded time itself is returned, and a row at the limit still matches.
     */
    [[nodiscard]] qint64 TimeLimitFromEdits(const QDate &date, const QTime &time, std::optional<qint64> loaded) const;
    /** @brief Removes the limits that SyncTimeLimits puts on the date and time edits. */
    void ClearTimeLimits();
    /**
     * @brief Limits the date and time edits so that the end is not before the begin.
     *
     * There is no limit while either side is unbounded.
     */
    void SyncTimeLimits();
    /// Repopulate the enum picker from the column's current dictionary.
    void PopulateEnumValues(int columnIndex);
    /// Populate the enum picker with the six canonical level names
    /// (Trace..Fatal). Predicate construction later translates these
    /// back to raw dictionary entries via the column's `LevelRankCache`.
    void PopulateLevelValues(int columnIndex);
    /// Refresh the "N of M selected" label and OK gating.
    void UpdateEnumSelectionCount();
    /// Drop the red warning border from the empty-submit guard.
    void ClearWarningStyles();
    /// Converts UTC epoch microseconds to display-zone wall-clock fields,
    /// held in a UTC `QDateTime` so Qt applies no zone of its own.
    QDateTime ConvertToQDateTime(qint64 timestamp) const;
    /// Reads @p date and @p time as display-zone wall clock and returns
    /// UTC epoch microseconds.
    qint64 ConvertToTimeStamp(const QDate &date, const QTime &time) const;

private slots:
    void OnOkClicked();
    void UpdateSelectedColumn(int index);

    /// Fills the value list again when the column on show changes between
    /// `Type::Level` and `Type::Enumeration`, and keeps the ticks.
    void OnEnumColumnsChanged(EnumColumnsChangeReason reason, int columnIndex);

    /**
     * @brief Lists the columns of the model again and keeps the selected one.
     *
     * The position in the list is the column index of the submitted filter, so the list has to follow the model.
     */
    void RefreshColumns();
};
