/**
 * @brief The fields of one condition: the column and the test on its value.
 *
 * Filters and highlight rules store the same loglib::FilterCondition, and both editors use this form for it.
 * FilterEditor adds what a filter does with the rows, and HighlightRulesEditor adds the list of rules and their looks.
 * TimeRangeFields and ValueListFields are the parts of the form with logic of their own.
 */
#pragma once

#include <loglib/config/column.hpp>
#include <loglib/config/filter_expression.hpp>

#include <QList>
#include <QString>
#include <QWidget>

#include <cstddef>
#include <initializer_list>
#include <optional>

namespace loglib
{
class LogTable;
} // namespace loglib
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QStackedWidget;

namespace logapp
{

class LogModel;
class TimeRangeFields;
class ValueListFields;

/** @brief Edits a condition on a column of one log. */
class ConditionForm : public QWidget
{
    Q_OBJECT

public:
    /** @brief What the condition is for. A rule can also test the text of a typed column. */
    enum class Use
    {
        Filter,
        HighlightRule,
    };

    /** @brief Creates the form with a new test of the first column. The model must outlive the form. */
    ConditionForm(const LogModel &model, Use use, QWidget *parent);

    /** @brief Shows a condition. It stays as it is until the user changes it. Sends no changed. */
    void SetCondition(const loglib::FilterCondition &condition);

    /** @brief The condition as the form has it. */
    [[nodiscard]] const loglib::FilterCondition &Condition() const noexcept
    {
        return mCondition;
    }

    /** @brief Selects a column as if the user did, with a new test of its kind. Sends no changed. */
    void PickColumn(int column);

    /** @brief Says what is missing or wrong, or is empty if the condition can be used. */
    [[nodiscard]] QString Problem() const;

    /** @brief Says what is wrong with a condition for the columns of a table, or is empty. */
    [[nodiscard]] static QString ProblemOf(
        const loglib::FilterCondition &condition, const loglib::LogTable &table, Use use
    );

    /** @brief Gives the labels of the form and these others the same width. Call it again after a change of the font.
     */
    void AlignLabels(std::initializer_list<QLabel *> others);

    /** @brief The last field in the order of the Tab key. */
    [[nodiscard]] QWidget *LastField() const;

signals:
    /** @brief The user changed the condition. */
    void changed();

    /** @brief Other fields show now, so the form has another size. */
    void fieldsShown();

private:
    /** @brief Creates the fields of each kind of test, one page for each. */
    void CreatePages();
    [[nodiscard]] QWidget *CreateTextPage();
    [[nodiscard]] QWidget *CreateNumberPage();
    [[nodiscard]] QWidget *CreateBooleanPage();

    /** @brief Where the column of the condition is, or nothing if the log does not have it. */
    [[nodiscard]] std::optional<std::size_t> Column() const;

    /** @brief The type of a column, or nothing if the log does not have it. */
    [[nodiscard]] std::optional<loglib::ColumnType> ColumnTypeOf(std::optional<std::size_t> column) const;

    /** @brief Fills the list of columns and selects that of the condition. */
    void ShowColumns();

    /** @brief Shows the fields of the kind of test, filled from the condition. */
    void ShowFields();

    /** @brief Fills the list of the kinds of test, which only a rule for a typed column has. */
    void ShowKinds();

    /** @brief Shows only the page of the kind of test, which gives the form its size. */
    void ShowPage();

    /** @brief A new test of a kind, which the user then completes. */
    [[nodiscard]] decltype(loglib::FilterCondition::test) NewTest(std::size_t kind) const;

    void OnColumnPicked(int column);
    void OnKindPicked(int index);

    /** @brief Applies a change that the user made in the fields of one kind of test. */
    template <typename Test, typename Change> void Edit(Change change);

    /** @brief Says below the text that an empty one finds empty cells. */
    void UpdateNote();

    const LogModel &mModel;
    const Use mUse;
    loglib::FilterCondition mCondition;

    // Set while the fields are filled, because they report that as changes too.
    bool mLoading = false;

    // The type that the column had when the fields were filled.
    std::optional<loglib::ColumnType> mShownType;

    QComboBox *mColumns = nullptr;
    QLabel *mKindLabel = nullptr;
    QComboBox *mKinds = nullptr;
    QStackedWidget *mPages = nullptr;

    QComboBox *mTextMatch = nullptr;
    QLineEdit *mText = nullptr;
    QLabel *mNote = nullptr;
    TimeRangeFields *mTimes = nullptr;
    QLineEdit *mMin = nullptr;
    QLineEdit *mMax = nullptr;
    ValueListFields *mValues = nullptr;
    QLabel *mQuestion = nullptr;
    QCheckBox *mTrue = nullptr;
    QCheckBox *mFalse = nullptr;

    QList<QLabel *> mLabels;
};

} // namespace logapp
