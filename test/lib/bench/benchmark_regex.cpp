// the regex format benchmarks; mirror of the JSON, logfmt and CSV large streaming benchmarks via the shared
// benchmark_common.hpp. One large benchmark per shipped test_common::LogFormat synthesizer, so each streams lines
// that the corresponding real RegexTemplate pattern parses.
//
// Lines/s is the primary regression-gate metric and is directly comparable across templates. MB/s isn't -- each
// format's per-record punctuation lands files at different byte sizes. See CONTRIBUTING.md ## Benchmarking.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/sources.hpp>
#include <test_common/log_record.hpp>

#include <loglib/core/file_line_source.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace bench
{

namespace
{

constexpr std::size_t REGEX_BENCH_LINES = 1'000'000;

/**
 * Streams a fixture that the factory produces through the shipped template of the given name. The pattern is copied
 * into a local string so the parser closure outlives every run.
 */
StreamingFixture MakeTemplateFixture(
    std::string_view templateName, test_common::LogFormat (*factory)(), const std::string &fileName
)
{
    const RegexTemplate *tmpl = FindTemplateByName(templateName);
    if (tmpl == nullptr)
    {
        throw std::runtime_error("regex template not found: " + std::string(templateName));
    }
    const RegexSettings settings = tmpl->regex;
    const ContinuationMode continuation = tmpl->continuation;
    return StreamingFixture{
        .logFile = std::make_unique<GeneratedLogFile>(
            fileName,
            StreamedRecords{
                .count = REGEX_BENCH_LINES,
                .seed = LARGE_FIXTURE_SEED,
                .timestamps = DeterministicBenchmarkTimestamps(),
            },
            factory()
        ),
        .parser = [settings, continuation](FileLineSource &source, ParseSink &sink, const ParserOptions &options) {
            ParseFile(source, RegexSpec(settings, continuation), sink, options);
        },
    };
}

void RegisterTemplateBenchmark(
    const std::string &name, std::string_view templateName, test_common::LogFormat (*factory)(), std::string fileName
)
{
    RegisterStreaming(name, FULL_TIER, [templateName, factory, fileName = std::move(fileName)] {
        return MakeTemplateFixture(templateName, factory, fileName);
    });
}

struct EveryN
{
    std::size_t stride = 10;
    std::size_t counter = 0;
    bool Tick() noexcept
    {
        const bool fire = stride != 0 && ((counter % stride) == (stride - 1));
        ++counter;
        return fire;
    }
};

std::string FieldOrEmpty(const test_common::LogRecord &record, std::string_view key)
{
    if (!record.is_object())
    {
        return {};
    }
    for (const auto &[k, v] : record.get_object())
    {
        if (k == key && v.is_string())
        {
            return v.get_string();
        }
    }
    return {};
}

test_common::LogFormat MultilineIndentedFormat(test_common::LogFormat base, std::size_t everyN)
{
    auto gate = std::make_shared<EveryN>(EveryN{.stride = everyN});
    return test_common::LogFormat{
        .suggestedExtension = base.suggestedExtension,
        .writeHeader = base.writeHeader,
        .writeLine = [base = std::move(base), gate](const test_common::LogRecord &record) {
            std::string out = base.writeLine(record);
            if (gate->Tick())
            {
                out += "\n\tat com.example.Foo.bar(Foo.java:42)"
                       "\n\tat com.example.Baz.qux(Baz.java:73)"
                       "\n\tat com.example.Quux.run(Quux.java:15)";
            }
            return out;
        },
    };
}

test_common::LogFormat PythonTracebackFormat(std::size_t everyN)
{
    auto gate = std::make_shared<EveryN>(EveryN{.stride = everyN});
    return test_common::LogFormat{
        .suggestedExtension = ".log",
        .writeHeader = [](const test_common::RecordSchema &) { return std::string{}; },
        .writeLine =
            [gate](const test_common::LogRecord &record) {
                std::string level = FieldOrEmpty(record, "level");
                if (level.empty())
                {
                    level = "info";
                }
                std::for_each(level.begin(), level.end(), [](char &c) {
                    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                });
                std::string message = FieldOrEmpty(record, "message");
                if (message.empty())
                {
                    message = "message";
                }
                std::string out = level + ": " + message;
                if (gate->Tick())
                {
                    out += "\nTraceback (most recent call last):"
                           "\n  File \"foo.py\", line 12, in <module>"
                           "\n    raise ValueError('x')"
                           "\nValueError: x"
                           "\nDuring handling of the above exception, another exception occurred:"
                           "\n  File \"foo.py\", line 20, in <module>"
                           "\n    wrap()"
                           "\nRuntimeError: nested";
                }
                return out;
            },
    };
}

constexpr const char PYTHON_TRACEBACK_PATTERN[] =
    R"(^(?<level>TRACE|DEBUG|INFO|WARN|WARNING|ERROR|CRITICAL|FATAL): (?<message>.*)$)";
constexpr const char PYTHON_TRACEBACK_ANCHOR[] = R"(^(?:TRACE|DEBUG|INFO|WARN|WARNING|ERROR|CRITICAL|FATAL): )";

/** Holds the Python-traceback template that one fixture parses with. */
class TracebackTemplateHolder
{
public:
    TracebackTemplateHolder(std::string name, std::string headerAnchor)
        : mTemplate{
              .name = std::move(name),
              .regex =
                  {
                      .pattern = PYTHON_TRACEBACK_PATTERN,
                      .headerAnchor = std::move(headerAnchor),
                  },
              .continuation = ContinuationMode::UntilNextHeader,
              .sampleLines = {"INFO: hello"},
              .autoDetect = false,
              .priority = loglib::USER_TEMPLATE_DEFAULT_PRIORITY,
              .description = "",
          }
    {
    }

    const RegexTemplate &Template() const noexcept
    {
        return mTemplate;
    }

private:
    RegexTemplate mTemplate;
};

StreamingFixture MakePythonTracebackFixture(
    const std::string &name, const std::string &headerAnchor, const std::string &fileName
)
{
    const auto guard = std::make_shared<TracebackTemplateHolder>(name, headerAnchor);
    const RegexTemplate &extra = guard->Template();
    return StreamingFixture{
        .logFile = std::make_unique<GeneratedLogFile>(
            fileName,
            StreamedRecords{
                .count = REGEX_BENCH_LINES,
                .seed = LARGE_FIXTURE_SEED,
                .timestamps = DeterministicBenchmarkTimestamps(),
            },
            PythonTracebackFormat(/*everyN=*/10)
        ),
        .parser = [guard, &extra](
                      FileLineSource &source, ParseSink &sink, const ParserOptions &options
                  ) { ParseFile(source, RegexSpec(extra.regex, extra.continuation), sink, options); },
        .keepAlive = guard,
    };
}

/** A 16 KiB sample of Apache combined lines, as detection reads it from a file head. */
std::string DetectionSample()
{
    constexpr std::string_view LINE =
        "127.0.0.1 - frank [10/Oct/2000:13:55:36 -0700] \"GET /apache_pb.gif HTTP/1.0\" 200 2326 "
        "\"http://www.example.com/start.html\" \"Mozilla/4.08 [en] (Win98; I ;Nav)\"\n";
    std::string sample;
    while (sample.size() < loglib::PROBE_BYTES_BUDGET)
    {
        sample.append(LINE);
    }
    sample.resize(loglib::PROBE_BYTES_BUDGET);
    return sample;
}

} // namespace

void RegisterRegexBenchmarks()
{
    RegisterSmall(
        "Detect format of a 16 KiB sample, built-in catalog",
        FULL_TIER,
        [sample = DetectionSample()](benchmark::State &state) {
            // The first call builds the compiled patterns, so it stays out of the timed part.
            benchmark::DoNotOptimize(loglib::DetectFormat(sample));
            for (const auto _ : state)
            {
                benchmark::DoNotOptimize(loglib::DetectFormat(sample));
            }
        },
        benchmark::kMicrosecond
    );
    RegisterTemplateBenchmark(
        "Stream 1'000'000 Syslog (RFC3164) entries to LogTable",
        "Syslog (RFC3164)",
        &test_common::SyslogRfc3164Format,
        "bench_regex_syslog.log"
    );
    RegisterTemplateBenchmark(
        "Stream 1'000'000 Apache/nginx Combined entries to LogTable",
        "Apache/nginx Combined Log Format",
        &test_common::ApacheCombinedFormat,
        "bench_regex_apache_combined.log"
    );
    // The Apache combined rows through LoadFile with no configuration, and through the stream flow with every column
    // declared up front.
    RegisterLoadFile("LoadFile on 1'000'000 Apache/nginx Combined entries", FULL_TIER, [] {
        return std::make_unique<GeneratedLogFile>(
            "bench_regex_apache_combined_load.log",
            StreamedRecords{
                .count = REGEX_BENCH_LINES,
                .seed = LARGE_FIXTURE_SEED,
                .timestamps = DeterministicBenchmarkTimestamps(),
            },
            test_common::ApacheCombinedFormat()
        );
    });
    RegisterStreaming(
        "Stream 1'000'000 Apache/nginx Combined entries to LogTable (declared configuration)",
        FULL_TIER,
        [] {
            return MakeTemplateFixture(
                "Apache/nginx Combined Log Format",
                &test_common::ApacheCombinedFormat,
                "bench_regex_apache_combined_declared.log"
            );
        },
        StreamingOptions{.declaredConfiguration = true}
    );

    RegisterTemplateBenchmark(
        "Stream 1'000'000 Apache/nginx Common entries to LogTable",
        "Apache/nginx Common Log Format",
        &test_common::ApacheCommonFormat,
        "bench_regex_apache_common.log"
    );
    RegisterTemplateBenchmark(
        "Stream 1'000'000 Apache error entries to LogTable",
        "Apache error log",
        &test_common::ApacheErrorFormat,
        "bench_regex_apache_error.log"
    );
    RegisterTemplateBenchmark(
        "Stream 1'000'000 Java / log4j / SLF4J entries to LogTable",
        "Java / log4j / SLF4J Logback",
        &test_common::JavaLogFormat,
        "bench_regex_java_log.log"
    );

    RegisterStreaming("Stream 1'000'000 Java multi-line (indented) records to LogTable", FULL_TIER, [] {
        const RegexTemplate *tmpl = FindTemplateByName("Java / log4j / SLF4J Logback");
        if (tmpl == nullptr || tmpl->continuation != ContinuationMode::Indented)
        {
            throw std::runtime_error("the Java template is missing or not indented");
        }
        const std::string pattern{tmpl->regex.pattern};
        const std::string headerAnchor{tmpl->regex.headerAnchor};
        return StreamingFixture{
            .logFile = std::make_unique<GeneratedLogFile>(
                "bench_regex_java_multiline.log",
                StreamedRecords{
                    .count = REGEX_BENCH_LINES,
                    .seed = LARGE_FIXTURE_SEED,
                    .timestamps = DeterministicBenchmarkTimestamps(),
                },
                MultilineIndentedFormat(test_common::JavaLogFormat(), /*everyN=*/10)
            ),
            .parser = [pattern, headerAnchor](FileLineSource &source, ParseSink &sink, const ParserOptions &options) {
                ParseFile(
                    source,
                    RegexSpec({.pattern = pattern, .headerAnchor = headerAnchor}, ContinuationMode::Indented),
                    sink,
                    options
                );
            },
        };
    });

    RegisterStreaming("Stream 1'000'000 Python traceback (UntilNextHeader) records to LogTable", FULL_TIER, [] {
        return MakePythonTracebackFixture("test-python-traceback", "", "bench_regex_python_traceback.log");
    });

    // The header anchor lets the parser recognise a header line without running the full pattern. The two
    // benchmarks parse the same file with and without the anchor and time only the parse loop (LogTable::AppendBatch
    // excluded), so the gap between them is the speedup of the anchor.
    RegisterStreaming(
        "Python-traceback header anchor (parse-loop only): baseline (main-pattern probe)",
        FULL_TIER,
        [] {
            return MakePythonTracebackFixture("test-python-traceback-anchor", "", "bench_regex_header_baseline.log");
        },
        StreamingOptions{.parseLoopOnly = true, .iterations = FAST_LARGE_ITERATIONS}
    );
    RegisterStreaming(
        "Python-traceback header anchor (parse-loop only): anchored",
        FULL_TIER,
        [] {
            return MakePythonTracebackFixture(
                "test-python-traceback-anchor", PYTHON_TRACEBACK_ANCHOR, "bench_regex_header_anchored.log"
            );
        },
        StreamingOptions{.parseLoopOnly = true, .iterations = FAST_LARGE_ITERATIONS}
    );
}

} // namespace bench
