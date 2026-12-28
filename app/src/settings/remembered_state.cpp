#include "settings/remembered_state.hpp"

#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QVariant>

namespace
{
constexpr char KEY_WINDOW_GEOMETRY[] = "ui/mainWindow/geometry";
constexpr char KEY_WINDOW_STATE[] = "ui/mainWindow/state";
constexpr char KEY_SIDES_WITH_WIDTH[] = "ui/mainWindow/sidesWithWidth";
constexpr char KEY_OPEN_FOLDER[] = "ui/lastOpenDir";
constexpr char KEY_EXPORT_FOLDER[] = "ui/lastExportDir";
constexpr char KEY_EXPORT_FORMAT[] = "ui/lastExportFormat";
constexpr char KEY_EXPORT_HEADER[] = "ui/lastExportIncludeHeader";
constexpr char KEY_EXPORT_HIDDEN[] = "ui/lastExportIncludeHidden";
constexpr char KEY_BUNDLE_LEVEL[] = "session_bundle/compression_level";
constexpr char KEY_BUNDLE_WORKERS[] = "session_bundle/workers";
constexpr char KEY_BUNDLE_FOLDER[] = "session_bundle/last_dir";

constexpr char KEY_PROTOCOL[] = "networkStream/protocol";
constexpr char KEY_FORMAT[] = "networkStream/format";
constexpr char KEY_REGEX_TEMPLATE[] = "networkStream/regex/template";
constexpr char KEY_REGEX_PATTERN[] = "networkStream/regex/pattern";
constexpr char KEY_REGEX_CONTINUATION[] = "networkStream/regex/continuation";
constexpr char KEY_REGEX_HEADER_ANCHOR[] = "networkStream/regex/headerAnchor";
constexpr char KEY_BIND_ADDRESS[] = "networkStream/bindAddress";
constexpr char KEY_PORT[] = "networkStream/port";
constexpr char KEY_MAX_CLIENTS[] = "networkStream/maxConcurrentClients";
constexpr char KEY_USE_TLS[] = "networkStream/tls/enabled";
constexpr char KEY_CERTIFICATE[] = "networkStream/tls/certificateChain";
constexpr char KEY_PRIVATE_KEY[] = "networkStream/tls/privateKey";
constexpr char KEY_CA[] = "networkStream/tls/caBundle";
constexpr char KEY_REQUIRE_CLIENT_CERTIFICATE[] = "networkStream/tls/requireClientCert";

/** Reads a number, or gives the default if something else is saved. */
[[nodiscard]] int ReadInt(const QSettings &settings, const char *key, int defaultValue)
{
    bool ok = false;
    const int value = settings.value(key, defaultValue).toInt(&ok);
    return ok ? value : defaultValue;
}

/** A saved folder, or empty if it does not exist any more. */
[[nodiscard]] QString ExistingFolder(const char *key)
{
    const QSettings settings;
    const QString folder = settings.value(key).toString();
    return QFileInfo(folder).isDir() ? folder : QString();
}

void SaveFolderOf(const char *key, const QString &path)
{
    if (!path.isEmpty())
    {
        QSettings settings;
        settings.setValue(key, QFileInfo(path).absolutePath());
    }
}
} // namespace

namespace remembered
{

WindowChrome LoadWindowChrome()
{
    const QSettings settings;
    return {
        .geometry = settings.value(KEY_WINDOW_GEOMETRY).toByteArray(),
        .dockState = settings.value(KEY_WINDOW_STATE).toByteArray(),
    };
}

void SaveWindowChrome(const WindowChrome &chrome)
{
    QSettings settings;
    settings.setValue(KEY_WINDOW_GEOMETRY, chrome.geometry);
    settings.setValue(KEY_WINDOW_STATE, chrome.dockState);
}

Qt::DockWidgetAreas SidesWithWidth()
{
    const QSettings settings;
    return Qt::DockWidgetAreas::fromInt(ReadInt(settings, KEY_SIDES_WITH_WIDTH, 0)) & Qt::AllDockWidgetAreas;
}

void RememberSideWithWidth(Qt::DockWidgetArea side)
{
    QSettings settings;
    settings.setValue(KEY_SIDES_WITH_WIDTH, (SidesWithWidth() | side).toInt());
}

QString OpenFolder()
{
    const QString folder = ExistingFolder(KEY_OPEN_FOLDER);
    return folder.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) : folder;
}

void RememberOpenFolderOf(const QString &path)
{
    SaveFolderOf(KEY_OPEN_FOLDER, path);
}

QString ExportFolder()
{
    const QString folder = ExistingFolder(KEY_EXPORT_FOLDER);
    return folder.isEmpty() ? OpenFolder() : folder;
}

void RememberExportFolderOf(const QString &path)
{
    SaveFolderOf(KEY_EXPORT_FOLDER, path);
}

ExportChoices LoadExportChoices(const ExportChoices &defaults)
{
    const QSettings settings;
    return {
        .format = ReadInt(settings, KEY_EXPORT_FORMAT, defaults.format),
        .includeHeader = settings.value(KEY_EXPORT_HEADER, defaults.includeHeader).toBool(),
        .includeHidden = settings.value(KEY_EXPORT_HIDDEN, defaults.includeHidden).toBool(),
    };
}

void SaveExportChoices(const ExportChoices &choices)
{
    QSettings settings;
    settings.setValue(KEY_EXPORT_FORMAT, choices.format);
    settings.setValue(KEY_EXPORT_HEADER, choices.includeHeader);
    settings.setValue(KEY_EXPORT_HIDDEN, choices.includeHidden);
}

BundleChoices LoadBundleChoices(const BundleChoices &defaults)
{
    const QSettings settings;
    const QString folder = settings.value(KEY_BUNDLE_FOLDER).toString();
    return {
        .compressionLevel = ReadInt(settings, KEY_BUNDLE_LEVEL, defaults.compressionLevel),
        .workerThreads = ReadInt(settings, KEY_BUNDLE_WORKERS, defaults.workerThreads),
        .folder = folder.isEmpty() ? defaults.folder : folder,
    };
}

void SaveBundleChoices(const BundleChoices &choices)
{
    QSettings settings;
    settings.setValue(KEY_BUNDLE_LEVEL, choices.compressionLevel);
    settings.setValue(KEY_BUNDLE_WORKERS, choices.workerThreads);
    settings.setValue(KEY_BUNDLE_FOLDER, choices.folder);
}

NetworkInputs LoadNetworkInputs(const NetworkInputs &defaults)
{
    const QSettings settings;
    return {
        .protocol = settings.value(KEY_PROTOCOL, defaults.protocol).toString(),
        .format = settings.value(KEY_FORMAT, defaults.format).toString(),
        .regexTemplate = settings.value(KEY_REGEX_TEMPLATE, defaults.regexTemplate).toString(),
        .regexPattern = settings.value(KEY_REGEX_PATTERN, defaults.regexPattern).toString(),
        .regexContinuation = ReadInt(settings, KEY_REGEX_CONTINUATION, defaults.regexContinuation),
        .regexHeaderAnchor = settings.value(KEY_REGEX_HEADER_ANCHOR, defaults.regexHeaderAnchor).toString(),
        .bindAddress = settings.value(KEY_BIND_ADDRESS, defaults.bindAddress).toString(),
        .port = ReadInt(settings, KEY_PORT, defaults.port),
        .maxClients = ReadInt(settings, KEY_MAX_CLIENTS, defaults.maxClients),
        .useTls = settings.value(KEY_USE_TLS, defaults.useTls).toBool(),
        .certificatePath = settings.value(KEY_CERTIFICATE, defaults.certificatePath).toString(),
        .privateKeyPath = settings.value(KEY_PRIVATE_KEY, defaults.privateKeyPath).toString(),
        .caPath = settings.value(KEY_CA, defaults.caPath).toString(),
        .requireClientCertificate =
            settings.value(KEY_REQUIRE_CLIENT_CERTIFICATE, defaults.requireClientCertificate).toBool(),
    };
}

void SaveNetworkInputs(const NetworkInputs &inputs)
{
    QSettings settings;
    settings.setValue(KEY_PROTOCOL, inputs.protocol);
    settings.setValue(KEY_FORMAT, inputs.format);
    settings.setValue(KEY_REGEX_TEMPLATE, inputs.regexTemplate);
    settings.setValue(KEY_REGEX_PATTERN, inputs.regexPattern);
    settings.setValue(KEY_REGEX_CONTINUATION, inputs.regexContinuation);
    settings.setValue(KEY_REGEX_HEADER_ANCHOR, inputs.regexHeaderAnchor);
    settings.setValue(KEY_BIND_ADDRESS, inputs.bindAddress);
    settings.setValue(KEY_PORT, inputs.port);
    settings.setValue(KEY_MAX_CLIENTS, inputs.maxClients);
    settings.setValue(KEY_USE_TLS, inputs.useTls);
    settings.setValue(KEY_CERTIFICATE, inputs.certificatePath);
    settings.setValue(KEY_PRIVATE_KEY, inputs.privateKeyPath);
    settings.setValue(KEY_CA, inputs.caPath);
    settings.setValue(KEY_REQUIRE_CLIENT_CERTIFICATE, inputs.requireClientCertificate);
}

} // namespace remembered
