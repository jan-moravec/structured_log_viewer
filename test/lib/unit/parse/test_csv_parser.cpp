#include <loglib_test/common.hpp>
#include <loglib_test/parse_only.hpp>
#include <loglib_test/table_fixture.hpp>

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/line_source.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/internal/format_parsers.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>
#include <test_common/log_line_debug.hpp>
#include <test_common/log_record.hpp>

#include <catch2/catch_all.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace loglib_test;

TEST_CASE("CSV format: validate non-existent file", "[csv_parser]")
{
    CHECK_FALSE(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead("non_existent_file.csv")));
}

TEST_CASE("CSV format: validate empty file", "[csv_parser]")
{
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "");
    CHECK_FALSE(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead(filePath)));
}

TEST_CASE("CSV format: validate header-only file", "[csv_parser]")
{
    // False-positive guard: requires a second non-blank line.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "a,b,c\n");
    CHECK_FALSE(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead(filePath)));
}

TEST_CASE("CSV format: validate JSON-shaped first line", "[csv_parser]")
{
    // No commas -> rejected, so JSON wins the auto-detect race.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "test_file.json",
        R"({"key": "value"})"
        "\n"
        R"({"key": "value2"})"
        "\n"
    );
    CHECK_FALSE(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead(filePath)));
}

TEST_CASE("CSV format: validate logfmt-shaped first line", "[csv_parser]")
{
    // No commas -> rejected, so logfmt wins the auto-detect race.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath =
        fileDir.Write("test_file.json", "level=info msg=hello\nlevel=warn msg=world\n");
    CHECK_FALSE(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead(filePath)));
}

TEST_CASE("Validate well-formed CSV", "[csv_parser]")
{
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "level,message\ninfo,hello\n");
    CHECK(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead(filePath)));
}

TEST_CASE("CSV format: validate file with mismatched cell count", "[csv_parser]")
{
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "level,message,extra\ninfo,hello\n");
    CHECK_FALSE(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead(filePath)));
}

namespace
{
// Forwards batches into a `LogTable`, mirroring the GUI sink path.
// Exercises column creation via `RowBatch::newKeys` (which the
// value-only `BufferingSink` from `ParseFile` does not).
struct TableSink : loglib::ParseSink
{
    loglib::LogTable *table = nullptr;
    loglib::KeyIndex &Keys() override
    {
        return table->Keys();
    }
    void OnBatch(loglib::RowBatch batch) override
    {
        AppendFixtureBatch(*table, std::move(batch));
    }
    void OnFinished(bool /*cancelled*/) override
    {
    }
};
} // namespace

TEST_CASE("Static parse builds LogTable columns from the CSV header", "[csv_parser]")
{
    // Regression guard: header columns are interned before the
    // coalescer snapshots its baseline, so without the explicit
    // hand-off no `newKeys` reach the table and rows show no columns.
    //
    // Note: build the `FileLineSource` directly from the path.
    // IndexedMemorySource records the line offsets up front; the static pipeline also writes its own,
    // which trips `FileLineSource::AppendLineOffsets`'s strict-monotonic
    // debug assert.
    std::string fileText = "level,message\ninfo,hello\nerror,boom\n";

    loglib::LogTable table;
    auto source = MemorySource(fileText);
    loglib::FileLineSource *sourceRaw = source.get();
    table.AddSource(std::move(source));

    TableSink sink;
    sink.table = &table;
    ParseFile(*sourceRaw, CsvSpec(), sink, loglib::ParserOptions{});

    CHECK(table.RowCount() == 2);
    CHECK(table.ColumnCount() == 2);
}

TEST_CASE("Parse minimal CSV", "[csv_parser]")
{
    const loglib::FormatSpec format = CsvSpec();

    auto result = loglib_test::ParseSource(format, MemorySource("level,message\ninfo,hello\nerror,boom\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "level")) ==
        std::string_view{"info"}
    );
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "message")) ==
        std::string_view{"hello"}
    );
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "level")) ==
        std::string_view{"error"}
    );
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "message")) ==
        std::string_view{"boom"}
    );
}

TEST_CASE("CSV format: parse typed bare cells", "[csv_parser]")
{
    // Mirrors logfmt: bool / int / uint / double classify; quoted cells stay strings.
    const loglib::FormatSpec format = CsvSpec();

    auto result = loglib_test::ParseSource(
        format,
        MemorySource(
            "i,u,d,b,f,n,q\n"
            "-12,10000000000000000000,3.14,true,false,,\"42\"\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);

    const auto &row = result.data.Lines()[0];
    CHECK(std::get<std::int64_t>(test_common::ValueByName(row, result.data.Keys(), "i")) == -12);
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row, result.data.Keys(), "u")) == 10000000000000000000ULL);
    CHECK(std::get<double>(test_common::ValueByName(row, result.data.Keys(), "d")) == Catch::Approx(3.14));
    CHECK(std::get<bool>(test_common::ValueByName(row, result.data.Keys(), "b")) == true);
    CHECK(std::get<bool>(test_common::ValueByName(row, result.data.Keys(), "f")) == false);
    // Empty cell `n` -> omitted from the row; lookup yields monostate.
    CHECK(std::holds_alternative<std::monostate>(test_common::ValueByName(row, result.data.Keys(), "n")));
    CHECK_FALSE(test_common::ToMap(row, result.data.Keys()).contains("n"));
    // Quoted `"42"` stays a string.
    CHECK(loglib::AsStringView(test_common::ValueByName(row, result.data.Keys(), "q")) == std::string_view{"42"});
}

TEST_CASE("CSV format: quoted cell with embedded comma / quote / newline", "[csv_parser]")
{
    // `""` decodes to a literal `"`; embedded `,` passes through.
    // Embedded newlines (multi-line cells) are unsupported in v1.
    const loglib::FormatSpec format = CsvSpec();

    auto result = loglib_test::ParseSource(
        format,
        MemorySource(
            "label,text\n"
            "comma,\"a,b\"\n"
            "quote,\"a\"\"b\"\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "text")) ==
        std::string_view{"a,b"}
    );
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "text")) ==
        std::string_view{"a\"b"}
    );
}

TEST_CASE("CSV format: unterminated quoted cell surfaces as error", "[csv_parser]")
{
    const loglib::FormatSpec format = CsvSpec();

    auto result = loglib_test::ParseSource(
        format,
        MemorySource(
            "a,b\n"
            "ok,ok\n"
            "broken,\"unterminated\n"
        )
    );
    REQUIRE(result.errors.size() == 1);
    // Error line numbers are 1-based and include the header row.
    CHECK(loglib::FormatParseError(result.errors[0]).contains("line 3"));
    CHECK(loglib::FormatParseError(result.errors[0]).contains("Unterminated quoted value"));
    CHECK(result.data.Lines().size() == 1);
}

TEST_CASE("CSV format: ragged row with extra cells surfaces as error", "[csv_parser]")
{
    const loglib::FormatSpec format = CsvSpec();

    auto result = loglib_test::ParseSource(
        format,
        MemorySource(
            "a,b\n"
            "1,2\n"
            "1,2,3\n"
        )
    );
    REQUIRE(result.errors.size() == 1);
    CHECK(loglib::FormatParseError(result.errors[0]).contains("line 3"));
    CHECK(loglib::FormatParseError(result.errors[0]).contains("extra cell"));
    CHECK(result.data.Lines().size() == 1);
}

TEST_CASE("CSV format: empty cells are omitted, missing trailing cells materialise as monostate", "[csv_parser]")
{
    // `a,,c` omits the middle key; `a,b` omits the missing trailing
    // key; both lookups yield monostate.
    const loglib::FormatSpec format = CsvSpec();

    auto result = loglib_test::ParseSource(
        format,
        MemorySource(
            "a,b,c\n"
            "1,,3\n"
            "4,5\n"
        )
    );
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const auto &row0 = result.data.Lines()[0];
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row0, result.data.Keys(), "a")) == 1u);
    CHECK(std::holds_alternative<std::monostate>(test_common::ValueByName(row0, result.data.Keys(), "b")));
    CHECK_FALSE(test_common::ToMap(row0, result.data.Keys()).contains("b"));
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row0, result.data.Keys(), "c")) == 3u);

    const auto &row1 = result.data.Lines()[1];
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row1, result.data.Keys(), "a")) == 4u);
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row1, result.data.Keys(), "b")) == 5u);
    CHECK(std::holds_alternative<std::monostate>(test_common::ValueByName(row1, result.data.Keys(), "c")));
    CHECK_FALSE(test_common::ToMap(row1, result.data.Keys()).contains("c"));
}

TEST_CASE("CSV format: UTF-8 BOM on the header is stripped", "[csv_parser]")
{
    const loglib::FormatSpec format = CsvSpec();
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "\xEF\xBB\xBFlevel,message\ninfo,hello\n");
    REQUIRE(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead(filePath)));

    auto result = loglib_test::ParseFile(format, filePath);
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "level")) ==
        std::string_view{"info"}
    );
}

TEST_CASE("CSV format: CRLF line endings work", "[csv_parser]")
{
    const loglib::FormatSpec format = CsvSpec();

    auto result = loglib_test::ParseSource(format, MemorySource("a,b\r\n1,2\r\n3,4\r\n"));
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "b")) == 2u);
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "b")) == 4u);
}

TEST_CASE("CSV format: last data line lacks trailing newline", "[csv_parser]")
{
    const loglib::FormatSpec format = CsvSpec();

    auto result = loglib_test::ParseSource(format, MemorySource("a,b\n1,2\n3,4"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "a")) == 3u);
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "b")) == 4u);
}

TEST_CASE("CSV format: LineSource::RawLine alignment skips the header", "[csv_parser]")
{
    // `(Source, LineId)` must resolve to the data row's on-disk
    // bytes even though the header was swallowed; header is line 0.
    const loglib::FormatSpec format = CsvSpec();

    auto result = loglib_test::ParseSource(format, MemorySource("a,b,c\n10,20,30\n40,50,60\n"));
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const auto &line0 = result.data.Lines()[0];
    REQUIRE(line0.Source() != nullptr);
    CHECK(line0.Source()->RawLine(line0.LineId()) == std::string{"10,20,30"});

    const auto &line1 = result.data.Lines()[1];
    REQUIRE(line1.Source() != nullptr);
    CHECK(line1.Source()->RawLine(line1.LineId()) == std::string{"40,50,60"});
}

TEST_CASE("CSV format: parse file via FactoryParser auto-detect", "[csv_parser]")
{
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "level,message\ninfo,hello\n");
    auto result = loglib_test::ParseFile(filePath);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "message")) ==
        std::string_view{"hello"}
    );
}

// Pins the CSV writer in `test_common` to what the CSV format reads back.
TEST_CASE(
    "test_common::Csv() writes round-trip through the CSV format (all value families)", "[csv_parser][round_trip]"
)
{
    using namespace loglib;

    test_common::LogRecord record;
    record["bare"] = std::string("info");
    record["spaced"] = std::string("hello world");
    record["with_comma"] = std::string("a,b");
    record["with_quote"] = std::string("a\"b");
    record["ineg"] = static_cast<std::int64_t>(-42);
    record["upos"] = static_cast<std::uint64_t>(10000000000000000000ULL);
    record["dbl"] = 3.14;
    record["btrue"] = true;
    record["bfalse"] = false;
    record["nullv"] = nullptr;

    const auto schema = test_common::DeriveSchemaFromRecord(record);
    REQUIRE_FALSE(schema.empty());
    const test_common::LogFormat writer = test_common::Csv(schema);

    const std::string headerLine = writer.writeHeader(schema);
    const std::string dataLine = writer.writeLine(record);

    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", headerLine + "\n" + dataLine + "\n");

    const loglib::FormatSpec format = CsvSpec();
    REQUIRE(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead(filePath)));
    const ParseResult result = ParseFile(format, filePath);
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);

    const auto &row = result.data.Lines()[0];
    CHECK(AsStringView(test_common::ValueByName(row, result.data.Keys(), "bare")) == std::string_view{"info"});
    CHECK(AsStringView(test_common::ValueByName(row, result.data.Keys(), "spaced")) == std::string_view{"hello world"});
    CHECK(AsStringView(test_common::ValueByName(row, result.data.Keys(), "with_comma")) == std::string_view{"a,b"});
    CHECK(AsStringView(test_common::ValueByName(row, result.data.Keys(), "with_quote")) == std::string_view{"a\"b"});
    CHECK(std::get<std::int64_t>(test_common::ValueByName(row, result.data.Keys(), "ineg")) == -42);
    CHECK(
        std::get<std::uint64_t>(test_common::ValueByName(row, result.data.Keys(), "upos")) == 10000000000000000000ULL
    );
    CHECK(std::get<double>(test_common::ValueByName(row, result.data.Keys(), "dbl")) == Catch::Approx(3.14));
    CHECK(std::get<bool>(test_common::ValueByName(row, result.data.Keys(), "btrue")) == true);
    CHECK(std::get<bool>(test_common::ValueByName(row, result.data.Keys(), "bfalse")) == false);
    // null -> empty cell -> omitted from the row.
    CHECK(std::holds_alternative<std::monostate>(test_common::ValueByName(row, result.data.Keys(), "nullv")));
    CHECK_FALSE(test_common::ToMap(row, result.data.Keys()).contains("nullv"));
}

TEST_CASE("test_common::Csv() round-trips the generator's record shape end-to-end", "[csv_parser][round_trip]")
{
    // CSV mirror of the logfmt end-to-end round-trip; pins any future
    // `GenerateRandomLogRecord` tweak so it fails here rather than as
    // silent skew in `[csv_parser][large]`.
    using namespace loglib;

    constexpr std::size_t LINE_COUNT = 32;
    constexpr std::uint32_t SEED = 0xBA0BABu;

    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed)
    std::mt19937 rng(SEED);
    std::vector<test_common::LogRecord> records;
    records.reserve(LINE_COUNT);
    for (std::size_t i = 0; i < LINE_COUNT; ++i)
    {
        records.emplace_back(test_common::GenerateRandomLogRecord(rng, i));
    }
    REQUIRE(records.front().is_object());
    const auto schema = test_common::DeriveSchemaFromRecord(records.front());

    const std::string fixtureText = SerializeRecords(records, test_common::Csv(schema), schema);

    const loglib::FormatSpec format = CsvSpec();
    // The record keeps its timestamp as text, so the column is configured as text.
    ParserOptions options;
    options.columns.push_back(Column{.header = "timestamp", .keys = {"timestamp"}, .type = ColumnType::String});
    const ParseResult result = ParseSource(format, MemorySource(fixtureText), options);
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == LINE_COUNT);

    const auto &fixtureRecords = records;
    REQUIRE(fixtureRecords.size() == LINE_COUNT);
    for (std::size_t i = 0; i < LINE_COUNT; ++i)
    {
        INFO("row " << i);
        const auto values = test_common::ToMap(result.data.Lines()[i], result.data.Keys());
        const auto &record = fixtureRecords[i];
        REQUIRE(record.is_object());

        CHECK(AsStringView(values.at("timestamp")) == std::string_view{record["timestamp"].get_string()});
        CHECK(AsStringView(values.at("level")) == std::string_view{record["level"].get_string()});
        CHECK(AsStringView(values.at("message")) == std::string_view{record["message"].get_string()});
        CHECK(AsStringView(values.at("component")) == std::string_view{record["component"].get_string()});

        const auto expectedThreadId = static_cast<std::uint64_t>(i % 16);
        CHECK(std::get<std::uint64_t>(values.at("thread_id")) == expectedThreadId);
    }
}

TEST_CASE("CSV format: static parse skips the header even when leading blanks push it past batch 0", "[csv_parser]")
{
    // Regression guard: the old `batchIndex == 0` heuristic could
    // misidentify the header when leading blanks or a tiny
    // `batchSizeBytes` pushed it into a later batch. Fixed by
    // recording the header's byte offset and skipping that exact
    // offset in the decoder.
    //
    // See the static-columns test for why we bypass IndexedMemorySource.
    using namespace loglib;

    std::string content;
    for (int i = 0; i < 40; ++i)
    {
        content.push_back('\n');
    }
    content += "level,message\ninfo,hello\nerror,boom\n";

    std::string fileText = content;

    loglib::LogTable table;
    auto source = MemorySource(fileText);
    FileLineSource *sourceRaw = source.get();
    table.AddSource(std::move(source));

    TableSink sink;
    sink.table = &table;

    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 16; // forces the header into a later batch
    ParseFile(*sourceRaw, CsvSpec(), sink, options);

    CHECK(table.RowCount() == 2);
    CHECK(table.ColumnCount() == 2);
}

TEST_CASE("Malformed CSV header surfaces a single error and zero data rows", "[csv_parser]")
{
    // Regression guard: a malformed header used to be swallowed and
    // produce one "extra cell" error per data row. Now it short-circuits
    // with a single `Invalid CSV header.`.
    using namespace loglib;

    const test_common::TempDir fileDir("file");
    // Unterminated quote (`"name` never closes); the CSV check rejects it,
    // so we drive the parser directly.
    const std::filesystem::path filePath =
        fileDir.Write("malformed_header.csv", "\"name,value\ninfo,hello\nerror,boom\n");

    const loglib::FormatSpec format = CsvSpec();
    CHECK_FALSE(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead(filePath)));

    const ParseResult result = ParseFile(format, filePath);
    CHECK(result.data.Lines().empty());
    REQUIRE(result.errors.size() == 1);
    CHECK(loglib::FormatParseError(result.errors[0]).contains("Invalid CSV header"));
    CHECK(loglib::FormatParseError(result.errors[0]).contains("line 1"));
}

namespace
{

struct StreamCollector final : loglib::ParseSink
{
    loglib::KeyIndex keys;
    std::vector<loglib::RowBatch> batches;
    bool finished = false;

    loglib::KeyIndex &Keys() override
    {
        return keys;
    }
    void OnBatch(loglib::RowBatch batch) override
    {
        batches.push_back(std::move(batch));
    }
    void OnFinished(bool /*cancelled*/) override
    {
        finished = true;
    }
};

} // namespace

TEST_CASE("A stream with a malformed CSV header gives one error, no rows and no keys", "[csv_parser]")
{
    using namespace loglib;

    // The unterminated quote makes the first line an invalid header, so the rows after it are not read against the
    // next line.
    InMemoryBytesProducer producer("\"name,value\n1,2\n3,4\n");
    StreamLineSource source(std::filesystem::path("memory.log"));
    StreamCollector sink;
    ParseStream(producer, source, CsvSpec(), sink, ParserOptions{});

    REQUIRE(sink.finished);
    std::size_t rows = 0;
    std::vector<ParseError> errors;
    for (const RowBatch &batch : sink.batches)
    {
        rows += batch.lines.size();
        errors.insert(errors.end(), batch.errors.begin(), batch.errors.end());
    }
    CHECK(rows == 0);
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].message == "Invalid CSV header.");
    CHECK(errors[0].firstLine == 1);
    CHECK(sink.keys.Size() == 0);
}

TEST_CASE("A byte order mark followed by a carriage return is a blank CSV line", "[csv_parser]")
{
    using namespace loglib;

    const ParseResult result = ParseSource(CsvSpec(), MemorySource("\xEF\xBB\xBF\r\nlevel,message\r\ninfo,hello\r\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "message")) ==
        std::string_view{"hello"}
    );
}

TEST_CASE("Malformed CSV header after blank lines reports the right line number", "[csv_parser]")
{
    // Two leading blank lines + a malformed header on line 3 should
    // surface as `Error on line 3: ...`.
    using namespace loglib;

    const loglib::FormatSpec format = CsvSpec();
    const ParseResult result = ParseSource(format, MemorySource("\n\n\"name,value\ninfo,hello\n"));
    CHECK(result.data.Lines().empty());
    REQUIRE(result.errors.size() == 1);
    CHECK(loglib::FormatParseError(result.errors[0]).contains("Invalid CSV header"));
    CHECK(loglib::FormatParseError(result.errors[0]).contains("line 3"));
}

TEST_CASE("Duplicate CSV column names are silently renamed", "[csv_parser]")
{
    // Without dedupe, `id,name,id` would emit two `LogLine` slots with
    // the same KeyId. Renaming the second to `id_2` keeps both
    // addressable.
    using namespace loglib;

    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("duplicate_headers.csv", "id,name,id\n1,foo,2\n3,bar,4\n");

    const loglib::FormatSpec format = CsvSpec();
    REQUIRE(loglib::internal::LooksLikeCsv(loglib::ReadProbeHead(filePath)));

    const ParseResult result = ParseFile(format, filePath);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const auto &row0 = result.data.Lines()[0];
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row0, result.data.Keys(), "id")) == 1u);
    CHECK(AsStringView(test_common::ValueByName(row0, result.data.Keys(), "name")) == std::string_view{"foo"});
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row0, result.data.Keys(), "id_2")) == 2u);

    const auto &row1 = result.data.Lines()[1];
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row1, result.data.Keys(), "id")) == 3u);
    CHECK(AsStringView(test_common::ValueByName(row1, result.data.Keys(), "name")) == std::string_view{"bar"});
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row1, result.data.Keys(), "id_2")) == 4u);
}

TEST_CASE("Duplicate CSV column names skip already-taken suffixes", "[csv_parser]")
{
    // `id, id_2, id`: the third column can't reuse `id_2`, so dedupe
    // must skip to `id_3`. Pins the suffix-probe loop.
    using namespace loglib;

    const loglib::FormatSpec format = CsvSpec();
    const ParseResult result = ParseSource(format, MemorySource("id,id_2,id\n1,2,3\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);

    const auto &row = result.data.Lines()[0];
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row, result.data.Keys(), "id")) == 1u);
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row, result.data.Keys(), "id_2")) == 2u);
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row, result.data.Keys(), "id_3")) == 3u);
}
