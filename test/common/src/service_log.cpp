#include <test_common/service_log.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>

namespace test_common
{

namespace
{

constexpr std::array<std::string_view, 9> LEVELS = {
    "TRACE",
    "DEBUG",
    "INFO",
    "INFO",
    "INFO",
    "INFO",
    "INFO",
    "WARN",
    "ERROR",
};
constexpr std::array<std::string_view, 6> SERVICES = {"checkout", "payments", "catalog", "auth", "search", "gateway"};
constexpr std::array<std::string_view, 6> LOGGERS = {
    "com.acme.web.Handler",
    "com.acme.db.Pool",
    "com.acme.cache.Redis",
    "com.acme.auth.Token",
    "com.acme.jobs.Sweeper",
    "com.acme.http.Client",
};
constexpr std::array<std::string_view, 5> METHODS = {"GET", "GET", "GET", "POST", "PUT"};
constexpr std::array<std::string_view, 6> PATHS = {
    "/api/v1/orders",
    "/api/v1/items",
    "/api/v1/users",
    "/api/v2/search",
    "/healthz",
    "/api/v1/cart",
};
constexpr std::array<int, 7> STATUSES = {200, 200, 200, 200, 204, 404, 500};

/** Appends one of a few message templates with two numbers in it. One template has an escaped quote. */
void AppendMessage(std::string &out, std::uint64_t kind, std::uint64_t id, std::uint64_t amount)
{
    const auto end = std::back_inserter(out);
    switch (kind)
    {
    case 0:
        std::format_to(end, "request completed for order {} in {} ms", id, amount);
        break;
    case 1:
        std::format_to(end, "cache miss for key user:{} after {} lookups", id, amount);
        break;
    case 2:
        std::format_to(end, "retrying upstream call {}, attempt {}", id, amount);
        break;
    case 3:
        std::format_to(end, "connection {} returned to pool, {} idle", id, amount);
        break;
    case 4:
        std::format_to(end, R"(validation failed for field \"email\" of user {} (code {}))", id, amount);
        break;
    default:
        std::format_to(end, "timeout after waiting on shard {} for {} ms", id, amount);
        break;
    }
}

/** Appends a time as 2026-03-01T00:00:00.000Z. */
void AppendTime(std::string &out, std::chrono::sys_time<std::chrono::milliseconds> time)
{
    const auto day = std::chrono::floor<std::chrono::days>(time);
    const std::chrono::year_month_day date{day};
    const std::chrono::hh_mm_ss clock{time - day};
    std::format_to(
        std::back_inserter(out),
        "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z",
        static_cast<int>(date.year()),
        static_cast<unsigned>(date.month()),
        static_cast<unsigned>(date.day()),
        clock.hours().count(),
        clock.minutes().count(),
        clock.seconds().count(),
        clock.subseconds().count()
    );
}

} // namespace

std::uint64_t WriteServiceLog(const std::filesystem::path &path, std::size_t rows)
{
    constexpr std::size_t FLUSH_BYTES = std::size_t{1} << 20U;
    std::ofstream file(path, std::ios::binary);
    // A fixed seed keeps the file the same on every run.
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed)
    std::mt19937_64 rng(7);
    const auto below = [&rng](std::uint64_t limit) { return rng() % limit; };
    const auto pick = [&below](const auto &values) { return values[static_cast<std::size_t>(below(values.size()))]; };

    std::chrono::sys_time<std::chrono::milliseconds> time =
        std::chrono::sys_days{std::chrono::year{2026} / std::chrono::March / 1};
    std::string buffer;
    std::uint64_t written = 0;
    for (std::size_t row = 0; row < rows; ++row)
    {
        time += std::chrono::milliseconds{below(60)};
        const std::uint64_t id = below(10'000'000);
        const std::uint64_t amount = below(5'000);
        // Every value is drawn in a statement of its own, because the order in which arguments are evaluated differs
        // between compilers.
        const std::string_view level = pick(LEVELS);
        const std::string_view service = pick(SERVICES);
        const std::string_view logger = pick(LOGGERS);
        const std::uint64_t message = below(6);
        const std::uint64_t traceHigh = rng();
        const std::uint64_t traceLow = rng();
        const std::uint64_t span = rng();
        const std::string_view method = pick(METHODS);
        const std::string_view route = pick(PATHS);
        const int status = pick(STATUSES);
        const std::uint64_t durationMicros = below(900'000);
        const bool retry = below(3) == 0;

        buffer += R"({"timestamp":")";
        AppendTime(buffer, time);
        std::format_to(
            std::back_inserter(buffer),
            R"(","level":"{}","service":"{}","host":"ip-10-0-{}-{}","logger":"{}","thread":"worker-{}","message":")",
            level,
            service,
            amount % 4,
            id % 40,
            logger,
            id % 32
        );
        AppendMessage(buffer, message, id, amount);
        std::format_to(
            std::back_inserter(buffer),
            R"(","trace_id":"{:016x}{:016x}","span_id":"{:016x}","user_id":{},"http":{{"method":"{}","path":"{}/{}",)"
            R"("status":{},"duration_ms":{}.{:03}}},"retry":{}}})",
            traceHigh,
            traceLow,
            span,
            id,
            method,
            route,
            amount,
            status,
            durationMicros / 1'000,
            durationMicros % 1'000,
            retry
        );
        buffer += '\n';
        if (buffer.size() >= FLUSH_BYTES || row + 1 == rows)
        {
            file.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            written += buffer.size();
            buffer.clear();
        }
    }
    file.close();
    if (!file)
    {
        throw std::runtime_error("Failed to write the service log: " + path.string());
    }
    return written;
}

} // namespace test_common
