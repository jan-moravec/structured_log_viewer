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

#include <loglib/config/format_spec.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <functional>
#include <memory>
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

/** The format of the shipped template of the given name. */
FormatSpec TemplateSpec(std::string_view templateName)
{
    const RegexTemplate *tmpl = FindTemplateByName(templateName);
    if (tmpl == nullptr)
    {
        throw std::runtime_error("regex template not found: " + std::string(templateName));
    }
    return RegexSpec(tmpl->regex, tmpl->continuation);
}

/** A file of the benchmark's own, written in the format that the factory makes. */
SharedLogFile TemplateFile(std::function<test_common::LogFormat()> factory)
{
    return MakeLazy<GeneratedLogFile>([factory = std::move(factory)] {
        return MakeLogFile(REGEX_BENCH_LINES, factory());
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

/** The format of the Python-traceback lines, with or without the anchor that recognizes a header line. */
FormatSpec PythonTracebackSpec(const std::string &headerAnchor)
{
    return RegexSpec(
        {.pattern = PYTHON_TRACEBACK_PATTERN, .headerAnchor = headerAnchor}, ContinuationMode::UntilNextHeader
    );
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
    RegisterStreaming(
        "Stream 1'000'000 Syslog (RFC3164) entries to LogTable",
        FULL_TIER,
        TemplateFile(&test_common::SyslogRfc3164Format),
        TemplateSpec("Syslog (RFC3164)")
    );

    // The Apache combined rows through the template, through LoadFile with no configuration, and through the stream
    // flow with every column declared up front.
    const SharedLogFile combined = LargeLogFile(LogFileFormat::ApacheCombined, REGEX_BENCH_LINES);
    const FormatSpec combinedSpec = TemplateSpec("Apache/nginx Combined Log Format");
    RegisterStreaming("Stream 1'000'000 Apache/nginx Combined entries to LogTable", FULL_TIER, combined, combinedSpec);
    RegisterLoadFile("LoadFile on 1'000'000 Apache/nginx Combined entries", FULL_TIER, combined);
    RegisterStreaming(
        "Stream 1'000'000 Apache/nginx Combined entries to LogTable (declared configuration)",
        FULL_TIER,
        combined,
        combinedSpec,
        StreamingOptions{.declaredConfiguration = true}
    );

    RegisterStreaming(
        "Stream 1'000'000 Apache/nginx Common entries to LogTable",
        FULL_TIER,
        TemplateFile(&test_common::ApacheCommonFormat),
        TemplateSpec("Apache/nginx Common Log Format")
    );
    RegisterStreaming(
        "Stream 1'000'000 Apache error entries to LogTable",
        FULL_TIER,
        TemplateFile(&test_common::ApacheErrorFormat),
        TemplateSpec("Apache error log")
    );
    RegisterStreaming(
        "Stream 1'000'000 Java / log4j / SLF4J entries to LogTable",
        FULL_TIER,
        TemplateFile(&test_common::JavaLogFormat),
        TemplateSpec("Java / log4j / SLF4J Logback")
    );

    const FormatSpec java = TemplateSpec("Java / log4j / SLF4J Logback");
    if (java.continuation != ContinuationMode::Indented)
    {
        throw std::runtime_error("the Java template is not indented");
    }
    RegisterStreaming(
        "Stream 1'000'000 Java multi-line (indented) records to LogTable",
        FULL_TIER,
        TemplateFile([] { return MultilineIndentedFormat(test_common::JavaLogFormat(), /*everyN=*/10); }),
        java
    );

    const SharedLogFile traceback = TemplateFile([] { return PythonTracebackFormat(/*everyN=*/10); });
    RegisterStreaming(
        "Stream 1'000'000 Python traceback (UntilNextHeader) records to LogTable",
        FULL_TIER,
        traceback,
        PythonTracebackSpec("")
    );

    // The header anchor lets the parser recognise a header line without running the full pattern. The two
    // benchmarks parse the same file with and without the anchor and time only the parse loop (LogTable::AppendBatch
    // excluded), so the gap between them is the speedup of the anchor.
    RegisterStreaming(
        "Python-traceback header anchor (parse-loop only): baseline (main-pattern probe)",
        FULL_TIER,
        traceback,
        PythonTracebackSpec(""),
        StreamingOptions{.parseLoopOnly = true, .iterations = FAST_LARGE_ITERATIONS}
    );
    RegisterStreaming(
        "Python-traceback header anchor (parse-loop only): anchored",
        FULL_TIER,
        traceback,
        PythonTracebackSpec(PYTHON_TRACEBACK_ANCHOR),
        StreamingOptions{.parseLoopOnly = true, .iterations = FAST_LARGE_ITERATIONS}
    );
}

} // namespace bench
