/**
 * @brief Connects the rows of a table with the anchors of the user.
 *
 * AnchorManager stores an anchor by the path of its file and the id of its line, so that it survives sorting and a
 * restart. RowAnchors translates between such keys and the rows of a LogTable. LogModel owns one and keeps it up to
 * date, and everything that shows anchors asks it.
 */
#pragma once

#include "models/anchor_manager.hpp"

#include <loglib/config/anchor_entry.hpp>
#include <loglib/table/log_table.hpp>

#include <QString>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace logapp
{

/**
 * @brief Finds the anchor of a row and the row of an anchor.
 *
 * Qt cannot handle exceptions while it paints. The functions for single rows therefore treat a lack of memory as no
 * anchor.
 */
class RowAnchors
{
public:
    /** @brief Both objects must outlive this one. The anchors are null for a model without them. */
    RowAnchors(const loglib::LogTable &table, const AnchorManager *anchors);

    /** @brief Learns the paths of sources that were added to the table. Call it before the rows are read. */
    void AddNewSources();

    /** @brief Forgets the sources. A new source can get the address of an old one, so call it when they go away. */
    void ForgetSources() noexcept;

    /** @brief Returns the key by which a row is anchored, or nothing if there is no such row. */
    [[nodiscard]] std::optional<AnchorManager::Key> KeyOf(int row) const noexcept;

    /** @brief Returns the first row with a key, or -1. It looks at all rows. */
    [[nodiscard]] int RowOf(const AnchorManager::Key &key) const noexcept;

    /** @brief Returns all rows with a key. A file that was opened twice has two. */
    [[nodiscard]] std::vector<int> RowsOf(const AnchorManager::Key &key) const;

    /**
     * @brief Leaves out the anchors of a stream whose rows were dropped.
     *
     * Only a stream loses rows, so anchors of files are always kept. It looks at all rows once, however many anchors
     * there are.
     */
    [[nodiscard]] std::vector<loglib::AnchorEntry> WithoutDroppedRows(std::vector<loglib::AnchorEntry> anchors) const;

    /** @brief The keys of the first rows that are anchored. They are needed before these rows are removed. */
    [[nodiscard]] std::vector<AnchorManager::Key> AnchoredKeysBefore(int row) const;

    /** @brief Returns the index of the anchor color of a row. It is fast enough for a scan over all rows. */
    [[nodiscard]] std::optional<std::uint8_t> ColorOf(int row) const noexcept;
    [[nodiscard]] std::optional<QString> NoteOf(int row) const noexcept;

    /** @brief Whether the locator is that of a stream, whose lines cannot be found again after a restart. */
    [[nodiscard]] bool IsStream(std::string_view locator) const noexcept;

    /** @brief The number of a line as the user counts it, starting at one. */
    [[nodiscard]] std::uint64_t LineNumberOf(std::string_view locator, std::uint64_t lineId) const noexcept;

private:
    /** @brief The locator of a source. Empty for a source without a path. */
    [[nodiscard]] std::string_view LocatorOf(const loglib::LineSource *source) const noexcept;

    /** @brief Like KeyOf, but without a copy of the locator. */
    [[nodiscard]] std::optional<AnchorManager::KeyView> KeyViewOf(int row) const noexcept;

    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    const loglib::LogTable &mTable;
    const AnchorManager *mAnchors;
    // Making a key from a path is slow, so it is done once for each source.
    std::unordered_map<const loglib::LineSource *, std::string> mLocators;
};

} // namespace logapp
