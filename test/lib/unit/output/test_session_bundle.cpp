#include <loglib_test/format_specs.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/parse_only.hpp>

#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_bundle_format.hpp>
#include <loglib/core/error.hpp>
#include <loglib/core/internal/path_encoding.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/path_key.hpp>
#include <loglib/input/decompressed_file.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/table/internal/timestamp_backfill.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/compress.hpp>
#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::MessageMatches;

namespace
{

/** The metadata line of a bundle without rows, which parses. */
constexpr const char *VALID_METADATA =
    R"({"__slv_bundle__":{"formatVersion":1,"rowCount":0,"configuration":{"version":1,"columns":[]}}})";

/** A folder private to this process, because test cases run in parallel processes. */
[[nodiscard]] const std::filesystem::path &ScratchRoot()
{
    static const test_common::TempDir ROOT("session_bundle");
    return ROOT.Path();
}

/** A new path in the scratch directory. The directory also removes staging files that a test leaves. */
[[nodiscard]] std::filesystem::path ScratchPath(const std::string &suffix)
{
    static std::atomic<unsigned> counter{0};
    return ScratchRoot() / ("slv-session-bundle-" + std::to_string(++counter) + suffix);
}

[[nodiscard]] LogTable ParseTable(const std::filesystem::path &path)
{
    LoadResult loaded = LoadFile(path);
    REQUIRE(loaded.errors.empty());
    return std::move(loaded.table);
}

/** One table from several JSON Lines files, one source each. */
[[nodiscard]] LogTable ParseTables(const std::vector<std::filesystem::path> &paths)
{
    LogTable table;
    const FormatSpec format = JsonSpec();
    for (const auto &path : paths)
    {
        OpenedFile opened = OpenFileSource(path);
        const ParseOutcome outcome = ParseIntoTable(table, std::move(opened.source), format, ParserOptionsFor(table));
        REQUIRE(outcome.errors.empty());
    }
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);
    return table;
}

[[nodiscard]] OpenedFile DecodeBundle(const std::filesystem::path &path)
{
    return OpenFileSource(path);
}

[[nodiscard]] FilterExpression SingleLeafExpression(FilterCondition rule)
{
    FilterExpression expression;
    expression.node = FilterExpression::Leaf{std::move(rule)};
    return expression;
}

} // namespace

TEST_CASE("A version 1 session bundle holds the documented metadata and typed JSON Lines", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"signed":-7,"unsigned":18446744073709551615,"whole":2.0,"fraction":2.5,"ok":true,"msg":"quote: \" slash: \\ newline:\n"})"
        "\n"
    );

    const LogTable table = ParseTable(source);
    WriteSessionBundle(table, LogConfiguration{.columns = table.Layout().Columns()}, bundle);

    REQUIRE(HasSessionBundleExtension(bundle));
    const auto decoded = DecodeBundle(bundle);
    std::string firstLine;
    {
        const DecompressedFile whole = DecompressedFile::Open(bundle, {});
        std::ifstream stream(whole.EffectivePath(), std::ios::binary);
        REQUIRE(std::getline(stream, firstLine));
    }
    CHECK(firstLine.starts_with(R"({"__slv_bundle__":{"formatVersion":1,"rowCount":1,"configuration":)"));
    CHECK(firstLine.ends_with("}}"));

    const SessionBundleMetadata metadata = ParseSessionBundleMetadata(firstLine);
    CHECK(metadata.formatVersion == 1);
    CHECK(metadata.rowCount == 1);

    const std::string jsonl = test_common::ReadFile(decoded.effectivePath);
    CHECK(jsonl.contains(R"("signed":-7)"));
    CHECK(jsonl.contains(R"("unsigned":18446744073709551615)"));
    CHECK(jsonl.contains(R"("whole":2.0)"));
    CHECK(jsonl.contains(R"("fraction":2.5)"));
    CHECK(jsonl.contains(R"("ok":true)"));
    CHECK(jsonl.contains(R"("msg":"quote: \" slash: \\ newline:\n")"));

    const ParseResult restored = ParsePath(JsonSpec(), decoded.effectivePath);
    REQUIRE(restored.errors.empty());
    REQUIRE(restored.data.Lines().size() == 1);
    const LogLine &row = restored.data.Lines().front();
    CHECK(std::get<std::int64_t>(ValueByName(row, restored.data.Keys(), "signed")) == -7);
    CHECK(std::get<std::uint64_t>(ValueByName(row, restored.data.Keys(), "unsigned")) == UINT64_MAX);
    CHECK(std::get<double>(ValueByName(row, restored.data.Keys(), "whole")) == Catch::Approx(2.0));
    CHECK(std::get<double>(ValueByName(row, restored.data.Keys(), "fraction")) == Catch::Approx(2.5));
    CHECK(std::get<bool>(ValueByName(row, restored.data.Keys(), "ok")));
    CHECK(AsStringView(ValueByName(row, restored.data.Keys(), "msg")) == "quote: \" slash: \\ newline:\n");
}

TEST_CASE("The metadata error of a session bundle names an unknown configuration key", "[session_bundle]")
{
    const std::string metadata =
        R"({"__slv_bundle__":{"formatVersion":1,"rowCount":0,"configuration":{"version":1,"columns":[],"extraKey":1}}})";
    CHECK_THROWS_MATCHES(
        ParseSessionBundleMetadata(metadata), FormatError, MessageMatches(ContainsSubstring("unknown key 'extraKey'"))
    );
}

TEST_CASE(
    "Session bundle metadata keeps the configuration of the investigation and flattens its sources", "[session_bundle]"
)
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"service":"auth","count":4})"
        "\n"
    );
    const LogTable table = ParseTable(source);

    LogConfiguration configuration;
    configuration.columns = {
        {
            .header = "Count renamed",
            .keys = {"count"},
            .printFormat = "%d",
            .type = ColumnType::Integer,
            .parseFormats = {},
            .visible = false,
            .levelMapping = {},
            .autoDetect = false,
        },
        {
            .header = "Service",
            .keys = {"service"},
            .printFormat = {},
            .type = ColumnType::String,
            .parseFormats = {},
            .visible = true,
            .levelMapping = {},
            .autoDetect = false,
        },
    };
    const FilterCondition filter{
        .columnKeys = {"service"},
        .test = TextCondition{.match = TextMatch::Exactly, .pattern = "auth"},
    };
    configuration.view.expression = SingleLeafExpression(filter);
    configuration.view.sort = {.columnKeys = {"service"}, .direction = SortDirection::Descending};
    configuration.source = SourceDescriptor{
        .kind = SourceDescriptor::Kind::NetworkStream,
        .format = {.format = LogFormat::Regex, .regex = {.pattern = "(?<service>.*)"}},
        .locators = {{.path = "tcp://127.0.0.1:9000", .key = "tcp://127.0.0.1:9000"}},
    };
    configuration.view.highlightRules = {
        {
            .name = "Auth",
            .enabled = true,
            .condition =
                {
                    .columnKeys = {"service"},
                    .test = TextCondition{.match = TextMatch::Contains, .pattern = "auth"},
                },
            .style = {.foregroundIndex = 2, .backgroundIndex = 3, .bold = true, .italic = false},
        },
    };

    WriteSessionBundle(table, configuration, bundle);
    auto decoded = DecodeBundle(bundle);
    const LogConfiguration restored = decoded.bundle.value().configuration;

    REQUIRE(restored.columns.size() == 2);
    CHECK(restored.columns[0].header == "Count renamed");
    CHECK(restored.columns[0].keys == std::vector<std::string>{"count"});
    CHECK(restored.columns[0].visible == false);
    CHECK(restored.columns[0].type == ColumnType::Integer);
    CHECK(restored.columns[0].autoDetect == false);
    CHECK(restored.columns[1].header == "Service");
    CHECK(restored.columns[1].keys == std::vector<std::string>{"service"});
    CHECK(restored.columns[1].visible);
    CHECK(restored.view.expression == configuration.view.expression);
    CHECK(restored.view.sort.columnKeys == std::vector<std::string>{"service"});
    CHECK(restored.view.sort.direction == SortDirection::Descending);
    CHECK(restored.view.highlightRules == configuration.view.highlightRules);

    REQUIRE(restored.source.has_value());
    CHECK(restored.source->kind == SourceDescriptor::Kind::File);
    CHECK(restored.source->format.format == LogFormat::Json);
    // The source of a bundle is the bundle itself. Its path is the destination as written, and its key is the one that
    // anchors name.
    REQUIRE(restored.source->locators.size() == 1);
    CHECK(restored.source->locators[0].path == bundle.string());
    CHECK(restored.source->locators[0].key == MakePathKey(bundle));
    CHECK(restored.source->format.regex.pattern.empty());
}

TEST_CASE("A session bundle records a standard input source as a file", "[session_bundle]")
{
    // A standard input stream cannot be opened again, so the bundle names itself as a file source.
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"one"})"
        "\n"
    );
    const LogTable table = ParseTable(source);

    LogConfiguration configuration;
    configuration.source = SourceDescriptor{
        .kind = SourceDescriptor::Kind::Stdin,
        .format = {.format = LogFormat::Logfmt},
        .locators = {{.path = "<stdin>", .key = "<stdin>"}},
    };

    WriteSessionBundle(table, configuration, bundle);
    const auto decoded = DecodeBundle(bundle);
    const LogConfiguration restored = decoded.bundle.value().configuration;

    REQUIRE(restored.source.has_value());
    CHECK(restored.source->kind == SourceDescriptor::Kind::File);
    REQUIRE(restored.source->locators.size() == 1);
    CHECK(restored.source->locators[0].path == bundle.string());
    CHECK(restored.source->locators[0].key == MakePathKey(bundle));
}

TEST_CASE("Anchors in a session bundle are renumbered and detached ones are dropped", "[session_bundle]")
{
    const std::filesystem::path sourceA = ScratchPath(".a.jsonl");
    const std::filesystem::path sourceB = ScratchPath(".b.jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        sourceA,
        R"({"msg":"a0"})"
        "\n"
        R"({"msg":"a1"})"
        "\n"
    );
    test_common::WriteFile(
        sourceB,
        R"({"msg":"b0"})"
        "\n"
    );

    const LogTable table = ParseTables({sourceA, sourceB});

    LogConfiguration configuration{.columns = table.Layout().Columns()};
    configuration.view.anchors = {
        {.pathKey = MakePathKey(sourceA), .lineId = 1, .colorIndex = 1, .note = "second A"},
        {.pathKey = MakePathKey(sourceB), .lineId = 0, .colorIndex = 2, .note = "first B"},
        {.pathKey = MakePathKey("detached.json"), .lineId = 99, .colorIndex = 3, .note = "drop me"},
    };
    WriteSessionBundle(table, configuration, bundle);

    auto decoded = DecodeBundle(bundle);
    const auto anchors = decoded.bundle.value().configuration.view.anchors;
    REQUIRE(anchors.size() == 2);
    CHECK(anchors[0].pathKey == MakePathKey(bundle));
    CHECK(anchors[0].lineId == 1);
    CHECK(anchors[0].note == "second A");
    CHECK(anchors[1].pathKey == MakePathKey(bundle));
    CHECK(anchors[1].lineId == 2);
    CHECK(anchors[1].note == "first B");
}

TEST_CASE("A session bundle matches an anchor to its source however the path is spelled", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"a0"})"
        "\n"
        R"({"msg":"a1"})"
        "\n"
    );
    const LogTable table = ParseTable(source);

    // The key of a roundabout spelling of the same file, as a saved session may hold it.
    const std::string roundabout = MakePathKey(source.parent_path() / "." / source.filename());

    LogConfiguration configuration{.columns = table.Layout().Columns()};
    configuration.view.anchors = {
        {.pathKey = roundabout, .lineId = 0, .colorIndex = 1, .note = "kept"},
        {.pathKey = roundabout, .lineId = 1, .colorIndex = 2, .note = "also kept"},
        {.pathKey = "not/a/key", .lineId = 0, .colorIndex = 3, .note = "other file - drop"},
    };
    WriteSessionBundle(table, configuration, bundle);

    auto decoded = DecodeBundle(bundle);
    const auto anchors = decoded.bundle.value().configuration.view.anchors;
    REQUIRE(anchors.size() == 2);
    // Anchors flatten to the path key of the bundle, which is the key of its embedded source.
    const std::string bundleKey = MakePathKey(bundle);
    CHECK(anchors[0].pathKey == bundleKey);
    CHECK(anchors[0].lineId == 0);
    CHECK(anchors[0].note == "kept");
    CHECK(anchors[1].pathKey == bundleKey);
    CHECK(anchors[1].lineId == 1);
    CHECK(anchors[1].note == "also kept");
}

TEST_CASE("A session bundle drops an anchor that matches more than one flattened row", "[session_bundle]")
{
    // The same file loaded twice gives two rows with the same path key and line id.
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"a0"})"
        "\n"
    );

    const LogTable table = ParseTables({source, source});

    LogConfiguration configuration{.columns = table.Layout().Columns()};
    configuration.view.anchors = {
        {.pathKey = MakePathKey(source), .lineId = 0, .colorIndex = 1, .note = "ambiguous - drop me"},
    };
    WriteSessionBundle(table, configuration, bundle);

    auto decoded = DecodeBundle(bundle);
    const auto anchors = decoded.bundle.value().configuration.view.anchors;
    CHECK(anchors.empty());
}

TEST_CASE("A session bundle drops an anchor with an empty path key", "[session_bundle]")
{
    // An empty path key cannot identify a source row.
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"a0"})"
        "\n"
        R"({"msg":"a1"})"
        "\n"
    );
    const LogTable table = ParseTable(source);

    LogConfiguration configuration{.columns = table.Layout().Columns()};
    configuration.view.anchors = {
        {.pathKey = "", .lineId = 0, .colorIndex = 1, .note = "empty key - drop"},
        {.pathKey = "", .lineId = 1, .colorIndex = 2, .note = "empty key - drop"},
    };

    WriteSessionBundle(table, configuration, bundle);

    auto decoded = DecodeBundle(bundle);
    const auto anchors = decoded.bundle.value().configuration.view.anchors;
    CHECK(anchors.empty());
}

TEST_CASE("A session bundle can be written to a path with characters outside ASCII", "[session_bundle]")
{
    // Non-ASCII destinations must survive writing and reopening.
    const std::filesystem::path source = ScratchPath(".jsonl");
    test_common::WriteFile(
        source,
        R"({"msg":"row"})"
        "\n"
    );
    const LogTable table = ParseTable(source);

    static std::atomic<unsigned> counter{0};
    // Use explicit UTF-8 bytes to avoid compiler charset dependence.
    const std::string utf8Filename = "slv-bundle-"
                                     "\xC5\xBE"     // U+017E z-with-caron
                                     "\xC3\xA9"     // U+00E9 e-acute
                                     "\xE6\x97\xA5" // U+65E5 CJK "day"
                                     "-" +
                                     std::to_string(++counter) + ".slvbundle";
    // Avoid Windows active-code-page conversion.
    const std::filesystem::path bundlePath = ScratchRoot() / loglib::internal::Utf8ToPath(utf8Filename);
    std::error_code cleanupError;
    std::filesystem::remove(bundlePath, cleanupError);
    try
    {
        WriteSessionBundle(table, LogConfiguration{.columns = table.Layout().Columns()}, bundlePath);
        REQUIRE(std::filesystem::exists(bundlePath));
        CHECK(HasSessionBundleExtension(bundlePath));

        const auto metadata = DecodeBundle(bundlePath).bundle.value();
        CHECK(metadata.rowCount == 1);
    }
    catch (...)
    {
        std::filesystem::remove(bundlePath, cleanupError);
        throw;
    }
    std::filesystem::remove(bundlePath, cleanupError);
}

TEST_CASE(
    "A session bundle cancelled before the write keeps the destination and leaves no temporary file", "[session_bundle]"
)
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"row"})"
        "\n"
    );
    test_common::WriteFile(bundle, "existing destination");
    const LogTable table = ParseTable(source);

    StopSource stop;
    stop.RequestStop();
    SessionBundleWriteOptions options;
    options.stopToken = stop.GetToken();
    CHECK_THROWS_AS(
        WriteSessionBundle(table, LogConfiguration{.columns = table.Layout().Columns()}, bundle, options),
        OperationCancelled
    );
    CHECK(test_common::ReadFile(bundle) == "existing destination");
    CHECK_FALSE(test_common::HasTempSiblings(bundle));
}

TEST_CASE(
    "A session bundle cancelled from its progress report keeps the destination and removes the temporary file",
    "[session_bundle]"
)
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    std::string rows;
    rows.reserve(70'000);
    for (std::size_t i = 0; i < 4097; ++i)
    {
        rows += "{\"i\":" + std::to_string(i) + "}\n";
    }
    test_common::WriteFile(source, rows);
    test_common::WriteFile(bundle, "existing destination");
    const LogTable table = ParseTable(source);

    StopSource stop;
    SessionBundleWriteOptions options;
    options.stopToken = stop.GetToken();
    options.progress = [&stop](std::uint64_t written, std::uint64_t) {
        if (written == 4096)
        {
            stop.RequestStop();
        }
    };
    CHECK_THROWS_AS(
        WriteSessionBundle(table, LogConfiguration{.columns = table.Layout().Columns()}, bundle, options),
        OperationCancelled
    );
    CHECK(test_common::ReadFile(bundle) == "existing destination");
    CHECK_FALSE(test_common::HasTempSiblings(bundle));
}

TEST_CASE("A session bundle that several threads compress in parts reads back complete", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    std::string rows;
    std::size_t rowCount = 0;
    // More than two parts of 1 MiB.
    while (rows.size() < 2'500'000)
    {
        rows += R"({"i":)" + std::to_string(rowCount) + R"(,"msg":"request )" + std::to_string(rowCount * 7919) +
                " done\"}\n";
        ++rowCount;
    }
    test_common::WriteFile(source, rows);
    const LogTable table = ParseTable(source);

    // The levels stand for the different settings of the compressor.
    for (const int level : {3, 16, 22})
    {
        CAPTURE(level);
        const std::filesystem::path bundle = ScratchPath(".slvbundle");
        SessionBundleWriteOptions options;
        options.compressionLevel = level;
        options.totalWorkers = 3;
        WriteSessionBundle(table, LogConfiguration{.columns = table.Layout().Columns()}, bundle, options);

        const OpenedFile opened = DecodeBundle(bundle);
        CHECK(opened.bundle.value().rowCount == rowCount);
        CHECK(test_common::ReadFile(opened.effectivePath) == rows);
    }
}

TEST_CASE("A successful session bundle write replaces the destination in one step", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"replacement"})"
        "\n"
    );
    test_common::WriteFile(bundle, "old destination");
    const LogTable table = ParseTable(source);

    WriteSessionBundle(table, LogConfiguration{.columns = table.Layout().Columns()}, bundle);

    CHECK(test_common::ReadFile(bundle) != "old destination");
    CHECK(HasSessionBundleExtension(bundle));
    CHECK_FALSE(test_common::HasTempSiblings(bundle));
    auto decoded = DecodeBundle(bundle);
    CHECK(decoded.bundle.value().rowCount == 1);
}

TEST_CASE("The session bundle writer leaves other temporary files in the folder alone", "[session_bundle]")
{
    // Other temporary files in the folder are not the writer's to remove.
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"only"})"
        "\n"
    );

    // Plant a decoy that resembles, but is not, a staging file.
    const std::filesystem::path decoy = std::filesystem::path(bundle.string() + ".manual-decoy.tmp");
    constexpr std::string_view DECOY_CONTENTS = "manual-decoy-must-survive-write";
    test_common::WriteFile(decoy, DECOY_CONTENTS);

    const LogTable table = ParseTable(source);
    WriteSessionBundle(table, LogConfiguration{.columns = table.Layout().Columns()}, bundle);

    CHECK(HasSessionBundleExtension(bundle));
    REQUIRE(std::filesystem::exists(decoy));
    CHECK(test_common::ReadFile(decoy) == std::string(DECOY_CONTENTS));

    // The extra file goes before the fixture cleans up.
    std::error_code cleanupError;
    std::filesystem::remove(decoy, cleanupError);
}

TEST_CASE("Session bundle metadata rejects a wrong format version and too many rows", "[session_bundle]")
{
    // Each case breaks one thing in an envelope that parses, so the message shows which check refused it.
    const std::string valid = VALID_METADATA;
    REQUIRE_NOTHROW(ParseSessionBundleMetadata(valid));

    const auto broken = [&](std::string_view part, std::string_view replacement) {
        std::string text = valid;
        const std::size_t at = text.find(part);
        REQUIRE(at != std::string::npos);
        text.replace(at, part.size(), replacement);
        return text;
    };
    const auto refusedWith = [](const std::string &text, const std::string &message) {
        INFO("metadata: " << text);
        CHECK_THROWS_MATCHES(ParseSessionBundleMetadata(text), FormatError, MessageMatches(ContainsSubstring(message)));
    };

    refusedWith("not json", "Session bundle metadata is malformed");
    refusedWith("{}", "envelope is missing");
    refusedWith(broken(R"("formatVersion":1)", R"("formatVersion":0)"), "Unsupported session bundle format version");
    refusedWith(broken(R"("formatVersion":1)", R"("formatVersion":2)"), "Unsupported session bundle format version");
    refusedWith(
        broken(R"("rowCount":0)", R"("rowCount":)" + std::to_string(SESSION_BUNDLE_MAX_ROWS + 1)), "row count exceeds"
    );
    refusedWith(broken(R"("version":1)", R"("version":2)"), "configuration has version");

    LogConfiguration configuration;
    configuration.source = SourceDescriptor{.locators = {{.path = "app.log", .key = ""}}};
    refusedWith(SerializeSessionBundleMetadata(0, configuration), "the locator 'app.log' has an empty key.");
}

TEST_CASE("HasSessionBundleExtension is the one rule for what a bundle is", "[session_bundle]")
{
    CHECK(HasSessionBundleExtension("session.slvbundle"));
    CHECK(HasSessionBundleExtension("dir/SESSION.SLVBundle"));
    CHECK_FALSE(HasSessionBundleExtension("session.zst"));
    CHECK_FALSE(HasSessionBundleExtension("session.jsonl"));
    CHECK_FALSE(HasSessionBundleExtension("slvbundle"));
    CHECK_FALSE(HasSessionBundleExtension("session.slvbundle.gz"));
}

TEST_CASE("A session bundle keeps the values of an ISO 8601 time column", "[session_bundle]")
{
    // Normalized UTC timestamps must remain typed after reopening.
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"ts":"2025-04-25T12:34:56.123456","msg":"row0"})"
        "\n"
        R"({"ts":"2025-04-25T12:34:57.789012","msg":"row1"})"
        "\n"
    );

    const LogTable table = ParseTable(source);
    // Confirm the source table contains typed timestamps.
    REQUIRE(table.Data().Lines().size() == 2);
    const TimeStamp originalRow0 = std::get<TimeStamp>(ValueByName(table.Data().Lines()[0], table.Data().Keys(), "ts"));
    const TimeStamp originalRow1 = std::get<TimeStamp>(ValueByName(table.Data().Lines()[1], table.Data().Keys(), "ts"));

    WriteSessionBundle(table, LogConfiguration{.columns = table.Layout().Columns()}, bundle);

    const auto decoded = DecodeBundle(bundle);
    const std::string jsonl = test_common::ReadFile(decoded.effectivePath);
    // Confirm the normalized on-disk UTC form.
    CHECK(jsonl.contains(R"("ts":"2025-04-25T12:34:56.123456Z")"));

    const LogTable reloaded = ParseTable(decoded.effectivePath);
    REQUIRE(reloaded.Data().Lines().size() == 2);
    CHECK(std::get<TimeStamp>(ValueByName(reloaded.Data().Lines()[0], reloaded.Data().Keys(), "ts")) == originalRow0);
    CHECK(std::get<TimeStamp>(ValueByName(reloaded.Data().Lines()[1], reloaded.Data().Keys(), "ts")) == originalRow1);
}

TEST_CASE("A session bundle puts its own time format before the ones of the configuration", "[session_bundle]")
{
    // Embedded Time columns must parse the normalized bundle format.
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"ts":"25/04/2025 12:34:56","msg":"row"})"
        "\n"
    );
    const LogTable table = ParseTable(source);

    LogConfiguration configuration{.columns = table.Layout().Columns()};
    // Use a custom source format with auto-detection disabled.
    for (auto &column : configuration.columns)
    {
        if (column.keys.size() == 1 && column.keys.front() == "ts")
        {
            column.type = ColumnType::Time;
            column.parseFormats = {"%d/%m/%Y %H:%M:%S"};
            column.autoDetect = false;
        }
    }

    WriteSessionBundle(table, configuration, bundle);
    auto decoded = DecodeBundle(bundle);
    const LogConfiguration restored = decoded.bundle.value().configuration;

    const auto tsColumn = std::ranges::find_if(restored.columns, [](const Column &column) {
        return column.keys.size() == 1 && column.keys.front() == "ts";
    });
    REQUIRE(tsColumn != restored.columns.end());
    CHECK(tsColumn->type == ColumnType::Time);
    REQUIRE(tsColumn->parseFormats.size() >= 2);
    // Keep the fast ISO parser first.
    CHECK(tsColumn->parseFormats.front() == "%FT%T");
    CHECK(std::ranges::find(tsColumn->parseFormats, std::string("%d/%m/%Y %H:%M:%S")) != tsColumn->parseFormats.end());
}

TEST_CASE("A bundle whose metadata line is over the reader limit is a format error", "[session_bundle]")
{
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    constexpr std::size_t LIMIT = std::size_t{64} << 20U;
    test_common::WriteFile(
        bundle, test_common::Compress(test_common::Codec::Zstd, std::string(LIMIT + 1, 'x') + "\n", 1)
    );
    CHECK_THROWS_MATCHES(
        OpenFileSource(bundle),
        FormatError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring(std::to_string(LIMIT) + "-byte limit"))
    );
}

TEST_CASE("A bundle without a complete metadata line is a format error", "[session_bundle]")
{
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(bundle, test_common::Compress(test_common::Codec::Zstd, VALID_METADATA, 1));
    CHECK_THROWS_MATCHES(
        OpenFileSource(bundle), FormatError, MessageMatches(ContainsSubstring("no metadata line terminator"))
    );
}

TEST_CASE("The rows of a loaded bundle have the line ids of a plain file with the same rows", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(source, "{\"n\":1}\n{\"n\":2}\n{\"n\":3}\n");

    const LoadResult plain = LoadFile(source);
    WriteSessionBundle(plain.table, LogConfiguration{.columns = plain.table.Layout().Columns()}, bundle);
    const LoadResult loaded = LoadFile(bundle);

    REQUIRE(loaded.table.RowCount() == plain.table.RowCount());
    for (std::size_t row = 0; row < plain.table.RowCount(); ++row)
    {
        CHECK(loaded.table.Data().Lines()[row].LineId() == plain.table.Data().Lines()[row].LineId());
    }
}

TEST_CASE("WriteSessionBundle with a row list writes exactly those rows in that order", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    std::string content;
    for (int i = 0; i < 5; ++i)
    {
        content += R"({"n":)" + std::to_string(i) + "}\n";
    }
    test_common::WriteFile(source, content);
    const LogTable table = ParseTable(source);
    REQUIRE(table.RowCount() == 5);
    const LogConfiguration configuration{.columns = table.Layout().Columns()};

    SECTION("a list of rows")
    {
        const std::filesystem::path bundle = ScratchPath(".slvbundle");
        const std::vector<std::size_t> rows = {3, 1, 4};
        WriteSessionBundle(table, configuration, rows, bundle);

        const auto decoded = DecodeBundle(bundle);
        CHECK(decoded.bundle.value().rowCount == 3);
        CHECK(test_common::ReadFile(decoded.effectivePath) == "{\"n\":3}\n{\"n\":1}\n{\"n\":4}\n");
        CHECK(table.RowCount() == 5);
    }
    SECTION("an empty list writes no rows")
    {
        const std::filesystem::path bundle = ScratchPath(".slvbundle");
        WriteSessionBundle(table, configuration, std::span<const std::size_t>{}, bundle);

        const auto decoded = DecodeBundle(bundle);
        CHECK(decoded.bundle.value().rowCount == 0);
        CHECK(test_common::ReadFile(decoded.effectivePath).empty());
    }
    SECTION("no list writes every row")
    {
        const std::filesystem::path bundle = ScratchPath(".slvbundle");
        WriteSessionBundle(table, configuration, bundle);

        const auto decoded = DecodeBundle(bundle);
        CHECK(decoded.bundle.value().rowCount == 5);
    }
}

TEST_CASE("Session bundle metadata rejects a very deep filter tree", "[session_bundle]")
{
    // Put the deep tree in place of the one leaf of a document that parses, so only the depth is wrong.
    LogConfiguration configuration;
    configuration.view.expression = SingleLeafExpression(
        {.columnKeys = {"n"}, .test = TextCondition{.match = TextMatch::Contains, .pattern = "1"}}
    );
    std::string json = SerializeSessionBundleMetadata(0, configuration);
    REQUIRE_NOTHROW(ParseSessionBundleMetadata(json));

    const std::size_t begin = json.find(R"({"kind":"leaf")");
    REQUIRE(begin != std::string::npos);
    std::size_t end = begin;
    int open = 0;
    while (end < json.size())
    {
        if (json[end] == '{')
        {
            ++open;
        }
        else if (json[end] == '}')
        {
            --open;
        }
        ++end;
        if (open == 0)
        {
            break;
        }
    }
    const std::string leaf = json.substr(begin, end - begin);

    constexpr int DEPTH = 100000;
    std::string tree;
    for (int i = 0; i < DEPTH; ++i)
    {
        tree += R"({"kind":"not","child":)";
    }
    tree += leaf;
    tree += std::string(DEPTH, '}');
    json.replace(begin, leaf.size(), tree);

    CHECK_THROWS_MATCHES(
        ParseSessionBundleMetadata(json), FormatError, MessageMatches(ContainsSubstring("exceeded_max_recursive_depth"))
    );
}
