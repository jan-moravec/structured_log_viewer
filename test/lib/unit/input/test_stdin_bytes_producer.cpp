#include <loglib/core/error.hpp>
#include <loglib/input/internal/stdin_bytes_producer_test_access.hpp>
#include <loglib/input/stdin_bytes_producer.hpp>

#include <test_common/pipe.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

using loglib::StdinBytesProducer;
using loglib::internal::StdinBytesProducerTestAccess;
using test_common::Pipe;
using namespace std::chrono_literals;

namespace
{

/// Small-timeout drain helper. Reads from the producer until
/// @p predicate matches or @p deadline elapses. Returns the
/// accumulated bytes.
template <typename Predicate>
std::string DrainUntil(StdinBytesProducer &producer, std::chrono::milliseconds deadline, Predicate predicate)
{
    std::string accumulated;
    const auto start = std::chrono::steady_clock::now();
    std::array<char, 4096> buf{};

    while (true)
    {
        const auto elapsed = std::chrono::steady_clock::now() - start;
        if (elapsed >= deadline)
        {
            break;
        }
        const std::size_t got = producer.Read(std::span<char>(buf));
        if (got > 0)
        {
            accumulated.append(buf.data(), got);
            if (predicate(accumulated))
            {
                return accumulated;
            }
            continue;
        }
        if (predicate(accumulated))
        {
            return accumulated;
        }
        if (producer.IsClosed())
        {
            // Final drain; the worker signalled closed but bytes
            // may still be queued.
            while (true)
            {
                const std::size_t tail = producer.Read(std::span<char>(buf));
                if (tail == 0)
                {
                    break;
                }
                accumulated.append(buf.data(), tail);
            }
            break;
        }
        const auto remaining = deadline - elapsed;
        producer.WaitForBytes(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::min<std::chrono::steady_clock::duration>(remaining, 25ms)
            )
        );
    }
    return accumulated;
}

} // namespace

TEST_CASE("StdinBytesProducer delivers pipe bytes end-to-end", "[stdin_bytes_producer]")
{
    Pipe pipe;
    auto producer = StdinBytesProducerTestAccess::Create(pipe.TakeReadEndOpaque(), {});
    REQUIRE(producer != nullptr);

    pipe.Write("hello\n");
    pipe.Write("world\n");
    pipe.CloseWrite();

    const std::string drained =
        DrainUntil(*producer, 2000ms, [](const std::string &acc) { return acc.contains("world\n"); });
    CHECK(drained == "hello\nworld\n");
}

TEST_CASE("StdinBytesProducer marks closed after write-end EOF", "[stdin_bytes_producer]")
{
    Pipe pipe;
    auto producer = StdinBytesProducerTestAccess::Create(pipe.TakeReadEndOpaque(), {});
    REQUIRE(producer != nullptr);

    pipe.Write("chunk\n");
    pipe.CloseWrite();

    // The producer is closed once the worker has reached the end of input and every queued byte has been read, so read
    // while waiting. Give the worker a generous budget on slow CI.
    std::array<char, 64> buffer{};
    const auto deadline = std::chrono::steady_clock::now() + 2000ms;
    while (!producer->IsClosed() && std::chrono::steady_clock::now() < deadline)
    {
        if (producer->Read(std::span<char>(buffer)) == 0)
        {
            producer->WaitForBytes(25ms);
        }
    }
    CHECK(producer->IsClosed());
}

TEST_CASE("StdinBytesProducer honours a synthetic display name", "[stdin_bytes_producer]")
{
    Pipe pipe;
    StdinBytesProducer::Options options;
    options.displayName = "test-pipe";
    auto producer = StdinBytesProducerTestAccess::Create(pipe.TakeReadEndOpaque(), std::move(options));

    CHECK(producer->DisplayName() == "test-pipe");
}

TEST_CASE("StdinBytesProducer Stop() unblocks a pending WaitForBytes", "[stdin_bytes_producer]")
{
    Pipe pipe;
    auto producer = StdinBytesProducerTestAccess::Create(pipe.TakeReadEndOpaque(), {});
    REQUIRE(producer != nullptr);

    // Start a waiter on a background thread. Without `Stop()`
    // this would park until either the write-end sends bytes
    // or the wait-for timeout expires (whichever comes first).
    // The test enforces the "wakes up fast" property directly.
    std::atomic<bool> waiterReturned{false};
    std::atomic<bool> waiterEntering{false};
    std::thread waiter([&] {
        waiterEntering.store(true, std::memory_order_release);
        producer->WaitForBytes(5000ms);
        waiterReturned.store(true, std::memory_order_release);
    });

    // Let the waiter actually park.
    test_common::LetWaiterPark(waiterEntering);
    producer->Stop();

    const bool returned = test_common::WaitUntil([&] { return waiterReturned.load(std::memory_order_acquire); });
    if (waiter.joinable())
    {
        waiter.join();
    }
    CHECK(returned);
    CHECK(producer->IsClosed());
}

TEST_CASE("StdinBytesProducer Stop is idempotent", "[stdin_bytes_producer]")
{
    Pipe pipe;
    auto producer = StdinBytesProducerTestAccess::Create(pipe.TakeReadEndOpaque(), {});

    producer->Stop();
    producer->Stop();
    CHECK(producer->IsClosed());
}

TEST_CASE("StdinBytesProducer Stop is safe under concurrent callers", "[stdin_bytes_producer]")
{
    // Regression: two threads racing `Stop()` used to both call
    // `mWorker.join()` on the CAS-loser branch (UB). Peers now
    // park on a "stop finished" latch until the CAS winner
    // publishes it, so all peer returns imply a fully quiesced
    // producer.
    constexpr int PEER_COUNT = 8;
    Pipe pipe;
    auto producer = StdinBytesProducerTestAccess::Create(pipe.TakeReadEndOpaque(), {});
    REQUIRE(producer != nullptr);

    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> peers;
    peers.reserve(PEER_COUNT);
    for (int i = 0; i < PEER_COUNT; ++i)
    {
        peers.emplace_back([&] {
            ready.fetch_add(1, std::memory_order_release);
            while (!go.load(std::memory_order_acquire))
            {
                std::this_thread::yield();
            }
            producer->Stop();
        });
    }

    while (ready.load(std::memory_order_acquire) < PEER_COUNT)
    {
        std::this_thread::yield();
    }
    go.store(true, std::memory_order_release);

    for (auto &t : peers)
    {
        t.join();
    }

    // Every peer's `Stop()` return has to imply the producer is
    // observably closed, regardless of which thread won the CAS.
    CHECK(producer->IsClosed());
}

TEST_CASE("StdinBytesProducer waits for the reader when its queue is full and loses no byte", "[stdin_bytes_producer]")
{
    // Far more than the queue limit plus the pipe buffer, so the writer can only finish once the reader drains.
    constexpr std::size_t PAYLOAD_BYTES = 1024UZ * 1024UZ;
    std::string payload;
    payload.reserve(PAYLOAD_BYTES + 32);
    for (std::size_t line = 0; payload.size() < PAYLOAD_BYTES; ++line)
    {
        payload += "line " + std::to_string(line) + '\n';
    }

    Pipe pipe;
    StdinBytesProducer::Options options;
    options.readChunkBytes = 4UZ * 1024UZ;
    options.maxQueueBytes = 64UZ * 1024UZ;
    auto producer = StdinBytesProducerTestAccess::Create(pipe.TakeReadEndOpaque(), std::move(options));
    REQUIRE(producer != nullptr);

    std::atomic<bool> writerDone{false};
    std::thread writer([&] {
        pipe.Write(payload);
        pipe.CloseWrite();
        writerDone.store(true, std::memory_order_release);
    });

    // Nothing reads yet, so the queue fills and the worker stops taking bytes from the pipe. The writer must still be
    // blocked after a while; a producer that dropped bytes would have let it finish.
    test_common::SleepToProveAbsence(300ms);
    CHECK_FALSE(writerDone.load(std::memory_order_acquire));

    const std::string drained =
        DrainUntil(*producer, 60000ms, [&](const std::string &bytes) { return bytes.size() >= payload.size(); });
    writer.join();

    CHECK(drained.size() == payload.size());
    CHECK(drained == payload);
    CHECK(producer->DroppedByteCount() == 0);
    CHECK(test_common::WaitUntil([&] { return producer->IsClosed(); }));
}

TEST_CASE("StdinBytesProducer Stop wakes a worker that waits for room in the queue", "[stdin_bytes_producer]")
{
    constexpr std::size_t MAX_QUEUE_BYTES = 2048;
    Pipe pipe;
    StdinBytesProducer::Options options;
    options.readChunkBytes = 1024;
    options.maxQueueBytes = MAX_QUEUE_BYTES;
    auto producer = StdinBytesProducerTestAccess::Create(pipe.TakeReadEndOpaque(), std::move(options));
    REQUIRE(producer != nullptr);

    // Two reads fill the queue and the third waits for room. The writes complete because the worker keeps reading
    // until it waits, and the pipe holds the rest.
    pipe.Write(std::string(4096, 'x'));
    // Nothing marks the moment the worker starts to wait, so give it time to get there. The test also passes if it has
    // not, but then it does not exercise the wait.
    test_common::SleepToProveAbsence(200ms);

    const auto start = std::chrono::steady_clock::now();
    producer->Stop();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed < 5s);

    // What was queued before the stop can still be read, and then the producer is closed.
    std::array<char, 8192> buffer{};
    std::size_t total = 0;
    while (const std::size_t got = producer->Read(std::span<char>(buffer)))
    {
        total += got;
    }
    CHECK(total <= MAX_QUEUE_BYTES);
    CHECK(producer->IsClosed());
}

TEST_CASE("StdinBytesProducer throws IoError for an invalid standard input handle", "[stdin_bytes_producer][errors]")
{
    void *const invalidHandle = std::bit_cast<void *>(static_cast<std::intptr_t>(-1));
    CHECK_THROWS_AS(
        StdinBytesProducerTestAccess::Create(invalidHandle, StdinBytesProducer::Options{}), loglib::IoError
    );
}
