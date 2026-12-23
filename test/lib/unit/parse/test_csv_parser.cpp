#include <loglib_test/format_specs.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/parse_only.hpp>
#include <loglib_test/producers.hpp>
#include <loglib_test/sinks.hpp>
#include <loglib_test/sources.hpp>
#include <test_common/temp_dir.hpp>

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/line_source.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/internal/format_parsers.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>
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

using namespace loglib;
using namespace loglib_test;

TEST_CASE("CSV validation rejects a missing file", "[csv_parser]")
{
    CHECK_FALSE(loglib::internal::LooksLikeCsv(ReadProbeHead("non_existent_file.csv")));
}

TEST_CASE("CSV validation rejects an empty file", "[csv_parser]")
{
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "");
    CHECK_FALSE(loglib::internal::LooksLikeCsv(ReadProbeHead(filePath)));
}

TEST_CASE("CSV validation accepts a file with only a header", "[csv_parser]")
{
    // False-positive guard: requires a second non-blank line.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "a,b,c\n");
    CHECK_FALSE(loglib::internal::LooksLikeCsv(ReadProbeHead(filePath)));
}

TEST_CASE("CSV validation rejects a JSON first line", "[csv_parser]")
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
    CHECK_FALSE(loglib::internal::LooksLikeCsv(ReadProbeHead(filePath)));
}

TEST_CASE("CSV validation rejects a logfmt first line", "[csv_parser]")
{
    // No commas -> rejected, so logfmt wins the auto-detect race.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath =
        fileDir.Write("test_file.json", "level=info msg=hello\nlevel=warn msg=world\n");
    CHECK_FALSE(loglib::internal::LooksLikeCsv(ReadProbeHead(filePath)));
}

TEST_CASE("Validate well-formed CSV", "[csv_parser]")
{
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "level,message\ninfo,hello\n");
    CHECK(loglib::internal::LooksLikeCsv(ReadProbeHead(filePath)));
}

TEST_CASE("CSV validation rejects rows with differing cell counts", "[csv_parser]")
{
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "level,message,extra\ninfo,hello\n");
    CHECK_FALSE(loglib::internal::LooksLikeCsv(ReadProbeHead(filePath)));
}

TEST_CASE("Static parse builds LogTable columns from the CSV header", "[csv_parser]")
{
    // The header columns are added to the key index before the first batch, so they have to be announced or the rows
    // show no columns. The source is built from the path, because the helper that indexes lines up front would record
    // every offset twice.
    const std::string fileText = "level,message\ninfo,hello\nerror,boom\n";

    LogTable table;
    auto source = MemorySource(fileText);
    FileLineSource *sourceRaw = source.get();
    table.AddSource(std::move(source));

    TableSink sink(table);
    ParseFile(*sourceRaw, CsvSpec(), sink, ParserOptions{});

    CHECK(table.RowCount() == 2);
    CHECK(table.ColumnCount() == 2);
}

TEST_CASE("Parse minimal CSV", "[csv_parser]")
{
    const FormatSpec format = CsvSpec();

    auto result = ParseSource(format, MemorySource("level,message\ninfo,hello\nerror,boom\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "level")) == std::string_view{"info"});
    CHECK(
        AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "message")) == std::string_view{"hello"}
    );
    CHECK(AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "level")) == std::string_view{"error"});
    CHECK(AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "message")) == std::string_view{"boom"});
}

TEST_CASE("Bare CSV cells are typed", "[csv_parser]")
{
    // Mirrors logfmt: bool / int / uint / double classify; quoted cells stay strings.
    const FormatSpec format = CsvSpec();

    auto result = ParseSource(
        format,
        MemorySource(
            "i,u,d,b,f,n,q\n"
            "-12,10000000000000000000,3.14,true,false,,\"42\"\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);

    const auto &row = result.data.Lines()[0];
    CHECK(std::get<std::int64_t>(ValueByName(row, result.data.Keys(), "i")) == -12);
    CHECK(std::get<std::uint64_t>(ValueByName(row, result.data.Keys(), "u")) == 10000000000000000000ULL);
    CHECK(std::get<double>(ValueByName(row, result.data.Keys(), "d")) == Catch::Approx(3.14));
    CHECK(std::get<bool>(ValueByName(row, result.data.Keys(), "b")) == true);
    CHECK(std::get<bool>(ValueByName(row, result.data.Keys(), "f")) == false);
    // An empty cell is left out of the row, so it has no value.
    CHECK(std::holds_alternative<std::monostate>(ValueByName(row, result.data.Keys(), "n")));
    CHECK_FALSE(ToMap(row, result.data.Keys()).contains("n"));
    // A quoted number stays a string.
    CHECK(AsStringView(ValueByName(row, result.data.Keys(), "q")) == std::string_view{"42"});
}

TEST_CASE("A quoted CSV cell may hold commas and quotes", "[csv_parser]")
{
    // Two quotes stand for one, and a comma inside quotes is part of the cell. A cell cannot span lines.
    const FormatSpec format = CsvSpec();

    auto result = ParseSource(
        format,
        MemorySource(
            "label,text\n"
            "comma,\"a,b\"\n"
            "quote,\"a\"\"b\"\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "text")) == std::string_view{"a,b"});
    CHECK(AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "text")) == std::string_view{"a\"b"});
}

TEST_CASE("An unterminated quoted CSV cell is an error", "[csv_parser]")
{
    const FormatSpec format = CsvSpec();

    auto result = ParseSource(
        format,
        MemorySource(
            "a,b\n"
            "ok,ok\n"
            "broken,\"unterminated\n"
        )
    );
    REQUIRE(result.errors.size() == 1);
    // Error line numbers are 1-based and include the header row.
    CHECK(FormatParseError(result.errors[0]).contains("line 3"));
    CHECK(FormatParseError(result.errors[0]).contains("Unterminated quoted value"));
    CHECK(result.data.Lines().size() == 1);
}

TEST_CASE("A CSV row with extra cells is an error", "[csv_parser]")
{
    const FormatSpec format = CsvSpec();

    auto result = ParseSource(
        format,
        MemorySource(
            "a,b\n"
            "1,2\n"
            "1,2,3\n"
        )
    );
    REQUIRE(result.errors.size() == 1);
    CHECK(FormatParseError(result.errors[0]).contains("line 3"));
    CHECK(FormatParseError(result.errors[0]).contains("extra cell"));
    CHECK(result.data.Lines().size() == 1);
}

TEST_CASE("Empty and missing CSV cells have no value", "[csv_parser]")
{
    // An empty middle cell and a missing last cell both give no value.
    const FormatSpec format = CsvSpec();

    auto result = ParseSource(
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
    CHECK(std::get<std::uint64_t>(ValueByName(row0, result.data.Keys(), "a")) == 1u);
    CHECK(std::holds_alternative<std::monostate>(ValueByName(row0, result.data.Keys(), "b")));
    CHECK_FALSE(ToMap(row0, result.data.Keys()).contains("b"));
    CHECK(std::get<std::uint64_t>(ValueByName(row0, result.data.Keys(), "c")) == 3u);

    const auto &row1 = result.data.Lines()[1];
    CHECK(std::get<std::uint64_t>(ValueByName(row1, result.data.Keys(), "a")) == 4u);
    CHECK(std::get<std::uint64_t>(ValueByName(row1, result.data.Keys(), "b")) == 5u);
    CHECK(std::holds_alternative<std::monostate>(ValueByName(row1, result.data.Keys(), "c")));
    CHECK_FALSE(ToMap(row1, result.data.Keys()).contains("c"));
}

TEST_CASE("A byte order mark before the CSV header is stripped", "[csv_parser]")
{
    const FormatSpec format = CsvSpec();
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "\xEF\xBB\xBFlevel,message\ninfo,hello\n");
    REQUIRE(loglib::internal::LooksLikeCsv(ReadProbeHead(filePath)));

    auto result = ParsePath(format, filePath);
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "level")) == std::string_view{"info"});
}

TEST_CASE("CSV with CRLF line endings is read", "[csv_parser]")
{
    const FormatSpec format = CsvSpec();

    auto result = ParseSource(format, MemorySource("a,b\r\n1,2\r\n3,4\r\n"));
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(std::get<std::uint64_t>(ValueByName(result.data.Lines()[0], result.data.Keys(), "b")) == 2u);
    CHECK(std::get<std::uint64_t>(ValueByName(result.data.Lines()[1], result.data.Keys(), "b")) == 4u);
}

TEST_CASE("A last CSV line without a newline is read", "[csv_parser]")
{
    const FormatSpec format = CsvSpec();

    auto result = ParseSource(format, MemorySource("a,b\n1,2\n3,4"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(std::get<std::uint64_t>(ValueByName(result.data.Lines()[1], result.data.Keys(), "a")) == 3u);
    CHECK(std::get<std::uint64_t>(ValueByName(result.data.Lines()[1], result.data.Keys(), "b")) == 4u);
}

TEST_CASE("The raw line of a CSV row skips the header", "[csv_parser]")
{
    // The raw line of a row is its own line of the file, although the header is line 0 and gives no row.
    const FormatSpec format = CsvSpec();

    auto result = ParseSource(format, MemorySource("a,b,c\n10,20,30\n40,50,60\n"));
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const auto &line0 = result.data.Lines()[0];
    REQUIRE(line0.Source() != nullptr);
    CHECK(line0.Source()->RawLine(line0.LineId()) == std::string{"10,20,30"});

    const auto &line1 = result.data.Lines()[1];
    REQUIRE(line1.Source() != nullptr);
    CHECK(line1.Source()->RawLine(line1.LineId()) == std::string{"40,50,60"});
}

TEST_CASE("A CSV file on disk is parsed", "[csv_parser]")
{
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("test_file.json", "level,message\ninfo,hello\n");
    auto result = ParsePath(CsvSpec(), filePath);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(
        AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "message")) == std::string_view{"hello"}
    );
}

/** The CSV writer of the test support has to write what the CSV format reads back. */
TEST_CASE("What the test CSV writer writes reads back for every value family", "[csv_parser]")
{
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

    const FormatSpec format = CsvSpec();
    REQUIRE(loglib::internal::LooksLikeCsv(ReadProbeHead(filePath)));
    const ParseResult result = ParsePath(format, filePath);
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);

    const auto &row = result.data.Lines()[0];
    CHECK(AsStringView(ValueByName(row, result.data.Keys(), "bare")) == std::string_view{"info"});
    CHECK(AsStringView(ValueByName(row, result.data.Keys(), "spaced")) == std::string_view{"hello world"});
    CHECK(AsStringView(ValueByName(row, result.data.Keys(), "with_comma")) == std::string_view{"a,b"});
    CHECK(AsStringView(ValueByName(row, result.data.Keys(), "with_quote")) == std::string_view{"a\"b"});
    CHECK(std::get<std::int64_t>(ValueByName(row, result.data.Keys(), "ineg")) == -42);
    CHECK(std::get<std::uint64_t>(ValueByName(row, result.data.Keys(), "upos")) == 10000000000000000000ULL);
    CHECK(std::get<double>(ValueByName(row, result.data.Keys(), "dbl")) == Catch::Approx(3.14));
    CHECK(std::get<bool>(ValueByName(row, result.data.Keys(), "btrue")) == true);
    CHECK(std::get<bool>(ValueByName(row, result.data.Keys(), "bfalse")) == false);
    // null -> empty cell -> omitted from the row.
    CHECK(std::holds_alternative<std::monostate>(ValueByName(row, result.data.Keys(), "nullv")));
    CHECK_FALSE(ToMap(row, result.data.Keys()).contains("nullv"));
}

TEST_CASE("Generated records written as CSV read back", "[csv_parser]")
{
    // The records of the benchmarks have to read back, so a change to the generator fails here and does not skew them
    // without notice.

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

    const FormatSpec format = CsvSpec();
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
        const auto values = ToMap(result.data.Lines()[i], result.data.Keys());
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

TEST_CASE("Leading blank lines do not turn the CSV header into a row", "[csv_parser]")
{
    // Leading blank lines or a tiny batch size put the header in a later batch. It is found by its offset, not by the
    // number of its batch.

    std::string content;
    for (int i = 0; i < 40; ++i)
    {
        content.push_back('\n');
    }
    content += "level,message\ninfo,hello\nerror,boom\n";

    const std::string fileText = content;

    LogTable table;
    auto source = MemorySource(fileText);
    FileLineSource *sourceRaw = source.get();
    table.AddSource(std::move(source));

    TableSink sink(table);

    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 16; // forces the header into a later batch
    ParseFile(*sourceRaw, CsvSpec(), sink, options);

    CHECK(table.RowCount() == 2);
    CHECK(table.ColumnCount() == 2);
}

TEST_CASE("Malformed CSV header surfaces a single error and zero data rows", "[csv_parser]")
{
    // A malformed header gives one error for the file, not one for every row.

    const test_common::TempDir fileDir("file");
    // The quote is never closed. The CSV check rejects such a file, so the parser is driven directly.
    const std::filesystem::path filePath =
        fileDir.Write("malformed_header.csv", "\"name,value\ninfo,hello\nerror,boom\n");

    const FormatSpec format = CsvSpec();
    CHECK_FALSE(loglib::internal::LooksLikeCsv(ReadProbeHead(filePath)));

    const ParseResult result = ParsePath(format, filePath);
    CHECK(result.data.Lines().empty());
    REQUIRE(result.errors.size() == 1);
    CHECK(FormatParseError(result.errors[0]).contains("Invalid CSV header"));
    CHECK(FormatParseError(result.errors[0]).contains("line 1"));
}

namespace
{

} // namespace

TEST_CASE("A stream with a malformed CSV header gives one error, no rows and no keys", "[csv_parser]")
{
    // The unterminated quote makes the first line an invalid header, so the rows after it are not read against the next
    // line.
    InMemoryBytesProducer producer("\"name,value\n1,2\n3,4\n");
    StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingSink sink;
    ParseStream(producer, source, CsvSpec(), sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);
    const std::vector<ParseError> errors = sink.Errors();
    CHECK(sink.RowCount() == 0);
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].message == "Invalid CSV header.");
    CHECK(errors[0].firstLine == 1);
    CHECK(sink.keys.Size() == 0);
}

TEST_CASE("A byte order mark followed by a carriage return is a blank CSV line", "[csv_parser]")
{
    const ParseResult result = ParseSource(CsvSpec(), MemorySource("\xEF\xBB\xBF\r\nlevel,message\r\ninfo,hello\r\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(
        AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "message")) == std::string_view{"hello"}
    );
}

TEST_CASE("Malformed CSV header after blank lines reports the right line number", "[csv_parser]")
{
    // Two blank lines and then a bad header on line 3.

    const FormatSpec format = CsvSpec();
    const ParseResult result = ParseSource(format, MemorySource("\n\n\"name,value\ninfo,hello\n"));
    CHECK(result.data.Lines().empty());
    REQUIRE(result.errors.size() == 1);
    CHECK(FormatParseError(result.errors[0]).contains("Invalid CSV header"));
    CHECK(FormatParseError(result.errors[0]).contains("line 3"));
}

TEST_CASE("Duplicate CSV column names are silently renamed", "[csv_parser]")
{
    // Two columns with one name would give a row two values under one key, so the second is renamed.

    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("duplicate_headers.csv", "id,name,id\n1,foo,2\n3,bar,4\n");

    const FormatSpec format = CsvSpec();
    REQUIRE(loglib::internal::LooksLikeCsv(ReadProbeHead(filePath)));

    const ParseResult result = ParsePath(format, filePath);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const auto &row0 = result.data.Lines()[0];
    CHECK(std::get<std::uint64_t>(ValueByName(row0, result.data.Keys(), "id")) == 1u);
    CHECK(AsStringView(ValueByName(row0, result.data.Keys(), "name")) == std::string_view{"foo"});
    CHECK(std::get<std::uint64_t>(ValueByName(row0, result.data.Keys(), "id_2")) == 2u);

    const auto &row1 = result.data.Lines()[1];
    CHECK(std::get<std::uint64_t>(ValueByName(row1, result.data.Keys(), "id")) == 3u);
    CHECK(AsStringView(ValueByName(row1, result.data.Keys(), "name")) == std::string_view{"bar"});
    CHECK(std::get<std::uint64_t>(ValueByName(row1, result.data.Keys(), "id_2")) == 4u);
}

TEST_CASE("Duplicate CSV column names skip already-taken suffixes", "[csv_parser]")
{
    // The name id_2 is taken, so the third column becomes id_3.

    const FormatSpec format = CsvSpec();
    const ParseResult result = ParseSource(format, MemorySource("id,id_2,id\n1,2,3\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);

    const auto &row = result.data.Lines()[0];
    CHECK(std::get<std::uint64_t>(ValueByName(row, result.data.Keys(), "id")) == 1u);
    CHECK(std::get<std::uint64_t>(ValueByName(row, result.data.Keys(), "id_2")) == 2u);
    CHECK(std::get<std::uint64_t>(ValueByName(row, result.data.Keys(), "id_3")) == 3u);
}

TEST_CASE("CSV detection looks past empty lines before and after the header", "[csv_parser]")
{
    CHECK(loglib::internal::LooksLikeCsv("\n\nlevel,message\n\n\ninfo,hello\n"));
    CHECK_FALSE(loglib::internal::LooksLikeCsv("\n\nlevel,message\n\n\n"));
    CHECK_FALSE(loglib::internal::LooksLikeCsv("\n\n"));
}
