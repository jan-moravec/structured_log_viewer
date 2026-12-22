#include <loglib/core/stop_token.hpp>

#include <catch2/catch_all.hpp>

using namespace loglib;

TEST_CASE("A default stop token never asks to stop", "[stop_token]")
{
    CHECK_FALSE(StopToken{}.StopRequested());

    StopSource source;
    const StopToken token = source.GetToken();
    CHECK_FALSE(token.StopRequested());
    CHECK(source.RequestStop());
    CHECK_FALSE(source.RequestStop());
    CHECK(token.StopRequested());
    CHECK_FALSE(StopToken{}.StopRequested());
}
