#pragma once

#include <loglib/core/stop_token.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace slp
{

/** @brief True when @p stream is a terminal (a console on Windows). */
[[nodiscard]] bool IsTerminal(std::FILE *stream) noexcept;

/**
 * @brief Best-effort width of @p stream in character columns.
 *
 * Returns @p fallback when @p stream is not a terminal or the width
 * cannot be determined.
 */
[[nodiscard]] int TerminalWidth(std::FILE *stream, int fallback) noexcept;

/** @brief Closes a stream that OpenOutputFile opened. */
struct FileCloser
{
    void operator()(std::FILE *file) const noexcept;
};

/** @brief Owns a stream that OpenOutputFile opened. */
using FileHandle = std::unique_ptr<std::FILE, FileCloser>;

/** @brief Opens a file for writing in binary mode, at its end when append is true. Returns null if it cannot. */
[[nodiscard]] FileHandle OpenOutputFile(const std::filesystem::path &path, bool append);

/**
 * @brief Whether the path names a device or a pipe, such as /dev/null or NUL, and not a file.
 *
 * Output to one is written directly. Writing a new file and renaming it, as for a normal destination, would replace the
 * device. As a source it is refused, because a source is mapped into memory or read more than once.
 */
[[nodiscard]] bool IsDeviceOrPipe(const std::filesystem::path &path);

/**
 * @brief Puts stdout in binary mode and, when stdout or stderr is a console, switches that console to UTF-8.
 *
 * RestoreConsoleOutput restores the previous code page.
 */
void PrepareStandardStreams();

/** @brief Restores the console output code page saved by `PrepareStandardStreams()`. */
void RestoreConsoleOutput() noexcept;

/**
 * @brief Result of one cancel signal.
 *
 * The first signal requests stop. The next one terminates the process.
 */
enum class CancelStep
{
    Stop,
    Terminate,
};

/**
 * @brief Records one cancel signal on @p source.
 *
 * The first call requests stop and returns `Stop`. A later call
 * returns `Terminate`; the caller must exit immediately.
 */
[[nodiscard]] CancelStep AdvanceCancel(loglib::StopSource &source, std::atomic<int> &signals) noexcept;

/**
 * @brief Installs SIGINT, SIGTERM, and Windows CTRL_C_EVENT handlers.
 *
 * The handlers request the stop on a copy that shares the state of the source, so the source may be destroyed while
 * they stay installed. Call it once. A second signal restores the console code page and terminates with exit code 130.
 * On POSIX, SIGPIPE is ignored so a closed pipe surfaces as `BrokenPipe` instead of killing the process.
 */
void InstallSignalHandlers(const loglib::StopSource &source);

/** @brief Absolute path of the running executable. */
[[nodiscard]] std::filesystem::path CurrentExecutable();

/**
 * @brief Time zone selected for one invocation.
 *
 * `error` set means exit 2. `warning` is printed once unless the
 * user asked for `--quiet`. An empty tzdata path falls back to UTC.
 */
struct TimeZoneSetup
{
    loglib::TimeZoneContext context;
    std::string warning;
    std::string error;
};

/**
 * @brief Finds the time zone for the --tz option: local, UTC, or an IANA name. The words local and UTC match in any
 * letter case.
 *
 * UTC never warns. A missing tzdata directory warns and falls back to UTC. An unknown name, when tzdata did load, is
 * reported in the error with the library's reason.
 */
[[nodiscard]] TimeZoneSetup ResolveTimeZone(std::string_view zoneName, const std::filesystem::path &tzdataDirectory);

} // namespace slp
