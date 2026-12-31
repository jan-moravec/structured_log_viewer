/**
 * @brief The entries that the program brings together with those that the user saved as files.
 *
 * Themes and regular expression templates follow the same rules. A file of the user replaces a built-in entry with the
 * same name. A name has to work as a file name on every system. The user can look at the folder in the file manager.
 * UserFileLibrary has these rules, and its owner tells it how to read and write one entry.
 */
#pragma once

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <exception>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace logapp
{

/** @brief The text with a capital first letter, for a message that begins with the kind of an entry. */
[[nodiscard]] QString Capitalized(const QString &text);

/**
 * @brief Checks that a name can be used as the name of a file on every system.
 *
 * @param kind What is named, such as theme. The message begins with it.
 * @return The unchanged name.
 * @throws std::runtime_error If the name cannot be used. The message tells why.
 */
[[nodiscard]] QString SanitiseFileName(const QString &name, const QString &kind);

/** @brief Returns the content of a file, also of a resource, or no value if it cannot be read. */
[[nodiscard]] std::optional<std::string> ReadWholeFile(const QString &path);

/**
 * @brief Replaces a file as a whole, so that the old one stays until the new one is complete.
 *
 * @param kind What the file has, such as theme, for the message.
 * @throws std::runtime_error If the file cannot be written.
 */
void ReplaceFile(const QString &path, const std::string &content, const QString &kind);

/** @brief Creates the folder if it is missing and shows it in the file manager. Returns false if that failed. */
[[nodiscard]] bool RevealFolder(const QDir &folder);

/**
 * @brief The entries of one kind, by name.
 *
 * Entry has a member name, a std::string, which its file can set.
 */
template <class Entry> class UserFileLibrary
{
public:
    /** @brief One entry and where it comes from. */
    struct Item
    {
        Entry entry;
        bool fromUser = false;
        /** @brief The file or the resource with the entry. It can have another name than the entry. */
        QString path;
    };

    /** @brief How to read and write an entry. */
    struct Format
    {
        /** @brief What an entry is, such as theme, for warnings and messages. */
        QString kind;
        /** @brief Reads an entry from the content of a file. Throws if it cannot. */
        std::function<Entry(std::string_view)> parse;
        std::function<std::string(const Entry &)> serialize;
        /** @brief Warns about what parse accepts but the program cannot use. Can be empty. */
        std::function<void(const Entry &, const QString &path)> check = {};
    };

    /**
     * @brief Reads the files of the folder.
     *
     * @param folder The files of the user. It is created when it is first needed.
     * @param builtins The entries that the program brings.
     */
    UserFileLibrary(const QDir &folder, std::vector<Item> builtins, Format format);

    /** @brief Reads the files of the folder again. */
    void Reload();

    /** @brief All entries by name. */
    [[nodiscard]] const std::map<QString, Item> &Items() const noexcept
    {
        return mItems;
    }

    /** @brief The entry with this name, or null. */
    [[nodiscard]] const Item *Find(const QString &name) const;

    /** @brief The folder with the files of the user. It is created if it does not exist. */
    [[nodiscard]] QDir Folder() const;

    /**
     * @brief Saves an entry of the user, gives it the name and reads the folder again.
     *
     * @throws std::runtime_error If SanitiseFileName refuses the name, or if the file cannot be written.
     */
    void Save(const QString &name, Entry entry);

    /**
     * @brief Deletes the file of an entry of the user and reads the folder again. It is no error if the file is
     * already gone.
     *
     * @throws std::runtime_error If the user has no entry with this name, or if the file cannot be deleted.
     */
    void Delete(const QString &name);

    /** @brief Whether the user has an entry with this name, which can then be changed and deleted. */
    [[nodiscard]] bool IsFromUser(const QString &name) const;

    /**
     * @brief Whether saving under this name would replace a file of the user.
     *
     * That includes a file that is not listed because it could not be read.
     */
    [[nodiscard]] bool WouldReplace(const QString &name) const;

private:
    /** @brief The file that an entry of the user came from, or the one that a new entry gets. */
    [[nodiscard]] QString FileOf(const QString &name) const;

    /** @brief Reads one file of the user into the entries. A broken file gives only a warning. */
    void Read(const QString &path);

    QDir mFolder;
    std::vector<Item> mBuiltins;
    Format mFormat;
    std::map<QString, Item> mItems;
};

template <class Entry>
UserFileLibrary<Entry>::UserFileLibrary(const QDir &folder, std::vector<Item> builtins, Format format)
    : mFolder(folder), mBuiltins(std::move(builtins)), mFormat(std::move(format))
{
    Reload();
}

template <class Entry> void UserFileLibrary<Entry>::Reload()
{
    mItems.clear();
    for (const Item &builtin : mBuiltins)
    {
        if (const QString name = QString::fromStdString(builtin.entry.name); !name.isEmpty())
        {
            mItems[name] = builtin;
        }
    }
    // The files of the user come second, so that they replace entries with the same name. Sorting makes sure that the
    // same file wins on every system if two of them have the same name.
    const QDir folder = Folder();
    for (const QString &file : folder.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name))
    {
        Read(folder.filePath(file));
    }
}

template <class Entry> void UserFileLibrary<Entry>::Read(const QString &path)
{
    const std::optional<std::string> content = ReadWholeFile(path);
    if (!content.has_value())
    {
        qWarning("Failed to read user %s %s; skipping.", qUtf8Printable(mFormat.kind), qUtf8Printable(path));
        return;
    }
    Entry entry;
    try
    {
        entry = mFormat.parse(*content);
    }
    catch (const std::exception &error)
    {
        qWarning("Failed to parse user %s %s: %s", qUtf8Printable(mFormat.kind), qUtf8Printable(path), error.what());
        return;
    }
    QString name = QString::fromStdString(entry.name);
    if (name.isEmpty())
    {
        name = QFileInfo(path).completeBaseName();
        qWarning(
            "User %s %s has no `name` field; using file basename %s. Add a `name` entry to suppress this warning.",
            qUtf8Printable(mFormat.kind),
            qUtf8Printable(path),
            qUtf8Printable(name)
        );
        entry.name = name.toStdString();
    }
    if (IsFromUser(name))
    {
        qWarning(
            "User %s name %s is already taken by a previously-loaded file; %s is ignored. Rename one of the two "
            "`name` entries to make both discoverable.",
            qUtf8Printable(mFormat.kind),
            qUtf8Printable(name),
            qUtf8Printable(path)
        );
        return;
    }
    if (mFormat.check)
    {
        mFormat.check(entry, path);
    }
    mItems[name] = Item{.entry = std::move(entry), .fromUser = true, .path = path};
}

template <class Entry> auto UserFileLibrary<Entry>::Find(const QString &name) const -> const Item *
{
    const auto found = mItems.find(name);
    return found != mItems.end() ? &found->second : nullptr;
}

template <class Entry> QDir UserFileLibrary<Entry>::Folder() const
{
    if (!mFolder.exists())
    {
        mFolder.mkpath(QStringLiteral("."));
    }
    return mFolder;
}

template <class Entry> QString UserFileLibrary<Entry>::FileOf(const QString &name) const
{
    // The user can rename a file, and the name in it still counts. A second file with that name could be ignored.
    const Item *const item = Find(name);
    return item != nullptr && item->fromUser ? item->path : Folder().filePath(name + QStringLiteral(".json"));
}

template <class Entry> void UserFileLibrary<Entry>::Save(const QString &name, Entry entry)
{
    // The name in the file counts, so the entry keeps it even if the file is renamed later.
    entry.name = SanitiseFileName(name, mFormat.kind).toStdString();
    ReplaceFile(FileOf(name), mFormat.serialize(entry), mFormat.kind);
    Reload();
}

template <class Entry> void UserFileLibrary<Entry>::Delete(const QString &name)
{
    const Item *const item = Find(name);
    if (item == nullptr)
    {
        throw std::runtime_error(Capitalized(mFormat.kind).toStdString() + " not found: " + name.toStdString());
    }
    if (!item->fromUser)
    {
        throw std::runtime_error(
            "Cannot delete built-in " + mFormat.kind.toStdString() + " \"" + name.toStdString() +
            "\". Built-ins live in the binary; create a same-named user file to shadow it instead."
        );
    }
    QFile file(item->path);
    // Someone else may have deleted the file, and then only the entries have to follow.
    if (file.exists() && !file.remove())
    {
        throw std::runtime_error(
            "Failed to delete user " + mFormat.kind.toStdString() + " file: " + file.fileName().toStdString() + " (" +
            file.errorString().toStdString() + ")"
        );
    }
    Reload();
}

template <class Entry> bool UserFileLibrary<Entry>::IsFromUser(const QString &name) const
{
    const Item *const item = Find(name);
    return item != nullptr && item->fromUser;
}

template <class Entry> bool UserFileLibrary<Entry>::WouldReplace(const QString &name) const
{
    return IsFromUser(name) || QFile::exists(FileOf(name));
}

} // namespace logapp
