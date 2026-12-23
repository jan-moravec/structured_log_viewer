/**
 * @brief Decides the type of every column and encodes the columns that hold only a few distinct strings.
 *
 * While rows arrive, ColumnTypeInference watches each undecided column. A column with few distinct short values is
 * promoted to an enumeration, and its values are replaced by small ids in an EnumDictionary. A column that grows too
 * many distinct values is demoted again. A column without such strings gets a number, boolean, string or Any type. It
 * also detects level columns and caches the rank of each level for sorting. It remembers which columns it has already
 * decided, so a column that stays Any because it mixes kinds of values is not examined again.
 *
 * LogTable owns one and turns what each call changed into its own report. The dictionaries themselves belong to the
 * LogData, so a row can turn its ids back into text through its source.
 *
 * This is part of the table module.
 */
#pragma once

#include "loglib/config/column.hpp"
#include "loglib/core/enum_dictionary.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/log_level.hpp"
#include "loglib/core/row_batch.hpp"
#include "loglib/core/transparent_string_hash.hpp"
#include "loglib/table/internal/column_key_id_cache.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace loglib
{
class ColumnLayout;
class LogData;
} // namespace loglib

namespace loglib::internal
{

/** @brief For each level, the raw dictionary values that mapped to it. */
using LevelValueMap = std::unordered_map<LogLevel, std::vector<std::string>>;

/**
 * @brief Values an undecided column needs before it can become an enumeration. Files and streams alike promote early,
 * so a viewer gets the enumeration filter while rows still arrive, and the value and length caps demote a bad guess.
 */
inline constexpr size_t ENUM_PROMOTION_MIN_ROWS = 2;

/**
 * @brief Share of the rows that may be wrong before a column loses its type: values that are too long or of the wrong
 * type in an enumeration column, and values that name no level in a Level column.
 */
inline constexpr double ENUM_HEALTH_TOLERANCE_RATIO = 0.01;

/** @brief Number of values to see before the tolerance ratio is applied. */
inline constexpr size_t ENUM_HEALTH_MIN_SAMPLES = 50;

/**
 * @brief How many distinct values that name a level there must be for each one that does not, for a column to be a
 * Level column however often the others occur.
 */
inline constexpr size_t LEVEL_DICT_TOLERANCE_RATIO = 4;

/**
 * @brief Collects the evidence for turning one undecided column into an enumeration.
 *
 * It remembers up to cap distinct values, and is killed when a new value would exceed the cap. Values that are too
 * long are only counted. The numeric and boolean counters let a column with no strings end up as a number or boolean
 * type. A sparse column is not given up on before it has been seen at least once, which is why presenceCount and
 * rowsObserved are kept apart. ColumnTypeInference keeps one for each column it has not decided yet.
 */
struct ColumnEvidence
{
    // NOLINTBEGIN(misc-non-private-member-variables-in-classes)
    /**
     * @brief The distinct values seen so far, up to the cap. It hashes transparently, so a string_view can be looked up
     * without making a string.
     */
    std::unordered_set<std::string, TransparentStringHash, TransparentStringEqual> seen;
    uint32_t valueMaxLen = 0;
    uint16_t cap = DEFAULT_ENUM_VALUE_CAP;
    size_t rowsObserved = 0;
    size_t presenceCount = 0;
    size_t longValueCount = 0;
    size_t intObservations = 0;
    size_t uintObservations = 0;
    size_t doubleObservations = 0;
    size_t boolObservations = 0;
    bool killed = false;
    // NOLINTEND(misc-non-private-member-variables-in-classes)

    ColumnEvidence() = default;
    ColumnEvidence(uint16_t capValue, uint32_t valueMaxLenValue) noexcept
        : valueMaxLen(valueMaxLenValue), cap(capValue)
    {
        seen.reserve(capValue);
    }

    /**
     * @brief Records one string value. The caller has already counted it in presenceCount. Sets killed when the cap is
     * exceeded.
     */
    void Observe(std::string_view bytes);
};

/**
 * @brief Running count of how well an enumeration column keeps fitting. Values that are too long and values of the
 * wrong type share one budget.
 */
struct EnumColumnHealth
{
    // NOLINTBEGIN(misc-non-private-member-variables-in-classes)
    size_t totalSlots = 0;
    size_t longValueSlots = 0;
    size_t wrongTypeSlots = 0;
    /**
     * @brief How many rows hold each value, by value id. Counted for columns with a level key and empty for others.
     *
     * It holds counts for the values rather than for the levels, so that it stays right when a new level mapping
     * changes what the values mean.
     */
    std::vector<size_t> valueRows = {};
    // NOLINTEND(misc-non-private-member-variables-in-classes)

    [[nodiscard]] bool ShouldDemote(double tolerance, size_t minSamples) const noexcept;

    /** @brief Adds the counts of more rows. */
    void Add(const EnumColumnHealth &rows);
};

/**
 * @brief True if a column with a level key holds levels, judged by all its rows so far.
 *
 * ranks holds the level of each dictionary value. At least one value must name a level. The column then passes if few
 * rows are without a level, which is one row or ENUM_HEALTH_TOLERANCE_RATIO of the rows, whichever is more. It also
 * passes if few distinct values are, by LEVEL_DICT_TOLERANCE_RATIO, because a logger can use a word of its own as often
 * as the common levels.
 *
 * Only totals count, so the order of the rows and their split into batches do not matter.
 */
[[nodiscard]] bool HoldsLevels(const EnumColumnHealth &health, std::span<const LogLevel> ranks) noexcept;

/**
 * @brief Chooses the type of a column that has no strings short enough for an enumeration, from how many numbers,
 * booleans and long strings it held.
 *
 * - Only long strings gives String.
 * - Only booleans gives Boolean.
 * - Integers or doubles give Integer, Floating or Number.
 * - A mix of booleans and numbers, or of long strings and either, gives Any.
 * - Nothing observed gives Any.
 *
 * A column that is already an enumeration and later sees booleans is demoted to String, not Boolean.
 */
[[nodiscard]] ColumnType TypeFromNonStringCounts(
    size_t intObservations,
    size_t uintObservations,
    size_t doubleObservations,
    size_t boolObservations,
    size_t longStringObservations
) noexcept;

/**
 * @brief True if the column takes part in enumeration encoding and detection: always for Enumeration and Level
 * columns, and for Any only with auto-detect on.
 */
[[nodiscard]] bool TakesPartInDetection(const Column &column) noexcept;

/** @brief True if one of the keys of the column names a level, as IsLevelKeyName tells. */
[[nodiscard]] bool HasLevelKey(const Column &column) noexcept;

/**
 * @brief The key under which a column's dictionary, health count and level cache are stored: the first of its keys that
 * the key index knows, or INVALID_KEY_ID if none is known yet.
 *
 * Every store and every read of that state goes through this function, so a column whose first configured key appears
 * after one of its aliases still finds its own state.
 */
[[nodiscard]] KeyId CanonicalKeyOf(const KeyIndex &keys, const Column &column);

/**
 * @brief Decides column types and fills the dictionaries and level cache that follow from them.
 *
 * LogTable owns one. It owns the evidence for undecided columns, the health counts and the level rank cache. It borrows
 * the LogData, with its dictionary registry, and the layout for each call, and does not own any rows. Each call that
 * processes rows returns one Changes value with everything it did. Its hot paths are plain member functions, with no
 * per-row virtual calls.
 */
class ColumnTypeInference
{
public:
    /** @brief What one call changed, besides the column types in the layout. */
    struct Changes
    {
        /**
         * @brief The canonical keys of the columns that left Enumeration or Level, including ones that the same call
         * had promoted.
         */
        std::vector<KeyId> demoted;

        /**
         * @brief For each demoted Level column, by canonical key, the raw dictionary values of each level.
         *
         * This is recorded just before the dictionary is erased, which is the last moment it can be built. Levels
         * without a recognized value are left out, and a column with no recognized value has no entry. A key appears
         * once. It is a vector because every batch builds a Changes, and an empty vector allocates nothing.
         *
         * A Level column that became an enumeration has an entry too, although it keeps its dictionary and is not in
         * demoted.
         */
        std::vector<std::pair<KeyId, LevelValueMap>> levelValuesBeforeDemotion;

        /**
         * @brief The canonical keys of the new Level columns, which are waiting to move to the level slot. A column
         * that gets the type back is not listed again, so it stays where the user may have put it.
         */
        std::vector<KeyId> newLevelColumns;

        /** @brief Inclusive range of the columns whose existing rows were encoded or decoded again. */
        std::optional<std::pair<size_t, size_t>> rewrittenColumns;

        /**
         * @brief Problems found since the last Changes, including those of calls that return none.
         *
         * A key that cannot share the dictionary of its column's first key is a layout the table cannot honor. The
         * column keeps working with the keys that did share. The error has no line numbers.
         */
        std::vector<ParseError> errors;
    };

    ColumnTypeInference() = default;

    ColumnTypeInference(const ColumnTypeInference &) = delete;
    ColumnTypeInference &operator=(const ColumnTypeInference &) = delete;

    ColumnTypeInference(ColumnTypeInference &&) noexcept = default;
    ColumnTypeInference &operator=(ColumnTypeInference &&) noexcept = default;

    ~ColumnTypeInference() = default;

    /**
     * @brief Drops all evidence, decisions, health counts, the level cache and unreported problems. The value cap
     * stays, and the dictionaries go with the LogData.
     */
    void Reset();

    /** @brief Sets how many distinct values an enumeration may hold, clamped to 1 through MAX_ENUM_VALUES. */
    void SetValueCap(uint16_t valueCap) noexcept;

    /**
     * @brief Takes in the rows added from firstNewRow on.
     *
     * It encodes the rows of enumeration columns, demotes columns that overflowed, and promotes candidates that look
     * settled.
     */
    [[nodiscard]] Changes ObserveNewRows(
        LogData &data, ColumnLayout &layout, const ColumnKeyIds &columnKeyIds, size_t firstNewRow
    );

    /**
     * @brief Finishes detection at the end of a parse or stream. Repeating it changes nothing.
     *
     * Changes does not list promotions, so compare the column types before and after to learn which columns changed.
     */
    [[nodiscard]] Changes Finish(LogData &data, ColumnLayout &layout);

    /**
     * @brief Brings a column in line with a type the user stored in the layout.
     *
     * It forgets what was decided about the column. An Enumeration or Level column gets its dictionary and level cache,
     * and every row is encoded. A column with auto-detect on that does not fit is demoted. Any other type loses its
     * dictionary, health count and level cache, and encoded cells become strings again. Time values are not converted
     * here. An out-of-range column is ignored.
     */
    void ApplyUserType(LogData &data, ColumnLayout &layout, size_t columnIndex, ColumnType previousType);

    /**
     * @brief Runs detection again over all existing rows of a column of type Any with auto-detect on. Other columns are
     * ignored.
     */
    void Redetect(LogData &data, ColumnLayout &layout, const ColumnKeyIds &columnKeyIds, size_t columnIndex);

    /**
     * @brief Adjusts to a replaced or newly filled layout.
     *
     * Every decision is forgotten. The configured enumeration and Level columns get their dictionaries, and the level
     * cache is built again, so a new level mapping takes effect.
     */
    void Refresh(LogData &data, const ColumnLayout &layout);

    /** @brief True if the column is Any with auto-detect on and detection has not settled it. */
    [[nodiscard]] bool IsAwaitingDetection(const KeyIndex &keys, const Column &column) const noexcept;

    /** @brief The level cache of a Level column, or null for any other column. See LogTable::LevelRankCache. */
    [[nodiscard]] const std::vector<LogLevel> *LevelRanks(
        const LogData &data, const ColumnLayout &layout, size_t columnIndex
    ) const noexcept;

private:
    /** @brief Returns what has been collected, with the unreported problems, and starts empty again. */
    [[nodiscard]] Changes TakeChanges() noexcept;

    /** @brief Widens the range of rewritten columns to cover the column. */
    void RecordRewrite(size_t columnIndex) noexcept;

    /** @brief Asserts in debug builds and records an error: alias could not join the dictionary of canonical. */
    void ReportAliasFailure(const KeyIndex &keys, KeyId canonical, KeyId alias, const std::string &header);

    /** @brief Stores the type detection settled on for an undecided column and remembers that it did. */
    void Decide(ColumnLayout &layout, size_t columnIndex, KeyId canonical, ColumnType type);

    /** @brief Forgets what was decided about the column, so detection can start over on it. */
    void ForgetDecision(const KeyIndex &keys, const Column &column);

    /** @brief Creates the dictionaries of the configured enumeration and Level columns and fills the level cache anew.
     */
    void RefreshDictionaries(LogData &data, const ColumnLayout &layout);

    /**
     * @brief Turns the encoded cells of a column back into strings and removes its dictionary, health count and level
     * cache, if it has any. The column type stays.
     */
    void DropDictionary(LogData &data, ColumnLayout &layout, size_t columnIndex);

    /** @brief Makes the column an enumeration and encodes every existing row's value as a DictRef cell. */
    void PromoteColumnToEnum(LogData &data, ColumnLayout &layout, size_t columnIndex);

    /**
     * @brief Makes the column a String column again, turning every DictRef cell back into an owned string and dropping
     * the dictionary.
     */
    void DemoteColumnFromEnum(LogData &data, ColumnLayout &layout, size_t columnIndex);

    /**
     * @brief Makes an encoded column with a level key a Level column or an enumeration, whichever HoldsLevels says.
     *
     * Call it after every batch that was encoded, because the answer can change either way. A new Level column is
     * reported and not moved here. For a column that stops being one, the values of its levels are recorded.
     */
    void SettleLevelType(const LogData &data, ColumnLayout &layout, size_t columnIndex);

    /** @brief Records the raw dictionary values of each level of a Level column, for a caller that is about to end it.
     */
    void RecordLevelValues(KeyId canonical, const EnumDictionary &dictionary);

    /** @brief Builds or extends the level cache of an encoded column. */
    void RefreshLevelRankCache(const LogData &data, const ColumnLayout &layout, size_t columnIndex);

    /** @brief An enumeration column whose new rows are being encoded, and what the pass over them has found so far. */
    struct ColumnPass
    {
        /** @brief The key ids of the column. The first one is the key of its dictionary. */
        std::vector<KeyId> keys;
        /** @brief Whether to count the rows of each value. */
        bool countValueRows = false;
        /** @brief The counts of the rows encoded so far, to be added to the health of the column. */
        EnumColumnHealth counts;
        /** @brief The rows whose value the dictionary does not know, in row order. */
        std::vector<size_t> newValueRows;
    };

    /**
     * @brief Encodes the values that the dictionaries already know as DictRef cells, for several columns at once.
     *
     * A large row range is split between threads. Going through the rows once for all columns, instead of once for
     * each, keeps the serial part of a file load short, because loading does this for every batch. A row that brings a
     * new value is left as it is and noted in newValueRows, for EncodeNewValues.
     */
    void EncodeKnownValues(LogData &data, std::span<ColumnPass> columns, size_t rowBegin, size_t rowEnd) const;

    /**
     * @brief Encodes the rows that EncodeKnownValues left, adding their values to the dictionary in row order.
     *
     * Returns false if the dictionary overflowed. A value the dictionary already knows is still encoded after an
     * overflow, so a pinned column keeps its known values encoded.
     */
    [[nodiscard]] bool EncodeNewValues(LogData &data, ColumnPass &column) const;

    /**
     * @brief Encodes the values of a column in the given row range as DictRef cells, in both steps.
     *
     * Returns false if the dictionary overflowed. The rows are counted in health.
     */
    bool EncodeColumnRangeAsEnum(
        LogData &data, const Column &column, size_t rowBegin, size_t rowEnd, EnumColumnHealth &health
    ) const;

    uint16_t mValueCap = DEFAULT_ENUM_VALUE_CAP;
    std::unordered_map<KeyId, ColumnEvidence> mEvidence;
    /** @brief The canonical keys of the columns whose type detection is settled. Only matters while their type is Any.
     */
    std::unordered_set<KeyId> mDecidedKeys;
    std::unordered_map<KeyId, EnumColumnHealth> mColumnHealth;
    /** @brief The level of each dictionary value, for Level columns and for enumerations that may become one. */
    std::unordered_map<KeyId, std::vector<LogLevel>> mLevelRankCache;
    /** @brief The canonical keys of the columns that have been reported as new Level columns. */
    std::unordered_set<KeyId> mReportedLevelColumns;
    /** @brief What the running call has changed so far. Its errors stay empty until TakeChanges. */
    Changes mChanges;
    /** @brief Problems not reported yet. Unlike mChanges, they wait for the next call that returns Changes. */
    std::vector<ParseError> mPendingErrors;
};

} // namespace loglib::internal
