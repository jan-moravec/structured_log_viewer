/**
 * @brief Options that control a parse.
 *
 * ParserOptions carries the stop token, the configured columns that decide which values are converted to timestamps
 * while parsing, the zone and clock they are read with, and the knobs for the parallel file pipeline:
 * thread count and batch size. It also holds the longest line a live stream buffers. It holds plain values only, so a
 * parse never reads a process-wide setting.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/config/column.hpp"
#include "loglib/core/bytes_producer.hpp"
#include "loglib/core/stop_token.hpp"
#include "loglib/time/source_time.hpp"

#include <jspdlog/jspdlog.h>

#include <cstddef>
#include <vector>

namespace loglib
{

/** @brief Thread cap used when ParserOptions::threads is 0, applied on top of the hardware concurrency. */
inline constexpr unsigned int DEFAULT_MAX_PARSE_THREADS = 16;

/** @brief The most threads a parse uses. A larger ParserOptions::threads counts as this value. */
inline constexpr unsigned int MAX_PARSE_THREADS = 1024;

/** @brief Batch size of the file pipeline used when ParserOptions::batchSizeBytes is 0. */
inline constexpr std::size_t DEFAULT_PARSE_BATCH_BYTES = std::size_t{1024} * 1024;

/**
 * @brief Options for ParseFile, ParseStream and DetectAndParseStream.
 *
 * threads and batchSizeBytes tune the parallel static-file pipeline, and zero for either selects the default.
 */
struct ParserOptions
{
    /** @brief Cancels the parse when its source requests a stop. */
    StopToken stopToken;

    /**
     * @brief The configured columns, of every type, empty when none are known yet.
     *
     * Workers convert the values of a Time column with the formats of that column. They also convert a key that no
     * column uses when IsTimeKeyName says its name marks a time, with DefaultTimeParseFormats, so a new file gets its
     * times converted on the worker threads without any configuration. The values of a key that another column uses are
     * left as they are.
     *
     * The JSON parser flattens a nested object into one key for each of its fields. It keeps the object whole, as its
     * JSON text, when a column of type String with autoDetect off has the path of the object among its keys.
     */
    std::vector<Column> columns;

    /**
     * @brief The zone in which timestamps that carry no offset were written, and the clock that gives the reference
     * time for formats without a year, such as the RFC 3164 syslog header.
     *
     * A file parse reads the clock once when it starts, so every line of one file gets the same year and the result
     * does not depend on how long the file takes to read. A stream reads it once for each batch, so a stream that runs
     * across New Year gives the rows after it the new year.
     */
    SourceTimeSettings sourceTime;

    /**
     * @brief The most worker threads the static-file pipeline uses. Zero means the smaller of the hardware thread
     * count and DEFAULT_MAX_PARSE_THREADS. A value above MAX_PARSE_THREADS counts as that.
     */
    unsigned int threads = 0;

    /**
     * @brief The size of the byte ranges the static-file pipeline hands to its workers. Zero means
     * DEFAULT_PARSE_BATCH_BYTES. Ranges are extended so that no line is split.
     *
     * With the default, the workers share the ranges of a small file in smaller parts, so that there is work for every
     * thread. The sink still gets the rows of whole ranges.
     */
    std::size_t batchSizeBytes = 0;

    /**
     * @brief The longest line, and the longest multi-line record, that a live stream buffers.
     *
     * A longer line is dropped with one error, and parsing continues after its newline. If a record grows beyond the
     * limit, the extra continuation lines are dropped and reported in one error, and the record is kept.
     */
    std::size_t maxLineBytes = DEFAULT_MAX_LINE_BYTES;

    /** @brief Receives the diagnostics of this parse. The default writes nothing. */
    jspdlog::json_logger logger;
};

} // namespace loglib
