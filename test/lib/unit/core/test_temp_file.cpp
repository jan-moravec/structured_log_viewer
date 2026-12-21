#include <loglib_test/common.hpp>

#include <loglib/core/error.hpp>
#include <loglib/core/internal/temp_file.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

using namespace loglib_test;

namespace
{

std::string ReadAll(const std::filesystem::path &path)
{
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

} // namespace

TEST_CASE("Two temporary siblings of one destination get different paths", "[temp_file]")
{
    const test_common::TempDir dir("temp_file_unique");
    const std::filesystem::path destination = dir.Path() / "target.json";

    const loglib::internal::TempFile first(destination);
    const loglib::internal::TempFile second(destination);

    CHECK(first.Path() != second.Path());
    CHECK(first.Path().parent_path() == destination.parent_path());
    CHECK(first.Path().filename().string().starts_with("target.json."));
    CHECK(first.Path().extension() == ".tmp");
    CHECK(std::filesystem::exists(first.Path()));
    CHECK(std::filesystem::exists(second.Path()));
}

TEST_CASE("A temporary file that is not replaced leaves nothing behind", "[temp_file]")
{
    const test_common::TempDir dir("temp_file_dtor");
    const std::filesystem::path destination = dir.Path() / "target.json";

    {
        loglib::internal::TempFile file(destination);
        file.Write("partial");
        CHECK(HasTempSiblings(destination));
    }
    CHECK_FALSE(HasTempSiblings(destination));
    CHECK_FALSE(std::filesystem::exists(destination));

    std::filesystem::path scratchPath;
    {
        loglib::internal::TempFile scratch;
        scratchPath = scratch.Path();
        scratch.Write("scratch");
        scratch.Close();
        CHECK(std::filesystem::exists(scratchPath));
    }
    CHECK_FALSE(std::filesystem::exists(scratchPath));
}

TEST_CASE("ReplaceDestination replaces an existing destination and leaves no sibling", "[temp_file]")
{
    const test_common::TempDir dir("temp_file_replace");
    const std::filesystem::path destination = dir.Path() / "target.json";
    {
        std::ofstream seed(destination, std::ios::binary);
        seed << "old";
    }

    {
        loglib::internal::TempFile file(destination);
        file.Write("new ");
        file.Write("content");
        file.ReplaceDestination(destination);
    }

    CHECK(ReadAll(destination) == "new content");
    CHECK_FALSE(HasTempSiblings(destination));
}

#ifdef _WIN32
TEST_CASE("An open temporary file cannot be opened by another program", "[temp_file]")
{
    const test_common::TempDir dir("temp_file_share");
    const std::filesystem::path destination = dir.Path() / "target.json";
    const loglib::internal::TempFile file(destination);

    const HANDLE other = CreateFileW(
        file.Path().c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    const DWORD error = GetLastError();
    if (other != INVALID_HANDLE_VALUE)
    {
        CloseHandle(other);
    }
    CHECK(other == INVALID_HANDLE_VALUE);
    CHECK(error == ERROR_SHARING_VIOLATION);
}
#else
TEST_CASE("A scratch temporary file can be read by its owner only", "[temp_file]")
{
    const loglib::internal::TempFile scratch;

    struct stat info{};
    REQUIRE(::stat(scratch.Path().c_str(), &info) == 0);
    CHECK((info.st_mode & 0777U) == 0600U);
}
#endif
