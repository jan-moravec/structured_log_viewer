#include "diagnostics.hpp"
#include "options.hpp"

#include <catch2/catch_all.hpp>

#include <chrono>
#include <cstdlib>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{

void SetEnv(const char *name, const char *value)
{
#ifdef _WIN32
    (void)SetEnvironmentVariableA(name, value);
#else
    // NOLINTNEXTLINE(concurrency-mt-unsafe): single-threaded test setup.
    (void)setenv(name, value, 1);
#endif
}

void UnsetEnv(const char *name)
{
#ifdef _WIN32
    (void)SetEnvironmentVariableA(name, nullptr);
#else
    // NOLINTNEXTLINE(concurrency-mt-unsafe): single-threaded test setup.
    (void)unsetenv(name);
#endif
}

[[nodiscard]] std::optional<std::string> CurrentEnv(const char *name)
{
#ifdef _WIN32
    const DWORD needed = GetEnvironmentVariableA(name, nullptr, 0);
    if (needed == 0)
    {
        return std::nullopt;
    }
    std::string value(static_cast<std::size_t>(needed), '\0');
    const DWORD written = GetEnvironmentVariableA(name, value.data(), needed);
    if (written == 0)
    {
        return std::nullopt;
    }
    value.resize(written);
    return value;
#else
    // NOLINTNEXTLINE(concurrency-mt-unsafe): single-threaded test setup.
    const char *value = std::getenv(name);
    if (value == nullptr)
    {
        return std::nullopt;
    }
    return std::string(value);
#endif
}

class EnvGuard
{
public:
    explicit EnvGuard(const char *name)
        : mName(name)
    {
        if (const std::optional<std::string> current = CurrentEnv(name))
        {
            mHad = true;
            mPrevious = *current;
        }
    }

    ~EnvGuard()
    {
        if (mHad)
        {
            SetEnv(mName.c_str(), mPrevious.c_str());
        }
        else
        {
            UnsetEnv(mName.c_str());
        }
    }

    EnvGuard(const EnvGuard &) = delete;
    EnvGuard &operator=(const EnvGuard &) = delete;

private:
    std::string mName;
    std::string mPrevious;
    bool mHad = false;
};

[[nodiscard]] std::expected<slp::Options, slp::UsageError> Parse(const std::vector<std::string> &words)
{
    std::vector<std::string> owned = words;
    std::vector<char *> argv;
    argv.reserve(owned.size());
    for (std::string &word : owned)
    {
        argv.push_back(word.data());
    }
    return slp::ParseArguments(static_cast<int>(argv.size()), argv.data());
}

/** @brief The options of command @p T in @p parsed, which must hold that command. */
template <typename T> [[nodiscard]] const T &As(const std::expected<slp::Options, slp::UsageError> &parsed)
{
    REQUIRE(parsed.has_value());
    REQUIRE(std::holds_alternative<T>(parsed->command));
    return std::get<T>(parsed->command);
}

} // namespace

TEST_CASE("top-level help and version", "[cli][options]")
{
    const auto missing = Parse({"slp"});
    REQUIRE(missing.has_value());
    CHECK(missing->kind == slp::ParseKind::MissingCommand);
    CHECK(missing->helpText.contains("query"));
    CHECK(missing->helpText.contains("Exit codes:"));
    CHECK(missing->helpText.contains("130"));

    const auto help = Parse({"slp", "--help"});
    REQUIRE(help.has_value());
    CHECK(help->kind == slp::ParseKind::Help);
    CHECK(help->helpText.contains("Exit codes:"));

    const auto queryHelp = Parse({"slp", "query", "--help"});
    REQUIRE(queryHelp.has_value());
    CHECK(queryHelp->kind == slp::ParseKind::Help);
    CHECK(queryHelp->helpText.contains("query"));
    CHECK_FALSE(queryHelp->helpText.contains("--batch-size"));
    CHECK_FALSE(queryHelp->helpText.contains("Advanced options:"));
    CHECK(queryHelp->helpText.contains("Exit codes:"));

    const auto advanced = Parse({"slp", "query", "--help-advanced"});
    REQUIRE(advanced.has_value());
    CHECK(advanced->helpText.contains("Advanced options:"));
    CHECK(advanced->helpText.contains("--batch-size"));
    CHECK(advanced->helpText.contains("--log-file"));
    CHECK(advanced->helpText.contains("slp query [OPTIONS]"));

    // The flag is a global one, so it works without a command and with every command.
    for (const std::vector<std::string> &words :
         {std::vector<std::string>{"slp", "--help-advanced"}, {"slp", "formats", "--help-advanced"}})
    {
        const auto other = Parse(words);
        REQUIRE(other.has_value());
        CHECK(other->kind == slp::ParseKind::Help);
        CHECK(other->helpText.contains("--log-file"));
    }

    const auto version = Parse({"slp", "--version"});
    REQUIRE(version.has_value());
    CHECK(version->kind == slp::ParseKind::Version);
    const std::string line = slp::VersionLine();
    CHECK(line.contains("StructuredLogProcessor"));
    CHECK(line.contains("loglib"));
}

TEST_CASE("global flags work before and after the subcommand", "[cli][options]")
{
    const auto before = Parse({"slp", "-q", "--threads", "4", "query", "app.log"});
    const auto after = Parse({"slp", "query", "-q", "--threads", "4", "app.log"});
    REQUIRE(before.has_value());
    REQUIRE(after.has_value());
    CHECK(before->global.quiet);
    CHECK(after->global.quiet);
    CHECK(before->global.threads == 4);
    CHECK(after->global.threads == 4);
    const auto &query = As<slp::QueryOptions>(before);
    REQUIRE(query.input.sources.size() == 1);
    CHECK(query.input.sources[0].kind == slp::SourceKind::Path);
}

TEST_CASE("NO_COLOR forces never and the template directory flag wins", "[cli][options]")
{
    const EnvGuard color("NO_COLOR");
    const EnvGuard templates("SLV_TEMPLATE_DIR");
    SetEnv("NO_COLOR", "1");
    SetEnv("SLV_TEMPLATE_DIR", "from-env");

    const auto forced = Parse({"slp", "formats", "--color", "always"});
    REQUIRE(forced.has_value());
    CHECK(forced->global.color == slp::ColorMode::Never);

    UnsetEnv("NO_COLOR");
    const auto always = Parse({"slp", "formats", "--color", "always"});
    REQUIRE(always.has_value());
    CHECK(always->global.color == slp::ColorMode::Always);

    const auto fromEnv = Parse({"slp", "formats"});
    REQUIRE(fromEnv.has_value());
    REQUIRE(fromEnv->global.templateDir.has_value());
    CHECK(fromEnv->global.templateDir->filename() == "from-env");

    const auto fromFlag = Parse({"slp", "--template-dir", "from-flag", "formats"});
    REQUIRE(fromFlag.has_value());
    REQUIRE(fromFlag->global.templateDir.has_value());
    CHECK(fromFlag->global.templateDir->filename() == "from-flag");
}

TEST_CASE("mutual exclusions and source rules exit as usage errors", "[cli][options]")
{
    const auto lastAndOffset = Parse({"slp", "query", "--last", "2", "--offset", "1", "a.log"});
    REQUIRE_FALSE(lastAndOffset.has_value());
    CHECK(lastAndOffset.error().message.contains("--last"));
    CHECK(lastAndOffset.error().message.contains("--offset"));

    const auto bothRegex = Parse({"slp", "query", "--regex", "a", "--regex-template", "b", "a.log"});
    REQUIRE_FALSE(bothRegex.has_value());
    CHECK(bothRegex.error().message.contains("--regex"));

    const auto formatClash = Parse({"slp", "query", "--format", "json", "--regex", "a", "a.log"});
    REQUIRE_FALSE(formatClash.has_value());

    const auto badPattern = Parse({"slp", "query", "--regex", "^(?<a>x", "a.log"});
    REQUIRE_FALSE(badPattern.has_value());
    CHECK(badPattern.error().message.contains("--regex"));

    const auto noNamedGroup = Parse({"slp", "query", "--regex", "^(x)$", "a.log"});
    REQUIRE_FALSE(noNamedGroup.has_value());

    const auto twoStdin = Parse({"slp", "query", "-", "-"});
    REQUIRE_FALSE(twoStdin.has_value());
    CHECK(twoStdin.error().message.contains("once"));

    const auto stdinAndNet = Parse({"slp", "tail", "-", "tcp://127.0.0.1:9"});
    REQUIRE_FALSE(stdinAndNet.has_value());

    const auto netOnQuery = Parse({"slp", "query", "tcp://127.0.0.1:9"});
    REQUIRE_FALSE(netOnQuery.has_value());
    CHECK(netOnQuery.error().message.contains("slp tail"));

    const auto unknown = Parse({"slp", "query", "--not-a-flag"});
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().message.contains("--not-a-flag"));
    CHECK_FALSE(unknown.error().usage.empty());

    const auto bundle = Parse({"slp", "bundle", "a.log"});
    REQUIRE_FALSE(bundle.has_value());
    CHECK(bundle.error().message.contains("--output"));

    const auto bundleToStdout = Parse({"slp", "bundle", "-o", "-", "a.log"});
    REQUIRE_FALSE(bundleToStdout.has_value());
    CHECK(bundleToStdout.error().message.contains("stdout"));

    const auto strict = Parse({"slp", "validate", "--strict", "a.log"});
    REQUIRE_FALSE(strict.has_value());
    CHECK(strict.error().message.contains("--max-error-rate"));

    const auto rate = Parse({"slp", "query", "--max-error-rate", "1", "a.log"});
    REQUIRE_FALSE(rate.has_value());
    CHECK(rate.error().message.contains("--strict"));

    const auto tailRate = Parse({"slp", "tail", "--max-error-rate=1", "a.log"});
    REQUIRE_FALSE(tailRate.has_value());
    CHECK(tailRate.error().message.contains("--strict"));

    const auto column = Parse({"slp", "stats", "--by", "column", "a.log"});
    REQUIRE_FALSE(column.has_value());
    CHECK(column.error().message.contains("--column"));

    const auto retention = Parse({"slp", "tail", "--retention", "10", "a.log"});
    REQUIRE_FALSE(retention.has_value());
    CHECK(retention.error().message.contains("--retention"));
}

TEST_CASE("tail accepts network sources and retention bounds", "[cli][options]")
{
    const auto parsed = Parse({"slp", "tail", "tcp://127.0.0.1:514", "udp://:9", "app.slvbundle"});
    const auto &tail = As<slp::TailOptions>(parsed);
    REQUIRE(tail.input.sources.size() == 3);
    CHECK(tail.input.sources[0].kind == slp::SourceKind::Tcp);
    CHECK(tail.input.sources[0].host == "127.0.0.1");
    CHECK(tail.input.sources[0].port == 514);
    CHECK(tail.input.sources[1].kind == slp::SourceKind::Udp);
    CHECK(tail.input.sources[1].host.empty());
    CHECK(tail.input.sources[1].port == 9);
    CHECK(tail.input.sources[2].kind == slp::SourceKind::Bundle);
    CHECK(tail.outputFormat == slp::TailFormat::Auto);
    CHECK_FALSE(tail.output.has_value());

    const auto unboundedParsed = Parse({"slp", "tail", "--retention", "0", "-"});
    const auto &unbounded = As<slp::TailOptions>(unboundedParsed);
    REQUIRE(unbounded.retention.has_value());
    CHECK(*unbounded.retention == 0);
    REQUIRE(unbounded.input.sources.size() == 1);
    CHECK(unbounded.input.sources[0].kind == slp::SourceKind::Stdin);
    CHECK_FALSE(unbounded.queueLimit.has_value());

    const auto queueParsed = Parse({"slp", "tail", "--queue-limit", "4096", "tcp://127.0.0.1:514"});
    const auto &queue = As<slp::TailOptions>(queueParsed);
    REQUIRE(queue.queueLimit.has_value());
    CHECK(*queue.queueLimit == 4096);

    const auto durationParsed = Parse({"slp", "tail", "--for", "30s", "a.log"});
    const auto &duration = As<slp::TailOptions>(durationParsed);
    REQUIRE(duration.duration.has_value());
    CHECK(*duration.duration == std::chrono::seconds(30));
}

TEST_CASE("size and duration suffixes", "[cli][options]")
{
    const auto mebi = slp::ParseSizeSuffix("1MiB");
    REQUIRE(mebi.has_value());
    CHECK(*mebi == 1024ULL * 1024ULL);

    const auto bytes = slp::ParseSizeSuffix("12");
    REQUIRE(bytes.has_value());
    CHECK(*bytes == 12);

    CHECK_FALSE(slp::ParseSizeSuffix("nope").has_value());
    CHECK_FALSE(slp::ParseSizeSuffix("1XB").has_value());

    const auto seconds = slp::ParseDurationSuffix("30s");
    const auto minutes = slp::ParseDurationSuffix("5m");
    const auto hours = slp::ParseDurationSuffix("1h");
    REQUIRE(seconds.has_value());
    REQUIRE(minutes.has_value());
    REQUIRE(hours.has_value());
    CHECK(*seconds == std::chrono::seconds(30));
    CHECK(*minutes == std::chrono::minutes(5));
    CHECK(*hours == std::chrono::hours(1));
    CHECK_FALSE(slp::ParseDurationSuffix("1d").has_value());
    CHECK_FALSE(slp::ParseDurationSuffix("30").has_value());
    // More than the steady clock can count, and more than the multiplication can hold.
    CHECK_FALSE(slp::ParseDurationSuffix("10000000h").has_value());
    CHECK_FALSE(slp::ParseDurationSuffix("5124095576030432h").has_value());

    const auto batchParsed = Parse({"slp", "query", "--batch-size", "1KiB", "a.log"});
    const auto &batch = As<slp::QueryOptions>(batchParsed);
    REQUIRE(batch.input.batchSizeBytes.has_value());
    CHECK(*batch.input.batchSizeBytes == 1024);

    const auto tailBatchParsed = Parse({"slp", "tail", "--batch-size", "2KiB", "-"});
    const auto &tailBatch = As<slp::TailOptions>(tailBatchParsed);
    REQUIRE(tailBatch.input.batchSizeBytes.has_value());
    CHECK(*tailBatch.input.batchSizeBytes == 2048);
}

TEST_CASE("command defaults come from the options structs", "[cli][options]")
{
    const auto statsParsed = Parse({"slp", "stats", "a.log"});
    const auto &stats = As<slp::StatsOptions>(statsParsed);
    CHECK(stats.by == slp::StatsAxis::Level);
    CHECK(stats.top == slp::StatsOptions{}.top);
    CHECK(stats.outputFormat == slp::ReportFormat::Text);

    const auto queryParsed = Parse({"slp", "query", "-t", "csv", "--save-session", "s.json", "a.log"});
    const auto &query = As<slp::QueryOptions>(queryParsed);
    CHECK(query.output == "-");
    CHECK(query.outputFormat == slp::QueryFormat::Csv);
    REQUIRE(query.save.session.has_value());
    CHECK(query.save.session->filename() == "s.json");
    CHECK(slp::CommandName(queryParsed->command) == "query");

    const auto statsHelp = Parse({"slp", "stats", "--help"});
    REQUIRE(statsHelp.has_value());
    CHECK(statsHelp->helpText.contains("The default is 20."));
}

TEST_CASE("diagnostics lines keep data and errors apart", "[cli][options]")
{
    CHECK(slp::FormatErrorLine("", "the file is missing") == "slp: the file is missing.");
    CHECK(slp::FormatErrorLine("query", "the file is missing.") == "slp query: the file is missing.");
    CHECK(slp::FormatStageLine("parse", 12, 4) == "stage=parse rows=12 ms=4");
    CHECK(slp::FormatWarningLine("timezone data was not found") == "slp: timezone data was not found.");
}

TEST_CASE("choice flags accept only their documented tokens", "[cli][options]")
{
    CHECK_FALSE(Parse({"slp", "query", "-f", "4", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "stats", "--by", "2", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "query", "-t", "3", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "query", "--color", "1", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "stats", "--bucket", "2m", "a.log"}).has_value());

    const auto upper = Parse({"slp", "query", "-f", "JSON", "--color", "Never", "a.log"});
    REQUIRE(upper.has_value());
    CHECK(As<slp::QueryOptions>(upper).input.format == slp::InputFormat::Json);
    CHECK(upper->global.color == slp::ColorMode::Never);

    const auto help = Parse({"slp", "query", "--help"});
    REQUIRE(help.has_value());
    CHECK(help->helpText.contains("auto|json|logfmt|csv|regex"));
    CHECK_FALSE(help->helpText.contains("->0"));
}

TEST_CASE("the stats bucket is parsed once into a bucket size", "[cli][options]")
{
    const auto automatic = Parse({"slp", "stats", "a.log"});
    CHECK_FALSE(As<slp::StatsOptions>(automatic).bucket.has_value());

    const auto explicitAuto = Parse({"slp", "stats", "--by", "time", "--bucket", "auto", "a.log"});
    CHECK_FALSE(As<slp::StatsOptions>(explicitAuto).bucket.has_value());

    const auto hour = Parse({"slp", "stats", "--by", "time", "--bucket", "1h", "a.log"});
    REQUIRE(As<slp::StatsOptions>(hour).bucket.has_value());
    CHECK(*As<slp::StatsOptions>(hour).bucket == loglib::HistogramBucketSize::OneHour);
}

TEST_CASE("an unexpected argument is reported without CLI11's program-name prefix", "[cli][options]")
{
    const auto extra = Parse({"slp", "query", "--bogus"});
    REQUIRE_FALSE(extra.has_value());
    CHECK(extra.error().message.starts_with("The following argument was not expected"));
}

TEST_CASE("errors name the flag or the word that is wrong", "[cli][options]")
{
    const auto messageOf = [](const std::vector<std::string> &words) {
        const auto parsed = Parse(words);
        REQUIRE_FALSE(parsed.has_value());
        return parsed.error().message;
    };
    CHECK(messageOf({"slp", "query", "--batch-size"}).contains("--batch-size"));
    CHECK(messageOf({"slp", "query", "--log-file", "x", "--log-level", "loud", "a.log"}).contains("--log-level"));
    CHECK(messageOf({"slp", "query", "--min-level", "loud", "a.log"}).contains("'loud' is not a level"));
    CHECK(messageOf({"slp", "qurey", "a.log"}).contains("unknown command 'qurey'"));
    CHECK(messageOf({"slp", "--nope"}).contains("--nope"));
}

TEST_CASE("the minimum level ignores case and accepts the aliases of a level", "[cli][options]")
{
    for (const char *name : {"warn", "WARN", "Warning"})
    {
        const auto parsed = Parse({"slp", "query", "--min-level", name, "a.log"});
        CHECK(As<slp::QueryOptions>(parsed).filter.minLevel == loglib::LogLevel::Warn);
    }
}

TEST_CASE("a column list needs a name", "[cli][options]")
{
    CHECK_FALSE(Parse({"slp", "query", "--columns", "", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "query", "--columns", " , ", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "tail", "--columns", ",", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "bundle", "--columns", "", "-o", "x", "a.log"}).has_value());
}

TEST_CASE("stats refuses flags of an axis that is not selected", "[cli][options]")
{
    CHECK_FALSE(Parse({"slp", "stats", "--column", "service", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "stats", "--by", "time", "--top", "3", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "stats", "--bucket", "1m", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "stats", "--by", "level", "--max-buckets", "5", "a.log"}).has_value());
    CHECK_FALSE(Parse({"slp", "stats", "--by", "time", "--max-buckets", "0", "a.log"}).has_value());
    CHECK(Parse({"slp", "stats", "--by", "time", "--bucket", "1m", "--max-buckets", "5", "a.log"}).has_value());
    CHECK(Parse({"slp", "stats", "--by", "column", "--column", "service", "--top", "3", "a.log"}).has_value());
}

TEST_CASE("a listener on localhost binds the loopback address", "[cli][options]")
{
    const auto parsed = Parse({"slp", "tail", "tcp://LocalHost:5140"});
    const auto &tail = As<slp::TailOptions>(parsed);
    REQUIRE(tail.input.sources.size() == 1);
    CHECK(tail.input.sources[0].host == "127.0.0.1");
    CHECK(tail.input.sources[0].port == 5140);
}

TEST_CASE("a network source needs a host and a port that can be bound", "[cli][options]")
{
    const auto messageOf = [](std::string_view source) {
        const auto classified = slp::ClassifySource(source);
        return classified ? std::string("accepted") : classified.error();
    };
    CHECK(messageOf("tcp://[::1") == "Network source 'tcp://[::1' must look like tcp://[host]:port.");
    CHECK(messageOf("tcp://[::1]5140").contains("must look like"));
    CHECK(messageOf("tcp://host").contains("must include a port"));
    CHECK(messageOf("udp://host:x").contains("invalid port"));
    CHECK(messageOf("udp://host:0").contains("port 0, which is outside 1-65535"));
    CHECK(messageOf("udp://host:65536").contains("outside 1-65535"));
    CHECK(messageOf("tcp+tls://host:1").contains("uses TLS"));
    CHECK(messageOf("").contains("must not be empty"));

    const auto six = slp::ClassifySource("tcp://[::1]:5140");
    REQUIRE(six.has_value());
    CHECK(six->host == "::1");
    CHECK(six->port == 5140);
    const auto everyInterface = slp::ClassifySource("UDP://:5140");
    REQUIRE(everyInterface.has_value());
    CHECK(everyInterface->kind == slp::SourceKind::Udp);
    CHECK(everyInterface->host.empty());
}

TEST_CASE("a value that is no size, duration, percentage or level is a usage error", "[cli][options]")
{
    const auto messageOf = [](const std::vector<std::string> &words) {
        const auto parsed = Parse(words);
        return parsed ? std::string("accepted") : parsed.error().message;
    };
    CHECK(messageOf({"slp", "query", "--batch-size", "x", "a.log"}).contains("'x' is not a size"));
    CHECK(messageOf({"slp", "query", "--batch-size", "-1KiB", "a.log"}).contains("non-negative integer"));
    CHECK(messageOf({"slp", "query", "--batch-size", "1.5MiB", "a.log"}).contains("non-negative integer"));
    CHECK(messageOf({"slp", "query", "--batch-size", "20000000000GiB", "a.log"}).contains("overflows"));
    CHECK(messageOf({"slp", "tail", "--for", "xs", "a.log"}).contains("'xs' is not a duration"));
    CHECK(messageOf({"slp", "validate", "--max-error-rate", "x", "a.log"}).contains("requires a percentage"));
    CHECK(messageOf({"slp", "validate", "--max-error-rate", "101", "a.log"}).contains("from 0 to 100"));
    CHECK(messageOf({"slp", "query", "--min-level", "loud", "a.log"}).contains("'loud' is not a level"));

    const auto gibi = slp::ParseSizeSuffix("2gb");
    REQUIRE(gibi.has_value());
    CHECK(*gibi == 2ULL * 1024 * 1024 * 1024);
    CHECK_FALSE(slp::ParseSizeSuffix("").has_value());
}
