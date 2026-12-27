/**
 * @brief Reads the command line of the program.
 *
 * The main function uses it first of all. The result decides whether this launch runs as a program of its own and what
 * Application opens in the first window.
 */
#pragma once

#include <QStringList>

class QProcessEnvironment;

namespace logapp
{

/** @brief What the user asked for on the command line. */
struct ParsedCli
{
    /** @brief Files to open, with absolute paths, because the program that opens them may run in another folder. */
    QStringList files;
    /** @brief Runs beside another instance. The environment variable LOGAPP_NEW_INSTANCE also turns this on. */
    bool allowNewInstance = false;
    /** @brief Reads a log from standard input, for - and --stdin. */
    bool readStdin = false;
    /** @brief Opens only the files named, without the rotated ones beside them. */
    bool disableRotationHistory = false;
};

/**
 * @brief Reads the arguments, of which the first one is the name of the program.
 *
 * An unknown option is only reported, so that the files still open. The options --help and --version end the program.
 *
 * @param env The environment, which tests replace.
 */
[[nodiscard]] ParsedCli ParseCli(const QStringList &args, const QProcessEnvironment &env);

} // namespace logapp
