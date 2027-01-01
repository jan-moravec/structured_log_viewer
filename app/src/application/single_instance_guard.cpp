#include "application/single_instance_guard.hpp"

#include "support/log_warning.hpp"

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QLocalSocket>
#include <QLockFile>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QString>
#include <QTimer>

#include <utility>

#ifdef Q_OS_WIN
#include <lmcons.h>
#include <windows.h>
#else
#include <sys/types.h>
#include <pwd.h>
#include <unistd.h>
#include <vector>
#endif

#include <optional>

namespace
{
/** Every message starts with this, followed by the version in one byte. */
constexpr char WIRE_MAGIC[] = "STRUCTLOG";

/** The length of the text above, the text itself and the version. This much is enough to refuse a stranger. */
constexpr int MAGIC_BYTES = sizeof(WIRE_MAGIC) - 1;
constexpr int MAGIC_FRAME_PEEK_BYTES =
    static_cast<int>(sizeof(quint32)) + MAGIC_BYTES + static_cast<int>(sizeof(quint8));

/**
 * The version of the message. Raise it when the content changes.
 *
 * - Version 2: the files, and how many were left out.
 * - Version 3: the same, followed by the flags of the launch. A program that knows only version 2 refuses it.
 */
constexpr quint8 WIRE_VERSION = 3;
constexpr quint8 WIRE_VERSION_WITH_FLAGS = 3;
constexpr quint8 WIRE_VERSION_MIN_SUPPORTED = 2;
constexpr quint8 WIRE_VERSION_MAX_SUPPORTED = 3;

/** Short, so that a program that does not answer does not keep the user from starting a new one. */
constexpr int CONNECT_TIMEOUT_MS = 1000;
constexpr int WRITE_TIMEOUT_MS = 1000;

/** Closes a connection on which nothing more arrives. */
constexpr int CONNECTION_IDLE_TIMEOUT_MS = 5000;

/** Keeps a broken or hostile sender from using up the memory. */
constexpr qint64 MAX_PAYLOAD_BYTES = 1024 * 1024;

/** The most files that one launch may pass on. Both sides check it. */
constexpr int MAX_FORWARDED_FILES = 256;

/** The default of 30 is too low for a script that starts the program many times. */
constexpr int MAX_PENDING_CONNECTIONS = 1024;

/** How long to wait while another launch is trying to become the first instance. */
constexpr int TAKEOVER_LOCK_TIMEOUT_MS = 1000;

/** Returns the name of the user. The environment may lack it, for example under sudo or in a container. */
QString CurrentUserId()
{
    QString env = QProcessEnvironment::systemEnvironment().value(
#ifdef Q_OS_WIN
        QStringLiteral("USERNAME")
#else
        QStringLiteral("USER")
#endif
    );
    if (!env.isEmpty())
    {
        return env;
    }
#ifdef Q_OS_WIN
    wchar_t name[UNLEN + 1];
    DWORD size = UNLEN + 1;
    if (GetUserNameW(name, &size) && size > 0)
    {
        return QString::fromWCharArray(name, static_cast<int>(size) - 1);
    }
#else
    // For systems that do not say how much space an entry needs. This is enough for one with long fields.
    constexpr long GETPW_R_FALLBACK_BUF_SIZE = 16L * 1024L;
    long bufSize = sysconf(_SC_GETPW_R_SIZE_MAX);
    if (bufSize <= 0)
    {
        bufSize = GETPW_R_FALLBACK_BUF_SIZE;
    }
    std::vector<char> buf(static_cast<size_t>(bufSize));
    struct passwd pwdStorage{};
    struct passwd *pwd = nullptr;
    const int rc = getpwuid_r(getuid(), &pwdStorage, buf.data(), buf.size(), &pwd);
    if (rc == 0 && pwd != nullptr && pwd->pw_name != nullptr)
    {
        return QString::fromLocal8Bit(pwd->pw_name);
    }
#endif
    return QStringLiteral("unknown");
}

/** The folder for temporary files is the same for all login sessions of a user. The runtime folder is not. */
QString TakeoverLockPath(const QString &socketName)
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (dir.isEmpty())
    {
        dir = QDir::tempPath();
    }
    return QDir(dir).filePath(socketName + QStringLiteral(".takeover.lock"));
}
/** The message that hands files to the running instance. Empty if it cannot be made small enough. */
std::optional<QByteArray> ForwardPayload(
    const QStringList &forwardFiles, SingleInstanceGuard::LaunchFlagsBitmask launchFlags
)
{
    // The other instance tells the user how many files were left out.
    QStringList trimmed = forwardFiles;
    quint32 truncatedCount = 0;
    if (trimmed.size() > MAX_FORWARDED_FILES)
    {
        truncatedCount = static_cast<quint32>(trimmed.size() - MAX_FORWARDED_FILES);
        qWarning() << "SingleInstanceGuard: truncating forwarded file list from" << trimmed.size() << "to"
                   << MAX_FORWARDED_FILES << "entries (" << truncatedCount
                   << "dropped); the primary will be notified to surface a warning.";
        trimmed = trimmed.mid(0, MAX_FORWARDED_FILES);
    }

    // Long paths can exceed the size limit although the number of files is allowed, so drop files until they fit.
    const auto launchFlagsRaw = static_cast<quint32>(launchFlags);
    auto serialise = [&trimmed, &truncatedCount, launchFlagsRaw]() {
        QByteArray buf;
        QDataStream stream(&buf, QIODevice::WriteOnly);
        stream.setVersion(QDataStream::Qt_6_0);
        stream << QByteArray(WIRE_MAGIC);
        stream << static_cast<quint8>(WIRE_VERSION);
        stream << trimmed;
        stream << truncatedCount;
        stream << launchFlagsRaw;
        return buf;
    };
    QByteArray payload = serialise();
    while (payload.size() > MAX_PAYLOAD_BYTES && !trimmed.isEmpty())
    {
        trimmed.removeLast();
        ++truncatedCount;
        payload = serialise();
    }
    // Without files, the other instance opens an empty window. That is wrong only if there were files at first.
    if (payload.size() > MAX_PAYLOAD_BYTES || (!forwardFiles.isEmpty() && trimmed.isEmpty()))
    {
        logapp::LogWarning() << "SingleInstanceGuard: forward payload" << payload.size() << "bytes exceeds cap"
                             << MAX_PAYLOAD_BYTES
                             << "even after tail trim; falling through to listen so the user still gets a window.";
        return std::nullopt;
    }
    return payload;
}

/** Sends a message over a connected socket. False if it may not have arrived. */
bool SendPayload(QLocalSocket &socket, const QByteArray &payload)
{
    const qint64 written = socket.write(payload);
    if (written != payload.size())
    {
        logapp::LogWarning() << "SingleInstanceGuard: short write forwarding to primary; wrote" << written << "of"
                             << payload.size() << "bytes; error:" << socket.error() << socket.errorString();
        return false;
    }
    // The result does not matter. On Windows it can be false although everything was sent.
    socket.flush();
    socket.waitForBytesWritten(WRITE_TIMEOUT_MS);
    // The other instance disconnects when it has read everything. It is stuck only if bytes are still waiting.
    const bool ack = socket.waitForDisconnected(WRITE_TIMEOUT_MS);
    if (!ack && socket.state() == QLocalSocket::ConnectedState && socket.bytesToWrite() > 0)
    {
        logapp::LogWarning() << "SingleInstanceGuard: forward stalled with" << socket.bytesToWrite()
                             << "bytes still pending; error:" << socket.error() << socket.errorString();
        return false;
    }
    return true;
}

/** Hands the message to an instance that listens, and says whether that worked. Empty if none listens. */
std::optional<bool> TryForward(const QString &socketName, const std::optional<QByteArray> &payload)
{
    QLocalSocket socket;
    socket.connectToServer(socketName);
    if (!socket.waitForConnected(CONNECT_TIMEOUT_MS))
    {
        return std::nullopt;
    }
    return payload.has_value() && SendPayload(socket, *payload);
}

/** Whether the start of a message shows that it is not from this program, or from a version too different. */
bool IsFromStranger(const QByteArray &buffer)
{
    if (buffer.size() < MAGIC_FRAME_PEEK_BYTES)
    {
        return false;
    }
    QDataStream peek(buffer);
    peek.setVersion(QDataStream::Qt_6_0);
    QByteArray magic;
    peek >> magic;
    quint8 version = 0;
    peek >> version;
    if (peek.status() == QDataStream::Ok && magic == QByteArray(WIRE_MAGIC) && version >= WIRE_VERSION_MIN_SUPPORTED &&
        version <= WIRE_VERSION_MAX_SUPPORTED)
    {
        return false;
    }
    logapp::LogWarning() << "SingleInstanceGuard: rejecting peer with bad magic or unsupported version" << version;
    return true;
}

/** What another launch asks for. */
struct ForwardedLaunch
{
    QStringList files;
    quint32 truncatedCount = 0;
    SingleInstanceGuard::LaunchFlagsBitmask launchFlags;
};

/** Reads a message. Empty if not all of it is there yet. */
std::optional<ForwardedLaunch> ParseMessage(const QByteArray &buffer)
{
    QDataStream stream(buffer);
    stream.setVersion(QDataStream::Qt_6_0);
    QByteArray magic;
    quint8 version = 0;
    ForwardedLaunch launch;
    stream >> magic >> version >> launch.files >> launch.truncatedCount;
    quint32 launchFlagsRaw = 0;
    if (version >= WIRE_VERSION_WITH_FLAGS)
    {
        stream >> launchFlagsRaw;
    }
    if (stream.status() != QDataStream::Ok)
    {
        return std::nullopt;
    }
    // The sender may not have applied the limit.
    if (launch.files.size() > MAX_FORWARDED_FILES)
    {
        launch.truncatedCount += static_cast<quint32>(launch.files.size() - MAX_FORWARDED_FILES);
        launch.files = launch.files.mid(0, MAX_FORWARDED_FILES);
    }
    // A newer version may send flags that this one does not know. Ignore them.
    if ((launchFlagsRaw & static_cast<quint32>(SingleInstanceGuard::LaunchFlags::DisableRotationHistory)) != 0)
    {
        launch.launchFlags |= SingleInstanceGuard::LaunchFlags::DisableRotationHistory;
    }
    return launch;
}

} // namespace

SingleInstanceGuard::SingleInstanceGuard(QString socketName, QObject *parent)
    : QObject(parent), mSocketName(std::move(socketName))
{
}

SingleInstanceGuard::~SingleInstanceGuard()
{
    if (mServer)
    {
        // No connection may arrive while the rest is taken down.
        disconnect(mServer.get(), nullptr, this, nullptr);
        const auto sockets = mConnections.keys();
        for (QLocalSocket *socket : sockets)
        {
            DropConnection(socket);
        }
        // On Linux the socket is a file. If it stayed, the next launch would find a program that does not answer.
        mServer->close();
        QLocalServer::removeServer(mSocketName);
    }
}

bool SingleInstanceGuard::TryAcquire(
    const QStringList &forwardFiles, bool allowNewInstance, LaunchFlagsBitmask launchFlags
)
{
    if (allowNewInstance)
    {
        // Leave the socket alone, because it belongs to the instance that is already running.
        return true;
    }

    const std::optional<QByteArray> payload = ForwardPayload(forwardFiles, launchFlags);

    // First look for a running instance. If that fails, go on, so that the user always gets a window.
    if (payload.has_value() && TryForward(mSocketName, payload).value_or(false))
    {
        return false;
    }

    // Then become the first instance. The lock keeps two launches from removing the socket of each other.
    QLockFile takeover(TakeoverLockPath(mSocketName));
    takeover.setStaleLockTime(0);
    if (!takeover.tryLock(TAKEOVER_LOCK_TIMEOUT_MS))
    {
        logapp::LogWarning() << "SingleInstanceGuard: takeover lock contended; retrying forward path";
        // Running without coordination is better than waiting any longer.
        return !TryForward(mSocketName, payload).value_or(false);
    }

    QLocalServer::removeServer(mSocketName);
    mServer = std::make_unique<QLocalServer>();
    mServer->setSocketOptions(QLocalServer::UserAccessOption);
    // Some platforms report waiting connections while listen is still running.
    connect(mServer.get(), &QLocalServer::newConnection, this, &SingleInstanceGuard::HandleNewConnection);
    if (!mServer->listen(mSocketName))
    {
        const QString listenError = mServer->errorString();
        // Another program may have taken the name in the meantime, so try to reach it once more.
        const std::optional<bool> forwarded = TryForward(mSocketName, payload);
        if (!forwarded.has_value())
        {
            // Nobody listens either. The path of the socket is probably too long, as the limit is about 100 bytes.
            logapp::LogWarning() << "SingleInstanceGuard: listen on" << mSocketName << "failed:" << listenError
                                 << "-- running uncoordinated (no primary).";
        }
        mServer.reset();
        takeover.unlock();
        return !forwarded.value_or(false);
    }
    mServer->setMaxPendingConnections(MAX_PENDING_CONNECTIONS);
    takeover.unlock();
    return true;
}

void SingleInstanceGuard::DropConnection(QLocalSocket *socket)
{
    auto it = mConnections.find(socket);
    if (it == mConnections.end())
    {
        return;
    }
    if (it->idleTimer != nullptr)
    {
        it->idleTimer->stop();
        // The socket owns the timer and deletes it.
    }
    mConnections.erase(it);
}

void SingleInstanceGuard::HandleNewConnection()
{
    while (QLocalSocket *socket = mServer ? mServer->nextPendingConnection() : nullptr)
    {
        ConnState &state = mConnections[socket];
        // Starts again whenever data arrives.
        auto *timer = new QTimer(socket);
        timer->setSingleShot(true);
        timer->setInterval(CONNECTION_IDLE_TIMEOUT_MS);
        connect(timer, &QTimer::timeout, socket, [socket]() {
            if (socket->state() != QLocalSocket::UnconnectedState)
            {
                socket->disconnectFromServer();
            }
        });
        state.idleTimer = timer;
        timer->start();

        connect(socket, &QLocalSocket::disconnected, this, [this, socket]() {
            DropConnection(socket);
            socket->deleteLater();
        });

        connect(socket, &QLocalSocket::readyRead, this, [this, socket]() { ReadMessage(socket); });

        // On Windows, data may have arrived before the signal was connected. Waiting for more would block the windows.
        if (socket->bytesAvailable() > 0)
        {
            ReadMessage(socket);
        }
    }
}

void SingleInstanceGuard::ReadMessage(QLocalSocket *socket)
{
    auto it = mConnections.find(socket);
    if (it == mConnections.end())
    {
        return; // Disconnected in the meantime.
    }
    if (it->frameConsumed)
    {
        // The socket closes later. Ignore what still arrives, so that a message is not handled twice.
        (void)socket->readAll();
        return;
    }
    // The data can arrive in pieces, so the whole of it is read from the start each time.
    QByteArray &buffer = it->buffer;
    buffer.append(socket->readAll());
    if (buffer.size() > MAX_PAYLOAD_BYTES)
    {
        logapp::LogWarning() << "SingleInstanceGuard: dropping peer that exceeded MAX_PAYLOAD_BYTES";
        socket->disconnectFromServer();
        return;
    }
    if (it->idleTimer != nullptr)
    {
        it->idleTimer->start();
    }
    // Refuse a stranger before reading a list whose length it chose.
    if (IsFromStranger(buffer))
    {
        socket->disconnectFromServer();
        return;
    }
    const std::optional<ForwardedLaunch> launch = ParseMessage(buffer);
    if (!launch.has_value())
    {
        return; // Wait for the rest.
    }
    // Set this first, because a receiver may run the event loop and get here again.
    it->frameConsumed = true;
    it->buffer.clear();
    emit openWindowRequested(launch->files, static_cast<int>(launch->truncatedCount), launch->launchFlags);
    socket->disconnectFromServer();
}

QString SingleInstanceGuard::DefaultSocketName()
{
    // Programs with different names, such as a nightly build, run beside each other.
    const QString appId = QCoreApplication::applicationName();
    Q_ASSERT_X(
        !appId.isEmpty(),
        "SingleInstanceGuard::DefaultSocketName",
        "QCoreApplication::applicationName() is empty; call setApplicationName before constructing the guard"
    );

    // Every user of the computer has an instance of their own.
    const QString user = CurrentUserId();
    const QByteArray salt = (user + QLatin1Char('|') + appId).toUtf8();

    const QByteArray digest = QCryptographicHash::hash(salt, QCryptographicHash::Sha1).toHex().left(16);
    return QStringLiteral("structured-log-viewer.") + QString::fromLatin1(digest);
}
