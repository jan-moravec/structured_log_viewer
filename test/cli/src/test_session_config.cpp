#include "slp_process.hpp"

#include "console.hpp"
#include "load_table.hpp"
#include "options.hpp"
#include "session_config.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using slp::test::FixturesDir;
using slp::test::RunSlp;
using slp::test::ScratchRoot;

namespace
{

constexpr std::string_view FOUR_ROWS =
    "{\"ts\":\"2024-01-01T00:00:00Z\",\"level\":\"info\",\"msg\":\"alpha\",\"service\":\"auth\"}\n"
    "{\"ts\":\"2024-01-01T00:00:01Z\",\"level\":\"error\",\"msg\":\"bravo\",\"service\":\"auth\"}\n"
    "{\"ts\":\"2024-01-01T00:00:02Z\",\"level\":\"warn\",\"msg\":\"charlie\",\"service\":\"db\"}\n"
    "{\"ts\":\"2024-01-01T00:00:03Z\",\"level\":\"error\",\"msg\":\"delta\",\"service\":\"db\"}\n";

[[nodiscard]] std::string EmptyTemplates()
{
    return (FixturesDir() / "empty_templates").string();
}

/** @brief Writes the four-row log once per process; parallel ctest runs get distinct files. */
[[nodiscard]] const std::filesystem::path &WriteLog()
{
    static const std::filesystem::path LOG_PATH = [] {
        const auto file =
            ScratchRoot() /
            ("four_rows_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".jsonl");
        std::ofstream output(file, std::ios::binary | std::ios::trunc);
        output << FOUR_ROWS;
        output.close();
        REQUIRE(output.good());
        return file;
    }();
    return LOG_PATH;
}

/** @brief Configuration detected from the four-row log; the base for authored configs. */
[[nodiscard]] loglib::LogConfiguration DetectedConfiguration()
{
    const loglib::LoadResult loaded = loglib::LoadFile(WriteLog());
    REQUIRE(loaded.errors.empty());
    return loglib::LogConfiguration{.columns = loaded.table.Layout().Columns()};
}

[[nodiscard]] loglib::FilterExpression Query(std::string_view text)
{
    auto parsed = loglib::ParseQuery(text, loglib::TimeZoneContext{});
    REQUIRE(parsed.has_value());
    return std::move(*parsed);
}

[[nodiscard]] int ColumnIndex(const std::vector<loglib::Column> &columns, std::string_view header)
{
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].header == header)
        {
            return static_cast<int>(i);
        }
    }
    FAIL("missing column " << header);
    return -1;
}

[[nodiscard]] std::filesystem::path WriteConfig(
    const std::string &name, const loglib::LogConfiguration &configuration, loglib::SaveScope scope
)
{
    const auto path = ScratchRoot() / name;
    loglib::SaveConfiguration(configuration, path, scope);
    return path;
}

/** @brief Loads the four-row log under @p flags and resolves the session without running a command. */
struct Resolved
{
    slp::LoadedTable loaded;
    slp::EffectiveSession session;
    std::vector<std::size_t> rows;
};

[[nodiscard]] Resolved Resolve(std::vector<std::string> flags)
{
    std::vector<std::string> words = {"slp", "query", "--tz", "UTC", "--template-dir", EmptyTemplates()};
    words.insert(words.end(), flags.begin(), flags.end());
    words.push_back(WriteLog().string());
    std::vector<char *> argv;
    argv.reserve(words.size());
    for (std::string &word : words)
    {
        argv.push_back(word.data());
    }
    auto options = slp::ParseArguments(static_cast<int>(argv.size()), argv.data());
    REQUIRE(options.has_value());

    const auto &query = std::get<slp::QueryOptions>(options->command);
    const slp::RuntimeContext runtime;
    const slp::Console console(stdout, stderr, slp::QueryOptions::NAME, options->global);
    auto load = slp::LoadTable(options->global, query.input, console, runtime);
    if (!load)
    {
        FAIL(load.error().text);
    }
    slp::LoadedTable loaded = std::move(*load);
    auto session =
        slp::ApplySessionConfiguration(query.filter, query.view, loaded.view, loaded.table, runtime, "query");
    if (!session)
    {
        FAIL(session.error().text);
    }

    const auto compiled = loglib::CompileFilter(session->expression, loaded.table);
    auto rows = loglib::FilterAcceptedRows(loaded.table, compiled);
    return Resolved{.loaded = std::move(loaded), .session = std::move(*session), .rows = std::move(rows)};
}

} // namespace

TEST_CASE("session precedence: configuration expression applies without row flags", "[cli][session]")
{
    loglib::LogConfiguration configuration = DetectedConfiguration();
    configuration.view.expression = Query("level:error");
    const auto path = WriteConfig("expr.json", configuration, loglib::SaveScope::Full);

    const Resolved resolved = Resolve({"--config", path.string()});
    CHECK(resolved.rows == std::vector<std::size_t>{1, 3});
}

TEST_CASE("session precedence: row flags replace the configuration expression", "[cli][session]")
{
    loglib::LogConfiguration configuration = DetectedConfiguration();
    configuration.view.expression = Query("level:error");
    const auto path = WriteConfig("expr_override.json", configuration, loglib::SaveScope::Full);

    const Resolved resolved = Resolve({"--config", path.string(), "--filter", "msg:alpha"});
    CHECK(resolved.rows == std::vector<std::size_t>{0});
}

TEST_CASE("session precedence: --invert alone negates the configuration expression", "[cli][session]")
{
    loglib::LogConfiguration configuration = DetectedConfiguration();
    configuration.view.expression = Query("level:error");
    const auto path = WriteConfig("expr_invert.json", configuration, loglib::SaveScope::Full);

    const Resolved resolved = Resolve({"--config", path.string(), "--invert"});
    CHECK(resolved.rows == std::vector<std::size_t>{0, 2});
}

TEST_CASE("session precedence: --sort replaces the configuration sort", "[cli][session]")
{
    loglib::LogConfiguration configuration = DetectedConfiguration();
    const int msg = ColumnIndex(configuration.columns, "msg");
    configuration.view.sort.columnKeys = configuration.columns[static_cast<std::size_t>(msg)].keys;
    configuration.view.sort.direction = loglib::SortDirection::Descending;
    const auto path = WriteConfig("sort.json", configuration, loglib::SaveScope::Full);

    const Resolved fromConfig = Resolve({"--config", path.string()});
    REQUIRE(fromConfig.session.sort.has_value());
    CHECK(std::cmp_equal(fromConfig.session.sort->columnIndex, msg));
    CHECK(fromConfig.session.sort->direction == loglib::SortDirection::Descending);

    const Resolved overridden = Resolve({"--config", path.string(), "--sort", "level:asc"});
    REQUIRE(overridden.session.sort.has_value());
    CHECK(
        std::cmp_equal(
            overridden.session.sort->columnIndex, ColumnIndex(overridden.loaded.table.Layout().Columns(), "level")
        )
    );
    CHECK(overridden.session.sort->direction == loglib::SortDirection::Ascending);
    CHECK(overridden.session.configuration.view.sort.direction == loglib::SortDirection::Ascending);
}

TEST_CASE("session precedence: column flags replace configuration visibility", "[cli][session]")
{
    loglib::LogConfiguration configuration = DetectedConfiguration();
    for (loglib::Column &column : configuration.columns)
    {
        column.visible = column.header != "service";
    }
    const auto path = WriteConfig("columns.json", configuration, loglib::SaveScope::Full);

    const Resolved fromConfig = Resolve({"--config", path.string()});
    CHECK(fromConfig.session.visibleColumns.size() == configuration.columns.size() - 1);

    const Resolved all = Resolve({"--config", path.string(), "--all-columns"});
    CHECK(all.session.visibleColumns.size() == configuration.columns.size());
    for (const loglib::Column &column : all.session.configuration.columns)
    {
        CHECK(column.visible);
    }

    const Resolved picked = Resolve({"--config", path.string(), "--columns", "msg,level"});
    REQUIRE(picked.session.visibleColumns.size() == 2);
    const auto &written = picked.session.configuration.columns;
    CHECK(written[0].header == "msg");
    CHECK(written[1].header == "level");
    CHECK(written[0].visible);
    CHECK(written[1].visible);
    for (std::size_t i = 2; i < written.size(); ++i)
    {
        CHECK_FALSE(written[i].visible);
    }
}

TEST_CASE("session precedence: --config discards the embedded source", "[cli][session]")
{
    loglib::LogConfiguration configuration = DetectedConfiguration();
    loglib::SourceDescriptor source;
    loglib::AppendLocator(source, "C:/elsewhere/other.jsonl");
    configuration.source = std::move(source);
    const auto path = WriteConfig("source.json", configuration, loglib::SaveScope::Full);

    const Resolved resolved = Resolve({"--config", path.string()});
    CHECK_FALSE(resolved.session.configuration.source.has_value());
    CHECK(resolved.loaded.table.RowCount() == 4);
}

TEST_CASE("slp query --config failures map to exit 3", "[cli][session][e2e]")
{
    const auto missing = (ScratchRoot() / "missing_config.json").string();
    const auto result =
        RunSlp({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--config", missing, WriteLog().string()});
    INFO("stderr:\n" << result.err);
    CHECK(result.exitCode == 3);
    CHECK(result.err.contains("missing_config.json"));

    const auto malformed = ScratchRoot() / "malformed.json";
    {
        std::ofstream output(malformed, std::ios::binary | std::ios::trunc);
        output << "{ not json";
    }
    const auto parse = RunSlp(
        {"query",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "--config",
         malformed.string(),
         WriteLog().string()}
    );
    INFO("stderr:\n" << parse.err);
    CHECK(parse.exitCode == 3);
    CHECK(parse.err.starts_with("slp: "));
}

TEST_CASE("slp query --config precedence over a bundle and under flags", "[cli][session][e2e]")
{
    loglib::LogConfiguration bundled = DetectedConfiguration();
    bundled.view.expression = Query("level:error");
    const auto bundlePath = ScratchRoot() / "precedence.slvbundle";
    {
        const loglib::LoadResult loaded = loglib::LoadFile(WriteLog());
        REQUIRE(loaded.errors.empty());
        loglib::WriteSessionBundle(loaded.table, bundled, bundlePath);
    }

    loglib::LogConfiguration overlay = DetectedConfiguration();
    overlay.view.expression = Query("level:info");
    const auto configPath = WriteConfig("precedence.json", overlay, loglib::SaveScope::Full);

    const std::vector<std::string> base = {"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--count"};
    auto run = [&](std::vector<std::string> extra) {
        std::vector<std::string> args = base;
        args.insert(args.end(), extra.begin(), extra.end());
        args.push_back(bundlePath.string());
        return RunSlp(args);
    };

    const auto bundleOnly = run({});
    INFO(bundleOnly.err);
    CHECK(bundleOnly.out == "2\n");

    const auto withConfig = run({"--config", configPath.string()});
    INFO(withConfig.err);
    CHECK(withConfig.out == "1\n");

    const auto withFlag = run({"--config", configPath.string(), "--filter", "level:warn"});
    INFO(withFlag.err);
    CHECK(withFlag.out == "1\n");
}

TEST_CASE("slp query --save-session writes the effective configuration", "[cli][session][e2e]")
{
    const auto &log = WriteLog();
    const auto sessionPath = ScratchRoot() / "saved_session.json";
    std::filesystem::remove(sessionPath);

    const std::vector<std::string> args = {
        "query",
        "--tz",
        "UTC",
        "--template-dir",
        EmptyTemplates(),
        "--filter",
        "level:error",
        "--sort",
        "msg:desc",
        "--columns",
        "msg,level",
        "-t",
        "jsonl",
        log.string()
    };
    const auto plain = RunSlp(args);
    REQUIRE(plain.exitCode == 0);

    std::vector<std::string> withSave = args;
    withSave.insert(withSave.begin() + 1, {"--save-session", sessionPath.string()});
    const auto saved = RunSlp(withSave);
    INFO(saved.err);
    CHECK(saved.exitCode == plain.exitCode);
    CHECK(saved.out == plain.out);
    CHECK(saved.err == plain.err);

    const loglib::LogConfiguration written = loglib::LoadConfiguration(sessionPath);
    REQUIRE_FALSE(written.view.sort.columnKeys.empty());
    CHECK(written.view.sort.columnKeys == std::vector<std::string>{"msg"});
    CHECK(written.view.sort.direction == loglib::SortDirection::Descending);
    REQUIRE(written.columns.size() >= 2);
    CHECK(written.columns[0].header == "msg");
    CHECK(written.columns[1].header == "level");
    CHECK(written.columns[0].visible);
    CHECK_FALSE(written.columns.back().visible);

    REQUIRE(written.source.has_value());
    REQUIRE(written.source->locators.size() == 1);
    const std::filesystem::path locator = written.source->locators[0].path;
    CHECK(locator.is_absolute());
    CHECK(locator.filename() == log.filename());
    CHECK(written.source->format.format == loglib::LogFormat::Json);

    // The saved session reproduces the filtered row set.
    const auto replay = RunSlp(
        {"query",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "--config",
         sessionPath.string(),
         "-t",
         "jsonl",
         log.string()}
    );
    INFO(replay.err);
    CHECK(replay.exitCode == 0);
    CHECK(replay.out.contains("bravo"));
    CHECK(!replay.out.contains("alpha"));
    CHECK(replay.out.find("delta") < replay.out.find("bravo"));
}

TEST_CASE("slp query --save-columns omits session state", "[cli][session][e2e]")
{
    const auto &log = WriteLog();
    const auto columnsPath = ScratchRoot() / "saved_columns.json";
    std::filesystem::remove(columnsPath);

    loglib::LogConfiguration configuration = DetectedConfiguration();
    loglib::HighlightRule rule;
    rule.name = "errors";
    rule.condition.columnKeys = {"level"};
    rule.condition.test = loglib::EnumerationCondition{.values = {"Error"}};
    rule.style.backgroundIndex = 1;
    configuration.view.highlightRules.push_back(rule);
    const auto configPath = WriteConfig("with_rules.json", configuration, loglib::SaveScope::Full);

    const auto result = RunSlp(
        {"query",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "--config",
         configPath.string(),
         "--filter",
         "level:error",
         "--save-columns",
         columnsPath.string(),
         "--count",
         log.string()}
    );
    INFO(result.err);
    REQUIRE(result.exitCode == 0);
    CHECK(result.out == "2\n");

    const loglib::LogConfiguration written = loglib::LoadConfiguration(columnsPath);
    CHECK(written.columns.size() == configuration.columns.size());
    CHECK(written.view.highlightRules.empty());
    CHECK(written.view.expression == loglib::FilterExpression{});
    CHECK(written.view.sort.columnKeys.empty());
    CHECK_FALSE(written.source.has_value());
}

TEST_CASE("slp query applies the session of a live source to the files it is given", "[cli][session][e2e]")
{
    loglib::LogConfiguration configuration = DetectedConfiguration();
    configuration.view.expression = Query("level:error");
    SECTION("a followed file")
    {
        configuration.source = loglib::SourceDescriptor{
            .locators = {{.path = "/gone/app.log", .key = "/gone/app.log"}},
            .follow = true,
        };
    }
    SECTION("a network stream")
    {
        configuration.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::NetworkStream,
            .locators = {{.path = "tcp+tls://127.0.0.1:5514", .key = "tcp+tls://127.0.0.1:5514"}},
            .listener = loglib::ListenerSettings{.detectFormat = true, .tls = loglib::ListenerTls{}},
        };
    }
    const auto configPath = WriteConfig("live_source.json", configuration, loglib::SaveScope::Full);

    const auto result = RunSlp({
        "query",
        "--tz",
        "UTC",
        "--template-dir",
        EmptyTemplates(),
        "--config",
        configPath.string(),
        "--count",
        WriteLog().string(),
    });
    INFO(result.err);
    REQUIRE(result.exitCode == 0);
    CHECK(result.out == "2\n");
}

TEST_CASE("slp query save flags report write failure as exit 5", "[cli][session][e2e]")
{
    const auto blocker = ScratchRoot() / "blocker";
    std::filesystem::remove_all(blocker);
    std::filesystem::create_directories(blocker);

    const auto result = RunSlp(
        {"query",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "--save-session",
         (blocker / "missing_dir" / "session.json").string(),
         "--count",
         WriteLog().string()}
    );
    INFO(result.err);
    CHECK(result.exitCode == 5);
    CHECK(result.err.contains("session.json"));
}

TEST_CASE("slp query --save-session records the compressed primary path only", "[cli][session][e2e]")
{
    const auto root = ScratchRoot() / "rotation";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    {
        std::ofstream primary(root / "app.log", std::ios::binary);
        primary << FOUR_ROWS;
        std::ofstream sibling(root / "app.log.1", std::ios::binary);
        sibling << FOUR_ROWS;
    }
    const auto sessionPath = root / "session.json";

    const auto result = RunSlp(
        {"query",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "--count",
         "--save-session",
         sessionPath.string(),
         (root / "app.log").string()}
    );
    INFO(result.err);
    REQUIRE(result.exitCode == 0);
    CHECK(result.out == "8\n");

    const loglib::LogConfiguration manager = loglib::LoadConfiguration(sessionPath);
    REQUIRE(manager.source.has_value());
    const auto &locators = manager.source->locators;
    REQUIRE(locators.size() == 1);
    CHECK(std::filesystem::path(locators[0].path).filename() == "app.log");
    CHECK(manager.source->followRotationSiblings);
}

TEST_CASE("slp query --save-session omits stdin from source", "[cli][session][e2e]")
{
    const auto sessionPath = ScratchRoot() / "stdin_session.json";
    std::filesystem::remove(sessionPath);
    const auto result = slp::test::RunSlpWithStdin(
        {"query",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "--count",
         "--save-session",
         sessionPath.string(),
         "-"},
        FOUR_ROWS
    );
    INFO(result.err);
    REQUIRE(result.exitCode == 0);
    CHECK(result.out == "4\n");

    const loglib::LogConfiguration manager = loglib::LoadConfiguration(sessionPath);
    CHECK_FALSE(manager.source.has_value());
}

TEST_CASE("slp stats honors a configuration expression", "[cli][session][e2e]")
{
    loglib::LogConfiguration configuration = DetectedConfiguration();
    configuration.view.expression = Query("level:error");
    // `stats` has no `--config` flag; the bundle feeds it the configuration.
    const auto bundlePath = ScratchRoot() / "stats.slvbundle";
    {
        const loglib::LoadResult loaded = loglib::LoadFile(WriteLog());
        loglib::WriteSessionBundle(loaded.table, configuration, bundlePath);
    }

    const auto result = RunSlp(
        {"stats", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--output-format", "json", bundlePath.string()}
    );
    INFO(result.err);
    REQUIRE(result.exitCode == 0);
    CHECK(result.out.contains("\"total\": 2"));
}

namespace
{

[[nodiscard]] std::string WriteConfigText(const std::string &name, const std::string &text)
{
    const auto path = ScratchRoot() / name;
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << text;
    output.close();
    REQUIRE(output.good());
    return path.string();
}

/** @brief Columns JSON with an `any` column `msg` and the given filter expression. */
[[nodiscard]] std::string ConfigWithExpression(const std::string &expression)
{
    return R"({"version":1,"columns":[{"header":"msg","keys":["msg"],"printFormat":"{}","type":"any"}],)"
           R"("view":{"expression":)" +
           expression + "}}";
}

[[nodiscard]] std::string NotChain(int depth, const std::string &leaf)
{
    std::string text;
    for (int i = 0; i < depth; ++i)
    {
        text += R"({"kind":"not","child":)";
    }
    return text + leaf + std::string(static_cast<std::size_t>(depth), '}');
}

} // namespace

TEST_CASE("slp query --config ignores the filters that are switched off", "[cli][session][e2e]")
{
    const auto logPath = ScratchRoot() / "disabled_filters.jsonl";
    {
        std::ofstream output(logPath, std::ios::binary | std::ios::trunc);
        output << "{\"msg\":\"one\"}\n{\"msg\":\"two\"}\n";
    }
    const std::string config = WriteConfigText(
        "disabled_filters.json",
        R"({"version":1,"columns":[{"header":"msg","keys":["msg"]}],"view":{"disabledFilters":)"
        R"([{"kind":"leaf","condition":{"kind":"text","columnKeys":["msg"],"match":"exactly","pattern":"one"}}]}})"
    );
    const auto shown = RunSlp({"query", "--config", config, logPath.string()});
    CHECK(shown.exitCode == 0);
    CHECK(shown.out.contains("one"));
    CHECK(shown.out.contains("two"));
}

TEST_CASE("slp query --config parses a configured time column", "[cli][session][e2e]")
{
    const auto logPath = ScratchRoot() / "configured_time.jsonl";
    {
        std::ofstream output(logPath, std::ios::binary | std::ios::trunc);
        output << "{\"when\":\"12-03-2024 10:00:00\"}\n{\"when\":\"13-03-2024 11:30:00\"}\n";
    }
    const std::string config = WriteConfigText(
        "configured_time.json",
        R"({"version":1,"columns":[{"header":"when","keys":["when"],"printFormat":"%F %T","type":"time",)"
        R"("parseFormats":["%d-%m-%Y %T"]}]})"
    );

    const auto shown = RunSlp({
        "query",
        "--tz",
        "UTC",
        "--template-dir",
        EmptyTemplates(),
        "--config",
        config,
        "-t",
        "csv",
        "--no-header",
        logPath.string(),
    });
    INFO(shown.err);
    REQUIRE(shown.exitCode == 0);
    CHECK(shown.out == "2024-03-12 10:00:00.000\n2024-03-13 11:30:00.000\n");

    const auto filtered = RunSlp({
        "query",
        "--tz",
        "UTC",
        "--template-dir",
        EmptyTemplates(),
        "--config",
        config,
        "--count",
        "--filter",
        "when>=2024-03-13T00:00:00Z",
        logPath.string(),
    });
    INFO(filtered.err);
    REQUIRE(filtered.exitCode == 0);
    CHECK(filtered.out == "1\n");
}

TEST_CASE("slp query --config keeps a JSON object whole for a string column", "[cli][session][e2e]")
{
    const auto logPath = ScratchRoot() / "nested_source.jsonl";
    {
        std::ofstream output(logPath, std::ios::binary | std::ios::trunc);
        output << "{\"source\":{\"file\":\"main.go\",\"line\":42}}\n";
    }
    const std::string config = WriteConfigText(
        "string_source.json", R"({"version":1,"columns":[{"header":"source","keys":["source"],"type":"string"}]})"
    );

    const auto whole =
        RunSlp({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--config", config, logPath.string()});
    INFO(whole.err);
    REQUIRE(whole.exitCode == 0);
    CHECK(whole.out.contains(R"("source":"{\"file\":\"main.go\",\"line\":42}")"));
    CHECK_FALSE(whole.out.contains("source.file"));

    const auto flat = RunSlp({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), logPath.string()});
    INFO(flat.err);
    REQUIRE(flat.exitCode == 0);
    CHECK(flat.out == "{\"source.file\":\"main.go\",\"source.line\":42}\n");
}

TEST_CASE("slp query --config rejects a configuration filter on an unknown column", "[cli][session][e2e]")
{
    const std::string config = WriteConfigText(
        "unknown_column_filter.json",
        ConfigWithExpression(
            R"({"kind":"leaf","condition":{"kind":"text","columnKeys":["missing"],"match":"contains","pattern":"x"}})"
        )
    );
    const auto result =
        RunSlp({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--config", config, WriteLog().string()});
    INFO(result.err);
    CHECK(result.exitCode == 2);
    CHECK(result.err.contains("configuration filter: unknown column 'missing'"));
}

TEST_CASE("slp query --config handles deep filter trees", "[cli][session][e2e][nesting]")
{
    const std::string leaf =
        R"({"kind":"leaf","condition":{"kind":"text","columnKeys":["msg"],"match":"contains","pattern":"alpha"}})";

    const std::string deep = WriteConfigText("deep_filter.json", ConfigWithExpression(NotChain(250, leaf)));
    const auto accepted = RunSlp(
        {"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--config", deep, "--count", WriteLog().string()}
    );
    INFO(accepted.err);
    CHECK(accepted.exitCode == 0);
    CHECK(accepted.out == "1\n");

    const std::string tooDeep = WriteConfigText("too_deep_filter.json", ConfigWithExpression(NotChain(100000, leaf)));
    const auto rejected =
        RunSlp({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--config", tooDeep, WriteLog().string()});
    INFO(rejected.err.substr(0, 200));
    CHECK(rejected.exitCode == 3);
}

TEST_CASE("slp query never saves a session over a source", "[cli][session][e2e]")
{
    const auto log = ScratchRoot() / "source_and_target.jsonl";
    const std::string rows = "{\"level\":\"info\"}\n";
    test_common::WriteFile(log, rows);
    // Another spelling of the same path is still the same file.
    const auto sameFile = ScratchRoot() / "." / "source_and_target.jsonl";
    for (const char *flag : {"--save-session", "--save-columns"})
    {
        const auto result = RunSlp(
            {"query", "--template-dir", EmptyTemplates(), "--force", flag, sameFile.string(), "--count", log.string()}
        );
        INFO(result.err);
        CHECK(result.exitCode == 2);
        CHECK(result.err.contains(std::string("'") + flag + "' names the source"));
        CHECK(result.out.empty());
        CHECK(std::filesystem::file_size(log) == rows.size());
    }
}

TEST_CASE("slp query never saves a session over a rotated sibling that it loads", "[cli][session][e2e]")
{
    const test_common::TempDir dir("save_over_sibling");
    const std::string rows = "{\"level\":\"info\"}\n";
    const auto log = dir.Write("app.log", rows);
    const auto sibling = dir.Write("app.log.1", rows);
    std::vector<std::string> args = {"query", "--template-dir", EmptyTemplates(), "--count", "--force"};
    args.insert(args.end(), {"--save-session", sibling.string(), log.string()});

    const auto refused = RunSlp(args);
    INFO(refused.err);
    CHECK(refused.exitCode == 2);
    CHECK(refused.err.contains("names the source"));
    CHECK(test_common::ReadFile(sibling) == rows);

    // Without the rotation history the sibling is a file like any other.
    args.insert(args.begin() + 1, "--no-rotation-history");
    CHECK(RunSlp(args).exitCode == 0);
    CHECK_FALSE(loglib::LoadConfiguration(sibling).columns.empty());
}

TEST_CASE("slp query does not save a session to a device", "[cli][session][e2e]")
{
#ifdef _WIN32
    const std::string device = "NUL";
#else
    const std::string device = "/dev/null";
#endif
    const auto result =
        RunSlp({"query", "--template-dir", EmptyTemplates(), "--force", "--save-session", device, WriteLog().string()});
    INFO(result.err);
    CHECK(result.exitCode == 5);
    CHECK(result.err.contains("is a pipe or a device"));
    CHECK(result.out.empty());
}

TEST_CASE("slp query replaces an existing save file only with --force", "[cli][session][e2e]")
{
    const auto target = ScratchRoot() / "existing_session.json";
    test_common::WriteFile(target, "previous");
    std::vector<std::string> args = {"query", "--template-dir", EmptyTemplates(), "--count"};
    args.insert(args.end(), {"--save-session", target.string(), WriteLog().string()});

    const auto refused = RunSlp(args);
    INFO(refused.err);
    CHECK(refused.exitCode == 5);
    CHECK(refused.err.contains("already exists; pass --force"));
    CHECK(refused.out.empty());
    CHECK(std::filesystem::file_size(target) == std::string_view("previous").size());

    args.insert(args.begin() + 1, "--force");
    CHECK(RunSlp(args).exitCode == 0);
    CHECK_FALSE(loglib::LoadConfiguration(target).columns.empty());

    // Standard input is no file, so it never counts as the file to save to. The other flag has the same rule.
    const std::vector<std::string> piped = {
        "query",
        "--template-dir",
        EmptyTemplates(),
        "--count",
        "--save-columns",
        target.string(),
        "-",
    };
    const auto refusedPiped = slp::test::RunSlpWithStdin(piped, "{\"level\":\"info\"}\n");
    INFO(refusedPiped.err);
    CHECK(refusedPiped.exitCode == 5);
    CHECK(refusedPiped.err.contains("'--save-columns' file"));
}
