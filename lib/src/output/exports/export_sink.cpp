#include "loglib/output/exports/export_sink.hpp"
#include "loglib/core/error.hpp"
#include "loglib/core/internal/temp_file.hpp"

#include <cassert>
#include <cerrno>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace loglib
{

namespace
{

/** @brief The system error code for an errno value. A zero value gives an empty code. */
std::error_code ErrnoCode(int err) noexcept
{
    return {err, std::generic_category()};
}

struct StreamIoStatus
{
    int err = 0;
    bool streamError = false;
#ifdef _WIN32
    unsigned long winError = 0;
#endif
};

void PrepareStreamIo()
{
    errno = 0;
#ifdef _WIN32
    ::SetLastError(0);
#endif
}

StreamIoStatus CaptureStreamIoStatus(std::FILE *file)
{
    StreamIoStatus status;
    status.err = errno;
#ifdef _WIN32
    status.winError = ::GetLastError();
#endif
    status.streamError = std::ferror(file) != 0;
    return status;
}

/**
 * On POSIX, a failed fwrite or fflush sets the stream error indicator and errno to EPIPE. On Windows, WriteFile reports
 * ERROR_BROKEN_PIPE or ERROR_NO_DATA, and the CRT usually sets errno to EPIPE as well.
 */
bool IsBrokenPipe(const StreamIoStatus &status)
{
#ifdef _WIN32
    if (status.winError == ERROR_BROKEN_PIPE || status.winError == ERROR_NO_DATA)
    {
        return true;
    }
#endif
    return status.streamError && status.err == EPIPE;
}

} // namespace

FileSink::FileSink(std::filesystem::path destination)
    : mDestination(std::move(destination)), mFile(std::make_unique<internal::TempFile>(mDestination))
{
}

FileSink::~FileSink() = default;

void FileSink::Write(std::string_view bytes)
{
    mFile->Write(bytes);
}

void FileSink::Finish()
{
    if (mFinished)
    {
        return;
    }
    mFile->ReplaceDestination(mDestination);
    mFinished = true;
}

StreamSink::StreamSink(std::FILE *file)
    : mFile(file)
{
    assert(mFile != nullptr && "StreamSink needs an open FILE");
}

void StreamSink::Write(std::string_view bytes)
{
    assert(!mFinished && "StreamSink::Write needs a sink that has not finished");
    while (!bytes.empty())
    {
        PrepareStreamIo();
        const size_t written = std::fwrite(bytes.data(), 1, bytes.size(), mFile);
        if (written == bytes.size())
        {
            return;
        }
        const StreamIoStatus status = CaptureStreamIoStatus(mFile);
        if (IsBrokenPipe(status))
        {
            throw BrokenPipe();
        }
        if (status.err == EINTR)
        {
            bytes.remove_prefix(written);
            continue;
        }
        if (written > 0 && !status.streamError)
        {
            bytes.remove_prefix(written);
            continue;
        }
        throw IoError("Failed to write to stream", ErrnoCode(status.err));
    }
}

void StreamSink::Finish()
{
    if (mFinished)
    {
        return;
    }
    PrepareStreamIo();
    if (std::fflush(mFile) != 0)
    {
        const StreamIoStatus status = CaptureStreamIoStatus(mFile);
        if (IsBrokenPipe(status))
        {
            throw BrokenPipe();
        }
        throw IoError("Failed to flush stream", ErrnoCode(status.err));
    }
    mFinished = true;
}

} // namespace loglib
