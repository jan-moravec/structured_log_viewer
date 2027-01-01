/**
 * @brief The list of values to tick, for a condition on a column with few different values.
 *
 * ConditionForm contains one for its conditions with values. It offers what an enumeration column holds, or the names
 * of the levels for a level column. A value of the condition that the log does not have stays in the list, so editing
 * the condition does not lose it.
 */
#pragma once

#include <loglib/config/filter_expression.hpp>

#include <QStringList>
#include <QWidget>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

class QLabel;
class QLineEdit;
class QListView;
class QPushButton;
class QSortFilterProxyModel;
class QStandardItemModel;

namespace logapp
{

class LogModel;

/** @brief A list with check boxes, a field to search it, and buttons that tick or untick all that it shows. */
class ValueListFields : public QWidget
{
    Q_OBJECT

public:
    /** @brief Creates an empty list. The model gives the values and must outlive the widget. */
    explicit ValueListFields(const LogModel &model, QWidget *parent = nullptr);

    /**
     * @brief Offers the values of a column and ticks those of the condition. Sends no edited.
     *
     * In a column that can hold levels, the name of a level ticks every spelling of it, unless only the exact values
     * are meant, as in EnumerationCondition.
     *
     * @param column The column, or nothing if the log does not have it. Then only the values of the condition are
     * listed.
     */
    void SetValues(std::optional<std::size_t> column, const loglib::EnumerationCondition &condition);

    /**
     * @brief Offers what a live log brought since SetValues, with the same arguments. Sends no edited.
     *
     * The listed values keep their places and new ones follow them, so that nothing moves under the hands of the user.
     */
    void UpdateValues(std::optional<std::size_t> column, const loglib::EnumerationCondition &condition);

    /** @brief The ticked values, also those that the search hides, in the order of the list. */
    [[nodiscard]] std::vector<std::string> Checked() const;

signals:
    /** @brief The user ticked or unticked values. */
    void edited();

private:
    /** @brief Fills the list. The values of first come before the others, in this order. */
    void Fill(
        std::optional<std::size_t> column, const loglib::EnumerationCondition &condition, const QStringList &first
    );

    /** @brief Adds an entry. Its value is what Checked returns for it. */
    void AddValue(const QString &text, const std::string &value, bool checked);

    /** @brief Adds the names of the six levels. A level that the column has not shown yet is in italics. */
    void AddLevels(std::size_t column);

    /** @brief Adds the values that the dictionary of the column holds: those of first, then by the alphabet. */
    void AddDictionary(std::size_t column, const QStringList &first);

    /** @brief Ticks every entry that the search shows, or unticks it. */
    void CheckShown(bool checked);

    /** @brief Says how many entries are ticked, or that there are none to tick. */
    void UpdateCount();

    const LogModel &mModel;

    QLineEdit *mSearch;
    QPushButton *mSelectAll;
    QPushButton *mClearAll;
    QLabel *mCount;
    QListView *mView;
    QLabel *mEmpty;
    QStandardItemModel *mValues;
    QSortFilterProxyModel *mShown;

    // Set while the list is filled, or while many entries change at once.
    bool mLoading = false;
};

} // namespace logapp
