/**
 * @brief The record type that the log generator and the test fixtures share, whatever the output format.
 *
 * A LogRecord holds the fields of one log line. The format writers in log_format.hpp turn it into JSON lines, logfmt,
 * CSV or a regex-friendly text line, so a test can make the same data in every format.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

// Glaze names a local lambda emit, and the Qt emit macro would rewrite it in a translation unit that includes Qt
// headers first.
#pragma push_macro("emit")
#undef emit
#include <glaze/glaze.hpp>
#pragma pop_macro("emit")

#include <string>
#include <vector>

namespace test_common
{

/**
 * @brief One log record, a format-independent set of named values.
 *
 * It is backed by the ordered generic JSON value of Glaze, so the keys iterate in the same sorted order in every
 * format. Nested arrays and objects are allowed. The wide-row generator uses them.
 */
using LogRecord = glz::generic_sorted_u64;

/** @brief The column order for formats with a schema, CSV and regex templates. Empty for JSON lines and logfmt. */
using RecordSchema = std::vector<std::string>;

} // namespace test_common
