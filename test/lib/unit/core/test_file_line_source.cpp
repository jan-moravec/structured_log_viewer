#include <loglib_test/sources.hpp>
#include <test_common/temp_dir.hpp>

#include <loglib/core/error.hpp>
#include <loglib/core/file_line_source.hpp>

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace loglib;
using namespace loglib_test;

TEST_CASE("FileLineSource reports the file path", "[file_line_source]")
{
    const test_common::TempDir testLogFileDir("testlogfile");
    const std::filesystem::path testLogFilePath = testLogFileDir.Write("test_file.json", "hello\n");

    const FileLineSource source(testLogFilePath);
    CHECK(source.Path() == testLogFilePath);
}

TEST_CASE("The two-path constructor of FileLineSource maps one file and reports another", "[file_line_source]")
{
    const test_common::TempDir testLogFileDir("testlogfile");
    const std::filesystem::path testLogFilePath = testLogFileDir.Write("test_file.json", "hello\n");

    const FileLineSource source(testLogFilePath, "logical.log");
    CHECK(source.Path() == std::filesystem::path("logical.log"));
    CHECK(source.StableBytes().size() == 6);
}

TEST_CASE("FileLineSource throws IoError when the file does not exist", "[file_line_source]")
{
    CHECK_THROWS_AS(FileLineSource("non_existent_file.txt"), IoError);
}

TEST_CASE("FileLineSource returns each line without its carriage return", "[file_line_source]")
{
    const std::string testLogFileText = "Line 1\nLine 2\nLine 3\n";

    const auto source = IndexedMemorySource(testLogFileText);

    CHECK(source->LineCount() == 3);
    CHECK(source->RawLine(0) == "Line 1");
    CHECK(source->RawLine(1) == "Line 2");
    CHECK(source->RawLine(2) == "Line 3");
}

TEST_CASE("FileLineSource strips CRLF line endings", "[file_line_source]")
{
    // Byte offsets and CRLF stripping must work regardless of the host's line-ending conventions.
    const std::string testLogFileText = "Line 1\r\nLine 2\r\nLine 3\r\n";

    const auto source = IndexedMemorySource(testLogFileText);

    CHECK(source->RawLine(0) == "Line 1");
    CHECK(source->RawLine(1) == "Line 2");
    CHECK(source->RawLine(2) == "Line 3");
}

TEST_CASE("FileLineSource reads a last line without a trailing newline", "[file_line_source]")
{
    // The parsers push a virtual terminator one byte past the end for such a line.
    const std::string testLogFileText = "Line 1\nLine 2";

    const auto source = IndexedMemorySource(testLogFileText);

    CHECK(source->LineCount() == 2);
    CHECK(source->RawLine(0) == "Line 1");
    CHECK(source->RawLine(1) == "Line 2");
}

TEST_CASE("FileLineSource maps no bytes for an empty file", "[file_line_source]")
{
    const test_common::TempDir testLogFileDir("testlogfile");
    const std::filesystem::path testLogFilePath = testLogFileDir.Write("test_file.json", "");

    const FileLineSource source(testLogFilePath);
    CHECK(source.Path() == testLogFilePath);
    CHECK(source.StableBytes().empty());
    CHECK(source.StableBytes().empty());
    CHECK(source.LineCount() == 0);
}

TEST_CASE("A large file can be deleted as soon as its FileLineSource is gone", "[file_line_source]")
{
    // Windows refuses to delete a mapped file. The source loads it on a thread there, which has to stop first.
    const test_common::TempDir testLogFileDir("testlogfile");
    const std::filesystem::path path = testLogFileDir.Write("large.json", std::string(size_t{20} * 1024 * 1024, 'x'));
    {
        const FileLineSource source(path);
        CHECK(source.StableBytes().size() == size_t{20} * 1024 * 1024);
    }
    CHECK(std::filesystem::remove(path));
}

TEST_CASE("FileLineSource returns the joined bytes of a multi-line record", "[file_line_source]")
{
    const std::string testLogFileText = "level=info msg=first\n"
                                        "\tframe A1\n"
                                        "\tframe A2\n"
                                        "level=warn msg=second\n"
                                        "\tframe B1\n";

    const auto source = IndexedMemorySource(testLogFileText);
    REQUIRE(source->LineCount() == 5);
    CHECK_FALSE(source->HasMultiLineRecords());

    source->RegisterMultiLineRecord(0, 2);
    source->RegisterMultiLineRecord(3, 4);
    CHECK(source->HasMultiLineRecords());

    CHECK(source->RawLine(0) == "level=info msg=first\n\tframe A1\n\tframe A2");
    CHECK(source->RawLine(3) == "level=warn msg=second\n\tframe B1");

    // The continuation lines keep their own text.
    CHECK(source->RawLine(1) == "\tframe A1");
    CHECK(source->RawLine(2) == "\tframe A2");
    CHECK(source->RawLine(4) == "\tframe B1");
}

TEST_CASE("A span of one line is not a multi-line record", "[file_line_source]")
{
    const std::string testLogFileText = "Line 1\nLine 2\nLine 3\n";

    const auto source = IndexedMemorySource(testLogFileText);
    source->RegisterMultiLineRecord(1, 1);

    CHECK_FALSE(source->HasMultiLineRecords());
    CHECK(source->RawLine(0) == "Line 1");
    CHECK(source->RawLine(1) == "Line 2");
    CHECK(source->RawLine(2) == "Line 3");
}

TEST_CASE("ResolveSlice of FileLineSource indexes into the mapped bytes", "[file_line_source]")
{
    const test_common::TempDir testLogFileDir("testlogfile");
    const std::string content = "abcdef\nghijkl\n";
    const std::filesystem::path testLogFilePath = testLogFileDir.Write("test_file.json", content);

    const FileLineSource source(testLogFilePath);
    REQUIRE(source.StableBytes().size() == content.size());

    CHECK_FALSE(source.StableBytes().empty());

    CHECK(source.ResolveSlice(0, 6, /*lineId=*/0) == "abcdef");
    CHECK(source.ResolveSlice(7, 6, /*lineId=*/1) == "ghijkl");
    CHECK(source.ResolveSlice(0, static_cast<uint32_t>(content.size()), /*lineId=*/0) == content);

    // Out-of-range queries return an empty view (not UB).
    CHECK(source.ResolveSlice(0, 1024, /*lineId=*/0).empty());
    CHECK(source.ResolveSlice(content.size() + 1, 1, /*lineId=*/0).empty());
}

TEST_CASE("ResolveOwned of FileLineSource indexes into the owned string arena", "[file_line_source]")
{
    const test_common::TempDir testLogFileDir("testlogfile");
    const std::filesystem::path testLogFilePath = testLogFileDir.Write("test_file.json", "x\n");

    FileLineSource source(testLogFilePath);

    const auto firstOffset = source.AppendOwnedBytes("first");
    const auto secondOffset = source.AppendOwnedBytes("second");
    REQUIRE(firstOffset == 0);
    REQUIRE(secondOffset == 5);

    CHECK(source.ResolveOwned(firstOffset, 5, /*lineId=*/0) == "first");
    CHECK(source.ResolveOwned(secondOffset, 6, /*lineId=*/0) == "second");

    // Out-of-range queries return an empty view.
    CHECK(source.ResolveOwned(0, 1024, /*lineId=*/0).empty());
    CHECK(source.ResolveOwned(1024, 1, /*lineId=*/0).empty());
}

/**
 * A second anchor must not release the first. Each one can hold a temporary file that has to live as long as the
 * mapping.
 */
TEST_CASE("FileLineSource keeps every lifetime anchor it is given", "[file_line_source]")
{
    const test_common::TempDir testLogFileDir("testlogfile");
    const std::filesystem::path testLogFilePath = testLogFileDir.Write("test_file.json", "Line 1\nLine 2\n");

    struct Sentinel
    {
        int *counter;
        explicit Sentinel(int *c)
            : counter(c)
        {
        }
        ~Sentinel()
        {
            ++(*counter);
        }
        Sentinel(const Sentinel &) = delete;
        Sentinel &operator=(const Sentinel &) = delete;
        Sentinel(Sentinel &&) = delete;
        Sentinel &operator=(Sentinel &&) = delete;
    };

    int firstDestructed = 0;
    int secondDestructed = 0;
    {
        FileLineSource source(testLogFilePath);

        auto first = std::make_shared<Sentinel>(&firstDestructed);
        auto second = std::make_shared<Sentinel>(&secondDestructed);

        source.AttachLifetimeAnchor(first);
        source.AttachLifetimeAnchor(second);

        // Drop the local shared_ptrs; the source's composed anchor is now the sole owner of both sentinels.
        first.reset();
        second.reset();

        CHECK(firstDestructed == 0);
        CHECK(secondDestructed == 0);
    }

    // Each sentinel was destroyed once, so both anchors lived as long as the source.
    CHECK(firstDestructed == 1);
    CHECK(secondDestructed == 1);
}

TEST_CASE("FileLineSource::FromBytes serves the given bytes", "[file_line_source]")
{
    const std::string content = "abcdef\nghijkl\n";
    const auto source = FileLineSource::FromBytes(content, "memory.log");

    CHECK(source->Path() == std::filesystem::path("memory.log"));
    CHECK_FALSE(source->StableBytes().empty());
    REQUIRE(source->StableBytes().size() == content.size());
    CHECK(std::string_view(source->StableBytes().data(), source->StableBytes().size()) == content);

    CHECK(source->ResolveSlice(0, 6, /*lineId=*/0) == "abcdef");
    CHECK(source->ResolveSlice(7, 6, /*lineId=*/1) == "ghijkl");
    CHECK(source->ResolveSlice(0, 1024, /*lineId=*/0).empty());

    // A fresh source has no line offsets; a parse or the caller adds them.
    CHECK(source->LineCount() == 0);
    source->AppendLineOffsets(LineEndOffsets(content));
    CHECK(source->LineCount() == 2);
    CHECK(source->RawLine(0) == "abcdef");
    CHECK(source->RawLine(1) == "ghijkl");
}

TEST_CASE("FileLineSource::FromBytes with no bytes behaves like an empty file", "[file_line_source]")
{
    const auto source = FileLineSource::FromBytes(std::string{}, "empty.log");

    CHECK(source->Path() == std::filesystem::path("empty.log"));
    CHECK(source->StableBytes().empty());
    CHECK(source->StableBytes().empty());
    CHECK(source->LineCount() == 0);
    CHECK(source->ResolveSlice(0, 1, /*lineId=*/0).empty());
}

TEST_CASE("FileLineSource::FromBytes reads a last line without a trailing newline", "[file_line_source]")
{
    const std::string content = "Line 1\r\nLine 2";
    const auto source = FileLineSource::FromBytes(content, "no-newline.log");
    source->AppendLineOffsets(LineEndOffsets(content));

    CHECK(source->LineCount() == 2);
    CHECK(source->RawLine(0) == "Line 1");
    CHECK(source->RawLine(1) == "Line 2");
}

TEST_CASE("FileLineSource::FromBytes joins the lines of a multi-line record", "[file_line_source]")
{
    const std::string content = "ERROR boom\n\tat A\n\tat B\nINFO next\n";
    const auto source = FileLineSource::FromBytes(content, "multi.log");
    source->AppendLineOffsets(LineEndOffsets(content));
    source->RegisterMultiLineRecord(0, 2);

    CHECK(source->HasMultiLineRecords());
    CHECK(source->RawLine(0) == "ERROR boom\n\tat A\n\tat B");
    CHECK(source->RawLine(1) == "\tat A");
    CHECK(source->RawLine(3) == "INFO next");
}

TEST_CASE("FileLineSource::FromBytes keeps views valid while the arena grows", "[file_line_source]")
{
    // A short string keeps its characters inside the string object, so this also checks that the bytes do not move when
    // the source is built.
    const auto source = FileLineSource::FromBytes("short\n", "short.log");

    const char *const dataBefore = source->StableBytes().data();
    const std::string_view mappedView = source->ResolveSlice(0, 5, /*lineId=*/0);
    const uint64_t firstOffset = source->AppendOwnedBytes("first");
    const std::string_view ownedView = source->ResolveOwned(firstOffset, 5, /*lineId=*/0);
    const char *const ownedData = ownedView.data();

    // Enough appends to force the arena to allocate many blocks.
    const std::string filler(10'000, 'x');
    for (int i = 0; i < 2'000; ++i)
    {
        source->AppendOwnedBytes(filler);
    }

    CHECK(source->StableBytes().data() == dataBefore);
    CHECK(mappedView == "short");
    CHECK(ownedView.data() == ownedData);
    CHECK(ownedView == "first");
    CHECK(source->ResolveOwned(firstOffset, 5, /*lineId=*/0) == "first");
}
