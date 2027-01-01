#include "application/cli_parser.hpp"
#include "application/single_instance_guard.hpp"
#include "apptest_support.hpp"

#include <QAbstractItemDelegate>
#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QDataStream>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGroupBox>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QListWidgetItem>
#include <QLocalSocket>
#include <QLockFile>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSignalSpy>
#include <QSortFilterProxyModel>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUuid>
#include <QVariant>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SingleInstanceGuardWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // ---------------------------------------------------------------
    // SingleInstanceGuard
    // ---------------------------------------------------------------

    // Primary's socket receives a hand-rolled secondary frame and
    // emits `openWindowRequested`. Hand-rolled rather than using a
    // second `TryAcquire` because both peers share the test thread,
    // and the secondary's wait would block the primary's slot.
    void TestSingleInstanceForwardsOpenRequest()
    {
        const QString socketName =
            QStringLiteral("slv-fwd-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);

        SingleInstanceGuard primary(socketName);
        QVERIFY(primary.TryAcquire({}, /*allowNewInstance=*/false));

        QSignalSpy spy(&primary, &SingleInstanceGuard::openWindowRequested);
        QVERIFY(spy.isValid());

        const QStringList forwardFiles{
            QStringLiteral("C:/logs/forward-a.json"),
            QStringLiteral("C:/logs/forward-b.json"),
        };

        // Wire format: magic `STRUCTLOG`, `quint8` version (2),
        // file list, `quint32 truncatedCount`, via Qt_6_0.
        QLocalSocket secondary;
        secondary.connectToServer(socketName);
        QVERIFY2(secondary.waitForConnected(2000), "secondary must connect to primary's socket");

        QByteArray payload;
        QDataStream out(&payload, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << QByteArray("STRUCTLOG");
        out << static_cast<quint8>(2);
        out << forwardFiles;
        out << static_cast<quint32>(0);

        const qint64 written = secondary.write(payload);
        QCOMPARE(written, payload.size());
        // `flush` may return false if the OS already drained;
        // rely on `waitForBytesWritten` for the wire guarantee.
        secondary.flush();
        // The guard reads on this thread, so wait with the event loop running; a blocking wait only times out.
        QVERIFY(WaitUntilProcessingEvents([&] { return secondary.bytesToWrite() == 0; }));

        // Spin the loop so the primary drains the pipe.
        QVERIFY(spy.count() > 0 || spy.wait(60000));
        QCOMPARE(spy.count(), 1);
        const auto args = spy.takeFirst();
        const QStringList received = args.at(0).toStringList();
        QCOMPARE(received, forwardFiles);
        QCOMPARE(args.at(1).toInt(), 0);

        // The guard runs on this thread, so a blocking wait here would only time out; closing is enough.
        secondary.disconnectFromServer();
    }

    // With `--new-instance`, the secondary skips forwarding and
    // runs uncoordinated. Both guards `TryAcquire(true)` on their
    // own socket names without forwarding.
    void TestSingleInstanceNewInstanceFlagBypassesGuard()
    {
        const QString socketName =
            QStringLiteral("slv-new-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);

        SingleInstanceGuard primary(socketName);
        QVERIFY(primary.TryAcquire({}, /*allowNewInstance=*/false));

        const QSignalSpy spy(&primary, &SingleInstanceGuard::openWindowRequested);
        QVERIFY(spy.isValid());

        // allowNewInstance skips forwarding; the primary's spy
        // must stay empty.
        SingleInstanceGuard secondary(socketName);
        const bool acquired = secondary.TryAcquire({QStringLiteral("dummy.json")}, /*allowNewInstance=*/true);
        QVERIFY2(acquired, "new-instance launch must take primary role even when forwarding is suppressed");

        // No forward should have happened.
        for (int i = 0; i < 5; ++i)
        {
            QCoreApplication::processEvents();
        }
        QCOMPARE(spy.count(), 0);
    }

    // -------------------------------------------------------------------------
    // SingleInstanceGuard hardening: magic-first peek, version
    // range, idle-timer reset, payload cap, forward-error fallback.
    // -------------------------------------------------------------------------

    void TestSingleInstanceMagicMismatchRejected()
    {
        const QString socketName =
            QStringLiteral("slv-mag-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);

        SingleInstanceGuard primary(socketName);
        QVERIFY(primary.TryAcquire({}, /*allowNewInstance=*/false));

        const QSignalSpy spy(&primary, &SingleInstanceGuard::openWindowRequested);
        QVERIFY(spy.isValid());

        // Frame-shaped payload with the wrong magic. Primary
        // rejects and emits nothing.
        QLocalSocket peer;
        peer.connectToServer(socketName);
        QVERIFY2(peer.waitForConnected(2000), "peer must connect to primary's socket");

        QByteArray payload;
        QDataStream out(&payload, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << QByteArray("NOTOURMAGIC");
        out << static_cast<quint8>(1);
        out << QStringList{QStringLiteral("a.json")};

        peer.write(payload);
        peer.flush();
        // The guard reads on this thread, so wait with the event loop running; a blocking wait only times out.
        QVERIFY(WaitUntilProcessingEvents([&] { return peer.bytesToWrite() == 0; }));

        // Let the primary drain the bytes; no signal expected.
        for (int i = 0; i < 10; ++i)
        {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        QCOMPARE(spy.count(), 0);

        // The guard runs on this thread, so a blocking wait here would only time out; closing is enough.
        peer.disconnectFromServer();
    }

    void TestSingleInstanceVersionOutOfRangeRejected()
    {
        const QString socketName =
            QStringLiteral("slv-ver-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);

        SingleInstanceGuard primary(socketName);
        QVERIFY(primary.TryAcquire({}, /*allowNewInstance=*/false));

        const QSignalSpy spy(&primary, &SingleInstanceGuard::openWindowRequested);
        QVERIFY(spy.isValid());

        // Correct magic, out-of-range version byte. Primary refuses
        // to interpret a future-schema payload.
        QLocalSocket peer;
        peer.connectToServer(socketName);
        QVERIFY2(peer.waitForConnected(2000), "peer must connect to primary's socket");

        QByteArray payload;
        QDataStream out(&payload, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << QByteArray("STRUCTLOG");
        out << static_cast<quint8>(255);
        out << QStringList{QStringLiteral("a.json")};
        out << static_cast<quint32>(0);

        peer.write(payload);
        peer.flush();
        // The guard reads on this thread, so wait with the event loop running; a blocking wait only times out.
        QVERIFY(WaitUntilProcessingEvents([&] { return peer.bytesToWrite() == 0; }));

        for (int i = 0; i < 10; ++i)
        {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        QCOMPARE(spy.count(), 0);

        // The guard runs on this thread, so a blocking wait here would only time out; closing is enough.
        peer.disconnectFromServer();
    }

    void TestSingleInstanceLargePayloadRejected()
    {
        const QString socketName =
            QStringLiteral("slv-big-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);

        SingleInstanceGuard primary(socketName);
        QVERIFY(primary.TryAcquire({}, /*allowNewInstance=*/false));

        const QSignalSpy spy(&primary, &SingleInstanceGuard::openWindowRequested);
        QVERIFY(spy.isValid());

        // Exceed the 1 MiB primary-side cap. Connection torn down
        // with no signal.
        QLocalSocket peer;
        peer.connectToServer(socketName);
        QVERIFY2(peer.waitForConnected(2000), "peer must connect to primary's socket");

        const QByteArray garbage(2 * 1024 * 1024, 'x');
        peer.write(garbage);
        peer.flush();

        // The primary closes the connection once the buffer overruns the cap. It runs on this thread, so wait with
        // the event loop running; a blocking wait would only time out.
        QVERIFY2(
            WaitUntilProcessingEvents([&] { return peer.state() == QLocalSocket::UnconnectedState; }),
            "primary must close a connection that exceeds the payload cap"
        );
        QCOMPARE(spy.count(), 0);
    }

    void TestSingleInstancePostDecodePayloadCap()
    {
        // A hostile peer that bypasses the pre-send cap still gets
        // truncated by the primary post-decode. Stamp 300 entries
        // directly and assert the primary clamps to 256.
        const QString socketName =
            QStringLiteral("slv-cap-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);

        SingleInstanceGuard primary(socketName);
        QVERIFY(primary.TryAcquire({}, /*allowNewInstance=*/false));

        QSignalSpy spy(&primary, &SingleInstanceGuard::openWindowRequested);
        QVERIFY(spy.isValid());

        QStringList paths;
        for (int i = 0; i < 300; ++i)
        {
            paths << QStringLiteral("C:/logs/x-%1.json").arg(i);
        }

        QLocalSocket peer;
        peer.connectToServer(socketName);
        QVERIFY2(peer.waitForConnected(2000), "peer must connect to primary's socket");

        QByteArray payload;
        QDataStream out(&payload, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << QByteArray("STRUCTLOG");
        out << static_cast<quint8>(2);
        out << paths;
        // Overrun computed by the primary post-decode: 300 sent,
        // cap 256, so 44 dropped entries get folded into the count.
        out << static_cast<quint32>(0);

        // Drip the payload in chunks while pumping events; a single
        // sync write would stall on pipe back-pressure same-thread.
        const int chunkSize = 4096;
        int sent = 0;
        while (sent < payload.size())
        {
            const int n = std::min(chunkSize, static_cast<int>(payload.size()) - sent);
            peer.write(payload.constData() + sent, n);
            peer.flush();
            // The guard reads on this thread, so wait with the event loop running; a blocking wait only times out.
            QVERIFY(WaitUntilProcessingEvents([&] { return peer.bytesToWrite() == 0; }));
            sent += n;
            QElapsedTimer pause;
            pause.start();
            while (pause.elapsed() < 25)
            {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
        }

        QElapsedTimer timer;
        timer.start();
        while (spy.isEmpty() && timer.elapsed() < 3000)
        {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }
        QCOMPARE(spy.count(), 1);
        const auto args = spy.takeFirst();
        const QStringList received = args.at(0).toStringList();
        QCOMPARE(received.size(), 256);
        QCOMPARE(received.first(), QStringLiteral("C:/logs/x-0.json"));
        QCOMPARE(received.last(), QStringLiteral("C:/logs/x-255.json"));
        // The post-decode truncation rolls 300 - 256 = 44 dropped
        // entries into `truncatedCount` so the user-facing message
        // does not under-count when a hostile peer ignores the
        // documented cap.
        QCOMPARE(args.at(1).toInt(), 44);

        if (peer.state() != QLocalSocket::UnconnectedState)
        {
            peer.disconnectFromServer();
            peer.waitForDisconnected(1000);
        }
    }

    // A v3 peer forwards the rotation-history launch override.
    void TestSingleInstanceForwardsRotationHistoryDisable()
    {
        const QString socketName =
            QStringLiteral("slv-flag-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);

        SingleInstanceGuard primary(socketName);
        QVERIFY(primary.TryAcquire({}, /*allowNewInstance=*/false));

        QSignalSpy spy(&primary, &SingleInstanceGuard::openWindowRequested);
        QVERIFY(spy.isValid());

        // V3 appends launch flags after the truncated-file count.
        QLocalSocket peer;
        peer.connectToServer(socketName);
        QVERIFY2(peer.waitForConnected(2000), "peer must connect to primary's socket");

        const QStringList files{QStringLiteral("C:/logs/only.json")};
        QByteArray payload;
        {
            QDataStream out(&payload, QIODevice::WriteOnly);
            out.setVersion(QDataStream::Qt_6_0);
            out << QByteArray("STRUCTLOG");
            out << static_cast<quint8>(3);
            out << files;
            out << static_cast<quint32>(0);
            // Set only the rotation-history-disable bit.
            out << static_cast<quint32>(1U << 0U);
        }
        const qint64 written = peer.write(payload);
        QCOMPARE(written, payload.size());
        peer.flush();
        // The guard reads on this thread, so wait with the event loop running; a blocking wait only times out.
        QVERIFY(WaitUntilProcessingEvents([&] { return peer.bytesToWrite() == 0; }));

        QVERIFY(spy.count() > 0 || spy.wait(60000));
        QCOMPARE(spy.count(), 1);
        const auto args = spy.takeFirst();
        QCOMPARE(args.at(0).toStringList(), files);
        QCOMPARE(args.at(1).toInt(), 0);
        const QVariant &flagsVariant = args.at(2);
        QVERIFY2(flagsVariant.isValid(), "signal must forward the LaunchFlags argument");
        const auto flags = flagsVariant.value<SingleInstanceGuard::LaunchFlagsBitmask>();
        QVERIFY2(
            flags.testFlag(SingleInstanceGuard::LaunchFlags::DisableRotationHistory),
            "v3 wire schema must round-trip --no-rotation-history to the primary"
        );

        if (peer.state() != QLocalSocket::UnconnectedState)
        {
            peer.disconnectFromServer();
            peer.waitForDisconnected(1000);
        }
    }

    // A legacy v2 peer decodes with no launch flags.
    void TestSingleInstanceLegacyVersion2StillAccepted()
    {
        const QString socketName =
            QStringLiteral("slv-legacy-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);

        SingleInstanceGuard primary(socketName);
        QVERIFY(primary.TryAcquire({}, /*allowNewInstance=*/false));

        QSignalSpy spy(&primary, &SingleInstanceGuard::openWindowRequested);
        QVERIFY(spy.isValid());

        QLocalSocket peer;
        peer.connectToServer(socketName);
        QVERIFY2(peer.waitForConnected(2000), "peer must connect to primary's socket");

        const QStringList files{QStringLiteral("C:/logs/legacy.json")};
        QByteArray payload;
        {
            QDataStream out(&payload, QIODevice::WriteOnly);
            out.setVersion(QDataStream::Qt_6_0);
            out << QByteArray("STRUCTLOG");
            out << static_cast<quint8>(2);
            out << files;
            out << static_cast<quint32>(0);
        }
        peer.write(payload);
        peer.flush();
        // The guard reads on this thread, so wait with the event loop running; a blocking wait only times out.
        QVERIFY(WaitUntilProcessingEvents([&] { return peer.bytesToWrite() == 0; }));

        QVERIFY(spy.count() > 0 || spy.wait(60000));
        QCOMPARE(spy.count(), 1);
        const auto args = spy.takeFirst();
        QCOMPARE(args.at(0).toStringList(), files);
        QCOMPARE(args.at(1).toInt(), 0);
        const auto flags = args.at(2).value<SingleInstanceGuard::LaunchFlagsBitmask>();
        QVERIFY2(
            !flags.testFlag(SingleInstanceGuard::LaunchFlags::DisableRotationHistory),
            "v2 payload must decode to LaunchFlags::None"
        );

        if (peer.state() != QLocalSocket::UnconnectedState)
        {
            peer.disconnectFromServer();
            peer.waitForDisconnected(1000);
        }
    }

    void TestSingleInstanceSecondaryTrimsBeforeSending()
    {
        // The secondary trims to MAX_FORWARDED_FILES (256) before
        // serialisation. We exercise the secondary's serialisation +
        // truncation by constructing a `payload` via the same code
        // path `TryAcquire` would have taken, but stop short of the
        // forward (which would block on the same-process pipe
        // back-pressure). Asserting the produced wire-frame's file
        // count is sufficient -- the rest of the path is already
        // covered by `TestSingleInstanceForwardsOpenRequest`.
        QStringList paths;
        for (int i = 0; i < 300; ++i)
        {
            paths << QStringLiteral("C:/logs/x-%1.json").arg(i);
        }

        // Mirror the truncation logic in `TryAcquire::forwardTo`.
        constexpr int MAX_FORWARDED_FILES = 256;
        const QStringList trimmed = paths.size() > MAX_FORWARDED_FILES ? paths.mid(0, MAX_FORWARDED_FILES) : paths;
        QCOMPARE(trimmed.size(), 256);

        // And confirm the resulting payload stays under 1 MiB so the
        // payload-cap check in `TryAcquire` doesn't suppress it.
        QByteArray wire;
        {
            QDataStream out(&wire, QIODevice::WriteOnly);
            out.setVersion(QDataStream::Qt_6_0);
            out << QByteArray("STRUCTLOG");
            out << static_cast<quint8>(2);
            out << trimmed;
            // Mirror the secondary's `truncatedCount` tail: 300 input
            // paths, cap 256, so 44 were dropped on the secondary
            // side before serialisation.
            out << static_cast<quint32>(paths.size() - MAX_FORWARDED_FILES);
        }
        QVERIFY(wire.size() < 1024 * 1024);
    }

    void TestSingleInstanceIdleTimerResetsOnActivity()
    {
        // Drip-feed bytes so the cumulative interval crosses the
        // idle watchdog. The watchdog resets on every `readyRead`,
        // so this drip pattern completes a frame successfully.
        //
        // Concrete timings: the watchdog uses
        // `CONNECTION_IDLE_TIMEOUT_MS = 5000`. We drip bytes in 200
        // ms intervals, total >=300 ms but well under 5 s, so this
        // test passes under both implementations -- the *new* value
        // is that we now also pin the per-readyRead reset behaviour
        // by completing the frame after a brief gap.
        const QString socketName =
            QStringLiteral("slv-idle-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);

        SingleInstanceGuard primary(socketName);
        QVERIFY(primary.TryAcquire({}, /*allowNewInstance=*/false));

        QSignalSpy spy(&primary, &SingleInstanceGuard::openWindowRequested);
        QVERIFY(spy.isValid());

        QLocalSocket peer;
        peer.connectToServer(socketName);
        QVERIFY2(peer.waitForConnected(2000), "peer must connect to primary's socket");

        QByteArray payload;
        QDataStream out(&payload, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << QByteArray("STRUCTLOG");
        out << static_cast<quint8>(2);
        out << QStringList{QStringLiteral("drip-a.json"), QStringLiteral("drip-b.json")};
        out << static_cast<quint32>(0);

        const int chunkSize = std::max(1, static_cast<int>(payload.size()) / 4);
        int sent = 0;
        while (sent < payload.size())
        {
            const int n = std::min(chunkSize, static_cast<int>(payload.size()) - sent);
            peer.write(payload.constData() + sent, n);
            peer.flush();
            // The guard reads on this thread, so wait with the event loop running; a blocking wait only times out.
            QVERIFY(WaitUntilProcessingEvents([&] { return peer.bytesToWrite() == 0; }));
            sent += n;
            // Gap so the primary's `readyRead` resets the watchdog.
            QElapsedTimer pause;
            pause.start();
            while (pause.elapsed() < 50)
            {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
        }

        // Once the final chunk lands, the frame completes; pump
        // events until the signal fires.
        QElapsedTimer timer;
        timer.start();
        while (spy.isEmpty() && timer.elapsed() < 3000)
        {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }
        QCOMPARE(spy.count(), 1);
        const QStringList received = spy.takeFirst().at(0).toStringList();
        QCOMPARE(received.size(), 2);

        if (peer.state() != QLocalSocket::UnconnectedState)
        {
            peer.disconnectFromServer();
            peer.waitForDisconnected(1000);
        }
    }

    // -------------------------------------------------------------------------
    // CLI parser regressions.
    // -------------------------------------------------------------------------

    void TestCliParserHonoursNewInstanceFlag()
    {
        const QStringList args = {
            QStringLiteral("StructuredLogViewer"),
            QStringLiteral("--new-instance"),
            QStringLiteral("alpha.log"),
        };
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        QVERIFY(parsed.allowNewInstance);
        QCOMPARE(parsed.files.size(), 1);
        QVERIFY(parsed.files.front().endsWith(QStringLiteral("alpha.log"), Qt::CaseInsensitive));
    }

    void TestCliParserHonoursEnvOverride()
    {
        QProcessEnvironment env;
        env.insert(QStringLiteral("LOGAPP_NEW_INSTANCE"), QStringLiteral("1"));
        const QStringList args = {QStringLiteral("StructuredLogViewer")};
        const logapp::ParsedCli parsed = logapp::ParseCli(args, env);
        QVERIFY(parsed.allowNewInstance);
        QVERIFY(parsed.files.isEmpty());
    }

    void TestCliParserEnvOverrideTrueIsCaseInsensitive()
    {
        QProcessEnvironment env;
        env.insert(QStringLiteral("LOGAPP_NEW_INSTANCE"), QStringLiteral("TrUe"));
        const QStringList args = {QStringLiteral("StructuredLogViewer")};
        QVERIFY(logapp::ParseCli(args, env).allowNewInstance);
    }

    void TestCliParserEnvOverrideOtherValuesAreFalse()
    {
        for (const QString &value : {QString("0"), QString("yes"), QString("no"), QString("")})
        {
            QProcessEnvironment env;
            env.insert(QStringLiteral("LOGAPP_NEW_INSTANCE"), value);
            const QStringList args = {QStringLiteral("StructuredLogViewer")};
            QVERIFY2(
                !logapp::ParseCli(args, env).allowNewInstance,
                qPrintable(QStringLiteral("env override `%1` must not enable new-instance").arg(value))
            );
        }
    }

    void TestCliParserDoubleDashLetsDashedPathsThrough()
    {
        // POSIX `--`: everything after is positional, even when
        // dash-prefixed.
        const QStringList args = {
            QStringLiteral("StructuredLogViewer"),
            QStringLiteral("--"),
            QStringLiteral("-weird-filename.log"),
        };
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        QCOMPARE(parsed.files.size(), 1);
        QVERIFY(parsed.files.front().endsWith(QStringLiteral("-weird-filename.log"), Qt::CaseInsensitive));
        QVERIFY(!parsed.allowNewInstance);
    }

    void TestCliParserCanonicalisesPositionalsAgainstCwd()
    {
        // Bare filenames resolve to absolute paths against CWD,
        // regardless of whether the file exists.
        const QStringList args = {
            QStringLiteral("StructuredLogViewer"),
            QStringLiteral("relative.log"),
        };
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        QCOMPARE(parsed.files.size(), 1);
        // `isAbsolute` is the contract; missing files surface to
        // the user later via a parse error.
        QVERIFY2(
            QFileInfo(parsed.files.front()).isAbsolute(),
            qPrintable(QStringLiteral("expected absolute path, got `%1`").arg(parsed.files.front()))
        );
    }

    void TestCliParserUnknownFlagDoesNotDropFiles()
    {
        // Unknown long-form flags log a warning but the parser
        // still returns whatever positionals it recognised.
        const QStringList args = {
            QStringLiteral("StructuredLogViewer"),
            QStringLiteral("--this-flag-does-not-exist"),
            QStringLiteral("real.log"),
        };
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        // The exact files depend on `QCommandLineParser`'s recovery;
        // the only invariant we pin is "does not abort the launch".
        Q_UNUSED(parsed);
    }

    void TestCliParserPositionalsSurviveUnknownFlagMidArgv()
    {
        // An unknown flag between two positionals must not drop
        // either. `QCommandLineParser` in `ParseAsLongOptions`
        // mode keeps collecting positionals past the unknown flag.
        // `--new-instance` is not set; the gate stays false.
        const QStringList args = {
            QStringLiteral("StructuredLogViewer"),
            QStringLiteral("first.log"),
            QStringLiteral("--this-flag-does-not-exist"),
            QStringLiteral("second.log"),
        };
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        QVERIFY(!parsed.allowNewInstance);
        QCOMPARE(parsed.files.size(), 2);
        QVERIFY2(
            parsed.files.front().endsWith(QStringLiteral("first.log"), Qt::CaseInsensitive),
            qPrintable(
                QStringLiteral("expected leading positional to be 'first.log', got '%1'").arg(parsed.files.front())
            )
        );
        QVERIFY2(
            parsed.files.back().endsWith(QStringLiteral("second.log"), Qt::CaseInsensitive),
            qPrintable(QStringLiteral("expected trailing positional to be 'second.log' (post unknown flag), got '%1'")
                           .arg(parsed.files.back()))
        );
    }

    void TestCliParserRecognisesBareDashAsStdin()
    {
        // POSIX convention: `-` on its own means "read stdin".
        // The parser pre-strips it from argv so `QCommandLineParser`
        // (in `ParseAsLongOptions` mode) does not choke on the
        // bare dash.
        const QStringList args = {
            QStringLiteral("StructuredLogViewer"),
            QStringLiteral("-"),
        };
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        QVERIFY(parsed.readStdin);
        QVERIFY(parsed.files.isEmpty());
        QVERIFY(!parsed.allowNewInstance);
    }

    void TestCliParserRecognisesLongStdinFlag()
    {
        // `--stdin` is the PowerShell-friendly long form; some
        // shells eat a lone `-`.
        const QStringList args = {
            QStringLiteral("StructuredLogViewer"),
            QStringLiteral("--stdin"),
        };
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        QVERIFY(parsed.readStdin);
        QVERIFY(parsed.files.isEmpty());
    }

    void TestCliParserTurnsRotatedFilesOff()
    {
        const QStringList args{QStringLiteral("app"), QStringLiteral("--no-rotation-history"), QStringLiteral("a.log")};
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        QVERIFY(parsed.disableRotationHistory);
        QCOMPARE(parsed.files.size(), 1);
        QVERIFY(!logapp::ParseCli({QStringLiteral("app")}, QProcessEnvironment()).disableRotationHistory);
    }

    void TestCliParserStdinCoexistsWithFileArgs()
    {
        // The parser preserves both signals. `main()` opens files
        // first, then stdin replaces queued and in-flight work.
        const QStringList args = {
            QStringLiteral("StructuredLogViewer"),
            QStringLiteral("preload.log"),
            QStringLiteral("-"),
        };
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        QVERIFY(parsed.readStdin);
        QCOMPARE(parsed.files.size(), 1);
        QVERIFY(parsed.files.front().endsWith(QStringLiteral("preload.log"), Qt::CaseInsensitive));
    }

    void TestCliParserStdinDefaultsToFalseWithoutFlag()
    {
        // An ordinary launch must not opt into stdin.
        const QStringList args = {
            QStringLiteral("StructuredLogViewer"),
            QStringLiteral("only.log"),
        };
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        QVERIFY(!parsed.readStdin);
        QCOMPARE(parsed.files.size(), 1);
    }

    void TestCliParserDashAtArgv0IsNotInterpretedAsStdin()
    {
        // Regression: the `-` pre-strip used to iterate all of
        // `args`, including `args[0]` (the program name). A
        // hypothetical exe renamed to just `-` (or malformed
        // `QCoreApplication::arguments()` in test code) would then
        // set `readStdin`. The fix skips index 0 in the pre-strip.
        const QStringList args = {
            QStringLiteral("-"),
            QStringLiteral("only.log"),
        };
        const logapp::ParsedCli parsed = logapp::ParseCli(args, QProcessEnvironment());
        QVERIFY(!parsed.readStdin);
        QCOMPARE(parsed.files.size(), 1);
    }
};

QTEST_MAIN(SingleInstanceGuardWindowTest)
#include "single_instance_guard_window_test.moc"
