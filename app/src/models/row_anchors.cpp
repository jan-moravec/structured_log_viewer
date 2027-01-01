#include "models/row_anchors.hpp"

#include <loglib/core/line_source.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/path_key.hpp>

#include <algorithm>
#include <cstddef>
#include <span>
#include <utility>

namespace logapp
{

RowAnchors::RowAnchors(const loglib::LogTable &table, const AnchorManager *anchors)
    : mTable(table), mAnchors(anchors)
{
}

void RowAnchors::AddNewSources()
{
    for (const auto &source : mTable.Data().Sources())
    {
        if (source != nullptr && !source->Path().empty() && !mLocators.contains(source.get()))
        {
            mLocators.emplace(source.get(), loglib::MakePathKey(source->Path()));
        }
    }
}

void RowAnchors::ForgetSources() noexcept
{
    mLocators.clear();
}

std::string_view RowAnchors::LocatorOf(const loglib::LineSource *source) const noexcept
{
    const auto found = mLocators.find(source);
    return found != mLocators.end() ? std::string_view(found->second) : std::string_view();
}

std::optional<AnchorManager::KeyView> RowAnchors::KeyViewOf(int row) const noexcept
{
    const std::span<const loglib::LogLine> lines = mTable.Data().Lines();
    if (row < 0 || std::cmp_greater_equal(row, lines.size()))
    {
        return std::nullopt;
    }
    const loglib::LogLine &line = lines[static_cast<std::size_t>(row)];
    return AnchorManager::KeyView{
        .locator = LocatorOf(line.Source()),
        .lineId = static_cast<std::uint64_t>(line.LineId()),
    };
}

std::optional<AnchorManager::Key> RowAnchors::KeyOf(int row) const noexcept
{
    try
    {
        if (const auto key = KeyViewOf(row); key.has_value())
        {
            return AnchorManager::Key{.locator = std::string(key->locator), .lineId = key->lineId};
        }
    }
    catch (...)
    {
        return std::nullopt;
    }
    return std::nullopt;
}

int RowAnchors::RowOf(const AnchorManager::Key &key) const noexcept
{
    const std::span<const loglib::LogLine> lines = mTable.Data().Lines();
    const auto found = std::ranges::find_if(lines, [&](const loglib::LogLine &line) {
        // Compare the id first, because it is cheap. Lines of other files can have the same one.
        return static_cast<std::uint64_t>(line.LineId()) == key.lineId && LocatorOf(line.Source()) == key.locator;
    });
    return found != lines.end() ? static_cast<int>(found - lines.begin()) : -1;
}

std::vector<int> RowAnchors::RowsOf(const AnchorManager::Key &key) const
{
    // An index from keys to rows would have to follow every new row, while anchors change one at a time.
    std::vector<int> rows;
    const std::span<const loglib::LogLine> lines = mTable.Data().Lines();
    for (std::size_t row = 0; row < lines.size(); ++row)
    {
        if (static_cast<std::uint64_t>(lines[row].LineId()) == key.lineId &&
            LocatorOf(lines[row].Source()) == key.locator)
        {
            rows.push_back(static_cast<int>(row));
        }
    }
    return rows;
}

std::vector<loglib::AnchorEntry> RowAnchors::WithoutDroppedRows(std::vector<loglib::AnchorEntry> anchors) const
{
    // The anchors of streams for which no row was found yet. Lines of other sources can have the same id.
    std::unordered_multimap<std::uint64_t, std::size_t> missing;
    for (std::size_t index = 0; index < anchors.size(); ++index)
    {
        const loglib::AnchorEntry &anchor = anchors[index];
        if (anchor.pathKey.empty() || IsStream(anchor.pathKey))
        {
            missing.emplace(anchor.lineId, index);
        }
    }
    for (const loglib::LogLine &line : mTable.Data().Lines())
    {
        if (missing.empty())
        {
            return anchors;
        }
        const auto [first, last] = missing.equal_range(static_cast<std::uint64_t>(line.LineId()));
        const auto found = std::find_if(first, last, [&](const auto &entry) {
            return anchors[entry.second].pathKey == LocatorOf(line.Source());
        });
        if (found != last)
        {
            missing.erase(found);
        }
    }

    std::vector<bool> dropped(anchors.size());
    for (const auto &[lineId, index] : missing)
    {
        dropped[index] = true;
    }
    std::vector<loglib::AnchorEntry> kept;
    kept.reserve(anchors.size() - missing.size());
    for (std::size_t index = 0; index < anchors.size(); ++index)
    {
        if (!dropped[index])
        {
            kept.push_back(std::move(anchors[index]));
        }
    }
    return kept;
}

std::vector<AnchorManager::Key> RowAnchors::AnchoredKeysBefore(int row) const
{
    std::vector<AnchorManager::Key> keys;
    if (mAnchors == nullptr || mAnchors->Empty())
    {
        return keys;
    }
    for (int current = 0; current < row; ++current)
    {
        if (const auto key = KeyViewOf(current); key.has_value() && mAnchors->ColorFor(*key).has_value())
        {
            keys.push_back({.locator = std::string(key->locator), .lineId = key->lineId});
        }
    }
    return keys;
}

std::optional<std::uint8_t> RowAnchors::ColorOf(int row) const noexcept
{
    // Most logs have no anchors, and this is called for every cell that is painted.
    if (mAnchors == nullptr || mAnchors->Empty())
    {
        return std::nullopt;
    }
    const auto key = KeyViewOf(row);
    return key.has_value() ? mAnchors->ColorFor(*key) : std::nullopt;
}

std::optional<QString> RowAnchors::NoteOf(int row) const noexcept
{
    if (mAnchors == nullptr || mAnchors->Empty())
    {
        return std::nullopt;
    }
    try
    {
        const auto key = KeyViewOf(row);
        const std::optional<std::string> note = key.has_value() ? mAnchors->NoteFor(*key) : std::nullopt;
        return note.has_value() ? std::optional(QString::fromStdString(*note)) : std::nullopt;
    }
    catch (...)
    {
        return std::nullopt;
    }
}

bool RowAnchors::IsStream(std::string_view locator) const noexcept
{
    return std::ranges::any_of(mTable.Data().StreamSources(), [&](const loglib::LineSource *source) {
        return LocatorOf(source) == locator;
    });
}

std::uint64_t RowAnchors::LineNumberOf(std::string_view locator, std::uint64_t lineId) const noexcept
{
    // The line ids of a file start at zero, those of a stream at one.
    return IsStream(locator) ? lineId : lineId + 1;
}

} // namespace logapp
