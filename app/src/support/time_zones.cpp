#include "support/time_zones.hpp"

#include "support/qstring_path.hpp"

#include <loglib/support/tzdata_search.hpp>

#include <QCoreApplication>
#include <QDebug>
#include <QLatin1Char>
#include <QString>
#include <QStringList>

#include <exception>
#include <filesystem>
#include <stdexcept>
#include <vector>

namespace
{

/** Builds the message for a missing database. It lists every folder that was searched. */
QString NotFoundMessage(const std::vector<std::filesystem::path> &searched)
{
    QStringList lines;
    lines << QStringLiteral("Could not find the `tzdata/` directory required to initialize the timezone database.");
    lines << QStringLiteral("Searched the following candidate locations (in order):");
    for (const std::filesystem::path &path : searched)
    {
        lines << QStringLiteral("  - %1").arg(logapp::FsPathToQString(path));
    }
    lines << QString();
    lines << QStringLiteral(
        "Run the binary from a directory that has a sibling `tzdata/` "
        "(deployed installs ship one next to the executable; `cmake/FetchDependencies.cmake` "
        "stages it at `${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/tzdata` for local builds)."
    );
    return lines.join(QLatin1Char('\n'));
}

/** Loads the database, which also gives the zone of the system. Throws an exception with a message for the log. */
loglib::TimeZoneContext LoadDatabase()
{
    std::vector<std::filesystem::path> searched;
    const std::filesystem::path folder = loglib::FindTzdataDirectory(
        loglib::DefaultTzdataSearchRoots(logapp::QStringToFsPath(QCoreApplication::applicationDirPath())), searched
    );
    if (folder.empty())
    {
        throw std::runtime_error(NotFoundMessage(searched).toStdString());
    }
    try
    {
        return loglib::TimeZoneContext::Load(folder);
    }
    catch (const std::exception &error)
    {
        const QString text = QStringLiteral("Failed to load the timezone database at %1: %2");
        throw std::runtime_error(text.arg(logapp::FsPathToQString(folder), error.what()).toStdString());
    }
}

} // namespace

namespace logapp
{

bool InitializeTimeZones()
{
    static bool initialized = false;
    if (!initialized)
    {
        try
        {
            static_cast<void>(LoadDatabase());
            initialized = true;
        }
        catch (const std::exception &error)
        {
            // A dialog here would block the tests, which run without a display.
            qCritical().noquote() << "Fatal:" << QString::fromStdString(error.what());
        }
    }
    return initialized;
}

loglib::TimeZoneContext LoadSystemTimeZone()
{
    try
    {
        return LoadDatabase();
    }
    catch (const std::exception &error)
    {
        qWarning().noquote() << QString::fromStdString(error.what());
        return loglib::TimeZoneContext{};
    }
}

} // namespace logapp
