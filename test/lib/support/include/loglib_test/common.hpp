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

// RAII fixture that serializes `LogRecord`s through a `LogFormat` to disk
// and removes the file on destruction.
//   * materialized ctor: keeps the records so tests can assert on them;
//   * streaming ctor:    generates records on the fly, keeping only count.
//
// When `filePath` is empty, the on-disk name is `test<extension>` derived
// from the format, so simultaneous fixtures of different formats don't
// collide.
class TestStructuredLogFile
{
public:
    TestStructuredLogFile(
        std::vector<test_common::LogRecord> records,
        const test_common::LogFormat &format,
        const test_common::RecordSchema &schema = {},
        std::string filePath = {}
    );
    TestStructuredLogFile(
        StreamedRecords streamed,
        const test_common::LogFormat &format,
        const test_common::RecordSchema &schema = {},
        std::string filePath = {}
    );
    ~TestStructuredLogFile() noexcept;

    const std::string &GetFilePath() const;
    std::size_t RecordCount() const;
    // Populated only on the materialized path; empty for streaming fixtures.
    const std::vector<test_common::LogRecord> &Records() const;

private:
    std::string mFilePath;
    std::filesystem::path mFsPath;
    std::vector<test_common::LogRecord> mRecords;
    std::size_t mRecordCount = 0;
};

class TestLogConfiguration
{
public:
    TestLogConfiguration(std::string filePath = FILE_PATH);
    ~TestLogConfiguration() noexcept;

    const std::string &GetFilePath() const;
    /** Writes a configuration file. A column keeps its type in the file only when its autoDetect flag is off. */
    void Write(const loglib::LogConfiguration &configuration) const;

private:
    static constexpr char FILE_PATH[] = "test_config.json";
    std::string mFilePath;
    std::filesystem::path mFsPath;
};

class TestLogFile
{
public:
    TestLogFile(std::string filePath = FILE_PATH);
    ~TestLogFile() noexcept;

    const std::string &GetFilePath() const;
    void Write(const std::string &content) const;

    /// Maps the file and records its line offsets, as a parse would. Used by
    /// tests that need to pass a `LineSource&` into a `LogLine` ctor. A parse
    /// of such a source asserts, because the offsets are already there; use
    /// the path constructor of `FileLineSource` for that.
    std::unique_ptr<loglib::FileLineSource> CreateFileLineSource() const;

private:
    static constexpr char FILE_PATH[] = "test_file.json";
    std::string mFilePath;
    std::filesystem::path mFsPath;
};

/**
 * A log file held in memory, for tests that would otherwise write a temporary file only to parse it. It has the same
 * calls as TestLogFile, but nothing touches the disk. GetFilePath is the display name of the source, so a comparison
 * with a source's Path works. Tests whose subject is the file itself (detection, paths, mapping) keep TestLogFile.
 */
class MemoryLogFile
{
public:
    explicit MemoryLogFile(std::string displayName = "test_file.json")
        : mDisplayName(std::move(displayName))
    {
    }

    [[nodiscard]] const std::string &GetFilePath() const
    {
        return mDisplayName;
    }

    void Write(const std::string &content) const
    {
        mText = content;
    }

    [[nodiscard]] const std::string &Text() const
    {
        return mText;
    }

    /**
     * A source whose line offsets are already recorded, for tests that build a LogLine by hand and read its raw text. A
     * parse of such a source asserts, because the offsets are already there, so use OpenSource for that.
     */
    [[nodiscard]] std::unique_ptr<loglib::FileLineSource> CreateFileLineSource() const;

    /** A source with no line offsets yet, so a parse fills them in, just as it does for a mapped file. */
    [[nodiscard]] std::unique_ptr<loglib::FileLineSource> OpenSource() const;

private:
    std::string mDisplayName;
    mutable std::string mText;
};

/** The same records as TestStructuredLogFile, serialized in memory. Records and GetFilePath behave as they do there. */
class MemoryStructuredLog
{
public:
    MemoryStructuredLog(
        std::vector<test_common::LogRecord> records,
        const test_common::LogFormat &format,
        const test_common::RecordSchema &schema = {},
        std::string displayName = {}
    );

    [[nodiscard]] const std::string &GetFilePath() const
    {
        return mDisplayName;
    }

    [[nodiscard]] const std::string &Text() const
    {
        return mText;
    }

    [[nodiscard]] std::size_t RecordCount() const
    {
        return mRecords.size();
    }

    [[nodiscard]] const std::vector<test_common::LogRecord> &Records() const
    {
        return mRecords;
    }

    [[nodiscard]] std::unique_ptr<loglib::FileLineSource> OpenSource() const;

private:
    std::string mDisplayName;
    std::string mText;
    std::vector<test_common::LogRecord> mRecords;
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

/// A file source over text held in memory, for tests that would otherwise write a temporary file only to parse it. It
/// has no line offsets yet, so a parse fills them in, just as it does for a mapped file.
[[nodiscard]] std::unique_ptr<loglib::FileLineSource> MemorySource(
    std::string text, std::string_view displayName = "memory.log"
);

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
