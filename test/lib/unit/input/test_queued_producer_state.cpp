#include <loglib/input/internal/queued_producer_state.hpp>

#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <thread>

using namespace loglib;
using loglib::internal::QueuedProducerState;
using loglib::internal::QueueFullPolicy;
using namespace std::chrono_literals;

namespace
{

/** Plays the worker side of a producer, so a test can append and stop without a thread or a socket. */
class TestState final : public QueuedProducerState
{
public:
    TestState(QueueFullPolicy policy, std::size_t maxQueueBytes)
        : QueuedProducerState(policy, maxQueueBytes)
    {
    }

    bool Append(std::string_view bytes, bool terminateLine = false)
    {
        return AppendFromWorker(bytes, terminateLine);
    }

    void RequestStop()
    {
        mStopRequested.store(true, std::memory_order_release);
        WakeWaiters();
    }
};

std::string Drain(TestState &state)
{
    std::string out;
    std::array<char, 5> chunk{};
    while (const std::size_t got = state.Read(chunk))
    {
        out.append(chunk.data(), got);
    }
    return out;
}

} // namespace

TEST_CASE("QueuedProducerState drops the oldest whole lines and counts them", "[queued_producer_state]")
{
    TestState state(QueueFullPolicy::DropOldestLines, 12);
    CHECK(state.Append("aaaa\nbbbb\n"));
    CHECK(state.Append("cccc\n"));

    CHECK(Drain(state) == "bbbb\ncccc\n");
    CHECK(state.DroppedByteCount() == 5);
}

TEST_CASE("QueuedProducerState adds a missing newline when asked", "[queued_producer_state]")
{
    TestState state(QueueFullPolicy::DropOldestLines, 0);
    CHECK(state.Append("one", /*terminateLine=*/true));
    CHECK(state.Append("two\n", /*terminateLine=*/true));
    CHECK(state.Append("three"));

    CHECK(Drain(state) == "one\ntwo\nthree");
}

TEST_CASE("QueuedProducerState waits for the reader instead of dropping", "[queued_producer_state]")
{
    TestState state(QueueFullPolicy::WaitForReader, 8);
    CHECK(state.Append("1234567\n"));

    // Catch2 assertions are not thread-safe, so the worker only records its result.
    std::atomic<bool> appended{false};
    std::atomic<bool> accepted{false};
    std::thread worker([&] {
        accepted.store(state.Append("abc\n"), std::memory_order_relaxed);
        appended.store(true, std::memory_order_release);
    });

    // The queue is full, so the second append must still wait after a while.
    test_common::SleepToProveAbsence(100ms);
    CHECK_FALSE(appended.load(std::memory_order_acquire));

    std::array<char, 8> buffer{};
    CHECK(state.Read(buffer) == 8);
    CHECK(test_common::WaitUntil([&] { return appended.load(std::memory_order_acquire); }));
    worker.join();

    CHECK(accepted.load(std::memory_order_relaxed));
    CHECK(Drain(state) == "abc\n");
    CHECK(state.DroppedByteCount() == 0);
}

TEST_CASE("QueuedProducerState takes a chunk larger than the limit into an empty queue", "[queued_producer_state]")
{
    TestState state(QueueFullPolicy::WaitForReader, 4);
    CHECK(state.Append("longer than four\n"));
    CHECK(Drain(state) == "longer than four\n");
}

TEST_CASE("QueuedProducerState stop wakes a worker waiting for room", "[queued_producer_state]")
{
    TestState state(QueueFullPolicy::WaitForReader, 4);
    CHECK(state.Append("full"));

    std::atomic<bool> entered{false};
    std::atomic<int> result{-1};
    std::thread worker([&] {
        entered.store(true, std::memory_order_release);
        result.store(state.Append("more") ? 1 : 0, std::memory_order_release);
    });
    test_common::LetWaiterPark(entered);
    state.RequestStop();
    worker.join();

    CHECK(result.load(std::memory_order_acquire) == 0);
    CHECK(Drain(state) == "full");
}

TEST_CASE("ListenerName puts brackets around an IPv6 address", "[queued_producer_state]")
{
    CHECK(loglib::internal::ListenerName("tcp://", "127.0.0.1", 5140) == "tcp://127.0.0.1:5140");
    CHECK(loglib::internal::ListenerName("udp://", "::1", 5140) == "udp://[::1]:5140");
}
