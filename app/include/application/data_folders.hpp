/**
 * @brief The folders in which the program keeps its files.
 *
 * The program looks them up once when it starts, and each part gets the folder that it needs. A test passes folders of
 * its own, so that it never touches the files of the user. The folders are created when something is first saved or
 * shown.
 */
#pragma once

#include <QDir>

/** @brief Where the files of the user are. */
struct DataFolders
{
    /** @brief The saved sessions and the saved windows. */
    QDir sessions;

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
