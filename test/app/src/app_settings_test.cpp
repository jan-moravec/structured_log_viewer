/**
 * Tests AppSettings and the remembered state, which share the settings file.
 */
#include "settings/app_settings.hpp"
#include "settings/remembered_state.hpp"
#include "test_window.hpp"

#include <loglib/core/stream_line_source.hpp>

#include <QDir>
#include <QFile>
#include <QObject>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>
#include <QTest>

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class AppSettingsTest : public QObject
{
    Q_OBJECT

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    static void init()
    {
        QSettings().clear();
    }

    static void TestFirstStartUsesTheDefaults()
    {
        const AppSettings settings;
        QCOMPARE(settings.RetentionLines(), loglib::DEFAULT_RETENTION_LINES);
        QVERIFY(!settings.StreamNewestFirst());
        QVERIFY(!settings.FileNewestFirst());
        QVERIFY(settings.Theme().isEmpty());
        QVERIFY(settings.ShowLevelIcons());
        QVERIFY(!settings.HighContrastLevels());
        QVERIFY(settings.CompactRows());
        QVERIFY(settings.ShowOverviewRail());
        QCOMPARE(settings.OverviewRailWidth(), OverviewRailWidthMode::Medium);
        QCOMPARE(settings.LogFont(), LogFontChoice{});
        QVERIFY(settings.AutoDetectRotatedHistory());
        QVERIFY(settings.RestoreLastSession());
        QVERIFY(settings.ListenAgainAtStart());
        QCOMPARE(settings.MaxRecentSessions(), AppSettings::DEFAULT_MAX_RECENT_SESSIONS);
    }

    static void TestTheNextStartSeesTheChanges()
    {
        AppSettings before;
        before.SetRetentionLines(loglib::MIN_RETENTION_LINES);
        before.SetStreamNewestFirst(true);
        before.SetFileNewestFirst(true);
        before.SetTheme(QStringLiteral("Dark"));
        before.SetShowLevelIcons(false);
        before.SetHighContrastLevels(true);
        before.SetCompactRows(false);
        before.SetShowOverviewRail(false);
        before.SetOverviewRailWidth(OverviewRailWidthMode::Wide);
        const LogFontChoice font{.kind = LogFontKind::Custom, .family = QStringLiteral("Fira Code"), .pointSize = 14};
        before.SetLogFont(font);
        before.SetAutoDetectRotatedHistory(false);
        before.SetRestoreLastSession(false);
        before.SetListenAgainAtStart(false);
        before.SetMaxRecentSessions(7);

        const AppSettings after;
        QCOMPARE(after.RetentionLines(), loglib::MIN_RETENTION_LINES);
        QVERIFY(after.StreamNewestFirst());
        QVERIFY(after.FileNewestFirst());
        QCOMPARE(after.Theme(), QStringLiteral("Dark"));
        QVERIFY(!after.ShowLevelIcons());
        QVERIFY(after.HighContrastLevels());
        QVERIFY(!after.CompactRows());
        QVERIFY(!after.ShowOverviewRail());
        QCOMPARE(after.OverviewRailWidth(), OverviewRailWidthMode::Wide);
        QCOMPARE(after.LogFont(), font);
        QVERIFY(!after.AutoDetectRotatedHistory());
        QVERIFY(!after.RestoreLastSession());
        QVERIFY(!after.ListenAgainAtStart());
        QCOMPARE(after.MaxRecentSessions(), 7);
    }

    /** The keys must stay, or an update of the program would forget the preferences. */
    static void TestKeysOfEarlierVersionsAreRead()
    {
        QSettings saved;
        saved.setValue(QStringLiteral("streaming/retentionLines"), 5000);
        saved.setValue(QStringLiteral("streaming/newestFirst"), true);
        saved.setValue(QStringLiteral("static/newestFirst"), true);
        saved.setValue(QStringLiteral("theme/active"), QStringLiteral("Light"));
        saved.setValue(QStringLiteral("ui/showLevelIcons"), false);
        saved.setValue(QStringLiteral("ui/highContrastLevels"), true);
        saved.setValue(QStringLiteral("ui/showOverviewRail"), false);
        saved.setValue(QStringLiteral("ui/overviewRailWidth"), QStringLiteral("narrow"));
        saved.setValue(QStringLiteral("ui/autoDetectRotatedHistory"), false);
        saved.setValue(QStringLiteral("recentSessions/restoreLastSessionOnLaunch"), false);
        saved.setValue(QStringLiteral("recentSessions/maxEntries"), 9);

        const AppSettings settings;
        QCOMPARE(settings.RetentionLines(), std::size_t{5000});
        QVERIFY(settings.StreamNewestFirst());
        QVERIFY(settings.FileNewestFirst());
        QCOMPARE(settings.Theme(), QStringLiteral("Light"));
        QVERIFY(!settings.ShowLevelIcons());
        QVERIFY(settings.HighContrastLevels());
        QVERIFY(!settings.ShowOverviewRail());
        QCOMPARE(settings.OverviewRailWidth(), OverviewRailWidthMode::Narrow);
        QVERIFY(!settings.AutoDetectRotatedHistory());
        QVERIFY(!settings.RestoreLastSession());
        QCOMPARE(settings.MaxRecentSessions(), 9);
    }

    static void TestDamagedValuesGiveTheDefaults()
    {
        QSettings saved;
        saved.setValue(QStringLiteral("streaming/retentionLines"), QStringLiteral("many"));
        saved.setValue(QStringLiteral("ui/overviewRailWidth"), QStringLiteral("huge"));
        saved.setValue(QStringLiteral("recentSessions/maxEntries"), QStringLiteral("some"));
        // A custom font without a name.
        saved.setValue(QStringLiteral("ui/logFont"), QStringLiteral("custom"));
        saved.setValue(QStringLiteral("ui/logFontSize"), 500);

        const AppSettings settings;
        QCOMPARE(settings.RetentionLines(), loglib::DEFAULT_RETENTION_LINES);
        QCOMPARE(settings.OverviewRailWidth(), OverviewRailWidthMode::Medium);
        QCOMPARE(settings.MaxRecentSessions(), AppSettings::DEFAULT_MAX_RECENT_SESSIONS);
        QCOMPARE(settings.LogFont(), LogFontChoice{});
    }

    static void TestNumbersStayInTheirRange()
    {
        AppSettings settings;
        settings.SetRetentionLines(1);
        QCOMPARE(settings.RetentionLines(), loglib::MIN_RETENTION_LINES);
        settings.SetRetentionLines(loglib::MAX_RETENTION_LINES + 1);
        QCOMPARE(settings.RetentionLines(), loglib::MAX_RETENTION_LINES);
        settings.SetMaxRecentSessions(0);
        QCOMPARE(settings.MaxRecentSessions(), AppSettings::LOWEST_MAX_RECENT_SESSIONS);
        settings.SetMaxRecentSessions(AppSettings::HIGHEST_MAX_RECENT_SESSIONS + 1);
        QCOMPARE(settings.MaxRecentSessions(), AppSettings::HIGHEST_MAX_RECENT_SESSIONS);
        LogFontChoice font;
        font.pointSize = AppSettings::LOWEST_LOG_FONT_SIZE - 1;
        settings.SetLogFont(font);
        QCOMPARE(settings.LogFont().pointSize, AppSettings::LOWEST_LOG_FONT_SIZE);
        font.pointSize = AppSettings::HIGHEST_LOG_FONT_SIZE + 1;
        settings.SetLogFont(font);
        QCOMPARE(settings.LogFont().pointSize, AppSettings::HIGHEST_LOG_FONT_SIZE);
    }

    static void TestOnlyAChangeIsReported()
    {
        AppSettings settings;
        const QSignalSpy icons(&settings, &AppSettings::showLevelIconsChanged);
        const QSignalSpy retention(&settings, &AppSettings::retentionLinesChanged);
        settings.SetShowLevelIcons(true);
        settings.SetRetentionLines(loglib::DEFAULT_RETENTION_LINES);
        QCOMPARE(icons.count(), 0);
        QCOMPARE(retention.count(), 0);

        settings.SetShowLevelIcons(false);
        settings.SetRetentionLines(1);
        QCOMPARE(icons.count(), 1);
        QCOMPARE(icons.first().first().toBool(), false);
        QCOMPARE(retention.count(), 1);
        QCOMPARE(retention.first().first().value<std::size_t>(), loglib::MIN_RETENTION_LINES);
    }

    static void TestFoldersThatAreGoneAreNotOffered()
    {
        const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        QCOMPARE(remembered::OpenFolder(), documents);
        QCOMPARE(remembered::ExportFolder(), documents);

        const QTemporaryDir opened;
        remembered::RememberOpenFolderOf(opened.filePath(QStringLiteral("log.jsonl")));
        QCOMPARE(remembered::OpenFolder(), QDir(opened.path()).absolutePath());
        QCOMPARE(remembered::ExportFolder(), remembered::OpenFolder());
        {
            const QTemporaryDir exported;
            remembered::RememberExportFolderOf(exported.filePath(QStringLiteral("rows.csv")));
            QCOMPARE(remembered::ExportFolder(), QDir(exported.path()).absolutePath());
            QCOMPARE(remembered::OpenFolder(), QDir(opened.path()).absolutePath());
        }
        QCOMPARE(remembered::ExportFolder(), remembered::OpenFolder());
    }

    static void TestDialogsBeginWithTheLastInput()
    {
        const remembered::ExportChoices exportDefaults{.format = 1, .includeHeader = true, .includeHidden = true};
        QCOMPARE(remembered::LoadExportChoices(exportDefaults).format, 1);
        QVERIFY(remembered::LoadExportChoices(exportDefaults).includeHidden);
        remembered::SaveExportChoices({.format = 2, .includeHeader = false, .includeHidden = false});
        QCOMPARE(remembered::LoadExportChoices(exportDefaults).format, 2);
        QVERIFY(!remembered::LoadExportChoices(exportDefaults).includeHeader);

        const remembered::BundleChoices bundleDefaults{.compressionLevel = 3, .workerThreads = 4, .folder = "/a"};
        QCOMPARE(remembered::LoadBundleChoices(bundleDefaults).folder, QStringLiteral("/a"));
        remembered::SaveBundleChoices({.compressionLevel = 9, .workerThreads = 0, .folder = "/b"});
        QCOMPARE(remembered::LoadBundleChoices(bundleDefaults).compressionLevel, 9);
        QCOMPARE(remembered::LoadBundleChoices(bundleDefaults).workerThreads, 0);
        QCOMPARE(remembered::LoadBundleChoices(bundleDefaults).folder, QStringLiteral("/b"));
        QSettings().setValue(QStringLiteral("session_bundle/workers"), QStringLiteral("all"));
        QCOMPARE(remembered::LoadBundleChoices(bundleDefaults).workerThreads, 4);

        const remembered::NetworkInputs networkDefaults{.protocol = "tcp", .port = 5141};
        QCOMPARE(remembered::LoadNetworkInputs(networkDefaults).port, 5141);
        remembered::SaveNetworkInputs({.protocol = "udp", .port = 9000, .useTls = true, .caPath = "/ca.pem"});
        const remembered::NetworkInputs saved = remembered::LoadNetworkInputs(networkDefaults);
        QCOMPARE(saved.protocol, QStringLiteral("udp"));
        QCOMPARE(saved.port, 9000);
        QVERIFY(saved.useTls);
        QCOMPARE(saved.caPath, QStringLiteral("/ca.pem"));
    }
};

QTEST_MAIN(AppSettingsTest)
#include "app_settings_test.moc"
