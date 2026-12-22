#include <loglib/input/internal/rotation_siblings.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

using namespace loglib;
using loglib::internal::EnumerateRotatedSiblings;
using loglib::internal::PartitionAsRotationSeries;
using loglib::internal::RotatedFile;
using loglib::internal::RotationSeries;
using test_common::TempDir;

namespace
{

/** The names come back as UTF-8, because the active code page on Windows cannot hold every file name. */
std::vector<std::string> Basenames(const RotationSeries &series)
{
    std::vector<std::string> out;
    out.reserve(series.files.size());
    for (const RotatedFile &rf : series.files)
    {
        const std::u8string u8 = rf.path.filename().u8string();
        out.emplace_back(reinterpret_cast<const char *>(u8.data()), u8.size());
    }
    return out;
}

} // namespace

TEST_CASE("EnumerateRotatedSiblings numbered logrotate suffixes", "[rotation_siblings]")
{
    // Higher numbered suffixes are older; the primary is last.
    const TempDir dir("rotation_numbered");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("app.log.1", "one older");
    (void)dir.Write("app.log.2", "two older");
    (void)dir.Write("app.log.10", "ten older");
    (void)dir.Write("unrelated.log", "not part of the family");

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / "app.log");

    const auto names = Basenames(series);
    REQUIRE(names.size() == 4);
    CHECK(names.front() == "app.log.10");
    CHECK(names[1] == "app.log.2");
    CHECK(names[2] == "app.log.1");
    CHECK(names.back() == "app.log");
    CHECK(series.files.back().origin == RotatedFile::Origin::Primary);
}

TEST_CASE("EnumerateRotatedSiblings compressed numbered variants", "[rotation_siblings]")
{
    const TempDir dir("rotation_numbered_compressed");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("app.log.1", "gen1");
    (void)dir.Write("app.log.2.gz", "gen2");
    (void)dir.Write("app.log.3.bz2", "gen3");
    (void)dir.Write("app.log.4.xz", "gen4");
    (void)dir.Write("app.log.5.zst", "gen5");

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / "app.log");
    const auto names = Basenames(series);
    REQUIRE(names.size() == 6);
    CHECK(names.front() == "app.log.5.zst");
    CHECK(names[1] == "app.log.4.xz");
    CHECK(names[2] == "app.log.3.bz2");
    CHECK(names[3] == "app.log.2.gz");
    CHECK(names[4] == "app.log.1");
    CHECK(names.back() == "app.log");
}

TEST_CASE("EnumerateRotatedSiblings dated suffix variants", "[rotation_siblings]")
{
    // Earlier dates sort first across all supported separators.
    const TempDir dir("rotation_dated");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("app.log-2025-04-28", "hyphen");
    (void)dir.Write("app.log.2025-04-27", "dot");
    (void)dir.Write("app.log_2025-04-26.gz", "underscore compressed");

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / "app.log");
    const auto names = Basenames(series);
    REQUIRE(names.size() == 4);
    CHECK(names.front() == "app.log_2025-04-26.gz");
    CHECK(names[1] == "app.log.2025-04-27");
    CHECK(names[2] == "app.log-2025-04-28");
    CHECK(names.back() == "app.log");
}

TEST_CASE("EnumerateRotatedSiblings stem-inserted dated variant", "[rotation_siblings]")
{
    const TempDir dir("rotation_dated_infix");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("app-2025-04-27.log", "yesterday");
    (void)dir.Write("app-2025-04-26.log.gz", "two days ago");
    (void)dir.Write("app-2025-04-25.txt", "unrelated ext");

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / "app.log");
    const auto names = Basenames(series);
    REQUIRE(names.size() == 3);
    CHECK(names.front() == "app-2025-04-26.log.gz");
    CHECK(names[1] == "app-2025-04-27.log");
    CHECK(names.back() == "app.log");
}

TEST_CASE("EnumerateRotatedSiblings rejects unrelated stems and different extensions", "[rotation_siblings]")
{
    const TempDir dir("rotation_negatives");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("apps.log.1", "different stem (apps vs app)");
    (void)dir.Write("app.txt.1", "different family (txt not log)");
    (void)dir.Write("app.log.gz", "compressed primary is not a rotated sibling");
    (void)dir.Write("app.logbackup", "similar-looking but not the pattern");

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / "app.log");
    const auto names = Basenames(series);
    REQUIRE(names.size() == 1);
    CHECK(names.front() == "app.log");
}

TEST_CASE("EnumerateRotatedSiblings on a primary with no siblings", "[rotation_siblings]")
{
    const TempDir dir("rotation_none");
    (void)dir.Write("solo.log", "just me");
    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / "solo.log");
    REQUIRE(series.files.size() == 1);
    CHECK(series.files.front().path.filename().string() == "solo.log");
    CHECK(series.files.front().origin == RotatedFile::Origin::Primary);
}

TEST_CASE("EnumerateRotatedSiblings finds siblings of a bare file name in the current directory", "[rotation_siblings]")
{
    const TempDir dir("rotation_bare_name");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("app.log.1", "one older");

    const std::filesystem::path previous = std::filesystem::current_path();
    std::filesystem::current_path(dir.Path());
    const RotationSeries series = EnumerateRotatedSiblings("app.log");
    std::filesystem::current_path(previous);

    REQUIRE(series.files.size() == 2);
    // Siblings keep the relative form the caller used.
    CHECK(series.files.front().path == std::filesystem::path("app.log.1"));
    CHECK(series.files.front().origin == RotatedFile::Origin::NumberedSuffix);
    CHECK(series.files.back().path == std::filesystem::path("app.log"));
}

TEST_CASE("EnumerateRotatedSiblings on a non-existent primary", "[rotation_siblings]")
{
    // A missing primary is still returned as the sole series entry.
    const std::filesystem::path bogus = "/definitely/not/a/real/path/nope.log";
    const RotationSeries series = EnumerateRotatedSiblings(bogus);
    REQUIRE(series.files.size() == 1);
    CHECK(series.files.front().path == bogus);
    CHECK(series.files.front().origin == RotatedFile::Origin::Primary);
}

TEST_CASE("PartitionAsRotationSeries auto-sorts a single family", "[rotation_siblings]")
{
    const TempDir dir("rotation_partition_one_family");
    const auto p0 = dir.Write("app.log", "primary");
    const auto p1 = dir.Write("app.log.1", "one");
    const auto p2 = dir.Write("app.log.2", "two");

    const std::vector<std::filesystem::path> input{p2, p0, p1};
    const auto partitioned = PartitionAsRotationSeries(std::span<const std::filesystem::path>(input));
    REQUIRE(partitioned.series.size() == 1);
    CHECK(partitioned.residual.empty());
    const auto names = Basenames(partitioned.series.front());
    REQUIRE(names.size() == 3);
    CHECK(names.front() == "app.log.2");
    CHECK(names[1] == "app.log.1");
    CHECK(names.back() == "app.log");
}

TEST_CASE("PartitionAsRotationSeries preserves order for unrelated files", "[rotation_siblings]")
{
    const TempDir dir("rotation_partition_unrelated");
    const auto a = dir.Write("alpha.log", "a");
    const auto b = dir.Write("beta.log", "b");

    const std::vector<std::filesystem::path> input{b, a};
    const auto partitioned = PartitionAsRotationSeries(std::span<const std::filesystem::path>(input));
    CHECK(partitioned.series.empty());
    REQUIRE(partitioned.residual.size() == 2);
    CHECK(partitioned.residual.front().filename().string() == "beta.log");
    CHECK(partitioned.residual.back().filename().string() == "alpha.log");
}

TEST_CASE("PartitionAsRotationSeries handles multi-family drop", "[rotation_siblings]")
{
    // Family order follows each family's earliest caller-listed member.
    const TempDir dir("rotation_partition_multi");
    const auto appPrimary = dir.Write("app.log", "app primary");
    const auto appOne = dir.Write("app.log.1", "app older");
    const auto otherPrimary = dir.Write("other.log", "other primary");
    const auto otherOne = dir.Write("other.log.1", "other older");

    const std::vector<std::filesystem::path> input{appOne, otherPrimary, appPrimary, otherOne};
    const auto partitioned = PartitionAsRotationSeries(std::span<const std::filesystem::path>(input));
    REQUIRE(partitioned.series.size() == 2);
    CHECK(partitioned.residual.empty());
    const auto firstNames = Basenames(partitioned.series.front());
    REQUIRE(firstNames.size() == 2);
    CHECK(firstNames.front() == "app.log.1");
    CHECK(firstNames.back() == "app.log");
    const auto secondNames = Basenames(partitioned.series.back());
    REQUIRE(secondNames.size() == 2);
    CHECK(secondNames.front() == "other.log.1");
    CHECK(secondNames.back() == "other.log");
}

TEST_CASE("PartitionAsRotationSeries selecting a rotated sibling alone still finds the primary", "[rotation_siblings]")
{
    const TempDir dir("rotation_partition_lone_rotated");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("app.log.1", "gen1");
    const auto rotated = dir.Write("app.log.2", "gen2");

    const std::vector<std::filesystem::path> input{rotated};
    const auto partitioned = PartitionAsRotationSeries(std::span<const std::filesystem::path>(input));
    REQUIRE(partitioned.series.size() == 1);
    CHECK(partitioned.residual.empty());
    const auto names = Basenames(partitioned.series.front());
    REQUIRE(names.size() == 3);
    CHECK(names.front() == "app.log.2");
    CHECK(names[1] == "app.log.1");
    CHECK(names.back() == "app.log");
}

TEST_CASE("PartitionAsRotationSeries derives the correct primary for a compressed dated sibling", "[rotation_siblings]")
{
    // A compressed dated sibling gives the base name app.log, not app.log.gz.
    const TempDir dir("rotation_partition_dated_compressed_derives");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("app.log-2025-04-27", "yesterday");
    const auto compressedDated = dir.Write("app.log-2025-04-28.gz", "today rotated");

    const std::vector<std::filesystem::path> input{compressedDated};
    const auto partitioned = PartitionAsRotationSeries(std::span<const std::filesystem::path>(input));
    REQUIRE(partitioned.series.size() == 1);
    CHECK(partitioned.residual.empty());
    const auto names = Basenames(partitioned.series.front());
    REQUIRE(names.size() == 3);
    CHECK(names.front() == "app.log-2025-04-27");
    CHECK(names[1] == "app.log-2025-04-28.gz");
    CHECK(names.back() == "app.log");
    CHECK(partitioned.series.front().files.back().origin == RotatedFile::Origin::Primary);
}

TEST_CASE("A log without siblings is not part of a rotation series", "[rotation_siblings]")
{
    const TempDir dir("rotation_partition_lone_primary");
    const auto lone = dir.Write("app.log", "just this");
    const std::vector<std::filesystem::path> input{lone};
    const auto partitioned = PartitionAsRotationSeries(std::span<const std::filesystem::path>(input));
    CHECK(partitioned.series.empty());
    REQUIRE(partitioned.residual.size() == 1);
    CHECK(partitioned.residual.front().filename().string() == "app.log");
}

TEST_CASE("A listed rotated file that no longer exists is reported as listed by the caller", "[rotation_siblings]")
{
    // A segment that the caller listed stays listed by the caller after it is merged, even though the file is gone.
    const TempDir dir("rotation_partition_caller_listed");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("app.log.1", "older");
    const auto phantom = dir.Path() / "app.log.5"; // deliberately NOT written to disk

    const std::vector<std::filesystem::path> input{phantom};
    const auto partitioned = PartitionAsRotationSeries(std::span<const std::filesystem::path>(input));
    REQUIRE(partitioned.series.size() == 1);
    const auto &series = partitioned.series.front();
    REQUIRE(series.files.size() == 3);
    CHECK(series.files.back().origin == RotatedFile::Origin::Primary);

    const auto it = std::find_if(series.files.begin(), series.files.end(), [](const RotatedFile &rf) {
        return rf.path.filename() == std::filesystem::path("app.log.5");
    });
    REQUIRE(it != series.files.end());
    CHECK(it->origin == RotatedFile::Origin::CallerListed);
}

TEST_CASE("PartitionAsRotationSeries separates two families from the other files", "[rotation_siblings]")
{
    const TempDir dir("rotation_partition_mixed_residual");
    const auto app0 = dir.Write("app.log", "primary");
    const auto app1 = dir.Write("app.log.1", "older");
    const auto report = dir.Write("report.log", "report");

    const std::vector<std::filesystem::path> input{app0, app1, report};
    const auto partitioned = PartitionAsRotationSeries(std::span<const std::filesystem::path>(input));
    REQUIRE(partitioned.series.size() == 1);
    REQUIRE(partitioned.residual.size() == 1);
    CHECK(partitioned.residual.front().filename().string() == "report.log");
    const auto names = Basenames(partitioned.series.front());
    REQUIRE(names.size() == 2);
    CHECK(names.front() == "app.log.1");
    CHECK(names.back() == "app.log");
}

#if defined(_WIN32) || defined(__APPLE__)
TEST_CASE("EnumerateRotatedSiblings is case-insensitive on Windows/macOS", "[rotation_siblings]")
{
    // Windows and default macOS filesystems match sibling names by case-folding.
    const TempDir dir("rotation_case_insensitive");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("App.LOG.1", "one older, weird case");
    (void)dir.Write("APP.log.2.GZ", "two older, ALL CAPS + upper ext");

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / "app.log");
    REQUIRE(series.files.size() == 3);
    CHECK(series.files.back().origin == RotatedFile::Origin::Primary);
}
#endif

TEST_CASE("EnumerateRotatedSiblings rejects pathological numbered suffixes", "[rotation_siblings]")
{
    // Suffixes above the accepted limit are excluded from the family.
    const TempDir dir("rotation_numbered_overflow");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("app.log.1", "sane sibling");
    (void)dir.Write("app.log.10000000000000", "pathological");

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / "app.log");
    REQUIRE(series.files.size() == 2);
    CHECK(series.files.front().path.filename().string() == "app.log.1");
    CHECK(series.files.back().path.filename().string() == "app.log");
}

TEST_CASE("EnumerateRotatedSiblings rejects a .0 suffix", "[rotation_siblings]")
{
    const TempDir dir("rotation_numbered_zero");
    (void)dir.Write("app.log", "primary");
    (void)dir.Write("app.log.0", "not a rotated sibling");
    (void)dir.Write("app.log.1", "actually rotated");

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / "app.log");
    REQUIRE(series.files.size() == 2);
    CHECK(series.files.front().path.filename().string() == "app.log.1");
    CHECK(series.files.back().path.filename().string() == "app.log");
}

TEST_CASE("PartitionAsRotationSeries derives no base name from a .0 or an absurdly large suffix", "[rotation_siblings]")
{
    // Derivation applies the same numbered-suffix limits as enumeration.
    const TempDir dir("rotation_partition_reject_zero_and_overflow");
    (void)dir.Write("app.log", "primary");
    const auto zeroPath = dir.Write("app.log.0", "not a rotated sibling");
    const auto overflowPath = dir.Write("app.log.10000000000000", "pathological, would collide with dated rank range");

    const std::vector<std::filesystem::path> input{zeroPath, overflowPath};
    const auto partitioned = PartitionAsRotationSeries(std::span<const std::filesystem::path>(input));
    CHECK(partitioned.series.empty());
    REQUIRE(partitioned.residual.size() == 2);
    CHECK(partitioned.residual.front().filename().string() == "app.log.0");
    CHECK(partitioned.residual.back().filename().string() == "app.log.10000000000000");
}

TEST_CASE("EnumerateRotatedSiblings returns primary-only when the primary is compressed", "[rotation_siblings]")
{
    // A compressed primary never adopts the uncompressed file's siblings.
    const TempDir dir("rotation_compressed_primary_bails");
    (void)dir.Write("app.log", "uncompressed primary");
    const auto compressedPrimary = dir.Write("app.log.gz", "compressed");
    (void)dir.Write("app.log-2025-04-28.gz", "sibling of the uncompressed primary");

    const RotationSeries series = EnumerateRotatedSiblings(compressedPrimary);
    REQUIRE(series.files.size() == 1);
    CHECK(series.files.front().path.filename().string() == "app.log.gz");
    CHECK(series.files.front().origin == RotatedFile::Origin::Primary);
}

TEST_CASE("EnumerateRotatedSiblings does not throw when the primary basename is non-ASCII", "[rotation_siblings]")
{
    // Non-ASCII primary names remain best-effort and non-throwing.
    const std::filesystem::path nonAsciiPrimary(u8"/nonexistent/\u65e5\u5fd7/\u041f\u0440\u0438\u043c\u0435\u0440.log");
    RotationSeries series;
    REQUIRE_NOTHROW(series = EnumerateRotatedSiblings(nonAsciiPrimary));
    REQUIRE(series.files.size() == 1);
    CHECK(series.files.front().origin == RotatedFile::Origin::Primary);
}

TEST_CASE("A base name with regular expression characters is matched literally", "[rotation_siblings]")
{
    const TempDir dir("rotation_special");
    const std::string name = "app.v2+(a)[1]$.log";
    (void)dir.Write(name, "primary");
    (void)dir.Write(name + ".1", "rotated");
    // The points of the base name are no wildcards.
    (void)dir.Write("appXv2+(a)[1]$.log.1", "unrelated");

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / name);

    CHECK(Basenames(series) == std::vector<std::string>{name + ".1", name});
}

TEST_CASE("A date that does not exist is no rotation suffix", "[rotation_siblings]")
{
    const TempDir dir("rotation_dates");
    (void)dir.Write("app.log", "primary");
    for (const std::string_view suffix : {"2025-02-30", "2025-13-01", "2025-00-10", "1899-01-01"})
    {
        (void)dir.Write("app.log." + std::string(suffix), "no sibling");
        (void)dir.Write("app-" + std::string(suffix) + ".log", "no sibling");
    }

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / "app.log");

    CHECK(Basenames(series) == std::vector<std::string>{"app.log"});
}

TEST_CASE("A file with a date inside its name leads to the series of its base name", "[rotation_siblings]")
{
    const TempDir dir("rotation_infix_start");
    (void)dir.Write("app.log", "primary");
    const auto dated = dir.Write("app-2025-04-27.log", "older");
    const std::vector<std::filesystem::path> input{dated};

    const auto partitioned = PartitionAsRotationSeries(std::span<const std::filesystem::path>(input));

    REQUIRE(partitioned.series.size() == 1);
    CHECK(Basenames(partitioned.series.front()) == std::vector<std::string>{"app-2025-04-27.log", "app.log"});
}

TEST_CASE("A name that starts with a point has no extension", "[rotation_siblings]")
{
    const TempDir dir("rotation_hidden");
    (void)dir.Write(".hidden", "primary");
    (void)dir.Write(".hidden.1", "rotated");
    (void)dir.Write(".hidden-2025-01-01", "dated");

    const RotationSeries series = EnumerateRotatedSiblings(dir.Path() / ".hidden");

    CHECK(Basenames(series) == std::vector<std::string>{".hidden-2025-01-01", ".hidden.1", ".hidden"});
}
