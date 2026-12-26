/**
 * @brief Checks and keys for session ids and file paths.
 *
 * Sessions are saved in files named after their id, and files are compared by the path key of loglib. Use these
 * functions for ids and paths that come from outside, so that they are treated the same way everywhere.
 */
#pragma once

#include "support/qstring_path.hpp"

#include <loglib/core/path_key.hpp>

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QUuid>

#include <string>

#ifdef Q_OS_WIN
#include <Qt>
#endif

namespace logapp
{

/**
 * @brief Whether the text is a UUID.
 *
 * Check this before an id becomes part of a file name. An id from a damaged profile could otherwise point outside the
 * sessions folder.
 */
[[nodiscard]] inline bool LooksLikeUuid(const QString &candidate) noexcept
{
    return !QUuid::fromString(candidate).isNull();
}

/**
 * @brief Returns the absolute path of a file as the user sees it.
 *
 * The case stays as the user wrote it, and Windows paths get forward slashes. This form is saved in a source, shown in
 * tooltips and used to open the file. To compare files, use PathKeyOf.
 */
[[nodiscard]] inline QString CanonicalDisplayPath(const QString &locator)
{
    if (locator.isEmpty())
    {
        return locator;
    }
    QString absolute = QFileInfo(locator).absoluteFilePath();
#ifdef Q_OS_WIN
    absolute.replace(QLatin1Char('\\'), QLatin1Char('/'));
#endif
    return absolute;
}

/**
 * @brief Returns the loglib path key of a path that came from the user interface.
 *
 * Anchors and source locators refer to a file by this key, so use it, and not a form of your own, to compare files.
 */
[[nodiscard]] inline std::string PathKeyOf(const QString &path)
{
    return loglib::MakePathKey(QStringToFsPath(path));
}

} // namespace logapp
