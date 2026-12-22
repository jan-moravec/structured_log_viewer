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

/// Returns a directory private to this process, because test cases run
/// in parallel processes.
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

[[nodiscard]] loglib::LogTable ParseTable(const std::filesystem::path &path)
{
    loglib::LoadResult loaded = loglib::LoadFile(path);
    REQUIRE(loaded.errors.empty());
    return std::move(loaded.table);
}

/// Loads several JSON Lines files into one table, one source each.
[[nodiscard]] loglib::LogTable ParseTables(const std::vector<std::filesystem::path> &paths)
{
    loglib::LogTable table;
    const loglib::FormatSpec format = JsonSpec();
    for (const auto &path : paths)
    {
        loglib::OpenedFile opened = loglib::OpenFileSource(path);
        const loglib::ParseOutcome outcome =
            loglib::ParseIntoTable(table, std::move(opened.source), format, loglib::ParserOptionsFor(table));
        REQUIRE(outcome.errors.empty());
    }
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);
    return table;
}

[[nodiscard]] loglib::OpenedFile DecodeBundle(const std::filesystem::path &path)
{
    return loglib::OpenFileSource(path);
}

[[nodiscard]] loglib::FilterExpression SingleLeafExpression(loglib::FilterCondition rule)
{
    loglib::FilterExpression expression;
    expression.node = loglib::FilterExpression::Leaf{std::move(rule)};
    return expression;
}

} // namespace

TEST_CASE("session bundle v1 exports documented metadata and typed normalized JSONL", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"signed":-7,"unsigned":18446744073709551615,"whole":2.0,"fraction":2.5,"ok":true,"msg":"quote: \" slash: \\ newline:\n"})"
        "\n"
    );

    const loglib::LogTable table = ParseTable(source);
    loglib::WriteSessionBundle(table, loglib::LogConfiguration{.columns = table.Layout().Columns()}, bundle);

    REQUIRE(loglib::HasSessionBundleExtension(bundle));
    const auto decoded = DecodeBundle(bundle);
    std::string firstLine;
    {
        const loglib::DecompressedFile whole = loglib::DecompressedFile::Open(bundle, {});
        std::ifstream stream(whole.EffectivePath(), std::ios::binary);
        REQUIRE(std::getline(stream, firstLine));
    }
    CHECK(firstLine.starts_with(R"({"__slv_bundle__":{"formatVersion":1,"rowCount":1,"configuration":)"));
    CHECK(firstLine.ends_with("}}"));

    const loglib::SessionBundleMetadata metadata = loglib::ParseSessionBundleMetadata(firstLine);
    CHECK(metadata.formatVersion == 1);
    CHECK(metadata.rowCount == 1);

    const std::string jsonl = test_common::ReadFile(decoded.effectivePath);
    CHECK(jsonl.contains(R"("signed":-7)"));
    CHECK(jsonl.contains(R"("unsigned":18446744073709551615)"));
    CHECK(jsonl.contains(R"("whole":2.0)"));
    CHECK(jsonl.contains(R"("fraction":2.5)"));
    CHECK(jsonl.contains(R"("ok":true)"));
    CHECK(jsonl.contains(R"("msg":"quote: \" slash: \\ newline:\n")"));

    const loglib_test::ParseResult restored = ParsePath(JsonSpec(), decoded.effectivePath);
    REQUIRE(restored.errors.empty());
    REQUIRE(restored.data.Lines().size() == 1);
    const loglib::LogLine &row = restored.data.Lines().front();
    CHECK(std::get<std::int64_t>(loglib_test::ValueByName(row, restored.data.Keys(), "signed")) == -7);
    CHECK(std::get<std::uint64_t>(loglib_test::ValueByName(row, restored.data.Keys(), "unsigned")) == UINT64_MAX);
    CHECK(std::get<double>(loglib_test::ValueByName(row, restored.data.Keys(), "whole")) == Catch::Approx(2.0));
    CHECK(std::get<double>(loglib_test::ValueByName(row, restored.data.Keys(), "fraction")) == Catch::Approx(2.5));
    CHECK(std::get<bool>(loglib_test::ValueByName(row, restored.data.Keys(), "ok")));
    CHECK(
        loglib::AsStringView(loglib_test::ValueByName(row, restored.data.Keys(), "msg")) ==
        "quote: \" slash: \\ newline:\n"
    );
}

TEST_CASE("session bundle metadata names an unknown configuration key", "[session_bundle]")
{
    const std::string metadata =
        R"({"__slv_bundle__":{"formatVersion":1,"rowCount":0,"configuration":{"version":1,"columns":[],"extraKey":1}}})";
    CHECK_THROWS_MATCHES(
        ParseSessionBundleMetadata(metadata), FormatError, MessageMatches(ContainsSubstring("unknown key 'extraKey'"))
    );
}

TEST_CASE("session bundle metadata preserves investigation configuration and flattens source", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"service":"auth","count":4})"
        "\n"
    );
    const loglib::LogTable table = ParseTable(source);

    loglib::LogConfiguration configuration;
    configuration.columns = {
        {
            .header = "Count renamed",
            .keys = {"count"},
            .printFormat = "%d",
            .type = loglib::ColumnType::Integer,
            .parseFormats = {},
            .visible = false,
            .levelMapping = {},
            .autoDetect = false,
        },
        {
            .header = "Service",
            .keys = {"service"},
            .printFormat = {},
            .type = loglib::ColumnType::String,
            .parseFormats = {},
            .visible = true,
            .levelMapping = {},
            .autoDetect = false,
        },
    };
    const loglib::FilterCondition filter{
        .columnKeys = {"service"},
        .test = loglib::TextCondition{.match = loglib::TextMatch::Exactly, .pattern = "auth"},
    };
    configuration.view.expression = SingleLeafExpression(filter);
    configuration.view.sort = {.columnKeys = {"service"}, .direction = loglib::SortDirection::Descending};
    configuration.source = loglib::SourceDescriptor{
        .kind = loglib::SourceDescriptor::Kind::NetworkStream,
        .format = {.format = loglib::LogFormat::Regex, .regex = {.pattern = "(?<service>.*)"}},
        .locators = {{.path = "tcp://127.0.0.1:9000", .key = "tcp://127.0.0.1:9000"}},
    };
    configuration.view.highlightRules = {
        {
            .name = "Auth",
            .enabled = true,
            .condition =
                {
                    .columnKeys = {"service"},
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "auth"},
                },
            .style = {.foregroundIndex = 2, .backgroundIndex = 3, .bold = true, .italic = false},
        },
    };

    loglib::WriteSessionBundle(table, configuration, bundle);
    auto decoded = DecodeBundle(bundle);
    const loglib::LogConfiguration restored = decoded.bundle.value().configuration;

    REQUIRE(restored.columns.size() == 2);
    CHECK(restored.columns[0].header == "Count renamed");
    CHECK(restored.columns[0].keys == std::vector<std::string>{"count"});
    CHECK(restored.columns[0].visible == false);
    CHECK(restored.columns[0].type == loglib::ColumnType::Integer);
    CHECK(restored.columns[0].autoDetect == false);
    CHECK(restored.columns[1].header == "Service");
    CHECK(restored.columns[1].keys == std::vector<std::string>{"service"});
    CHECK(restored.columns[1].visible);
    CHECK(restored.view.expression == configuration.view.expression);
    CHECK(restored.view.sort.columnKeys == std::vector<std::string>{"service"});
    CHECK(restored.view.sort.direction == loglib::SortDirection::Descending);
    CHECK(restored.view.highlightRules == configuration.view.highlightRules);

    REQUIRE(restored.source.has_value());
    CHECK(restored.source->kind == loglib::SourceDescriptor::Kind::File);
    CHECK(restored.source->format.format == loglib::LogFormat::Json);
    // The embedded source is the bundle itself: its path is the destination as written and its key is the path key
    // that anchors refer to.
    REQUIRE(restored.source->locators.size() == 1);
    CHECK(restored.source->locators[0].path == bundle.string());
    CHECK(restored.source->locators[0].key == loglib::MakePathKey(bundle));
    CHECK(restored.source->format.regex.pattern.empty());
}

TEST_CASE("session bundle rewrites Stdin source kind to File", "[session_bundle]")
{
    // A stdin session's pipe is not reachable after the process
    // exits, so `WriteSessionBundle` must flatten
    // `Source::Kind::Stdin` down to `Kind::File` (pointing at the
    // bundle itself). Without the rewrite, a restored stdin
    // bundle would carry an on-disk "kind":"stdin" that older
    // builds cannot parse and that has no reopen path.
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"one"})"
        "\n"
    );
    const loglib::LogTable table = ParseTable(source);

    loglib::LogConfiguration configuration;
    configuration.source = loglib::SourceDescriptor{
        .kind = loglib::SourceDescriptor::Kind::Stdin,
        .format = {.format = loglib::LogFormat::Logfmt},
        .locators = {{.path = "<stdin>", .key = "<stdin>"}},
    };

    loglib::WriteSessionBundle(table, configuration, bundle);
    const auto decoded = DecodeBundle(bundle);
    const loglib::LogConfiguration restored = decoded.bundle.value().configuration;

    REQUIRE(restored.source.has_value());
    CHECK(restored.source->kind == loglib::SourceDescriptor::Kind::File);
    REQUIRE(restored.source->locators.size() == 1);
    CHECK(restored.source->locators[0].path == bundle.string());
    CHECK(restored.source->locators[0].key == loglib::MakePathKey(bundle));
}

TEST_CASE("session bundle anchors are densely remapped and detached anchors are dropped", "[session_bundle]")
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

    const loglib::LogTable table = ParseTables({sourceA, sourceB});

    loglib::LogConfiguration configuration{.columns = table.Layout().Columns()};
    configuration.view.anchors = {
        {.pathKey = loglib::MakePathKey(sourceA), .lineId = 1, .colorIndex = 1, .note = "second A"},
        {.pathKey = loglib::MakePathKey(sourceB), .lineId = 0, .colorIndex = 2, .note = "first B"},
        {.pathKey = loglib::MakePathKey("detached.json"), .lineId = 99, .colorIndex = 3, .note = "drop me"},
    };
    loglib::WriteSessionBundle(table, configuration, bundle);

    auto decoded = DecodeBundle(bundle);
    const auto anchors = decoded.bundle.value().configuration.view.anchors;
    REQUIRE(anchors.size() == 2);
    CHECK(anchors[0].pathKey == loglib::MakePathKey(bundle));
    CHECK(anchors[0].lineId == 1);
    CHECK(anchors[0].note == "second A");
    CHECK(anchors[1].pathKey == loglib::MakePathKey(bundle));
    CHECK(anchors[1].lineId == 2);
    CHECK(anchors[1].note == "first B");
}

TEST_CASE("session bundle matches anchors to sources by path key whatever the spelling", "[session_bundle]")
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
    const loglib::LogTable table = ParseTable(source);

    // The key of a roundabout spelling of the same file, as a saved session may hold it.
    const std::string roundabout = loglib::MakePathKey(source.parent_path() / "." / source.filename());

    loglib::LogConfiguration configuration{.columns = table.Layout().Columns()};
    configuration.view.anchors = {
        {.pathKey = roundabout, .lineId = 0, .colorIndex = 1, .note = "kept"},
        {.pathKey = roundabout, .lineId = 1, .colorIndex = 2, .note = "also kept"},
        {.pathKey = "not/a/key", .lineId = 0, .colorIndex = 3, .note = "other file - drop"},
    };
    loglib::WriteSessionBundle(table, configuration, bundle);

    auto decoded = DecodeBundle(bundle);
    const auto anchors = decoded.bundle.value().configuration.view.anchors;
    REQUIRE(anchors.size() == 2);
    // Anchors flatten to the path key of the bundle, which is the key of its embedded source.
    const std::string bundleKey = loglib::MakePathKey(bundle);
    CHECK(anchors[0].pathKey == bundleKey);
    CHECK(anchors[0].lineId == 0);
    CHECK(anchors[0].note == "kept");
    CHECK(anchors[1].pathKey == bundleKey);
    CHECK(anchors[1].lineId == 1);
    CHECK(anchors[1].note == "also kept");
}

TEST_CASE("session bundle drops anchors whose `(path key, lineId)` matches multiple flattened rows", "[session_bundle]")
{
    // The same file loaded twice gives two rows with the same `(path key, lineId)`.
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"a0"})"
        "\n"
    );

    const loglib::LogTable table = ParseTables({source, source});

    loglib::LogConfiguration configuration{.columns = table.Layout().Columns()};
    configuration.view.anchors = {
        {.pathKey = loglib::MakePathKey(source), .lineId = 0, .colorIndex = 1, .note = "ambiguous - drop me"},
    };
    loglib::WriteSessionBundle(table, configuration, bundle);

    auto decoded = DecodeBundle(bundle);
    const auto anchors = decoded.bundle.value().configuration.view.anchors;
    CHECK(anchors.empty());
}

TEST_CASE("session bundle drops anchors with an empty path key", "[session_bundle]")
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
    const loglib::LogTable table = ParseTable(source);

    loglib::LogConfiguration configuration{.columns = table.Layout().Columns()};
    configuration.view.anchors = {
        {.pathKey = "", .lineId = 0, .colorIndex = 1, .note = "empty key - drop"},
        {.pathKey = "", .lineId = 1, .colorIndex = 2, .note = "empty key - drop"},
    };

    loglib::WriteSessionBundle(table, configuration, bundle);

    auto decoded = DecodeBundle(bundle);
    const auto anchors = decoded.bundle.value().configuration.view.anchors;
    CHECK(anchors.empty());
}

TEST_CASE("session bundle round-trips non-ASCII destination paths", "[session_bundle]")
{
    // Non-ASCII destinations must survive writing and reopening.
    const std::filesystem::path source = ScratchPath(".jsonl");
    test_common::WriteFile(
        source,
        R"({"msg":"row"})"
        "\n"
    );
    const loglib::LogTable table = ParseTable(source);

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
        loglib::WriteSessionBundle(table, loglib::LogConfiguration{.columns = table.Layout().Columns()}, bundlePath);
        REQUIRE(std::filesystem::exists(bundlePath));
        CHECK(loglib::HasSessionBundleExtension(bundlePath));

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

TEST_CASE("session bundle cancellation before write preserves destination and leaves no temp", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"row"})"
        "\n"
    );
    test_common::WriteFile(bundle, "existing destination");
    const loglib::LogTable table = ParseTable(source);

    loglib::StopSource stop;
    stop.RequestStop();
    loglib::SessionBundleWriteOptions options;
    options.stopToken = stop.GetToken();
    CHECK_THROWS_AS(
        loglib::WriteSessionBundle(
            table, loglib::LogConfiguration{.columns = table.Layout().Columns()}, bundle, options
        ),
        loglib::OperationCancelled
    );
    CHECK(test_common::ReadFile(bundle) == "existing destination");
    CHECK_FALSE(test_common::HasTempSiblings(bundle));
}

TEST_CASE("session bundle cancellation from progress preserves destination and removes temp", "[session_bundle]")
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
    const loglib::LogTable table = ParseTable(source);

    loglib::StopSource stop;
    loglib::SessionBundleWriteOptions options;
    options.stopToken = stop.GetToken();
    options.progress = [&stop](std::uint64_t written, std::uint64_t) {
        if (written == 4096)
        {
            stop.RequestStop();
        }
    };
    CHECK_THROWS_AS(
        loglib::WriteSessionBundle(
            table, loglib::LogConfiguration{.columns = table.Layout().Columns()}, bundle, options
        ),
        loglib::OperationCancelled
    );
    CHECK(test_common::ReadFile(bundle) == "existing destination");
    CHECK_FALSE(test_common::HasTempSiblings(bundle));
}

TEST_CASE("successful session bundle write atomically replaces destination", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"msg":"replacement"})"
        "\n"
    );
    test_common::WriteFile(bundle, "old destination");
    const loglib::LogTable table = ParseTable(source);

    loglib::WriteSessionBundle(table, loglib::LogConfiguration{.columns = table.Layout().Columns()}, bundle);

    CHECK(test_common::ReadFile(bundle) != "old destination");
    CHECK(loglib::HasSessionBundleExtension(bundle));
    CHECK_FALSE(test_common::HasTempSiblings(bundle));
    auto decoded = DecodeBundle(bundle);
    CHECK(decoded.bundle.value().rowCount == 1);
}

TEST_CASE("session bundle writer preserves unrelated .tmp siblings in the destination directory", "[session_bundle]")
{
    // The writer must not remove unrelated `.tmp` siblings.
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

    const loglib::LogTable table = ParseTable(source);
    loglib::WriteSessionBundle(table, loglib::LogConfiguration{.columns = table.Layout().Columns()}, bundle);

    CHECK(loglib::HasSessionBundleExtension(bundle));
    REQUIRE(std::filesystem::exists(decoy));
    CHECK(test_common::ReadFile(decoy) == std::string(DECOY_CONTENTS));

    // Remove the decoy before fixture cleanup.
    std::error_code cleanupError;
    std::filesystem::remove(decoy, cleanupError);
}

TEST_CASE("session bundle metadata rejects malformed envelope versions and excessive rows", "[session_bundle]")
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
    CHECK(loglib::HasSessionBundleExtension("session.slvbundle"));
    CHECK(loglib::HasSessionBundleExtension("dir/SESSION.SLVBundle"));
    CHECK_FALSE(loglib::HasSessionBundleExtension("session.zst"));
    CHECK_FALSE(loglib::HasSessionBundleExtension("session.jsonl"));
    CHECK_FALSE(loglib::HasSessionBundleExtension("slvbundle"));
    CHECK_FALSE(loglib::HasSessionBundleExtension("session.slvbundle.gz"));
}

TEST_CASE("session bundle round-trips ISO-8601 Time column values", "[session_bundle]")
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

    const loglib::LogTable table = ParseTable(source);
    // Confirm the source table contains typed timestamps.
    REQUIRE(table.Data().Lines().size() == 2);
    const loglib::TimeStamp originalRow0 =
        std::get<loglib::TimeStamp>(loglib_test::ValueByName(table.Data().Lines()[0], table.Data().Keys(), "ts"));
    const loglib::TimeStamp originalRow1 =
        std::get<loglib::TimeStamp>(loglib_test::ValueByName(table.Data().Lines()[1], table.Data().Keys(), "ts"));

    loglib::WriteSessionBundle(table, loglib::LogConfiguration{.columns = table.Layout().Columns()}, bundle);

    const auto decoded = DecodeBundle(bundle);
    const std::string jsonl = test_common::ReadFile(decoded.effectivePath);
    // Confirm the normalized on-disk UTC form.
    CHECK(jsonl.contains(R"("ts":"2025-04-25T12:34:56.123456Z")"));

    const loglib::LogTable reloaded = ParseTable(decoded.effectivePath);
    REQUIRE(reloaded.Data().Lines().size() == 2);
    CHECK(
        std::get<loglib::TimeStamp>(
            loglib_test::ValueByName(reloaded.Data().Lines()[0], reloaded.Data().Keys(), "ts")
        ) == originalRow0
    );
    CHECK(
        std::get<loglib::TimeStamp>(
            loglib_test::ValueByName(reloaded.Data().Lines()[1], reloaded.Data().Keys(), "ts")
        ) == originalRow1
    );
}

TEST_CASE("session bundle prepends bundle-canonical Time parseFormat to embedded configuration", "[session_bundle]")
{
    // Embedded Time columns must parse the normalized bundle format.
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(
        source,
        R"({"ts":"25/04/2025 12:34:56","msg":"row"})"
        "\n"
    );
    const loglib::LogTable table = ParseTable(source);

    loglib::LogConfiguration configuration{.columns = table.Layout().Columns()};
    // Use a custom source format with auto-detection disabled.
    for (auto &column : configuration.columns)
    {
        if (column.keys.size() == 1 && column.keys.front() == "ts")
        {
            column.type = loglib::ColumnType::Time;
            column.parseFormats = {"%d/%m/%Y %H:%M:%S"};
            column.autoDetect = false;
        }
    }

    loglib::WriteSessionBundle(table, configuration, bundle);
    auto decoded = DecodeBundle(bundle);
    const loglib::LogConfiguration restored = decoded.bundle.value().configuration;

    const auto tsColumn = std::ranges::find_if(restored.columns, [](const loglib::Column &column) {
        return column.keys.size() == 1 && column.keys.front() == "ts";
    });
    REQUIRE(tsColumn != restored.columns.end());
    CHECK(tsColumn->type == loglib::ColumnType::Time);
    REQUIRE(tsColumn->parseFormats.size() >= 2);
    // Keep the fast ISO parser first.
    CHECK(tsColumn->parseFormats.front() == "%FT%T");
    CHECK(std::ranges::find(tsColumn->parseFormats, std::string("%d/%m/%Y %H:%M:%S")) != tsColumn->parseFormats.end());
}

TEST_CASE("a bundle whose metadata line exceeds the reader limit is a format error", "[session_bundle]")
{
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    constexpr std::size_t LIMIT = std::size_t{64} << 20U;
    test_common::WriteFile(
        bundle, test_common::Compress(test_common::Codec::Zstd, std::string(LIMIT + 1, 'x') + "\n", 1)
    );
    CHECK_THROWS_MATCHES(
        loglib::OpenFileSource(bundle),
        loglib::FormatError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring(std::to_string(LIMIT) + "-byte limit"))
    );
}

TEST_CASE("a bundle without a complete metadata line is a format error", "[session_bundle]")
{
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(bundle, test_common::Compress(test_common::Codec::Zstd, VALID_METADATA, 1));
    CHECK_THROWS_MATCHES(
        OpenFileSource(bundle), FormatError, MessageMatches(ContainsSubstring("no metadata line terminator"))
    );
}

TEST_CASE("the rows of a loaded bundle have the line ids of a plain file with the same rows", "[session_bundle]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    const std::filesystem::path bundle = ScratchPath(".slvbundle");
    test_common::WriteFile(source, "{\"n\":1}\n{\"n\":2}\n{\"n\":3}\n");

    const loglib::LoadResult plain = loglib::LoadFile(source);
    loglib::WriteSessionBundle(
        plain.table, loglib::LogConfiguration{.columns = plain.table.Layout().Columns()}, bundle
    );
    const loglib::LoadResult loaded = loglib::LoadFile(bundle);

    REQUIRE(loaded.table.RowCount() == plain.table.RowCount());
    for (std::size_t row = 0; row < plain.table.RowCount(); ++row)
    {
        CHECK(loaded.table.Data().Lines()[row].LineId() == plain.table.Data().Lines()[row].LineId());
    }
}

TEST_CASE("WriteSessionBundle with a row list writes exactly those rows in that order", "[session_bundle][row_list]")
{
    const std::filesystem::path source = ScratchPath(".jsonl");
    std::string content;
    for (int i = 0; i < 5; ++i)
    {
        content += R"({"n":)" + std::to_string(i) + "}\n";
    }
    test_common::WriteFile(source, content);
    const loglib::LogTable table = ParseTable(source);
    REQUIRE(table.RowCount() == 5);
    const loglib::LogConfiguration configuration{.columns = table.Layout().Columns()};

    SECTION("a list of rows")
    {
        const std::filesystem::path bundle = ScratchPath(".slvbundle");
        const std::vector<std::size_t> rows = {3, 1, 4};
        loglib::WriteSessionBundle(table, configuration, rows, bundle);

        const auto decoded = DecodeBundle(bundle);
        CHECK(decoded.bundle.value().rowCount == 3);
        CHECK(test_common::ReadFile(decoded.effectivePath) == "{\"n\":3}\n{\"n\":1}\n{\"n\":4}\n");
        CHECK(table.RowCount() == 5);
    }
    SECTION("an empty list writes no rows")
    {
        const std::filesystem::path bundle = ScratchPath(".slvbundle");
        loglib::WriteSessionBundle(table, configuration, std::span<const std::size_t>{}, bundle);

        const auto decoded = DecodeBundle(bundle);
        CHECK(decoded.bundle.value().rowCount == 0);
        CHECK(test_common::ReadFile(decoded.effectivePath).empty());
    }
    SECTION("no list writes every row")
    {
        const std::filesystem::path bundle = ScratchPath(".slvbundle");
        loglib::WriteSessionBundle(table, configuration, bundle);

        const auto decoded = DecodeBundle(bundle);
        CHECK(decoded.bundle.value().rowCount == 5);
    }
}

TEST_CASE("Session bundle metadata rejects a very deep filter tree", "[session_bundle][nesting][regression]")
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
    do
    {
        open += json[end] == '{' ? 1 : (json[end] == '}' ? -1 : 0);
        ++end;
    } while (open > 0 && end < json.size());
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
