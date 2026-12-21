#pragma once

#include <loglib/config/format_spec.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>
#include <test_common/log_record.hpp>
#include <test_common/temp_dir.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace loglib_test
{

// Streaming-fixture spec: generate and write `count` random records on the
// fly, seeded for reproducibility. Used by the large benchmark so we don't
// materialize millions of `LogRecord`s in RAM. Pass a fixed `baseTime` via
// `bench::DeterministicBenchmarkTimestamps()` for byte-identical fixtures
// across runs and formats.
struct StreamedRecords
{
    std::size_t count = 0;
    std::uint32_t seed = test_common::MakeRandomSeed();
    test_common::TimestampPolicy timestamps{};
};

/** @brief Serializes records in a format: its header line, if it has one, then one line per record. */
[[nodiscard]] std::string SerializeRecords(
    const std::vector<test_common::LogRecord> &records,
    const test_common::LogFormat &format,
    const test_common::RecordSchema &schema = {}
);

/**
 * @brief A source over text in memory, with no line offsets yet, so a parse fills them in as it does for a file.
 *
 * Use it for tests whose subject is not the file itself. The display name is the path the source reports.
 */
[[nodiscard]] std::unique_ptr<loglib::FileLineSource> MemorySource(
    std::string text, std::string_view displayName = "memory.log"
);

/**
 * @brief A source over text in memory whose line offsets are already recorded.
 *
 * Use it to build LogLine values by hand and read their raw text. A parse of this source asserts, because the offsets
 * are already there; parse a MemorySource instead.
 */
[[nodiscard]] std::unique_ptr<loglib::FileLineSource> IndexedMemorySource(
    std::string text, std::string_view displayName = "memory.log"
);

/** @brief A source over a file on disk whose line offsets are already recorded. The same rule as above applies. */
[[nodiscard]] std::unique_ptr<loglib::FileLineSource> IndexedFileSource(const std::filesystem::path &path);

/**
 * @brief A generated log file in a temporary folder of its own, removed with the object.
 *
 * The streamed form writes records as it generates them, so a million-row fixture never sits in memory; the benchmarks
 * use it. The other form writes records the test already holds. Keep those records in the test if it checks them.
 */
class GeneratedLogFile
{
public:
    GeneratedLogFile(
        std::string_view fileName,
        StreamedRecords records,
        const test_common::LogFormat &format,
        const test_common::RecordSchema &schema = {}
    );
    GeneratedLogFile(
        std::string_view fileName,
        const std::vector<test_common::LogRecord> &records,
        const test_common::LogFormat &format,
        const test_common::RecordSchema &schema = {}
    );

    [[nodiscard]] const std::filesystem::path &Path() const noexcept
    {
        return mPath;
    }

    [[nodiscard]] std::size_t RecordCount() const noexcept
    {
        return mRecordCount;
    }

private:
    test_common::TempDir mDirectory;
    std::filesystem::path mPath;
    std::size_t mRecordCount = 0;
};

/// The offsets a parser records for text: one past each line feed, and for a last line without a line feed, the text
/// size plus one.
[[nodiscard]] std::vector<std::uint64_t> LineEndOffsets(std::string_view text);

/// The format specs tests parse with most.
[[nodiscard]] inline loglib::FormatSpec JsonSpec()
{
    return loglib::FormatSpec{.format = loglib::LogFormat::Json};
}

[[nodiscard]] inline loglib::FormatSpec LogfmtSpec(bool multiline = true)
{
    return loglib::FormatSpec{
        .format = loglib::LogFormat::Logfmt,
        .continuation = multiline ? loglib::ContinuationMode::Indented : loglib::ContinuationMode::None,
    };
}

[[nodiscard]] inline loglib::FormatSpec CsvSpec()
{
    return loglib::FormatSpec{.format = loglib::LogFormat::Csv};
}

[[nodiscard]] inline loglib::FormatSpec RegexSpec(
    loglib::RegexSettings settings, loglib::ContinuationMode continuation = loglib::ContinuationMode::None
)
{
    return loglib::FormatSpec{
        .format = loglib::LogFormat::Regex,
        .regex = std::move(settings),
        .continuation = continuation,
    };
}

/// Serves a string through the BytesProducer interface, optionally in chunks of chunkSize bytes. Parser and detection
/// tests use it to feed bytes without a socket or a file.
///
/// By default the stream ends after the last byte, and WaitForBytes returns at once because the bytes are always there.
/// With Ending::OnStop the stream stays open until Stop, which models a live source that is idle. Then WaitForBytes
/// blocks until Append, Stop or the timeout, and WaitCalls counts the calls so a test can wait until the reader is
/// parked in a wait.
class InMemoryBytesProducer final : public loglib::BytesProducer
{
public:
    enum class Ending : std::uint8_t
    {
        AfterLastByte,
        OnStop,
    };

    explicit InMemoryBytesProducer(
        std::string bytes, std::size_t chunkSize = std::string::npos, Ending ending = Ending::AfterLastByte
    )
        : mBytes(std::move(bytes)), mChunkSize(chunkSize), mEnding(ending)
    {
    }

    std::size_t Read(std::span<char> buffer) override
    {
        const std::scoped_lock lock(mLock);
        if (mStopped)
        {
            return 0;
        }
        const std::size_t give = std::min({mBytes.size() - mCursor, buffer.size(), mChunkSize});
        std::copy_n(mBytes.data() + mCursor, give, buffer.data());
        mCursor += give;
        return give;
    }

    void WaitForBytes(std::chrono::milliseconds timeout) override
    {
        std::unique_lock lock(mLock);
        ++mWaitCalls;
        mCv.wait_for(lock, timeout, [&] { return mStopped || mCursor < mBytes.size() || ClosedLocked(); });
    }

    void Stop() noexcept override
    {
        {
            const std::scoped_lock lock(mLock);
            mStopped = true;
        }
        mCv.notify_all();
    }

    [[nodiscard]] bool IsClosed() const noexcept override
    {
        const std::scoped_lock lock(mLock);
        return mStopped || ClosedLocked();
    }

    [[nodiscard]] std::string DisplayName() const override
    {
        return "in-memory";
    }

    /// Makes more bytes readable and wakes a reader parked in WaitForBytes.
    void Append(std::string_view more)
    {
        {
            const std::scoped_lock lock(mLock);
            mBytes.append(more);
        }
        mCv.notify_all();
    }

    /// Ends the stream after the bytes appended so far, as the default ending does.
    void Finish()
    {
        {
            const std::scoped_lock lock(mLock);
            mEnding = Ending::AfterLastByte;
        }
        mCv.notify_all();
    }

    /// How many times WaitForBytes was called.
    [[nodiscard]] std::size_t WaitCalls() const
    {
        const std::scoped_lock lock(mLock);
        return mWaitCalls;
    }

private:
    [[nodiscard]] bool ClosedLocked() const noexcept
    {
        return mEnding == Ending::AfterLastByte && mCursor >= mBytes.size();
    }

    mutable std::mutex mLock;
    std::condition_variable mCv;
    std::string mBytes;
    std::size_t mChunkSize;
    Ending mEnding;
    std::size_t mCursor = 0;
    std::size_t mWaitCalls = 0;
    bool mStopped = false;
};

void InitializeTimezoneData();

/// The zone that tests and benchmarks use for display, loaded from the staged tzdata on first use. It follows the
/// machine's zone, as the application does.
[[nodiscard]] const loglib::TimeZoneContext &TestTimeZone();

[[nodiscard]] std::filesystem::path FindTestTzdata();

/// Look up a shipped `loglib::RegexTemplate` by exact display name.
/// Small linear scan (~30 entries, only used in test setup).
/// Returns nullptr when @p name matches no built-in so the caller
/// can REQUIRE non-null with a clear error message. Shared between
/// the synthesizer round-trip tests and the per-template
/// `[regex_parser][large]` benchmarks so both look up the same
/// source-of-truth pattern.
inline const loglib::RegexTemplate *FindTemplateByName(std::string_view name) noexcept
{
    for (const auto &tmpl : loglib::RegexTemplateCatalog::Builtin().Builtins())
    {
        if (tmpl.name == name)
        {
            return &tmpl;
        }
    }
    return nullptr;
}

/**
 * Returns whether a temporary sibling of path exists: a file in its folder that starts with its name and ends in .tmp.
 */
inline bool HasTempSiblings(const std::filesystem::path &path)
{
    const std::filesystem::path parent = path.parent_path();
    std::error_code error;
    if (!std::filesystem::exists(parent, error))
    {
        return false;
    }
    const std::string basename = path.filename().string();
    const std::filesystem::directory_iterator iter(parent, error);
    return std::ranges::any_of(iter, [&basename](const std::filesystem::directory_entry &entry) {
        const std::string name = entry.path().filename().string();
        return name != basename && name.starts_with(basename) && name.ends_with(".tmp");
    });
}

} // namespace loglib_test
