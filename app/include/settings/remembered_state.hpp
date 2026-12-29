/**
 * @brief What the app remembers from the last use, without the user setting it as a preference.
 *
 * These are the folders of the last files, the size of the last window and what was entered into a dialog. The dialogs
 * and the windows use it to begin where the user left off. Nothing listens to a change, because only the next dialog or
 * window needs the values. The preferences are in app_settings.hpp.
 */
#pragma once

#include <QByteArray>
#include <QString>

namespace remembered
{

/** @brief Size, position and docks of the window that was closed last. Both are empty on the first start. */
struct WindowChrome
{
    QByteArray geometry;
    QByteArray dockState;
};

[[nodiscard]] WindowChrome LoadWindowChrome();
void SaveWindowChrome(const WindowChrome &chrome);

/** @brief The sides of the window at which a panel was open before, so that a saved layout has a width for them. */
[[nodiscard]] Qt::DockWidgetAreas SidesWithWidth();
void RememberSideWithWidth(Qt::DockWidgetArea side);

/** @brief The folder for the next file to open, or Documents if there is none or it is gone. */
[[nodiscard]] QString OpenFolder();

/** @brief Remembers the folder of a file that was opened or saved. */
void RememberOpenFolderOf(const QString &path);

/** @brief The folder for the next export. Before the first export it is the folder for opening files. */
[[nodiscard]] QString ExportFolder();

/** @brief Remembers the folder of an exported file. */
void RememberExportFolderOf(const QString &path);

/** @brief The choices of the export dialog. */
struct ExportChoices
{
    /** @brief The number of the format. The dialog has to handle a number that it does not know. */
    int format = 0;
    bool includeHeader = true;
    bool includeHidden = false;
};

/** @brief The saved values, with those of defaults for everything that is not saved. */
[[nodiscard]] ExportChoices LoadExportChoices(const ExportChoices &defaults);
void SaveExportChoices(const ExportChoices &choices);

/** @brief The choices of the dialog that exports a session bundle. */
struct BundleChoices
{
    int compressionLevel = 0;
    int workerThreads = 0;

    /** @brief The folder of the last bundle. */
    QString folder;
};

/** @brief The saved values, with those of defaults for everything that is not saved. The numbers may be out of range.
 */
[[nodiscard]] BundleChoices LoadBundleChoices(const BundleChoices &defaults);
void SaveBundleChoices(const BundleChoices &choices);

/** @brief What was entered into the dialog that opens a network stream. */
struct NetworkInputs
{
    /** @brief Either tcp or udp. */
    QString protocol;

    /** @brief One of auto, json, logfmt, csv and regex. */
    QString format;

    /** @brief The name of the regular expression template. Empty for an own pattern, which the next three describe. */
    QString regexTemplate;
    QString regexPattern;
    int regexContinuation = 0;
    QString regexHeaderAnchor;

    QString bindAddress;
    int port = 0;
    int maxClients = 0;

    bool useTls = false;
    QString certificatePath;
    QString privateKeyPath;
    QString caPath;
    bool requireClientCertificate = false;
};

/** @brief The saved values, with those of defaults for everything that is not saved. */
[[nodiscard]] NetworkInputs LoadNetworkInputs(const NetworkInputs &defaults);
void SaveNetworkInputs(const NetworkInputs &inputs);

} // namespace remembered
