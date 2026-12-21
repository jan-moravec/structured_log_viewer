#include <loglib_test/common.hpp>
#include <loglib_test/parse_only.hpp>

#include <loglib/core/error.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/input/decompressed_file.hpp>
#include <loglib/parse/parse.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <bzlib.h>
#include <lzma.h>
#include <zlib.h>
#include <zstd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>
#include <vector>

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

/// RAII fixture with a unique on-disk path removed on destruction.
/// Used for raw-byte writes (compressed streams); `TestLogFile` is
/// text-oriented.
class TempBinaryFile
{
public:
    explicit TempBinaryFile(const std::string &suffix)
    {
        std::random_device rd;
        const std::uint64_t r = (static_cast<std::uint64_t>(rd()) << 32) | rd();
        std::ostringstream name;
        name << "slv-test-" << std::hex << r << suffix;
        mPath = std::filesystem::temp_directory_path() / name.str();
    }

    ~TempBinaryFile()
    {
        std::error_code ec;
        std::filesystem::remove(mPath, ec);
    }

    TempBinaryFile(const TempBinaryFile &) = delete;
    TempBinaryFile &operator=(const TempBinaryFile &) = delete;

    const std::filesystem::path &Path() const noexcept
    {
        return mPath;
    }

    void WriteBytes(const std::vector<std::uint8_t> &bytes) const
    {
        std::ofstream out(mPath, std::ios::binary);
        REQUIRE(out.is_open());
        out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    std::vector<std::uint8_t> ReadBytes() const
    {
        std::ifstream in(mPath, std::ios::binary);
        REQUIRE(in.is_open());
        return {(std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()};
    }

private:
    std::filesystem::path mPath;
};

// --- reference in-test compressors --------------------------------------

std::vector<std::uint8_t> CompressGzip(const std::string &input)
{
    z_stream strm{};
    // windowBits = 15 + 16: gzip framing (raw deflate + gzip header).
    REQUIRE(::deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    std::vector<std::uint8_t> out;
    out.resize(::deflateBound(&strm, static_cast<uLong>(input.size())));
    // zlib's `deflate` takes non-const `next_in`; cast kept for
    // portability across zlib header vintages.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    strm.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(input.data()));
    strm.avail_in = static_cast<uInt>(input.size());
    strm.next_out = out.data();
    strm.avail_out = static_cast<uInt>(out.size());
    const int rc = ::deflate(&strm, Z_FINISH);
    REQUIRE(rc == Z_STREAM_END);
    out.resize(strm.total_out);
    ::deflateEnd(&strm);
    return out;
}

std::vector<std::uint8_t> CompressBzip2(const std::string &input)
{
    // BZ2_bzBuffToBuffCompress needs at least 1% + 600 bytes headroom.
    std::vector<std::uint8_t> out;
    auto outLen = static_cast<unsigned int>(input.size() + (input.size() / 100) + 800);
    out.resize(outLen);
    // `BZ2_bzBuffToBuffCompress` takes non-const `char *`.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    char *inputBuf = const_cast<char *>(input.data());
    const int rc = ::BZ2_bzBuffToBuffCompress(
        reinterpret_cast<char *>(out.data()),
        &outLen,
        inputBuf,
        static_cast<unsigned int>(input.size()),
        9, // block size 900 KB
        0, // silent
        30 // work factor
    );
    REQUIRE(rc == BZ_OK);
    out.resize(outLen);
    return out;
}

std::vector<std::uint8_t> CompressXz(const std::string &input)
{
    lzma_stream strm = LZMA_STREAM_INIT;
    REQUIRE(::lzma_easy_encoder(&strm, 3, LZMA_CHECK_CRC64) == LZMA_OK);
    std::vector<std::uint8_t> out;
    out.resize(input.size() + 1024);
    strm.next_in = reinterpret_cast<const std::uint8_t *>(input.data());
    strm.avail_in = input.size();
    strm.next_out = out.data();
    strm.avail_out = out.size();
    lzma_ret rc = LZMA_OK;
    while (rc != LZMA_STREAM_END)
    {
        if (strm.avail_out == 0)
        {
            const std::size_t was = out.size();
            out.resize(was * 2);
            strm.next_out = out.data() + was;
            strm.avail_out = was;
        }
        rc = ::lzma_code(&strm, LZMA_FINISH);
        REQUIRE((rc == LZMA_OK || rc == LZMA_STREAM_END));
    }
    out.resize(strm.total_out);
    ::lzma_end(&strm);
    return out;
}

std::vector<std::uint8_t> CompressZstd(const std::string &input)
{
    const std::size_t bound = ::ZSTD_compressBound(input.size());
    std::vector<std::uint8_t> out(bound);
    const std::size_t written = ::ZSTD_compress(out.data(), bound, input.data(), input.size(), 3);
    REQUIRE(!::ZSTD_isError(written));
    out.resize(written);
    return out;
}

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

std::string ReadFileContents(const std::filesystem::path &path)
{
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in.is_open());
    return {(std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()};
}

} // namespace

TEST_CASE("DecompressedFile: passthrough for uncompressed input", "[decompressed_file]")
{
    const TempBinaryFile fixture(".log");
    const std::string content = SampleContent(4 * 1024);
    {
        std::ofstream out(fixture.Path(), std::ios::binary);
        REQUIRE(out.is_open());
        out << content;
    }

    DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});

    CHECK(file.DisplayPath() == fixture.Path());
    CHECK(file.EffectivePath() == fixture.Path());
    CHECK_FALSE(file.WasDecompressed());
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::None);
    CHECK(file.CompressedSize() == content.size());
    CHECK(file.DecompressedSize() == 0);
}

TEST_CASE("DecompressedFile: passthrough for empty file", "[decompressed_file]")
{
    const TempBinaryFile fixture(".log");
    fixture.WriteBytes({});

    DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});

    CHECK_FALSE(file.WasDecompressed());
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::None);
    CHECK(file.EffectivePath() == fixture.Path());
    CHECK(file.CompressedSize() == 0);
}

TEST_CASE("DecompressedFile: zstd content keeps its first line", "[decompressed_file]")
{
    const std::string content = "first line\nsecond line\n";
    const TempBinaryFile fixture(".log.zst");
    fixture.WriteBytes(CompressZstd(content));

    const DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});

    CHECK(ReadFileContents(file.EffectivePath()) == content);
    CHECK(file.DecompressedSize() == content.size());
}

TEST_CASE("DecompressedFile: round-trip each codec", "[decompressed_file]")
{
    const std::string content = SampleContent(256 * 1024); // 256 KiB
    const auto verifyRoundTrip =
        [&content](
            DecompressedFile::Codec expected, const std::vector<std::uint8_t> &compressed, const std::string &suffix
        ) {
            const TempBinaryFile fixture(suffix);
            fixture.WriteBytes(compressed);

            DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});
            REQUIRE(file.WasDecompressed());
            CHECK(file.DetectedCodec() == expected);
            CHECK(file.DisplayPath() == fixture.Path());
            CHECK(file.EffectivePath() != fixture.Path());
            CHECK(std::filesystem::exists(file.EffectivePath()));
            CHECK(file.CompressedSize() == compressed.size());
            CHECK(file.DecompressedSize() == content.size());

            const std::string decoded = ReadFileContents(file.EffectivePath());
            CHECK(decoded == content);
        };

    SECTION("gzip")
    {
        verifyRoundTrip(DecompressedFile::Codec::Gzip, CompressGzip(content), ".log.gz");
    }
    SECTION("bzip2")
    {
        verifyRoundTrip(DecompressedFile::Codec::Bzip2, CompressBzip2(content), ".log.bz2");
    }
    SECTION("xz")
    {
        verifyRoundTrip(DecompressedFile::Codec::Xz, CompressXz(content), ".log.xz");
    }
    SECTION("zstd")
    {
        verifyRoundTrip(DecompressedFile::Codec::Zstd, CompressZstd(content), ".log.zst");
    }
}

TEST_CASE("DecompressedFile: detects codec by content, not extension", "[decompressed_file]")
{
    const std::string content = SampleContent(4 * 1024);
    const auto compressed = CompressGzip(content);

    // Non-.gz extension: sniffing must still detect gzip.
    const TempBinaryFile fixture(".log");
    fixture.WriteBytes(compressed);

    DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::Gzip);
    CHECK(file.WasDecompressed());
    CHECK(ReadFileContents(file.EffectivePath()) == content);
}

TEST_CASE("DecompressedFile: multi-member gzip stream", "[decompressed_file]")
{
    const std::string first = "member-one\n";
    const std::string second = "member-two\n";
    auto a = CompressGzip(first);
    const auto b = CompressGzip(second);
    a.insert(a.end(), b.begin(), b.end());

    const TempBinaryFile fixture(".log.gz");
    fixture.WriteBytes(a);

    DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::Gzip);
    CHECK(ReadFileContents(file.EffectivePath()) == first + second);
}

// Large multi-member streams so decoder chunking straddles member
// boundaries. Exercises the concatenation reset AND the pending-
// output drain paths that the tiny multi-member test can't reach.
TEST_CASE("DecompressedFile: large multi-member gzip stream", "[decompressed_file]")
{
    const std::string first = SampleContent(200 * 1024);
    const std::string second = SampleContent(150 * 1024);
    const std::string third = SampleContent(300 * 1024);
    std::vector<std::uint8_t> combined = CompressGzip(first);
    for (const auto &member : {second, third})
    {
        const auto part = CompressGzip(member);
        combined.insert(combined.end(), part.begin(), part.end());
    }

    const TempBinaryFile fixture(".log.gz");
    fixture.WriteBytes(combined);

    DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::Gzip);
    CHECK(file.DecompressedSize() == first.size() + second.size() + third.size());
    std::string expected = first;
    expected += second;
    expected += third;
    CHECK(ReadFileContents(file.EffectivePath()) == expected);
}

TEST_CASE("DecompressedFile: large multi-member bzip2 stream", "[decompressed_file]")
{
    const std::string first = SampleContent(200 * 1024);
    const std::string second = SampleContent(150 * 1024);
    const std::string third = SampleContent(300 * 1024);
    std::vector<std::uint8_t> combined = CompressBzip2(first);
    for (const auto &member : {second, third})
    {
        const auto part = CompressBzip2(member);
        combined.insert(combined.end(), part.begin(), part.end());
    }

    const TempBinaryFile fixture(".log.bz2");
    fixture.WriteBytes(combined);

    DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});
    CHECK(file.DetectedCodec() == DecompressedFile::Codec::Bzip2);
    CHECK(file.DecompressedSize() == first.size() + second.size() + third.size());
    std::string expected = first;
    expected += second;
    expected += third;
    CHECK(ReadFileContents(file.EffectivePath()) == expected);
}

TEST_CASE("DecompressedFile: truncated codec input surfaces an error", "[decompressed_file]")
{
    const std::string content = SampleContent(64 * 1024);

    auto verifyTruncationThrows =
        [&content](const std::vector<std::uint8_t> &compressed, const std::string &suffix, std::size_t truncatedSize) {
            REQUIRE(compressed.size() > truncatedSize);
            const std::vector<std::uint8_t> truncated(
                compressed.begin(), compressed.begin() + static_cast<std::ptrdiff_t>(truncatedSize)
            );

            const TempBinaryFile fixture(suffix);
            fixture.WriteBytes(truncated);

            std::filesystem::path effectiveBefore;
            CHECK_THROWS_AS(
                [&]() {
                    DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});
                    effectiveBefore = file.EffectivePath();
                }(),
                std::runtime_error
            );
            // Can't observe EffectivePath() post-throw, and scanning
            // temp for orphans is unreliable in parallel runs; just
            // check the source file is intact.
            CHECK(std::filesystem::file_size(fixture.Path()) == truncatedSize);
        };

    SECTION("gzip")
    {
        verifyTruncationThrows(CompressGzip(content), ".log.gz", 32);
    }
    SECTION("bzip2")
    {
        verifyTruncationThrows(CompressBzip2(content), ".log.bz2", 32);
    }
    SECTION("xz")
    {
        verifyTruncationThrows(CompressXz(content), ".log.xz", 32);
    }
    SECTION("zstd")
    {
        verifyTruncationThrows(CompressZstd(content), ".log.zst", 32);
    }
}

TEST_CASE("DecompressedFile: corrupted codec input surfaces an error", "[decompressed_file]")
{
    const std::string content = SampleContent(64 * 1024);

    auto verifyCorruptionThrows = [](std::vector<std::uint8_t> bytes, const std::string &suffix) {
        // Flip bytes past every codec's magic + header (offset 24)
        // so detection still routes to the codec but the payload
        // fails.
        REQUIRE(bytes.size() > 32);
        bytes[24] ^= 0xFF;
        bytes[25] ^= 0xFF;
        bytes[26] ^= 0xFF;

        const TempBinaryFile fixture(suffix);
        fixture.WriteBytes(bytes);

        CHECK_THROWS_AS(DecompressedFile::Open(fixture.Path(), {}), std::runtime_error);
    };

    SECTION("gzip")
    {
        verifyCorruptionThrows(CompressGzip(content), ".log.gz");
    }
    SECTION("bzip2")
    {
        verifyCorruptionThrows(CompressBzip2(content), ".log.bz2");
    }
    SECTION("xz")
    {
        verifyCorruptionThrows(CompressXz(content), ".log.xz");
    }
    SECTION("zstd")
    {
        verifyCorruptionThrows(CompressZstd(content), ".log.zst");
    }
}

TEST_CASE("DecompressedFile: destructor removes the temp file", "[decompressed_file]")
{
    const auto compressed = CompressGzip(SampleContent(16 * 1024));
    const TempBinaryFile fixture(".log.gz");
    fixture.WriteBytes(compressed);

    std::filesystem::path effective;
    {
        DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});
        effective = file.EffectivePath();
        REQUIRE(std::filesystem::exists(effective));
    }
    CHECK_FALSE(std::filesystem::exists(effective));
}

TEST_CASE("DecompressedFile: progress callback observations", "[decompressed_file]")
{
    // ~4 MB gives >=60 chunks of 64 KiB, enough firings to see
    // monotonicity clearly.
    const auto compressed = CompressGzip(SampleContent(4 * 1024 * 1024));
    const TempBinaryFile fixture(".log.gz");
    fixture.WriteBytes(compressed);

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
    (void)DecompressedFile::Open(fixture.Path(), options);

    CHECK(callCount >= 1);
    CHECK(lastBytesIn == compressed.size());
    CHECK(observedTotal == compressed.size());
}

TEST_CASE("DecompressedFile: StopToken cancels mid-decompress", "[decompressed_file]")
{
    // Large enough that the cancel lands before natural completion.
    const auto compressed = CompressGzip(SampleContent(32 * 1024 * 1024));
    const TempBinaryFile fixture(".log.gz");
    fixture.WriteBytes(compressed);

    const IsolatedTempDirectory isolatedTemp;

    StopSource stopSource;

    // Fire the stop from the first progress tick to guarantee we cancel
    // mid-decompress, however fast the decompression runs.
    const auto callback = [&stopSource](const DecompressedFile::Progress &) { stopSource.RequestStop(); };

    CHECK_THROWS_AS(
        DecompressedFile::Open(fixture.Path(), {.progress = callback, .stopToken = stopSource.GetToken()}),
        OperationCancelled
    );

    // Cleanup: any temp file created by the worker must be gone;
    // source file intact.
    CHECK(std::filesystem::file_size(fixture.Path()) == compressed.size());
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
    static_assert(!std::is_base_of_v<std::runtime_error, OperationCancelled>);
    static_assert(std::is_base_of_v<std::exception, OperationCancelled>);
    SUCCEED();
}

TEST_CASE("DecompressedFile: zstd skippable-frame prefix detected", "[decompressed_file]")
{
    // RFC 8878 §3.1.2 skippable frame: 32-bit LE magic in
    // `[0x184D2A50, 0x184D2A5F]` + 32-bit LE size + payload. Zstd
    // streams may start with one (dictionary IDs, custom headers).
    // Regression: we used to sniff only the regular frame magic and
    // route these files to the plain-text path.
    const std::string payload = SampleContent(4 * 1024);
    const auto zstd = CompressZstd(payload);

    std::vector<std::uint8_t> withSkippable;
    withSkippable.reserve(zstd.size() + 12);
    // Skippable magic (0x50 variant, matching libzstd's test corpus).
    withSkippable.push_back(0x50);
    withSkippable.push_back(0x2A);
    withSkippable.push_back(0x4D);
    withSkippable.push_back(0x18);
    // Body length: 4 bytes LE.
    withSkippable.push_back(0x04);
    withSkippable.push_back(0x00);
    withSkippable.push_back(0x00);
    withSkippable.push_back(0x00);
    // 4-byte body.
    withSkippable.push_back(0xDE);
    withSkippable.push_back(0xAD);
    withSkippable.push_back(0xBE);
    withSkippable.push_back(0xEF);
    // Real zstd frame.
    withSkippable.insert(withSkippable.end(), zstd.begin(), zstd.end());

    const TempBinaryFile fixture(".log.zst");
    fixture.WriteBytes(withSkippable);

    CHECK(DecompressedFile::SniffCodec(fixture.Path()) == DecompressedFile::Codec::Zstd);

    DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});
    REQUIRE(file.WasDecompressed());
    REQUIRE(file.DetectedCodec() == DecompressedFile::Codec::Zstd);
    CHECK(ReadFileContents(file.EffectivePath()) == payload);
}

TEST_CASE("DecompressedFile: max decompressed size cap trips", "[decompressed_file]")
{
    // Cap below the payload size guarantees a trip on the first
    // output chunk.
    const std::string payload = SampleContent(256 * 1024);
    const auto compressed = CompressGzip(payload);
    const TempBinaryFile fixture(".log.gz");
    fixture.WriteBytes(compressed);

    const IsolatedTempDirectory isolatedTemp;

    DecompressedFile::Options options;
    // 16 KiB cap << 256 KiB payload => trip on the first output chunk.
    options.maxDecompressedBytes = 16 * 1024;

    CHECK_THROWS_AS(DecompressedFile::Open(fixture.Path(), options), loglib::LimitError);

    // Partial temp cleaned up on unwind, same as the cancel path.
    CHECK(std::filesystem::is_empty(std::filesystem::temp_directory_path()));
}

TEST_CASE("DecompressedFile: max decompressed size cap of 0 is disabled", "[decompressed_file]")
{
    // 0 disables the cap per the Options documentation. Regression guard
    // against a `> 0` -> `>= 0` off-by-one that would reject
    // every decompress.
    const std::string payload = SampleContent(4 * 1024);
    const auto compressed = CompressGzip(payload);
    const TempBinaryFile fixture(".log.gz");
    fixture.WriteBytes(compressed);

    DecompressedFile::Options options;
    options.maxDecompressedBytes = 0;
    const DecompressedFile file = DecompressedFile::Open(fixture.Path(), options);
    REQUIRE(file.WasDecompressed());
    CHECK(ReadFileContents(file.EffectivePath()) == payload);
}

TEST_CASE("DecompressedFile: move-construct transfers temp-file ownership", "[decompressed_file]")
{
    // Regression guard: after move, the destination owns the temp
    // file and the source must NOT unlink it. Historical bug
    // shapes: shallow move (both own -> double-delete) or missing
    // source-clear (source's dtor unlinks the file dst still reads).
    const std::string payload = SampleContent(64 * 1024);
    const auto compressed = CompressGzip(payload);
    const TempBinaryFile fixture(".log.gz");
    fixture.WriteBytes(compressed);

    std::filesystem::path effective;
    {
        DecompressedFile src = DecompressedFile::Open(fixture.Path(), {});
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
    const auto compressed = CompressGzip(payload);
    const TempBinaryFile fixture(".log.gz");
    fixture.WriteBytes(compressed);

    std::filesystem::path srcEffective;
    std::filesystem::path dstOriginal;
    {
        DecompressedFile src = DecompressedFile::Open(fixture.Path(), {});
        REQUIRE(src.WasDecompressed());
        srcEffective = src.EffectivePath();
        REQUIRE(std::filesystem::exists(srcEffective));

        DecompressedFile dst = DecompressedFile::Open(fixture.Path(), {});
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
    const auto compressed = CompressGzip(payload);
    const TempBinaryFile fixture(".log.gz");
    fixture.WriteBytes(compressed);

    std::filesystem::path tempPath;
    {
        auto file = std::make_shared<DecompressedFile>(DecompressedFile::Open(fixture.Path(), {}));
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
    const TempBinaryFile empty(".log");
    empty.WriteBytes({});
    CHECK(DecompressedFile::SniffCodec(empty.Path()) == Codec::None);

    // Missing path: `file_size` sets `ec`; must not throw.
    const auto missing = std::filesystem::temp_directory_path() / "slv-test-does-not-exist-8f4b3c2d1e5a.tmp";
    std::error_code ignoreEc;
    std::filesystem::remove(missing, ignoreEc);
    CHECK(DecompressedFile::SniffCodec(missing) == Codec::None);

    // Directory: `file_size` on a directory is an error; must not throw.
    CHECK(DecompressedFile::SniffCodec(std::filesystem::temp_directory_path()) == Codec::None);

    // 1-byte non-matching prefix.
    const TempBinaryFile tiny(".log");
    tiny.WriteBytes({0x7B}); // '{'
    CHECK(DecompressedFile::SniffCodec(tiny.Path()) == Codec::None);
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
    const TempBinaryFile plainFile(".jsonl");
    plainFile.WriteBytes(std::vector<std::uint8_t>(jsonl.begin(), jsonl.end()));

    const loglib::FormatSpec format = JsonSpec();
    const auto reference = loglib_test::ParseFile(format, plainFile.Path());
    REQUIRE(reference.data.Lines().size() == LINE_COUNT);
    REQUIRE(reference.errors.empty());

    auto verifyParity = [&](const std::vector<std::uint8_t> &compressed, const std::string &suffix) {
        const TempBinaryFile fixture(suffix);
        fixture.WriteBytes(compressed);

        DecompressedFile file = DecompressedFile::Open(fixture.Path(), {});
        REQUIRE(file.WasDecompressed());

        const auto result = loglib_test::ParseFile(format, file.EffectivePath());
        CHECK(result.data.Lines().size() == reference.data.Lines().size());
        CHECK(result.errors.size() == reference.errors.size());
    };

    SECTION("gzip")
    {
        verifyParity(CompressGzip(jsonl), ".jsonl.gz");
    }
    SECTION("bzip2")
    {
        verifyParity(CompressBzip2(jsonl), ".jsonl.bz2");
    }
    SECTION("xz")
    {
        verifyParity(CompressXz(jsonl), ".jsonl.xz");
    }
    SECTION("zstd")
    {
        verifyParity(CompressZstd(jsonl), ".jsonl.zst");
    }
}
