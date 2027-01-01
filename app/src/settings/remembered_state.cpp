#include "settings/remembered_state.hpp"

#include "settings/sync_store.hpp"

#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QVariant>

namespace logapp
{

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
} // namespace

RememberedState::RememberedState(QSettings &store)
    : mStore(store)
{
}

QString RememberedState::ExistingFolder(const char *key) const
{
    const QString folder = SyncStore(mStore).value(key).toString();
    return QFileInfo(folder).isDir() ? folder : QString();
}

void RememberedState::SaveFolderOf(const char *key, const QString &path)
{
    if (!path.isEmpty())
    {
        mStore.setValue(key, QFileInfo(path).absolutePath());
        SyncStore(mStore);
    }
}

RememberedState::WindowChrome RememberedState::LoadWindowChrome() const
{
    const QSettings &settings = SyncStore(mStore);
    return {
        .geometry = settings.value(KEY_WINDOW_GEOMETRY).toByteArray(),
        .dockState = settings.value(KEY_WINDOW_STATE).toByteArray(),
    };
}

void RememberedState::SaveWindowChrome(const WindowChrome &chrome)
{
    mStore.setValue(KEY_WINDOW_GEOMETRY, chrome.geometry);
    mStore.setValue(KEY_WINDOW_STATE, chrome.dockState);
    SyncStore(mStore);
}

Qt::DockWidgetAreas RememberedState::SidesWithWidth() const
{
    const QSettings &settings = SyncStore(mStore);
    return Qt::DockWidgetAreas::fromInt(ReadInt(settings, KEY_SIDES_WITH_WIDTH, 0)) & Qt::AllDockWidgetAreas;
}

void RememberedState::RememberSideWithWidth(Qt::DockWidgetArea side)
{
    mStore.setValue(KEY_SIDES_WITH_WIDTH, (SidesWithWidth() | side).toInt());
    SyncStore(mStore);
}

QString RememberedState::OpenFolder() const
{
    const QString folder = ExistingFolder(KEY_OPEN_FOLDER);
    return folder.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) : folder;
}

void RememberedState::RememberOpenFolderOf(const QString &path)
{
    SaveFolderOf(KEY_OPEN_FOLDER, path);
}

QString RememberedState::ExportFolder() const
{
    const QString folder = ExistingFolder(KEY_EXPORT_FOLDER);
    return folder.isEmpty() ? OpenFolder() : folder;
}

void RememberedState::RememberExportFolderOf(const QString &path)
{
    SaveFolderOf(KEY_EXPORT_FOLDER, path);
}

RememberedState::ExportChoices RememberedState::LoadExportChoices(const ExportChoices &defaults) const
{
    const QSettings &settings = SyncStore(mStore);
    return {
        .format = ReadInt(settings, KEY_EXPORT_FORMAT, defaults.format),
        .includeHeader = settings.value(KEY_EXPORT_HEADER, defaults.includeHeader).toBool(),
        .includeHidden = settings.value(KEY_EXPORT_HIDDEN, defaults.includeHidden).toBool(),
    };
}

void RememberedState::SaveExportChoices(const ExportChoices &choices)
{
    mStore.setValue(KEY_EXPORT_FORMAT, choices.format);
    mStore.setValue(KEY_EXPORT_HEADER, choices.includeHeader);
    mStore.setValue(KEY_EXPORT_HIDDEN, choices.includeHidden);
    SyncStore(mStore);
}

RememberedState::BundleChoices RememberedState::LoadBundleChoices(const BundleChoices &defaults) const
{
    const QSettings &settings = SyncStore(mStore);
    const QString folder = settings.value(KEY_BUNDLE_FOLDER).toString();
    return {
        .compressionLevel = ReadInt(settings, KEY_BUNDLE_LEVEL, defaults.compressionLevel),
        .workerThreads = ReadInt(settings, KEY_BUNDLE_WORKERS, defaults.workerThreads),
        .folder = folder.isEmpty() ? defaults.folder : folder,
    };
}

void RememberedState::SaveBundleChoices(const BundleChoices &choices)
{
    mStore.setValue(KEY_BUNDLE_LEVEL, choices.compressionLevel);
    mStore.setValue(KEY_BUNDLE_WORKERS, choices.workerThreads);
    mStore.setValue(KEY_BUNDLE_FOLDER, choices.folder);
    SyncStore(mStore);
}

RememberedState::NetworkInputs RememberedState::LoadNetworkInputs(const NetworkInputs &defaults) const
{
    const QSettings &settings = SyncStore(mStore);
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

void RememberedState::SaveNetworkInputs(const NetworkInputs &inputs)
{
    mStore.setValue(KEY_PROTOCOL, inputs.protocol);
    mStore.setValue(KEY_FORMAT, inputs.format);
    mStore.setValue(KEY_REGEX_TEMPLATE, inputs.regexTemplate);
    mStore.setValue(KEY_REGEX_PATTERN, inputs.regexPattern);
    mStore.setValue(KEY_REGEX_CONTINUATION, inputs.regexContinuation);
    mStore.setValue(KEY_REGEX_HEADER_ANCHOR, inputs.regexHeaderAnchor);
    mStore.setValue(KEY_BIND_ADDRESS, inputs.bindAddress);
    mStore.setValue(KEY_PORT, inputs.port);
    mStore.setValue(KEY_MAX_CLIENTS, inputs.maxClients);
    mStore.setValue(KEY_USE_TLS, inputs.useTls);
    mStore.setValue(KEY_CERTIFICATE, inputs.certificatePath);
    mStore.setValue(KEY_PRIVATE_KEY, inputs.privateKeyPath);
    mStore.setValue(KEY_CA, inputs.caPath);
    mStore.setValue(KEY_REQUIRE_CLIENT_CERTIFICATE, inputs.requireClientCertificate);
    SyncStore(mStore);
}

} // namespace logapp
