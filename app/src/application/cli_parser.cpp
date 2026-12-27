#include "application/cli_parser.hpp"

#include "support/log_warning.hpp"
#include "support/uuid_utils.hpp"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QProcessEnvironment>
#include <QString>
#include <Qt>
#include <QtGlobal>

namespace logapp
{

ParsedCli ParseCli(const QStringList &args, const QProcessEnvironment &env)
{
    ParsedCli result;

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Structured Log Viewer"));
    parser.setSingleDashWordOptionMode(QCommandLineParser::ParseAsLongOptions);
    const QCommandLineOption helpOption = parser.addHelpOption();
    const QCommandLineOption versionOption = parser.addVersionOption();

    const QCommandLineOption newInstanceOption(
        QStringLiteral("new-instance"),
        QStringLiteral(
            "Run a fresh process without coordinating with the canonical primary. "
            "Useful for side-by-side debugging or running an alternate session "
            "without disturbing the running primary."
        )
    );
    parser.addOption(newInstanceOption);
    const QCommandLineOption stdinOption(
        QStringLiteral("stdin"), QStringLiteral("Read log lines from standard input (equivalent to passing `-`).")
    );
    parser.addOption(stdinOption);
    const QCommandLineOption noRotationHistoryOption(
        QStringLiteral("no-rotation-history"),
        QStringLiteral(
            "Do not auto-detect and load rotated companion files (`app.log.1`, "
            "`app.log-2025-04-28.gz`, ...) alongside the opened primary. Overrides "
            "the global preference for this launch."
        )
    );
    parser.addOption(noRotationHistoryOption);
    parser.addPositionalArgument(
        QStringLiteral("files"),
        QStringLiteral("Optional list of log files (or session JSONs) to open on launch."),
        QStringLiteral("[files...]")
    );

    // The parser would refuse a single dash as an unknown option. The first argument is the name of the program.
    QStringList filteredArgs;
    filteredArgs.reserve(args.size());
    if (!args.isEmpty())
    {
        filteredArgs.append(args.first());
    }
    for (qsizetype i = 1; i < args.size(); ++i)
    {
        const QString &arg = args.at(i);
        if (arg == QStringLiteral("-"))
        {
            result.readStdin = true;
            continue;
        }
        filteredArgs.append(arg);
    }

    // This does not end the program, and what the parser understood is kept.
    if (!parser.parse(filteredArgs))
    {
        LogWarning() << "Unrecognised CLI argument:" << parser.errorText();
    }
    if (parser.isSet(helpOption))
    {
        parser.showHelp(0);
    }
    if (parser.isSet(versionOption))
    {
        parser.showVersion();
    }

    result.allowNewInstance = parser.isSet(newInstanceOption);
    if (parser.isSet(stdinOption))
    {
        result.readStdin = true;
    }
    if (parser.isSet(noRotationHistoryOption))
    {
        result.disableRotationHistory = true;
    }

    const QString envOverride = env.value(QStringLiteral("LOGAPP_NEW_INSTANCE"));
    if (envOverride == QStringLiteral("1") || envOverride.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0)
    {
        result.allowNewInstance = true;
    }

    for (const QString &positional : parser.positionalArguments())
    {
        if (positional.isEmpty())
        {
            continue;
        }
        result.files.append(CanonicalDisplayPath(positional));
    }
    return result;
}

} // namespace logapp
