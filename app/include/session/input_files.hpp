/**
 * @brief Tells what the files are that a user opens or drops, and how to open them.
 *
 * A user can open logs, session bundles and configurations together, and a log can have rotated files next to it.
 * These functions look at the files and answer such questions. They keep no state and show nothing, so the window asks
 * the user what to do and SessionLoader opens the result.
 */
#pragma once

#include <loglib/config/source_descriptor.hpp>

#include <QString>
#include <QStringList>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace loglib
{
class RegexTemplateCatalog;
}

namespace logapp
{

/** @brief The files of one open, separated by kind. */
struct SortedInputFiles
{
    QStringList configurations;
    /** @brief The logs and the session bundles, in the order in which the user gave them. */
    QStringList logs;
};

/** @brief Separates configurations from logs. It reads the start of every file, and skips empty names. */
[[nodiscard]] SortedInputFiles SortInputFiles(const QStringList &files);

/** @brief Whether the name of the file says that it is a session bundle. The file need not exist. */
[[nodiscard]] bool IsSessionBundlePath(const QString &path);

/**
 * @brief Whether the file is a saved configuration or session.
 *
 * It has to name at least one column. A large file never counts, so that a long log cannot block the program here.
 */
[[nodiscard]] bool LooksLikeConfiguration(const QString &path);

/**
 * @brief Groups the logs that are rotated parts of one another. The groups and the files in them keep their order.
 *
 * A session bundle is a log of its own.
 */
[[nodiscard]] std::vector<QStringList> GroupByLog(const QStringList &logs);

/** @brief The files that belong to one another because logs were rotated. */
struct RotatedFiles
{
    /** @brief All files to open, the oldest ones first within each log. */
    QStringList files;
    /** @brief How many of them the user did not ask for. */
    int addedCount = 0;
    /** @brief The log to which the first added file belongs. Empty if none was added. */
    QString primary;
};

/**
 * @brief Adds the rotated files next to each log. Session bundles have none and stay as they are.
 *
 * @param skipKeys Path keys of files that are open already and must not be added again.
 */
[[nodiscard]] RotatedFiles AddRotatedFiles(const QStringList &logs, const std::vector<std::string> &skipKeys);

/** @brief Returns the source if it names files that can be opened, and null otherwise. */
[[nodiscard]] const loglib::SourceDescriptor *FileSourceOf(const std::optional<loglib::SourceDescriptor> &source);

/**
 * @brief The locator that names a source for the user. The source needs at least one.
 *
 * It is the first one, except that a followed file comes after its rotated files.
 */
[[nodiscard]] const loglib::SourceLocator &MainLocatorOf(const loglib::SourceDescriptor &source);

/** @brief The paths of all files of the source. */
[[nodiscard]] QStringList FilesOf(const loglib::SourceDescriptor &source);

/** @brief The files of the source that are on another computer, given by a path that starts with two slashes. */
[[nodiscard]] QStringList NetworkFilesOf(const loglib::SourceDescriptor &source);

/** @brief Whether both sources name the same files in the same order. */
[[nodiscard]] bool NamesSameFiles(
    const std::optional<loglib::SourceDescriptor> &left, const std::optional<loglib::SourceDescriptor> &right
);

/** @brief Detects the format from the start of the file. JSON if nothing matches, so that a parser can be made. */
[[nodiscard]] loglib::FormatSpec DetectFileFormat(
    const std::filesystem::path &file, const loglib::RegexTemplateCatalog &catalog
);

/**
 * @brief Whether a parser fits the content of the file.
 *
 * Content that no format matches still counts when it is blank, or when a line starts with a brace. That covers a
 * banner above the records and a first record that is longer than the part that detection reads.
 */
[[nodiscard]] bool CanOpenFileFormat(const std::filesystem::path &file, const loglib::RegexTemplateCatalog &catalog);

} // namespace logapp
