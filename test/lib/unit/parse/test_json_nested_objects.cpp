#include <loglib_test/format_specs.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/log_value_helpers.hpp>
#include <loglib_test/parse_only.hpp>
#include <loglib_test/producers.hpp>
#include <loglib_test/sinks.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/table/log_table.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/// The value of key on a row, or an empty string view's worth of text for a test failure message.
std::string TextOf(const loglib_test::ParseResult &result, size_t row, std::string_view key)
{
    const loglib::KeyId id = result.data.Keys().Find(key);
    if (id == loglib::INVALID_KEY_ID)
    {
        return "<no such key>";
    }
    const loglib::LogValue value = result.data.Lines()[row].Value(id);
    return std::string(loglib::AsStringView(value).value_or("<not a string>"));
}

loglib::LogValue CellOf(const loglib_test::ParseResult &result, size_t row, std::string_view key)
{
    const loglib::KeyId id = result.data.Keys().Find(key);
    REQUIRE(id != loglib::INVALID_KEY_ID);
    return result.data.Lines()[row].Value(id);
}

std::vector<std::string> KeysOf(const loglib_test::ParseResult &result)
{
    return SortedKeys(result.data);
}

using Keys = std::vector<std::string>;

} // namespace

TEST_CASE("A nested JSON object gives one typed field for each leaf", "[json_nested_objects][nested]")
{
    const loglib_test::ParseResult result = ParseText(
        JsonSpec(),
        R"({"source":{"file":"a.go","line":42,"function":"f"}})"
        "\n"
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(KeysOf(result) == Keys{"source.file", "source.function", "source.line"});
    CHECK(TextOf(result, 0, "source.file") == "a.go");
    CHECK(TextOf(result, 0, "source.function") == "f");
    CHECK(std::get<int64_t>(CellOf(result, 0, "source.line")) == 42);
}

TEST_CASE("A flattened JSON key has at most four segments", "[json_nested_objects][nested]")
{
    SECTION("an object at the limit is stored as text")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"a":{"b":{"c":{"d":{"e":1}}}}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a.b.c.d"});
        CHECK(TextOf(result, 0, "a.b.c.d") == R"({"e":1})");
    }
    SECTION("a scalar at the limit keeps its type")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"a":{"b":{"c":{"d":1}}}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a.b.c.d"});
        CHECK(std::get<int64_t>(CellOf(result, 0, "a.b.c.d")) == 1);
    }
}

TEST_CASE("An ECS log object is flattened and its level is a Level column", "[json_nested_objects][nested]")
{
    std::string text;
    for (int i = 0; i < 20; ++i)
    {
        text += R"({"log":{"level":")";
        text += (i % 2 == 0) ? "warn" : "info";
        text += R"(","origin":{"file":{"name":"x.java","line":7},"function":"run"}}})";
        text += '\n';
    }
    loglib_test::ParseResult result = ParseText(JsonSpec(), std::move(text));
    REQUIRE(result.errors.empty());
    CHECK(KeysOf(result) == Keys{"log.level", "log.origin.file.line", "log.origin.file.name", "log.origin.function"});
    CHECK(TextOf(result, 0, "log.origin.file.name") == "x.java");
    CHECK(std::get<int64_t>(CellOf(result, 0, "log.origin.file.line")) == 7);
    CHECK(TextOf(result, 0, "log.origin.function") == "run");

    const loglib::LogTable table = loglib_test::TableFromData(std::move(result.data), loglib::ColumnLayout{});
    const auto &columns = table.Layout().Columns();
    const auto level =
        std::ranges::find_if(columns, [](const loglib::Column &column) { return column.keys == Keys{"log.level"}; });
    REQUIRE(level != columns.end());
    CHECK(level->type == loglib::ColumnType::Level);
}

TEST_CASE("JSON arrays and empty objects are not flattened", "[json_nested_objects][nested]")
{
    SECTION("an array stays text, with the objects inside it")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"tags":[{"a":1}],"o":{"list":[1,{"b":2}]}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"o.list", "tags"});
        CHECK(TextOf(result, 0, "tags") == R"([{"a":1}])");
        CHECK(TextOf(result, 0, "o.list") == R"([1,{"b":2}])");
    }
    SECTION("an empty object gives no key")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"a":{},"b":1,"c":{"d":{ }}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"b"});
    }
    SECTION("a line with only an empty object is a row with no fields")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"a":{}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(result.data.Lines().size() == 1);
        CHECK(KeysOf(result).empty());
    }
}

TEST_CASE("A nested JSON path and a dotted key are the same key", "[json_nested_objects][nested]")
{
    SECTION("the later value of a leaf wins")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"a.b":1,"a":{"b":2}})"
            "\n"
            R"({"a":{"b":2},"a.b":1})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a.b"});
        CHECK(std::get<int64_t>(CellOf(result, 0, "a.b")) == 2);
        CHECK(std::get<int64_t>(CellOf(result, 1, "a.b")) == 1);
    }
    SECTION("a repeated parent merges per leaf")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"a":{"b":1},"a":{"c":2}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a.b", "a.c"});
        CHECK(std::get<int64_t>(CellOf(result, 0, "a.b")) == 1);
        CHECK(std::get<int64_t>(CellOf(result, 0, "a.c")) == 2);
    }
    SECTION("an escaped nested key is decoded")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"a":{"key":1},"parent":{"x":2}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a.key", "parent.x"});
    }
}

TEST_CASE("A JSON parent that is not always an object keeps its own column", "[json_nested_objects][nested]")
{
    SECTION("null on one line")
    {
        loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"error":null})"
            "\n"
            R"({"error":{"code":5}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(std::get<int64_t>(CellOf(result, 1, "error.code")) == 5);

        const loglib::LogTable table = loglib_test::TableFromData(std::move(result.data), loglib::ColumnLayout{});
        Keys keys;
        for (const loglib::Column &column : table.Layout().Columns())
        {
            keys.insert(keys.end(), column.keys.begin(), column.keys.end());
        }
        std::ranges::sort(keys);
        CHECK(keys == Keys{"error", "error.code"});
    }
    SECTION("a number on one line")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"a":1})"
            "\n"
            R"({"a":{"b":2}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a", "a.b"});
    }
}

TEST_CASE("A JSON value that cannot be read is stored as its raw text", "[json_nested_objects][nested][malformed]")
{
    const std::string value = GENERATE(
        as<std::string>{},
        "NaN",
        "Infinity",
        "-Infinity",
        "1e400",
        "True",
        "01234",
        "truex",
        "nul",
        "12x",
        "1.5.2",
        R"("bad\q")"
    );
    const bool nested = GENERATE(false, true);
    INFO("value = " << value << ", nested = " << nested);

    const std::string key = nested ? "x.m" : "m";
    const std::string line =
        nested ? R"({"x":{"m": )" + value + R"( },"after":7})" : R"({"m": )" + value + R"( ,"after":7})";

    // The second file has a valid value first, so the key has a cached number type when the bad value arrives.
    const bool warmed = GENERATE(false, true);
    INFO("warmed = " << warmed);
    std::string text;
    if (warmed)
    {
        const std::string good = GENERATE(as<std::string>{}, "5", "1.5", "18446744073709551615", "\"s\"", "true");
        text = (nested ? R"({"x":{"m":)" + good + "}}" : R"({"m":)" + good + "}") + "\n";
    }
    text += line + "\n";

    loglib::ParserOptions options;
    options.threads = 1;
    const loglib_test::ParseResult result = ParseText(JsonSpec(), std::move(text), options);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == (warmed ? 2 : 1));
    const size_t row = warmed ? 1 : 0;
    CHECK(TextOf(result, row, key) == value);
    CHECK(std::get<int64_t>(CellOf(result, row, "after")) == 7);
}

TEST_CASE("A JSON line with a broken structure is still an error", "[json_nested_objects][nested][malformed]")
{
    const std::string line = GENERATE(
        as<std::string>{},
        R"({"a":[1,})",
        R"({"x":{"a":[1,}})",
        R"({"a":{"b":1})",
        R"({"a":{"b":{"c":1})",
        R"({"a":1)",
        R"({"a":{"b":NaN)",
        R"({"a":})",
        R"({"a":,"b":1})",
        R"({"a"::1})",
        R"({"a":{"b":}})",
        R"({"a":{"b":,"c":1}})",
        R"({"a":{"b":1,,"c":2}})",
        R"({"a":{"b":1]})",
        R"({"a":{"b":1 "c":2}})"
    );
    INFO("line = " << line);
    const loglib_test::ParseResult result = ParseText(JsonSpec(), line + "\n" + R"({"ok":1})" + "\n");
    CHECK(result.errors.size() == 1);
    CHECK(result.data.Lines().size() == 1);
}

TEST_CASE(
    "Nested JSON parses the same in place, from the padded copy and from a stream", "[json_nested_objects][nested]"
)
{
    const std::string line = R"({"s":{"text":"plain","esc":"a\tb","n":42,"f":1.5,"bad":NaN,"list":[1,2]}})";
    // The first line has plenty of bytes after it and is read in place. The last one is read from the padded copy.
    const loglib_test::ParseResult file =
        ParseText(JsonSpec(), line + "\n" + R"({"filler":")" + std::string(256, 'x') + "\"}\n" + line + "\n");
    REQUIRE(file.errors.empty());
    REQUIRE(file.data.Lines().size() == 3);
    for (const size_t row : {size_t{0}, size_t{2}})
    {
        INFO("row = " << row);
        CHECK(TextOf(file, row, "s.text") == "plain");
        CHECK(TextOf(file, row, "s.esc") == "a\tb");
        CHECK(std::get<int64_t>(CellOf(file, row, "s.n")) == 42);
        CHECK(std::get<double>(CellOf(file, row, "s.f")) == 1.5);
        CHECK(TextOf(file, row, "s.bad") == "NaN");
        CHECK(TextOf(file, row, "s.list") == "[1,2]");
    }

    InMemoryBytesProducer producer(line + "\n");
    loglib::StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingSink sink;
    ParseStream(producer, source, JsonSpec(), sink, loglib::ParserOptions{});
    std::vector<loglib::LogLine *> lines;
    for (auto &batch : sink.batches)
    {
        CHECK(batch.errors.empty());
        for (auto &row : batch.lines)
        {
            lines.push_back(&row);
        }
    }
    REQUIRE(lines.size() == 1);
    const auto cell = [&](std::string_view key) { return lines[0]->Value(sink.keys.Find(key)); };
    CHECK(sink.keys.Find("s") == loglib::INVALID_KEY_ID);
    CHECK(loglib::AsStringView(cell("s.text")) == std::string_view{"plain"});
    CHECK(loglib::AsStringView(cell("s.esc")) == std::string_view{"a\tb"});
    CHECK(std::get<int64_t>(cell("s.n")) == 42);
    CHECK(std::get<double>(cell("s.f")) == 1.5);
    CHECK(loglib::AsStringView(cell("s.bad")) == std::string_view{"NaN"});
    CHECK(loglib::AsStringView(cell("s.list")) == std::string_view{"[1,2]"});
}

TEST_CASE("Nested JSON parses the same on one thread and on many", "[json_nested_objects][nested][parity]")
{
    std::string text;
    for (int i = 0; i < 6'000; ++i)
    {
        text += R"({"n":)" + std::to_string(i) + R"(,"req":{"path":"/p/)" + std::to_string(i % 11) + R"(","size":)" +
                ((i % 3 == 0) ? "1.5" : std::to_string(i)) + R"(,"geo":{"cc":"cz","zone":)" +
                ((i % 5 == 0) ? "NaN" : std::to_string(i % 4)) + R"(}},"k)" + std::to_string(i % 13) +
                R"(":{"v":true}})" + "\n";
    }

    loglib::ParserOptions singleThread;
    singleThread.threads = 1;
    loglib::ParserOptions multiThread;
    multiThread.threads = std::max(2U, std::thread::hardware_concurrency());
    multiThread.batchSizeBytes = 16 * 1024;

    const loglib_test::ParseResult single = ParseText(JsonSpec(), text, singleThread);
    const loglib_test::ParseResult multi = ParseText(JsonSpec(), text, multiThread);
    REQUIRE(single.errors.empty());
    REQUIRE(multi.errors.empty());
    REQUIRE(single.data.Lines().size() == 6'000);
    REQUIRE(multi.data.Lines().size() == 6'000);

    const Keys keys = KeysOf(single);
    REQUIRE(keys == KeysOf(multi));
    CHECK(keys.size() == 5 + 13);

    size_t mismatches = 0;
    for (size_t row = 0; row < 6'000; ++row)
    {
        for (const std::string &key : keys)
        {
            const loglib::LogValue lhs = loglib_test::ValueByName(single.data.Lines()[row], single.data.Keys(), key);
            const loglib::LogValue rhs = loglib_test::ValueByName(multi.data.Lines()[row], multi.data.Keys(), key);
            mismatches += loglib_test::LogValueEquivalent(lhs, rhs) ? 0 : 1;
        }
    }
    CHECK(mismatches == 0);
}

namespace
{

loglib::Column ColumnOf(std::string key, loglib::ColumnType type, bool autoDetect)
{
    loglib::Column column;
    column.header = key;
    column.keys = {std::move(key)};
    column.type = type;
    column.autoDetect = autoDetect;
    return column;
}

loglib::ParserOptions OptionsWith(loglib::Column column)
{
    loglib::ParserOptions options;
    options.columns.push_back(std::move(column));
    return options;
}

bool HasColumnFor(const loglib::LogTable &table, std::string_view key)
{
    return std::ranges::any_of(table.Layout().Columns(), [key](const loglib::Column &column) {
        return std::ranges::find(column.keys, key) != column.keys.end();
    });
}

} // namespace

TEST_CASE("A String column the user fixed keeps a JSON object whole", "[json_nested_objects][nested][keep_whole]")
{
    using loglib::ColumnType;

    SECTION("a top-level object")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"source":{"file":"a.go"},"n":1})"
            "\n",
            OptionsWith(ColumnOf("source", ColumnType::String, false))
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"n", "source"});
        CHECK(TextOf(result, 0, "source") == R"({"file":"a.go"})");
    }
    SECTION("a nested object, with the rest of its parent still flattened")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"log":{"level":"warn","origin":{"file":{"name":"x"},"function":"run"}}})"
            "\n",
            OptionsWith(ColumnOf("log.origin", ColumnType::String, false))
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"log.level", "log.origin"});
        CHECK(TextOf(result, 0, "log.origin") == R"({"file":{"name":"x"},"function":"run"})");
    }
    SECTION("a value that is not an object is not affected")
    {
        const loglib_test::ParseResult result = ParseText(
            JsonSpec(),
            R"({"source":"main.go"})"
            "\n",
            OptionsWith(ColumnOf("source", ColumnType::String, false))
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"source"});
        CHECK(TextOf(result, 0, "source") == "main.go");
    }
    SECTION("a live stream")
    {
        InMemoryBytesProducer producer(
            R"({"source":{"file":"a.go"}})"
            "\n"
        );
        loglib::StreamLineSource source(std::filesystem::path("memory.log"));
        CollectingSink sink;
        ParseStream(producer, source, JsonSpec(), sink, OptionsWith(ColumnOf("source", ColumnType::String, false)));
        CHECK(sink.keys.Find("source") != loglib::INVALID_KEY_ID);
        CHECK(sink.keys.Find("source.file") == loglib::INVALID_KEY_ID);
    }
}

TEST_CASE("Other columns do not keep a JSON object whole", "[json_nested_objects][nested][keep_whole]")
{
    using loglib::ColumnType;
    const loglib::Column column = GENERATE(
        ColumnOf("source", ColumnType::Any, true),
        ColumnOf("source", ColumnType::Any, false),
        ColumnOf("source", ColumnType::String, true),
        ColumnOf("source", ColumnType::Integer, false)
    );
    INFO("type = " << static_cast<int>(column.type) << ", autoDetect = " << column.autoDetect);
    const loglib_test::ParseResult result = ParseText(
        JsonSpec(),
        R"({"source":{"file":"a.go"}})"
        "\n",
        OptionsWith(column)
    );
    REQUIRE(result.errors.empty());
    CHECK(KeysOf(result) == Keys{"source.file"});
}

TEST_CASE(
    "A column for a JSON key that was null does not stop a later object from being flattened",
    "[json_nested_objects][nested][keep_whole]"
)
{
    const auto load = [](loglib::LogTable &table, std::string text) {
        const loglib::ParseOutcome outcome =
            loglib::ParseIntoTable(table, MemorySource(std::move(text)), JsonSpec(), loglib::ParserOptionsFor(table));
        CHECK(outcome.errors.empty());
        static_cast<void>(loglib::FinishLoading(table));
    };
    const std::string nullFile = R"({"error":null})"
                                 "\n";
    const std::string objectFile = R"({"error":{"code":5}})"
                                   "\n";

    loglib::LogTable table;
    load(table, nullFile);
    REQUIRE(HasColumnFor(table, "error"));
    load(table, objectFile);
    REQUIRE(HasColumnFor(table, "error.code"));
    const loglib::KeyId code = table.Data().Keys().Find("error.code");
    REQUIRE(code != loglib::INVALID_KEY_ID);
    REQUIRE(table.Data().Lines().size() == 2);
    CHECK(std::get<int64_t>(table.Data().Lines()[1].Value(code)) == 5);

    loglib::LogConfiguration configuration;
    configuration.columns = table.Layout().Columns();
    loglib::LogConfiguration reloaded = loglib::ParseConfiguration(loglib::SerializeConfiguration(configuration));
    loglib::LogTable second(loglib::ColumnLayout(std::move(reloaded.columns)));
    load(second, objectFile);
    CHECK(HasColumnFor(second, "error.code"));
    const loglib::KeyId secondCode = second.Data().Keys().Find("error.code");
    REQUIRE(secondCode != loglib::INVALID_KEY_ID);
    REQUIRE(second.Data().Lines().size() == 1);
    CHECK(std::get<int64_t>(second.Data().Lines()[0].Value(secondCode)) == 5);
}

TEST_CASE(
    "A table with a fixed String column shows a JSON object as its text", "[json_nested_objects][nested][keep_whole]"
)
{
    loglib::LogTable table(loglib::ColumnLayout({ColumnOf("source", loglib::ColumnType::String, false)}));
    const loglib::ParseOutcome outcome = loglib::ParseIntoTable(
        table,
        MemorySource(
            R"({"source":{"file":"a.go"}})"
            "\n"
        ),
        JsonSpec(),
        loglib::ParserOptionsFor(table)
    );
    REQUIRE(outcome.errors.empty());
    static_cast<void>(loglib::FinishLoading(table));
    CHECK_FALSE(HasColumnFor(table, "source.file"));
    REQUIRE(table.Layout().Columns().size() == 1);
    std::string buffer;
    CHECK(table.TextAt(0, 0, buffer) == R"({"file":"a.go"})");
}
