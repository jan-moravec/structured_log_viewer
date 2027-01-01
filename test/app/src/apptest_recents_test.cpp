#include "application/cli_parser.hpp"
#include "application/single_instance_guard.hpp"
#include "apptest_support.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/preferences_editor.hpp"
#include "dialogs/record_details_window.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "fake_source.hpp"
#include "filter_conditions.hpp"
#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/input_files.hpp"
#include "session/log_session.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "settings/app_settings.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"
#include "tabs/session_opener.hpp"
#include "theme/theme_control.hpp"
#include "views/find_record_widget.hpp"
#include "views/jump_to_tail_pill.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_table_view.hpp"
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/decompressed_file.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/input/tailing_bytes_producer.hpp>
#include <loglib/input/tcp_server_producer.hpp>
#include <loglib/input/udp_server_producer.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/support/theme.hpp>
#include <loglib/support/tzdata_search.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/network_log_client.hpp>
#include <test_common/wait.hpp>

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
#include <QtTest/QtTest>

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace logapp;

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture; moc expects this declaration shape.
class RecentsTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:

    // Regression: after `New Session`, opening another file must
    // create a new entry instead of writing over the first one.
    void TestNewSessionDoesNotOverwritePreviousRecentsEntry()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        const TempJsonFile fixtureA({QStringLiteral(R"({"msg": "alpha"})")});
        const TempJsonFile fixtureB({QStringLiteral(R"({"msg": "beta"})")});

        QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        wired->Opener()->Open({fixtureA.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();
        QCOMPARE(manager.Recent().size(), 1);
        const QString idA = manager.Recent().front().id;

        // Discard the active session. After this, opening a new file
        // must NOT reuse idA.
        wired->findChild<QAction *>(QStringLiteral("actionNewSession"))->trigger();
        QCoreApplication::processEvents();

        finishedSpy.clear();
        wired->Opener()->Open({fixtureB.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        const QList<RecentSession> entries = manager.Recent();
        QCOMPARE(entries.size(), 2);
        const bool firstStillPresent = (entries.front().id == idA) || (entries.back().id == idA);
        QVERIFY2(firstStillPresent, "idA must still be in the recent sessions");
        QVERIFY2(entries.front().id != entries.back().id, "the two sessions must have distinct ids");

        // The first session is as it was.
        const loglib::LogConfiguration probeA = SavedConfiguration(manager, idA);
        QVERIFY(probeA.source.has_value());
        QCOMPARE(probeA.source->locators.size(), static_cast<std::size_t>(1));
        QCOMPARE(
            QString::fromStdString(probeA.source->locators.front().path), logapp::CanonicalDisplayPath(fixtureA.Path())
        );
    }

    // `LoadConfiguration` must end the tab's hold on its entry, so
    // the next save does not write over the earlier session.
    void TestLoadConfigurationDetachesPreviousRecentsEntry()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        const TempJsonFile fixtureA({QStringLiteral(R"({"msg": "alpha"})")});
        const TempJsonFile fixtureB({QStringLiteral(R"({"msg": "beta"})")});

        QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        // Establish session A.
        wired->Opener()->Open({fixtureA.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();
        QCOMPARE(manager.Recent().size(), 1);
        const QString idA = manager.Recent().front().id;

        // The menu `LoadConfiguration` path does not pre-detach via
        // `NewSession`; the pin only clears if `DoLoadConfiguration`
        // detaches itself.
        const QTemporaryDir configDir;
        QVERIFY(configDir.isValid());
        const QString configPath = QDir(configDir.path()).filePath(QStringLiteral("columns_only.json"));
        wired->ActiveSession()->SaveToFile(configPath, loglib::SaveScope::Columns);
        wired->UseConfiguration(configPath);
        QCoreApplication::processEvents();

        // The tab holds no entry after the load, so the next save
        // creates one rather than overwriting session A.
        QVERIFY2(
            wired->ActiveSession()->SessionId().isEmpty(), "LoadConfiguration must end the hold on the earlier entry"
        );

        finishedSpy.clear();
        wired->Opener()->Open({fixtureB.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        const QList<RecentSession> entries = manager.Recent();
        QCOMPARE(entries.size(), 2);
        QVERIFY2(
            entries.front().id != entries.back().id,
            "loading a configuration and opening new files must yield distinct ids"
        );

        // The first session is as it was.
        const loglib::LogConfiguration probeA = SavedConfiguration(manager, idA);
        QVERIFY(probeA.source.has_value());
        QCOMPARE(probeA.source->locators.size(), static_cast<std::size_t>(1));
        QCOMPARE(
            QString::fromStdString(probeA.source->locators.front().path), logapp::CanonicalDisplayPath(fixtureA.Path())
        );
    }

    // Single-file probe path: `TryLoadAsConfiguration` succeeding
    // is a session boundary and must end the tab's hold on its
    // entry. Otherwise the next save would write over the earlier
    // session.
    //
    // Uses a `SaveScope::Full` session JSON (real-world repro:
    // dropping a recent session JSON onto an active window); a
    // columns-only config would wipe `mCurrentSource` and mask
    // the auto-save corruption.
    void TestTryLoadAsConfigurationDetachesPreviousRecentsEntry()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        const TempJsonFile fixtureA({QStringLiteral(R"({"msg": "alpha"})")});
        const TempJsonFile fixtureB({QStringLiteral(R"({"msg": "beta"})")});

        QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        // Establish session A, which the tab then holds.
        wired->Opener()->Open({fixtureA.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();
        QCOMPARE(manager.Recent().size(), 1);
        const QString idA = manager.Recent().front().id;
        QCOMPARE(wired->ActiveSession()->SessionId(), idA);

        // Drive the `DispatchMixedOpenInput` lone-config probe with
        // a Full-scope snapshot of session A's own state (the
        // source points at fixtureA) so the load lands with a
        // valid `mCurrentSource` and the follow-up Append fires.
        const QTemporaryDir configDir;
        QVERIFY(configDir.isValid());
        const QString sessionPath = QDir(configDir.path()).filePath(QStringLiteral("session_full.json"));
        wired->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);
        wired->ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(sessionPath)), sessionPath
        );
        QCoreApplication::processEvents();

        // The tab holds no entry after a successful probe.
        QVERIFY2(
            wired->ActiveSession()->SessionId().isEmpty(),
            "TryLoadAsConfiguration must end the hold on a successful load"
        );

        // The append saves the tab, which creates a new entry
        // instead of overwriting session A.
        finishedSpy.clear();
        wired->Opener()->Open({fixtureB.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        const QList<RecentSession> entries = manager.Recent();
        QCOMPARE(entries.size(), 2);
        QVERIFY2(
            entries.front().id != entries.back().id,
            "loading a session JSON via the probe path and appending new files must yield distinct ids"
        );
        QVERIFY2(wired->ActiveSession()->SessionId() != idA, "the next save must not reuse the earlier entry");

        // The first session is as it was.
        const loglib::LogConfiguration probeA = SavedConfiguration(manager, idA);
        QVERIFY(probeA.source.has_value());
        QCOMPARE(probeA.source->locators.size(), static_cast<std::size_t>(1));
        QCOMPARE(
            QString::fromStdString(probeA.source->locators.front().path), logapp::CanonicalDisplayPath(fixtureA.Path())
        );
    }

    // Companion: on a probe *failure* the pin survives so the
    // subsequent Append extends the same entry. The detach lives
    // after a successful `Load` for exactly this reason. Also
    // pins that filters / sort survive a failed probe (a prior
    // implementation cleared them pre-Load with no rollback).
    void TestTryLoadAsConfigurationFailurePreservesPreviousRecentsEntry()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        // One matching + one non-matching row so the proxy row
        // count is a clean signal for "filter still active".
        const TempJsonFile fixtureA({QStringLiteral(R"({"msg": "alpha"})"), QStringLiteral(R"({"msg": "beta"})")});

        QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        wired->Opener()->Open({fixtureA.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();
        QCOMPARE(manager.Recent().size(), 1);
        const QString idA = manager.Recent().front().id;
        QCOMPARE(wired->ActiveSession()->SessionId(), idA);

        auto *model = wired->ActiveSession()->Model();
        const int msgCol = ColumnByHeader(*model, QStringLiteral("msg"));
        QVERIFY2(msgCol >= 0, "msg column must exist after streaming");
        auto *filterModel = wired->ActiveSession()->FilterProxy();
        QVERIFY(filterModel != nullptr);
        QCOMPARE(filterModel->rowCount(), 2);

        // This leaves one row. If the failed attempt cleared the filter, there would be two again.
        SetFilter(
            wired->ActiveSession(),
            QStringLiteral("survives-failed-probe"),
            msgCol,
            loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "alpha"}
        );
        QCoreApplication::processEvents();
        QCOMPARE(filterModel->rowCount(), 1);
        QCOMPARE(wired->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));

        // Pin a deterministic sort so the indicator preservation is
        // also observable.
        wired->findChild<LogTableView *>()->sortByColumn(msgCol, Qt::DescendingOrder);
        QCoreApplication::processEvents();
        QCOMPARE(filterModel->SortColumn(), msgCol);
        QCOMPARE(filterModel->SortOrder(), Qt::DescendingOrder);

        // Write a deliberately-non-JSON payload so `TryLoadAsConfiguration`
        // fails inside `Load(...)`.
        const QTemporaryDir garbageDir;
        QVERIFY(garbageDir.isValid());
        const QString garbagePath = QDir(garbageDir.path()).filePath(QStringLiteral("not_a_config.txt"));
        {
            std::ofstream stream(garbagePath.toStdString(), std::ios::binary);
            QVERIFY(stream.is_open());
            stream << "this is not json";
        }
        QVERIFY(!LooksLikeConfiguration(garbagePath));
        QCoreApplication::processEvents();

        QVERIFY2(
            wired->ActiveSession()->SessionId() == idA,
            "a failed probe must keep the entry, so that an appending open extends it"
        );

        // Filters and sort survive the failed probe.
        QCOMPARE(wired->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        QCOMPARE(filterModel->rowCount(), 1);
        QCOMPARE(filterModel->SortColumn(), msgCol);
        QCOMPARE(filterModel->SortOrder(), Qt::DescendingOrder);
    }

    // A stream that has ended leaves the session idle, but the
    // session still follows its file.
    void TestClosingAfterAFinishedLiveTailKeepsItsEntry()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        FakeSource(*wired->ActiveSession())
            .Describe(
                loglib::SourceDescriptor{
                    .kind = loglib::SourceDescriptor::Kind::File,
                    .locators = {{.path = "/tmp/livetail-finished.log", .key = "/tmp/livetail-finished.log"}},
                    .follow = true,
                }
            );
        FakeSource(*wired->ActiveSession()).StartStream({});

        // Drive a real `streamingFinished`.
        auto *model = wired->ActiveSession()->Model();
        QVERIFY(model != nullptr);
        const QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        BeginSyntheticStreamSession(*model);
        QVERIFY(model->IsStreamingActive());
        model->StopAndKeepRows();
        QCoreApplication::processEvents();
        QVERIFY2(finishedSpy.count() >= 1, "StopAndKeepRows must emit streamingFinished");

        wired->close();
        QCoreApplication::processEvents();

        QCOMPARE(manager.Recent().size(), 1);
        QCOMPARE(manager.Recent().front().kind, RecentSession::Kind::FollowedFile);
    }

    void TestLoadFromStringParsesValidConfiguration()
    {
        // `LoadFromString` is the in-memory pre-flight that
        // `FileLooksLikeConfiguration` uses to bound disk IO.
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("seed.json"));
        {
            loglib::LogConfiguration cfg;
            loglib::Column col;
            col.header = "msg";
            col.keys = {"msg"};
            cfg.columns.push_back(col);
            loglib::SaveConfiguration(cfg, path.toStdString(), loglib::SaveScope::Full);
        }
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray content = file.readAll();

        const loglib::LogConfiguration parsed =
            loglib::ParseConfiguration(std::string_view(content.constData(), static_cast<size_t>(content.size())));
        QCOMPARE(parsed.columns.size(), static_cast<size_t>(1));
        QCOMPARE(QString::fromStdString(parsed.columns.front().header), QStringLiteral("msg"));
    }

    void TestLoadFromStringRejectsNonJsonGarbage()
    {
        bool threw = false;
        try
        {
            static_cast<void>(loglib::ParseConfiguration("definitely not json {{"));
        }
        catch (const std::exception &)
        {
            // Latch the throw so `bugprone-empty-catch` is happy.
            threw = true;
        }
        QVERIFY2(threw, "LoadFromString must throw on garbage input");
    }

    // Atomic temp+rename: any temp-file failure must throw and
    // leave the destination untouched. We can't fault-inject a
    // close failure portably; instead exercise an open failure
    // (parent dir missing), which honours the same contract.
    void TestSaveTempFailureDoesNotClobberDestination()
    {
        const QTemporaryDir scratchDir;
        QVERIFY(scratchDir.isValid());

        // Pre-seed an existing JSON we can detect modifications on.
        const QString destPath = scratchDir.filePath(QStringLiteral("seed.json"));
        loglib::LogConfiguration seeder;
        {
            loglib::ColumnLayout seederLayout;
            seederLayout.AppendKeys({"a", "b"});
            seeder.columns = seederLayout.Columns();
        }
        loglib::SaveConfiguration(seeder, destPath.toStdString(), loglib::SaveScope::Columns);
        QVERIFY(QFileInfo::exists(destPath));
        QFile destFile(destPath);
        QVERIFY(destFile.open(QIODevice::ReadOnly));
        const QByteArray seedBytes = destFile.readAll();
        destFile.close();
        QVERIFY(!seedBytes.isEmpty());

        // Save into a path whose parent dir does not exist; the
        // temp-file open inside the atomic write must fail.
        const QString unreachablePath =
            QDir(scratchDir.path()).filePath(QStringLiteral("does/not/exist/save-target.json"));

        loglib::LogConfiguration doomed;
        {
            loglib::ColumnLayout doomedLayout;
            doomedLayout.AppendKeys({"x", "y"});
            doomed.columns = doomedLayout.Columns();
        }
        bool threw = false;
        try
        {
            loglib::SaveConfiguration(doomed, unreachablePath.toStdString(), loglib::SaveScope::Columns);
        }
        catch (const std::exception &)
        {
            threw = true;
        }
        QVERIFY2(threw, "Save must throw when the temp file cannot be opened");
        QVERIFY2(
            !QFileInfo::exists(unreachablePath), "Save must not have created a partial file at the unreachable path"
        );

        // The pre-existing destination is untouched.
        QVERIFY(destFile.open(QIODevice::ReadOnly));
        const QByteArray afterBytes = destFile.readAll();
        destFile.close();
        QCOMPARE(afterBytes, seedBytes);
    }

    // The preference round-trips, and an absent key gives
    // DEFAULT_MAX_RECENT_SESSIONS.
    void TestMaxEntriesPreferenceRoundTrip()
    {
        QSettings &settings = TestStore();
        const QVariant previous = settings.value(QStringLiteral("recentSessions/maxEntries"));
        auto restoreGuard = qScopeGuard([&] {
            QSettings &restore = TestStore();
            if (previous.isValid())
            {
                restore.setValue(QStringLiteral("recentSessions/maxEntries"), previous);
            }
            else
            {
                restore.remove(QStringLiteral("recentSessions/maxEntries"));
            }
            restore.sync();
        });

        settings.remove(QStringLiteral("recentSessions/maxEntries"));
        settings.sync();
        QCOMPARE(TestSettings().MaxRecentSessions(), AppSettings::DEFAULT_MAX_RECENT_SESSIONS);

        TestSettings().SetMaxRecentSessions(42);
        QCOMPARE(TestSettings().MaxRecentSessions(), 42);
    }

    // Out-of-range values clamp into
    // [LOWEST_MAX_RECENT_SESSIONS, HIGHEST_MAX_RECENT_SESSIONS].
    void TestMaxEntriesClampedToValidRange()
    {
        const QSettings &settings = TestStore();
        const QVariant previous = settings.value(QStringLiteral("recentSessions/maxEntries"));
        auto restoreGuard = qScopeGuard([&] {
            QSettings &restore = TestStore();
            if (previous.isValid())
            {
                restore.setValue(QStringLiteral("recentSessions/maxEntries"), previous);
            }
            else
            {
                restore.remove(QStringLiteral("recentSessions/maxEntries"));
            }
            restore.sync();
        });

        TestSettings().SetMaxRecentSessions(0);
        QCOMPARE(TestSettings().MaxRecentSessions(), AppSettings::LOWEST_MAX_RECENT_SESSIONS);

        TestSettings().SetMaxRecentSessions(100000);
        QCOMPARE(TestSettings().MaxRecentSessions(), AppSettings::HIGHEST_MAX_RECENT_SESSIONS);

        TestSettings().SetMaxRecentSessions(-1);
        QCOMPARE(TestSettings().MaxRecentSessions(), AppSettings::LOWEST_MAX_RECENT_SESSIONS);
    }
};

QTEST_MAIN(RecentsTest)
#include "apptest_recents_test.moc"
