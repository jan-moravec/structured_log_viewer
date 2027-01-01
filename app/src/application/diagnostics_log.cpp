#include "application/diagnostics_log.hpp"

#include "support/log_warning.hpp"

#include <loglib/support/user_paths.hpp>

#include <jspdlog/factories.h>
#include <jspdlog/jspdlog.h>

#include <cstddef>
#include <exception>
#include <filesystem>

namespace logapp
{

DiagnosticsLoggers OpenDiagnosticsLog()
{
    constexpr std::size_t MAX_FILE_BYTES = std::size_t{5} * 1024 * 1024;
    constexpr std::size_t MAX_FILES = 3;
    try
    {
        const std::filesystem::path directory = loglib::UserDataDirectory();
        if (directory.empty())
        {
            return {};
        }
        jspdlog::rotating_options rotation;
        rotation.max_size = MAX_FILE_BYTES;
        rotation.max_files = MAX_FILES;
        jspdlog::json_options format;
        format.source.enabled = true;
        const std::filesystem::path file = directory / "logs" / "structured-log-viewer.log";
        jspdlog::json_logger log = jspdlog::make_rotating_file_logger("app", file, rotation, format);
        log.set_level(jspdlog::level_from_env("SLV_LOG_LEVEL").value_or(jspdlog::level::info));
        // The log is read while the program runs, and the last lines before a crash matter.
        log.flush_on(jspdlog::level::info);
        // The clone copies the level and when to flush, so it has to come last.
        return {.app = log, .loglib = log.clone("loglib")};
    }
    catch (const std::exception &e)
    {
        LogWarning() << "diagnostics log disabled:" << e.what();
        return {};
    }
}

} // namespace logapp
