/**
 * @brief Sinks that tests hand to a parse or an export to see what it delivered.
 *
 * CollectingSink keeps every batch for checks after the parse returns. CountingSink only counts, with atomics, so a
 * test may read it while a live parse is still running on another thread. A test that wants the rows in a table uses
 * the library's TableSink instead. StringExportSink keeps the bytes of an export in memory.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/parse/parse_sink.hpp>

#include <atomic>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace loglib_test
{

/**
 * @brief Keeps every batch of one parse, in order, with its own key index.
 *
 * A parse calls a sink from one stage at a time, so the members need no lock. Read them after the parse returns. When
 * fileSource is set, the sink applies the line offsets and multi-line spans of each batch to it, as a table would, so
 * the rows of a file parse can give their raw text. The source must outlive the sink.
 */
class CollectingSink : public loglib::ParseSink
{
public:
    loglib::KeyIndex &Keys() override;
    void OnBatch(loglib::RowBatch batch) override;
    void OnFinished(bool cancelled) override;

    /** @brief The rows of all batches, in order. The pointers stay valid while the sink lives. */
    [[nodiscard]] std::vector<const loglib::LogLine *> Lines() const;

    /** @brief The errors of all batches, in order. */
    [[nodiscard]] std::vector<loglib::ParseError> Errors() const;

    /** @brief The number of rows in all batches. */
    [[nodiscard]] std::size_t RowCount() const;

    /** @brief The last line number the last batch reports, or 0 without a batch. */
    [[nodiscard]] std::size_t LastLineNumber() const;

    /** @brief The key index the parse interned its keys in. */
    loglib::KeyIndex keys;

    /** @brief The batches in the order they arrived. */
    std::vector<loglib::RowBatch> batches;

    /** @brief The source that learns line offsets from the batches, or null when the rows need no raw text. */
    loglib::FileLineSource *fileSource = nullptr;

    /** @brief How often OnFinished was called. */
    int finishedCalls = 0;

    /** @brief The flag of the last OnFinished call. */
    bool cancelled = false;
};

/** @brief Counts batches, rows and errors with atomics, for a test that watches a parse running on another thread. */
class CountingSink final : public loglib::ParseSink
{
public:
    loglib::KeyIndex &Keys() override;
    void OnBatch(loglib::RowBatch batch) override;
    void OnFinished(bool cancelled) override;

    /** @brief The number of batches delivered. */
    std::atomic<std::size_t> batches{0};

    /** @brief The number of rows delivered. */
    std::atomic<std::size_t> rows{0};

    /** @brief The number of errors delivered. */
    std::atomic<std::size_t> errors{0};

    /** @brief Set when OnFinished was called. */
    std::atomic<bool> finished{false};

    /** @brief The flag of the OnFinished call. */
    std::atomic<bool> cancelled{false};

private:
    loglib::KeyIndex mKeys;
};

/** @brief Keeps everything an export writes, and whether the export finished. */
class StringExportSink final : public loglib::ExportSink
{
public:
    void Write(std::string_view bytes) override
    {
        mBytes.append(bytes);
    }

    void Finish() override
    {
        mFinished = true;
    }

    /** @brief The bytes written so far. */
    [[nodiscard]] const std::string &Bytes() const noexcept
    {
        return mBytes;
    }

    /** @brief True once Finish was called. */
    [[nodiscard]] bool Finished() const noexcept
    {
        return mFinished;
    }

private:
    std::string mBytes;
    bool mFinished = false;
};

} // namespace loglib_test
