/**
 * Round trips of the record writers that exist for the built-in regex templates. Each case writes 1000 random records
 * and parses them with the matching template, and every line must give one row without an error. The sample lines of
 * the templates cover only a few shapes, so these cases are what keeps the writers and the patterns in step.
 */

#include <loglib_test/parse_only.hpp>

#include <loglib_test/format_specs.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>

#include <loglib/core/log_data.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>
#include <test_common/log_record.hpp>

#include <catch2/catch_all.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/** Writes the records to the file, parses it with the pattern and checks that every line parsed. */
ParseResult RoundTripThroughTemplate(
    const std::vector<test_common::LogRecord> &records,
    const test_common::LogFormat &format,
    const std::string &templateName,
    const std::string &filePath
)
{
    const test_common::RecordSchema emptySchema;
    const std::string text = SerializeRecords(records, format, emptySchema);

    const RegexTemplate *tmpl = FindTemplateByName(templateName);
    REQUIRE(tmpl != nullptr);

    const FormatSpec templateFormat = RegexSpec(tmpl->regex, tmpl->continuation);
    ParseResult result = ParseSource(templateFormat, MemorySource(text, filePath));

    // The first error names the line that failed.
    CHECK(result.errors.empty());
    if (!result.errors.empty())
    {
        FAIL("First error: " << FormatParseError(result.errors.front()));
    }
    REQUIRE(result.data.Lines().size() == records.size());
    return result;
}

constexpr std::uint32_t GENERATOR_TEST_SEED = 0xA11CE;
constexpr std::size_t GENERATOR_TEST_LINES = 1000;

} // namespace

TEST_CASE("Synthesized syslog lines parse under Syslog (RFC3164)", "[regex_template_generators]")
{
    const auto records = test_common::GenerateRandomLogRecords(GENERATOR_TEST_LINES, GENERATOR_TEST_SEED);
    RoundTripThroughTemplate(records, test_common::SyslogRfc3164Format(), "Syslog (RFC3164)", "regex_gen_syslog.log");
}

TEST_CASE(
    "Synthesized Apache Combined lines parse under Apache/nginx Combined Log Format", "[regex_template_generators]"
)
{
    const auto records = test_common::GenerateRandomLogRecords(GENERATOR_TEST_LINES, GENERATOR_TEST_SEED);
    RoundTripThroughTemplate(
        records,
        test_common::ApacheCombinedFormat(),
        "Apache/nginx Combined Log Format",
        "regex_gen_apache_combined.log"
    );
}

TEST_CASE("Synthesized Apache Common lines parse under Apache/nginx Common Log Format", "[regex_template_generators]")
{
    const auto records = test_common::GenerateRandomLogRecords(GENERATOR_TEST_LINES, GENERATOR_TEST_SEED);
    RoundTripThroughTemplate(
        records, test_common::ApacheCommonFormat(), "Apache/nginx Common Log Format", "regex_gen_apache_common.log"
    );
}

TEST_CASE("Synthesized Apache error lines parse under Apache error log", "[regex_template_generators]")
{
    const auto records = test_common::GenerateRandomLogRecords(GENERATOR_TEST_LINES, GENERATOR_TEST_SEED);
    const ParseResult result = RoundTripThroughTemplate(
        records, test_common::ApacheErrorFormat(), "Apache error log", "regex_gen_apache_error.log"
    );

    // A module and a level in one tag are split, so level holds the level only.
    size_t withModule = 0;
    for (const LogLine &line : result.data.Lines())
    {
        const LogValue level = ValueByName(line, result.data.Keys(), "level");
        const auto levelView = AsStringView(level);
        REQUIRE(levelView.has_value());
        CHECK_FALSE(levelView->contains(':'));
        if (std::holds_alternative<std::string_view>(ValueByName(line, result.data.Keys(), "module")))
        {
            ++withModule;
        }
    }
    // Both forms of Apache are written.
    CHECK(withModule > 0);
    CHECK(withModule < records.size());
}

TEST_CASE("Synthesized Java log lines parse under Java / log4j / SLF4J Logback", "[regex_template_generators]")
{
    const auto records = test_common::GenerateRandomLogRecords(GENERATOR_TEST_LINES, GENERATOR_TEST_SEED);
    RoundTripThroughTemplate(
        records, test_common::JavaLogFormat(), "Java / log4j / SLF4J Logback", "regex_gen_java_log.log"
    );
}
