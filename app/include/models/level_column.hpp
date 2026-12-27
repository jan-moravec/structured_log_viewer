/**
 * @brief Knows which column of a table has the log level, and whether it shows icons in place of text.
 *
 * The level colors a whole row, so painting asks for this column all the time. LogModel owns a LevelColumn and shares
 * it with RowAppearance and HeaderAppearance.
 */
#pragma once

#include <loglib/table/log_table.hpp>

#include <optional>

class ThemeControl;

/** @brief The first column with a level. */
class LevelColumn
{
public:
    /** @brief Both objects must outlive this one. The theme is null for a model without colors and icons. */
    LevelColumn(const loglib::LogTable &table, const ThemeControl *theme);

    /** @brief Returns the position of the column, or -1 if there is none. */
    [[nodiscard]] int Index() const noexcept;

    /** @brief Looks for the column again when it is needed next. Call it after the columns of the table changed. */
    void Forget() noexcept;

    /** @brief Whether the user wants icons. A theme without icons shows text anyway. */
    [[nodiscard]] bool WantsIcons() const noexcept
    {
        return mWantsIcons;
    }

    void SetWantsIcons(bool wantsIcons) noexcept
    {
        mWantsIcons = wantsIcons;
    }

    [[nodiscard]] bool ShowsIcons() const noexcept;

    /** @brief Whether this is the level column and it shows icons. */
    [[nodiscard]] bool ShowsIconsIn(int column) const noexcept;

private:
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    const loglib::LogTable &mTable;
    const ThemeControl *mTheme;
    bool mWantsIcons = true;
    mutable std::optional<int> mIndex;
};
