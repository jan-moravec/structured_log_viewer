/**
 * @brief Serializers that turn LogRecord values into the text of each log format.
 *
 * Tests and benchmarks need the same data in several formats. Each LogFormat writes records as JSON lines, logfmt, CSV
 * or one of the regex-template shapes, so the same record sequence can go through different formats and the figures
 * stay comparable. The record type is in log_record.hpp and the random records are in log_generator.hpp.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <test_common/log_record.hpp>

#include <functional>
#include <string>
#include <string_view>

namespace test_common
{

/**
 * @brief A serializer from LogRecord to the text of one format.
 *
 * The header writer runs once before any record. It is empty for formats that describe themselves, and it is not empty
 * for formats with a schema such as CSV. The line writer writes one record per line and must not add the trailing
 * newline, because the caller ends the line. SerializeRecords and GeneratedLogFile check this in debug builds.
 *
 * A format may lower values its syntax cannot express. Logfmt, for example, writes a nested array or object as a quoted
 * JSON string. The round-trip tests of the logfmt parser pin which value families survive each format. Extend them when
 * adding a LogFormat.
 */
struct LogFormat
{
    /** @brief The file extension that suits the format, with the dot. */
    std::string_view suggestedExtension;
    /** @brief Writes the text that comes before the first record, given the column order. */
    std::function<std::string(const RecordSchema &)> writeHeader;
    /** @brief Writes one record as one line, without the newline. */
    std::function<std::string(const LogRecord &)> writeLine;
};

/** @brief JSON Lines, one compact JSON object per line. The round trip through the JSON format is lossless. */
LogFormat JsonLines();

/**
 * @brief Logfmt, whitespace-separated key=value pairs in sorted key order, quoted only when a value is not bare-safe.
 *
 * The format is lossy. A null becomes an empty value, and a nested array or object becomes a quoted JSON string, so
 * the field count survives and the structure does not. Booleans and numbers are written bare, and the parser types
 * them again. Keys must be bare-safe, with no whitespace, equals sign, quote or backslash, because logfmt cannot quote
 * a key. The writer checks this in debug builds.
 */
LogFormat Logfmt();

/**
 * @brief CSV as in RFC 4180, with commas only.
 *
 * Each record writes its cells in schema order, and a cell with a comma, quote, CR or LF is quoted. The header writer
 * returns the schema as the header line. A nested array or object becomes a quoted compact JSON cell, booleans and
 * numbers are written bare, and a null or missing key is an empty cell, which the CSV format then leaves out of the
 * row. An empty schema gives CSV lines without a header in the sorted key order of each record. Real fixtures should
 * pass a schema.
 */
LogFormat Csv(RecordSchema schema = {});

/*
 * The factories below write lines that a built-in regex template of loglib::RegexTemplateCatalog parses without
 * error. They reuse the fields that GenerateRandomLogRecord sets, which are timestamp, level and message. They make the
 * extra fields of each format, such as the client address, HTTP verb, logger and process id, from small fixed pools
 * with a random generator seeded from the line number, so a fixed seed gives the same lines. The round-trip tests in
 * test_regex_template_generators guard against drift between a factory and its template.
 */

/** @brief Syslog as in RFC 3164: "MMM DD HH:MM:SS host program[pid]: message". */
LogFormat SyslogRfc3164Format();

/** @brief The Apache and nginx Combined Log Format, which adds the referrer and the user agent to the common format. */
LogFormat ApacheCombinedFormat();

/** @brief The Apache and nginx Common Log Format, without the referrer and the user agent. */
LogFormat ApacheCommonFormat();

/**
 * @brief The Apache error log: "[Www Mon DD HH:MM:SS YYYY] [module:level] [pid n] [client ip:port] message".
 *
 * About a quarter of the lines use the older shape "[time] [level] [client ip] message".
 */
LogFormat ApacheErrorFormat();

/** @brief Java logging as log4j and Logback write it: "YYYY-MM-DD HH:MM:SS,mmm LEVEL [thread] logger - message". */
LogFormat JavaLogFormat();

/**
 * @brief The keys of a record in sorted order, or an empty list if the record is not an object. Use it for a CSV
 * header.
 */
RecordSchema DeriveSchemaFromRecord(const LogRecord &record);

} // namespace test_common
