/**
 * @brief The folders and files in which the program keeps what it saves.
 *
 * The program looks them up once when it starts, and each part gets what it needs. A test passes folders of its own, so
 * that it never touches the files of the user. They are created when something is first saved or shown.
 */
#pragma once

#include <QDir>
#include <QString>

namespace logapp
{

/** @brief Where the files of the user are. */
struct DataFolders
{
    /** @brief The database of the saved sessions and windows, see SessionStore. */
    QString sessionDatabase;

    /** @brief The themes of the user. */
    QDir themes;

    /** @brief The regular expression templates of the user. */
    QDir regexTemplates;
};

/**
 * @brief The folders of the running program.
 *
 * The names of the organization and of the application have to be set first. slp reads the folder of the templates as
 * well.
 */
[[nodiscard]] DataFolders DefaultDataFolders();

} // namespace logapp
