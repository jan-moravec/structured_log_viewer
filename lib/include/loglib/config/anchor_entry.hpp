/**
 * @brief A saved bookmark on one log line.
 *
 * Anchors are part of a SessionView, so a configuration file or a session bundle that stores the view brings them back
 * when the log is opened again. Their colors come from the anchor palette of the theme.
 *
 * This is part of the config module.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace loglib
{

/** @brief The number of anchor colors a theme offers. An anchor refers to them by index, starting at 0. */
inline constexpr std::size_t ANCHOR_PALETTE_SIZE = 8;

/**
 * @brief A saved bookmark on one log line.
 *
 * A line is identified by the path key of its source together with the line id the parser gave it.
 */
struct AnchorEntry
{
    /**
     * @brief The MakePathKey of the file the line belongs to, which tells the source files of a session apart. Empty
     * for a session with one file or a network source.
     */
    std::string pathKey;

    /**
     * @brief The line id of the row in its source.
     *
     * In a file it is the zero-based number of the first physical line of the record, so the ids of rows skip over
     * continuation lines, blank lines and lines that failed to parse. In a live stream it is a one-based number that
     * grows by one for each record.
     */
    uint64_t lineId = 0;

    /** @brief The index into the theme's anchor colors. A saved value outside the palette is dropped on load. */
    uint8_t colorIndex = 0;

    /**
     * @brief A short note for the user, empty if there is none.
     *
     * An anchor saved without a note loads with an empty one. A note with several lines is accepted from a file, but
     * editors keep it to one line.
     */
    std::string note;

    friend bool operator==(const AnchorEntry &, const AnchorEntry &) = default;
};

} // namespace loglib
