/**
 * @brief The highlight rules of a session, compiled for the current columns.
 *
 * LogModel asks it for the rule of every row it paints, so the answers are worked out when rows arrive and kept.
 */
#pragma once

#include <loglib/config/log_configuration.hpp>

#include <QObject>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace loglib
{
class LogTable;
} // namespace loglib

/**
 * @brief Finds the highlight rule that applies to each row.
 *
 * A rule names its column by keys, so it keeps working when columns move or another file is loaded. A rule whose column
 * is missing stays in the list without any effect. If several rules match a row, the last one in the list wins.
 *
 * The owner reports every change: SetRules for new rules, RebindColumns for changed columns, OnRowsAppended and
 * OnRowsEvicted for rows, and ClearMatches when the table is reset. LogModel paints the result over the level color,
 * and an anchor over both.
 */
class HighlightRuleSet : public QObject
{
    Q_OBJECT

public:
    explicit HighlightRuleSet(QObject *parent = nullptr);
    ~HighlightRuleSet() override;

    HighlightRuleSet(const HighlightRuleSet &) = delete;
    HighlightRuleSet &operator=(const HighlightRuleSet &) = delete;
    HighlightRuleSet(HighlightRuleSet &&) = delete;
    HighlightRuleSet &operator=(HighlightRuleSet &&) = delete;

    /**
     * @brief Replaces the rules.
     *
     * The matches are worked out again if table is given. Emits rulesChanged and then matchesChanged.
     */
    void SetRules(
        std::vector<loglib::HighlightRule> rules,
        const std::vector<loglib::Column> &columns,
        const loglib::LogTable *table
    );

    /**
     * @brief Compiles the same rules for changed columns.
     *
     * Call it after new keys, a new column type or a grown dictionary, so that a rule can start or stop to apply.
     */
    void RebindColumns(const std::vector<loglib::Column> &columns, const loglib::LogTable *table);

    /** @brief Finds the rules for rows that were just appended to the table. Both row numbers are inclusive. */
    void OnRowsAppended(const loglib::LogTable &table, std::size_t firstNewRow, std::size_t lastNewRow);

    /**
     * @brief Forgets removed rows and moves the later ones up. Both row numbers are inclusive.
     *
     * It does not emit matchesChanged, because the view repaints for the removed rows anyway.
     */
    void OnRowsEvicted(std::size_t first, std::size_t last);

    /** @brief Forgets the rule of every row but keeps the rules for the next log. */
    void ClearMatches();

    /** @brief The rules in their order, of which the last match wins. */
    [[nodiscard]] const std::vector<loglib::HighlightRule> &Rules() const noexcept;

    /** @brief The index of the rule that applies to a row, or nullopt if there is none. */
    [[nodiscard]] std::optional<std::size_t> LastMatchFor(std::size_t sourceRow) const noexcept;

    /**
     * @brief The number of rules that have no effect.
     *
     * Such a rule is turned off, its column is missing, or its condition is incomplete or does not fit the column.
     */
    [[nodiscard]] std::size_t InactiveCount() const noexcept;

    /** @brief Whether there are no rules at all. */
    [[nodiscard]] bool Empty() const noexcept;

    /** @brief Whether at least one rule can match, even if no row was checked yet. */
    [[nodiscard]] bool HasActiveRules() const noexcept;

    /** @brief The column of each rule, or -1 if the log does not have it. For tests. */
    [[nodiscard]] const std::vector<int> &ResolvedColumnsForTest() const noexcept;

signals:
    /** @brief The rules were compiled. The count is that of the rules without effect. */
    void rulesChanged(std::size_t inactiveCount);

    /** @brief The rule of some rows may have changed. LogModel repaints the whole table. */
    void matchesChanged();

private:
    struct CompiledRule;

    /**
     * @brief Compiles one rule.
     *
     * @return Nothing if the rule is turned off, has no column or no table, or if its condition is incomplete or does
     * not fit the column.
     */
    static std::optional<CompiledRule> CompileRule(
        const loglib::HighlightRule &rule, int resolvedColumn, const loglib::LogTable *table
    );

    /** @brief Finds the column that has all the given keys, or -1 if there is none or keys is empty. */
    static int ResolveColumnByKeys(
        const std::vector<std::string> &keys, const std::vector<loglib::Column> &columns
    ) noexcept;

    /** @brief Compiles every rule and counts those with and without effect. */
    void RecompileAll(const std::vector<loglib::Column> &columns, const loglib::LogTable *table);

    /** @brief Finds the rules for rows first to last, both inclusive. mRowMatch must already have a place for them. */
    void EvaluateRows(const loglib::LogTable &table, std::size_t first, std::size_t last);

    /** @brief Finds the rules for all rows of the table. */
    void RebuildAllMatches(const loglib::LogTable &table);

    std::vector<loglib::HighlightRule> mRules;

    /** @brief One entry for each rule, null for a rule without effect. */
    std::vector<std::unique_ptr<CompiledRule>> mCompiled;

    /** @brief The column of each rule, or -1 if it has none. */
    std::vector<int> mResolvedColumn;

    /**
     * @brief The rule of each row, or -1 for none.
     *
     * Two bytes for each row are enough for more rules than anyone writes.
     */
    std::vector<std::int16_t> mRowMatch;

    std::size_t mInactiveCount = 0;
    std::size_t mActiveCount = 0;
};
