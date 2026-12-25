/**
 * @brief A pipe that a test writes into and a producer reads from, on Windows and POSIX.
 *
 * The stdin producer tests need a real file descriptor or handle to read from. Pipe creates one, lets the test write
 * bytes into it and close the write end to signal end of input, and can hand the read end to another owner.
 * StdinRedirect makes the pipe the standard input of the test process, for code that opens standard input itself. Both
 * are header-only so that the tests share the platform-specific code without a library of their own.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <bit>
#include <stdexcept>
#include <string_view>
#include <utility>

#ifndef _WIN32
#include <cstdint>
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace test_common
{

/**
 * @brief An owning wrapper around a platform pipe.
 *
 * The read end can be borrowed with ReadEnd or handed over with TakeReadEndOpaque. After a hand-over CloseRead does
 * nothing. A failure to create the pipe or to write throws std::runtime_error, and Catch shows the message with the
 * failing assertion.
 */
class Pipe
{
public:
    Pipe()
    {
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = FALSE;
        HANDLE readEnd = nullptr;
        HANDLE writeEnd = nullptr;
        const BOOL ok = ::CreatePipe(&readEnd, &writeEnd, &sa, /*nSize=*/0);
        if (ok == 0)
        {
            throw std::runtime_error("test_common::Pipe: CreatePipe failed");
        }
        mRead = readEnd;
        mWrite = writeEnd;
#else
        int fds[2] = {-1, -1};
        const int rc = ::pipe(fds);
        if (rc != 0)
        {
            throw std::runtime_error("test_common::Pipe: pipe() failed");
        }
        mRead = fds[0];
        mWrite = fds[1];
#endif
    }

    // Teardown ignores errors, because the test may have closed both ends already.
    // NOLINTNEXTLINE(bugprone-exception-escape)
    ~Pipe() noexcept
    {
        CloseWrite();
        CloseRead();
    }

    Pipe(const Pipe &) = delete;
    Pipe &operator=(const Pipe &) = delete;

    /**
     * @brief The read end, without giving up ownership.
     *
     * StdinRedirect uses it to install the pipe as file descriptor 0 for the length of a test. The pipe still owns the
     * handle and closes it on teardown.
     */
#ifdef _WIN32
    [[nodiscard]] HANDLE ReadEnd() const noexcept
    {
        return mRead;
    }
#else
    [[nodiscard]] int ReadEnd() const noexcept
    {
        return mRead;
    }
#endif

    /**
     * @brief Hands the read end to another owner, usually StdinBytesProducerTestAccess::Create.
     *
     * The pipe then drops its own reference, so CloseRead does nothing. The result is an opaque pointer, which keeps
     * the interface the same for a Windows handle and a POSIX descriptor.
     */
    [[nodiscard]] void *TakeReadEndOpaque() noexcept
    {
#ifdef _WIN32
        HANDLE h = mRead;
        mRead = nullptr;
        return static_cast<void *>(h);
#else
        const int fd = mRead;
        mRead = -1;
        // A POSIX descriptor goes into the opaque pointer as StdinBytesProducerTestAccess::Create expects. bit_cast
        // makes the pointer value explicit and needs equal sizes, and intptr_t and void pointers are the same size on
        // every supported platform.
        static_assert(sizeof(std::intptr_t) == sizeof(void *));
        return std::bit_cast<void *>(static_cast<std::intptr_t>(fd));
#endif
    }

    /** @brief Writes the bytes to the write end. A short write counts as an error, which suits these small fixtures. */
    void Write(std::string_view bytes) const
    {
#ifdef _WIN32
        if (mWrite == nullptr)
        {
            throw std::runtime_error("test_common::Pipe: Write called after CloseWrite");
        }
        DWORD written = 0;
        const BOOL ok = ::WriteFile(mWrite, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
        if (ok == 0 || written != bytes.size())
        {
            throw std::runtime_error("test_common::Pipe: WriteFile failed or short-wrote");
        }
#else
        if (mWrite < 0)
        {
            throw std::runtime_error("test_common::Pipe: Write called after CloseWrite");
        }
        const ::ssize_t got = ::write(mWrite, bytes.data(), bytes.size());
        if (got < 0 || std::cmp_not_equal(got, bytes.size()))
        {
            throw std::runtime_error("test_common::Pipe: write() failed or short-wrote");
        }
#endif
    }

    /** @brief Closes the write end so the reader sees end of input. Safe to call twice, and the destructor calls it. */
    void CloseWrite() noexcept
    {
#ifdef _WIN32
        if (mWrite != nullptr)
        {
            ::CloseHandle(mWrite);
            mWrite = nullptr;
        }
#else
        if (mWrite >= 0)
        {
            ::close(mWrite);
            mWrite = -1;
        }
#endif
    }

    /** @brief Closes the read end if the pipe still owns it. It does nothing after TakeReadEndOpaque. */
    void CloseRead() noexcept
    {
#ifdef _WIN32
        if (mRead != nullptr)
        {
            ::CloseHandle(mRead);
            mRead = nullptr;
        }
#else
        if (mRead >= 0)
        {
            ::close(mRead);
            mRead = -1;
        }
#endif
    }

private:
#ifdef _WIN32
    HANDLE mRead = nullptr;
    HANDLE mWrite = nullptr;
#else
    int mRead = -1;
    int mWrite = -1;
#endif
};

/** @brief Makes the read end of a pipe the standard input of the process, and restores the old one on destruction. */
class StdinRedirect
{
public:
    explicit StdinRedirect(const Pipe &pipe)
#ifdef _WIN32
        : mPrevious(::GetStdHandle(STD_INPUT_HANDLE))
#else
        : mPrevious(::dup(STDIN_FILENO))
#endif
    {
#ifdef _WIN32
        const bool redirected = ::SetStdHandle(STD_INPUT_HANDLE, pipe.ReadEnd()) != 0;
#else
        const bool redirected = mPrevious >= 0 && ::dup2(pipe.ReadEnd(), STDIN_FILENO) >= 0;
#endif
        if (!redirected)
        {
            throw std::runtime_error("test_common::StdinRedirect: standard input could not be replaced");
        }
    }

    // NOLINTNEXTLINE(bugprone-exception-escape)
    ~StdinRedirect() noexcept
    {
#ifdef _WIN32
        ::SetStdHandle(STD_INPUT_HANDLE, mPrevious);
#else
        ::dup2(mPrevious, STDIN_FILENO);
        ::close(mPrevious);
#endif
    }

    StdinRedirect(const StdinRedirect &) = delete;
    StdinRedirect &operator=(const StdinRedirect &) = delete;

private:
#ifdef _WIN32
    HANDLE mPrevious = nullptr;
#else
    int mPrevious = -1;
#endif
};

} // namespace test_common
