// Standard input benchmark: a thread writes logfmt lines into a pipe, StdinBytesProducer reads the other end, and a
// streaming parse feeds the lines into a LogTable. The figure is bytes per second from the first write to the arrival
// of the last row, so it includes the pipe, the producer's queue and the parse.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/common.hpp>

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/internal/stdin_bytes_producer_test_access.hpp>
#include <loglib/input/stdin_bytes_producer.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>
#include <test_common/pipe.hpp>

#include <benchmark/benchmark.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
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

/** The writer sends the lines in chunks of about this size, like a program writing to a pipe through a buffer. */
constexpr std::size_t CHUNK_BYTES = 64UZ * 1024UZ;

/** The same row count as the network benchmarks, so the figures compare. */
constexpr std::size_t STDIN_ROWS = 250'000;

/** The longest the run waits for the last row. */
constexpr auto RUN_TIMEOUT = 60s;

struct Payload
{
    std::vector<std::string> chunks;
    std::size_t bytes = 0;
    std::size_t rows = 0;
};

std::unique_ptr<Payload> MakePayload(std::size_t rows)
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
        if (chunk.size() >= CHUNK_BYTES)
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

/**
 * One run over a fresh pipe, producer, table and parser. Returns the seconds from the first write to the last row, or
 * a negative number when rows were lost.
 */
double RunOnce(const Payload &payload)
{
    test_common::Pipe pipe;
    std::unique_ptr<BytesProducer> producer =
        internal::StdinBytesProducerTestAccess::Create(pipe.TakeReadEndOpaque(), StdinBytesProducer::Options{});
    BytesProducer *producerPtr = producer.get();

    const std::shared_ptr<const LogConfiguration> configuration = MakeTimestampConfiguration();
    LogTable table{ColumnLayout(configuration->columns)};
    table.SetTimeSettings({.displayZone = TestTimeZone(), .sourceTime = {.zone = TestTimeZone()}});
    auto owned = std::make_unique<StreamLineSource>(std::filesystem::path("stdin"));
    StreamLineSource &source = *owned;
    table.AddSource(std::move(owned));

    CountingSink sink;
    sink.table = &table;
    StopSource stop;
    ParserOptions options;
    options.stopToken = stop.GetToken();
    options.columns = configuration->columns;
    options.sourceTime.zone = table.TimeSettings().sourceTime.zone;
    std::thread parser([&] { ParseStream(*producer, source, LogfmtSpec(), sink, options); });

    const auto start = std::chrono::steady_clock::now();
    const auto deadline = start + RUN_TIMEOUT;
    std::thread writer([&] {
        for (const std::string &chunk : payload.chunks)
        {
            pipe.Write(chunk);
        }
        pipe.CloseWrite();
    });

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

struct StdinInput
{
    std::shared_ptr<LazyInput<Payload>> payload;
};

} // namespace

void RegisterStdinBenchmarks()
{
    const auto payload = MakeLazy<Payload>([] { return MakePayload(STDIN_ROWS); });
    RegisterLarge<StdinInput>(
        "Standard input throughput, " + CountText(STDIN_ROWS) + " logfmt lines into a LogTable",
        [payload] {
            InitializeTimezoneData();
            return std::make_unique<StdinInput>(StdinInput{.payload = payload});
        },
        [](StdinInput &input, benchmark::State &state, bool first) {
            const Payload &data = input.payload->Get();
            if (first)
            {
                RunOnce(data);
            }
            for (const auto _ : state)
            {
                const double seconds = RunOnce(data);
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

} // namespace bench
