#include "session/input_files.hpp"

#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_bundle_format.hpp>
#include <loglib/input/source_plan.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/regex_template_catalog.hpp>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QHash>

#include <algorithm>
#include <cstddef>
#include <string_view>

SortedInputFiles SortInputFiles(const QStringList &files)
{
    SortedInputFiles sorted;
    for (const QString &file : files)
    {
        // A command line or a drop can contain an empty name.
        if (file.isEmpty())
        {
            continue;
        }
        const bool isConfiguration = !IsSessionBundlePath(file) && LooksLikeConfiguration(file);
        (isConfiguration ? sorted.configurations : sorted.logs).append(file);
    }
    return sorted;
}

bool IsSessionBundlePath(const QString &path)
{
    // The library decides what a bundle is, by the extension alone.
    return loglib::HasSessionBundleExtension(logapp::QStringToFsPath(path));
}

bool LooksLikeConfiguration(const QString &path)
{
    constexpr qint64 MAX_SIZE = 1024 * 1024;
    constexpr qint64 HEAD_SIZE = 4096;

    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly) || file.size() > MAX_SIZE)
    {
        return false;
    }

    // Parsing is slow, so first check for things that every configuration has near its start.
    const QByteArray head = file.peek(HEAD_SIZE);
    constexpr std::string_view UTF8_BOM = "\xEF\xBB\xBF";
    std::string_view start(head.constData(), static_cast<std::size_t>(head.size()));
    if (start.starts_with(UTF8_BOM))
    {
        start.remove_prefix(UTF8_BOM.size());
    }
    const std::size_t first = start.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos || start[first] != '{' || !start.contains("\"columns\""))
    {
        return false;
    }

    const QByteArray content = file.readAll();
    try
    {
        return !loglib::ParseConfiguration(
                    std::string_view(content.constData(), static_cast<std::size_t>(content.size()))
        )
                    .columns.empty();
    }
    catch (...)
    {
        return false;
    }
}

std::vector<QStringList> GroupByLog(const QStringList &logs)
{
    std::vector<std::filesystem::path> paths;
    for (const QString &log : logs)
    {
        if (!IsSessionBundlePath(log))
        {
            paths.push_back(logapp::QStringToFsPath(log));
        }
    }

    // The log that each file belongs to, by the name of its newest part.
    QHash<QString, QString> families;
    if (!paths.empty())
    {
        for (const loglib::PlannedFile &entry : loglib::PlanFiles(paths, {.rotationHistory = true, .skipPathKeys = {}}))
        {
            if (!entry.familyPrimary.empty())
            {
                families.insert(
                    logapp::CanonicalDisplayPath(logapp::FsPathToQString(entry.path)),
                    logapp::CanonicalDisplayPath(logapp::FsPathToQString(entry.familyPrimary))
                );
            }
        }
    }

    std::vector<QStringList> groups;
    QHash<QString, std::size_t> positions;
    for (const QString &log : logs)
    {
        const QString file = logapp::CanonicalDisplayPath(log);
        const QString family = families.value(file, file);
        if (const auto position = positions.constFind(family); position != positions.cend())
        {
            groups[*position].append(log);
        }
        else
        {
            positions.insert(family, groups.size());
            groups.push_back({log});
        }
    }
    return groups;
}

RotatedFiles AddRotatedFiles(const QStringList &logs, const std::vector<std::string> &skipKeys)
{
    std::vector<std::filesystem::path> paths;
    QStringList bundles;
    for (const QString &log : logs)
    {
        if (IsSessionBundlePath(log))
        {
            bundles.append(log);
        }
        else
        {
            paths.push_back(logapp::QStringToFsPath(log));
        }
    }
    if (paths.empty())
    {
        return {.files = logs, .addedCount = 0, .primary = {}};
    }

    RotatedFiles result;
    for (const loglib::PlannedFile &entry :
         loglib::PlanFiles(paths, {.rotationHistory = true, .skipPathKeys = skipKeys}))
    {
        result.files.append(logapp::CanonicalDisplayPath(logapp::FsPathToQString(entry.path)));
        if (entry.autoAdded)
        {
            ++result.addedCount;
            if (result.primary.isEmpty())
            {
                result.primary = logapp::CanonicalDisplayPath(logapp::FsPathToQString(entry.familyPrimary));
            }
        }
    }
    result.files.append(bundles);
    return result;
}

const loglib::SourceDescriptor *FileSourceOf(const std::optional<loglib::SourceDescriptor> &source)
{
    if (!source.has_value() || source->locators.empty() || source->kind != loglib::SourceDescriptor::Kind::File)
    {
        return nullptr;
    }
    return &*source;
}

const loglib::SourceLocator &MainLocatorOf(const loglib::SourceDescriptor &source)
{
    return source.follow ? source.locators.back() : source.locators.front();
}

QStringList FilesOf(const loglib::SourceDescriptor &source)
{
    QStringList files;
    files.reserve(static_cast<qsizetype>(source.locators.size()));
    for (const loglib::SourceLocator &locator : source.locators)
    {
        files.append(QString::fromStdString(locator.path));
    }
    return files;
}

QStringList NetworkFilesOf(const loglib::SourceDescriptor &source)
{
    QStringList files;
    for (const loglib::SourceLocator &locator : source.locators)
    {
        const QString path = QDir::fromNativeSeparators(QString::fromStdString(locator.path));
        if (path.startsWith(QStringLiteral("//")))
        {
            files.append(path);
        }
    }
    return files;
}

bool NamesSameFiles(
    const std::optional<loglib::SourceDescriptor> &left, const std::optional<loglib::SourceDescriptor> &right
)
{
    const loglib::SourceDescriptor *leftFiles = FileSourceOf(left);
    const loglib::SourceDescriptor *rightFiles = FileSourceOf(right);
    return leftFiles != nullptr && rightFiles != nullptr &&
           std::ranges::equal(
               leftFiles->locators, rightFiles->locators, {}, &loglib::SourceLocator::key, &loglib::SourceLocator::key
           );
}

loglib::FormatSpec DetectFileFormat(const std::filesystem::path &file, const loglib::RegexTemplateCatalog &catalog)
{
    return loglib::DetectFormat(loglib::ReadProbeHead(file), catalog).value_or(loglib::FormatSpec{});
}

bool CanOpenFileFormat(const std::filesystem::path &file, const loglib::RegexTemplateCatalog &catalog)
{
    const std::string head = loglib::ReadProbeHead(file);
    if (loglib::DetectFormat(head, catalog).has_value())
    {
        return true;
    }

    constexpr std::string_view UTF8_BOM = "\xEF\xBB\xBF";
    constexpr std::string_view BLANKS = " \t\r";
    std::string_view rest = head;
    if (rest.starts_with(UTF8_BOM))
    {
        rest.remove_prefix(UTF8_BOM.size());
    }
    bool isBlank = true;
    while (!rest.empty())
    {
        const std::size_t lineEnd = rest.find('\n');
        const std::string_view line = rest.substr(0, lineEnd);
        const std::size_t first = line.find_first_not_of(BLANKS);
        if (first != std::string_view::npos)
        {
            if (line[first] == '{')
            {
                return true;
            }
            isBlank = false;
        }
        rest = lineEnd == std::string_view::npos ? std::string_view{} : rest.substr(lineEnd + 1);
    }
    return isBlank;
}
