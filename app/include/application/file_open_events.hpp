/**
 * @brief Collects the files that macOS asks the program to open.
 *
 * On macOS, a file that the user opens in the Finder arrives as an event and not on the command line. The first ones
 * come before the program has a window, so FileOpenEvents keeps them until someone takes them.
 *
 * The main function installs it on the application object and passes the files to Application.
 */
#pragma once

#include <QObject>
#include <QStringList>

namespace logapp
{

/** @brief An event filter for the application object. */
class FileOpenEvents : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

    /** @brief Hands out the files that arrived since the last call. */
    [[nodiscard]] QStringList Take();

    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    /** @brief Another file is waiting. */
    void arrived();

private:
    QStringList mFiles;
};

} // namespace logapp
