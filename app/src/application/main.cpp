#include "application/application.hpp"
#include "application/cli_parser.hpp"
#include "application/data_folders.hpp"
#include "application/diagnostics_log.hpp"
#include "application/file_open_events.hpp"
#include "application/single_instance_guard.hpp"
#include "dialogs/dialog_prompts.hpp"
#include "support/diagnostics_loggers.hpp"
#include "support/time_zones.hpp"
#include "support/translations.hpp"

#include <loglib/core/diagnostic_fields.hpp>
#include <loglib/core/worker_threads.hpp>

#include <QApplication>
#include <QEventLoop>
#include <QObject>
#include <QProcessEnvironment>
#include <QSettings>
#include <QString>
#include <QStringList>

#include <memory>
#include <string_view>

namespace logapp
{

namespace
{

[[nodiscard]] int RunApplication(int argc, char *argv[])
{
    const QApplication qtApplication(argc, argv);
    QCoreApplication::setOrganizationName("jan-moravec");
    QCoreApplication::setApplicationName("StructuredLogViewer");
    QCoreApplication::setApplicationVersion(QStringLiteral(SLV_VERSION_STRING));

    InstallTranslations();

    // On macOS, the files that the program was started with arrive as events.
    FileOpenEvents fileOpenEvents;
    qApp->installEventFilter(&fileOpenEvents);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 0);

    ParsedCli commandLine = ParseCli(QCoreApplication::arguments(), QProcessEnvironment::systemEnvironment());
    commandLine.files.append(fileOpenEvents.Take());

    // Only this process can read its standard input, so it cannot leave that to the program that already runs.
    const bool isPrimary = !commandLine.allowNewInstance && !commandLine.readStdin;
    SingleInstanceGuard instanceGuard;
    if (!instanceGuard.TryAcquire(
            commandLine.files,
            /*allowNewInstance=*/!isPrimary,
            commandLine.disableRotationHistory ? SingleInstanceGuard::LaunchFlags::DisableRotationHistory
                                               : SingleInstanceGuard::LaunchFlags::None
        ))
    {
        return 0;
    }

    const DiagnosticsLoggers loggers = isPrimary ? OpenDiagnosticsLog() : DiagnosticsLoggers{};
    // The log goes on across runs, so each run is marked where it starts and ends.
    loggers.app.info({loglib::field::VERSION, std::string_view(SLV_VERSION_STRING)}, "program started");
    if (!InitializeTimeZones())
    {
        loggers.app.error("the time zone database could not be loaded");
        return 1;
    }

    Application application({
        .prompts = std::make_unique<DialogPrompts>(),
        .settings = std::make_unique<QSettings>(),
        .folders = DefaultDataFolders(),
        .timeZone = LoadSystemTimeZone(),
        .loggers = loggers,
        .isPrimary = isPrimary,
    });
    QObject::connect(
        &instanceGuard,
        &SingleInstanceGuard::openWindowRequested,
        &application,
        [&application](const QStringList &files, int droppedCount, SingleInstanceGuard::LaunchFlagsBitmask flags) {
            application.OpenFiles({
                .files = files,
                .droppedCount = droppedCount,
                .disableRotationHistory = flags.testFlag(SingleInstanceGuard::LaunchFlags::DisableRotationHistory),
            });
        }
    );
    commandLine.files.append(fileOpenEvents.Take());
    QObject::connect(&fileOpenEvents, &FileOpenEvents::arrived, &application, [&] {
        application.OpenFiles(
            {.files = fileOpenEvents.Take(), .disableRotationHistory = commandLine.disableRotationHistory}
        );
    });
    application.Start(commandLine);

    const int exitCode = QApplication::exec();
    loggers.app.info({loglib::field::EXIT_CODE, exitCode}, "program exited");
    return exitCode;
}

} // namespace

} // namespace logapp

int main(int argc, char *argv[])
{
    const int code = logapp::RunApplication(argc, argv);
    (void)loglib::ShutdownWorkerThreads();
    return code;
}
