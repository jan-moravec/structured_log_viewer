#include "commands.hpp"
#include "console.hpp"
#include "diagnostics.hpp"
#include "options.hpp"
#include "platform.hpp"

#include <loglib/core/diagnostic_fields.hpp>
#include <loglib/core/version.hpp>
#include <loglib/core/worker_threads.hpp>
#include <loglib/input/decompressed_file.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/support/tzdata_search.hpp>

#include <jspdlog/factories.h>
#include <jspdlog/jspdlog.h>

#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <iostream>
#include <vector>

namespace
{

class ConsoleRestore
{
public:
    ConsoleRestore() = default;
    ~ConsoleRestore()
    {
        slp::RestoreConsoleOutput();
    }
    ConsoleRestore(const ConsoleRestore &) = delete;
    ConsoleRestore &operator=(const ConsoleRestore &) = delete;
};

[[nodiscard]] int Exit(slp::ExitCode code) noexcept
{
    return static_cast<int>(code);
}

/**
 * The logger of slp itself, with the command bound. The commands pass a clone named loglib to loglib. It writes nothing
 * without --log-file. Throws if the file cannot be opened.
 */
[[nodiscard]] jspdlog::json_logger MakeLogger(const slp::Options &options)
{
    if (!options.global.logFile)
    {
        return {};
    }
    jspdlog::json_options format;
    format.source.enabled = true;
    // The native string is what spdlog takes on every platform.
    jspdlog::json_logger log = jspdlog::make_file_logger("slp", options.global.logFile->native(), {}, format);
    log.set_level(jspdlog::level_from_name(options.global.logLevel.value_or("info")).value_or(jspdlog::level::info));
    return log.with({loglib::field::COMMAND, slp::CommandName(options.command)});
}

/**
 * Runs the command and maps every failure to an exit code. The logger is set once the log file is open, so the caller
 * can log how the command ended.
 */
[[nodiscard]] int RunCommand(int argc, char **argv, jspdlog::json_logger &logger)
{
    slp::PrepareStandardStreams();
    const ConsoleRestore restoreConsole;
    loglib::StopSource stop;
    slp::InstallSignalHandlers(stop);

    try
    {
        const auto parsed = slp::ParseArguments(argc, argv);
        if (!parsed)
        {
            slp::WriteUsage(parsed.error());
            return Exit(slp::ExitCode::Usage);
        }
        switch (parsed->kind)
        {
        case slp::ParseKind::Help:
            std::cout << parsed->helpText;
            return Exit(slp::ExitCode::Success);
        case slp::ParseKind::Version:
            std::cout << slp::VersionLine() << '\n';
            return Exit(slp::ExitCode::Success);
        case slp::ParseKind::MissingCommand:
            std::cout << parsed->helpText;
            return Exit(slp::ExitCode::Usage);
        case slp::ParseKind::Run:
            break;
        }

        std::vector<std::filesystem::path> searched;
        const std::filesystem::path tzdata = loglib::FindTzdataDirectory(
            loglib::DefaultTzdataSearchRoots(slp::CurrentExecutable().parent_path()), searched
        );
        const slp::TimeZoneSetup zone = slp::ResolveTimeZone(parsed->global.timeZone, tzdata);
        if (!zone.error.empty())
        {
            slp::WriteError({}, zone.error);
            return Exit(slp::ExitCode::Usage);
        }
        if (!zone.warning.empty())
        {
            slp::Console(stdout, stderr, {}, parsed->global).Warn(zone.warning);
        }
        try
        {
            logger = MakeLogger(*parsed);
        }
        catch (const std::exception &ex)
        {
            slp::WriteError(
                {}, std::format("could not open log file '{}': {}", parsed->global.logFile->string(), ex.what())
            );
            return Exit(slp::ExitCode::Output);
        }
        // A log file is appended to across runs, so each run is marked where it starts and ends.
        logger.info({loglib::field::VERSION, loglib::Version()}, "command started");
        const slp::RuntimeContext runtime{
            .stop = stop.GetToken(),
            .timeZone = zone.context,
            .logger = logger.clone("loglib"),
        };
        return slp::Execute(*parsed, runtime);
    }
    catch (const loglib::BrokenPipe &)
    {
        return Exit(slp::ExitCode::Success);
    }
    catch (const loglib::OperationCancelled &)
    {
        return Exit(slp::ExitCode::Cancelled);
    }
    catch (const std::exception &ex)
    {
        // Commands map expected input and output failures to their own
        // exit codes; anything that reaches here is a defect in slp.
        logger.error(ex, "command failed on an internal error");
        slp::WriteError({}, std::format("internal error: {}", ex.what()));
        return Exit(slp::ExitCode::Internal);
    }
    catch (...)
    {
        logger.error(std::current_exception(), "command failed on an internal error");
        slp::WriteError({}, "internal error: an unexpected exception was thrown");
        return Exit(slp::ExitCode::Internal);
    }
}

/** Runs slp and logs how the command ended, also when it was cancelled or failed. */
[[nodiscard]] int RunSlp(int argc, char **argv)
{
    jspdlog::json_logger logger;
    const int exitCode = RunCommand(argc, argv, logger);
    logger.info({loglib::field::EXIT_CODE, exitCode}, "command finished");
    return exitCode;
}

/** @brief Runs `slp` and reports a failure of the error reporting itself. */
[[nodiscard]] int RunSlpGuarded(int argc, char **argv) noexcept
{
    try
    {
        return RunSlp(argc, argv);
    }
    catch (...)
    {
        // Last resort when even reporting the error threw; nothing here may allocate.
        (void)std::fputs("slp: internal error: an unexpected exception was thrown.\n", stderr);
        return Exit(slp::ExitCode::Internal);
    }
}

} // namespace

int main(int argc, char **argv)
{
    const int code = RunSlpGuarded(argc, argv);
    (void)loglib::ShutdownWorkerThreads();
    return code;
}
