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

using namespace loglib;
using namespace loglib_test;

namespace
{

/** Points the temporary directory of this process at a private folder, so a test can count its own temporary files. */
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
    // A fixed seed, so the content is the same in every run.
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed)
    std::mt19937 gen(42);
    while (out.size() < targetBytes)
    {
        // Repeated text mixed with random text, so no codec can shrink it to nothing. The lines are JSON, so a test can
        // parse them.
        out += "{\"index\":";
        out += std::to_string(gen());
        out += ",\"msg\":\"decompression fixture line - hello world hello world\"}\n";
    }
    return out;
}

} // namespace

TEST_CASE("DecompressedFile passes an uncompressed input through", "[decompressed_file]")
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

TEST_CASE("DecompressedFile passes an empty file through", "[decompressed_file]")
{
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log", "");

    DecompressedFile file = DecompressedFile::Open(fixture, {});

    CHECK_FALSE(file.WasDecompressed());
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::None);
    CHECK(file.EffectivePath() == fixture);
    CHECK(file.CompressedSize() == 0);
}

TEST_CASE("DecompressedFile keeps the first line of zstd content", "[decompressed_file]")
{
    const std::string content = "first line\nsecond line\n";
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.zst", test_common::Compress(test_common::Codec::Zstd, content));

    const DecompressedFile file = DecompressedFile::Open(fixture, {});

    CHECK(test_common::ReadFile(file.EffectivePath()) == content);
    CHECK(file.DecompressedSize() == content.size());
}

TEST_CASE("Every codec survives a round trip through DecompressedFile", "[decompressed_file]")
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

TEST_CASE("DecompressedFile detects the codec from the content, not the extension", "[decompressed_file]")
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

TEST_CASE("DecompressedFile reads a gzip stream with several members", "[decompressed_file]")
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

/** The members are large, so the decoder chunks straddle their boundaries and its pending output has to be drained. */
TEST_CASE("DecompressedFile reads a large gzip stream with several members", "[decompressed_file]")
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

TEST_CASE("DecompressedFile reads a large bzip2 stream with several members", "[decompressed_file]")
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

TEST_CASE("Truncated compressed input is an error", "[decompressed_file]")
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
                    const DecompressedFile file = DecompressedFile::Open(fixture, {});
                    effectiveBefore = file.EffectivePath();
                }(),
                FormatError,
                Catch::Matchers::MessageMatches(
                    Catch::Matchers::ContainsSubstring("Unexpected EOF") ||
                    Catch::Matchers::ContainsSubstring("xz decode error")
                )
            );
            // The temporary file of a failed load cannot be named, and other tests use the folder, so only the source
            // is checked.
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

TEST_CASE("Corrupted compressed input is an error", "[decompressed_file]")
{
    const std::string content = SampleContent(64 * 1024);

    const auto verifyCorruptionThrows = [](std::string bytes, const std::string &suffix) {
        // The flipped bytes are past the magic number and header of every codec, so the codec is detected and its
        // payload fails.
        REQUIRE(bytes.size() > 32);
        for (const std::size_t i : {std::size_t{24}, std::size_t{25}, std::size_t{26}})
        {
            bytes[i] = static_cast<char>(static_cast<unsigned char>(bytes[i]) ^ 0xFFU);
        }

        const test_common::TempDir fixtureDir("decompress");
        const auto fixture = fixtureDir.Write(std::string("input") + suffix, bytes);

        CHECK_THROWS_MATCHES(
            DecompressedFile::Open(fixture, {}),
            FormatError,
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

TEST_CASE("The destructor of DecompressedFile removes the temporary file", "[decompressed_file]")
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

TEST_CASE("DecompressedFile reports progress while it decompresses", "[decompressed_file]")
{
    // About 4 MB, so there are dozens of chunks and progress reports to compare.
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

TEST_CASE("A stop token cancels a decompression that is running", "[decompressed_file]")
{
    // Large enough that the cancel lands before natural completion.
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, SampleContent(32 * 1024 * 1024));
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", compressed);

    const IsolatedTempDirectory isolatedTemp;

    StopSource stopSource;

    // The stop comes with the first progress report, so it lands in the middle however fast the machine is.
    const auto callback = [&stopSource](const DecompressedFile::Progress &) { stopSource.RequestStop(); };

    CHECK_THROWS_AS(
        DecompressedFile::Open(fixture, {.progress = callback, .stopToken = stopSource.GetToken()}), OperationCancelled
    );

    // The source file is left as it was.
    CHECK(std::filesystem::file_size(fixture) == compressed.size());
    CHECK(std::filesystem::is_empty(std::filesystem::temp_directory_path()));
}

TEST_CASE("OperationCancelled is not a std::runtime_error", "[decompressed_file]")
{
    // The application catches OperationCancelled before std::exception to tell a cancel from a failure, so it must not
    // be a runtime_error.
    STATIC_REQUIRE(!std::is_base_of_v<std::runtime_error, OperationCancelled>);
    STATIC_REQUIRE(std::is_base_of_v<std::exception, OperationCancelled>);
}

TEST_CASE("DecompressedFile detects zstd behind a skippable frame", "[decompressed_file]")
{
    // A zstd stream may start with a skippable frame: a magic number from 0x184D2A50 to 0x184D2A5F, a size and that
    // many bytes. The regular frame magic then comes later.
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

TEST_CASE("DecompressedFile stops at the maximum decompressed size", "[decompressed_file]")
{
    // The limit is below the payload, so the first output chunk passes it.
    const std::string payload = SampleContent(256 * 1024);
    const auto compressed = test_common::Compress(test_common::Codec::Gzip, payload);
    const test_common::TempDir fixtureDir("decompress");
    const auto fixture = fixtureDir.Write("input.log.gz", compressed);

    const IsolatedTempDirectory isolatedTemp;

    DecompressedFile::Options options;
    // 16 KiB cap << 256 KiB payload => trip on the first output chunk.
    options.maxDecompressedBytes = 16 * 1024;

    CHECK_THROWS_AS(DecompressedFile::Open(fixture, options), LimitError);

    // Partial temp cleaned up on unwind, same as the cancel path.
    CHECK(std::filesystem::is_empty(std::filesystem::temp_directory_path()));
}

TEST_CASE("A maximum decompressed size of 0 sets no limit", "[decompressed_file]")
{
    // 0 means no limit, not a limit of nothing.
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

TEST_CASE("Moving a DecompressedFile hands over the temporary file", "[decompressed_file]")
{
    // After the move only the destination owns the temporary file. The source must neither remove it nor keep a claim
    // on it.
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
        // The source is destroyed at the end of this scope and must leave the file.
        CHECK(dst.EffectivePath() == effective);
        CHECK(std::filesystem::exists(effective));
    }
    // Both destroyed -> temp file gone.
    CHECK_FALSE(std::filesystem::exists(effective));
}

TEST_CASE("Move assignment of a DecompressedFile releases its own temporary file", "[decompressed_file]")
{
    // The assignment must remove the file that the destination owned before, or it stays behind.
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
        CHECK_FALSE(std::filesystem::exists(dstOriginal)); // released
        CHECK(dst.EffectivePath() == srcEffective);        // adopted
        CHECK(std::filesystem::exists(srcEffective));
    }
    CHECK_FALSE(std::filesystem::exists(srcEffective));
    CHECK_FALSE(std::filesystem::exists(dstOriginal));
}

TEST_CASE("A lifetime anchor removes the temporary file when its FileLineSource is destroyed", "[decompressed_file]")
{
    // The application keeps the file alive with an anchor on the source. The anchor has to outlive the mapping, or
    // Windows cannot remove the file.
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

        auto logFile = std::make_unique<FileLineSource>(tempPath);
        logFile->AttachLifetimeAnchor(std::move(file));

        // Alive FileLineSource -> temp file survives (mmap holds a handle).
        CHECK(std::filesystem::exists(tempPath));
    }
    // The source unmaps the file before it releases the anchor.
    CHECK_FALSE(std::filesystem::exists(tempPath));
}

TEST_CASE("CodecOfHead finds the codec from the first bytes of a stream", "[decompressed_file]")
{
    using Codec = DecompressedFile::Codec;
    CHECK(DecompressedFile::CodecOfHead(test_common::Compress(test_common::Codec::Gzip, "text")) == Codec::Gzip);
    CHECK(DecompressedFile::CodecOfHead(test_common::Compress(test_common::Codec::Zstd, "text")) == Codec::Zstd);
    CHECK(DecompressedFile::CodecOfHead("{\"level\":\"info\"}\n") == Codec::None);
    CHECK(DecompressedFile::CodecOfHead("") == Codec::None);
}

TEST_CASE("SniffCodec reports no codec for an empty or missing file", "[decompressed_file]")
{
    // The application asks this before it decides how to open a file, so any read failure has to give no codec and
    // leave the error to the open.
    using Codec = DecompressedFile::Codec;

    // Empty file: cannot hold any codec's header.
    const test_common::TempDir emptyDir("decompress");
    const auto empty = emptyDir.Write("input.log", "");
    CHECK(DecompressedFile::SniffCodec(empty) == Codec::None);

    // A missing path must not throw.
    const auto missing = std::filesystem::temp_directory_path() / "slv-test-does-not-exist-8f4b3c2d1e5a.tmp";
    std::error_code ignoreEc;
    std::filesystem::remove(missing, ignoreEc);
    CHECK(DecompressedFile::SniffCodec(missing) == Codec::None);

    // A directory must not throw.
    CHECK(DecompressedFile::SniffCodec(std::filesystem::temp_directory_path()) == Codec::None);

    // 1-byte non-matching prefix.
    const test_common::TempDir tinyDir("decompress");
    const auto tiny = tinyDir.Write("input.log", "{");
    CHECK(DecompressedFile::SniffCodec(tiny) == Codec::None);
}

TEST_CASE("CodecName names every codec", "[decompressed_file]")
{
    using Codec = DecompressedFile::Codec;
    CHECK(CodecName(Codec::None) == "none");
    CHECK(CodecName(Codec::Gzip) == "gzip");
    CHECK(CodecName(Codec::Bzip2) == "bzip2");
    CHECK(CodecName(Codec::Xz) == "xz");
    CHECK(CodecName(Codec::Zstd) == "zstd");
}

/**
 * The application decompresses first and then parses the result, so that has to give the rows and errors of the plain
 * file.
 */
TEST_CASE("A compressed file parses to the same rows as the plain file", "[decompressed_file]")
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

    const FormatSpec format = JsonSpec();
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

TEST_CASE("A missing file and a folder cannot be opened", "[decompressed_file]")
{
    const test_common::TempDir dir("decompress_refused");

    CHECK_THROWS_MATCHES(
        DecompressedFile::Open(dir.Path() / "missing.log", {}),
        IoError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("does not exist"))
    );
    CHECK_THROWS_MATCHES(
        DecompressedFile::Open(dir.Path(), {}),
        IoError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("is a folder"))
    );
}
