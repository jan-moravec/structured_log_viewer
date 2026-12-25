/**
 * @brief Converts paths between Qt and the standard library.
 *
 * Loglib takes std::filesystem::path and Qt gives QString. On Windows, going through a narrow string would lose
 * characters that the active code page does not have, so use these two functions for every path.
 */
#pragma once

#include <QString>

#include <filesystem>

namespace logapp
{

/** @brief Returns the path that the text names. */
[[nodiscard]] inline std::filesystem::path QStringToFsPath(const QString &path)
{
#ifdef Q_OS_WIN
    return {path.toStdWString()};
#else
    return {path.toStdString()};
#endif
}

/** @brief Returns the path as text. */
[[nodiscard]] inline QString FsPathToQString(const std::filesystem::path &path)
{
#ifdef Q_OS_WIN
    return QString::fromStdWString(path.wstring());
#else
    return QString::fromStdString(path.string());
#endif
}

} // namespace logapp
