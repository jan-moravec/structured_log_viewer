#include "application/data_folders.hpp"

#include "support/qstring_path.hpp"

#include <loglib/support/user_paths.hpp>

#include <QStandardPaths>
#include <QString>

namespace logapp
{

namespace
{

/** Some systems have no folder for data, and then the temporary folder has to do. */
[[nodiscard]] QDir FolderIn(const QString &base, const QString &name)
{
    const QString parent = base.isEmpty() ? QDir::tempPath() + QStringLiteral("/StructuredLogViewer") : base;
    return {QDir(parent).filePath(name)};
}

} // namespace

DataFolders DefaultDataFolders()
{
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    // Not the folder that follows the user to other computers, because the database names local files.
    const QString localData = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return {
        .sessionDatabase = FolderIn(localData, QStringLiteral("sessions-v1.sqlite")).path(),
        .themes = FolderIn(appData, QStringLiteral("themes")),
        // loglib gives the folder that slp reads.
        .regexTemplates = FolderIn(FsPathToQString(loglib::UserDataDirectory()), QStringLiteral("regex_templates")),
    };
}

} // namespace logapp
