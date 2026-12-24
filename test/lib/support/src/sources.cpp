#include <loglib_test/sources.hpp>

#include <test_common/log_generator.hpp>
#include <test_common/temp_dir.hpp>

#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib_test
{

namespace
{

/**
 * Fixture helpers throw instead of using a Catch assertion so the benchmark executable, which has no Catch session,
 * can use them too. A throw inside a test case still fails that case.
 */
void ThrowIfNotOpen(bool isOpen)
{
    if (!isOpen)
    {
        throw std::runtime_error("could not open the fixture file for writing");
    }
}

/**
 * Opens the path for binary writing, so line feeds are not translated and the offsets match FileLineSource, writes the
 * header of the format if it has one, and returns the stream.
 */
std::ofstream OpenStructuredFile(
    const std::filesystem::path &fsPath, const test_common::LogFormat &format, const test_common::RecordSchema &schema
)
{
    std::ofstream file(fsPath, std::ios::binary | std::ios::trunc);
    ThrowIfNotOpen(file.is_open());
    const std::string header = format.writeHeader(schema);
    if (!header.empty())
    {
        file << header << '\n';
    }
    return file;
}

} // namespace

std::vector<std::uint64_t> LineEndOffsets(std::string_view text)
{
    // One offset per line feed; for an unterminated last line, size + 1 is the
    // virtual terminator (see FileLineSource::RawLine).
    std::vector<std::uint64_t> lineEnds;
    for (std::size_t pos = 0; pos < text.size(); ++pos)
    {
        if (text[pos] == '\n')
        {
            lineEnds.push_back(pos + 1);
        }
    }
    if (!text.empty() && text.back() != '\n')
    {
        lineEnds.push_back(text.size() + 1);
    }
    return lineEnds;
}

std::unique_ptr<loglib::FileLineSource> MemorySource(std::string text, std::string_view displayName)
{
    return loglib::FileLineSource::FromBytes(std::move(text), std::filesystem::path(displayName));
}

std::unique_ptr<loglib::FileLineSource> IndexedMemorySource(std::string text, std::string_view displayName)
{
    const std::vector<std::uint64_t> offsets = LineEndOffsets(text);
    auto source = MemorySource(std::move(text), displayName);
    source->AppendLineOffsets(offsets);
    return source;
}

std::unique_ptr<loglib::FileLineSource> IndexedFileSource(const std::filesystem::path &path)
{
    const std::string content = test_common::ReadFile(path);
    auto source = std::make_unique<loglib::FileLineSource>(path);
    source->AppendLineOffsets(LineEndOffsets(content));
    return source;
}

std::string SerializeRecords(
    const std::vector<test_common::LogRecord> &records,
    const test_common::LogFormat &format,
    const test_common::RecordSchema &schema
)
{
    std::string text;
    const std::string header = format.writeHeader(schema);
    if (!header.empty())
    {
        text += header;
        text += '\n';
    }
    for (const auto &record : records)
    {
        const std::string line = format.writeLine(record);
        assert((line.empty() || line.back() != '\n') && "LogFormat::writeLine must not include trailing newline");
        text += line;
        text += '\n';
    }
    return text;
}

GeneratedLogFile::GeneratedLogFile(
    std::string_view fileName,
    StreamedRecords records,
    const test_common::LogFormat &format,
    const test_common::RecordSchema &schema
)
    : mDirectory("generated"), mPath(mDirectory.Path() / fileName), mRecordCount(records.count)
{
    std::ofstream file = OpenStructuredFile(mPath, format, schema);
    std::mt19937 rng(records.seed);
    for (std::size_t i = 0; i < records.count; ++i)
    {
        const test_common::LogRecord record = test_common::GenerateRandomLogRecord(rng, i, records.timestamps);
        const std::string line = format.writeLine(record);
        // A trailing newline from writeLine would write a blank line after each record, which every parser skips.
        assert((line.empty() || line.back() != '\n') && "LogFormat::writeLine must not include trailing newline");
        file << line << '\n';
    }
    if (!file.good())
    {
        throw std::runtime_error("Failed to write the generated log file: " + mPath.string());
    }
}

GeneratedLogFile::GeneratedLogFile(
    std::string_view fileName,
    const std::vector<test_common::LogRecord> &records,
    const test_common::LogFormat &format,
    const test_common::RecordSchema &schema
)
    : mDirectory("generated"), mPath(mDirectory.Path() / fileName), mRecordCount(records.size())
{
    std::ofstream file(mPath, std::ios::binary | std::ios::trunc);
    ThrowIfNotOpen(file.is_open());
    file << SerializeRecords(records, format, schema);
    if (!file.good())
    {
        throw std::runtime_error("Failed to write the generated log file: " + mPath.string());
    }
}

GeneratedLogFile::GeneratedLogFile(
    std::string_view fileName, std::size_t records, const std::function<void(const std::filesystem::path &)> &write
)
    : mDirectory("generated"), mPath(mDirectory.Path() / fileName), mRecordCount(records)
{
    write(mPath);
}

} // namespace loglib_test
