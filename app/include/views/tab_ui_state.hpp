/**
 * @brief What the panels of a window remember for one tab.
 *
 * All tabs share the panels. A panel writes a choice here when the user makes it, and reads it again when the tab is
 * selected. LogSessionView holds one for its tab.
 */
#pragma once

#include "models/anchor_manager.hpp"

#include <loglib/config/highlight_rule.hpp>
#include <loglib/query/time_histogram.hpp>

#include <optional>
#include <vector>

namespace logapp
{

/** @brief The choices of the user in the panels, for one tab. */
struct TabUiState
{
    /** @brief The bucket size of the histogram. Without one, the histogram picks it from the time range. */
    std::optional<loglib::HistogramBucketSize> bucketSize;

    /** @brief The anchor that is current in the anchors panel. */
    std::optional<AnchorManager::Key> anchor;

    /** @brief The record that the Record Details panel shows. Its row may be gone by now. */
    std::optional<AnchorManager::Key> record;

    /** @brief The highlight rule that the editor showed last. */
    int highlightRule = 0;

    /** @brief The highlight rules that Undo Changes goes back to. Set only while the editor is open. */
    std::optional<std::vector<loglib::HighlightRule>> rulesBeforeEditing;
};

} // namespace logapp
