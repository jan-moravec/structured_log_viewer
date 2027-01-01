/** Tests for how a session exports its rows. They need no window. */

#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "test_services.hpp"
#include "test_window.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/output/exports/row_exporter.hpp>

#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>

#include <memory>
#include <optional>
#include <utility>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr int TIMEOUT_MS = 60000;
constexpr int ROWS = 20000;

/** A request for all rows as JSON lines. */
[[nodiscard]] loglib::ExportRequest AllRows()
{
    loglib::ExportRequest request;
    request.format = loglib::ExportFormat::JsonLines;
    for (std::size_t row = 0; row < ROWS; ++row)
    {
        request.rows.push_back(row);
    }
    request.includeAllFieldsForJson = true;
    return request;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionExporterTest : public QObject
{
    Q_OBJECT

private:
    std::optional<QTemporaryDir> mDir;
    std::unique_ptr<LogSession> mSession;
    std::optional<ExportResult> mResult;

    [[nodiscard]] QString Path(const char *name) const
    {
        return mDir->filePath(QString::fromLatin1(name));
    }

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        mDir.emplace();
        mResult.reset();
        QFile file(Path("a.jsonl"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        for (int i = 0; i < ROWS; ++i)
        {
            file.write("{\"n\":" + QByteArray::number(i) + "}\n");
        }
        file.close();
        mSession = std::make_unique<LogSession>(Services().Session());
        const QSignalSpy finished(mSession->Loader(), &SessionLoader::loadingFinished);
        mSession->Loader()->OpenFiles({file.fileName()});
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(mSession->Model()->rowCount(), ROWS);
        connect(mSession->Exporter(), &SessionExporter::finished, this, [this](const ExportResult &result) {
            QVERIFY2(!mSession->Exporter()->IsRunning(), "the result comes after the end");
            mResult = result;
        });
    }

    void cleanup()
    {
        mSession.reset();
    }

    void TestRowsAreWrittenAndCounted()
    {
        SessionExporter &exporter = *mSession->Exporter();
        const QString path = Path("out.jsonl");
        exporter.ExportRows(AllRows(), path, QStringLiteral("JSON Lines"));
        QVERIFY(exporter.IsRunning());
        QCOMPARE(exporter.Destination(), path);
        QCOMPARE(exporter.RowsTotal(), qint64{ROWS});
        // A second export would share the counters with the first one.
        exporter.ExportRows(AllRows(), Path("second.jsonl"), QStringLiteral("JSON Lines"));
        QCOMPARE(exporter.Destination(), path);

        QTRY_VERIFY_WITH_TIMEOUT(mResult.has_value(), TIMEOUT_MS);
        QCOMPARE(mResult->destination, path);
        QCOMPARE(mResult->formatLabel, QStringLiteral("JSON Lines"));
        QVERIFY(!mResult->isBundle);
        QVERIFY(!mResult->cancelled);
        QVERIFY(mResult->error.isEmpty());
        QCOMPARE(mResult->rows, qint64{ROWS});
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll().count('\n'), ROWS);
        QVERIFY(!QFile::exists(Path("second.jsonl")));
        QVERIFY(!QFile::exists(Path("third.slvbundle")));
    }

    void TestABundleCanBeOpenedAgain()
    {
        const QString path = Path("out.slvbundle");
        mSession->Exporter()->ExportBundle(path, /*compressionLevel=*/3, /*totalWorkers=*/2);
        QTRY_VERIFY_WITH_TIMEOUT(mResult.has_value(), TIMEOUT_MS);
        QVERIFY(mResult->isBundle);
        QVERIFY(mResult->error.isEmpty());
        QCOMPARE(mResult->rows, qint64{ROWS});

        const QSignalSpy finished(mSession->Loader(), &SessionLoader::loadingFinished);
        mSession->Loader()->ReplaceWithFiles({path});
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(mSession->Model()->rowCount(), ROWS);
    }

    void TestAFailedExportSaysWhy()
    {
        const QString path = Path("no-such-folder/out.jsonl");
        mSession->Exporter()->ExportRows(AllRows(), path, QStringLiteral("JSON Lines"));
        QTRY_VERIFY_WITH_TIMEOUT(mResult.has_value(), TIMEOUT_MS);
        QVERIFY(!mResult->cancelled);
        QVERIFY(mResult->error.contains(path));
    }

    void TestAStoppedExportLeavesNoFile()
    {
        // The worker waits for a free thread, so the stop always comes before it is done.
        QThreadPool &pool = *QThreadPool::globalInstance();
        const int threads = pool.maxThreadCount();
        pool.setMaxThreadCount(0);
        mSession->Exporter()->ExportRows(AllRows(), Path("out.jsonl"), QStringLiteral("JSON Lines"));
        mSession->Exporter()->RequestStop();
        pool.setMaxThreadCount(threads);
        QTRY_VERIFY_WITH_TIMEOUT(mResult.has_value(), TIMEOUT_MS);
        QVERIFY(mResult->cancelled);
        QVERIFY(!QFile::exists(Path("out.jsonl")));
    }

    void TestASecondExportIsIgnoredWhileOneRuns()
    {
        QThreadPool &pool = *QThreadPool::globalInstance();
        const int threads = pool.maxThreadCount();
        pool.setMaxThreadCount(0);
        mSession->Exporter()->ExportRows(AllRows(), Path("first.jsonl"), QStringLiteral("JSON Lines"));
        mSession->Exporter()->ExportRows(AllRows(), Path("second.jsonl"), QStringLiteral("JSON Lines"));
        mSession->Exporter()->ExportBundle(Path("third.slvbundle"), 1, 1);
        pool.setMaxThreadCount(threads);
        QTRY_VERIFY_WITH_TIMEOUT(mResult.has_value(), TIMEOUT_MS);
        QCOMPARE(mResult->destination, Path("first.jsonl"));
        QVERIFY(!QFile::exists(Path("second.jsonl")));
        QVERIFY(!QFile::exists(Path("third.slvbundle")));
    }

    void TestOpeningAFileEndsTheExportWithoutAResult()
    {
        const QSignalSpy changes(mSession->Exporter(), &SessionExporter::runningChanged);
        mSession->Exporter()->ExportRows(AllRows(), Path("out.jsonl"), QStringLiteral("JSON Lines"));
        mSession->Loader()->ReplaceWithFiles({Path("a.jsonl")});
        QVERIFY(!mSession->Exporter()->IsRunning());
        QCOMPARE(changes.count(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(mSession->Model()->rowCount(), ROWS, TIMEOUT_MS);
        QVERIFY(!mResult.has_value());
    }

    void TestAConfigurationEndsTheExport()
    {
        // The worker reads the columns, so they must not change while it runs.
        mSession->Exporter()->ExportRows(AllRows(), Path("out.jsonl"), QStringLiteral("JSON Lines"));
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "number", .keys = {"n"}});
        mSession->Loader()->ApplyConfiguration(configuration, QStringLiteral("view.json"));
        QVERIFY(!mSession->Exporter()->IsRunning());
        QCOMPARE(mSession->Model()->rowCount(), ROWS);
    }
};

QTEST_MAIN(SessionExporterTest)
#include "session_exporter_test.moc"
