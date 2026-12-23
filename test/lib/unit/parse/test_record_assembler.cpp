/**
 * Tests of the continuation rules in RecordAssembler. A case is a list of lines, each one an event for the assembler,
 * as a parse driver would send it, and the errors that the run must report in order.
 */

#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/parse/internal/record_assembler.hpp>

#include <catch2/catch_all.hpp>

#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace loglib;
using loglib::internal::RecordAssembler;

namespace
{

constexpr KeyId TARGET_KEY = 3;
constexpr KeyId OTHER_KEY = 1;

/** What one line of the input is. */
enum class Line
{
    /** A header whose target field holds text. */
    HeaderText,
    /** A header whose target field holds a number. */
    HeaderNumber,
    /** A header whose target field holds a boolean. */
    HeaderBoolean,
    /** A header whose target field holds a time. */
    HeaderTime,
    /** A header without the target field. */
    HeaderMissing,
    /** A header of a format that names no target. */
    HeaderNoTarget,
    Continuation,
    Blank,
    /** A line with a decode error, which the driver reports. */
    DecodeError,
    /** A line that the decoder skipped. */
    Skipped,
    /** The driver seals the open record, as a stream does when the record gets old. */
    Seal,
    EndOfInput,
};

struct Case
{
    std::string name;
    std::vector<Line> lines;
    size_t maxRecordBytes = std::numeric_limits<size_t>::max();
    std::vector<ParseError> expected;
};

/** Sends each line to an assembler the way the drivers do, and returns the errors in the order they arrived. */
std::vector<ParseError> Drive(const Case &testCase)
{
    std::vector<ParseError> errors;
    RecordAssembler assembler(errors, testCase.maxRecordBytes);
    std::vector<CompactLogValue> values;
    size_t lineNumber = 0;
    for (const Line line : testCase.lines)
    {
        ++lineNumber;
        switch (line)
        {
        case Line::HeaderText:
        case Line::HeaderNumber:
        case Line::HeaderBoolean:
        case Line::HeaderTime:
        case Line::HeaderMissing:
        case Line::HeaderNoTarget:
            if (assembler.IsOpen())
            {
                assembler.Close(values);
            }
            values.clear();
            if (line == Line::HeaderNoTarget)
            {
                assembler.NoteHeaderWithoutTarget();
                break;
            }
            if (line == Line::HeaderText)
            {
                values.push_back(CompactLogValue::MakeOwnedString(0, 0).WithKey(TARGET_KEY));
            }
            else if (line == Line::HeaderBoolean)
            {
                values.push_back(CompactLogValue::MakeBool(true).WithKey(TARGET_KEY));
            }
            else if (line == Line::HeaderTime)
            {
                values.push_back(CompactLogValue::MakeTimestamp(TimeStamp{}).WithKey(TARGET_KEY));
            }
            else if (line == Line::HeaderNumber)
            {
                values.push_back(CompactLogValue::MakeInt64(5).WithKey(TARGET_KEY));
            }
            else
            {
                values.push_back(CompactLogValue::MakeInt64(5).WithKey(OTHER_KEY));
            }
            assembler.Open(values, lineNumber, TARGET_KEY);
            break;
        case Line::Continuation:
            assembler.AddContinuation("  text", lineNumber);
            break;
        case Line::Blank:
            assembler.AddBlank();
            break;
        case Line::DecodeError:
            assembler.EndRun();
            errors.push_back(ParseError{.firstLine = lineNumber, .lastLine = lineNumber, .message = "decode error"});
            break;
        case Line::Skipped:
            assembler.EndRun();
            break;
        case Line::Seal:
            if (assembler.IsOpen())
            {
                assembler.Close(values);
            }
            break;
        case Line::EndOfInput:
            if (assembler.IsOpen())
            {
                assembler.Close(values);
            }
            assembler.EndRun();
            break;
        }
    }
    return errors;
}

ParseError Error(size_t firstLine, size_t lastLine, std::string message)
{
    return ParseError{.firstLine = firstLine, .lastLine = lastLine, .message = std::move(message)};
}

constexpr std::string_view MISSING = "target field is not present in the record";
constexpr std::string_view NOT_TEXT = "target field is not a string";

std::string Dropped(std::string_view prefix, std::string_view reason)
{
    return std::string(prefix).append(reason).append(".");
}

} // namespace

TEST_CASE("RecordAssembler reports each run of dropped continuation lines once", "[record_assembler]")
{
    using enum Line;
    // NOLINTBEGIN(readability-trailing-comma)
    const std::vector<Case> cases = {
        {.name = "no continuation lines, no errors", .lines = {HeaderText, HeaderText, EndOfInput}, .expected = {}},
        {.name = "continuation lines of a text field are kept",
         .lines = {HeaderText, Continuation, Blank, Continuation, EndOfInput},
         .expected = {}},
        {.name = "one orphan at the start",
         .lines = {Continuation, HeaderText, EndOfInput},
         .expected = {Error(1, 1, "1 orphaned continuation line dropped.")}},
        {.name = "orphans at the start",
         .lines = {Continuation, Continuation, HeaderText, EndOfInput},
         .expected = {Error(1, 2, "2 orphaned continuation lines dropped.")}},
        {.name = "blank lines inside an orphan run are not counted",
         .lines = {Continuation, Blank, Continuation, HeaderText, EndOfInput},
         .expected = {Error(1, 3, "2 orphaned continuation lines dropped.")}},
        {.name = "blank lines after an orphan run are not part of it",
         .lines = {Continuation, Blank, HeaderText, EndOfInput},
         .expected = {Error(1, 1, "1 orphaned continuation line dropped.")}},
        {.name = "a missing target drops the lines",
         .lines = {HeaderMissing, Continuation, Continuation, EndOfInput},
         .expected = {Error(2, 3, Dropped("2 continuation lines dropped: ", MISSING))}},
        {.name = "a number target drops the lines, blank lines inside the run do not count",
         .lines = {HeaderNumber, Continuation, Blank, Continuation, HeaderText, EndOfInput},
         .expected = {Error(2, 4, Dropped("2 continuation lines dropped: ", NOT_TEXT))}},
        {.name = "a boolean target and a time target drop the lines",
         .lines = {HeaderBoolean, Continuation, HeaderTime, Continuation, EndOfInput},
         .expected =
             {
                 Error(2, 2, Dropped("1 continuation line dropped: ", NOT_TEXT)),
                 Error(4, 4, Dropped("1 continuation line dropped: ", NOT_TEXT)),
             }},
        {.name = "a format without a target drops the lines as missing, not as orphans",
         .lines = {HeaderNoTarget, Continuation, Continuation, HeaderText, EndOfInput},
         .expected = {Error(2, 3, Dropped("2 continuation lines dropped: ", MISSING))}},
        {.name = "the byte limit drops the lines that do not fit",
         .lines = {HeaderText, Continuation, Continuation, Continuation, Continuation, Continuation, EndOfInput},
         .maxRecordBytes = 20,
         .expected = {Error(4, 6, "3 continuation lines dropped: the record reached the 20-byte limit.")}},
        {.name = "a header ends a run",
         .lines = {HeaderNumber, Continuation, HeaderText, Continuation, EndOfInput},
         .expected = {Error(2, 2, Dropped("1 continuation line dropped: ", NOT_TEXT))}},
        {.name = "a decode error ends a run, and the lines after it are a new run",
         .lines = {HeaderNumber, Continuation, Continuation, DecodeError, Continuation, EndOfInput},
         .expected =
             {
                 Error(2, 3, Dropped("2 continuation lines dropped: ", NOT_TEXT)),
                 Error(4, 4, "decode error"),
                 Error(5, 5, Dropped("1 continuation line dropped: ", NOT_TEXT)),
             }},
        {.name = "a skipped line ends an orphan run",
         .lines = {Continuation, Skipped, Continuation, EndOfInput},
         .expected =
             {
                 Error(1, 1, "1 orphaned continuation line dropped."),
                 Error(3, 3, "1 orphaned continuation line dropped."),
             }},
        {.name = "the end of the input ends a run",
         .lines = {Continuation, Continuation, EndOfInput},
         .expected = {Error(1, 2, "2 orphaned continuation lines dropped.")}},
        {.name = "sealing the record ends its run, and later lines are orphaned",
         .lines = {HeaderNumber, Continuation, Seal, Continuation, Continuation, EndOfInput},
         .expected =
             {
                 Error(2, 2, Dropped("1 continuation line dropped: ", NOT_TEXT)),
                 Error(4, 5, "2 orphaned continuation lines dropped."),
             }},
        {.name = "errors come in the order of their first line",
         .lines = {Continuation, DecodeError, Continuation, DecodeError, HeaderNumber, Blank, Continuation, EndOfInput},
         .expected = {
             Error(1, 1, "1 orphaned continuation line dropped."),
             Error(2, 2, "decode error"),
             Error(3, 3, "1 orphaned continuation line dropped."),
             Error(4, 4, "decode error"),
             Error(7, 7, Dropped("1 continuation line dropped: ", NOT_TEXT)),
         }},
    };

    // NOLINTEND(readability-trailing-comma)

    for (const Case &testCase : cases)
    {
        INFO(testCase.name);
        CHECK(Drive(testCase) == testCase.expected);
    }
}

TEST_CASE("RecordAssembler keeps the text of the lines that join the record", "[record_assembler]")
{
    std::vector<ParseError> errors;
    RecordAssembler assembler(errors, std::numeric_limits<size_t>::max(), /*keepRawText=*/true);
    std::vector<CompactLogValue> values{CompactLogValue::MakeOwnedString(0, 0).WithKey(TARGET_KEY)};
    assembler.Open(values, 1, TARGET_KEY);

    assembler.AddBlank();
    CHECK(assembler.AddContinuation("one", 3));
    assembler.AddBlank();
    assembler.AddBlank();
    CHECK(assembler.AddContinuation("two", 6));
    assembler.AddBlank();

    CHECK(assembler.ContinuationText() == "\none\ntwo");
    // The blank lines between the continuation lines stay in the raw text. The one after the last line does not.
    CHECK(assembler.RawContinuationText() == "\n\none\n\n\ntwo");
    CHECK(assembler.LastLine() == 6);
    CHECK(errors.empty());
}
