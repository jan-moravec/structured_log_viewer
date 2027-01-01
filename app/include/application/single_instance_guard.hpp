/**
 * @brief Makes later launches of the program use the one that already runs.
 *
 * The first instance listens on a local socket. A later launch sends its files there and ends, so the user has all
 * windows in one program. Each instance that runs beside the first one, for example because of the option
 * --new-instance, leaves the socket alone.
 *
 * The main function asks it before it creates Application, and passes the files from later launches on.
 */
#pragma once

#include <QHash>
#include <QLocalServer>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <memory>

class QLocalSocket;
class QTimer;

namespace logapp
{

/** @brief Decides whether this program goes on or leaves its files to another one. */
class SingleInstanceGuard : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(SingleInstanceGuard)
public:
    /**
     * @brief The options of a launch that go to the first instance.
     *
     * The values are part of the message, so never use a bit for something else.
     */
    enum class LaunchFlags : quint32
    {
        None = 0,
        /** @brief Opens only the files named, without the rotated ones beside them. */
        DisableRotationHistory = 1u << 0,
    };
    Q_ENUM(LaunchFlags)
    Q_DECLARE_FLAGS(LaunchFlagsBitmask, LaunchFlags)
    Q_FLAG(LaunchFlagsBitmask)

    /**
     * @brief Prepares the guard. It does nothing before TryAcquire.
     *
     * @param socketName Where the instances find each other. Those with another name do not know of this one.
     */
    explicit SingleInstanceGuard(QString socketName = DefaultSocketName(), QObject *parent = nullptr);
    ~SingleInstanceGuard() override;

    /**
     * @brief Becomes the first instance, or passes the files on to it. Returns whether this program should go on.
     *
     * It also goes on if another instance does not answer, so that the user always gets a window.
     *
     * @param forwardFiles Files for the first instance. If there are none, it opens a new window.
     * @param allowNewInstance Goes on without looking for another instance, and without becoming the first one.
     */
    [[nodiscard]] bool TryAcquire(
        const QStringList &forwardFiles, bool allowNewInstance, LaunchFlagsBitmask launchFlags = LaunchFlags::None
    );

    [[nodiscard]] QString SocketName() const noexcept
    {
        return mSocketName;
    }

signals:
    /**
     * @brief Another launch wants a window.
     *
     * @param files The files to open. If there are none, open an empty window.
     * @param truncatedCount How many further files were left out, because there were too many.
     */
    void openWindowRequested(const QStringList &files, int truncatedCount, LaunchFlagsBitmask launchFlags);

private:
    /** @brief The name contains the user, so that several users of a computer do not disturb each other. */
    [[nodiscard]] static QString DefaultSocketName();

    void HandleNewConnection();

    /** @brief Reads what a launch sent so far, and asks for a window once the message is complete. */
    void ReadMessage(QLocalSocket *socket);

    /** @brief What is known about a launch that is sending its files. */
    struct ConnState
    {
        QByteArray buffer;
        QTimer *idleTimer = nullptr;
        /** @brief The message was handled, but the socket is still closing. */
        bool frameConsumed = false;
    };

    /** @brief Forgets a socket and stops its timer. */
    void DropConnection(QLocalSocket *socket);

    QString mSocketName;
    std::unique_ptr<QLocalServer> mServer;
    QHash<QLocalSocket *, ConnState> mConnections;
};

Q_DECLARE_OPERATORS_FOR_FLAGS(SingleInstanceGuard::LaunchFlagsBitmask)

} // namespace logapp

// Makes the type usable in a QVariant, for example in tests that watch the signal.
Q_DECLARE_METATYPE(logapp::SingleInstanceGuard::LaunchFlagsBitmask)
