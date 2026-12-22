#include <loglib_test/format_specs.hpp>
#include <loglib_test/parse_only.hpp>
#include <test_common/compress.hpp>

#include <loglib/core/error.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/input/decompressed_file.hpp>
#include <loglib/parse/parse.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>

using namespace loglib_test;

using loglib::DecompressedFile;
using loglib::OperationCancelled;
using loglib::StopSource;

namespace
{

/// Points this process's temp directory at a private folder, so a test
/// can count its own temp files while other test processes run.
class IsolatedTempDirectory
{
public:
    IsolatedTempDirectory()
        : mOriginal(std::filesystem::temp_directory_path().string())
    {
        Apply(mDirectory.Path().string());
    }

    IsolatedTempDirectory(const IsolatedTempDirectory &) = delete;
    IsolatedTempDirectory &operator=(const IsolatedTempDirectory &) = delete;

    ~IsolatedTempDirectory()
    {
        Apply(mOriginal);
    }

private:
    static void Apply(const std::string &path)
    {
#ifdef _WIN32
        _putenv_s("TMP", path.c_str());
#else
        // NOLINTNEXTLINE(concurrency-mt-unsafe): each test case runs in its own process, on one thread here.
        setenv("TMPDIR", path.c_str(), 1);
#endif
    }

    test_common::TempDir mDirectory{"decompress"};
    std::string mOriginal;
};

std::string SampleContent(std::size_t targetBytes)
{
    std::string out;
    out.reserve(targetBytes);
    // Fixed seed for reproducible fixtures.
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed)
    std::mt19937 gen(42);
    while (out.size() < targetBytes)
    {
        // Mix of repetition + pseudo-random keeps every codec's
        // output non-trivial. JSONL shape so integration tests can
        // reuse the fixture.
        out += "{\"index\":";
        out += std::to_string(gen());
        out += ",\"msg\":\"decompression fixture line - hello world hello world\"}\n";
    }
    return out;
}

} // namespace

TEST_CASE("DecompressedFile: passthrough for uncompressed input", "[decompressed_file]")
{
    const test_common::TempDir dir("decompress");
    const std::string content = SampleContent(4 * 1024);
    const auto fixture = dir.Write("input.log", content);

    DecompressedFile file = DecompressedFile::Open(fixture, {});

    CHECK(file.DisplayPath() == fixture);
    CHECK(file.EffectivePath() == fixture);
    CHECK_FALSE(file.WasDecompressed());
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::None);
    CHECK(file.CompressedSize() == content.size());
    CHECK(file.DecompressedSize() == 0);
}

TEST_CASE("DecompressedFile: passthrough for empty file", "[decompressed_file]")
{
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log", "");

    DecompressedFile file = DecompressedFile::Open(fixture, {});

    CHECK_FALSE(file.WasDecompressed());
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::None);
    CHECK(file.EffectivePath() == fixture);
    CHECK(file.CompressedSize() == 0);
}

TEST_CASE("DecompressedFile: zstd content keeps its first line", "[decompressed_file]")
{
    const std::string content = "first line\nsecond line\n";
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.zst", test_common::Compress(test_common::Codec::Zstd, content));

    const DecompressedFile file = DecompressedFile::Open(fixture, {});

    CHECK(test_common::ReadFile(file.EffectivePath()) == content);
    CHECK(file.DecompressedSize() == content.size());
}

TEST_CASE("DecompressedFile: round-trip each codec", "[decompressed_file]")
{
    const std::string content = SampleContent(256 * 1024); // 256 KiB
    const auto verifyRoundTrip =
        [&content](DecompressedFile::Codec expected, const std::string &compressed, const std::string &suffix) {
            const test_common::TempDir fixtureDir("decompress");
            const auto fixture = fixtureDir.Write(std::string("input") + suffix, compressed);

            DecompressedFile file = DecompressedFile::Open(fixture, {});
            REQUIRE(file.WasDecompressed());
            CHECK(file.DetectedCodec() == expected);
            CHECK(file.DisplayPath() == fixture);
            CHECK(file.EffectivePath() != fixture);
            CHECK(std::filesystem::exists(file.EffectivePath()));
            CHECK(file.CompressedSize() == compressed.size());
            CHECK(file.DecompressedSize() == content.size());

            const std::string decoded = test_common::ReadFile(file.EffectivePath());
            CHECK(decoded == content);
        };

    SECTION("gzip")
    {
        verifyRoundTrip(
            DecompressedFile::Codec::Gzip, test_common::Compress(test_common::Codec::Gzip, content), ".log.gz"
        );
    }
    SECTION("bzip2")
    {
        verifyRoundTrip(
            DecompressedFile::Codec::Bzip2, test_common::Compress(test_common::Codec::Bzip2, content), ".log.bz2"
        );
    }
    SECTION("xz")
    {
        verifyRoundTrip(DecompressedFile::Codec::Xz, test_common::Compress(test_common::Codec::Xz, content), ".log.xz");
    }
    SECTION("zstd")
    {
        verifyRoundTrip(
            DecompressedFile::Codec::Zstd, test_common::Compress(test_common::Codec::Zstd, content), ".log.zst"
        );
    }
}

TEST_CASE("DecompressedFile: detects codec by content, not extension", "[decompressed_file]")
{
    const std::string content = SampleContent(4 * 1024);
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, content);

    // Non-.gz extension: sniffing must still detect gzip.
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log", compressed);

    DecompressedFile file = DecompressedFile::Open(fixture, {});
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::Gzip);
    CHECK(file.WasDecompressed());
    CHECK(test_common::ReadFile(file.EffectivePath()) == content);
}

TEST_CASE("DecompressedFile: multi-member gzip stream", "[decompressed_file]")
{
    const std::string first = "member-one\n";
    const std::string second = "member-two\n";
    auto a = test_common::Compress(test_common::Codec::Gzip, first);
    const auto b = test_common::Compress(test_common::Codec::Gzip, second);
    a += b;

    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", a);

    DecompressedFile file = DecompressedFile::Open(fixture, {});
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::Gzip);
    CHECK(test_common::ReadFile(file.EffectivePath()) == first + second);
}

// Large multi-member streams so decoder chunking straddles member
// boundaries. Exercises the concatenation reset AND the pending-
// output drain paths that the tiny multi-member test can't reach.
TEST_CASE("DecompressedFile: large multi-member gzip stream", "[decompressed_file]")
{
    const std::string first = SampleContent(200 * 1024);
    const std::string second = SampleContent(150 * 1024);
    const std::string third = SampleContent(300 * 1024);
    std::string combined = test_common::Compress(test_common::Codec::Gzip, first);
    for (const auto &member : {second, third})
    {
        const auto part = test_common::Compress(test_common::Codec::Gzip, member);
        combined += part;
    }

    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", combined);

    DecompressedFile file = DecompressedFile::Open(fixture, {});
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::Gzip);
    CHECK(file.DecompressedSize() == first.size() + second.size() + third.size());
    std::string expected = first;
    expected += second;
    expected += third;
    CHECK(test_common::ReadFile(file.EffectivePath()) == expected);
}

TEST_CASE("DecompressedFile: large multi-member bzip2 stream", "[decompressed_file]")
{
    const std::string first = SampleContent(200 * 1024);
    const std::string second = SampleContent(150 * 1024);
    const std::string third = SampleContent(300 * 1024);
    std::string combined = test_common::Compress(test_common::Codec::Bzip2, first);
    for (const auto &member : {second, third})
    {
        const auto part = test_common::Compress(test_common::Codec::Bzip2, member);
        combined += part;
    }

    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.bz2", combined);

    DecompressedFile file = DecompressedFile::Open(fixture, {});
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::Bzip2);
    CHECK(file.DecompressedSize() == first.size() + second.size() + third.size());
    std::string expected = first;
    expected += second;
    expected += third;
    CHECK(test_common::ReadFile(file.EffectivePath()) == expected);
}

TEST_CASE("DecompressedFile: truncated codec input surfaces an error", "[decompressed_file]")
{
    const std::string content = SampleContent(64 * 1024);

    auto verifyTruncationThrows =
        [&content](const std::string &compressed, const std::string &suffix, std::size_t truncatedSize) {
            REQUIRE(compressed.size() > truncatedSize);
            const std::string truncated = compressed.substr(0, truncatedSize);

            const test_common::TempDir fixtureDir("decompress");
            const auto fixture = fixtureDir.Write(std::string("input") + suffix, truncated);

            std::filesystem::path effectiveBefore;
            CHECK_THROWS_MATCHES(
                [&]() {
                    DecompressedFile file = DecompressedFile::Open(fixture, {});
                    effectiveBefore = file.EffectivePath();
                }(),
                loglib::FormatError,
                Catch::Matchers::MessageMatches(
                    Catch::Matchers::ContainsSubstring("Unexpected EOF") ||
                    Catch::Matchers::ContainsSubstring("xz decode error")
                )
            );
            // Can't observe EffectivePath() post-throw, and scanning
            // temp for orphans is unreliable in parallel runs; just
            // check the source file is intact.
            CHECK(std::filesystem::file_size(fixture) == truncatedSize);
        };

    SECTION("gzip")
    {
        verifyTruncationThrows(test_common::Compress(test_common::Codec::Gzip, content), ".log.gz", 32);
    }
    SECTION("bzip2")
    {
        verifyTruncationThrows(test_common::Compress(test_common::Codec::Bzip2, content), ".log.bz2", 32);
    }
    SECTION("xz")
    {
        verifyTruncationThrows(test_common::Compress(test_common::Codec::Xz, content), ".log.xz", 32);
    }
    SECTION("zstd")
    {
        verifyTruncationThrows(test_common::Compress(test_common::Codec::Zstd, content), ".log.zst", 32);
    }
}

TEST_CASE("DecompressedFile: corrupted codec input surfaces an error", "[decompressed_file]")
{
    const std::string content = SampleContent(64 * 1024);

    const auto verifyCorruptionThrows = [](std::string bytes, const std::string &suffix) {
        // Flip bytes past every codec's magic + header (offset 24)
        // so detection still routes to the codec but the payload
        // fails.
        REQUIRE(bytes.size() > 32);
        for (const std::size_t i : {std::size_t{24}, std::size_t{25}, std::size_t{26}})
        {
            bytes[i] = static_cast<char>(static_cast<unsigned char>(bytes[i]) ^ 0xFFU);
        }

        const test_common::TempDir fixtureDir("decompress");
        const auto fixture = fixtureDir.Write(std::string("input") + suffix, bytes);

        CHECK_THROWS_MATCHES(
            DecompressedFile::Open(fixture, {}),
            loglib::FormatError,
            Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("error"))
        );
    };

    SECTION("gzip")
    {
        verifyCorruptionThrows(test_common::Compress(test_common::Codec::Gzip, content), ".log.gz");
    }
    SECTION("bzip2")
    {
        verifyCorruptionThrows(test_common::Compress(test_common::Codec::Bzip2, content), ".log.bz2");
    }
    SECTION("xz")
    {
        verifyCorruptionThrows(test_common::Compress(test_common::Codec::Xz, content), ".log.xz");
    }
    SECTION("zstd")
    {
        verifyCorruptionThrows(test_common::Compress(test_common::Codec::Zstd, content), ".log.zst");
    }
}

TEST_CASE("DecompressedFile: destructor removes the temp file", "[decompressed_file]")
{
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, SampleContent(16 * 1024));
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", compressed);

    std::filesystem::path effective;
    {
        DecompressedFile file = DecompressedFile::Open(fixture, {});
        effective = file.EffectivePath();
        REQUIRE(std::filesystem::exists(effective));
    }
    CHECK_FALSE(std::filesystem::exists(effective));
}

TEST_CASE("DecompressedFile: progress callback observations", "[decompressed_file]")
{
    // ~4 MB gives >=60 chunks of 64 KiB, enough firings to see
    // monotonicity clearly.
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, SampleContent(4 * 1024 * 1024));
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", compressed);

    std::size_t callCount = 0;
    std::size_t lastBytesIn = 0;
    std::size_t observedTotal = 0;

    DecompressedFile::Options options;
    options.progress = [&](const DecompressedFile::Progress &p) {
        ++callCount;
        CHECK(p.bytesIn >= lastBytesIn);
        lastBytesIn = p.bytesIn;
        observedTotal = p.totalBytesIn;
    };
    (void)DecompressedFile::Open(fixture, options);

    CHECK(callCount >= 1);
    CHECK(lastBytesIn == compressed.size());
    CHECK(observedTotal == compressed.size());
}

TEST_CASE("DecompressedFile: StopToken cancels mid-decompress", "[decompressed_file]")
{
    // Large enough that the cancel lands before natural completion.
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, SampleContent(32 * 1024 * 1024));
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", compressed);

    const IsolatedTempDirectory isolatedTemp;

    StopSource stopSource;

    // Fire the stop from the first progress tick to guarantee we cancel
    // mid-decompress, however fast the decompression runs.
    const auto callback = [&stopSource](const DecompressedFile::Progress &) { stopSource.RequestStop(); };

    CHECK_THROWS_AS(
        DecompressedFile::Open(fixture, {.progress = callback, .stopToken = stopSource.GetToken()}), OperationCancelled
    );

    // Cleanup: any temp file created by the worker must be gone;
    // source file intact.
    CHECK(std::filesystem::file_size(fixture) == compressed.size());
    CHECK(std::filesystem::is_empty(std::filesystem::temp_directory_path()));
}

TEST_CASE("DecompressedFile: OperationCancelled is not a std::runtime_error", "[decompressed_file]")
{
    // Regression guard. `MainWindow::OnDecompressionFinished` relies
    // on `catch (OperationCancelled)` matching before
    // `catch (std::exception)` so cancels toast and codec errors
    // surface as a modal batch. If the class ever re-parents under
    // `runtime_error`, this static_assert trips before any
    // downstream catch site misclassifies.
    STATIC_REQUIRE(!std::is_base_of_v<std::runtime_error, OperationCancelled>);
    STATIC_REQUIRE(std::is_base_of_v<std::exception, OperationCancelled>);
}

TEST_CASE("DecompressedFile: zstd skippable-frame prefix detected", "[decompressed_file]")
{
    // RFC 8878 §3.1.2 skippable frame: 32-bit LE magic in
    // `[0x184D2A50, 0x184D2A5F]` + 32-bit LE size + payload. Zstd
    // streams may start with one (dictionary IDs, custom headers).
    // Regression: we used to sniff only the regular frame magic and
    // route these files to the plain-text path.
    const std::string payload = SampleContent(4 * 1024);
    const auto zstd = test_common::Compress(test_common::Codec::Zstd, payload);

    // Skippable magic (0x50 variant, matching libzstd's test corpus), a little-endian body length of 4 and the body.
    std::string withSkippable("\x50\x2A\x4D\x18\x04\x00\x00\x00\xDE\xAD\xBE\xEF", 12);
    // Real zstd frame.
    withSkippable += zstd;

    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.zst", withSkippable);

    CHECK(DecompressedFile::SniffCodec(fixture) == DecompressedFile::Codec::Zstd);

    DecompressedFile file = DecompressedFile::Open(fixture, {});
    REQUIRE(file.WasDecompressed());
    REQUIRE(file.DetectedCodec() == DecompressedFile::Codec::Zstd);
    CHECK(test_common::ReadFile(file.EffectivePath()) == payload);
}

TEST_CASE("DecompressedFile: max decompressed size cap trips", "[decompressed_file]")
{
    // Cap below the payload size guarantees a trip on the first
    // output chunk.
    const std::string payload = SampleContent(256 * 1024);
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, payload);
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", compressed);

    const IsolatedTempDirectory isolatedTemp;

    DecompressedFile::Options options;
    // 16 KiB cap << 256 KiB payload => trip on the first output chunk.
    options.maxDecompressedBytes = 16 * 1024;

    CHECK_THROWS_AS(DecompressedFile::Open(fixture, options), loglib::LimitError);

    // Partial temp cleaned up on unwind, same as the cancel path.
    CHECK(std::filesystem::is_empty(std::filesystem::temp_directory_path()));
}

TEST_CASE("DecompressedFile: max decompressed size cap of 0 is disabled", "[decompressed_file]")
{
    // 0 disables the cap per the Options documentation. Regression guard
    // against a `> 0` -> `>= 0` off-by-one that would reject
    // every decompress.
    const std::string payload = SampleContent(4 * 1024);
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, payload);
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", compressed);

    DecompressedFile::Options options;
    options.maxDecompressedBytes = 0;
    const DecompressedFile file = DecompressedFile::Open(fixture, options);
    REQUIRE(file.WasDecompressed());
    CHECK(test_common::ReadFile(file.EffectivePath()) == payload);
}

TEST_CASE("DecompressedFile: move-construct transfers temp-file ownership", "[decompressed_file]")
{
    // Regression guard: after move, the destination owns the temp
    // file and the source must NOT unlink it. Historical bug
    // shapes: shallow move (both own -> double-delete) or missing
    // source-clear (source's dtor unlinks the file dst still reads).
    const std::string payload = SampleContent(64 * 1024);
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, payload);
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", compressed);

    std::filesystem::path effective;
    {
        DecompressedFile src = DecompressedFile::Open(fixture, {});
        REQUIRE(src.WasDecompressed());
        effective = src.EffectivePath();
        REQUIRE(std::filesystem::exists(effective));

        DecompressedFile dst(std::move(src));
        // dst owns the file; src's dtor (running at scope end)
        // must NOT unlink it.
        CHECK(dst.EffectivePath() == effective);
        CHECK(std::filesystem::exists(effective));
    }
    // Both destroyed -> temp file gone.
    CHECK(!std::filesystem::exists(effective));
}

TEST_CASE("DecompressedFile: move-assign releases previous temp file", "[decompressed_file]")
{
    // Move-assignment must release the destination's existing
    // temp before adopting the source's, else it leaks.
    const std::string payload = SampleContent(64 * 1024);
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, payload);
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", compressed);

    std::filesystem::path srcEffective;
    std::filesystem::path dstOriginal;
    {
        DecompressedFile src = DecompressedFile::Open(fixture, {});
        REQUIRE(src.WasDecompressed());
        srcEffective = src.EffectivePath();
        REQUIRE(std::filesystem::exists(srcEffective));

        DecompressedFile dst = DecompressedFile::Open(fixture, {});
        dstOriginal = dst.EffectivePath();
        REQUIRE(std::filesystem::exists(dstOriginal));
        REQUIRE(dstOriginal != srcEffective);

        dst = std::move(src);
        CHECK(!std::filesystem::exists(dstOriginal)); // released
        CHECK(dst.EffectivePath() == srcEffective);   // adopted
        CHECK(std::filesystem::exists(srcEffective));
    }
    CHECK(!std::filesystem::exists(srcEffective));
    CHECK(!std::filesystem::exists(dstOriginal));
}

TEST_CASE(
    "DecompressedFile: FileLineSource::AttachLifetimeAnchor unlinks temp on FileLineSource destruction",
    "[decompressed_file][file_line_source][anchor_lifetime]"
)
{
    // Mirrors `MainWindow::ContinueOpenAfterPrepared`: wrap the file
    // in a shared_ptr, attach as a `FileLineSource` lifetime anchor. The
    // anchor must be destroyed AFTER the mmap unmap or Windows
    // silently leaks the temp file. Uses a real DecompressedFile + real FileLineSource.
    const std::string payload = SampleContent(4 * 1024);
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, payload);
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", compressed);

    std::filesystem::path tempPath;
    {
        auto file = std::make_shared<DecompressedFile>(DecompressedFile::Open(fixture, {}));
        REQUIRE(file->WasDecompressed());
        tempPath = file->EffectivePath();
        REQUIRE(std::filesystem::exists(tempPath));

        auto logFile = std::make_unique<loglib::FileLineSource>(tempPath);
        logFile->AttachLifetimeAnchor(std::move(file));

        // Alive FileLineSource -> temp file survives (mmap holds a handle).
        CHECK(std::filesystem::exists(tempPath));
    }
    // FileLineSource destroyed: mmap unmapped first (member order), then
    // the anchor's dtor ran its destructor.
    CHECK(!std::filesystem::exists(tempPath));
}

TEST_CASE("DecompressedFile::SniffCodec: empty and missing paths report Codec::None", "[decompressed_file]")
{
    // `SniffCodec` gates the sync-vs-async decision in
    // `StreamNextPendingFile`. Must be noexcept on any input and
    // collapse any I/O failure to `Codec::None` so the downstream
    // `FileLineSource` ctor emits the canonical open error.
    using Codec = DecompressedFile::Codec;

    // Empty file: cannot hold any codec's header.
    const test_common::TempDir emptyDir("decompress");
    const auto empty = emptyDir.Write("input.log", "");
    CHECK(DecompressedFile::SniffCodec(empty) == Codec::None);

    // Missing path: `file_size` sets `ec`; must not throw.
    const auto missing = std::filesystem::temp_directory_path() / "slv-test-does-not-exist-8f4b3c2d1e5a.tmp";
    std::error_code ignoreEc;
    std::filesystem::remove(missing, ignoreEc);
    CHECK(DecompressedFile::SniffCodec(missing) == Codec::None);

    // Directory: `file_size` on a directory is an error; must not throw.
    CHECK(DecompressedFile::SniffCodec(std::filesystem::temp_directory_path()) == Codec::None);

    // 1-byte non-matching prefix.
    const test_common::TempDir tinyDir("decompress");
    const auto tiny = tinyDir.Write("input.log", "{");
    CHECK(DecompressedFile::SniffCodec(tiny) == Codec::None);
}

TEST_CASE("DecompressedFile: CodecName maps every enum value", "[decompressed_file]")
{
    using Codec = DecompressedFile::Codec;
    CHECK(loglib::CodecName(Codec::None) == "none");
    CHECK(loglib::CodecName(Codec::Gzip) == "gzip");
    CHECK(loglib::CodecName(Codec::Bzip2) == "bzip2");
    CHECK(loglib::CodecName(Codec::Xz) == "xz");
    CHECK(loglib::CodecName(Codec::Zstd) == "zstd");
}

// Integration: compressed input -> DecompressedFile ->
// ParseFile with JSON. Row + error counts must match the
// uncompressed reference. Mirrors MainWindow's sniff + decompress +
// FileLineSource + parse flow.
TEST_CASE("DecompressedFile: row-count parity with ParseFile", "[decompressed_file][parse_file]")
{
    constexpr std::size_t LINE_COUNT = 5000;
    std::string jsonl;
    jsonl.reserve(LINE_COUNT * 96);
    for (std::size_t i = 0; i < LINE_COUNT; ++i)
    {
        jsonl += "{\"index\":";
        jsonl += std::to_string(i);
        jsonl += ",\"level\":\"info\",\"msg\":\"decompression parity fixture line\"}\n";
    }

    // Uncompressed reference parse.
    const test_common::TempDir plainFileDir("decompress");
    const auto plainFile = plainFileDir.Write("input.jsonl", jsonl);

    const loglib::FormatSpec format = JsonSpec();
    const auto reference = ParsePath(format, plainFile);
    REQUIRE(reference.data.Lines().size() == LINE_COUNT);
    REQUIRE(reference.errors.empty());

    const auto verifyParity = [&](const std::string &compressed, const std::string &suffix) {
        const test_common::TempDir fixtureDir("decompress");
        const auto fixture = fixtureDir.Write(std::string("input") + suffix, compressed);

        DecompressedFile file = DecompressedFile::Open(fixture, {});
        REQUIRE(file.WasDecompressed());

        const auto result = ParsePath(format, file.EffectivePath());
        CHECK(result.data.Lines().size() == reference.data.Lines().size());
        CHECK(result.errors.size() == reference.errors.size());
    };

    SECTION("gzip")
    {
        verifyParity(test_common::Compress(test_common::Codec::Gzip, jsonl), ".jsonl.gz");
    }
    SECTION("bzip2")
    {
        verifyParity(test_common::Compress(test_common::Codec::Bzip2, jsonl), ".jsonl.bz2");
    }
    SECTION("xz")
    {
        verifyParity(test_common::Compress(test_common::Codec::Xz, jsonl), ".jsonl.xz");
    }
    SECTION("zstd")
    {
        verifyParity(test_common::Compress(test_common::Codec::Zstd, jsonl), ".jsonl.zst");
    }
}
