#include "loglib/core/log_value.hpp"

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

namespace loglib
{

std::optional<std::string_view> AsStringView(const LogValue &value)
{
    if (const auto *view = std::get_if<std::string_view>(&value))
    {
        return *view;
    }
    if (const auto *owned = std::get_if<std::string>(&value))
    {
        return std::string_view(*owned);
    }
    return std::nullopt;
}

std::optional<int64_t> AsEpochMicroseconds(const LogValue &value)
{
    // The accepted alternatives must stay in step with TimeRangeRowPredicate: TimeStamp, int64_t, and uint64_t up to
    // the largest int64_t. A larger uint64_t gives nullopt instead of wrapping.
    return std::visit(
        [](const auto &alt) -> std::optional<int64_t> {
            using T = std::decay_t<decltype(alt)>;
            if constexpr (std::is_same_v<T, TimeStamp>)
            {
                return alt.time_since_epoch().count();
            }
            else if constexpr (std::is_same_v<T, int64_t>)
            {
                return alt;
            }
            else if constexpr (std::is_same_v<T, uint64_t>)
            {
                if (alt <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
                {
                    return static_cast<int64_t>(alt);
                }
                return std::nullopt;
            }
            else
            {
                return std::nullopt;
            }
        },
        value
    );
}

} // namespace loglib
