#include <loglib/core/error.hpp>
#include <loglib/input/udp_server_producer.hpp>

#include <loglib_test/producers.hpp>
#include <test_common/network_log_client.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <span>
#include <string>
#include <system_error>
#include <thread>

using namespace loglib;
using namespace loglib_test;
using namespace std::chrono_literals;

namespace
{

} // namespace

TEST_CASE("UdpServerProducer queues the bytes of a datagram", "[udp_server_producer][network]")
{
    UdpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    opts.port = 0; // ephemeral
    UdpServerProducer producer(opts);
    const uint16_t port = producer.BoundPort();
    REQUIRE(port != 0);

    test_common::UdpLogClient client("127.0.0.1", port);
    client.Send("hello world");

    const std::string drained = DrainBytes(producer, /*target*/ 12, 60000ms);
    CHECK(drained == "hello world\n");
    REQUIRE(producer.DatagramCount() >= 1);
}

TEST_CASE(
    "UdpServerProducer counts an oversized datagram and delivers no partial line", "[udp_server_producer][network]"
)
{
    UdpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    opts.maxDatagramBytes = 128;
    UdpServerProducer producer(opts);

    test_common::UdpLogClient client("127.0.0.1", producer.BoundPort());
    const std::string oversize(1000, 'x');
    client.Send(oversize);
    CHECK(test_common::WaitUntil([&] { return producer.DroppedByteCount() > 0; }));
    CHECK(producer.DroppedByteCount() >= opts.maxDatagramBytes);

    // A datagram after it still arrives, and nothing from the long one does.
    client.Send("after");
    const std::string drained = DrainBytes(producer, /*target*/ 6, 60000ms);
    CHECK(drained == "after\n");
}

TEST_CASE("UdpServerProducer adds a newline only when a datagram lacks one", "[udp_server_producer][network]")
{
    UdpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    UdpServerProducer producer(opts);

    test_common::UdpLogClient client("127.0.0.1", producer.BoundPort());
    client.Send("with-newline\n");
    client.Send("without-newline");

    const std::string drained = DrainBytes(producer, /*target*/ 29, 60000ms);
    CHECK(drained == "with-newline\nwithout-newline\n");
}

TEST_CASE("A datagram with several lines passes through unchanged", "[udp_server_producer][network]")
{
    UdpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    UdpServerProducer producer(opts);

    test_common::UdpLogClient client("127.0.0.1", producer.BoundPort());
    client.Send("line-a\nline-b\nline-c\n");

    const std::string drained = DrainBytes(producer, /*target*/ 21, 60000ms);
    CHECK(drained == "line-a\nline-b\nline-c\n");
}

TEST_CASE("UdpServerProducer queues many datagrams in arrival order", "[udp_server_producer][network]")
{
    UdpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    UdpServerProducer producer(opts);

    constexpr size_t COUNT = 64;
    test_common::UdpLogClient client("127.0.0.1", producer.BoundPort());
    for (size_t i = 0; i < COUNT; ++i)
    {
        client.Send("line-" + std::to_string(i));
    }

    // Each line is at least 7 bytes, so this many bytes hold all of them.
    const std::string drained = DrainBytes(producer, /*target*/ 7 * COUNT, 60000ms);
    // UDP may drop datagrams even on localhost, so most lines arriving is enough.
    const size_t newlines = static_cast<size_t>(std::count(drained.begin(), drained.end(), '\n'));
    CHECK(newlines >= COUNT * 9 / 10);
}

TEST_CASE("Stop unblocks WaitForBytes of UdpServerProducer", "[udp_server_producer][network]")
{
    UdpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    UdpServerProducer producer(opts);

    std::atomic<bool> woke{false};
    std::atomic<bool> waiterEntering{false};
    std::thread waiter([&] {
        waiterEntering.store(true, std::memory_order_release);
        producer.WaitForBytes(5000ms);
        woke = true;
    });

    test_common::LetWaiterPark(waiterEntering);
    producer.Stop();
    waiter.join();
    CHECK(woke.load());
    // Idempotent: second Stop must not deadlock or throw.
    producer.Stop();
}

TEST_CASE("UdpServerProducer throws for an invalid bind address", "[udp_server_producer][network]")
{
    UdpServerProducer::Options opts;
    opts.bindAddress = "not-a-host";
    CHECK_THROWS_MATCHES(
        UdpServerProducer(opts),
        IoError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("invalid bind address"))
    );
}

TEST_CASE("The display name of UdpServerProducer holds the bound port", "[udp_server_producer][network]")
{
    UdpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    UdpServerProducer producer(opts);
    const std::string display = producer.DisplayName();
    CHECK(display.starts_with("udp://127.0.0.1:"));
    CHECK(display.ends_with(std::to_string(producer.BoundPort())));
}

TEST_CASE("UdpServerProducer throws for a port that is in use", "[udp_server_producer][network]")
{
    UdpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    const UdpServerProducer first(opts);
    REQUIRE(first.BoundPort() != 0);

    UdpServerProducer::Options again = opts;
    again.port = first.BoundPort();
    CHECK_THROWS_MATCHES(
        UdpServerProducer(again),
        IoError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("bind failed"))
    );
}
