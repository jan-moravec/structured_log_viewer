// Live-source throughput benchmarks: a thread writes logfmt lines into standard input, a TCP connection or UDP
// datagrams, the matching producer reads them, and a streaming parse feeds the lines into a LogTable. The figure is
// bytes per second from the first write to the arrival of the last row, so it includes the transport, the producer's
// queue and the parse.
//
// The writer runs in this process, on its own thread, during the timed window, so the figure includes the cost of
// writing. The network producers have no queue limit, so a slow parse delays the writer and does not drop lines. The
// UDP writer waits until the producer has received all but a few datagrams, so the socket buffer never overflows.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/time_zones.hpp>

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/internal/stdin_bytes_producer_test_access.hpp>
#include <loglib/input/stdin_bytes_producer.hpp>
#include <loglib/input/tcp_server_producer.hpp>
#include <loglib/input/udp_server_producer.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>
#include <test_common/network_log_client.hpp>
#include <test_common/pipe.hpp>

#include <benchmark/benchmark.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;
using namespace std::chrono_literals;

namespace bench
{

namespace
{

/** Standard input gets chunks of about this size, like a program writing to a pipe through a buffer. */
constexpr std::size_t PIPE_CHUNK_BYTES = 64UZ * 1024UZ;

/** Lines are grouped into chunks of about this size for the network. One chunk is one datagram, whole lines only. */
constexpr std::size_t NETWORK_CHUNK_BYTES = 8000;

/** How many datagrams the UDP writer may have in flight. Together they stay below the smallest socket buffer. */
constexpr std::size_t UDP_WINDOW = 4;

/** A run takes about 3 microseconds a line, so the benchmarks use a quarter of the rows of the other tables. */
constexpr std::size_t LIVE_ROWS = 250'000;

/** The longest the run waits for the last row. */
constexpr auto RUN_TIMEOUT = 60s;

enum class Transport : std::uint8_t
{
    StandardInput,
    Tcp,
    Udp,
};

/** The lines to write, in chunks of whole lines. */
struct Payload
{
    std::vector<std::string> chunks;
    std::size_t bytes = 0;
    std::size_t rows = 0;
};

std::unique_ptr<Payload> MakePayload(std::size_t rows, std::size_t chunkBytes)
{
    auto payload = std::make_unique<Payload>();
    payload->rows = rows;
    const test_common::LogFormat format = test_common::Logfmt();
    const test_common::TimestampPolicy timestamps = DeterministicBenchmarkTimestamps();
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed)
    std::mt19937 rng(LARGE_FIXTURE_SEED);
    std::string chunk;
    for (std::size_t i = 0; i < rows; ++i)
    {
        chunk += format.writeLine(test_common::GenerateRandomLogRecord(rng, i, timestamps));
        chunk += '\n';
        if (chunk.size() >= chunkBytes)
        {
            payload->bytes += chunk.size();
            payload->chunks.push_back(std::move(chunk));
            chunk.clear();
        }
    }
    if (!chunk.empty())
    {
        payload->bytes += chunk.size();
        payload->chunks.push_back(std::move(chunk));
    }
    return payload;
}

/** Appends every batch to the table like the application does, and counts the rows as they arrive. */
struct CountingSink final : StreamSink
{
    std::atomic<std::size_t> rows{0};

    void OnBatch(RowBatch batch) override
    {
        const std::size_t count = batch.lines.size();
        StreamSink::OnBatch(std::move(batch));
        rows.fetch_add(count, std::memory_order_release);
    }
};

/** A producer under test with the means to write into it from another thread. */
struct LiveSource
{
    std::unique_ptr<BytesProducer> producer;
    /** Name of the line source the table gets. */
    std::string sourceName;
    /** Writes every chunk of the payload, then closes the writing end. Runs on the writer thread; stops at deadline. */
    std::function<void(const Payload &, std::chrono::steady_clock::time_point deadline)> write;
    /** Anything the writer needs that must outlive it: the pipe, the clients. */
    std::shared_ptr<void> keepAlive;
};

LiveSource OpenStandardInput()
{
    const auto pipe = std::make_shared<test_common::Pipe>();
    LiveSource source;
    source.producer =
        internal::StdinBytesProducerTestAccess::Create(pipe->TakeReadEndOpaque(), StdinBytesProducer::Options{});
    source.sourceName = "stdin";
    source.write = [pipe](const Payload &payload, std::chrono::steady_clock::time_point /*deadline*/) {
        for (const std::string &chunk : payload.chunks)
        {
            pipe->Write(chunk);
        }
        pipe->CloseWrite();
    };
    source.keepAlive = pipe;
    return source;
}

LiveSource OpenTcp()
{
    TcpServerProducer::Options options;
    options.bindAddress = "127.0.0.1";
    options.maxQueueBytes = 0;
    auto created = std::make_unique<TcpServerProducer>(options);
    const TcpServerProducer *tcp = created.get();
    const std::uint16_t port = created->BoundPort();

    // The client connects before the timer starts.
    const auto client = std::make_shared<test_common::TcpLogClient>("127.0.0.1", port);
    const auto connectDeadline = std::chrono::steady_clock::now() + 5s;
    while (tcp->ActiveClientCount() == 0 && std::chrono::steady_clock::now() < connectDeadline)
    {
        std::this_thread::sleep_for(100us);
    }

    LiveSource source;
    source.producer = std::move(created);
    source.sourceName = "network";
    source.write = [client](const Payload &payload, std::chrono::steady_clock::time_point /*deadline*/) {
        for (const std::string &chunk : payload.chunks)
        {
            client->SendRaw(chunk);
        }
    };
    source.keepAlive = client;
    return source;
}

LiveSource OpenUdp()
{
    UdpServerProducer::Options options;
    options.bindAddress = "127.0.0.1";
    options.maxQueueBytes = 0;
    auto created = std::make_unique<UdpServerProducer>(options);
    const UdpServerProducer *udp = created.get();
    const std::uint16_t port = created->BoundPort();
    const auto client = std::make_shared<test_common::UdpLogClient>("127.0.0.1", port);

    LiveSource source;
    source.producer = std::move(created);
    source.sourceName = "network";
    source.write = [client, udp](const Payload &payload, std::chrono::steady_clock::time_point deadline) {
        std::size_t datagrams = 0;
        for (const std::string &chunk : payload.chunks)
        {
            while (datagrams - std::min(datagrams, udp->DatagramCount()) >= UDP_WINDOW)
            {
                if (std::chrono::steady_clock::now() > deadline)
                {
                    return;
                }
                std::this_thread::yield();
            }
            client->Send(chunk);
            ++datagrams;
        }
    };
    source.keepAlive = client;
    return source;
}

/** Opens the producer and connects the writer. For TCP this waits until the server sees the client. */
LiveSource OpenLiveSource(Transport transport)
{
    switch (transport)
    {
    case Transport::StandardInput:
        return OpenStandardInput();
    case Transport::Tcp:
        return OpenTcp();
    case Transport::Udp:
        break;
    }
    return OpenUdp();
}

/**
 * One run over a fresh source, table and parser: seconds from the first write to the last row, or -1 if rows were
 * lost.
 */
double RunOnce(const Payload &payload, Transport transport)
{
    LiveSource live = OpenLiveSource(transport);
    BytesProducer *producerPtr = live.producer.get();

    const std::shared_ptr<const LogConfiguration> configuration = MakeTimestampConfiguration();
    LogTable table{ColumnLayout(configuration->columns)};
    table.SetTimeSettings({.displayZone = TestTimeZone(), .sourceTime = {.zone = TestTimeZone()}});
    auto owned = std::make_unique<StreamLineSource>(std::filesystem::path(live.sourceName));
    StreamLineSource &source = *owned;
    table.AddSource(std::move(owned));

    CountingSink sink;
    sink.table = &table;
    StopSource stop;
    ParserOptions options;
    options.stopToken = stop.GetToken();
    options.columns = configuration->columns;
    options.sourceTime.zone = table.TimeSettings().sourceTime.zone;
    std::thread parser([&] { ParseStream(*live.producer, source, LogfmtSpec(), sink, options); });

    const auto start = std::chrono::steady_clock::now();
    const auto deadline = start + RUN_TIMEOUT;
    std::thread writer([&] { live.write(payload, deadline); });

    while (sink.rows.load(std::memory_order_acquire) < payload.rows && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(50us);
    }
    const auto end = std::chrono::steady_clock::now();

    writer.join();
    producerPtr->Stop();
    stop.RequestStop();
    parser.join();

    const bool complete = table.RowCount() == payload.rows && producerPtr->DroppedByteCount() == 0;
    return complete ? std::chrono::duration<double>(end - start).count() : -1.0;
}

struct LiveInput
{
    std::shared_ptr<LazyInput<Payload>> payload;
};

void RegisterLiveSource(const char *label, Transport transport, const std::shared_ptr<LazyInput<Payload>> &payload)
{
    RegisterLarge<LiveInput>(
        std::string(label) + " throughput, " + CountText(LIVE_ROWS) + " logfmt lines into a LogTable",
        FULL_TIER,
        [payload] {
            InitializeTimezoneData();
            return std::make_unique<LiveInput>(LiveInput{.payload = payload});
        },
        [transport](LiveInput &input, benchmark::State &state, bool first) {
            const Payload &data = input.payload->Get();
            if (first)
            {
                RunOnce(data, transport);
            }
            for (const auto _ : state)
            {
                const double seconds = RunOnce(data, transport);
                if (seconds < 0.0)
                {
                    Fail(state, "the table did not receive every row");
                    return;
                }
                state.SetIterationTime(seconds);
            }
            const auto iterations = static_cast<std::int64_t>(state.iterations());
            state.SetBytesProcessed(iterations * static_cast<std::int64_t>(data.bytes));
            state.SetItemsProcessed(iterations * static_cast<std::int64_t>(data.rows));
        },
        LargeOptions{.manualTime = true}
    );
}

} // namespace

void RegisterLiveSourceBenchmarks()
{
    // Standard input writes bigger chunks than a datagram holds, so it has a payload of its own.
    const auto pipePayload = MakeLazy<Payload>([] { return MakePayload(LIVE_ROWS, PIPE_CHUNK_BYTES); });
    const auto networkPayload = MakeLazy<Payload>([] { return MakePayload(LIVE_ROWS, NETWORK_CHUNK_BYTES); });
    RegisterLiveSource("Standard input", Transport::StandardInput, pipePayload);
    RegisterLiveSource("TCP", Transport::Tcp, networkPayload);
    RegisterLiveSource("UDP", Transport::Udp, networkPayload);
}

} // namespace bench
