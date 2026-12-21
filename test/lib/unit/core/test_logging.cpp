#include <loglib/core/diagnostic_fields.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/input/tcp_server_producer.hpp>
#include <loglib/input/udp_server_producer.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib_test/common.hpp>

#include <test_common/network_log_client.hpp>
#include <test_common/temp_dir.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>
#include <glaze/glaze.hpp>
#include <jspdlog/testing.h>

#include <zlib.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

constexpr int ROW_COUNT = 12;

[[nodiscard]] std::string JsonRows()
{
    std::string bytes;
    for (int i = 0; i < ROW_COUNT; ++i)
    {
        bytes += R"({"level":"info","n":)" + std::to_string(i) + "}\n";
    }
    return bytes;
}

[[nodiscard]] std::string Gzip(const std::string &input)
{
    z_stream strm{};
    REQUIRE(::deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    std::string out(::deflateBound(&strm, static_cast<uLong>(input.size())), '\0');
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    strm.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(input.data()));
    strm.avail_in = static_cast<uInt>(input.size());
    strm.next_out = reinterpret_cast<Bytef *>(out.data());
    strm.avail_out = static_cast<uInt>(out.size());
    REQUIRE(::deflate(&strm, Z_FINISH) == Z_STREAM_END);
    out.resize(strm.total_out);
    ::deflateEnd(&strm);
    return out;
}

[[nodiscard]] std::string Utf8(const std::filesystem::path &path)
{
    const auto text = path.u8string();
    return {reinterpret_cast<const char *>(text.data()), text.size()};
}

/** The keys a line may have: the constants of diagnostic_fields.hpp, and the keys jspdlog writes itself. */
constexpr auto KNOWN_KEYS = std::to_array<std::string_view>({
    field::INPUT,     field::LISTEN,
    field::PEER,      field::SESSION,
    field::COMMAND,   field::FORMAT,
    field::CODEC,     field::ROWS,
    field::ERRORS,    field::BYTES,
    field::THREADS,   field::ELAPSED_MS,
    field::CANCELLED, field::DROPPED_BYTES,
    field::CLIENTS,   field::VERSION,
    field::EXIT_CODE, "logger",
    "level",          "message",
    "error",          "source",
});

/**
 * The top-level keys of one JSON line, in the order they are written and with repeats. A JSON library would merge a
 * repeated key, which is what has to be seen here.
 */
[[nodiscard]] std::vector<std::string> TopLevelKeys(std::string_view line)
{
    std::vector<std::string> keys;
    int depth = 0;
    for (std::size_t i = 0; i < line.size(); ++i)
    {
        const char c = line[i];
        if (c == '{' || c == '[')
        {
            ++depth;
        }
        else if (c == '}' || c == ']')
        {
            --depth;
        }
        else if (c == '"')
        {
            const std::size_t start = ++i;
            while (i < line.size() && line[i] != '"')
            {
                i += line[i] == '\\' ? 2 : 1;
            }
            if (depth == 1 && i + 1 < line.size() && line[i + 1] == ':')
            {
                keys.emplace_back(line.substr(start, i - start));
            }
        }
    }
    return keys;
}

/** Checks what every line loglib writes must satisfy. */
void CheckLines(const jspdlog::testing::capture_sink &sink, std::string_view loggerName = "test")
{
    for (const std::string &line : sink.lines())
    {
        INFO(line);
        glz::generic json;
        REQUIRE_FALSE(glz::read_json(json, line));
        CHECK(json["logger"].get<std::string>() == loggerName);

        std::vector<std::string> keys = TopLevelKeys(line);
        for (const std::string &key : keys)
        {
            INFO("key " << key);
            CHECK(std::ranges::find(KNOWN_KEYS, std::string_view(key)) != KNOWN_KEYS.end());
        }
        std::ranges::sort(keys);
        CHECK(std::ranges::adjacent_find(keys) == keys.end());
    }
}

/** The captured lines with the given message, parsed. */
[[nodiscard]] std::vector<glz::generic> LinesWith(const jspdlog::testing::capture_sink &sink, std::string_view message)
{
    std::vector<glz::generic> found;
    for (const std::string &line : sink.lines())
    {
        glz::generic json;
        REQUIRE_FALSE(glz::read_json(json, line));
        if (json.contains("message") && json["message"].get<std::string>() == message)
        {
            found.push_back(std::move(json));
        }
    }
    return found;
}

void ParseWith(const std::filesystem::path &path, const jspdlog::json_logger &logger)
{
    LogTable table;
    ParserOptions options;
    options.logger = logger;
    const ParseOutcome outcome =
        ParseIntoTable(table, std::make_unique<FileLineSource>(path), FormatSpec{.format = LogFormat::Json}, options);
    REQUIRE(table.RowCount() == ROW_COUNT);
    REQUIRE(outcome.errors.empty());
}

} // namespace

TEST_CASE("ParseFile logs its start and its end", "[logging]")
{
    const test_common::TempDir dir("logging_parse");
    const auto path = dir.Write("rows.jsonl", JsonRows());
    auto [log, sink] = jspdlog::testing::make_capture_logger();

    ParseWith(path, log);

    CheckLines(*sink);
    auto started = LinesWith(*sink, "file parse started");
    REQUIRE(started.size() == 1);
    CHECK(started[0]["format"].get<std::string>() == "json");
    CHECK(started[0]["bytes"].get<double>() == static_cast<double>(JsonRows().size()));
    CHECK(started[0]["threads"].get<double>() >= 1);

    auto finished = LinesWith(*sink, "file parse finished");
    REQUIRE(finished.size() == 1);
    CHECK(finished[0]["input"].get<std::string>() == Utf8(path));
    CHECK(finished[0]["rows"].get<double>() == ROW_COUNT);
    CHECK(finished[0]["errors"].get<double>() == 0);
    CHECK(finished[0]["cancelled"].get<bool>() == false);
    CHECK(finished[0].contains("elapsed_ms"));
}

TEST_CASE("ParseIntoTable logs the input once", "[logging]")
{
    const test_common::TempDir dir("logging_parse_into_table");
    const auto path = dir.Write("rows.jsonl", JsonRows());
    auto [log, sink] = jspdlog::testing::make_capture_logger();

    ParseWith(path, log);

    CheckLines(*sink);
    REQUIRE_FALSE(sink->lines().empty());
    for (const std::string &line : sink->lines())
    {
        const std::vector<std::string> keys = TopLevelKeys(line);
        CHECK(std::ranges::count(keys, std::string(field::INPUT)) == 1);
    }
}

TEST_CASE("A loglib line records the call site", "[logging]")
{
    const test_common::TempDir dir("logging_call_site");
    const auto path = dir.Write("rows.jsonl", JsonRows());
    jspdlog::json_options format = jspdlog::testing::stable_options();
    format.source.enabled = true;
    auto [log, sink] = jspdlog::testing::make_capture_logger("test", format);

    ParseWith(path, log);

    CheckLines(*sink);
    auto finished = LinesWith(*sink, "file parse finished");
    REQUIRE(finished.size() == 1);
    CHECK(finished[0]["source"]["file"].get<std::string>() == "parse.cpp");
    CHECK(finished[0]["source"]["function"].get<std::string>().find("ParseFile") != std::string::npos);
}

TEST_CASE("A field the caller bound is in every loglib line", "[logging]")
{
    const test_common::TempDir dir("logging_bound");
    const auto path = dir.Write("rows.jsonl", JsonRows());
    auto [log, sink] = jspdlog::testing::make_capture_logger();

    ParseWith(path, log.with({field::SESSION, 7}));

    CheckLines(*sink);
    REQUIRE_FALSE(sink->lines().empty());
    for (const std::string &line : sink->lines())
    {
        CHECK(line.contains(R"("session":7)"));
    }
}

TEST_CASE("OpenFileSource logs a decompression with its codec", "[logging]")
{
    const test_common::TempDir dir("logging_gzip");
    const auto path = dir.Write("rows.jsonl.gz", Gzip(JsonRows()));
    auto [log, sink] = jspdlog::testing::make_capture_logger();

    const OpenedFile opened = OpenFileSource(path, DecompressedFile::Options{.logger = log});

    CheckLines(*sink);
    auto decompressed = LinesWith(*sink, "file decompressed");
    REQUIRE(decompressed.size() == 1);
    CHECK(decompressed[0]["level"].get<std::string>() == "debug");
    CHECK(decompressed[0]["input"].get<std::string>() == Utf8(path));
    CHECK(decompressed[0]["codec"].get<std::string>() == "gzip");
    CHECK(decompressed[0]["bytes"].get<double>() == static_cast<double>(JsonRows().size()));
}

TEST_CASE("LoadFile passes its logger to the decompression and the parse", "[logging]")
{
    const test_common::TempDir dir("logging_load");
    const auto path = dir.Write("rows.jsonl.gz", Gzip(JsonRows()));
    auto [log, sink] = jspdlog::testing::make_capture_logger();

    LoadOptions options;
    options.logger = log;
    const LoadResult result = LoadFile(path, std::move(options));
    REQUIRE(result.table.RowCount() == ROW_COUNT);

    CheckLines(*sink);
    CHECK(LinesWith(*sink, "file decompressed").size() == 1);
    CHECK(LinesWith(*sink, "file parse finished").size() == 1);
}

TEST_CASE("A logger at info gets no debug line from loglib", "[logging]")
{
    const test_common::TempDir dir("logging_level");
    const auto path = dir.Write("rows.jsonl", JsonRows());
    auto [log, sink] = jspdlog::testing::make_capture_logger();
    log.set_level(jspdlog::level::info);

    ParseWith(path, log);

    CheckLines(*sink);
    CHECK(LinesWith(*sink, "file parse finished").size() == 1);
    CHECK(LinesWith(*sink, "file parse started").empty());
}

TEST_CASE("TcpServerProducer logs a client's connection and its end", "[logging][network]")
{
    auto [log, sink] = jspdlog::testing::make_capture_logger();
    {
        TcpServerProducer::Options options;
        options.bindAddress = "127.0.0.1";
        options.logger = log;
        TcpServerProducer producer(options);

        {
            test_common::TcpLogClient client("127.0.0.1", producer.BoundPort());
            client.Send("hello");
            REQUIRE(test_common::WaitUntil([&] { return producer.TotalClientsAccepted() == 1; }));
        }
        REQUIRE(test_common::WaitUntil([&] { return producer.ActiveClientCount() == 0; }));
    }

    CheckLines(*sink);
    auto connected = LinesWith(*sink, "client connected");
    auto disconnected = LinesWith(*sink, "client disconnected");
    REQUIRE(connected.size() == 1);
    REQUIRE(disconnected.size() == 1);
    CHECK(connected[0]["peer"].get<std::string>().starts_with("127.0.0.1:"));
    CHECK(connected[0]["peer"].get<std::string>() == disconnected[0]["peer"].get<std::string>());
    CHECK(connected[0]["listen"].get<std::string>().starts_with("tcp://127.0.0.1:"));
    CHECK(disconnected[0]["bytes"].get<double>() > 0);
    CHECK(LinesWith(*sink, "listening").size() == 1);
    auto stopped = LinesWith(*sink, "stopped listening");
    REQUIRE(stopped.size() == 1);
    CHECK(stopped[0]["clients"].get<double>() == 1);
    CHECK(stopped[0]["dropped_bytes"].get<double>() == 0);
}

TEST_CASE("TcpServerProducer logs a client it rejects", "[logging][network]")
{
    auto [log, sink] = jspdlog::testing::make_capture_logger();
    {
        TcpServerProducer::Options options;
        options.bindAddress = "127.0.0.1";
        options.maxConcurrentClients = 1;
        options.logger = log;
        TcpServerProducer producer(options);

        test_common::TcpLogClient first("127.0.0.1", producer.BoundPort());
        first.Send("hello");
        REQUIRE(test_common::WaitUntil([&] { return producer.TotalClientsAccepted() == 1; }));
        const test_common::TcpLogClient second("127.0.0.1", producer.BoundPort());
        REQUIRE(test_common::WaitUntil([&] { return producer.TotalClientsRejected() == 1; }));
    }

    CheckLines(*sink);
    auto rejected = LinesWith(*sink, "client rejected, too many clients");
    REQUIRE(rejected.size() == 1);
    CHECK(rejected[0]["level"].get<std::string>() == "warning");
    CHECK(rejected[0]["peer"].get<std::string>().starts_with("127.0.0.1:"));
    CHECK(rejected[0]["clients"].get<double>() == 1);
}

TEST_CASE("UdpServerProducer logs truncated datagrams once, at stop", "[logging][network]")
{
    auto [log, sink] = jspdlog::testing::make_capture_logger();
    {
        UdpServerProducer::Options options;
        options.bindAddress = "127.0.0.1";
        options.maxDatagramBytes = 128;
        options.logger = log;
        UdpServerProducer producer(options);

        test_common::UdpLogClient client("127.0.0.1", producer.BoundPort());
        const std::string oversize(1000, 'x');
        for (std::size_t sent = 1; sent <= 3; ++sent)
        {
            client.Send(oversize);
            REQUIRE(test_common::WaitUntil([&] { return producer.DatagramCount() == sent; }));
        }
        CHECK(LinesWith(*sink, "datagrams truncated").empty());
    }

    CheckLines(*sink);
    auto truncated = LinesWith(*sink, "datagrams truncated");
    REQUIRE(truncated.size() == 1);
    CHECK(truncated[0]["level"].get<std::string>() == "warning");
    CHECK(truncated[0]["bytes"].get<double>() > 0);
    CHECK(truncated[0]["listen"].get<std::string>().starts_with("udp://127.0.0.1:"));
}
