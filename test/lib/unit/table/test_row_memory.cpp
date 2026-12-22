/** Limits the memory a loaded table holds for each row. The memory benchmark reports the same measurement. */

#include <loglib_test/row_memory.hpp>

#include <catch2/catch_all.hpp>

using namespace loglib_test;

namespace
{

constexpr std::size_t ROW_COUNT = 100'000;

/**
 * The most bytes per row a loaded table may hold: the 130.55 measured for 100'000 rows plus 2 %. A change of the row
 * layout has to change this number on purpose, so that rows do not grow by accident. The line offsets are counted by
 * capacity, which differs between standard libraries. The value was measured with MSVC, so give another platform its
 * own limit if only the capacity makes it exceed this one.
 */
constexpr double MAX_BYTES_PER_ROW = 133.17;

} // namespace

TEST_CASE("A loaded table stays within the memory limit per row", "[row_memory]")
{
    const GeneratedJsonTable generated = LoadGeneratedJsonTable(ROW_COUNT, "test_row_memory.jsonl");
    const RowMemory memory = MeasureRowMemory(generated.loaded->table);
    INFO(
        "line objects " << memory.lineObjects << ", owned by rows " << memory.ownedByRows << ", line offsets "
                        << memory.lineOffsets << ", arena " << memory.arena << ", key index " << memory.keyIndex
                        << ", enum dictionaries " << memory.enumDictionaries
    );
    INFO("bytes per row " << memory.BytesPerRow());
    REQUIRE(memory.rows == ROW_COUNT);
    CHECK(memory.BytesPerRow() <= MAX_BYTES_PER_ROW);
}
