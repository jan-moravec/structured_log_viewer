#include <loglib/core/error.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/tcp_server_producer.hpp>

#include <test_common/network_log_client.hpp>
#include <test_common/temp_dir.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <thread>

using loglib::TcpServerProducer;
using namespace std::chrono_literals;

namespace
{

std::string DrainUntil(TcpServerProducer &producer, size_t target, std::chrono::milliseconds budget)
{
    std::string buf;
    std::array<char, 4096> chunk{};
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (buf.size() < target && std::chrono::steady_clock::now() < deadline)
    {
        producer.WaitForBytes(50ms);
        for (;;)
        {
            const size_t n = producer.Read(std::span<char>(chunk));
            if (n == 0)
            {
                break;
            }
            buf.append(chunk.data(), n);
        }
    }
    return buf;
}

} // namespace

TEST_CASE("TcpServerProducer: single client send-receive", "[tcp_server_producer][network]")
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    TcpServerProducer producer(opts);
    REQUIRE(producer.BoundPort() != 0);

    test_common::TcpLogClient client("127.0.0.1", producer.BoundPort());
    client.Send("hello\n");
    client.Send("world\n");

    const std::string drained = DrainUntil(producer, /*target*/ 12, 60000ms);
    REQUIRE(drained == "hello\nworld\n");
}

TEST_CASE("TcpServerProducer: drops an oversized line and resumes after it", "[tcp_server_producer][network]")
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    opts.readChunkBytes = 1024;
    opts.maxLineBytes = 1024;
    TcpServerProducer producer(opts);

    test_common::TcpLogClient client("127.0.0.1", producer.BoundPort());
    client.SendRaw(std::string(5000, 'x'));
    client.SendRaw("\nnext\n");

    const std::string drained = DrainUntil(producer, /*target*/ 5, 60000ms);
    CHECK(drained == "next\n");
    CHECK(producer.DroppedByteCount() > 0);
}

TEST_CASE("TcpServerProducer: a full queue drops the oldest lines and counts them", "[tcp_server_producer][network]")
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    opts.maxQueueBytes = 256;
    auto producer = std::make_unique<TcpServerProducer>(opts);
    const uint16_t port = producer->BoundPort();
    CHECK(producer->DroppedByteCount() == 0);

    // Nobody reads, so a later chunk finds earlier bytes in the full queue and drops them. Chunks can arrive together,
    // so keep sending until a drop shows.
    test_common::TcpLogClient client("127.0.0.1", port);
    const std::string line = "a log line that is long enough to overflow the tiny queue\n";
    for (int i = 0; i < 5000 && producer->DroppedByteCount() == 0; ++i)
    {
        client.SendRaw(line);
    }

    CHECK(test_common::WaitUntil([&] { return producer->DroppedByteCount() > 0; }));
}

TEST_CASE(
    "TcpServerProducer: per-session carry preserves line boundaries with two clients", "[tcp_server_producer][network]"
)
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    TcpServerProducer producer(opts);

    test_common::TcpLogClient a("127.0.0.1", producer.BoundPort());
    test_common::TcpLogClient b("127.0.0.1", producer.BoundPort());

    // Write each line in two halves (no trailing newline yet) so a
    // naive "raw concat" producer would torn-line this. The
    // per-session carry must hold each peer's partial until the
    // newline lands. Use `SendRaw` so the test_common helper does
    // not auto-append a newline -- that would defeat the test.
    a.SendRaw("AAAA");
    b.SendRaw("BBBB");
    a.SendRaw("AAAA\n"); // peer A's line completes
    b.SendRaw("BBBB\n"); // peer B's line completes

    const std::string drained = DrainUntil(producer, /*target*/ 18, 60000ms);
    INFO("drained = '" << drained << "'");
    // We don't pin the order of the two peers' lines (depends on
    // accept order + read scheduling), but each must be intact.
    REQUIRE((drained == "AAAAAAAA\nBBBBBBBB\n" || drained == "BBBBBBBB\nAAAAAAAA\n"));
}

TEST_CASE("TcpServerProducer: client disconnect flushes partial-line carry", "[tcp_server_producer][network]")
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    TcpServerProducer producer(opts);

    {
        test_common::TcpLogClient client("127.0.0.1", producer.BoundPort());
        client.Send("partial-without-newline");
    } // client destruction => half-close => server sees EOF + finalises session

    const std::string drained = DrainUntil(producer, /*target*/ 24, 60000ms);
    REQUIRE(drained == "partial-without-newline\n");
    REQUIRE(test_common::WaitUntil([&] { return producer.ActiveClientCount() == 0; }, 60000ms));
    REQUIRE(producer.TotalClientsAccepted() == 1);
}

TEST_CASE("TcpServerProducer: accept cap rejects extra connections", "[tcp_server_producer][network]")
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    opts.maxConcurrentClients = 2;
    TcpServerProducer producer(opts);

    const test_common::TcpLogClient a("127.0.0.1", producer.BoundPort());
    const test_common::TcpLogClient b("127.0.0.1", producer.BoundPort());
    REQUIRE(test_common::WaitUntil([&] { return producer.ActiveClientCount() == 2; }, 60000ms));

    // Third connection: the producer accepts and immediately closes
    // it, so any send racing the close may or may not raise -- we
    // only care that the rejection counter ticks and the client
    // observes the closed connection.
    try
    {
        test_common::TcpLogClient c("127.0.0.1", producer.BoundPort());
        // Best-effort send; the connection is half-open (server-side
        // closed). Don't assert on success here.
        try
        {
            c.Send("rejected\n");
        }
        catch (const std::exception &ex)
        {
            static_cast<void>(ex);
        }
    }
    catch (const std::exception &ex)
    {
        static_cast<void>(ex);
    }

    REQUIRE(test_common::WaitUntil([&] { return producer.TotalClientsRejected() >= 1; }, 60000ms));
    REQUIRE(producer.ActiveClientCount() == 2);
}

TEST_CASE("TcpServerProducer: Stop() unblocks WaitForBytes", "[tcp_server_producer][network]")
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    TcpServerProducer producer(opts);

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
    REQUIRE(woke.load());
    producer.Stop(); // idempotent
}

TEST_CASE("TcpServerProducer: DisplayName starts with tcp:// scheme", "[tcp_server_producer][network]")
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    TcpServerProducer producer(opts);
    const std::string display = producer.DisplayName();
    REQUIRE(display.starts_with("tcp://127.0.0.1:"));
    REQUIRE(display.ends_with(std::to_string(producer.BoundPort())));
}

TEST_CASE("TcpServerProducer: invalid bind address throws", "[tcp_server_producer][network]")
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "not-a-host";
    REQUIRE_THROWS_AS(TcpServerProducer(opts), loglib::IoError);
}

TEST_CASE("TcpServerProducer: a port in use fails to bind", "[tcp_server_producer][network]")
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    const TcpServerProducer first(opts);
    REQUIRE(first.BoundPort() != 0);

    TcpServerProducer::Options again = opts;
    again.port = first.BoundPort();
    REQUIRE_THROWS_AS(TcpServerProducer(again), loglib::IoError);
}

TEST_CASE("TcpServerProducer: a port can listen again after a client session ends", "[tcp_server_producer][network]")
{
    TcpServerProducer::Options opts;
    opts.bindAddress = "127.0.0.1";
    std::uint16_t port = 0;
    {
        TcpServerProducer producer(opts);
        port = producer.BoundPort();
        test_common::TcpLogClient client("127.0.0.1", port);
        client.Send("hello\n");
        REQUIRE(DrainUntil(producer, 6, 60000ms) == "hello\n");
        producer.Stop();
    }

    opts.port = port;
    TcpServerProducer reopened(opts);
    CHECK(reopened.BoundPort() == port);
}

TEST_CASE(
    "TcpServerProducer throws IoError for a TLS certificate that does not exist",
    "[tcp_server_producer][errors][network]"
)
{
    const test_common::TempDir dir("documented_exceptions_tls");
    TcpServerProducer::Options options;
    options.bindAddress = "127.0.0.1";
    options.tls.emplace();
    options.tls->certificateChain = dir.Path() / "missing-cert.pem";
    options.tls->privateKey = dir.Path() / "missing-key.pem";
    CHECK_THROWS_AS(TcpServerProducer(options), loglib::IoError);
}

TEST_CASE("TcpServerProducer throws IoError with a code when it cannot bind", "[tcp_server_producer][errors][network]")
{
    SECTION("an address that cannot be parsed")
    {
        TcpServerProducer::Options options;
        options.bindAddress = "not-a-host";
        try
        {
            const TcpServerProducer producer(options);
            FAIL("expected IoError");
        }
        catch (const loglib::IoError &error)
        {
            CHECK(error.Code());
        }
    }
    SECTION("a port that is already in use")
    {
        TcpServerProducer::Options options;
        options.bindAddress = "127.0.0.1";
        const TcpServerProducer first(options);
        options.port = first.BoundPort();
        try
        {
            const TcpServerProducer second(options);
            FAIL("expected IoError");
        }
        catch (const loglib::IoError &error)
        {
            CHECK(error.Code());
        }
    }
}
