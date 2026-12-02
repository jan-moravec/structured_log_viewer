/**
 * @brief Writes session bundle files.
 *
 * WriteSessionBundle creates a bundle from a LogTable and a configuration. The format itself, which the reader shares,
 * is in config/session_bundle_format.hpp, and OpenFileSource and LoadFile in input/file_loading.hpp load the rows back.
 *
 * This is part of the output module.
 */
#pragma once

#include "loglib/config/log_configuration.hpp"
#include "loglib/core/stop_token.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace loglib
{

class LogTable;

/** @brief Settings for writing a bundle, which is one zstd frame. */
struct SessionBundleWriteOptions
{
    /** @brief The zstd compression level. 3 is a balance between speed and size. */
    int compressionLevel = 3;

    /**
     * @brief The number of zstd worker threads. Zero lets the writer use up to four, depending on the computer. A
     * negative number compresses on the calling thread.
     */
    int totalWorkers = 0;

    /** @brief Cancels the write. The writer deletes its temporary file and then throws OperationCancelled. */
    StopToken stopToken;

    /** @brief Reports progress in rows of the table. It is called by one thread at a time, in order. */
    RowProgressCallback progress;
};

/**
 * @brief Writes the metadata and every row of the table as lines of JSON, in one zstd frame with a checksum.
 *
 * The destination is replaced only after the data has been flushed to disk, so a failed write leaves an existing bundle
 * untouched. Failures throw IoError, or LimitError when the row count or a row exceeds the bundle limits. An anchor
 * finds its row by the MakePathKey of the file the row came from and by its line id, and the bundle then holds it by
 * the position of that row and by the path key of the bundle itself.
 */
void WriteSessionBundle(
    const LogTable &table,
    const LogConfiguration &configuration,
    const std::filesystem::path &destination,
    const SessionBundleWriteOptions &options = {}
);

/**
 * @brief Writes only the given rows of the table, in the order given, and nothing else.
 *
 * The bundle holds exactly rows.size() rows, which can be zero, and its metadata counts them. Anchors in the
 * configuration are renumbered to the position of their row in the bundle, and an anchor whose row is not in the list
 * is dropped. Every number must be a valid row of the table. The table is not changed.
 */
void WriteSessionBundle(
    const LogTable &table,
    const LogConfiguration &configuration,
    std::span<const std::size_t> rows,
    const std::filesystem::path &destination,
    const SessionBundleWriteOptions &options = {}
);

} // namespace loglib
