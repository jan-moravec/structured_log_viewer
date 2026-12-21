/**
 * @brief Reads bytes from a BytesProducer until a test has what it waits for.
 *
 * The tests of the stdin, tailing, TCP and UDP producers all need to collect what a producer delivers within a time
 * budget. DrainUntil does that for any producer with a stop condition on the bytes read so far, and DrainBytes covers
 * the common case of waiting for a number of bytes.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/core/bytes_producer.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <span>
#include <string>
#include <utility>

namespace loglib_test
{

/**
 * @brief Reads from a producer until done returns true for the bytes read so far, the producer closes or the budget
 * runs out, and returns the bytes.
 *
 * Between empty reads it waits in WaitForBytes for at most wait, so an idle producer costs no CPU.
 */
template <typename Done>
[[nodiscard]] std::string DrainUntil(
    loglib::BytesProducer &producer,
    std::chrono::milliseconds budget,
    Done done,
    std::chrono::milliseconds wait = std::chrono::milliseconds{25}
)
{
    std::string bytes;
    std::array<char, 4096> chunk{};
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (!done(std::as_const(bytes)) && std::chrono::steady_clock::now() < deadline)
    {
        const std::size_t got = producer.Read(std::span<char>(chunk));
        if (got > 0)
        {
            bytes.append(chunk.data(), got);
            continue;
        }
        if (producer.IsClosed())
        {
            // Bytes may have been queued just before the close, so read once more.
            for (std::size_t tail = producer.Read(std::span<char>(chunk)); tail != 0;
                 tail = producer.Read(std::span<char>(chunk)))
            {
                bytes.append(chunk.data(), tail);
            }
            break;
        }
        producer.WaitForBytes(wait);
    }
    return bytes;
}

/** @brief Reads until at least target bytes arrived, as DrainUntil does. */
[[nodiscard]] inline std::string DrainBytes(
    loglib::BytesProducer &producer, std::size_t target, std::chrono::milliseconds budget
)
{
    return DrainUntil(producer, budget, [target](const std::string &bytes) { return bytes.size() >= target; });
}

} // namespace loglib_test
