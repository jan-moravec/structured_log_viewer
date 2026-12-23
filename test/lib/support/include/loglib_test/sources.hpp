/**
 * @brief Line sources over memory and files, and generated log files, for tests that need input.
 *
 * Most tests need some input without a real log behind it. A MemorySource and its indexed forms serve text from memory,
 * and GeneratedLogFile writes a log file of synthetic records in a temporary folder.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/core/file_line_source.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>
#include <test_common/log_record.hpp>
#include <test_common/temp_dir.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace loglib_test
{

/**
 * @brief Describes records that a GeneratedLogFile makes and writes as it goes.
 *
 * The large benchmarks use it so that millions of records never sit in memory. Set a fixed base time in the timestamp
 * policy, as DeterministicBenchmarkTimestamps does, to get byte-identical files across runs and formats.
 */
struct StreamedRecords
{
    /** @brief The number of records. */
    std::size_t count = 0;
    /** @brief The seed of the random generator. Every caller names it, and prints it when it is a random one. */
    std::uint32_t seed = 0;
    /** @brief How the timestamps are set. */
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
    /** @brief Writes the records of the description to a file of the given name, in the format and the schema. */
    GeneratedLogFile(
        std::string_view fileName,
        StreamedRecords records,
        const test_common::LogFormat &format,
        const test_common::RecordSchema &schema = {}
    );
    /** @brief Writes the given records to a file of the given name, in the format and the schema. */
    GeneratedLogFile(
        std::string_view fileName,
        const std::vector<test_common::LogRecord> &records,
        const test_common::LogFormat &format,
        const test_common::RecordSchema &schema = {}
    );
    /**
     * @brief Has write make a file of the given name with the given number of records, for a shape that has a writer of
     * its own.
     */
    GeneratedLogFile(
        std::string_view fileName, std::size_t records, const std::function<void(const std::filesystem::path &)> &write
    );

    /** @brief The path of the file. */
    [[nodiscard]] const std::filesystem::path &Path() const noexcept
    {
        return mPath;
    }

    /** @brief The number of records written. */
    [[nodiscard]] std::size_t RecordCount() const noexcept
    {
        return mRecordCount;
    }

private:
    test_common::TempDir mDirectory;
    std::filesystem::path mPath;
    std::size_t mRecordCount = 0;
};

/**
 * @brief The offsets a parser records for text: one past each line feed, and for a last line without a line feed, the
 * text size plus one.
 */
[[nodiscard]] std::vector<std::uint64_t> LineEndOffsets(std::string_view text);

/** @brief Thirty logfmt records. Every fourth one continues over more lines, with a blank line among them. */
[[nodiscard]] inline std::string LogfmtWithContinuations()
{
    std::string bytes;
    for (int i = 0; i < 30; ++i)
    {
        bytes += "level=info n=" + std::to_string(i) + " msg=\"row " + std::to_string(i) + "\"\n";
        if (i % 4 == 0)
        {
            bytes += "  continuation of " + std::to_string(i) + "\n\n  and more\n";
        }
    }
    return bytes;
}

} // namespace loglib_test
