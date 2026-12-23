#include <loglib/support/tzdata_search.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

using namespace loglib;

TEST_CASE("FindTzdataDirectory prefers the executable directory", "[tzdata_search]")
{
    const test_common::TempDir dir("tzdata_search");
    const std::filesystem::path exeDir = dir.Path() / "bin";
    const std::filesystem::path walk = dir.Path() / "walk";
    std::filesystem::create_directories(exeDir / "tzdata");
    std::filesystem::create_directories(walk / "tzdata");

    std::vector<std::filesystem::path> searched;
    const auto found =
        FindTzdataDirectory(TzdataSearchRoots{.executableDirectory = exeDir, .startDirectory = walk}, searched);
    CHECK(found == exeDir / "tzdata");
    REQUIRE(searched.size() == 1);
    CHECK(searched.front() == exeDir / "tzdata");
}

TEST_CASE("FindTzdataDirectory walks up from the start directory", "[tzdata_search]")
{
    const test_common::TempDir dir("tzdata_search");
    const std::filesystem::path nested = dir.Path() / "a" / "b";
    std::filesystem::create_directories(nested);
    std::filesystem::create_directories(dir.Path() / "tzdata");

    std::vector<std::filesystem::path> searched;
    const auto found = FindTzdataDirectory(TzdataSearchRoots{.startDirectory = nested}, searched);
    CHECK(found == dir.Path() / "tzdata");
    CHECK(searched.size() >= 3);
}

TEST_CASE("FindTzdataDirectory ignores a file named tzdata", "[tzdata_search]")
{
    const test_common::TempDir dir("tzdata_search");
    const std::filesystem::path exeDir = dir.Path() / "bin";
    std::filesystem::create_directories(exeDir);
    {
        std::ofstream(exeDir / "tzdata") << "not a directory";
    }

    std::vector<std::filesystem::path> searched;
    const auto found = FindTzdataDirectory(TzdataSearchRoots{.executableDirectory = exeDir}, searched);
    CHECK(found.empty());
    // macOS also checks the bundle's Resources directory after this one.
    REQUIRE_FALSE(searched.empty());
    CHECK(searched.front() == exeDir / "tzdata");
}

#if !defined(_WIN32) && !defined(__APPLE__)
TEST_CASE("The tzdata of an AppImage is found through APPDIR", "[tzdata_search]")
{
    const test_common::TempDir dir("tzdata_appimage");
    const std::filesystem::path appDir = dir.Path() / "app";
    std::filesystem::create_directories(appDir);
    // NOLINTNEXTLINE(concurrency-mt-unsafe): single-threaded test setup.
    const char *const previous = std::getenv("APPDIR");
    const std::string saved = previous != nullptr ? previous : "";
    // NOLINTNEXTLINE(concurrency-mt-unsafe): single-threaded test setup.
    REQUIRE(setenv("APPDIR", appDir.c_str(), 1) == 0);
    TzdataSearchRoots roots = DefaultTzdataSearchRoots({});
    // NOLINTNEXTLINE(concurrency-mt-unsafe): single-threaded test setup.
    CHECK((previous != nullptr ? setenv("APPDIR", saved.c_str(), 1) : unsetenv("APPDIR")) == 0);
    CHECK(roots.appImageDirectory == appDir);
    // The walk would find the tzdata of the build tree.
    roots.startDirectory.clear();

    std::vector<std::filesystem::path> searched;
    CHECK(FindTzdataDirectory(roots, searched).empty());

    std::filesystem::create_directories(appDir / "usr" / "share" / "tzdata");
    CHECK(FindTzdataDirectory(roots, searched) == appDir / "usr" / "share" / "tzdata");
}
#endif
