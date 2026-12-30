#include "support/user_file_library.hpp"

#include <QByteArray>
#include <QChar>
#include <QDesktopServices>
#include <QIODevice>
#include <QLatin1Char>
#include <QSaveFile>
#include <QUrl>

#include <algorithm>
#include <array>

namespace
{

/** Windows reserves these names, with or without an extension. Opening one gives a device instead of a file. */
bool IsReservedWindowsName(const QString &name)
{
    static constexpr std::array<const char *, 22> RESERVED = {"CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2",
                                                              "COM3", "COM4", "COM5", "COM6", "COM7", "COM8",
                                                              "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5",
                                                              "LPT6", "LPT7", "LPT8", "LPT9"};
    const QString upper = name.toUpper();
    return std::ranges::any_of(RESERVED, [&upper](const char *reserved) {
        return upper == QString::fromLatin1(reserved);
    });
}

} // namespace

QString logapp::Capitalized(const QString &text)
{
    return text.left(1).toUpper() + text.mid(1);
}

QString logapp::SanitiseFileName(const QString &name, const QString &kind)
{
    const auto refuse = [&kind](const std::string &reason) {
        throw std::runtime_error(Capitalized(kind).toStdString() + " name " + reason);
    };
    if (name.isEmpty())
    {
        refuse("must not be empty");
    }
    if (name != name.trimmed())
    {
        refuse("must not have leading or trailing whitespace");
    }
    if (name == QStringLiteral(".") || name == QStringLiteral(".."))
    {
        refuse(R"(must not be "." or "..")");
    }
    if (name.contains(QStringLiteral("..")))
    {
        refuse("must not contain \"..\"");
    }
    // Path separators, characters that some systems refuse in file names, and ASCII control characters.
    constexpr char16_t FIRST_PRINTABLE_ASCII = 0x20U;
    const QString refused = QStringLiteral(R"(/\:<>"|?*)");
    for (const QChar character : name)
    {
        if (refused.contains(character) || character.unicode() < FIRST_PRINTABLE_ASCII)
        {
            refuse("contains invalid character");
        }
    }
    if (IsReservedWindowsName(name))
    {
        refuse("matches a reserved Win32 device name");
    }
    // Windows drops a trailing dot or space, so that "Dark." would replace "Dark" without saying so.
    if (name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' ')))
    {
        refuse("must not end with a dot or space");
    }
    return name;
}

std::optional<std::string> logapp::ReadWholeFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        return std::nullopt;
    }
    const QByteArray bytes = file.readAll();
    return std::string(bytes.constData(), static_cast<std::size_t>(bytes.size()));
}

void logapp::ReplaceFile(const QString &path, std::string_view content, const QString &kind)
{
    const auto fail = [&](const char *step, const QString &reason) {
        throw std::runtime_error(
            std::string("Failed to ") + step + " user " + kind.toStdString() + " file: " + path.toStdString() + " (" +
            reason.toStdString() + ")"
        );
    };
    // QSaveFile keeps the old file until the new one is complete, and handles UTF-8 paths on Windows.
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        fail("open", file.errorString());
    }
    const auto size = static_cast<qint64>(content.size());
    if (file.write(content.data(), size) != size)
    {
        fail("write", file.errorString());
    }
    if (!file.commit())
    {
        fail("commit", file.errorString());
    }
}

bool logapp::RevealFolder(const QDir &folder)
{
    if (!folder.exists() && !folder.mkpath(QStringLiteral(".")))
    {
        return false;
    }
    return QDesktopServices::openUrl(QUrl::fromLocalFile(folder.absolutePath()));
}
