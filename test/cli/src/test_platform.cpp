#include "platform.hpp"

#include <loglib/core/stop_token.hpp>

#include <catch2/catch_all.hpp>

#include <atomic>
#include <csignal>

TEST_CASE("the first cancel signal stops and the second terminates", "[cli][platform]")
{
    loglib::StopSource source;
    std::atomic<int> signals{0};
    CHECK(slp::AdvanceCancel(source, signals) == slp::CancelStep::Stop);
    CHECK(source.StopRequested());
    CHECK(slp::AdvanceCancel(source, signals) == slp::CancelStep::Terminate);
}

#ifndef _WIN32
TEST_CASE("a signal that arrives after the stop source is gone still finds its state", "[cli][platform]")
{
    loglib::StopToken token;
    {
        const loglib::StopSource source;
        token = source.GetToken();
        slp::InstallSignalHandlers(source);
    }
    CHECK_FALSE(token.StopRequested());
    REQUIRE(std::raise(SIGINT) == 0);
    CHECK(token.StopRequested());
    (void)std::signal(SIGINT, SIG_DFL);
    (void)std::signal(SIGTERM, SIG_DFL);
}
#endif

TEST_CASE("UTC suppresses the missing-tzdata warning", "[cli][platform]")
{
    const slp::TimeZoneSetup utc = slp::ResolveTimeZone("UTC", {});
    CHECK(utc.warning.empty());
    CHECK(utc.error.empty());
    CHECK(utc.context.IanaName() == "UTC");

    CHECK(slp::ResolveTimeZone("utc", {}).warning.empty());

    const slp::TimeZoneSetup local = slp::ResolveTimeZone("local", {});
    CHECK_FALSE(local.warning.empty());
    CHECK(local.error.empty());
    CHECK(local.context.IanaName() == "UTC");
}

TEST_CASE("an unknown IANA zone is a usage error when tzdata is present", "[cli][platform]")
{
    const std::filesystem::path tzdata = slp::CurrentExecutable().parent_path() / "tzdata";
    if (!std::filesystem::is_directory(tzdata))
    {
        SKIP("tzdata is not staged next to the test executable");
    }
    const slp::TimeZoneSetup bad = slp::ResolveTimeZone("Not/ARealZone", tzdata);
    CHECK(bad.error.contains("unavailable"));
}

TEST_CASE("the null device is not a file to replace", "[cli][platform]")
{
#ifdef _WIN32
    CHECK(slp::IsDeviceOrPipe("NUL"));
#else
    CHECK(slp::IsDeviceOrPipe("/dev/null"));
#endif
    CHECK_FALSE(slp::IsDeviceOrPipe(slp::CurrentExecutable()));
    CHECK_FALSE(slp::IsDeviceOrPipe(slp::CurrentExecutable().parent_path()));
    CHECK_FALSE(slp::IsDeviceOrPipe(slp::CurrentExecutable().parent_path() / "no_such_file"));
}
