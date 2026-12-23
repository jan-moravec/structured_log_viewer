#include <test_common/temp_dir.hpp>

#include <loglib/output/exports/export_sink.hpp>

#include <catch2/catch_all.hpp>

#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#else
#include <csignal>
#include <unistd.h>
#endif

using namespace loglib;

namespace
{

std::FILE *OpenBinaryWrite(const std::filesystem::path &path)
{
#ifdef _WIN32
    std::FILE *file = nullptr;
    const errno_t err = _wfopen_s(&file, path.wstring().c_str(), L"wb");
    if (err != 0 || file == nullptr)
    {
        throw std::runtime_error("failed to open temp file for writing");
    }
    return file;
#else
    const std::string native = path.string();
    std::FILE *file = std::fopen(native.c_str(), "wb");
    if (file == nullptr)
    {
        throw std::runtime_error("failed to open temp file for writing");
    }
    return file;
#endif
}

#ifndef _WIN32
class IgnoreSigpipe
{
public:
    IgnoreSigpipe()
    {
        struct sigaction action{};
        action.sa_handler = SIG_IGN;
        sigemptyset(&action.sa_mask);
        if (sigaction(SIGPIPE, &action, &mPrevious) != 0)
        {
            throw std::runtime_error("sigaction(SIGPIPE) failed");
        }
    }

    ~IgnoreSigpipe()
    {
        // NOLINTNEXTLINE(cert-err33-c)
        (void)sigaction(SIGPIPE, &mPrevious, nullptr);
    }

    IgnoreSigpipe(const IgnoreSigpipe &) = delete;
    IgnoreSigpipe &operator=(const IgnoreSigpipe &) = delete;

private:
    struct sigaction mPrevious{};
};

#endif

/** The write end of a pipe, as a FILE that the sink borrows. */
class WritePipe
{
public:
    WritePipe()
    {
#ifdef _WIN32
        SECURITY_ATTRIBUTES security{};
        security.nLength = sizeof(security);
        security.bInheritHandle = FALSE;
        HANDLE readEnd = nullptr;
        HANDLE writeEnd = nullptr;
        if (::CreatePipe(&readEnd, &writeEnd, &security, 0) == 0)
        {
            throw std::runtime_error("CreatePipe failed");
        }
        mRead = readEnd;
        // NOLINTNEXTLINE(performance-no-int-to-ptr) -- CRT idiom; _open_osfhandle takes intptr_t by design.
        const int fd = ::_open_osfhandle(reinterpret_cast<intptr_t>(writeEnd), _O_BINARY);
        if (fd < 0)
        {
            ::CloseHandle(writeEnd);
            ::CloseHandle(readEnd);
            mRead = nullptr;
            throw std::runtime_error("_open_osfhandle failed");
        }
        mFile = ::_fdopen(fd, "wb");
        if (mFile == nullptr)
        {
            ::_close(fd);
            ::CloseHandle(readEnd);
            mRead = nullptr;
            throw std::runtime_error("_fdopen failed");
        }
#else
        int fds[2] = {-1, -1};
        if (::pipe(fds) != 0)
        {
            throw std::runtime_error("pipe failed");
        }
        mRead = fds[0];
        mFile = ::fdopen(fds[1], "wb");
        if (mFile == nullptr)
        {
            ::close(fds[0]);
            ::close(fds[1]);
            mRead = -1;
            throw std::runtime_error("fdopen failed");
        }
#endif
    }

    ~WritePipe() noexcept
    {
        CloseRead();
        if (mFile != nullptr)
        {
            // NOLINTNEXTLINE(cert-err33-c)
            (void)std::fclose(mFile);
            mFile = nullptr;
        }
    }

    WritePipe(const WritePipe &) = delete;
    WritePipe &operator=(const WritePipe &) = delete;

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

    [[nodiscard]] std::FILE *File() const noexcept
    {
        return mFile;
    }

private:
#ifdef _WIN32
    HANDLE mRead = nullptr;
#else
    int mRead = -1;
#endif
    std::FILE *mFile = nullptr;
};

void RequireBrokenPipe(const auto &action)
{
    REQUIRE_THROWS_AS(action(), BrokenPipe);
}

} // namespace

TEST_CASE("StreamSink writes exact bytes and creates no temp file", "[stream_sink]")
{
    const test_common::TempDir dir("stream_sink");
    const auto path = dir.Path() / "out.bin";
    const std::string_view payload("a\0b\n", 4);

    {
        std::FILE *file = OpenBinaryWrite(path);
        {
            StreamSink sink(file);
            sink.Write(payload);
            sink.Finish();
            REQUIRE(sink.Finished());
            sink.Finish();
            REQUIRE(sink.Finished());
        }
        REQUIRE(std::fputc('!', file) != EOF);
        REQUIRE(std::fclose(file) == 0);
    }

    REQUIRE(test_common::ReadFile(path) == std::string(payload) + "!");
    REQUIRE_FALSE(test_common::HasTempSiblings(path));

    const auto abandoned = dir.Path() / "abandoned.bin";
    {
        std::FILE *file = OpenBinaryWrite(abandoned);
        {
            StreamSink sink(file);
            sink.Write(payload);
        }
        REQUIRE(std::fclose(file) == 0);
    }
    REQUIRE(std::filesystem::exists(abandoned));
    REQUIRE_FALSE(test_common::HasTempSiblings(abandoned));
}

TEST_CASE("StreamSink closed read end throws BrokenPipe", "[stream_sink]")
{
    STATIC_REQUIRE_FALSE(std::is_base_of_v<std::runtime_error, BrokenPipe>);

#ifndef _WIN32
    [[maybe_unused]] const IgnoreSigpipe ignoreSigpipe;
#endif

    SECTION("buffered write fails at Finish")
    {
        WritePipe pipe;
        pipe.CloseRead();
        StreamSink sink(pipe.File());
        sink.Write(std::string_view("hi"));
        REQUIRE_FALSE(sink.Finished());
        RequireBrokenPipe([&] { sink.Finish(); });
    }

    SECTION("unbuffered write fails in Write")
    {
        WritePipe pipe;
        REQUIRE(std::setvbuf(pipe.File(), nullptr, _IONBF, 0) == 0);
        pipe.CloseRead();
        StreamSink sink(pipe.File());
        RequireBrokenPipe([&] { sink.Write(std::string_view("hi")); });
    }
}

#ifdef __linux__
TEST_CASE("A full device is an IoError in Write and in Finish", "[stream_sink]")
{
    std::FILE *file = OpenBinaryWrite("/dev/full");
    SECTION("unbuffered write fails in Write")
    {
        REQUIRE(std::setvbuf(file, nullptr, _IONBF, 0) == 0);
        StreamSink sink(file);
        CHECK_THROWS_AS(sink.Write(std::string_view("hi")), IoError);
    }
    SECTION("buffered write fails at Finish")
    {
        StreamSink sink(file);
        sink.Write(std::string_view("hi"));
        CHECK_THROWS_AS(sink.Finish(), IoError);
    }
    (void)std::fclose(file);
}
#endif
