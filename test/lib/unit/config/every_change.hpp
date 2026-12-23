/**
 * @brief A check that the comparison of a settings type looks at every member.
 *
 * A comparison that misses a member lets the application take changed settings for saved ones. The tests of the
 * configuration types change one member at a time and expect a difference each time.
 *
 * The tests of the filter expression and of the configuration share it. It is not part of the library.
 */
#pragma once

#include <catch2/catch_all.hpp>

#include <cstddef>
#include <initializer_list>

/** @brief Applies each change to a copy of the value and expects the copy to differ from it. */
template <typename T> void CheckEveryChangeCounts(const T &base, std::initializer_list<void (*)(T &)> changes)
{
    CHECK(base == T{base});
    std::size_t index = 0;
    for (const auto change : changes)
    {
        CAPTURE(index);
        ++index;
        T changed = base;
        change(changed);
        CHECK_FALSE(changed == base);
    }
}
