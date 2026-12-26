#include "platform.hpp"

#include "diagnostics.hpp"
#include "text_util.hpp"

#include <loglib/core/error.hpp>
#include <loglib/support/user_paths.hpp>

#include <cstdint>
#include <cstdlib>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>

#include <csignal>
#endif

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace slp
{

namespace
{

#ifdef _WIN32
constexpr unsigned int WINDOWS_PATH_CHARS = 32768;
#endif

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): signal and console-control handlers can only
// reach this state through globals.
#ifdef _WIN32
UINT gPreviousOutputCp = 0;
bool gRestoreOutputCp = false;
#endif

std::atomic<int> *gSignalCount = nullptr;
loglib::StopSource *gStopSource = nullptr;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

void OnCancelSignal()
{
    if (gSignalCount == nullptr || gStopSource == nullptr)
    {
        RestoreConsoleOutput();
        std::_Exit(static_cast<int>(ExitCode::Cancelled));
    }
    if (AdvanceCancel(*gStopSource, *gSignalCount) == CancelStep::Terminate)
    {
        RestoreConsoleOutput();
        std::_Exit(static_cast<int>(ExitCode::Cancelled));
    }
}

#ifdef _WIN32
BOOL WINAPI ConsoleCtrlHandler(DWORD type)
{
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT)
    {
        OnCancelSignal();
        return TRUE;
    }
    return FALSE;
}
#else
void PosixCancelHandler(int /*signal*/)
{
    OnCancelSignal();
}
#endif

} // namespace

bool IsTerminal(std::FILE *stream) noexcept
{
    if (stream == nullptr)
    {
        return false;
    }
#ifdef _WIN32
    return _isatty(_fileno(stream)) != 0;
#else
    return ::isatty(fileno(stream)) != 0;
#endif
}

int TerminalWidth(std::FILE *stream, int fallback) noexcept
{
    if (!IsTerminal(stream))
    {
        return fallback;
    }
#ifdef _WIN32
    auto *const handle = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (handle != nullptr && handle != INVALID_HANDLE_VALUE && GetConsoleScreenBufferInfo(handle, &info) != 0)
    {
        const int width = info.srWindow.Right - info.srWindow.Left + 1;
        return width > 0 ? width : fallback;
    }
    return fallback;
#else
    if (const auto columnsPath = loglib::EnvironmentPath("COLUMNS"))
    {
        const std::string columnsText = columnsPath->string();
        const char *const columns = columnsText.c_str();
        char *end = nullptr;
        const long parsed = std::strtol(columns, &end, 10);
        if (end != columns && parsed > 0)
        {
            return static_cast<int>(parsed);
        }
    }
    struct winsize size{};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): `ioctl` is variadic by design.
    if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0)
    {
        return static_cast<int>(size.ws_col);
    }
    return fallback;
#endif
}

void FileCloser::operator()(std::FILE *file) const noexcept
{
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): closes the stream that OpenOutputFile returned.
    (void)std::fclose(file);
}

FileHandle OpenOutputFile(const std::filesystem::path &path, bool append)
{
#ifdef _WIN32
    std::FILE *file = nullptr;
    if (_wfopen_s(&file, path.c_str(), append ? L"ab" : L"wb") != 0)
    {
        return nullptr;
    }
    return FileHandle(file);
#else
    return FileHandle(std::fopen(path.c_str(), append ? "ab" : "wb"));
#endif
}

bool IsDeviceOrPipe(const std::filesystem::path &path)
{
#ifdef _WIN32
    return EqualsIgnoreCase(path.filename().string(), "NUL");
#else
    std::error_code ec;
    const std::filesystem::file_status status = std::filesystem::status(path, ec);
    return std::filesystem::exists(status) && !std::filesystem::is_regular_file(status) &&
           !std::filesystem::is_directory(status);
#endif
}

void PrepareStandardStreams()
{
#ifdef _WIN32
    (void)_setmode(_fileno(stdout), _O_BINARY);
    if (IsTerminal(stdout) || IsTerminal(stderr))
    {
        gPreviousOutputCp = GetConsoleOutputCP();
        if (SetConsoleOutputCP(CP_UTF8) != 0)
        {
            gRestoreOutputCp = true;
        }
    }
#else
    // POSIX stdout is already a byte stream.
#endif
}

void RestoreConsoleOutput() noexcept
{
#ifdef _WIN32
    if (gRestoreOutputCp)
    {
        SetConsoleOutputCP(gPreviousOutputCp);
        gRestoreOutputCp = false;
    }
#endif
}

CancelStep AdvanceCancel(loglib::StopSource &source, std::atomic<int> &signals) noexcept
{
    const int seen = signals.fetch_add(1, std::memory_order_acq_rel);
    source.RequestStop();
    return seen == 0 ? CancelStep::Stop : CancelStep::Terminate;
}

void InstallSignalHandlers(const loglib::StopSource &source)
{
    static std::atomic<int> signals{0};
    gSignalCount = &signals;
    // A signal can arrive until the process ends, so this copy, which shares the state of the source, is never freed.
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory)
    static auto *const SHARED = new loglib::StopSource(source);
    gStopSource = SHARED;

#ifdef _WIN32
    (void)SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
#else
    struct sigaction action{};
    action.sa_handler = PosixCancelHandler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    (void)sigaction(SIGINT, &action, nullptr);
    (void)sigaction(SIGTERM, &action, nullptr);

    struct sigaction ignorePipe{};
    ignorePipe.sa_handler = SIG_IGN;
    sigemptyset(&ignorePipe.sa_mask);
    ignorePipe.sa_flags = 0;
    (void)sigaction(SIGPIPE, &ignorePipe, nullptr);
#endif
}

std::filesystem::path CurrentExecutable()
{
#ifdef _WIN32
    std::wstring buffer(WINDOWS_PATH_CHARS, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    buffer.resize(length);
    return {buffer};
#elifdef __APPLE__
    constexpr std::uint32_t INITIAL_PATH_CHARS = 1024;
    std::string buffer(INITIAL_PATH_CHARS, '\0');
    std::uint32_t size = INITIAL_PATH_CHARS;
    if (_NSGetExecutablePath(buffer.data(), &size) != 0)
    {
        buffer.assign(size, '\0');
        if (_NSGetExecutablePath(buffer.data(), &size) != 0)
        {
            return {};
        }
    }
    return std::filesystem::weakly_canonical(buffer.c_str());
#else
    std::error_code error;
    auto path = std::filesystem::read_symlink("/proc/self/exe", error);
    if (error)
    {
        return {};
    }
    return path;
#endif
}

TimeZoneSetup ResolveTimeZone(std::string_view zoneName, const std::filesystem::path &tzdataDirectory)
{
    TimeZoneSetup setup;
    const bool local = EqualsIgnoreCase(zoneName, "local");
    if (EqualsIgnoreCase(zoneName, "UTC"))
    {
        return setup;
    }

    if (tzdataDirectory.empty())
    {
        setup.warning = "timezone data was not found; times use UTC.";
        return setup;
    }

    bool loaded = true;
    try
    {
        if (local)
        {
            setup.context = loglib::TimeZoneContext::Load(tzdataDirectory);
        }
        else
        {
            setup.context = loglib::TimeZoneContext::Load(tzdataDirectory, zoneName);
        }
    }
    catch (const loglib::FormatError &ex)
    {
        // A zone the user named that the data does not have is an error. The local zone falls back to UTC.
        if (!local)
        {
            setup.error = ex.what();
            return setup;
        }
        loaded = false;
    }
    catch (const std::exception &)
    {
        loaded = false;
    }
    if (!loaded)
    {
        setup.warning = "timezone data at '" + tzdataDirectory.string() + "' could not be loaded; times use UTC.";
        setup.context = loglib::TimeZoneContext{};
    }
    return setup;
}

} // namespace slp
