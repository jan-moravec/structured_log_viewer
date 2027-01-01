#include "session/session_source.hpp"

#include <utility>

namespace logapp
{

SessionSource::SessionSource(QObject *parent)
    : QObject(parent)
{
}

bool SessionSource::CanReopen() const noexcept
{
    return loglib::CanReopen(mDescriptor);
}

bool SessionSource::IsStandardInput() const noexcept
{
    return mDescriptor.has_value() && mDescriptor->kind == loglib::SourceDescriptor::Kind::Stdin;
}

bool SessionSource::IsNetworkStream() const noexcept
{
    return mDescriptor.has_value() && mDescriptor->kind == loglib::SourceDescriptor::Kind::NetworkStream;
}

bool SessionSource::IsFileTail() const noexcept
{
    return mDescriptor.has_value() && mDescriptor->kind == loglib::SourceDescriptor::Kind::File && mDescriptor->follow;
}

bool SessionSource::IsStream() const noexcept
{
    return mDescriptor.has_value() &&
           (mDescriptor->kind != loglib::SourceDescriptor::Kind::File || mDescriptor->follow);
}

SourceState SessionSource::IdleState() const noexcept
{
    if (mHasRead)
    {
        return SourceState::Finished;
    }
    return mDescriptor.has_value() ? SourceState::Named : SourceState::None;
}

void SessionSource::Describe(std::optional<loglib::SourceDescriptor> source)
{
    // Sources cannot be compared, so every new one counts as a change.
    const bool isSaved = mDescriptor.has_value() || source.has_value();
    mDescriptor = std::move(source);
    if (mState != SourceState::Loading && mState != SourceState::Live)
    {
        mState = IdleState();
    }
    if (isSaved)
    {
        emit changed(true);
    }
}

void SessionSource::StartOpening()
{
    if (mState == SourceState::Loading)
    {
        return;
    }
    mState = SourceState::Loading;
    emit changed(false);
}

void SessionSource::StartFile(loglib::SourceDescriptor source, QString name)
{
    mDescriptor = std::move(source);
    mState = SourceState::Loading;
    mName = std::move(name);
    mIsWaiting = false;
    emit changed(true);
}

void SessionSource::ContinueWithFile(const std::string &path, const std::string &key, QString name)
{
    const bool isNew = mDescriptor.has_value() && mDescriptor->kind == loglib::SourceDescriptor::Kind::File &&
                       !loglib::ContainsPathKey(*mDescriptor, key);
    if (isNew)
    {
        loglib::AppendLocator(*mDescriptor, path);
    }
    mState = SourceState::Loading;
    mName = std::move(name);
    emit changed(isNew);
}

void SessionSource::StartStream(QString name)
{
    mState = SourceState::Live;
    mName = std::move(name);
    mIsWaiting = false;
    mLiveTime.start();
    emit changed(false);
}

void SessionSource::Finish()
{
    mHasRead = true;
    mState = SourceState::Finished;
    mName.clear();
    mIsWaiting = false;
    emit changed(false);
}

void SessionSource::Abandon()
{
    const SourceState state = IdleState();
    if (mState == state)
    {
        return;
    }
    mState = state;
    mName.clear();
    emit changed(false);
}

void SessionSource::Unload()
{
    const bool wasLoaded = mHasRead || !mName.isEmpty() || mIsWaiting;
    const SourceState before = mState;
    mHasRead = false;
    mName.clear();
    mIsWaiting = false;
    mState = IdleState();
    if (wasLoaded || mState != before)
    {
        emit changed(false);
    }
}

void SessionSource::Forget()
{
    const bool hadSource = mDescriptor.has_value();
    const bool wasLoaded = mHasRead || !mName.isEmpty() || mIsWaiting;
    const SourceState before = mState;
    mDescriptor.reset();
    mHasRead = false;
    mName.clear();
    mIsWaiting = false;
    mState = SourceState::None;
    // The session that was saved under this source stays as it is.
    if (hadSource || wasLoaded || mState != before)
    {
        emit changed(false);
    }
}

void SessionSource::AddFile(const std::string &path, const std::string &key)
{
    if (!mDescriptor.has_value() || mDescriptor->kind != loglib::SourceDescriptor::Kind::File ||
        loglib::ContainsPathKey(*mDescriptor, key))
    {
        return;
    }
    loglib::AppendLocator(*mDescriptor, path);
    emit changed(true);
}

void SessionSource::EndFollowing()
{
    if (!IsFileTail() || !mDescriptor.has_value())
    {
        return;
    }
    mDescriptor->follow = false;
    emit changed(true);
}

void SessionSource::SetFormat(const loglib::FormatSpec &format)
{
    if (mDescriptor.has_value())
    {
        // The session is saved when the stream starts and again when it changes, so this needs no save of its own.
        mDescriptor->format = format;
    }
}

void SessionSource::SetFollowsRotatedFiles(bool follows)
{
    if (mDescriptor.has_value())
    {
        mDescriptor->followRotationSiblings = follows;
    }
    emit changed(mDescriptor.has_value());
}

void SessionSource::SetWaiting(bool waiting)
{
    if (mIsWaiting == waiting)
    {
        return;
    }
    mIsWaiting = waiting;
    emit changed(false);
}

} // namespace logapp
