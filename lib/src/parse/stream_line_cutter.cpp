#include "loglib/parse/internal/stream_line_cutter.hpp"

#include <cstddef>
#include <string>
#include <utility>

namespace loglib::internal
{

StreamLineCutter::StreamLineCutter(std::string readAhead, size_t maxLineBytes, bool stripsBom) noexcept
    : mCarry(std::move(readAhead)), mMaxLineBytes(maxLineBytes), mStripsBom(stripsBom)
{
}

bool StreamLineCutter::TakeLast(StreamLine &line)
{
    if (!HasBytes())
    {
        return false;
    }
    line = MakeLine(mPosition, mCarry.size());
    mPosition = mCarry.size();
    return true;
}

CutStatus StreamLineCutter::HandleNoLineBreak()
{
    mCarry.erase(0, mPosition);
    mPosition = 0;
    mSearched = mCarry.size();
    if (mCarry.size() > mMaxLineBytes)
    {
        mCarry.clear();
        mSearched = 0;
        mSkippingOversizedLine = true;
        return CutStatus::OversizedLine;
    }
    return CutStatus::NeedMoreBytes;
}

bool StreamLineCutter::SkipRestOfOversizedLine()
{
    const size_t newline = mCarry.find('\n');
    if (newline == std::string::npos)
    {
        mCarry.clear();
        mSearched = 0;
        mPosition = 0;
        return false;
    }
    mCarry.erase(0, newline + 1);
    mPosition = 0;
    mSearched = 0;
    mSkippingOversizedLine = false;
    return true;
}

} // namespace loglib::internal
