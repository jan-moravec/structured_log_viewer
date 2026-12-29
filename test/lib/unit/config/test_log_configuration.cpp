#include "every_change.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_bundle_format.hpp>
#include <loglib/core/error.hpp>
#include <loglib/core/path_key.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

using namespace loglib;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::MessageMatches;

namespace
{

[[nodiscard]] FilterExpression LeavesAsExpression(std::vector<FilterCondition> leaves)
{
    FilterExpression::And node;
    for (auto &rule : leaves)
    {
        FilterExpression child;
        child.node = FilterExpression::Leaf{std::move(rule)};
        node.children.push_back(std::move(child));
    }
    FilterExpression expression;
    expression.node = std::move(node);
    return expression;
}

/** A configuration that sets every part: columns of each kind, a full view and a source. */
[[nodiscard]] LogConfiguration MakeFullConfiguration()
{
    LogConfiguration configuration;

    Column detected;
    detected.header = "Message";
    detected.keys = {"msg", "message"};
    detected.printFormat = "{}";
    configuration.columns.push_back(detected);

    Column time;
    time.header = "When";
    time.keys = {"ts"};
    time.printFormat = "%F %T";
    time.type = ColumnType::Time;
    time.parseFormats = {"%FT%T", "%F %T"};
    time.autoDetect = false;
    configuration.columns.push_back(time);

    Column level;
    level.header = "Severity";
    level.keys = {"level"};
    level.printFormat = "{}";
    level.type = ColumnType::Level;
    level.levelMapping = {{"fatal!", "Fatal"}, {"warning", "Warn"}};
    level.autoDetect = false;
    configuration.columns.push_back(level);

    Column hidden;
    hidden.header = "Latency";
    hidden.keys = {"latency"};
    hidden.printFormat = "{:.2f}";
    hidden.type = ColumnType::Floating;
    hidden.visible = false;
    hidden.autoDetect = false;
    configuration.columns.push_back(hidden);

    const FilterCondition leaf{
        .columnKeys = {"msg", "message"},
        .test = TextCondition{.match = TextMatch::Contains, .pattern = "boot"},
    };
    configuration.view.expression = LeavesAsExpression({leaf});
    configuration.view.sort = Sort{.columnKeys = {"ts"}, .direction = SortDirection::Descending};
    configuration.view.highlightRules.push_back(
        HighlightRule{
            .name = "errors",
            .condition = {.columnKeys = {"level"}, .test = TextCondition{.pattern = "error"}},
        }
    );
    configuration.view.anchors.push_back(
        AnchorEntry{.pathKey = "c:/logs/app.json", .lineId = 7, .colorIndex = 2, .note = "start"}
    );

    SourceDescriptor source;
    source.kind = SourceDescriptor::Kind::File;
    source.format.format = LogFormat::Json;
    source.locators = {{.path = "C:/Logs/App.json", .key = "c:/logs/app.json"}};
    configuration.source = source;
    return configuration;
}

void CheckSameColumns(const std::vector<Column> &actual, const std::vector<Column> &expected)
{
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i)
    {
        INFO("column " << i);
        CHECK(actual[i].header == expected[i].header);
        CHECK(actual[i].keys == expected[i].keys);
        CHECK(actual[i].printFormat == expected[i].printFormat);
        CHECK(actual[i].type == expected[i].type);
        CHECK(actual[i].parseFormats == expected[i].parseFormats);
        CHECK(actual[i].visible == expected[i].visible);
        CHECK(actual[i].levelMapping == expected[i].levelMapping);
        CHECK(actual[i].autoDetect == expected[i].autoDetect);
    }
}

/** Parses text that must be rejected and returns the message. */
[[nodiscard]] std::string ErrorOf(std::string_view text, std::string_view origin = "test.json")
{
    try
    {
        static_cast<void>(ParseConfiguration(text, origin));
    }
    catch (const FormatError &error)
    {
        return error.what();
    }
    FAIL("the configuration was accepted");
    return {};
}

constexpr std::string_view MINIMAL = R"({"version":1,"columns":[]})";

/** A query whose groups each hold an OR with an AND inside, the shape that takes the most levels when saved. */
std::string DeepestShape(std::size_t groups)
{
    std::string query = "a = 1";
    for (std::size_t i = 0; i < groups; ++i)
    {
        query.insert(0, "(a = 1 OR b = 2 AND ");
        query += ')';
    }
    return "a = 1 OR b = 2 AND " + query;
}

} // namespace

TEST_CASE("A full configuration round-trips through a file", "[log_configuration]")
{
    const LogConfiguration original = MakeFullConfiguration();
    const test_common::TempDir fileDir("log_configuration");
    const std::filesystem::path filePath = fileDir.Path() / "test_log_configuration_full.json";
    SaveConfiguration(original, filePath, SaveScope::Full);

    const LogConfiguration loaded = LoadConfiguration(filePath);
    CheckSameColumns(loaded.columns, original.columns);
    CHECK(loaded.view.expression == original.view.expression);
    CHECK(loaded.view.sort.columnKeys == original.view.sort.columnKeys);
    CHECK(loaded.view.sort.direction == SortDirection::Descending);
    CHECK(loaded.view.highlightRules == original.view.highlightRules);
    CHECK(loaded.view.anchors == original.view.anchors);
    REQUIRE(loaded.source.has_value());
    CHECK(loaded.source->kind == SourceDescriptor::Kind::File);
    CHECK(loaded.source->locators == original.source->locators);
}

TEST_CASE("Saving a loaded configuration again gives the same bytes", "[log_configuration]")
{
    const test_common::TempDir firstDir("log_configuration");
    const std::filesystem::path firstPath = firstDir.Path() / "test_log_configuration_first.json";
    const test_common::TempDir secondDir("log_configuration");
    const std::filesystem::path secondPath = secondDir.Path() / "test_log_configuration_second.json";
    SaveConfiguration(MakeFullConfiguration(), firstPath, SaveScope::Full);
    SaveConfiguration(LoadConfiguration(firstPath), secondPath, SaveScope::Full);
    CHECK(test_common::ReadFile(firstPath) == test_common::ReadFile(secondPath));

    const test_common::TempDir columnsFirstDir("log_configuration");

    const std::filesystem::path columnsFirstPath = columnsFirstDir.Path() / "test_log_configuration_columns_first.json";
    const test_common::TempDir columnsSecondDir("log_configuration");
    const std::filesystem::path columnsSecondPath =
        columnsSecondDir.Path() / "test_log_configuration_columns_second.json";
    SaveConfiguration(MakeFullConfiguration(), columnsFirstPath, SaveScope::Columns);
    SaveConfiguration(LoadConfiguration(columnsFirstPath), columnsSecondPath, SaveScope::Columns);
    CHECK(test_common::ReadFile(columnsFirstPath) == test_common::ReadFile(columnsSecondPath));
}

TEST_CASE("Every configuration fixture loads, saves and loads again to equal values", "[log_configuration]")
{
    const std::filesystem::path directory = std::filesystem::path(LOGLIB_TEST_FUZZ_CORPUS_DIR) / "log_configuration";
    size_t count = 0;
    for (const auto &entry : std::filesystem::directory_iterator(directory))
    {
        if (entry.path().extension() != ".json" || entry.path().filename().string().starts_with("invalid_"))
        {
            continue;
        }
        INFO(entry.path().string());
        ++count;
        const LogConfiguration loaded = LoadConfiguration(entry.path());
        const std::string once = SerializeConfiguration(loaded);
        const LogConfiguration reloaded = ParseConfiguration(once, "saved");
        CheckSameColumns(reloaded.columns, loaded.columns);
        CHECK(reloaded.view.expression == loaded.view.expression);
        CHECK(reloaded.view.sort.columnKeys == loaded.view.sort.columnKeys);
        CHECK(reloaded.view.highlightRules == loaded.view.highlightRules);
        CHECK(reloaded.view.anchors == loaded.view.anchors);
        CHECK(reloaded.source.has_value() == loaded.source.has_value());
        CHECK(SerializeConfiguration(reloaded) == once);
    }
    CHECK(count >= 3);
}

TEST_CASE("A Columns save writes the columns and nothing else", "[log_configuration]")
{
    const test_common::TempDir fileDir("log_configuration");
    const std::filesystem::path filePath = fileDir.Path() / "test_log_configuration_scope.json";
    SaveConfiguration(MakeFullConfiguration(), filePath, SaveScope::Columns);

    const std::string raw = test_common::ReadFile(filePath);
    CHECK(raw.contains("\"version\""));
    CHECK(raw.contains("\"columns\""));
    CHECK_FALSE(raw.contains("\"view\""));
    CHECK_FALSE(raw.contains("\"expression\""));
    CHECK_FALSE(raw.contains("\"highlightRules\""));
    CHECK_FALSE(raw.contains("\"source\""));

    const LogConfiguration loaded = LoadConfiguration(filePath);
    CHECK(loaded.columns.size() == 4);
    CHECK(AcceptsEverything(loaded.view.expression));
    CHECK(loaded.view.sort.columnKeys.empty());
    CHECK(loaded.view.anchors.empty());
    CHECK_FALSE(loaded.source.has_value());
}

TEST_CASE("A Full save writes the documented keys", "[log_configuration]")
{
    const std::string raw = SerializeConfiguration(MakeFullConfiguration());
    for (const char *key : {
             "\"version\": 1", "\"columns\"",     "\"view\"",         "\"source\"",    "\"header\"",
             "\"keys\"",       "\"printFormat\"", "\"parseFormats\"", "\"visible\"",   "\"levelMapping\"",
             "\"expression\"", "\"sort\"",        "\"columnKeys\"",   "\"direction\"", "\"highlightRules\"",
             "\"anchors\"",    "\"locators\"",    "\"path\"",         "\"key\"",
         })
    {
        INFO(key);
        CHECK(raw.contains(key));
    }
    CHECK_FALSE(raw.contains("autoDetect"));
}

TEST_CASE("Disabled filters round-trip and a filter that hides stays one", "[log_configuration]")
{
    LogConfiguration configuration = MakeFullConfiguration();
    CHECK(SerializeConfiguration(configuration).contains("disabledFilters"));
    CHECK(ParseConfiguration(SerializeConfiguration(configuration)).view.disabledFilters.empty());

    configuration.view.disabledFilters = {
        MakeLeaf(
            {.columnKeys = {"msg", "message"}, .test = TextCondition{.match = TextMatch::Wildcard, .pattern = "a*"}}
        ),
        MakeLeaf({.columnKeys = {"latency"}, .test = NumberCondition{.min = 1.5}}),
        MakeNot(MakeLeaf({.columnKeys = {"ts"}, .test = TimeCondition{.end = 12}})),
    };
    const LogConfiguration loaded = ParseConfiguration(SerializeConfiguration(configuration));
    CHECK(loaded.view.disabledFilters == configuration.view.disabledFilters);
    CHECK(loaded.view.expression == configuration.view.expression);
    CHECK_FALSE(SerializeConfiguration(configuration, SaveScope::Columns).contains("disabledFilters"));
}

TEST_CASE("A compact serialization is one line and reads back", "[log_configuration]")
{
    const std::string compact =
        SerializeConfiguration(MakeFullConfiguration(), SaveScope::Full, ConfigurationLayout::Compact);
    CHECK_FALSE(compact.contains('\n'));
    CheckSameColumns(ParseConfiguration(compact).columns, MakeFullConfiguration().columns);
}

TEST_CASE("A column is saved with its type only when the user chose it", "[log_configuration]")
{
    const LogConfiguration configuration = MakeFullConfiguration();
    const std::string raw = SerializeConfiguration(configuration);

    // The first column was detected, so its object has no type. The others carry theirs.
    const size_t first = raw.find("\"header\": \"Message\"");
    const size_t second = raw.find("\"header\": \"When\"");
    REQUIRE(first != std::string::npos);
    REQUIRE(second != std::string::npos);
    CHECK_FALSE(raw.substr(first, second - first).contains("\"type\""));
    CHECK(raw.contains("\"type\": \"time\""));
    CHECK(raw.contains("\"type\": \"level\""));
    CHECK(raw.contains("\"type\": \"floating\""));

    const LogConfiguration loaded = ParseConfiguration(raw);
    REQUIRE(loaded.columns.size() == 4);
    CHECK(loaded.columns[0].autoDetect);
    CHECK(loaded.columns[0].type == ColumnType::Any);
    for (size_t i = 1; i < loaded.columns.size(); ++i)
    {
        CHECK_FALSE(loaded.columns[i].autoDetect);
        CHECK(loaded.columns[i].type == configuration.columns[i].type);
    }
}

TEST_CASE("A detected type is not saved even when the column holds one", "[log_configuration]")
{
    Column column;
    column.header = "Count";
    column.keys = {"count"};
    column.type = ColumnType::Integer;
    column.autoDetect = true;
    LogConfiguration configuration;
    configuration.columns.push_back(column);

    const std::string raw = SerializeConfiguration(configuration);
    CHECK_FALSE(raw.contains("\"type\""));
    const LogConfiguration loaded = ParseConfiguration(raw);
    CHECK(loaded.columns[0].autoDetect);
    CHECK(loaded.columns[0].type == ColumnType::Any);
}

TEST_CASE("Every ColumnType survives a round trip when chosen", "[log_configuration]")
{
    LogConfiguration configuration;
    for (const ColumnType type : {
             ColumnType::Any,
             ColumnType::String,
             ColumnType::Boolean,
             ColumnType::Integer,
             ColumnType::Floating,
             ColumnType::Number,
             ColumnType::Time,
             ColumnType::Enumeration,
             ColumnType::Level,
         })
    {
        Column column;
        column.header = "c" + std::to_string(static_cast<int>(type));
        column.keys = {column.header};
        column.type = type;
        column.autoDetect = false;
        configuration.columns.push_back(column);
    }
    const LogConfiguration loaded = ParseConfiguration(SerializeConfiguration(configuration));
    CheckSameColumns(loaded.columns, configuration.columns);
}

TEST_CASE("Missing optional fields take the defaults of their members", "[log_configuration]")
{
    const LogConfiguration loaded =
        ParseConfiguration(R"({"version":1,"columns":[{"header":"a","keys":["a"]}]})", "defaults.json");
    REQUIRE(loaded.columns.size() == 1);
    const Column defaults;
    CHECK(loaded.columns[0].printFormat == defaults.printFormat);
    CHECK(loaded.columns[0].parseFormats == defaults.parseFormats);
    CHECK(loaded.columns[0].visible == defaults.visible);
    CHECK(loaded.columns[0].levelMapping == defaults.levelMapping);
    CHECK(loaded.columns[0].type == ColumnType::Any);
    CHECK(loaded.columns[0].autoDetect);
    CHECK(AcceptsEverything(loaded.view.expression));
    CHECK(loaded.view.sort.columnKeys.empty());
    CHECK(loaded.view.sort.direction == SortDirection::Ascending);
    CHECK(loaded.view.highlightRules.empty());
    CHECK(loaded.view.anchors.empty());
    CHECK_FALSE(loaded.source.has_value());
}

TEST_CASE("A view may leave out any of its parts", "[log_configuration]")
{
    const LogConfiguration loaded = ParseConfiguration(
        R"({"version":1,"columns":[],"view":{"sort":{"columnKeys":["a"],"direction":"descending"}}})", "view.json"
    );
    CHECK(loaded.view.sort.columnKeys == std::vector<std::string>{"a"});
    CHECK(loaded.view.sort.direction == SortDirection::Descending);
    CHECK(AcceptsEverything(loaded.view.expression));
    CHECK(loaded.view.anchors.empty());
}

TEST_CASE("A sort direction is saved by name", "[log_configuration]")
{
    for (const auto &[direction, name] : {
             std::pair{SortDirection::Ascending, std::string_view{"ascending"}},
             std::pair{SortDirection::Descending, std::string_view{"descending"}},
         })
    {
        LogConfiguration configuration;
        configuration.view.sort = Sort{.columnKeys = {"ts"}, .direction = direction};
        const std::string json = SerializeConfiguration(configuration, SaveScope::Full, ConfigurationLayout::Compact);
        CHECK(json.contains(R"("sort":{"columnKeys":["ts"],"direction":")" + std::string(name) + R"("})"));
        CHECK(ParseConfiguration(json).view.sort.direction == direction);
    }
    CHECK(ErrorOf(R"({"version":1,"columns":[],"view":{"sort":{"direction":"sideways"}}})").size() > 0);
}

TEST_CASE("A missing version is a FormatError that names the file", "[log_configuration]")
{
    const std::string message = ErrorOf(R"({"columns":[]})", "no-version.json");
    CHECK(message.contains("no-version.json"));
    CHECK(message.contains("version"));
}

TEST_CASE("A version other than 1 is a FormatError that names the file", "[log_configuration]")
{
    for (const char *text : {R"({"version":2,"columns":[]})", R"({"version":0,"columns":[]})"})
    {
        const std::string message = ErrorOf(text, "future.json");
        CHECK(message.contains("future.json"));
        CHECK(message.contains("version"));
    }
    CHECK_NOTHROW(ParseConfiguration(MINIMAL));
}

TEST_CASE("An unknown key is a FormatError that names the key and the file", "[log_configuration]")
{
    SECTION("at the top level")
    {
        const std::string message = ErrorOf(R"({"version":1,"columns":[],"futureTopKey":1})", "top.json");
        CHECK(message.contains("futureTopKey"));
        CHECK(message.contains("top.json"));
    }
    SECTION("in a column")
    {
        const std::string message =
            ErrorOf(R"({"version":1,"columns":[{"header":"a","keys":["a"],"futureColumnKey":true}]})", "column.json");
        CHECK(message.contains("futureColumnKey"));
        CHECK(message.contains("column.json"));
    }
    SECTION("in the view")
    {
        const std::string message = ErrorOf(R"({"version":1,"columns":[],"view":{"futureViewKey":[]}})", "view.json");
        CHECK(message.contains("futureViewKey"));
        CHECK(message.contains("view.json"));
    }
    SECTION("in the source")
    {
        const std::string message =
            ErrorOf(R"({"version":1,"columns":[],"source":{"kind":"file","futureSourceKey":3}})", "source.json");
        CHECK(message.contains("futureSourceKey"));
    }
    SECTION("in a sort, an anchor and a highlight rule")
    {
        CHECK(ErrorOf(R"({"version":1,"columns":[],"view":{"sort":{"extraSortKey":1}}})").contains("extraSortKey"));
        CHECK(ErrorOf(R"({"version":1,"columns":[],"view":{"anchors":[{"extraAnchorKey":1}]}})")
                  .contains("extraAnchorKey"));
        CHECK(ErrorOf(R"({"version":1,"columns":[],"view":{"highlightRules":[{"extraRuleKey":1}]}})")
                  .contains("extraRuleKey"));
    }
    SECTION("in the condition and the style of a highlight rule")
    {
        CHECK(
            ErrorOf(
                R"({"version":1,"columns":[],"view":{"highlightRules":[{"condition":{"kind":"text","extraConditionKey":1}}]}})"
            )
                .contains("extraConditionKey")
        );
        CHECK(ErrorOf(R"({"version":1,"columns":[],"view":{"highlightRules":[{"style":{"extraStyleKey":1}}]}})")
                  .contains("extraStyleKey"));
    }
    SECTION("in a condition or a filter node, before or after its kind")
    {
        for (const std::string_view condition : {
                 R"({"extraConditionKey":1})",
                 R"({"extraConditionKey" : 1, "kind":"text"})",
                 R"({"columnKeys":["a\"b"],"extraConditionKey":1,"kind":"text"})",
                 R"({"kind":"text","columnKeys":["a\"b"],"extraConditionKey":1})",
             })
        {
            INFO("condition: " << condition);
            const std::string rule = R"({"version":1,"columns":[],"view":{"highlightRules":[{"condition":)" +
                                     std::string(condition) + "}]}}";
            CHECK(ErrorOf(rule).contains("unknown key 'extraConditionKey'."));
            const std::string leaf = R"({"version":1,"columns":[],"view":{"expression":{"kind":"leaf","condition":)" +
                                     std::string(condition) + "}}}";
            CHECK(ErrorOf(leaf).contains("unknown key 'extraConditionKey'."));
        }
        CHECK(ErrorOf(R"({"version":1,"columns":[],"view":{"expression":{"extraNodeKey":1,"kind":"and"}}})")
                  .contains("unknown key 'extraNodeKey'."));
    }
    SECTION("the old autoDetect key is not known")
    {
        CHECK(ErrorOf(R"({"version":1,"columns":[{"header":"a","keys":["a"],"autoDetect":false}]})")
                  .contains("autoDetect"));
    }
}

TEST_CASE("A column needs a header and keys", "[log_configuration]")
{
    CHECK(ErrorOf(R"({"version":1,"columns":[{"keys":["a"]}]})").contains("header"));
    CHECK(ErrorOf(R"({"version":1,"columns":[{"header":"a"}]})").contains("keys"));
    CHECK(ErrorOf(R"({"version":1})").contains("columns"));
}

TEST_CASE("Text that is not a configuration is a FormatError", "[log_configuration]")
{
    CHECK(ErrorOf("").contains("no_read_input"));
    CHECK(ErrorOf("{}").contains("the required key"));
    CHECK(ErrorOf("not json").contains("expected_brace"));
    CHECK(ErrorOf(R"({"version":1,"columns":[{"header":"a","keys":["a"],"type":)").contains("unexpected_end"));
    CHECK(
        ErrorOf(R"({"version":1,"columns":[{"header":"a","keys":["a"],"type":"complex"}]})").contains("unexpected_enum")
    );
}

TEST_CASE("A missing file is an IoError and an empty file a FormatError", "[log_configuration]")
{
    CHECK_THROWS_AS(LoadConfiguration("non_existent_file.json"), IoError);

    const test_common::TempDir emptyDir("log_configuration");
    const std::filesystem::path emptyPath = emptyDir.Write("test_log_configuration_empty.json", "");
    CHECK_THROWS_MATCHES(LoadConfiguration(emptyPath), FormatError, MessageMatches(ContainsSubstring("no_read_input")));
}

TEST_CASE("A file error names the file", "[log_configuration]")
{
    const test_common::TempDir fileDir("log_configuration");
    const std::filesystem::path filePath = fileDir.Path() / "test_log_configuration_named.json";
    {
        std::ofstream stream(filePath);
        stream << R"({"version":1,"columns":[],"nope":true})";
    }
    CHECK_THROWS_MATCHES(
        LoadConfiguration(filePath),
        FormatError,
        MessageMatches(
            ContainsSubstring("test_log_configuration_named.json") && ContainsSubstring("unknown key 'nope'")
        )
    );
}

TEST_CASE("Moving a column keeps the sort on the same column without any remapping", "[log_configuration]")
{
    ColumnLayout layout;
    layout.SetColumns(MakeFullConfiguration().columns);
    REQUIRE(layout.Columns().size() == 4);

    const LogConfiguration configuration = MakeFullConfiguration();
    const auto &keys = configuration.view.sort.columnKeys;
    CHECK(FindColumnByKeys(keys, layout.Columns()) == 1);
    layout.MoveColumn(1, 3);
    CHECK(FindColumnByKeys(keys, layout.Columns()) == 3);
    layout.MoveColumn(3, 0);
    CHECK(FindColumnByKeys(keys, layout.Columns()) == 0);
    CHECK(layout.Columns()[0].keys == std::vector<std::string>{"ts"});
}

TEST_CASE("Source round-trips every kind and the logfmt format", "[log_configuration]")
{
    for (const SourceDescriptor::Kind kind :
         {SourceDescriptor::Kind::File, SourceDescriptor::Kind::NetworkStream, SourceDescriptor::Kind::Stdin})
    {
        LogConfiguration configuration;
        SourceDescriptor source;
        source.kind = kind;
        source.format.format = LogFormat::Logfmt;
        source.locators = {{.path = "tcp://127.0.0.1:9000", .key = "tcp://127.0.0.1:9000"}};
        source.followRotationSiblings = false;
        configuration.source = source;

        const LogConfiguration loaded = ParseConfiguration(SerializeConfiguration(configuration));
        REQUIRE(loaded.source.has_value());
        CHECK(loaded.source->kind == kind);
        CHECK(loaded.source->format.format == LogFormat::Logfmt);
        CHECK_FALSE(loaded.source->followRotationSiblings);
        CHECK(loaded.source->locators == source.locators);
    }
}

TEST_CASE("Source round-trips a followed file", "[log_configuration]")
{
    LogConfiguration configuration;
    configuration.source = SourceDescriptor{.locators = {{.path = "/logs/app.log", .key = "/logs/app.log"}}};
    CHECK_FALSE(SerializeConfiguration(configuration).contains("\"follow\""));

    configuration.source->follow = true;
    const LogConfiguration loaded = ParseConfiguration(SerializeConfiguration(configuration));
    REQUIRE(loaded.source.has_value());
    CHECK(loaded.source->follow);
    CHECK_FALSE(loaded.source->listener.has_value());
}

TEST_CASE("Source round-trips the settings of a listener", "[log_configuration]")
{
    LogConfiguration configuration;
    configuration.source = SourceDescriptor{
        .kind = SourceDescriptor::Kind::NetworkStream,
        .locators = {{.path = "tcp+tls://0.0.0.0:5514", .key = "tcp+tls://0.0.0.0:5514"}},
        .listener = ListenerSettings{
            .detectFormat = true,
            .maxClients = 3,
            .tls = ListenerTls{
                .certificateChain = "/certs/chain.pem",
                .privateKey = "/certs/key.pem",
                .caBundle = "/certs/ca.pem",
                .requireClientCertificate = true,
            },
        },
    };
    const std::string saved = SerializeConfiguration(configuration);
    CHECK_FALSE(saved.contains("askBeforeStart"));
    const LogConfiguration loaded = ParseConfiguration(saved);
    REQUIRE(loaded.source.has_value());
    CHECK(loaded.source->listener == configuration.source->listener);

    configuration.source->listener->askBeforeStart = true;
    const LogConfiguration asking = ParseConfiguration(SerializeConfiguration(configuration));
    REQUIRE(asking.source.has_value());
    CHECK(asking.source->listener == configuration.source->listener);
}

TEST_CASE("A source without the settings for reopening it loads with the defaults", "[log_configuration]")
{
    const LogConfiguration loaded = ParseConfiguration(
        R"({"version":1,"columns":[],"source":{"kind":"networkStream","locators":[{"path":"tcp://[::1]:9000","key":"tcp://[::1]:9000"}]}})"
    );
    REQUIRE(loaded.source.has_value());
    CHECK_FALSE(loaded.source->follow);
    CHECK_FALSE(loaded.source->listener.has_value());

    const LogConfiguration empty = ParseConfiguration(
        R"({"version":1,"columns":[],"source":{"kind":"networkStream","listener":{},"locators":[{"path":"udp://a:1","key":"udp://a:1"}]}})"
    );
    REQUIRE(empty.source.has_value());
    CHECK(empty.source->listener == ListenerSettings{});
}

TEST_CASE("Everything but standard input can be reopened", "[log_configuration]")
{
    CHECK_FALSE(CanReopen(std::nullopt));
    CHECK_FALSE(CanReopen(SourceDescriptor{}));
    const std::vector<SourceLocator> locators = {{.path = "a", .key = "a"}};
    CHECK(CanReopen(SourceDescriptor{.kind = SourceDescriptor::Kind::File, .locators = locators}));
    CHECK(CanReopen(SourceDescriptor{.kind = SourceDescriptor::Kind::NetworkStream, .locators = locators}));
    CHECK_FALSE(CanReopen(SourceDescriptor{.kind = SourceDescriptor::Kind::Stdin, .locators = locators}));
}

TEST_CASE("Source round-trips a multi-file descriptor and a regex pattern", "[log_configuration]")
{
    LogConfiguration configuration;
    SourceDescriptor source;
    source.kind = SourceDescriptor::Kind::File;
    source.format.format = LogFormat::Regex;
    source.locators = {
        {.path = "C:/Logs/a.log", .key = "c:/logs/a.log"},
        {.path = "C:/Logs/b.log", .key = "c:/logs/b.log"},
    };
    source.format.regex.pattern = "(?<msg>.*)";
    source.format.continuation = ContinuationMode::Indented;
    configuration.source = source;

    const LogConfiguration loaded = ParseConfiguration(SerializeConfiguration(configuration));
    REQUIRE(loaded.source.has_value());
    CHECK(loaded.source->locators == source.locators);
    CHECK(loaded.source->format.regex.pattern == "(?<msg>.*)");
    CHECK(loaded.source->format.continuation == ContinuationMode::Indented);
}

TEST_CASE("Locators are saved as objects with a path and a key", "[log_configuration]")
{
    const LogConfiguration loaded = ParseConfiguration(
        R"({"version":1,"columns":[],"source":{"kind":"file","locators":[{"path":"C:/p1","key":"c:/p1"},{"path":"p2","key":"k2"}]}})"
    );
    REQUIRE(loaded.source.has_value());
    REQUIRE(loaded.source->locators.size() == 2);
    CHECK(loaded.source->locators[0].path == "C:/p1");
    CHECK(loaded.source->locators[0].key == "c:/p1");
    CHECK(loaded.source->locators[1].path == "p2");
    CHECK(loaded.source->locators[1].key == "k2");

    LogConfiguration configuration;
    configuration.source = SourceDescriptor{.locators = {{.path = "C:/p1", .key = "c:/p1"}}};
    CHECK(SerializeConfiguration(configuration, SaveScope::Full, ConfigurationLayout::Compact)
              .contains(R"("locators":[{"path":"C:/p1","key":"c:/p1"}])"));
}

TEST_CASE("A locator without a key does not load and the message names the key", "[log_configuration]")
{
    SECTION("the key is missing")
    {
        const std::string message =
            ErrorOf(R"({"version":1,"columns":[],"source":{"locators":[{"path":"a.log"}]}})", "nokey.json");
        CHECK(message.contains("key"));
        CHECK(message.contains("nokey.json"));
    }
    SECTION("the key is empty")
    {
        const std::string message =
            ErrorOf(R"({"version":1,"columns":[],"source":{"locators":[{"path":"a.log","key":""}]}})", "emptykey.json");
        CHECK(message.contains("key"));
        CHECK(message.contains("a.log"));
    }
    SECTION("the path is missing")
    {
        CHECK(ErrorOf(R"({"version":1,"columns":[],"source":{"locators":[{"key":"k"}]}})").contains("path"));
    }
    SECTION("an unknown key in a locator")
    {
        CHECK(ErrorOf(R"({"version":1,"columns":[],"source":{"locators":[{"path":"a","key":"a","extra":1}]}})")
                  .contains("extra"));
    }
}

TEST_CASE("AppendLocator computes the key and ContainsPathKey finds it", "[log_configuration]")
{
    SourceDescriptor source;
    AppendLocator(source, "logs/app.log");
    REQUIRE(source.locators.size() == 1);
    CHECK(source.locators[0].path == "logs/app.log");
    CHECK(source.locators[0].key == MakePathKey("logs/app.log"));
    CHECK(ContainsPathKey(source, MakePathKey("./logs/../logs/app.log")));
    CHECK_FALSE(ContainsPathKey(source, "other"));
    source.locators.clear();
    CHECK_FALSE(HasLocators(source));
}

TEST_CASE("An empty list of locators round-trips as an empty array", "[log_configuration]")
{
    LogConfiguration configuration;
    configuration.source = SourceDescriptor{};
    const std::string raw = SerializeConfiguration(configuration);
    CHECK(raw.contains("\"locators\": []"));
    const LogConfiguration loaded = ParseConfiguration(raw);
    REQUIRE(loaded.source.has_value());
    CHECK(loaded.source->locators.empty());
}

TEST_CASE("Anchors and highlight rules round-trip in the view", "[log_configuration]")
{
    LogConfiguration configuration;
    configuration.view.anchors = {
        AnchorEntry{.pathKey = "c:/logs/b.json", .lineId = 9, .colorIndex = 1, .note = ""},
        AnchorEntry{.pathKey = "c:/logs/a.json", .lineId = 7, .colorIndex = 2, .note = "n"},
    };
    configuration.view.highlightRules = {
        HighlightRule{.name = "first", .condition = {.columnKeys = {"a"}}},
        HighlightRule{.name = "second", .enabled = false, .condition = {.columnKeys = {"b"}}, .style = {.bold = true}},
    };

    const LogConfiguration loaded = ParseConfiguration(SerializeConfiguration(configuration));
    CHECK(loaded.view.anchors == configuration.view.anchors);
    CHECK(loaded.view.highlightRules == configuration.view.highlightRules);
}

TEST_CASE(
    "A highlight rule of every condition type round-trips with a nested condition and style", "[log_configuration]"
)
{
    LogConfiguration configuration;
    configuration.view.highlightRules = {
        {
            .name = "text",
            .condition = {.columnKeys = {"msg"}, .test = TextCondition{.match = TextMatch::Wildcard, .pattern = "a*"}},
            .style = {.foregroundIndex = 1, .backgroundIndex = 2, .bold = true, .italic = true},
        },
        {
            .name = "time",
            .condition = {.columnKeys = {"ts"}, .test = TimeCondition{.begin = 10, .end = 20}},
        },
        {
            .name = "level",
            .condition = {.columnKeys = {"level"}, .test = EnumerationCondition{.values = {"Error", "Warn"}}},
        },
        {
            .name = "latency",
            .condition = {.columnKeys = {"latency"}, .test = NumberCondition{.min = 1.5, .max = 9.0}},
        },
        {
            .name = "flag",
            .condition = {.columnKeys = {"ok"}, .test = BooleanCondition{.includeTrue = false, .includeFalse = true}},
        },
    };

    const std::string json = SerializeConfiguration(configuration, SaveScope::Full, ConfigurationLayout::Compact);
    CHECK(ParseConfiguration(json).view.highlightRules == configuration.view.highlightRules);
    CHECK(json.contains(R"("condition":{"kind":"text","columnKeys":["msg"],"match":"wildcard","pattern":"a*"})"));
    CHECK(json.contains(R"("style":{"foregroundIndex":1,"backgroundIndex":2,"bold":true,"italic":true})"));
}

TEST_CASE("An anchor without a note loads with an empty note", "[log_configuration]")
{
    const LogConfiguration loaded = ParseConfiguration(
        R"({"version":1,"columns":[],"view":{"anchors":[{"pathKey":"c:/l.json","lineId":7,"colorIndex":2}]}})"
    );
    REQUIRE(loaded.view.anchors.size() == 1);
    CHECK(loaded.view.anchors[0].note.empty());
}

TEST_CASE("A filter of every kind round-trips", "[log_configuration]")
{
    const FilterCondition number{.columnKeys = {"latency"}, .test = NumberCondition{.min = 1.5, .max = 9.0}};
    const FilterCondition boolean{
        .columnKeys = {"ok"},
        .test = BooleanCondition{.includeTrue = true, .includeFalse = false},
    };
    const FilterCondition enumeration{
        .columnKeys = {"level"},
        .test = EnumerationCondition{.values = {"Warn", "Error"}, .exactValues = true},
    };

    FilterExpression::Not negated;
    negated.child = std::make_unique<FilterExpression>(LeavesAsExpression({boolean}));
    FilterExpression::Or either;
    either.children.push_back(LeavesAsExpression({number}));
    either.children.push_back(LeavesAsExpression({enumeration}));

    LogConfiguration configuration;
    FilterExpression::And root;
    FilterExpression orNode;
    orNode.node = std::move(either);
    FilterExpression notNode;
    notNode.node = std::move(negated);
    root.children.push_back(std::move(orNode));
    root.children.push_back(std::move(notNode));
    configuration.view.expression.node = std::move(root);

    const LogConfiguration loaded = ParseConfiguration(SerializeConfiguration(configuration));
    CHECK(loaded.view.expression == configuration.view.expression);
}

TEST_CASE("A condition of each kind is read from its documented form", "[log_configuration]")
{
    const auto read = [](std::string_view condition) {
        const LogConfiguration loaded = ParseConfiguration(
            R"({"version":1,"columns":[],"view":{"highlightRules":[{"condition":)" + std::string(condition) + "}]}}"
        );
        REQUIRE(loaded.view.highlightRules.size() == 1);
        return loaded.view.highlightRules.front().condition;
    };

    CHECK(
        read(R"({"columnKeys":["msg"],"kind":"text","match":"contains","pattern":"timeout"})") ==
        FilterCondition{.columnKeys = {"msg"}, .test = TextCondition{.pattern = "timeout"}}
    );
    CHECK(
        read(R"({"columnKeys":["ts"],"kind":"time","begin":1704067200000000,"end":1704070800000000})") ==
        FilterCondition{.columnKeys = {"ts"}, .test = TimeCondition{.begin = 1704067200000000, .end = 1704070800000000}}
    );
    CHECK(
        read(R"({"columnKeys":["latency"],"kind":"number","min":10,"max":20})") ==
        FilterCondition{.columnKeys = {"latency"}, .test = NumberCondition{.min = 10.0, .max = 20.0}}
    );
    CHECK(
        read(R"({"columnKeys":["level"],"kind":"enumeration","values":["error","warn"]})") ==
        FilterCondition{.columnKeys = {"level"}, .test = EnumerationCondition{.values = {"error", "warn"}}}
    );
    CHECK(
        read(R"({"columnKeys":["level"],"kind":"enumeration","values":["error"],"exactValues":true})") ==
        FilterCondition{.columnKeys = {"level"}, .test = EnumerationCondition{.values = {"error"}, .exactValues = true}}
    );
    CHECK(
        read(R"({"columnKeys":["ok"],"kind":"boolean","includeTrue":true,"includeFalse":false})") ==
        FilterCondition{.columnKeys = {"ok"}, .test = BooleanCondition{.includeTrue = true, .includeFalse = false}}
    );
    // A missing field keeps the default of its member.
    CHECK(
        read(R"({"kind":"boolean","columnKeys":["ok"]})") ==
        FilterCondition{.columnKeys = {"ok"}, .test = BooleanCondition{}}
    );
}

TEST_CASE("A condition of an unknown kind fails to read", "[log_configuration]")
{
    CHECK(
        ErrorOf(
            R"({"version":1,"columns":[],"view":{"highlightRules":[{"condition":{"kind":"range","columnKeys":["n"]}}]}})"
        )
            .contains("no_matching_variant_type")
    );
}

TEST_CASE("The deepest filter that a query allows can be saved and opened again", "[log_configuration]")
{
    CHECK_FALSE(ParseQuery(DeepestShape(MAX_QUERY_NESTING + 1), TimeZoneContext{}).has_value());

    const auto parsed = ParseQuery(DeepestShape(MAX_QUERY_NESTING), TimeZoneContext{});
    REQUIRE(parsed.has_value());
    // A NOT and an AND around the tree, as the options of the command line tool add them.
    LogConfiguration configuration;
    configuration.view.expression = MakeAnd({MakeNot(*parsed), *parsed});

    const LogConfiguration loaded = ParseConfiguration(SerializeConfiguration(configuration));
    CHECK(loaded.view.expression == configuration.view.expression);

    const SessionBundleMetadata metadata = ParseSessionBundleMetadata(SerializeSessionBundleMetadata(0, configuration));
    CHECK(metadata.configuration.view.expression == configuration.view.expression);
}

TEST_CASE("A very deep filter tree is refused with an error that names the depth", "[log_configuration]")
{
    constexpr int DEPTH = 100000;
    std::string tree;
    for (int i = 0; i < DEPTH; ++i)
    {
        tree += R"({"kind":"not","child":)";
    }
    tree += R"({"kind":"leaf","condition":{"kind":"text","columnKeys":["n"],"match":"contains","pattern":"1"}})";
    tree += std::string(DEPTH, '}');
    CHECK(ErrorOf(R"({"version":1,"columns":[],"view":{"expression":)" + tree + "}}")
              .contains("exceeded_max_recursive_depth"));
}

TEST_CASE("SaveConfiguration waits for a briefly busy destination", "[log_configuration]")
{
    const test_common::TempDir directory("save_busy");
    const std::filesystem::path path = directory.Path() / "config.json";
    const LogConfiguration configuration;
    SaveConfiguration(configuration, path, SaveScope::Full);

    auto holder = std::make_unique<std::ifstream>(path);
    REQUIRE(holder->is_open());
    const std::jthread releaser([&holder] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50)); // models a scanner that lets go of the file
        holder.reset();
    });

    CHECK_NOTHROW(SaveConfiguration(configuration, path, SaveScope::Full));
}

#ifdef _WIN32
TEST_CASE("SaveConfiguration gives up when the destination stays busy", "[log_configuration]")
{
    const test_common::TempDir dir("config_busy");
    const std::filesystem::path destination = dir.Path() / "busy.json";
    {
        std::ofstream seed(destination);
        seed << "{}";
    }

    // Open the destination with no sharing, so replacing it by a rename fails with an access error until it closes.
    const HANDLE held =
        CreateFileW(destination.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(held != INVALID_HANDLE_VALUE);

    const auto start = std::chrono::steady_clock::now();
    CHECK_THROWS_WITH(
        SaveConfiguration(LogConfiguration{}, destination, SaveScope::Full),
        Catch::Matchers::ContainsSubstring("Cannot replace")
    );
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed < std::chrono::seconds{10});

    // The half-written temporary file does not stay behind.
    CHECK_FALSE(test_common::HasTempSiblings(destination));

    CloseHandle(held);

    // Once the destination is free, the same save succeeds.
    CHECK_NOTHROW(SaveConfiguration(LogConfiguration{}, destination, SaveScope::Full));
}
#endif

TEST_CASE("A format spec round-trips for every format and continuation mode", "[log_configuration]")
{
    std::vector<FormatSpec> specs;
    for (const ContinuationMode mode :
         {ContinuationMode::None, ContinuationMode::Indented, ContinuationMode::UntilNextHeader})
    {
        for (const LogFormat format : {LogFormat::Json, LogFormat::Logfmt, LogFormat::Csv})
        {
            specs.push_back({.format = format, .continuation = mode});
        }
        specs.push_back({
            .format = LogFormat::Regex,
            .regex = {.pattern = R"(^(?<a>\d+) (?<b>.*)$)", .headerAnchor = R"(^\d+)"},
            .continuation = mode,
        });
    }

    for (const FormatSpec &spec : specs)
    {
        CAPTURE(static_cast<int>(spec.format), static_cast<int>(spec.continuation));
        LogConfiguration configuration;
        SourceDescriptor source;
        source.format = spec;
        source.locators = {{.path = "tcp://127.0.0.1:9000", .key = "tcp://127.0.0.1:9000"}};
        configuration.source = source;

        const std::string json = SerializeConfiguration(configuration);
        // The regex settings are written for the regex format only.
        CHECK(json.contains("\"regex\"") == (spec.format == LogFormat::Regex));
        const LogConfiguration loaded = ParseConfiguration(json);
        REQUIRE(loaded.source.has_value());
        CHECK(loaded.source->format == spec);
    }
}

TEST_CASE("An unknown key inside a source format is rejected and named", "[log_configuration]")
{
    const auto parse = [](std::string_view format) {
        return ParseConfiguration(
            std::string(R"({"version":1,"columns":[],"source":{"kind":"file","format":)") + std::string(format) + "}}"
        );
    };
    CHECK_NOTHROW(parse(R"j({"type":"regex","regex":{"pattern":"(?<a>.*)"}})j"));
    CHECK_THROWS_WITH(parse(R"({"type":"json","bogusKey":1})"), Catch::Matchers::ContainsSubstring("bogusKey"));
    CHECK_THROWS_WITH(
        parse(R"j({"type":"regex","regex":{"pattern":"(?<a>.*)","bogusRegexKey":1}})j"),
        Catch::Matchers::ContainsSubstring("bogusRegexKey")
    );
}

TEST_CASE("Saved settings differ when any member differs", "[log_configuration]")
{
    CheckEveryChangeCounts<AnchorEntry>(
        {},
        {
            [](AnchorEntry &a) { a.pathKey = "x"; },
            [](AnchorEntry &a) { a.lineId = 1; },
            [](AnchorEntry &a) { a.colorIndex = 1; },
            [](AnchorEntry &a) { a.note = "x"; },
        }
    );
    CheckEveryChangeCounts<RegexSettings>(
        {}, {[](RegexSettings &s) { s.pattern = "x"; }, [](RegexSettings &s) { s.headerAnchor = "x"; }}
    );
    CheckEveryChangeCounts<FormatSpec>(
        {},
        {
            [](FormatSpec &s) { s.format = LogFormat::Csv; },
            [](FormatSpec &s) { s.regex.pattern = "x"; },
            [](FormatSpec &s) { s.continuation = ContinuationMode::UntilNextHeader; },
        }
    );
    CheckEveryChangeCounts<HighlightStyle>(
        {},
        {
            [](HighlightStyle &s) { s.foregroundIndex = 1; },
            [](HighlightStyle &s) { s.backgroundIndex = 1; },
            [](HighlightStyle &s) { s.bold = true; },
            [](HighlightStyle &s) { s.italic = true; },
        }
    );
    CheckEveryChangeCounts<HighlightRule>(
        {},
        {
            [](HighlightRule &r) { r.name = "x"; },
            [](HighlightRule &r) { r.enabled = false; },
            [](HighlightRule &r) { r.condition.columnKeys = {"x"}; },
            [](HighlightRule &r) { r.style.bold = true; },
        }
    );
    CheckEveryChangeCounts<SourceLocator>(
        {}, {[](SourceLocator &l) { l.path = "x"; }, [](SourceLocator &l) { l.key = "x"; }}
    );
}
