#include "session/stream_pause_scope.hpp"

#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "session/log_session.hpp"

namespace logapp
{

StreamPauseScope::StreamPauseScope(LogSession &session)
    : mSession(&session), mHold(session.HoldRows())
{
}

StreamPauseScope::~StreamPauseScope()
{
    if (!mSession.isNull() && mHold.has_value())
    {
        mSession->ReleaseRows(*mHold);
    }
}

bool StreamPauseScope::IsIntact() const
{
    if (mSession.isNull())
    {
        return false;
    }
    return mHold.has_value() ? mSession->Model()->Sink()->IsHeldBy(*mHold) : !mSession->Model()->IsStreamingActive();
}

std::uint64_t StreamPauseScope::DroppedRows() const
{
    return mHold.has_value() && IsIntact() ? mSession->Model()->Sink()->DropCountSinceHold() : 0;
}

void StreamPauseScope::Abandon() noexcept
{
    mHold.reset();
}

} // namespace logapp
