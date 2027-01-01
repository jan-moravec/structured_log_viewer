/**
 * @brief The rows that the user has marked, with their color and note.
 *
 * Each session has one AnchorManager. LogModel paints the marked rows, and the anchors dock, the record details, the
 * histogram and the overview rail show them too. None of them owns the manager. They follow its signals.
 */
#pragma once

#include <loglib/config/anchor_entry.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/support/theme.hpp>

#include <QObject>
#include <QString>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace logapp
{

/**
 * @brief Maps a line of a file to a color and a note.
 *
 * The color is a slot of the anchor palette in the theme. Giving a marked row another color keeps its note.
 */
class AnchorManager : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief A Key that does not own its locator.
     *
     * A scan over all rows looks up every row, and copying the path for each of them would take longer than the rest of
     * the scan. A Key converts to it, so the lookups take either.
     */
    struct KeyView
    {
        std::string_view locator;
        uint64_t lineId = 0;
    };

    /**
     * @brief Identifies a line.
     *
     * The locator is the path key of the file, or empty for a stream that has none. The line id is unique within one
     * source. The key owns the locator, because the source can go away before the anchor does.
     */
    struct Key
    {
        std::string locator;
        uint64_t lineId = 0;

        // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor): a Key passes as a view.
        operator KeyView() const noexcept
        {
            return {.locator = locator, .lineId = lineId};
        }

        friend bool operator==(const Key &, const Key &) = default;
    };

    /** @brief What an anchor carries. */
    struct Value
    {
        uint8_t colorIndex = 0;
        std::string note;

        friend bool operator==(const Value &, const Value &) = default;
    };

    explicit AnchorManager(QObject *parent = nullptr);
    ~AnchorManager() override = default;

    AnchorManager(const AnchorManager &) = delete;
    AnchorManager &operator=(const AnchorManager &) = delete;
    AnchorManager(AnchorManager &&) = delete;
    AnchorManager &operator=(AnchorManager &&) = delete;

    /**
     * @brief Adds an anchor, or changes the color of an existing one and keeps its note.
     *
     * A color outside the palette becomes the nearest slot. Emits anchorChanged.
     *
     * @return False if the row already had that color.
     */
    bool SetAnchor(const Key &key, uint8_t colorIndex);

    /**
     * @brief Does the same as SetAnchor for many rows.
     *
     * Emits anchorChanged if one row changed, and anchorsReset if more did.
     *
     * @return Whether anything changed.
     */
    bool SetAnchors(std::span<const Key> keys, uint8_t colorIndex);

    /**
     * @brief Changes the note of an existing anchor.
     *
     * The note goes through SanitiseNote. Emits anchorNoteChanged, so listeners that show only colors have nothing to
     * do.
     *
     * @return False if the row has no anchor or already had that note.
     */
    bool SetAnchorNote(const Key &key, std::string note);

    /**
     * @brief The most bytes of UTF-8 that a note may have.
     *
     * Notes appear in tooltips, in the clipboard and in the dock, so a very large paste must not end up in one.
     */
    static constexpr std::size_t MAX_NOTE_BYTES = 1024;

    /**
     * @brief Turns text into a note of one line.
     *
     * Control characters become spaces, the ends are trimmed, and text beyond MAX_NOTE_BYTES is cut between two
     * characters. Every write does this already. Call it yourself only to show the stored form in an editor.
     */
    [[nodiscard]] static std::string SanitiseNote(std::string note);

    /**
     * @brief Removes an anchor with its note. Emits anchorChanged.
     *
     * @return False if the row had no anchor.
     */
    bool RemoveAnchor(const Key &key);

    /**
     * @brief Does the same as RemoveAnchor for many rows.
     *
     * Keys without an anchor are skipped. Emits anchorChanged if one row changed, and anchorsReset if more did.
     *
     * @return Whether anything was removed.
     */
    bool RemoveAnchors(std::span<const Key> keys);

    /** @brief Removes every anchor. Emits anchorsReset if there were any. */
    bool ClearAll();

    /**
     * @brief Replaces all anchors with saved ones.
     *
     * A color outside the palette, from a newer version or a file edited by hand, becomes the nearest slot, because the
     * mark and its note are worth keeping. Of two entries for the same row the last one counts. Emits anchorsReset if
     * anything changed.
     *
     * @return The number of colors that had to be changed. The window reports it in the status bar.
     */
    [[nodiscard]] std::size_t Replace(const std::vector<loglib::AnchorEntry> &entries);

    /** @brief The palette slot of the anchor on a row, or nullopt if the row has none. */
    [[nodiscard]] std::optional<uint8_t> ColorFor(const KeyView &key) const noexcept;

    /**
     * @brief The note of the anchor on a row, or nullopt if the row has none. An anchor without a note gives an empty
     * string.
     */
    [[nodiscard]] std::optional<std::string> NoteFor(const KeyView &key) const;

    /**
     * @brief The anchors to save, sorted by locator and line id so that the saved file is always the same.
     *
     * Anchors of a stream without a locator are left out. Their line ids mean something else in the next session.
     */
    [[nodiscard]] std::vector<loglib::AnchorEntry> Entries() const;

    /**
     * @brief Like Entries, but with the anchors of streams that have no locator.
     *
     * Do not save them as they are, because their line ids mean something else in the next session. The histogram uses
     * them, and so does the export of a session bundle, which gives every row a new line id.
     */
    [[nodiscard]] std::vector<loglib::AnchorEntry> EntriesIncludingRuntimeOnly() const;

    [[nodiscard]] std::size_t Count() const noexcept;

    [[nodiscard]] bool Empty() const noexcept;

signals:
    /** @brief An anchor was added or removed, or got another color. A change of the note does not emit this. */
    void anchorChanged(const AnchorManager::Key &key);

    /** @brief The note of an anchor changed. Views that show only colors can ignore it. */
    void anchorNoteChanged(const AnchorManager::Key &key);

    /** @brief Many anchors may have changed at once, so listeners start over. */
    void anchorsReset();

private:
    /**
     * @brief Hashes the line id alone.
     *
     * Anchors in different files rarely sit on the same line, and hashing the path too would make the lookup of every
     * row of a log several times slower.
     */
    struct KeyHash
    {
        // NOLINTNEXTLINE(readability-identifier-naming): the standard library looks for this name.
        using is_transparent = void;

        std::size_t operator()(const KeyView &key) const noexcept
        {
            return std::hash<uint64_t>{}(key.lineId);
        }
    };

    struct KeyEqual
    {
        // NOLINTNEXTLINE(readability-identifier-naming): the standard library looks for this name.
        using is_transparent = void;

        bool operator()(const KeyView &lhs, const KeyView &rhs) const noexcept
        {
            return lhs.lineId == rhs.lineId && lhs.locator == rhs.locator;
        }
    };

    /** @brief Builds the sorted entries, without those that have an empty locator if dropRuntimeOnly is set. */
    [[nodiscard]] std::vector<loglib::AnchorEntry> BuildSortedEntries(bool dropRuntimeOnly) const;

    std::unordered_map<Key, Value, KeyHash, KeyEqual> mAnchors;
};

} // namespace logapp

// Lets queued connections copy the key.
Q_DECLARE_METATYPE(logapp::AnchorManager::Key)
