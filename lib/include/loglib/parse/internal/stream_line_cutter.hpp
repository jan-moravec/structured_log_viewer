/**
 * @brief Cuts the bytes of a live stream into lines.
 *
 * The streaming loop reads blocks from the producer, which end anywhere. StreamLineCutter keeps the bytes that do not
 * yet form a line, hands out each complete line, drops the carriage return and, for a format that wants it, the byte
 * order mark of the first line. It also guards the memory of the loop: a line that grows past the limit is dropped, and
 * the cutter skips the rest of it. It knows nothing about decoders, records or errors, so one compiled copy serves
 * every format.
 *
 * Next runs once per line, so its fast path is defined here and the rare paths are in the source file. Otherwise a
 * build without link-time optimization would pay a call for every line.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/parse/internal/line_decoder.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace loglib::internal
{

/** @brief One line of the stream, without its line break. */
struct StreamLine
{
    /** @brief The line without the carriage return. It keeps the byte order mark, because the stored raw text keeps it.
     */
    std::string_view text;
    /** @brief The same line without the byte order mark, which is what a decoder gets. */
    std::string_view decodable;
};

/** @brief What the next call to StreamLineCutter::Next found. */
enum class CutStatus : uint8_t
{
    /** @brief A line was returned. */
    Line,
    /** @brief The bytes held so far end inside a line. Append more, or take the rest at the end of the stream. */
    NeedMoreBytes,
    /**
     * @brief The bytes held so far reached the limit without a line break. They are dropped, and so is the rest of the
     * line.
     */
    OversizedLine,
};

/**
 * @brief Splits appended bytes into lines.
 *
 * A StreamLine is valid until the next call to Append or Next. The cutter takes the first line out of the bytes it was
 * created with, which an earlier stage such as format detection read from the producer.
 */
class StreamLineCutter
{
public:
    /**
     * @brief Creates a cutter that starts with the bytes in readAhead.
     *
     * A line longer than maxLineBytes is dropped. With stripsBom the first line loses a leading byte order mark in
     * StreamLine::decodable.
     */
    StreamLineCutter(std::string readAhead, size_t maxLineBytes, bool stripsBom) noexcept;

    /** @brief Adds bytes that the producer delivered. */
    void Append(const char *bytes, size_t count)
    {
        mCarry.append(bytes, count);
    }

    /** @brief True when the cutter holds bytes that Next or TakeLast has not handed out. */
    [[nodiscard]] bool HasBytes() const noexcept
    {
        return mPosition < mCarry.size();
    }

    /** @brief Hands out the next complete line, or says why there is none. */
    [[nodiscard]] CutStatus Next(StreamLine &line)
    {
        if (mSkippingOversizedLine && !SkipRestOfOversizedLine())
        {
            return CutStatus::NeedMoreBytes;
        }
        const size_t newline = mCarry.find('\n', std::max(mPosition, mSearched));
        if (newline == std::string::npos)
        {
            return HandleNoLineBreak();
        }
        line = MakeLine(mPosition, newline);
        mPosition = newline + 1;
        return CutStatus::Line;
    }

    /**
     * @brief Hands out the bytes after the last line break as a line, at the end of the stream. Returns false when
     * there are none.
     */
    [[nodiscard]] bool TakeLast(StreamLine &line);

private:
    StreamLine MakeLine(size_t begin, size_t end) noexcept
    {
        std::string_view text(mCarry.data() + begin, end - begin);
        if (!text.empty() && text.back() == '\r')
        {
            text.remove_suffix(1);
        }
        std::string_view decodable = text;
        // Only the first line of the stream can start with a byte order mark.
        if (mStripsBom && !mSawFirstLine && decodable.starts_with(UTF8_BYTE_ORDER_MARK))
        {
            decodable.remove_prefix(UTF8_BYTE_ORDER_MARK.size());
        }
        mSawFirstLine = true;
        return StreamLine{.text = text, .decodable = decodable};
    }

    /** @brief Throws away the lines handed out, and drops the held bytes when they exceed the limit. */
    CutStatus HandleNoLineBreak();

    /** @brief Drops the bytes up to the end of the oversized line. Returns false while its end has not arrived. */
    bool SkipRestOfOversizedLine();

    std::string mCarry;
    /** @brief Where the first byte of the next line is. */
    size_t mPosition = 0;
    /**
     * @brief Bytes before this offset are known to hold no line break, so a long line is not searched again after each
     * read.
     */
    size_t mSearched = 0;
    size_t mMaxLineBytes;
    bool mStripsBom;
    bool mSawFirstLine = false;
    bool mSkippingOversizedLine = false;
};

} // namespace loglib::internal
