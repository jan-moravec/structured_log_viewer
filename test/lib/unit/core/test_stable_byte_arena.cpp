#include <loglib/core/internal/stable_byte_arena.hpp>

#include <catch2/catch_all.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace loglib;

TEST_CASE("StableByteArena keeps appended bytes readable and in place", "[stable_byte_arena][regression]")
{
    internal::StableByteArena arena;
    CHECK(arena.View(0, 1).empty());

    const uint64_t first = arena.Append("first");
    const uint64_t second = arena.Append("second");
    const std::string_view firstView = arena.View(first, 5);
    CHECK(firstView == "first");
    CHECK(arena.View(second, 6) == "second");
    CHECK(arena.View(second, 7).empty());

    const std::string large(3 * 1024 * 1024, 'x');
    const uint64_t largeOffset = arena.Append(large);
    CHECK(arena.View(largeOffset, large.size()) == large);
    // Growth never moves earlier bytes.
    CHECK(firstView.data() == arena.View(first, 5).data());
    CHECK(firstView == "first");
}

TEST_CASE("StableByteArena serves readers while another thread appends", "[stable_byte_arena][threads][regression]")
{
    internal::StableByteArena arena;
    constexpr size_t COUNT = 20000;
    std::vector<std::pair<uint64_t, std::string>> published(COUNT);
    std::atomic<size_t> ready{0};

    std::thread writer([&] {
        for (size_t i = 0; i < COUNT; ++i)
        {
            // Long enough to cross block boundaries many times.
            std::string text(200 + (i % 500), static_cast<char>('a' + (i % 26)));
            const uint64_t offset = arena.Append(text);
            published[i] = {offset, std::move(text)};
            ready.store(i + 1, std::memory_order_release);
        }
    });

    size_t mismatches = 0;
    for (size_t seen = 0; seen < COUNT;)
    {
        const size_t limit = ready.load(std::memory_order_acquire);
        for (; seen < limit; ++seen)
        {
            if (arena.View(published[seen].first, published[seen].second.size()) != published[seen].second)
            {
                ++mismatches;
            }
        }
    }
    writer.join();
    CHECK(mismatches == 0);
}
