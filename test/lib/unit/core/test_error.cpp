#include <loglib/core/error.hpp>

#include <catch2/catch_all.hpp>

#include <string>
#include <system_error>

using namespace loglib;

TEST_CASE("IoError carries the system error code when it has one", "[error][errors]")
{
    SECTION("without a code")
    {
        const IoError error("cannot open");
        CHECK_FALSE(error.Code());
        CHECK(std::string(error.what()) == "cannot open");
    }
    SECTION("with a code")
    {
        const IoError error("cannot open", std::make_error_code(std::errc::no_such_file_or_directory));
        CHECK(error.Code() == std::errc::no_such_file_or_directory);
        CHECK(std::string(error.what()).starts_with("cannot open: "));
    }
}
