#include "apptest_support.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "fake_source.hpp"
#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "views/find_record_widget.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/stdin_bytes_producer.hpp>
#include <loglib/input/tailing_bytes_producer.hpp>
#include <loglib/input/tcp_server_producer.hpp>
#include <loglib/input/udp_server_producer.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>

#include <test_common/network_log_client.hpp>
#include <test_common/pipe.hpp>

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
#include <QLocalSocket>
#include <QLockFile>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QScrollBar>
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
#include <QThreadPool>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUuid>
#include <QVariant>
#include <QWheelEvent>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class RotationActionsWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // End-to-end Stream Mode smoke test against a temp file tailed by
    // `TailingBytesProducer`. Mirrors `MainWindow::OpenLogStream`'s
    // flow but stays self-contained. Covers pre-fill, live append,
    // pause-freezes-view-with-buffer-keeps-growing, and resume-drains.
    // Retention cap is high (1000) so FIFO eviction stays inactive
    // here — the dedicated `testRetentionCap*` tests cover that.
    static void TestStreamModeOpensTailFileAndAppends()
    {
        const TempLiveTailFile fixture;

        // Pre-fill: 100 lines on disk before the source opens.
        {
            std::string blob;
            for (int i = 0; i < 100; ++i)
            {
                blob += "{\"i\":" + std::to_string(i + 1) + ",\"phase\":\"prefill\"}\n";
            }
            fixture.Append(blob);
        }

        LogModel model(Services().theme);
        const QSignalSpy lineCountSpy(&model, &LogModel::lineCountChanged);
        QVERIFY(lineCountSpy.isValid());
        const QSignalSpy finishedSpy(&model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        model.SetRetentionCap(1000);

        // Use a fast poll cadence on the source so the test wall-clock stays
        // small; the production default is 250 ms which would push the test
        // budget over a CI runner's timeout for marginal benefit here.
        loglib::TailingBytesProducer::Options sourceOptions;
        sourceOptions.disableNativeWatcher = true; // poll-only for determinism
        sourceOptions.pollInterval = std::chrono::milliseconds(25);
        sourceOptions.rotationDebounce = std::chrono::milliseconds(250);

        const std::filesystem::path filePath(fixture.Path().toStdString());
        auto source = std::make_unique<loglib::TailingBytesProducer>(filePath, /*retentionLines=*/1000, sourceOptions);
        auto streamSource = std::make_unique<loglib::StreamLineSource>(filePath);

        const loglib::ParserOptions options;
        // Don't pass a configuration; the auto-promote heuristics aren't the
        // focus of this test. The model's `BeginStreaming(StreamLineSource)`
        // overrides `options.stopToken` with the sink's freshly-armed token.
        const loglib::StopToken stopToken = model.BeginStreaming(std::move(source), std::move(streamSource), options);
        Q_UNUSED(stopToken);

        QVERIFY(model.IsStreamingActive());
        QVERIFY2(WaitForLineCount(model, 100, std::chrono::seconds(5)), "pre-fill must arrive within 5 s");
        QCOMPARE(model.rowCount(), 100);

        // Append 50 more lines while the stream is running.
        {
            std::string blob;
            for (int i = 0; i < 50; ++i)
            {
                blob += "{\"i\":" + std::to_string(101 + i) + ",\"phase\":\"running\"}\n";
            }
            fixture.Append(blob);
        }
        QVERIFY2(WaitForLineCount(model, 150, std::chrono::seconds(5)), "running-phase appends must arrive within 5 s");
        QCOMPARE(model.rowCount(), 150);

        // Pause: visible model freezes; subsequent appends land in the
        // paused buffer.
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);
        sink->Pause();
        QVERIFY(sink->IsPaused());

        {
            std::string blob;
            for (int i = 0; i < 50; ++i)
            {
                blob += "{\"i\":" + std::to_string(151 + i) + ",\"phase\":\"paused\"}\n";
            }
            fixture.Append(blob);
        }

        // Wait for the worker to drain the appended bytes into the paused
        // buffer. We can't `WaitForLineCount` here because visible row
        // count must stay frozen at 150 — the buffer is the side channel.
        // Drain Qt events too in case any lambdas slip through (they
        // shouldn't while paused).
        QVERIFY2(
            WaitUntilProcessingEvents([&] { return sink->PausedLineCount() >= 50; }),
            "the worker must drain the appended lines into the paused buffer"
        );
        QCOMPARE(model.rowCount(), 150);
        QCOMPARE(static_cast<int>(sink->PausedLineCount()), 50);

        // Resume coalesces the paused buffer into a single batch and posts
        // it once. The post-Resume row count is the cap-bounded sum.
        sink->Resume();
        QVERIFY(!sink->IsPaused());
        QVERIFY2(
            WaitForLineCount(model, 200, std::chrono::seconds(5)), "Resume must coalesce paused buffer within 5 s"
        );
        QCOMPARE(model.rowCount(), 200);
        QCOMPARE(static_cast<int>(sink->PausedLineCount()), 0);

        // Tear down cleanly. `Reset()` drives the teardown
        // sequence (Source::Stop -> sink::RequestStop -> watcher join ->
        // DropPendingBatches) so the test exits without dangling threads.
        model.Reset();
        QCoreApplication::processEvents();

        QVERIFY(!model.IsStreamingActive());
        QCOMPARE(model.rowCount(), 0);
    }

    // End-to-end smoke test for the UDP network-stream open path.
    // Mirrors `testStreamModeOpensTailFileAndAppends` but the byte
    // producer is a `UdpServerProducer` driven by a synchronous
    // `UdpLogClient` from `test_common`. We do not pop the
    // `NetworkStreamDialog` (modal -> would hang offscreen QPA);
    // instead we wire the producer directly into the model the same
    // way `MainWindow::OpenNetworkStream` does.
    static void TestStreamModeOpensUdpProducer()
    {
        loglib::UdpServerProducer::Options opts;
        opts.bindAddress = "127.0.0.1"; // ephemeral port
        auto producer = std::make_unique<loglib::UdpServerProducer>(opts);
        const uint16_t port = producer->BoundPort();
        QVERIFY(port != 0);
        const std::string display = producer->DisplayName();

        LogModel model(Services().theme);
        const QSignalSpy lineCountSpy(&model, &LogModel::lineCountChanged);
        QVERIFY(lineCountSpy.isValid());
        model.SetRetentionCap(1000);

        auto streamSource = std::make_unique<loglib::StreamLineSource>(std::filesystem::path(display));
        const loglib::ParserOptions options;
        Q_UNUSED(model.BeginStreaming(std::move(producer), std::move(streamSource), options));

        QVERIFY(model.IsStreamingActive());

        // Send 10 datagrams. Each lands as one line in the parser.
        test_common::UdpLogClient client("127.0.0.1", port);
        for (int i = 0; i < 10; ++i)
        {
            client.Send("{\"i\":" + std::to_string(i + 1) + R"(,"phase":"udp"})");
        }

        QVERIFY2(WaitForLineCount(model, 10, std::chrono::seconds(5)), "10 UDP lines must arrive within 5 s");
        QCOMPARE(model.rowCount(), 10);

        model.Reset();
        QCoreApplication::processEvents();
        QVERIFY(!model.IsStreamingActive());
    }

    // End-to-end smoke test for the TCP network-stream open path.
    // Single client, plaintext (TLS coverage lives in the lib-tree
    // `test_tcp_server_producer_tls.cpp` so the apptest does not need
    // to build OpenSSL into its link line when LOGLIB_NETWORK_TLS is
    // off on a developer build).
    static void TestStreamModeOpensTcpProducer()
    {
        loglib::TcpServerProducer::Options opts;
        opts.bindAddress = "127.0.0.1"; // ephemeral port
        auto producer = std::make_unique<loglib::TcpServerProducer>(opts);
        const uint16_t port = producer->BoundPort();
        QVERIFY(port != 0);
        const std::string display = producer->DisplayName();
        QVERIFY(display.starts_with("tcp://127.0.0.1:"));

        LogModel model(Services().theme);
        const QSignalSpy lineCountSpy(&model, &LogModel::lineCountChanged);
        QVERIFY(lineCountSpy.isValid());
        model.SetRetentionCap(1000);

        auto streamSource = std::make_unique<loglib::StreamLineSource>(std::filesystem::path(display));
        const loglib::ParserOptions options;
        Q_UNUSED(model.BeginStreaming(std::move(producer), std::move(streamSource), options));

        QVERIFY(model.IsStreamingActive());

        test_common::TcpLogClient client("127.0.0.1", port);
        for (int i = 0; i < 10; ++i)
        {
            client.Send("{\"i\":" + std::to_string(i + 1) + R"(,"phase":"tcp"})");
        }

        QVERIFY2(WaitForLineCount(model, 10, std::chrono::seconds(5)), "10 TCP lines must arrive within 5 s");
        QCOMPARE(model.rowCount(), 10);

        client.Close();
        model.Reset();
        QCoreApplication::processEvents();
        QVERIFY(!model.IsStreamingActive());
    }

    // Opening a primary prepends every sibling in oldest-first order.
    void TestOpenFilesExpandsRotationSiblings()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const QString olderPath = dir.filePath(QStringLiteral("app.log.2"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"primary-0"})"
            "\n"
            R"({"msg":"primary-1"})"
            "\n"
        );
        write(
            oldPath,
            R"({"msg":"gen1-0"})"
            "\n"
        );
        write(
            olderPath,
            R"({"msg":"gen2-0"})"
            "\n"
            R"({"msg":"gen2-1"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        // The mixed dispatcher is required to exercise expansion.
        (void)mWindow->Opener()->Open({primaryPath});
        while (finishedSpy.count() < 3)
        {
            QVERIFY2(finishedSpy.wait(60000), "three per-file streamingFinished emits expected");
        }
        QCoreApplication::processEvents();

        QCOMPARE(model->rowCount(), 5);
    }

    // A caller-listed rotation family is normalized to oldest-first order.
    void TestMultiFileDropSmartSortsRotationFamily()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const QString olderPath = dir.filePath(QStringLiteral("app.log.2"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            oldPath,
            R"({"msg":"g1"})"
            "\n"
        );
        write(
            olderPath,
            R"({"msg":"g2"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        // The mixed dispatcher is required to exercise expansion.
        (void)mWindow->Opener()->Open({oldPath, primaryPath, olderPath});
        while (finishedSpy.count() < 3)
        {
            QVERIFY2(finishedSpy.wait(60000), "three per-file streamingFinished emits expected");
        }
        QCoreApplication::processEvents();

        QCOMPARE(model->rowCount(), 3);

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString sessionPath = savedDir.filePath(QStringLiteral("rotation-sorted.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);

        const loglib::LogConfiguration probe = loglib::LoadConfiguration(sessionPath.toStdString());
        QVERIFY(probe.source.has_value());
        const auto &locators = probe.source->locators;
        QCOMPARE(locators.size(), static_cast<std::size_t>(3));
        QCOMPARE(QString::fromStdString(locators[0].path), logapp::CanonicalDisplayPath(olderPath));
        QCOMPARE(QString::fromStdString(locators[1].path), logapp::CanonicalDisplayPath(oldPath));
        QCOMPARE(QString::fromStdString(locators[2].path), logapp::CanonicalDisplayPath(primaryPath));
    }

    // The sibling toast names the expanded family, not the last input.
    void TestSiblingToastAnchorsOnExpandedFamilyPrimary()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString appPrimary = dir.filePath(QStringLiteral("app.log"));
        const QString appOlder = dir.filePath(QStringLiteral("app.log.1"));
        // Keep an unrelated primary last to distinguish the toast anchor.
        const QString otherPrimary = dir.filePath(QStringLiteral("other.log"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            appPrimary,
            R"({"msg":"a"})"
            "\n"
        );
        write(
            appOlder,
            R"({"msg":"a-old"})"
            "\n"
        );
        write(
            otherPrimary,
            R"({"msg":"o"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->statusBar()->clearMessage();
        (void)mWindow->Opener()->Open({appPrimary, otherPrimary});
        while (finishedSpy.count() < 3)
        {
            QVERIFY2(finishedSpy.wait(60000), "three per-file streamingFinished emits expected");
        }
        QCoreApplication::processEvents();

        const QString message = mWindow->statusBar()->currentMessage();
        QVERIFY2(
            message.contains(QStringLiteral("app.log")),
            qPrintable(QStringLiteral("toast must name the expanded family; got: '%1'").arg(message))
        );
        QVERIFY2(
            !message.contains(QStringLiteral("other.log")),
            qPrintable(QStringLiteral("toast must not name the unrelated caller input; got: '%1'").arg(message))
        );
    }

    // Caller-listed family members do not arm rotation-expansion Undo.
    void TestExpanderDoesNotArmUndoWhenCallerListedEverySibling()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            oldPath,
            R"({"msg":"g1"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->statusBar()->clearMessage();
        (void)mWindow->Opener()->Open({oldPath, primaryPath});
        while (finishedSpy.count() < 2)
        {
            QVERIFY2(finishedSpy.wait(60000), "two per-file streamingFinished emits expected");
        }
        QCoreApplication::processEvents();

        QCOMPARE(model->rowCount(), 2);
        QVERIFY2(
            !mWindow->Action("actionUndoRotationExpansion")->isEnabled(),
            "Undo must not arm when every 'sibling' was in the caller's own selection"
        );
        const QString message = mWindow->statusBar()->currentMessage();
        QVERIFY2(
            !message.contains(QStringLiteral("rotated companion")),
            qPrintable(QStringLiteral("no sibling toast expected; got: '%1'").arg(message))
        );
    }

    // The launch override suppresses sibling expansion.
    void TestRotationSiblingsOptOutViaLaunchOverride()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString olderPath = dir.filePath(QStringLiteral("app.log.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            olderPath,
            R"({"msg":"g1"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        (void)mWindow->Opener()->Open({primaryPath}, SessionOpener::Mode::NewTab, SessionLoader::RotatedHistory::Off);
        QVERIFY2(finishedSpy.wait(60000), "single-file open must finish");
        QCoreApplication::processEvents();

        QCOMPARE(model->rowCount(), 1);
    }

    // The option of one launch does not stay with the tab.
    void TestTheRotationOptionEndsWithItsFiles()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString olderPath = dir.filePath(QStringLiteral("app.log.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            olderPath,
            R"({"msg":"g1"})"
            "\n"
        );

        // The option ends with the files that it was given for.
        (void)mWindow->Opener()->Open({primaryPath}, SessionOpener::Mode::NewTab, SessionLoader::RotatedHistory::Off);
        QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 1, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!mWindow->ActiveSession()->Source().IsActive(), 60000);
        mWindow->ActiveSession()->Clear();

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        (void)mWindow->Opener()->Open({primaryPath});
        for (int i = 0; i < 2; ++i)
        {
            QVERIFY2(finishedSpy.wait(60000), "two per-file streamingFinished emits expected");
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 2);
    }

    // Menu changes mirror to the current source in both directions.
    void TestRotationHistoryMenuTogglePersistsOntoCurrentSource()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        (void)mWindow->Opener()->Open({primaryPath});
        QVERIFY2(finishedSpy.wait(60000), "single-file open must finish");
        QCoreApplication::processEvents();

        {
            const auto &source = mWindow->ActiveSession()->Source().Descriptor();
            QVERIFY(source.has_value());
            QVERIFY(source->followRotationSiblings);
        }

        mWindow->Trigger("actionAutoDetectRotationHistory");
        {
            const auto &source = mWindow->ActiveSession()->Source().Descriptor();
            QVERIFY(source.has_value());
            QVERIFY2(!source->followRotationSiblings, "menu toggle OFF must mirror onto the session source");
        }

        mWindow->Trigger("actionAutoDetectRotationHistory");
        {
            const auto &source = mWindow->ActiveSession()->Source().Descriptor();
            QVERIFY(source.has_value());
            QVERIFY2(source->followRotationSiblings, "menu toggle ON must re-enable the session-scope flag");
        }
    }

    // Windows and macOS match sibling names case-insensitively.
    // Keep the slot declared on Linux so moc still discovers it.
    void TestRotationSiblingsAreCaseInsensitiveOnWindowsAndMac()
    {
#if defined(_WIN32) || defined(__APPLE__)
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString upperPath = dir.filePath(QStringLiteral("App.LOG.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            upperPath,
            R"({"msg":"g1"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        (void)mWindow->Opener()->Open({primaryPath});
        for (int i = 0; i < 2; ++i)
        {
            QVERIFY2(finishedSpy.wait(60000), "two per-file streamingFinished emits expected");
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 2);
#else
        QSKIP("Case-insensitive sibling matching is Windows/macOS only.");
#endif
    }

    // Replace reopens ignore the outgoing session's deduplication keys.
    void TestReplaceReopenOfSameRotationFamilyStreamsAllFiles()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            oldPath,
            R"({"msg":"g1"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        (void)mWindow->Opener()->Open({primaryPath});
        for (int i = 0; i < 2; ++i)
        {
            QVERIFY2(finishedSpy.wait(60000), "two per-file streamingFinished emits expected");
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 2);
        {
            const auto &source = mWindow->ActiveSession()->Source().Descriptor();
            QVERIFY(source.has_value());
            QCOMPARE(source->locators.size(), static_cast<std::size_t>(2));
        }

        mWindow->ActiveSession()->Clear();
        finishedSpy.clear();
        (void)mWindow->Opener()->Open({primaryPath});
        for (int i = 0; i < 2; ++i)
        {
            QVERIFY2(finishedSpy.wait(60000), "opening the cleared tab again must stream both files");
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 2);
    }

    // Stopping a sibling-prefix drain still promotes the requested live tail.
    void TestSiblingPrefixLiveTailSurvivesStopMidDrain()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        // Keep the sibling drain active until StopAndKeepRows runs.
        QString bigContent;
        bigContent.reserve(200000 * 20);
        for (int i = 0; i < 200000; ++i)
        {
            bigContent += QStringLiteral(
                              R"({"msg":"g%1"})"
                              "\n"
            )
                              .arg(i);
        }
        write(oldPath, bigContent);

        const QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->ActiveSession()->Loader()->OpenLiveTail(primaryPath);

        QVERIFY(PumpUntilStreamingActive(model));
        QCOMPARE(mWindow->ActiveSession()->Source().State(), SourceState::Loading);
        QVERIFY(!mWindow->ActiveSession()->Loader()->WaitingFiles().isEmpty());

        model->StopAndKeepRows();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Source().State(), SourceState::Live);
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->WaitingFiles().isEmpty(),
            "pending live-tail slots must be consumed by the promotion"
        );
        const auto &source = mWindow->ActiveSession()->Source().Descriptor();
        QVERIFY(source.has_value());
        const std::string primaryKey = logapp::PathKeyOf(primaryPath);
        const bool sawPrimary = loglib::ContainsPathKey(*source, primaryKey);
        QVERIFY2(sawPrimary, "promoted live tail must append primary to the source locators");

        mWindow->Trigger("actionNewSession");
        QCoreApplication::processEvents();
    }

    // A queued sibling Success must promote only after Stop teardown unwinds.
    // Synchronous promotion is reentrant and lets teardown clobber the new tail.
    void TestSiblingPrefixLiveTailSurvivesStopAfterPreQueuedSuccess()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        // Keep parsing short enough to queue Success before Stop.
        write(
            oldPath,
            R"({"msg":"g1"})"
            "\n"
            R"({"msg":"g2"})"
            "\n"
            R"({"msg":"g3"})"
            "\n"
        );

        const QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->ActiveSession()->Loader()->OpenLiveTail(primaryPath);

        QVERIFY(PumpUntilStreamingActive(model));
        QCOMPARE(mWindow->ActiveSession()->Source().State(), SourceState::Loading);
        QVERIFY(!mWindow->ActiveSession()->Loader()->WaitingFiles().isEmpty());

        // Do not pump GUI events; worker completion must remain queued for Stop. The worker's completion is
        // only visible through the event queue this test must leave alone, so time is the only signal here. The
        // test passes whether or not the worker has finished, and the pause only lets it reach the queued state.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        model->StopAndKeepRows();
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Source().State(), SourceState::Live);
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->WaitingFiles().isEmpty(),
            "pending live-tail slots must be consumed by the deferred promotion"
        );
        QVERIFY2(
            model->IsStreamingActive(),
            "live-tail worker must remain active after teardown; a pre-fix reentrancy "
            "would have clobbered mStreamingActive via a spurious streamingFinished(Cancelled)"
        );

        const auto &source = mWindow->ActiveSession()->Source().Descriptor();
        QVERIFY(source.has_value());
        const std::string primaryKey = logapp::PathKeyOf(primaryPath);
        const bool sawPrimary = loglib::ContainsPathKey(*source, primaryKey);
        QVERIFY2(sawPrimary, "promoted live tail must append primary to the source locators");

        mWindow->Trigger("actionNewSession");
        QCoreApplication::processEvents();
    }

    // Rotation-expansion Undo restores every caller-listed path.
    void TestUndoRotationExpansionResurrectsMultiFileSelection()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const QString otherPath = dir.filePath(QStringLiteral("other.log"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            oldPath,
            R"({"msg":"g1"})"
            "\n"
        );
        write(
            otherPath,
            R"({"msg":"o"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        (void)mWindow->Opener()->Open({primaryPath, otherPath});
        for (int i = 0; i < 3; ++i)
        {
            QVERIFY2(finishedSpy.wait(60000), "three per-file streamingFinished emits expected");
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 3);

        const QStringList captured = mWindow->ActiveSession()->Loader()->FilesBeforeRotation();
        QCOMPARE(captured.size(), 2);
        QCOMPARE(captured[0], primaryPath);
        QCOMPARE(captured[1], otherPath);
        QVERIFY(mWindow->Action("actionUndoRotationExpansion")->isEnabled());

        finishedSpy.clear();
        mWindow->Trigger("actionUndoRotationExpansion");
        for (int i = 0; i < 2; ++i)
        {
            QVERIFY2(finishedSpy.wait(60000), "two per-file streamingFinished emits expected on undo");
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 2);

        const auto &source = mWindow->ActiveSession()->Source().Descriptor();
        QVERIFY(source.has_value());
        const std::string primaryKey = logapp::PathKeyOf(primaryPath);
        const std::string otherKey = logapp::PathKeyOf(otherPath);
        const std::string siblingKey = logapp::PathKeyOf(oldPath);
        const auto hasKey = [&source](const std::string &k) { return loglib::ContainsPathKey(*source, k); };
        QVERIFY2(hasKey(primaryKey), "undo must resurrect the app.log primary");
        QVERIFY2(hasKey(otherKey), "undo must resurrect the other.log primary");
        QVERIFY2(!hasKey(siblingKey), "undo must not re-attach the sibling this time");

        QVERIFY(mWindow->ActiveSession()->Loader()->FilesBeforeRotation().isEmpty());
        QVERIFY(!mWindow->Action("actionUndoRotationExpansion")->isEnabled());
    }

    // A tail that starts because its rotated file could not be opened disables the configuration UI too.
    void TestTailAfterAFailedRotatedFileDisablesConfigurationUi()
    {
        auto *tableView = mWindow->findChild<LogTableView *>();
        QVERIFY(tableView != nullptr);
        const QHeaderView *header = tableView->horizontalHeader();
        QVERIFY(header != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        WriteBinaryForTest(primaryPath, QByteArrayLiteral("{\"msg\":\"p\"}\n"));
        WriteBinaryForTest(dir.filePath(QStringLiteral("app.log.1")), QByteArrayLiteral("no known format\n"));

        QVERIFY2(header->sectionsMovable(), "precondition: header drag must be armed before the tail");

        mWindow->ActiveSession()->Loader()->OpenLiveTail(primaryPath);
        QTRY_COMPARE_WITH_TIMEOUT(mWindow->ActiveSession()->Source().State(), SourceState::Live, 60000);
        QCoreApplication::processEvents();

        QVERIFY2(!header->sectionsMovable(), "a live tail must disable header drag");

        mWindow->Trigger("actionNewSession");
        QCoreApplication::processEvents();
    }

    // Loading a configuration clears rotation Undo.
    void TestApplyLoadedConfigurationClearsRotationExpansionState()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString olderPath = dir.filePath(QStringLiteral("app.log.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            olderPath,
            R"({"msg":"g1"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        (void)mWindow->Opener()->Open({primaryPath});
        for (int i = 0; i < 2; ++i)
        {
            QVERIFY2(finishedSpy.wait(60000), "two per-file streamingFinished emits expected");
        }
        QCoreApplication::processEvents();
        QVERIFY(mWindow->Action("actionUndoRotationExpansion")->isEnabled());
        QCOMPARE(mWindow->ActiveSession()->Loader()->FilesBeforeRotation().size(), 1);

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString sessionPath = savedDir.filePath(QStringLiteral("saved.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);

        mWindow->UseConfiguration(sessionPath);
        QCoreApplication::processEvents();

        QVERIFY2(
            !mWindow->Action("actionUndoRotationExpansion")->isEnabled(),
            "loading a config must disable Undo Rotated History Expansion"
        );
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->FilesBeforeRotation().isEmpty(),
            "loading a config must clear the stored original-inputs list"
        );
    }

    // Explicitly selected siblings are not counted as auto-added.
    void TestExplicitlySelectedSiblingsAreNotCountedAsAutoAdded()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            oldPath,
            R"({"msg":"g1"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        (void)mWindow->Opener()->Open({primaryPath, oldPath});
        for (int i = 0; i < 2; ++i)
        {
            QVERIFY2(finishedSpy.wait(60000), "both hand-picked files must stream to completion");
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 2);

        QVERIFY2(
            !mWindow->Action("actionUndoRotationExpansion")->isEnabled(),
            "Undo action must stay disabled when nothing was auto-discovered"
        );
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->FilesBeforeRotation().isEmpty(),
            "originals list must stay empty when nothing was auto-discovered"
        );
    }

    // Sibling expansion round-trips non-ASCII paths without narrowing.
    void TestNonAsciiSiblingPathRoundTripsThroughExpansion()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Exercise non-ASCII parent and basename components.
        const QString subdir = dir.filePath(QStringLiteral(u"\u65e5\u5fd7")); // 日志
        std::error_code createEc;
        // Avoid a filesystem exception aborting later QtTest slots.
        std::filesystem::create_directory(logapp::QStringToFsPath(subdir), createEc);
        if (createEc)
        {
            QSKIP("could not create non-ASCII subdirectory under QTemporaryDir");
        }
        const QString primaryPath =
            subdir + QLatin1Char('/') + QStringLiteral(u"\u041f\u0440\u0438\u043c\u0435\u0440.log"); // Пример.log
        const QString oldPath = primaryPath + QStringLiteral(".1");
        const auto write = [](const QString &p, const QString &content) -> bool {
            // The filesystem-path overload preserves wide paths on Windows.
            std::ofstream stream(logapp::QStringToFsPath(p), std::ios::binary);
            if (!stream.is_open())
            {
                return false;
            }
            stream << content.toStdString();
            return static_cast<bool>(stream);
        };
        if (!write(
                primaryPath,
                R"({"msg":"p"})"
                "\n"
            ) ||
            !write(
                oldPath,
                R"({"msg":"g1"})"
                "\n"
            ))
        {
            QSKIP("could not write non-ASCII log fixtures under QTemporaryDir");
        }

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        // Static Replace exercises both expansion and queue reopening.
        (void)mWindow->Opener()->Open({primaryPath});
        for (int i = 0; i < 2; ++i)
        {
            QVERIFY2(
                finishedSpy.wait(60000),
                "primary + auto-detected sibling must both stream (round-trip must not mangle non-ASCII)"
            );
        }
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 2);
        QVERIFY2(
            mWindow->Action("actionUndoRotationExpansion")->isEnabled(),
            "the sibling really was auto-discovered -- Undo affordance must arm"
        );
    }

    // Config-then-log opens ignore locator keys loaded from the config.
    void TestConfigThenLogsIgnoresStaleLocatorDedup()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"row-A"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        (void)mWindow->Opener()->Open({primaryPath});
        QVERIFY2(finishedSpy.wait(60000), "primary must stream to completion");
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 1);

        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString sessionPath = savedDir.filePath(QStringLiteral("saved.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);

        mWindow->Trigger("actionNewSession");
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), 0);
        QVERIFY(!mWindow->ActiveSession()->Source().Descriptor().has_value());

        finishedSpy.clear();
        const SessionOpener::Outcome outcome = mWindow->Opener()->Open({sessionPath, primaryPath});
        QCOMPARE(outcome, SessionOpener::Outcome::AppliedConfigurationToLogs);
        QVERIFY2(finishedSpy.wait(60000), "post-config log must stream to completion");
        QCoreApplication::processEvents();

        QVERIFY2(
            model->rowCount() >= 1,
            qPrintable(QStringLiteral(
                           "post-config `app.log` open produced %1 rows -- "
                           "stale locator keys must not filter fresh selections"
            )
                           .arg(model->rowCount()))
        );
    }

    // Opening stdin clears pending file-tail promotion and rotation Undo.
    void TestOpenStdinStreamClearsPendingLiveTailPromotion()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        WriteBinaryForTest(primaryPath, QByteArrayLiteral("{\"msg\":\"p\"}\n"));
        WriteBinaryForTest(dir.filePath(QStringLiteral("app.log.1")), QByteArrayLiteral("{\"msg\":\"g1\"}\n"));
        // The rotated file is still being opened when standard input arrives.
        mWindow->ActiveSession()->Loader()->OpenLiveTail(primaryPath);
        QVERIFY(!mWindow->ActiveSession()->Loader()->WaitingFiles().isEmpty());
        QVERIFY(!mWindow->ActiveSession()->Loader()->FilesBeforeRotation().isEmpty());

        const test_common::Pipe pipe;
        const test_common::StdinRedirect redirect(pipe);
        mWindow->Opener()->OpenStandardInput();

        QVERIFY2(
            mWindow->ActiveSession()->Loader()->WaitingFiles().isEmpty(),
            "OpenStdinStream must scrub stale pending live-tail state"
        );
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->FilesBeforeRotation().isEmpty(),
            "OpenStdinStream must scrub outgoing Undo-rotation affordance"
        );

        // A live tail never finishes by itself; leave no worker for the next slot.
        model->StopAndKeepRows();
        QCoreApplication::processEvents();
    }

    // A program at the other end of the pipe may take any time to write its first line.
    void TestStdinStreamDetectsTheFormatOfLateBytes_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<loglib::LogFormat>("format");

        QTest::newRow("logfmt") << QByteArray("level=info msg=first\nlevel=error msg=second\n")
                                << loglib::LogFormat::Logfmt;
        QTest::newRow("csv") << QByteArray("level,msg\ninfo,first\nerror,second\n") << loglib::LogFormat::Csv;
        QTest::newRow("json") << QByteArray("{\"level\":\"info\"}\n{\"level\":\"error\"}\n") << loglib::LogFormat::Json;
    }

    void TestStdinStreamDetectsTheFormatOfLateBytes()
    {
        QFETCH(const QByteArray, bytes);
        QFETCH(const loglib::LogFormat, format);

        LogModel *model = mWindow->ActiveSession()->Model();
        const QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        test_common::Pipe pipe;
        const test_common::StdinRedirect redirect(pipe);

        // The window opens the stream at once, before there is anything to read.
        mWindow->Opener()->OpenStandardInput();
        QVERIFY(model->IsStreamingActive());
        QCOMPARE(model->rowCount(), 0);

        pipe.Write(bytes.toStdString());
        QVERIFY(WaitForLineCount(*model, 2, DEFAULT_EVENT_WAIT_DEADLINE));
        QVERIFY(model->StreamingErrors().empty());
        const auto &source = mWindow->Tabs()->SessionAt(0)->Source().Descriptor();
        QVERIFY(source.has_value());
        QCOMPARE(source->kind, loglib::SourceDescriptor::Kind::Stdin);
        QCOMPARE(source->format.format, format);

        pipe.CloseWrite();
        QVERIFY(WaitUntilProcessingEvents([&] { return finishedSpy.count() == 1; }));
        QCOMPARE(model->rowCount(), 2);
    }

    void TestStdinStreamWithoutBytesEndsEmpty()
    {
        LogModel *model = mWindow->ActiveSession()->Model();
        const QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        test_common::Pipe pipe;
        const test_common::StdinRedirect redirect(pipe);
        mWindow->Opener()->OpenStandardInput();
        pipe.CloseWrite();

        QVERIFY(WaitUntilProcessingEvents([&] { return finishedSpy.count() == 1; }));
        QCOMPARE(model->rowCount(), 0);
        QVERIFY(model->StreamingErrors().empty());
    }

    // Nothing arrives in this test, so everything that ends the stream has to end the wait as well.
    void TestStdinStreamCanEndWhileItWaitsForBytes_data()
    {
        QTest::addColumn<QString>("action");
        QTest::newRow("stop") << QStringLiteral("stop");
        QTest::newRow("close tab") << QStringLiteral("close tab");
        QTest::newRow("close window") << QStringLiteral("close window");
    }

    void TestStdinStreamCanEndWhileItWaitsForBytes()
    {
        QFETCH(const QString, action);

        LogModel *model = mWindow->ActiveSession()->Model();
        const test_common::Pipe pipe;
        const test_common::StdinRedirect redirect(pipe);
        mWindow->Opener()->OpenStandardInput();
        QVERIFY(model->IsStreamingActive());

        if (action == QStringLiteral("stop"))
        {
            QAction *stop = FindActionByObjectName(mWindow, QStringLiteral("actionStopStream"));
            QVERIFY(stop != nullptr);
            QVERIFY(stop->isEnabled());
            stop->trigger();
            QVERIFY(!model->IsStreamingActive());
            QCOMPARE(model->rowCount(), 0);
        }
        else if (action == QStringLiteral("close tab"))
        {
            const QPointer<LogModel> closed(model);
            mWindow->CloseTab(0);
            QVERIFY(WaitUntilProcessingEvents([&] { return closed.isNull() || !closed->IsStreamingActive(); }));
        }
        else
        {
            delete mWindow;
            mWindow = nullptr;
        }
    }

    // The end of the wait reports JSON as the fallback. The next source of the tab must not get that format.
    static void TestReplacedStreamReportsNoFormat()
    {
        LogModel model(Services().theme);
        const QSignalSpy formatSpy(&model, &LogModel::streamFormatDetected);
        const test_common::Pipe pipe;
        const test_common::StdinRedirect redirect(pipe);
        model.BeginStreaming(
            std::make_shared<loglib::StdinBytesProducer>(loglib::StdinBytesProducer::Options{}),
            std::make_unique<loglib::StreamLineSource>("<stdin>"),
            loglib::ParserOptions(),
            std::nullopt
        );

        // Reset joins the worker, so its report is in the event queue by now.
        model.Reset();
        QCoreApplication::processEvents();
        QCOMPARE(formatSpy.count(), 0);
    }

    // Undo from Stream Mode reopens as a live tail, not a static view.
    void TestUndoRotationExpansionOnLiveTailStaysLiveTail()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            oldPath,
            R"({"msg":"g1"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->ActiveSession()->Loader()->OpenLiveTail(primaryPath);
        QVERIFY2(finishedSpy.wait(60000), "sibling drain must finish before the tail attaches");
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->Source().State(), SourceState::Live);
        QVERIFY(mWindow->Action("actionUndoRotationExpansion")->isEnabled());

        finishedSpy.clear();
        mWindow->Trigger("actionUndoRotationExpansion");
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Source().State(), SourceState::Live);
        QVERIFY(!mWindow->Action("actionUndoRotationExpansion")->isEnabled());
        QVERIFY(mWindow->ActiveSession()->Loader()->WaitingFiles().isEmpty());

        mWindow->Trigger("actionNewSession");
        QCoreApplication::processEvents();
    }

    // Stream Mode derotates a picked segment to the active primary.
    void TestStreamModeDerotatesRotatedSegmentToActivePrimary()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const QString olderPath = dir.filePath(QStringLiteral("app.log.2"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"primary"})"
            "\n"
        );
        write(
            oldPath,
            R"({"msg":"gen1"})"
            "\n"
        );
        write(
            olderPath,
            R"({"msg":"gen2"})"
            "\n"
        );

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->ActiveSession()->Loader()->OpenLiveTail(olderPath);
        // Both prefix completions precede the queued live-tail promotion.
        for (int i = 0; i < 2; ++i)
        {
            QVERIFY2(finishedSpy.wait(60000), "two sibling-prefix streamingFinished emits expected");
        }
        QCoreApplication::processEvents();

        QCOMPARE(mWindow->ActiveSession()->Source().State(), SourceState::Live);
        QCOMPARE(mWindow->ActiveSession()->Source().Name(), QStringLiteral("app.log"));

        const auto &source = mWindow->ActiveSession()->Source().Descriptor();
        QVERIFY(source.has_value());
        const std::string primaryKey = logapp::PathKeyOf(primaryPath);
        const std::string olderKey = logapp::PathKeyOf(olderPath);
        const std::string oldKey = logapp::PathKeyOf(oldPath);
        const auto hasKey = [&source](const std::string &key) { return loglib::ContainsPathKey(*source, key); };
        QVERIFY2(hasKey(primaryKey), "derotated live-tail must include the active primary");
        QVERIFY2(hasKey(olderKey), "picked segment must still appear in the historical prefix");
        QVERIFY2(hasKey(oldKey), "intermediate numbered sibling must be loaded");
        QCOMPARE(source->locators.size(), static_cast<std::size_t>(3));
        QCOMPARE(QString::fromStdString(source->locators.back().path), logapp::CanonicalDisplayPath(primaryPath));

        mWindow->Trigger("actionNewSession");
        QCoreApplication::processEvents();
    }

    // Stream Mode honors the bound session's effective opt-out.
    void TestStreamModeHonoursSessionOptOutEffectivePreference()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primaryPath = dir.filePath(QStringLiteral("app.log"));
        const QString oldPath = dir.filePath(QStringLiteral("app.log.1"));
        const QString otherPath = dir.filePath(QStringLiteral("other.log"));
        const auto write = [](const QString &p, const QString &content) {
            std::ofstream stream(p.toStdString(), std::ios::binary);
            QVERIFY2(stream.is_open(), "fixture write must succeed");
            stream << content.toStdString();
        };
        write(
            primaryPath,
            R"({"msg":"p"})"
            "\n"
        );
        write(
            oldPath,
            R"({"msg":"g1"})"
            "\n"
        );
        write(
            otherPath,
            R"({"msg":"o"})"
            "\n"
        );

        // Keep the global preference on while the bound source opts out.
        mWindow->Trigger("actionAutoDetectRotationHistory");
        loglib::SourceDescriptor optedOut{
            .kind = loglib::SourceDescriptor::Kind::File,
            .format = {.format = loglib::LogFormat::Json},
            .locators =
                {{.path = logapp::CanonicalDisplayPath(otherPath).toStdString(), .key = logapp::PathKeyOf(otherPath)}},
            .followRotationSiblings = false,
        };
        FakeSource(*mWindow->ActiveSession()).Describe(optedOut);

        mWindow->ActiveSession()->Loader()->OpenLiveTail(primaryPath);
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->Source().State(), SourceState::Live);
        QVERIFY2(
            !mWindow->Action("actionUndoRotationExpansion")->isEnabled(),
            "session opt-out must suppress Stream Mode sibling expansion"
        );

        const auto &source = mWindow->ActiveSession()->Source().Descriptor();
        QVERIFY(source.has_value());
        QCOMPARE(source->locators.size(), static_cast<std::size_t>(1));
        QCOMPARE(source->locators.front().key, logapp::PathKeyOf(primaryPath));

        mWindow->Trigger("actionNewSession");
        QCoreApplication::processEvents();
    }
};

QTEST_MAIN(RotationActionsWindowTest)
#include "rotation_actions_window_test.moc"
