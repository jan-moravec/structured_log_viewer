/**
 * @brief Lets tests take the sources out of a LogData.
 *
 * Library code adds sources to a LogData and never takes them back: a source must outlive every row that points to it.
 * Test helpers that parse into a LogData and then splice the rows into a LogTable need to hand the sources over to the
 * table, so this struct moves them out. It is not part of the public API.
 *
 * This is part of the core module.
 */
#pragma once

#include "loglib/core/line_source.hpp"
#include "loglib/core/log_data.hpp"

#include <memory>
#include <utility>
#include <vector>

namespace loglib::internal
{

/** @brief Reaches the test hooks of LogData. */
struct LogDataTestAccess
{
    /**
     * @brief Moves every source out of data, in order. The sources keep their addresses, so the rows stay valid as long
     * as the new owner keeps them.
     */
    [[nodiscard]] static std::vector<std::unique_ptr<LineSource>> TakeSources(LogData &data)
    {
        data.mFileBeingFilled = nullptr;
        return std::exchange(data.mSources, {});
    }

    /** @brief The number of rows that fit before the rows have to move. */
    [[nodiscard]] static size_t RowCapacity(const LogData &data) noexcept
    {
        return data.mLines.capacity();
    }
};

} // namespace loglib::internal
