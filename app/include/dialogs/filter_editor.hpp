/**
 * @brief The dialog that adds or edits one filter of a tab.
 *
 * ConditionForm has the fields of the condition. The dialog adds what the filter does with the rows that match, and
 * reports the result. FilterController opens it and hands the filter to the tab.
 */
#pragma once

#include <loglib/config/filter_expression.hpp>

#include <QDialog>
#include <QString>

class QComboBox;
class QEvent;
class QLabel;
class QPushButton;

namespace logapp
{

class ConditionForm;
class LogModel;
enum class EnumColumnsChangeReason;
class ThemeControl;

/** @brief Edits one filter on a column of one log. */
class FilterEditor : public QDialog
{
    Q_OBJECT

public:
    /**
     * @brief Creates the editor for a new filter.
     *
     * @param model The log whose columns the filter can be on. The dialog closes when the log is replaced.
     * @param filterID Reported with the filter, to say which one it is.
     * @param theme Gives the dialog its colors when the theme changes. Not owned.
     */
    FilterEditor(const LogModel &model, QString filterID, const ThemeControl &theme, QWidget *parent = nullptr);

    /** @brief Shows a filter, so that it can be changed. */
    void Load(const loglib::FilterCondition &condition);

    /** @brief Chooses whether the filter hides the rows that match, or shows only them. A new editor shows them. */
    void SetHidesMatches(bool hidesMatches);

    /** @brief Selects the column of a new filter. Ignored if there is no such column or it is hidden. */
    void SetInitialColumn(int column);

signals:
    /**
     * @brief Reports the filter that the user confirmed. The dialog closes after it.
     *
     * The dialog refuses what would hide every row or none, such as a range without limits or a regular expression that
     * does not compile. So the condition can be used as it is. hidesMatches says whether the filter hides the rows
     * that match the condition.
     */
    void submitted(const QString &filterId, const loglib::FilterCondition &condition, bool hidesMatches = false);

protected:
    void changeEvent(QEvent *event) override;

private:
    void OnOkClicked();

    /** @brief Says what is wrong with the condition, and disables OK while something is. */
    void UpdateProblem();

    /** @brief Starts the filter over when the column of a list of values turns into free text. */
    void FollowColumnType(EnumColumnsChangeReason reason, int column);

    /** @brief Gives the dialog the height of the fields on show. */
    void FitToForm();

    // The widgets are created in this order, which the Tab key follows.
    const LogModel &mModel;
    const QString mFilterID;
    QLabel *mEffectLabel;
    QComboBox *mEffect;
    ConditionForm *mForm;
    QLabel *mProblem;
    QPushButton *mOk;
};

} // namespace logapp
