#include "models/level_column.hpp"

#include "theme/theme_control.hpp"

#include <loglib/config/log_configuration.hpp>

#include <algorithm>

namespace logapp
{

LevelColumn::LevelColumn(const loglib::LogTable &table, const ThemeControl &theme)
    : mTable(table), mTheme(&theme)
{
}

int LevelColumn::Index() const noexcept
{
    if (!mIndex.has_value())
    {
        const auto &columns = mTable.Layout().Columns();
        const auto found = std::ranges::find(columns, loglib::ColumnType::Level, &loglib::Column::type);
        mIndex = found != columns.end() ? static_cast<int>(found - columns.begin()) : -1;
    }
    return *mIndex;
}

void LevelColumn::Forget() noexcept
{
    mIndex.reset();
}

bool LevelColumn::ShowsIcons() const noexcept
{
    return mWantsIcons && mTheme->Style().HasLevelColumnOverride();
}

bool LevelColumn::ShowsIconsIn(int column) const noexcept
{
    return ShowsIcons() && column >= 0 && column == Index();
}

} // namespace logapp
