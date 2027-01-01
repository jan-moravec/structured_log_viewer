#include "apptest_support.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "filter_conditions.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/parse_error_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "support/uuid_utils.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "views/column_view.hpp"
#include "views/find_record_widget.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/query/row_filter.hpp>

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
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionOpenerWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

    /** The text of the strip about a log that the selected tab could not open. */
    [[nodiscard]] QString FailureText() const
    {
        const auto *const label = mWindow->ActiveView()->findChild<QLabel *>(QStringLiteral("openFailureLabel"));
        return label != nullptr ? label->text() : QString();
    }

private slots:
    // Mixed input (one config + N logs): apply the configuration
    // before the logs stream, so the loaded columns / filters /
    // sort drive the streamed rows.
    void TestDispatchMixedConfigAndLogsAppliesConfigThenStreams()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        // Two fixtures sharing a schema so we can assert on a sum.
        const TempJsonFile fixtureA({
            QStringLiteral(R"({"category": "alpha", "msg": "first"})"),
            QStringLiteral(R"({"category": "beta", "msg": "second"})"),
        });
        const TempJsonFile fixtureB({QStringLiteral(R"({"category": "alpha", "msg": "third"})")});
        const int expectedRows = 3;

        // Full-scope cfg with a contains-`alpha` filter and a
        // descending sort on `category`. Proxy row count collapses
        // to 2 and the sort indicator matches.
        const QTemporaryDir cfgDir;
        QVERIFY(cfgDir.isValid());
        const QString cfgPath = cfgDir.filePath(QStringLiteral("mixed-cfg.json"));

        loglib::ColumnLayout builderLayout;
        builderLayout.AppendKeys({"category", "msg"});
        loglib::LogConfiguration builder{.columns = builderLayout.Columns()};
        builder.source = loglib::SourceDescriptor{};

        loglib::FilterCondition filter;
        filter.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "alpha"};
        filter.columnKeys = {"category"};
        builder.view.expression = WireLeavesAsExpression({filter});

        loglib::Sort sort;
        sort.columnKeys = {"category"};
        sort.direction = loglib::SortDirection::Descending;
        builder.view.sort = sort;

        loglib::SaveConfiguration(builder, cfgPath.toStdString(), loglib::SaveScope::Full);

        const SessionOpener::Outcome result =
            wired->Opener()->Open({cfgPath, fixtureA.Path(), fixtureB.Path()}, SessionOpener::Mode::AddToTab);
        QCOMPARE(result, SessionOpener::Outcome::AppliedConfigurationToLogs);

        // Two log files chain: `BeginStreaming` then
        // `AppendStreaming`. Wait on the accumulated row count
        // rather than `streamingFinished` (it fires per-file).
        auto *model = wired->ActiveSession()->Model();
        QVERIFY(model != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), expectedRows, 60000);

        // Cfg columns drove the load (no autodetect fallback).
        QCOMPARE(static_cast<int>(model->Layout().Columns().size()), 2);

        // Full-scope filter survived; proxy hides non-`alpha`.
        QCOMPARE(wired->ActiveSession()->Filters().ById().size(), static_cast<size_t>(1));
        auto *proxy = wired->ActiveSession()->FilterProxy();
        QVERIFY(proxy != nullptr);
        QCOMPARE(proxy->rowCount(), 2);

        // The Full-scope sort survived: the table view is sorting
        // by `category` descending.
        const auto *header = wired->findChild<LogTableView *>()->horizontalHeader();
        QVERIFY(header != nullptr);
        QCOMPARE(header->sortIndicatorSection(), 0);
        QCOMPARE(header->sortIndicatorOrder(), Qt::DescendingOrder);
    }

    // Multiple configs in one input is rejected with a modal
    // (suppressed in tests). Live state untouched: no config
    // applied, no streaming, no uuid mutation.
    void TestDispatchMixedRejectsMultipleConfigs()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        // Pre-seed so we can later assert nothing mutated.
        const TempJsonFile prior({QStringLiteral(R"({"msg": "kept"})")});
        QSignalSpy primingSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(primingSpy.isValid());
        wired->Opener()->Open({prior.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(primingSpy.wait(60000));
        QCoreApplication::processEvents();

        const int rowsBefore = wired->ActiveSession()->Model()->rowCount();
        const auto columnsBefore = wired->ActiveSession()->Model()->Layout().Columns().size();
        const QString uuidBefore = wired->ActiveSession()->SessionId();
        QVERIFY2(rowsBefore > 0, "priming open must produce at least one row");
        QVERIFY2(columnsBefore > 0, "priming open must produce at least one column");

        // Two real columns-only configurations and a log file.
        const QTemporaryDir cfgDir;
        QVERIFY(cfgDir.isValid());
        const QString cfgPathA = cfgDir.filePath(QStringLiteral("cfg-a.json"));
        const QString cfgPathB = cfgDir.filePath(QStringLiteral("cfg-b.json"));
        {
            loglib::ColumnLayout builderA;
            builderA.AppendKeys({"alpha"});
            loglib::SaveConfiguration(
                loglib::LogConfiguration{.columns = builderA.Columns()},
                cfgPathA.toStdString(),
                loglib::SaveScope::Columns
            );
            loglib::ColumnLayout builderB;
            builderB.AppendKeys({"beta"});
            loglib::SaveConfiguration(
                loglib::LogConfiguration{.columns = builderB.Columns()},
                cfgPathB.toStdString(),
                loglib::SaveScope::Columns
            );
        }
        const TempJsonFile log({QStringLiteral(R"({"msg": "ignored"})")});

        const QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        const SessionOpener::Outcome result =
            wired->Opener()->Open({cfgPathA, cfgPathB, log.Path()}, SessionOpener::Mode::AddToTab);
        QCoreApplication::processEvents();

        QCOMPARE(result, SessionOpener::Outcome::RejectedSeveralConfigurations);
        QCOMPARE(wired->ActiveSession()->Model()->rowCount(), rowsBefore);
        QCOMPARE(wired->ActiveSession()->Model()->Layout().Columns().size(), columnsBefore);
        QCOMPARE(wired->ActiveSession()->SessionId(), uuidBefore);
        QCOMPARE(finishedSpy.count(), 0);
    }

    // No-config input streams everything via
    // `StartStreamingOpenQueue` in the caller's `OpenMode`.
    void TestDispatchMixedNoConfigStreamsEverything()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        const TempJsonFile logA({QStringLiteral(R"({"msg": "first"})")});
        const TempJsonFile logB({QStringLiteral(R"({"msg": "second"})")});

        const QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        const SessionOpener::Outcome result =
            wired->Opener()->Open({logA.Path(), logB.Path()}, SessionOpener::Mode::AddToTab);
        QCOMPARE(result, SessionOpener::Outcome::OpenedLogs);

        // Each chained file fires `streamingFinished`; wait both.
        QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() >= 2, 60000);
        QCoreApplication::processEvents();

        QCOMPARE(wired->ActiveSession()->Model()->rowCount(), 2);
    }

    // `{}` must classify as a log (no `"columns"` key), not a
    // configuration -- otherwise it would wipe columns. the JSON format
    // is permissive: `{}` parses as a 0-field record, so both
    // files stream successfully (total rowCount = 2). We wait for
    // both finish emits to avoid racing `StreamNextPendingFile`.
    void TestDispatchMixedRejectsEmptyJsonObjectAsConfig()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        const QTemporaryDir emptyDir;
        QVERIFY(emptyDir.isValid());
        const QString emptyPath = QDir(emptyDir.path()).filePath(QStringLiteral("empty.json"));
        {
            std::ofstream stream(emptyPath.toStdString(), std::ios::binary);
            QVERIFY(stream.is_open());
            stream << "{}";
        }

        const TempJsonFile log({QStringLiteral(R"({"msg": "real"})")});

        const QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        const SessionOpener::Outcome result =
            wired->Opener()->Open({emptyPath, log.Path()}, SessionOpener::Mode::AddToTab);
        QCOMPARE(result, SessionOpener::Outcome::OpenedLogs);
        // Two emits: file 1 chains to file 2 via
        // `OnStreamingFinished -> StreamNextPendingFile`.
        QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() >= 2, 60000);
        QCoreApplication::processEvents();

        QCOMPARE(wired->ActiveSession()->Model()->rowCount(), 2);
    }

    // CLI variant: `app cfg.json log.json` applies the cfg first
    // and streams the log under it.
    void TestOpenFilesForCliConfigAndLogsAppliesConfigThenStreams()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        const QTemporaryDir cfgDir;
        QVERIFY(cfgDir.isValid());
        const QString cfgPath = cfgDir.filePath(QStringLiteral("cli-cfg.json"));
        loglib::LogConfiguration builder;
        {
            loglib::ColumnLayout builderLayout;
            builderLayout.AppendKeys({"msg"});
            builder.columns = builderLayout.Columns();
        }
        loglib::SaveConfiguration(builder, cfgPath.toStdString(), loglib::SaveScope::Columns);

        const TempJsonFile log({QStringLiteral(R"({"msg": "from cli"})")});

        QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        wired->Opener()->OpenFromOutside({cfgPath, log.Path()});
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        // Configuration applied: single column `msg` from the cfg.
        // Log streamed under it: one row.
        QCOMPARE(static_cast<int>(wired->ActiveSession()->Model()->Layout().Columns().size()), 1);
        QCOMPARE(wired->ActiveSession()->Model()->rowCount(), 1);
    }

    // CLI with a single source-less config must show a status-bar
    // hint pointing at File -> Open; otherwise the launch looks
    // like a no-op (just column headers, no rows).
    void TestOpenFilesForCliSingleConfigWithoutSourceShowsHint()
    {
        auto wired = std::make_unique<TestWindow>(mTheme);

        // Source-less config (columns only, no `source` field).
        const QTemporaryDir scratch;
        QVERIFY(scratch.isValid());
        const QString configPath = scratch.filePath(QStringLiteral("hint-cfg.json"));
        loglib::LogConfiguration builder;
        {
            loglib::ColumnLayout builderLayout;
            builderLayout.AppendKeys({"timestamp", "level", "msg"});
            builder.columns = builderLayout.Columns();
        }
        loglib::SaveConfiguration(builder, configPath.toStdString(), loglib::SaveScope::Columns);

        wired->Opener()->OpenFromOutside({configPath});
        QCoreApplication::processEvents();

        // Status-bar hint visible.
        const QString status = wired->statusBar()->currentMessage();
        QVERIFY2(
            status.contains(QStringLiteral("configuration"), Qt::CaseInsensitive) &&
                status.contains(QStringLiteral("File")),
            qPrintable(QStringLiteral(
                           "status bar should hint at File -> Open after a source-less "
                           "configuration load; got: %1"
            )
                           .arg(status))
        );

        // Configuration applied so a follow-up File -> Open lands
        // on the user's chosen column layout.
        QVERIFY2(
            wired->ActiveSession()->Model()->columnCount() >= 1,
            "OpenFilesForCli must apply the configuration's columns even when no source is bound"
        );
    }

    // End-to-end: a JSON `level` column with canonical names auto-
    // promotes through `Type::Enumeration` to `Type::Level`, and
    // `LevelAt` then reports the canonical rank per row.
    // (Tests that use `category` instead are pinning the enum path.)
    void TestLevelColumnAutoPromotesFromCanonicalLevelKey()
    {
        const QStringList levels{
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
            QStringLiteral("trace"),
            QStringLiteral("fatal"),
        };
        QStringList lines;
        lines.reserve(300);
        for (int i = 0; i < 300; ++i)
        {
            lines.append(QStringLiteral(R"({"level": "%1"})").arg(levels[i % levels.size()]));
        }
        const TempJsonFile fixture(lines);

        const StreamingRun run = RunStreaming(fixture.Path());
        QCOMPARE(run.finishedCount, 1);
        QCOMPARE(run.cancelled, false);
        QVERIFY(run.model->StreamingErrors().empty());

        const int levelCol = ColumnByHeader(*run.model, QStringLiteral("level"));
        QVERIFY2(levelCol >= 0, "level column must exist");
        const auto &columns = run.model->Layout().Columns();
        QVERIFY(static_cast<size_t>(levelCol) < columns.size());
        // Every dict entry is canonical, so the tolerance trivially
        // holds and promotion must reach `Type::Level`.
        QCOMPARE(columns[static_cast<size_t>(levelCol)].type, loglib::ColumnType::Level);

        // Row-cycle pattern is `levels[i % 6]`; check the first few.
        const auto col = static_cast<size_t>(levelCol);
        QCOMPARE(run.model->Table().LevelAt(0, col).value(), loglib::LogLevel::Info);
        QCOMPARE(run.model->Table().LevelAt(1, col).value(), loglib::LogLevel::Warn);
        QCOMPARE(run.model->Table().LevelAt(2, col).value(), loglib::LogLevel::Error);
        QCOMPARE(run.model->Table().LevelAt(3, col).value(), loglib::LogLevel::Debug);
        QCOMPARE(run.model->Table().LevelAt(4, col).value(), loglib::LogLevel::Trace);
        QCOMPARE(run.model->Table().LevelAt(5, col).value(), loglib::LogLevel::Fatal);
    }

    // `OpenMode::AddToTab` keeps the active static session's rows / filters /
    // source intact and queues the new file via `AppendStreaming`. Row
    // count after the second open must equal the sum of both fixtures
    // and `mCurrentSource->locators` must list both file paths in load
    // order.
    void TestOpenFilesAppendsToActiveStaticSession()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QStringList fixtureLinesA{
            QStringLiteral(R"({"category": "info", "msg": "a-0"})"),
            QStringLiteral(R"({"category": "warn", "msg": "a-1"})"),
        };
        const QStringList fixtureLinesB{
            QStringLiteral(R"({"category": "error", "msg": "b-0"})"),
            QStringLiteral(R"({"category": "debug", "msg": "b-1"})"),
            QStringLiteral(R"({"category": "info", "msg": "b-2"})"),
        };
        const TempJsonFile fixtureA(fixtureLinesA);
        const TempJsonFile fixtureB(fixtureLinesB);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->Opener()->Open({fixtureA.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY2(finishedSpy.wait(60000), "first open must finish");
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), fixtureLinesA.size());
        QVERIFY(mWindow->ActiveSession()->Model() == model);

        finishedSpy.clear();
        mWindow->Opener()->Open({fixtureB.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY2(finishedSpy.wait(60000), "appended open must finish");
        QCoreApplication::processEvents();

        QCOMPARE(model->rowCount(), fixtureLinesA.size() + fixtureLinesB.size());

        // Source descriptor lists every appended file in load order.
        const QTemporaryDir saved;
        QVERIFY(saved.isValid());
        const QString sessionPath = saved.filePath(QStringLiteral("appended.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);

        const loglib::LogConfiguration probe = loglib::LoadConfiguration(sessionPath.toStdString());
        QVERIFY(probe.source.has_value());
        QCOMPARE(probe.source->locators.size(), static_cast<std::size_t>(2));
        // Each locator keeps the case-preserved display path and its
        // path key. Assert both stay populated.
        QCOMPARE(QString::fromStdString(probe.source->locators[0].path), logapp::CanonicalDisplayPath(fixtureA.Path()));
        QCOMPARE(QString::fromStdString(probe.source->locators[1].path), logapp::CanonicalDisplayPath(fixtureB.Path()));
        QCOMPARE(probe.source->locators.size(), static_cast<std::size_t>(2));
        QCOMPARE(probe.source->locators[0].key, logapp::PathKeyOf(fixtureA.Path()));
        QCOMPARE(probe.source->locators[1].key, logapp::PathKeyOf(fixtureB.Path()));
    }

    /** A dropped link that is not a file has an empty name. */
    void TestDroppingNoFileKeepsTheRows()
    {
        const QTemporaryDir dir;
        QFile file(dir.filePath(QStringLiteral("a.jsonl")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("{\"n\":1}\n") > 0);
        file.close();
        mWindow->Opener()->Open({file.fileName()}, SessionOpener::Mode::AddToTab);
        QTRY_COMPARE_WITH_TIMEOUT(mWindow->ActiveSession()->Model()->rowCount(), 1, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!mWindow->ActiveSession()->Model()->IsStreamingActive(), 60000);

        (void)mWindow->Opener()->Open({QString{}});
        QCOMPARE(mWindow->ActiveSession()->Model()->rowCount(), 1);
    }

    /** A dropped file of an unknown format gives one clear error instead of one JSON error per line. */
    void TestDropOfUnrecognizedFormatReportsOneError()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString unknown = dir.filePath(QStringLiteral("dump.txt"));
        WriteBinaryForTest(unknown, QByteArrayLiteral("# rows\nrow 0: n=int:0 ok=bool:true\nrow 1: n=int:1\n"));
        const QString known = dir.filePath(QStringLiteral("known.jsonl"));
        WriteBinaryForTest(known, QByteArrayLiteral("{\"n\":1}\n{\"n\":2}\n"));

        const ParseErrorModel *const errors = mWindow->ActiveSession()->ParseErrors();

        // The rest of the drop still loads.
        mWindow->Drop({unknown, known});
        QTRY_COMPARE_WITH_TIMEOUT(mWindow->ActiveSession()->Model()->rowCount(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!FailureText().isEmpty(), 10000);

        QCOMPARE(FailureText().count(QStringLiteral("was not recognized")), 1);
        QCOMPARE(errors->rowCount(), 0);
        QVERIFY(mWindow->ActiveSession()->Model()->StreamingErrors().empty());
        const auto &source = mWindow->ActiveSession()->Source().Descriptor();
        QVERIFY(source.has_value());
        QCOMPARE(source->locators.size(), static_cast<std::size_t>(1));
    }

    /** Content that detection does not match but the JSON parser can read still opens. */
    void TestDropKeepsJsonThatDetectionDoesNotMatch()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString banner = dir.filePath(QStringLiteral("banner.log"));
        WriteBinaryForTest(banner, QByteArrayLiteral("Starting server\n{\"n\":1}\n{\"n\":2}\n"));
        mWindow->ActiveSession()->Clear();
        mWindow->Drop({banner});
        QTRY_COMPARE_WITH_TIMEOUT(mWindow->ActiveSession()->Model()->rowCount(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!mWindow->ActiveSession()->Model()->IsStreamingActive(), 10000);

        // The first record is longer than the part of the file that detection reads.
        const QString longRecord = dir.filePath(QStringLiteral("long.log"));
        const QByteArray padding(static_cast<qsizetype>(loglib::PROBE_BYTES_BUDGET) * 2, 'x');
        WriteBinaryForTest(longRecord, "{\"text\":\"" + padding + "\"}\n");
        mWindow->ActiveSession()->Clear();
        mWindow->Drop({longRecord});
        QTRY_COMPARE_WITH_TIMEOUT(mWindow->ActiveSession()->Model()->rowCount(), 1, 10000);
    }

    /** A blank file, also one with a byte order mark, opens as an empty session without an unknown format error. */
    void TestDropOfBlankFileIsNotAnUnknownFormat()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const ParseErrorModel *const errors = mWindow->ActiveSession()->ParseErrors();

        const QList<QByteArray> contents{
            QByteArray(),
            QByteArrayLiteral("\n \t\r\n"),
            QByteArrayLiteral("\xEF\xBB\xBF\n  "),
        };
        for (qsizetype i = 0; i < contents.size(); ++i)
        {
            const QString path = dir.filePath(QStringLiteral("blank%1.log").arg(i));
            WriteBinaryForTest(path, contents[i]);
            const QSignalSpy finishedSpy(mWindow->ActiveSession()->Model(), &LogModel::streamingFinished);
            mWindow->ActiveSession()->Clear();
            mWindow->Drop({path});
            QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 10000);
            QCOMPARE(mWindow->ActiveSession()->Model()->rowCount(), 0);
            // The JSON parser may still report a line that holds only spaces or the byte order mark.
            for (int row = 0; row < errors->rowCount(); ++row)
            {
                const QString text = errors->index(row).data().toString();
                QVERIFY2(!text.contains(QStringLiteral("was not recognized")), qPrintable(text));
            }
        }
    }

    // Regression: a multi-file open must sniff each queued file
    // independently, not reuse the first file's format for the rest.
    // Before the fix, a JSON Lines + logfmt queue tried to parse the
    // logfmt file with the JSON format, turning every line into a parse
    // error. Detection is content-based, so the extension is irrelevant.
    void TestMultiFileOpenSniffsFormatPerFile()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QStringList jsonLines{
            QStringLiteral(R"({"level": "info", "msg": "json-0"})"),
            QStringLiteral(R"({"level": "warn", "msg": "json-1"})"),
        };
        // logfmt bytes written through the JSON temp-file helper.
        // Detection is content-based, so the `.json` suffix is
        // exactly what we want the test to defeat.
        const QStringList logfmtLines{
            QStringLiteral(R"(level=info msg="logfmt-0")"),
            QStringLiteral(R"(level=warn msg="logfmt-1")"),
            QStringLiteral(R"(level=error msg="logfmt-2")"),
        };
        const TempJsonFile jsonFixture(jsonLines);
        const TempJsonFile logfmtFixture(logfmtLines);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        // One open, two queued files: first uses `BeginStreaming`,
        // second uses `AppendStreaming` after the first finishes
        // -> two `streamingFinished` emits.
        mWindow->Opener()->Open({jsonFixture.Path(), logfmtFixture.Path()});
        while (finishedSpy.count() < 2)
        {
            QVERIFY2(finishedSpy.wait(60000), "both queued files must finish parsing");
        }
        QCoreApplication::processEvents();

        // Without per-file sniffing the logfmt lines would be parse
        // errors and never become rows.
        QVERIFY2(model->StreamingErrors().empty(), "mixed-format queue must not produce parse errors");
        QCOMPARE(model->rowCount(), jsonLines.size() + logfmtLines.size());
    }

    // Regression for the Append-while-streaming crash: Append while
    // a static streaming worker was in flight used to call
    // `AppendStreaming` and assert `!isRunning()`. The fix defers
    // the new files into `mPendingOpenFiles` so the next
    // `streamingFinished` picks them up.
    void TestAppendDuringActiveStreamingDefersInsteadOfCrashing()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        // Inflate fixture A so the first parse is still in flight
        // when the second file is opened. Short fixtures
        // would race the GUI thread on fast machines.
        QStringList fixtureLinesA;
        fixtureLinesA.reserve(500);
        for (int i = 0; i < 500; ++i)
        {
            fixtureLinesA.append(QStringLiteral(R"({"msg": "a-%1"})").arg(i));
        }
        const QStringList fixtureLinesB{
            QStringLiteral(R"({"msg": "b-0"})"),
            QStringLiteral(R"({"msg": "b-1"})"),
        };
        const TempJsonFile fixtureA(fixtureLinesA);
        const TempJsonFile fixtureB(fixtureLinesB);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        // First open arms the worker but does NOT wait. No events are
        // pumped before the second open: the session only ends on the
        // GUI thread, so it is still active however fast the worker is.
        mWindow->Opener()->Open({fixtureA.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(PumpUntilStreamingActive(model));

        // Second open is the regression case: with an in-flight
        // streaming worker, the file must defer onto
        // `mPendingOpenFiles` instead of tripping `AppendStreaming`'s
        // `!isRunning()` assert.
        mWindow->Opener()->Open({fixtureB.Path()}, SessionOpener::Mode::AddToTab);

        // Drain both `streamingFinished` events; the deferred file
        // produces a second one after the first worker terminates.
        while (finishedSpy.count() < 2)
        {
            QVERIFY2(finishedSpy.wait(60000), "both streaming sessions must finish");
        }
        QCoreApplication::processEvents();

        QCOMPARE(model->rowCount(), fixtureLinesA.size() + fixtureLinesB.size());

        // Both files land on the source descriptor in load order
        // despite the second open being deferred.
        const QTemporaryDir saved;
        QVERIFY(saved.isValid());
        const QString sessionPath = saved.filePath(QStringLiteral("appended_during_stream.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);

        const loglib::LogConfiguration probe = loglib::LoadConfiguration(sessionPath.toStdString());
        QVERIFY(probe.source.has_value());
        QCOMPARE(probe.source->locators.size(), static_cast<std::size_t>(2));
        QCOMPARE(QString::fromStdString(probe.source->locators[0].path), logapp::CanonicalDisplayPath(fixtureA.Path()));
        QCOMPARE(QString::fromStdString(probe.source->locators[1].path), logapp::CanonicalDisplayPath(fixtureB.Path()));
    }

    // Switching to live-tail mid-append-queue used to silently drop
    // the remaining queued files via the cancel-path `clear()`. The
    // fix snapshots the queue size, posts a status-bar hint, and
    // clears the queue explicitly before the reset.
    void TestOpenLogStreamSurfacesDiscardedQueuedFiles()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        // No events are pumped between the opens, so the second Append
        // queues into `mPendingOpenFiles`: the first session only ends
        // on the GUI thread, however fast its worker is.
        QStringList fixtureLinesA;
        fixtureLinesA.reserve(500);
        for (int i = 0; i < 500; ++i)
        {
            fixtureLinesA.append(QStringLiteral(R"({"msg": "discard-a-%1"})").arg(i));
        }
        const TempJsonFile fixtureA(fixtureLinesA);
        const TempJsonFile fixtureB({QStringLiteral(R"({"msg": "discard-b"})")});
        const TempJsonFile streamFixture({QStringLiteral(R"({"msg": "discard-stream"})")});

        const QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->Opener()->Open({fixtureA.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(PumpUntilStreamingActive(model));
        // Second open lands in `mPendingOpenFiles` because the
        // first session is still active.
        mWindow->Opener()->Open({fixtureB.Path()}, SessionOpener::Mode::AddToTab);

        mWindow->statusBar()->clearMessage();

        // Switch to live-tail while the append queue is primed.
        // The fix surfaces a discard hint; without it the queue is
        // silently cleared via the cancel-path inside Reset().
        mWindow->ActiveSession()->Loader()->OpenLiveTail(streamFixture.Path());
        QCoreApplication::processEvents();

        const QString message = mWindow->statusBar()->currentMessage();
        QVERIFY2(
            message.contains(QStringLiteral("queued file")),
            qPrintable(QStringLiteral("expected discard hint in status bar; got: '%1'").arg(message))
        );

        // fixtureB never streamed (discarded before the live-tail
        // took over). We only check the queue drop, not the
        // live-tail row count.
        const bool seesFixtureB = [&] {
            const int rows = model->rowCount();
            for (int r = 0; r < rows; ++r)
            {
                const QModelIndex idx = model->index(r, 0);
                if (model->data(idx, Qt::DisplayRole).toString().contains(QStringLiteral("discard-b")))
                {
                    return true;
                }
            }
            return false;
        }();
        QVERIFY2(!seesFixtureB, "discarded queued file's rows must not be in the model");
    }

    // Transparent decompression happy path: a gzip JSONL fixture
    // streams through the full open pipeline (sniff -> decompress
    // -> continue -> parse). Pins row count, the source locator
    // (original .gz path, not the temp file), and detected format.
    void TestOpenCompressedFileDecodesAndStreams()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);
        // Skip the potential progress dialog on slow runners.

        // 500 lines: well below `DECOMPRESSION_DIALOG_DEFER_MS` on
        // any runner but still large enough that decompression is
        // genuinely async (worker + queued `finished` callout).
        QStringList fixtureLines;
        fixtureLines.reserve(500);
        for (int i = 0; i < 500; ++i)
        {
            fixtureLines.append(QStringLiteral(R"({"idx": %1, "msg": "compressed-happy-%1"})").arg(i));
        }
        QByteArray uncompressed;
        for (const QString &line : fixtureLines)
        {
            uncompressed.append(line.toUtf8());
            uncompressed.append('\n');
        }
        const QByteArray gzipped = GzipCompressForTest(uncompressed);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString path = tempDir.filePath(QStringLiteral("happy.jsonl.gz"));
        WriteBinaryForTest(path, gzipped);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->Opener()->Open({path});
        // The decompression flag must be set synchronously (before
        // any events pump). Same precondition as the Append-during-
        // decompression regression; fixture size ensures it holds.
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->IsOpeningFile(),
            "gzip open must arm the async decompression worker synchronously; without this precondition the "
            "append-during-decompression regression below is silently vacuous"
        );

        while (finishedSpy.count() < 1)
        {
            QVERIFY2(finishedSpy.wait(60000), "compressed open must produce a streamingFinished event");
        }
        QCoreApplication::processEvents();

        QCOMPARE(model->rowCount(), fixtureLines.size());

        // Session locator must be the ORIGINAL compressed path --
        // the temp file is a per-open implementation detail and must
        // never appear in a persisted descriptor.
        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString sessionPath = savedDir.filePath(QStringLiteral("compressed_happy.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);

        const loglib::LogConfiguration probe = loglib::LoadConfiguration(sessionPath.toStdString());
        QVERIFY(probe.source.has_value());
        QCOMPARE(probe.source->locators.size(), static_cast<std::size_t>(1));
        QCOMPARE(QString::fromStdString(probe.source->locators.front().path), logapp::CanonicalDisplayPath(path));
        // Format sniff runs on the DECOMPRESSED bytes -- extension
        // (`.jsonl.gz`) must not fool the classifier.
        QCOMPARE(probe.source->format.format, loglib::LogFormat::Json);
    }

    // Regression: appending during an in-flight decompression must
    // queue behind the worker instead of racing it. Pre-fix, this
    // either wiped the Append's rows (decompression's `BeginStreaming`
    // finished second) or tripped `AppendStreaming`'s assert
    // (`!mStreamingWatcher->isRunning()`) when it finished first. The
    // append lands after the decompressed file; total = sum of both.
    void TestAppendDuringDecompressionQueuesBehindWorker()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        // Same 500-line gzip fixture as the happy-path test above.
        QStringList gzipLines;
        gzipLines.reserve(500);
        for (int i = 0; i < 500; ++i)
        {
            gzipLines.append(QStringLiteral(R"({"idx": %1, "msg": "gz-%1"})").arg(i));
        }
        QByteArray uncompressed;
        for (const QString &line : gzipLines)
        {
            uncompressed.append(line.toUtf8());
            uncompressed.append('\n');
        }
        const QByteArray gzipped = GzipCompressForTest(uncompressed);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString gzipPath = tempDir.filePath(QStringLiteral("first.jsonl.gz"));
        WriteBinaryForTest(gzipPath, gzipped);

        const QStringList appendLines{
            QStringLiteral(R"({"idx": 0, "msg": "append-0"})"),
            QStringLiteral(R"({"idx": 1, "msg": "append-1"})"),
            QStringLiteral(R"({"idx": 2, "msg": "append-2"})"),
        };
        const TempJsonFile appendFixture(appendLines);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        // Step 1: arm the compressed open WITHOUT pumping events so
        // the append races a synchronously-armed decompression worker
        // (deterministic timing).
        mWindow->Opener()->Open({gzipPath});
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->IsOpeningFile(),
            "test precondition: gzip decompression must be in flight before the append call lands"
        );

        // Step 2: append while the guard above still holds. Pre-fix,
        // this would either clobber `mPendingOpenFiles` and race
        // `BeginStreaming` (row loss when decompression resets the
        // model), or fall through and dispatch a second worker that
        // tripped `AppendStreaming`'s assert.
        mWindow->Opener()->Open({appendFixture.Path()}, SessionOpener::Mode::AddToTab);
        // Append must have taken the "queue" branch; only the
        // finished / cancel slots clear the flag, and neither runs
        // synchronously here.
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->IsOpeningFile(),
            "Append during in-flight decompression must not cancel the pending worker; the guard should defer "
            "the append into mPendingOpenFiles and leave the decompression running"
        );

        // Two files -> two `streamingFinished` events (decompressed
        // first, then the uncompressed append).
        while (finishedSpy.count() < 2)
        {
            QVERIFY2(finishedSpy.wait(60000), "both compressed + appended sessions must finish");
        }
        QCoreApplication::processEvents();

        // Row-count == sum of both files (row-loss would leave only one).
        QCOMPARE(model->rowCount(), gzipLines.size() + appendLines.size());

        // Locators must preserve load order and be the ORIGINAL
        // user-facing paths (not the decompressed temp file).
        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString sessionPath = savedDir.filePath(QStringLiteral("append_during_decompression.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);

        const loglib::LogConfiguration probe = loglib::LoadConfiguration(sessionPath.toStdString());
        QVERIFY(probe.source.has_value());
        QCOMPARE(probe.source->locators.size(), static_cast<std::size_t>(2));
        QCOMPARE(QString::fromStdString(probe.source->locators[0].path), logapp::CanonicalDisplayPath(gzipPath));
        QCOMPARE(
            QString::fromStdString(probe.source->locators[1].path), logapp::CanonicalDisplayPath(appendFixture.Path())
        );
    }

    // Regression: a compressed file queued behind an uncompressed
    // one used to wipe the prior file's rows. Pre-fix flow:
    // `OnStreamingFinished(Success)` chained to
    // `StreamNextPendingFile`, which dispatched decompression and
    // returned; the "streaming active?" guard was then false (only
    // a decompression worker was running), so the session counted as
    // finished and the next file replaced the rows of the first one.
    void TestQueuedCompressedFollowUpKeepsPriorRows()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        // Uncompressed fixture large enough that its parse is still
        // running when the Append lands (same precondition as
        // `TestAppendDuringActiveStreamingDefersInsteadOfCrashing`).
        QStringList fixtureLinesA;
        fixtureLinesA.reserve(500);
        for (int i = 0; i < 500; ++i)
        {
            fixtureLinesA.append(QStringLiteral(R"({"idx": %1, "msg": "chain-a-%1"})").arg(i));
        }
        const TempJsonFile uncompressedFixture(fixtureLinesA);

        // Compressed follow-up: any size works, keep it short.
        const QStringList gzipLines{
            QStringLiteral(R"({"idx": 0, "msg": "chain-b-0"})"),
            QStringLiteral(R"({"idx": 1, "msg": "chain-b-1"})"),
            QStringLiteral(R"({"idx": 2, "msg": "chain-b-2"})"),
        };
        QByteArray uncompressedGz;
        for (const QString &line : gzipLines)
        {
            uncompressedGz.append(line.toUtf8());
            uncompressedGz.append('\n');
        }
        const QByteArray gzipped = GzipCompressForTest(uncompressedGz);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString gzipPath = tempDir.filePath(QStringLiteral("second.jsonl.gz"));
        WriteBinaryForTest(gzipPath, gzipped);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        // Step 1: arm the uncompressed open and pump so the parse
        // worker actually starts.
        mWindow->Opener()->Open({uncompressedFixture.Path()}, SessionOpener::Mode::AddToTab);
        QCoreApplication::processEvents();

        // Step 2: append the gzip while the parse is still running;
        // it queues in `mPendingOpenFiles`.
        mWindow->Opener()->Open({gzipPath}, SessionOpener::Mode::AddToTab);

        // Both files land in load order. Pre-fix, the gzip's
        // `BeginStreaming` (taken because teardown had set Idle)
        // would wipe the uncompressed rows.
        while (finishedSpy.count() < 2)
        {
            QVERIFY2(finishedSpy.wait(60000), "both queued sessions must finish");
        }
        QCoreApplication::processEvents();

        QCOMPARE(model->rowCount(), fixtureLinesA.size() + gzipLines.size());

        // Locators in load order; both must be the ORIGINAL paths
        // (not the decompressed temp file).
        const QTemporaryDir savedDir;
        QVERIFY(savedDir.isValid());
        const QString sessionPath = savedDir.filePath(QStringLiteral("queued_compressed_follow_up.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);

        const loglib::LogConfiguration probe = loglib::LoadConfiguration(sessionPath.toStdString());
        QVERIFY(probe.source.has_value());
        QCOMPARE(probe.source->locators.size(), static_cast<std::size_t>(2));
        QCOMPARE(
            QString::fromStdString(probe.source->locators[0].path),
            logapp::CanonicalDisplayPath(uncompressedFixture.Path())
        );
        QCOMPARE(QString::fromStdString(probe.source->locators[1].path), logapp::CanonicalDisplayPath(gzipPath));
    }

    // Cancel-path regression. Verifies a stop mid-decompression
    // unwinds cleanly:
    //   - flag flips back to false;
    //   - no `streamingFinished` (nothing was ever armed on the
    //     model; a spurious event would mean cancel accidentally
    //     took the BeginStreaming path);
    //   - no rows in the model;
    //   - a subsequent open still works.
    //
    // Cancels through the loader, because the dialog with the Cancel
    // button appears only after a delay.
    void TestCancelDecompressionUnwindsCleanly()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        // Big enough that the worker is usually still running when
        // the cancel lands. The result is the same if it is not.
        QByteArray uncompressed;
        uncompressed.reserve(3'000'000);
        const QString pad =
            QStringLiteral("padding-payload-so-the-input-stream-is-big-enough-that-cancel-lands-before-completion");
        for (int i = 0; i < 20000; ++i)
        {
            uncompressed.append(QStringLiteral(R"({"idx": %1, "msg": "%2-%1"})").arg(i).arg(pad).toUtf8());
            uncompressed.append('\n');
        }
        const QByteArray gzipped = GzipCompressForTest(uncompressed);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString gzipPath = tempDir.filePath(QStringLiteral("cancel.jsonl.gz"));
        WriteBinaryForTest(gzipPath, gzipped);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->Opener()->Open({gzipPath});
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->IsOpeningFile(),
            "precondition: decompression worker must be armed synchronously so the cancel has a target"
        );

        // Trip the stop token. Worker unwinds on its next
        // `ObservePoll`; finished slot posts the toast, returns idle.
        mWindow->ActiveSession()->Loader()->RequestStop();

        // Pump until the flag clears (10 s headroom).
        QTRY_VERIFY_WITH_TIMEOUT(!mWindow->ActiveSession()->Loader()->IsOpeningFile(), 60000);

        // Cancel must NOT surface as `streamingFinished`: nothing
        // ever armed the model watcher. A non-zero count means the
        // cancel path is accidentally starting a parse session.
        QCOMPARE(finishedSpy.count(), 0);
        QCOMPARE(model->rowCount(), 0);

        // Pipeline must remain usable. Follow-up on a different
        // file exercises the full open path from a clean slate, so
        // residual state (dangling watcher, a source in the wrong
        // state) surfaces as either no finish event
        // or rows leaking into the cancelled session.
        const QStringList followUpLines{
            QStringLiteral(R"({"idx": 0, "msg": "after-cancel-0"})"),
            QStringLiteral(R"({"idx": 1, "msg": "after-cancel-1"})"),
        };
        const TempJsonFile followUp(followUpLines);
        mWindow->Opener()->Open({followUp.Path()});
        QVERIFY2(finishedSpy.wait(60000), "follow-up open after cancel must produce a streamingFinished event");
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), followUpLines.size());
    }

    /** A cancel that comes when the worker is done, but before the window has handled that, still stops the open. */
    void TestCancelAfterDecompressionFinishedStopsTheOpen()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString gzipPath = tempDir.filePath(QStringLiteral("late_cancel.jsonl.gz"));
        WriteBinaryForTest(gzipPath, GzipCompressForTest(QByteArrayLiteral("{\"idx\": 0}\n{\"idx\": 1}\n")));

        const QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        mWindow->Opener()->Open({gzipPath});
        LogSession *session = mWindow->ActiveSession();
        QVERIFY(session != nullptr);

        // This blocks without handling events, so the window does not know yet that the worker is done.
        QVERIFY(QThreadPool::globalInstance()->waitForDone(60000));
        QVERIFY(session->Loader()->IsOpeningFile());
        mWindow->ActiveSession()->Loader()->RequestStop();

        QTRY_VERIFY_WITH_TIMEOUT(!session->Loader()->IsOpeningFile(), 60000);
        QCOMPARE(finishedSpy.count(), 0);
        QCOMPARE(model->rowCount(), 0);
        QVERIFY(!model->IsStreamingActive());
    }

    // A cancel that lands after the worker has read part of the input stops the open: nothing is parsed, the
    // session goes idle, and the unpacked copy is removed so a later open starts clean.
    void TestCancelMidDecompressionStopsTheOpen()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        // Text that does not compress well, so the compressed file is read over many chunks.
        QByteArray uncompressed;
        uncompressed.reserve(60'000'000);
        QRandomGenerator random(12345);
        for (int i = 0; i < 200000; ++i)
        {
            uncompressed.append("{\"idx\": ");
            uncompressed.append(QByteArray::number(i));
            uncompressed.append(", \"msg\": \"");
            for (int word = 0; word < 25; ++word)
            {
                uncompressed.append(QByteArray::number(random.generate(), 16));
            }
            uncompressed.append("\"}\n");
        }

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString gzipPath = tempDir.filePath(QStringLiteral("mid_cancel.jsonl.gz"));
        WriteBinaryForTest(gzipPath, GzipCompressForTest(uncompressed));

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        mWindow->Opener()->Open({gzipPath});
        LogSession *session = mWindow->ActiveSession();
        QVERIFY(session != nullptr);

        // The worker reports progress between input chunks, so a non-zero count means it is inside the file.
        QVERIFY(
            test_common::WaitUntil(
                [session] {
                    QCoreApplication::processEvents();
                    return session->Loader()->BytesRead() > 0 || !session->Loader()->IsOpeningFile();
                },
                std::chrono::milliseconds{60000},
                std::chrono::milliseconds{1}
            )
        );
        QVERIFY2(
            mWindow->ActiveSession()->Loader()->IsOpeningFile(),
            "the open must still be running when the cancel arrives"
        );
        QVERIFY(session->Loader()->BytesRead() < session->Loader()->BytesTotal());

        mWindow->ActiveSession()->Loader()->RequestStop();
        QVERIFY(test_common::WaitUntil([this] {
            QCoreApplication::processEvents();
            return !mWindow->ActiveSession()->Loader()->IsOpeningFile();
        }));

        QCOMPARE(finishedSpy.count(), 0);
        QCOMPARE(model->rowCount(), 0);
        QVERIFY(!session->Loader()->HasOpenErrors());
        QVERIFY(mWindow->statusBar()->currentMessage().contains(QStringLiteral("cancelled")));

        const TempJsonFile followUp({QStringLiteral(R"({"idx": 0, "msg": "after-mid-cancel"})")});
        mWindow->Opener()->Open({followUp.Path()});
        QVERIFY(finishedSpy.wait(60000));
        QCOMPARE(model->rowCount(), 1);
    }

    // A path with the bundle extension is a session bundle whatever its content. A plain log under that name fails with
    // the library's message and opens no rows.
    void TestBundleExtensionOnPlainFileFailsWithLibraryError()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        ParseErrorModel *const errors = mWindow->ActiveSession()->ParseErrors();
        errors->Reset();

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString bundlePath = tempDir.filePath(QStringLiteral("plain.slvbundle"));
        WriteBinaryForTest(bundlePath, QByteArrayLiteral("{\"idx\": 0, \"msg\": \"not a bundle\"}\n"));

        const QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        mWindow->Opener()->Open({bundlePath});
        QVERIFY(test_common::WaitUntil([this] {
            QCoreApplication::processEvents();
            return !mWindow->ActiveSession()->Loader()->IsOpeningFile() && !FailureText().isEmpty();
        }));

        QCOMPARE(model->rowCount(), 0);
        QCOMPARE(finishedSpy.count(), 0);
        QCOMPARE(errors->ErrorCount(), 0);
        const QString text = FailureText();
        QVERIFY2(text.startsWith(QStringLiteral("Could not open \"plain.slvbundle\": ")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("is not a valid session bundle")), qPrintable(text));
    }

    // Regression: a decompression failure at the end of a multi-file
    // queue used to be silently lost. Pre-fix, opening `[good.log,
    // corrupt.gz]` in Append ended with the error never shown and
    // the tab stuck at "Parsing corrupt.gz". The error must be
    // reported, the source must be finished, and the rows stay.
    void TestChainTerminalDecompressionFailureSurfacesError()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        ParseErrorModel *const errors = mWindow->ActiveSession()->ParseErrors();
        errors->Reset();
        const int startingErrorCount = errors->ErrorCount();

        // 500-line uncompressed fixture so its parse is still
        // running when the corrupt .gz Append lands (short fixtures
        // drain first and hit the fresh-open path, not the chain
        // path this regression targets).
        QStringList uncompressedLines;
        uncompressedLines.reserve(500);
        for (int i = 0; i < 500; ++i)
        {
            uncompressedLines.append(QStringLiteral(R"({"idx": %1, "msg": "good-%1"})").arg(i));
        }
        const TempJsonFile uncompressedFixture(uncompressedLines);

        // Valid gzip magic + header, truncated deflate stream ->
        // sniff routes to gzip, decoder errors on premature EOF.
        const QByteArray validGzip =
            GzipCompressForTest(QByteArrayLiteral(R"({"idx": 0, "msg": "will-not-survive-truncation"})"));
        QVERIFY2(validGzip.size() > 12, "gzip helper must produce a real stream (magic + header + payload + footer)");
        const QByteArray corruptGzip = validGzip.left(12);

        const QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString gzipPath = tempDir.filePath(QStringLiteral("chain_terminal_corrupt.jsonl.gz"));
        WriteBinaryForTest(gzipPath, corruptGzip);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        // Arm the uncompressed open and pump so the parse starts.
        mWindow->Opener()->Open({uncompressedFixture.Path()}, SessionOpener::Mode::AddToTab);
        QCoreApplication::processEvents();

        // Append the corrupt .gz while the parse is running --
        // queues in `mPendingOpenFiles`.
        mWindow->Opener()->Open({gzipPath}, SessionOpener::Mode::AddToTab);

        // Wait for `good.log` to finish (chains into decompression). A
        // fast parse may already have finished while events were pumped
        // above, so check the count rather than wait for a new signal.
        QTRY_VERIFY2_WITH_TIMEOUT(
            finishedSpy.count() >= 1, "first file must reach terminal state before the chain kicks in", 10000
        );
        // Drive events until the chained decompression fails and the
        // pipeline settles. `IsStreamingActive` clears when
        // `good.log` finishes, so also gate on the decompression flag.
        QTRY_VERIFY_WITH_TIMEOUT(!mWindow->ActiveSession()->Loader()->IsOpeningFile(), 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!model->IsStreamingActive(), 60000);
        QCoreApplication::processEvents();

        // Prior rows survive (the bug was silent-error-loss, not
        // row-loss; assertion here for intent).
        QCOMPARE(model->rowCount(), uncompressedLines.size());

        // The failure names the file, and is not a parse error.
        QCOMPARE(errors->ErrorCount(), startingErrorCount);
        const QString text = FailureText();
        QVERIFY2(text.contains(QStringLiteral("chain_terminal_corrupt.jsonl.gz")), qPrintable(text));

        // Regression assertion #3: the pipeline must be usable
        // again after the chain-terminal failure. Pre-fix,
        // the source still counted as loading with no live worker
        // and the configuration UI stayed disabled. Re-arming a
        // fresh session via Append (which follows the "no active
        // session" branch in `StartStreamingOpenQueue`) would
        // succeed either way, but the *observable* stuckness is
        // the streaming label / session mode -- so we exercise
        // that indirectly by opening a follow-up and confirming
        // its rows land on top (append onto the surviving
        // session, not a wedged Replace that clears them).
        const QStringList followUpLines{QStringLiteral(R"({"idx": 0, "msg": "after-chain-failure"})")};
        const TempJsonFile followUp(followUpLines);
        mWindow->Opener()->Open({followUp.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY2(finishedSpy.wait(60000), "follow-up open after chain-terminal failure must produce streamingFinished");
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), uncompressedLines.size() + followUpLines.size());
    }

    // `actionNewSession` clears rows, runtime filters, the persisted
    // column configuration, and session mode. Reached through
    // `findChild<QAction*>("actionNewSession")` so the action wiring
    // is covered too.
    void TestNewSessionActionResetsState()
    {
        auto *model = mWindow->ActiveSession()->Model();
        QVERIFY(model != nullptr);

        // Two distinct keys so the auto-detector materialises at
        // least two columns; NewSession must wipe both.
        const QStringList fixtureLines{
            QStringLiteral(R"({"category": "info", "msg": "x-0"})"),
            QStringLiteral(R"({"category": "warn", "msg": "x-1"})"),
        };
        const TempJsonFile fixture(fixtureLines);

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());
        mWindow->Opener()->Open({fixture.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();
        QCOMPARE(model->rowCount(), fixtureLines.size());
        QVERIFY2(model->columnCount() >= 2, "fixture must auto-detect at least the two JSON keys as columns");

        // Apply a sort so NewSession has something to clear --
        // otherwise the post-condition holds trivially.
        const int categoryCol = ColumnByHeader(*model, QStringLiteral("category"));
        QVERIFY2(categoryCol >= 0, "category column must exist after streaming");
        mWindow->findChild<LogTableView *>()->sortByColumn(categoryCol, Qt::DescendingOrder);
        QCoreApplication::processEvents();
        QCOMPARE(mWindow->ActiveSession()->FilterProxy()->SortColumn(), categoryCol);

        auto *action = mWindow->findChild<QAction *>(QStringLiteral("actionNewSession"));
        QVERIFY2(action != nullptr, "actionNewSession must be reachable via objectName");
        action->trigger();
        QCoreApplication::processEvents();

        // Rows, columns, runtime filters gone; sort cleared.
        QCOMPARE(model->rowCount(), 0);
        QCOMPARE(model->columnCount(), 0);
        QVERIFY2(model->Layout().Columns().empty(), "New Session must clear the persisted column configuration");
        QVERIFY2(mWindow->ActiveSession()->Filters().ById().empty(), "New Session must clear the runtime filter map");
        QCOMPARE(mWindow->ActiveSession()->FilterProxy()->SortColumn(), -1);

        // SaveSession on the cleared state writes no source, empty
        // columns / filters arrays, and the default sort.
        const QTemporaryDir saved;
        QVERIFY(saved.isValid());
        const QString sessionPath = saved.filePath(QStringLiteral("new-session.json"));
        mWindow->ActiveSession()->SaveToFile(sessionPath, loglib::SaveScope::Full);
        const loglib::LogConfiguration probe = loglib::LoadConfiguration(sessionPath.toStdString());
        QVERIFY2(!probe.source.has_value(), "New Session must clear the source descriptor");
        QVERIFY2(probe.columns.empty(), "New Session saved JSON must have no columns");
        QVERIFY2(
            loglib::AcceptsEverything(probe.view.expression), "New Session saved JSON must have no filter expression"
        );
        QVERIFY(probe.view.sort.columnKeys.empty());
    }

    // A Boolean filter with both sides selected renders its menu title as `"true, false"`.
    void TestBooleanFilterMenuTitleCanonicalOrder()
    {
        QStringList lines;
        lines.reserve(60);
        for (int i = 0; i < 60; ++i)
        {
            lines.append(QStringLiteral(R"({"flag": %1})").arg(i % 2 == 0 ? "true" : "false"));
        }
        const TempJsonFile fixture(lines);

        auto *model = mWindow->findChild<LogModel *>();
        QVERIFY2(model != nullptr, "MainWindow must own a LogModel");

        QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *fileSourcePtr = fileSource.get();
        const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));

        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.threads = 1;
        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
        QVERIFY2(finishedSpy.count() > 0 || finishedSpy.wait(60000), "streamingFinished must arrive");

        const int flagCol = ColumnByHeader(*model, QStringLiteral("flag"));
        QVERIFY2(flagCol >= 0, "flag column must exist");
        QCOMPARE(model->Layout().Columns()[static_cast<size_t>(flagCol)].type, loglib::ColumnType::Boolean);

        const QString filterId = QStringLiteral("bool-canonical-title");
        SetFilter(
            mWindow->ActiveSession(),
            filterId,
            flagCol,
            loglib::BooleanCondition{.includeTrue = true, .includeFalse = true}
        );
        QCoreApplication::processEvents();

        const auto findFilterMenuAction = [&](const QString &id) -> QAction * {
            const auto *menu = mWindow->findChild<QMenu *>(QStringLiteral("menuFilters"));
            if (menu == nullptr)
            {
                return nullptr;
            }
            for (QAction *action : menu->actions())
            {
                if (action->data().toString() == id)
                {
                    return action;
                }
            }
            return nullptr;
        };

        const QAction *action = findFilterMenuAction(filterId);
        QVERIFY2(action != nullptr, "Boolean filter must have a menu entry");
        QCOMPARE(action->text(), QStringLiteral("true, false"));

        // Single-side sanity: "false only" must render as just
        // "false" (no leftover "true, " from a stale code path).
        const QString falseOnlyId = QStringLiteral("bool-canonical-title-false");
        SetFilter(
            mWindow->ActiveSession(),
            falseOnlyId,
            flagCol,
            loglib::BooleanCondition{.includeTrue = false, .includeFalse = true}
        );
        QCoreApplication::processEvents();
        const QAction *falseAction = findFilterMenuAction(falseOnlyId);
        QVERIFY2(falseAction != nullptr, "false-only Boolean filter must have a menu entry");
        QCOMPARE(falseAction->text(), QStringLiteral("false"));

        model->EndStreaming(false);
    }

    // Switching from a static session to a live-tail stream must
    // flush unsaved post-`streamingFinished` edits to the recents
    // JSON before the destructive `mModel->Reset()`. Witnessed via
    // a `changed` signal tick on the pre-reset flush.
    void TestOpenLogStreamFlushesPriorStaticSessionEdits()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        // Stage 1: open a static session and let it auto-save.
        // Drain `changed` before the assertion window.
        const TempJsonFile staticFixture({QStringLiteral(R"({"msg": "static"})")});
        QSignalSpy finishedSpy(wired->ActiveSession()->Model(), &LogModel::streamingFinished);
        wired->Opener()->Open({staticFixture.Path()}, SessionOpener::Mode::AddToTab);
        QVERIFY(finishedSpy.wait(60000));
        QCoreApplication::processEvents();

        QCOMPARE(manager.Recent().size(), 1);
        const QString staticUuid = wired->ActiveSession()->SessionId();
        QVERIFY(!staticUuid.isEmpty());

        const QSignalSpy changedSpy(&manager, &SessionStore::recentChanged);
        QVERIFY(changedSpy.isValid());

        // Stage 2: switch to live-tail. The fix calls
        // `AutoSaveSessionSnapshot(false)` on the outgoing session
        // before the reset, firing `changed` once.
        const TempJsonFile streamFixture({QStringLiteral(R"({"msg": "stream-seed"})")});
        wired->ActiveSession()->Loader()->OpenLiveTail(streamFixture.Path());
        QCoreApplication::processEvents();

        QVERIFY2(
            changedSpy.count() >= 1, "OpenLogStream must flush the outgoing static session before resetting the model"
        );

        // The static entry survives, and the followed file has an
        // entry of its own, so a follow-up flush does not silently
        // rewrite the static one.
        const QString streamUuid = wired->ActiveSession()->SessionId();
        QVERIFY(!streamUuid.isEmpty());
        QCOMPARE(manager.Recent().size(), 2);
        QCOMPARE(manager.Recent().front().id, streamUuid);
        QCOMPARE(manager.Recent().back().id, staticUuid);
    }
};

QTEST_MAIN(SessionOpenerWindowTest)
#include "session_opener_window_test.moc"
