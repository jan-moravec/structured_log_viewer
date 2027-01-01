/**
 * @brief The themes that the program brings and those that the user saved.
 *
 * The built-in themes are resources, and the themes of the user are JSON files in one folder. A theme of the user with
 * the same name replaces a built-in one. ThemeControl owns the store and picks the active theme from it. The
 * preferences list the themes and show the folder.
 */
#pragma once

#include "support/user_file_library.hpp"

#include <loglib/support/theme.hpp>

#include <QDir>
#include <QList>
#include <QString>

#include <optional>

namespace logapp
{

/** @brief Finds, loads and saves themes by their names. */
class ThemeStore
{
public:
    /** @brief A theme with its source. */
    using Entry = UserFileLibrary<loglib::Theme>::Item;

    /** @brief What a list of themes shows about one of them. */
    struct Listing
    {
        QString name;
        loglib::ThemeKind kind = loglib::ThemeKind::Light;
        bool fromUser = false;
    };

    /** @brief Reads the built-in themes and those of the user from folder. */
    explicit ThemeStore(const QDir &folder);

    /** @brief Reads the files of the user again. */
    void Reload();

    /** @brief All themes, sorted by name. A theme that the user replaced appears once, as one of the user. */
    [[nodiscard]] QList<Listing> Available() const;

    /** @brief The theme with this name, or no value. The one of the user wins. */
    [[nodiscard]] std::optional<loglib::Theme> Load(const QString &name) const;

    /** @brief The theme with this name and where it comes from, or null. Valid until the files are read again. */
    [[nodiscard]] const Entry *Find(const QString &name) const;

    /** @brief The first theme by name, or null if there is none. */
    [[nodiscard]] const Entry *First() const;

    /** @brief The folder with the themes of the user. It is created if it does not exist. */
    [[nodiscard]] QDir Folder() const;

    /** @brief Shows the folder of the user in the file manager. Returns false if that failed. */
    [[nodiscard]] bool Reveal() const;

    /**
     * @brief Saves a theme of the user under a name, which the theme takes over, and reads the files again.
     *
     * @throws std::runtime_error If the name cannot be used as a file name, or if the file cannot be written.
     */
    void Save(const QString &name, loglib::Theme theme);

private:
    UserFileLibrary<loglib::Theme> mThemes;
};

} // namespace logapp
