/** Tests for how a session loads its files and streams. They need no window. */

#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/live_stream.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "session_edits.hpp"
#include "support/uuid_utils.hpp"
#include "test_services.hpp"
#include "test_window.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_view.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/output/session_bundle.hpp>

#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>

#include <zlib.h>

#include <algorithm>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr int TIMEOUT_MS = 60000;

/** Enough rows that a gzip file of them is read in more than one piece. */
constexpr int MANY_ROWS = 200000;

/** JSON lines that count up from first in the field n. */
[[nodiscard]] QByteArray Lines(int first, int count)
{
    QByteArray lines;
    for (int i = first; i < first + count; ++i)
    {
        lines += "{\"n\":" + QByteArray::number(i) + "}\n";
    }
    return lines;
}

/** The sentences about the logs that the session could not open. */
[[nodiscard]] QStringList FailuresOf(const LogSession &session)
{
    QStringList texts;
    for (const OpenFailure &failure : session.Loader()->OpenFailures())
    {
        texts.append(failure.Text());
    }
    return texts;
}

/** What the loader reported about one session. */
struct Reports
{
    explicit Reports(const LogSession &session)
        : statuses(&session, &LogSession::statusMessage), finished(session.Loader(), &SessionLoader::loadingFinished)
    {
        QObject::connect(
            &session,
            &LogSession::errorsReported,
            &context,
            [this](const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source) {
                titles.append(title);
                sources.append(source);
                errorCount += errors.size();
            }
        );
    }

    [[nodiscard]] bool HasStatus(const QString &part) const
    {
        return std::ranges::any_of(statuses, [&part](const QList<QVariant> &status) {
            return status.front().toString().contains(part);
        });
    }

    QObject context;
    QSignalSpy statuses;
    QSignalSpy finished;
    QStringList titles;
    QStringList sources;
    std::size_t errorCount = 0;
};

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionLoaderTest : public QObject
{
    Q_OBJECT

private:
    /** Writes a file into the folder of the running test and returns its path. */
    QString Write(const QString &name, const QByteArray &content) const
    {
        QFile file(mDir->filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(content) == content.size() ? file.fileName() : QString{};
    }

    /** Like Write, but the file is compressed with gzip. */
    QString WriteGzip(const QString &name, const QByteArray &content) const
    {
        const QString path = mDir->filePath(name);
        gzFile file = gzopen(QFile::encodeName(path).constData(), "wb1");
        const int written = gzwrite(file, content.constData(), static_cast<unsigned>(content.size()));
        return gzclose(file) == Z_OK && written == content.size() ? path : QString{};
    }

    /** The values of the field n in the order of the rows. */
    [[nodiscard]] static QList<int> Numbers(const LogSession &session)
    {
        const LogModel &model = *session.Model();
        QList<int> numbers;
        for (int row = 0; row < model.rowCount(); ++row)
        {
            numbers.append(model.index(row, 0).data().toString().toInt());
        }
        return numbers;
    }

    /** The paths of the source of the session. */
    [[nodiscard]] static QStringList SourceFiles(const LogSession &session)
    {
        QStringList files;
        if (session.Source().Descriptor().has_value())
        {
            for (const loglib::SourceLocator &locator : session.Source().Descriptor()->locators)
            {
                files.append(QString::fromStdString(locator.path));
            }
        }
        return files;
    }

    [[nodiscard]] static bool IsDone(const LogSession &session)
    {
        return !session.Loader()->IsOpeningFile() && !session.Source().IsActive();
    }

    std::optional<QTemporaryDir> mDir;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        mDir.emplace();
        QVERIFY(mDir->isValid());
    }

    void TestFilesLoadInTheOrderTheyWereGiven()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QString first = Write(QStringLiteral("z.jsonl"), Lines(0, 2));
        const QString second = WriteGzip(QStringLiteral("a.jsonl.gz"), Lines(10, 2));
        const QString third = Write(QStringLiteral("m.jsonl"), Lines(20, 1));

        session.Loader()->OpenFiles({first, second});
        QCOMPARE(session.Loader()->OpeningPath(), first);
        session.Loader()->OpenFiles({third});
        QCOMPARE(session.Loader()->WaitingFiles(), QStringList({first, second, third}));

        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>({0, 1, 10, 11, 20}));
        QCOMPARE(SourceFiles(session).size(), 3);
        QVERIFY(IsDone(session));
        QVERIFY(session.Loader()->WaitingFiles().isEmpty());
        QCOMPARE(reports.errorCount, std::size_t{0});
    }

    void TestAFailedFileDoesNotStopTheOnesAfterIt()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        session.Loader()->OpenFiles({
            Write(QStringLiteral("a.jsonl"), Lines(0, 1)),
            mDir->filePath(QStringLiteral("missing.jsonl")),
            Write(QStringLiteral("unknown.log"), "no known format\nat all\n"),
            Write(QStringLiteral("b.jsonl"), Lines(1, 1)),
        });
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>({0, 1}));
        QCOMPARE(SourceFiles(session).size(), 2);
        // Both failures arrive at the end, and neither counts as a bad line.
        const QStringList failures = FailuresOf(session);
        QCOMPARE(failures.size(), 2);
        QCOMPARE(failures.first(), QStringLiteral("Could not open \"missing.jsonl\": the file does not exist."));
        QVERIFY(failures.last().startsWith(QStringLiteral("Could not open \"unknown.log\": the format was not")));
        QVERIFY(reports.titles.isEmpty());
    }

    void TestAFailedOnlyFileLeavesTheSessionBlank()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        session.Loader()->OpenFiles({mDir->filePath(QStringLiteral("missing.jsonl"))});
        QTRY_COMPARE_WITH_TIMEOUT(session.Loader()->OpenFailures().size(), std::size_t{1}, TIMEOUT_MS);
        QVERIFY(IsDone(session));
        QVERIFY(session.IsBlank());
        QVERIFY(!session.Loader()->HasOpenErrors());
        QCOMPARE(reports.finished.count(), 0);
        QVERIFY(reports.titles.isEmpty());

        // The next attempt forgets the failure.
        session.Loader()->OpenFiles({Write(QStringLiteral("a.jsonl"), Lines(0, 1))});
        QVERIFY(session.Loader()->OpenFailures().empty());
    }

    void TestParseErrorsNameTheirFile()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QString good = Write(QStringLiteral("good.jsonl"), Lines(0, 1));
        const QString bad = Write(QStringLiteral("bad.jsonl"), Lines(1, 2) + "{broken\n");
        session.Loader()->OpenFiles({good, bad, Write(QStringLiteral("last.jsonl"), Lines(3, 1))});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(reports.titles.size(), 1);
        QVERIFY(reports.titles.front().contains(QStringLiteral("bad.jsonl")));
        QCOMPARE(QFileInfo(reports.sources.front()), QFileInfo(bad));
        QCOMPARE(reports.errorCount, std::size_t{1});
    }

    void TestErrorsAreReportedAfterAFileWithoutRows()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        session.Loader()->OpenFiles({Write(QStringLiteral("empty.jsonl"), "{broken\n")});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(reports.errorCount, std::size_t{1});

        session.Loader()->OpenFiles({Write(QStringLiteral("next.jsonl"), Lines(0, 1) + "{broken\n")});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 2, TIMEOUT_MS);
        QCOMPARE(reports.errorCount, std::size_t{2});
        QVERIFY(reports.titles.back().contains(QStringLiteral("next.jsonl")));
    }

    void TestCancelWhileAFileIsUnpackedSkipsOnlyThatFile()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QString big = WriteGzip(QStringLiteral("big.jsonl.gz"), Lines(0, MANY_ROWS));
        session.Loader()->OpenFiles({big, Write(QStringLiteral("next.jsonl"), Lines(7, 1))});
        QVERIFY(session.Loader()->BytesTotal() > 0);
        session.Loader()->RequestStop();

        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>{7});
        QVERIFY(reports.HasStatus(QStringLiteral("Opening cancelled: big.jsonl.gz")));
        QCOMPARE(reports.errorCount, std::size_t{0});
    }

    /** The worker can be done before the user cancels, while the loader does not know it yet. */
    void TestCancelWinsOverAWorkerThatIsDone()
    {
        LogSession session(Services().Session());
        session.Loader()->OpenFiles({WriteGzip(QStringLiteral("a.jsonl.gz"), Lines(0, 5))});
        QVERIFY(QThreadPool::globalInstance()->waitForDone(TIMEOUT_MS));
        QVERIFY(session.Loader()->IsOpeningFile());
        session.Loader()->RequestStop();
        QTRY_VERIFY_WITH_TIMEOUT(IsDone(session), TIMEOUT_MS);
        QCOMPARE(session.Model()->rowCount(), 0);
        QVERIFY(session.IsBlank());
    }

    void TestAnotherSourceForgetsTheWaitingFiles()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QSignalSpy resets(session.Loader(), &SessionLoader::sourceReset);
        const QString big = WriteGzip(QStringLiteral("big.jsonl.gz"), Lines(0, MANY_ROWS));
        session.Loader()->OpenFiles({big, Write(QStringLiteral("next.jsonl"), Lines(1, 1))});
        session.Loader()->ReplaceWithFiles({Write(QStringLiteral("other.jsonl"), Lines(5, 1))});
        QCOMPARE(resets.count(), 1);

        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>{5});
        QCOMPARE(SourceFiles(session).size(), 1);
        QVERIFY(!reports.HasStatus(QStringLiteral("cancelled")));
    }

    void TestClosingASessionStopsItsWorker()
    {
        const QString big = WriteGzip(QStringLiteral("big.jsonl.gz"), Lines(0, MANY_ROWS));
        const QString plain = Write(QStringLiteral("big.jsonl"), Lines(0, MANY_ROWS));
        // Close it while a file is opened, and again while a file is parsed.
        auto opening = std::make_unique<LogSession>(Services().Session());
        opening->Loader()->OpenFiles({big, plain});
        QVERIFY(opening->Loader()->IsOpeningFile());
        opening.reset();

        auto parsing = std::make_unique<LogSession>(Services().Session());
        const QSignalSpy started(parsing->Loader(), &SessionLoader::loadingStarted);
        parsing->Loader()->OpenFiles({plain, big});
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 1, TIMEOUT_MS);
        parsing.reset();
        // Events that are still queued must not reach the deleted objects.
        QCoreApplication::processEvents();
    }

    void TestAnEmptyFileIsReported()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        session.Loader()->OpenFiles({Write(QStringLiteral("empty.jsonl"), {})});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QVERIFY(reports.HasStatus(QStringLiteral("has no log lines")));
    }

    void TestRotatedFilesAreAddedAndCanBeUndone()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QString log = Write(QStringLiteral("app.log"), Lines(2, 1));
        QVERIFY(!Write(QStringLiteral("app.log.1"), Lines(1, 1)).isEmpty());
        session.Loader()->OpenFiles({log});
        QCOMPARE(session.Loader()->FilesBeforeRotation(), QStringList{log});
        QVERIFY(!session.Loader()->WasLiveTailBeforeRotation());
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>({1, 2}));

        session.Loader()->UndoRotatedFiles();
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 2, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>{2});
        QVERIFY(session.Loader()->FilesBeforeRotation().isEmpty());
    }

    void TestUndoOfRotatedFilesKeepsTheOtherLogs()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        session.Loader()->OpenFiles({Write(QStringLiteral("first.jsonl"), Lines(10, 1))});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);

        const QString log = Write(QStringLiteral("app.log"), Lines(2, 1));
        QVERIFY(!Write(QStringLiteral("app.log.1"), Lines(1, 1)).isEmpty());
        session.Loader()->OpenFiles({log});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 2, TIMEOUT_MS);
        session.Loader()->OpenFiles({Write(QStringLiteral("last.jsonl"), Lines(20, 1))});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 3, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>({10, 1, 2, 20}));

        session.Loader()->UndoRotatedFiles();
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 4, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>({10, 2, 20}));
        QVERIFY(session.Loader()->FilesBeforeRotation().isEmpty());
    }

    void TestUndoOfRotatedFilesKeepsLogsThatStillLoad()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QString log = Write(QStringLiteral("app.log"), Lines(2, 1));
        QVERIFY(!Write(QStringLiteral("app.log.1"), Lines(1, 1)).isEmpty());
        const QString first = WriteGzip(QStringLiteral("first.jsonl.gz"), Lines(10, 1));
        const QString second = Write(QStringLiteral("second.jsonl"), Lines(11, 1));
        session.Loader()->OpenFiles({first, second});
        session.Loader()->OpenFiles({log});
        QCOMPARE(session.Loader()->FilesBeforeRotation().size(), 3);

        session.Loader()->UndoRotatedFiles();
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>({10, 11, 2}));
    }

    /** A live tail follows only one file, so the undo opens all of them as files instead of dropping one. */
    void TestUndoKeepsAFileThatWasAddedBeforeALiveTailStarted()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QString log = Write(QStringLiteral("app.log"), Lines(2, 1));
        QVERIFY(!Write(QStringLiteral("app.log.1"), Lines(1, 1)).isEmpty());
        session.Loader()->OpenLiveTail(log);
        QVERIFY(session.Loader()->WasLiveTailBeforeRotation());
        session.Loader()->OpenFiles({Write(QStringLiteral("other.jsonl"), Lines(10, 1))});
        QVERIFY(!session.Loader()->WasLiveTailBeforeRotation());
        QTRY_VERIFY_WITH_TIMEOUT(session.Source().IsLive(), TIMEOUT_MS);

        session.Loader()->UndoRotatedFiles();
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>({2, 10}));
    }

    void TestALiveTailStartsAfterItsRotatedFiles()
    {
        LogSession session(Services().Session());
        const QString log = Write(QStringLiteral("app.log"), Lines(2, 1));
        QVERIFY(!Write(QStringLiteral("app.log.1"), Lines(1, 1)).isEmpty());
        session.Loader()->OpenLiveTail(log);
        QVERIFY(!session.Source().IsLive());
        QCOMPARE(session.Loader()->WaitingFiles().size(), 2);

        QTRY_COMPARE_WITH_TIMEOUT(session.Model()->rowCount(), 2, TIMEOUT_MS);
        QVERIFY(session.Source().IsLive());
        QCOMPARE(Numbers(session), QList<int>({1, 2}));
        QCOMPARE(SourceFiles(session).size(), 2);

        QFile file(log);
        QVERIFY(file.open(QIODevice::Append));
        QVERIFY(file.write(Lines(3, 1)) > 0);
        file.close();
        QTRY_COMPARE_WITH_TIMEOUT(session.Model()->rowCount(), 3, TIMEOUT_MS);

        session.StopStreaming();
        QTRY_VERIFY_WITH_TIMEOUT(IsDone(session), TIMEOUT_MS);
        QCOMPARE(session.Model()->rowCount(), 3);
    }

    void TestALiveTailStartsAlthoughItsRotatedFileFailed()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QString log = Write(QStringLiteral("app.log"), Lines(2, 1));
        QVERIFY(!Write(QStringLiteral("app.log.1"), "no known format\nat all\n").isEmpty());
        session.Loader()->OpenLiveTail(log);
        QTRY_COMPARE_WITH_TIMEOUT(session.Model()->rowCount(), 1, TIMEOUT_MS);
        QVERIFY(session.Source().IsLive());
        QCOMPARE(session.Loader()->OpenFailures().size(), std::size_t{1});
        QCOMPARE(session.Loader()->OpenFailures().front().name, QStringLiteral("app.log.1"));
    }

    void TestAnotherSourceForgetsTheFileToFollow()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QString log = Write(QStringLiteral("app.log"), Lines(2, 1));
        QVERIFY(!Write(QStringLiteral("app.log.1"), Lines(1, 1)).isEmpty());
        session.Loader()->OpenLiveTail(log);
        session.Loader()->ReplaceWithFiles({Write(QStringLiteral("other.jsonl"), Lines(5, 1))});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCoreApplication::processEvents();
        QVERIFY(IsDone(session));
        QCOMPARE(Numbers(session), QList<int>{5});
    }

    void TestAStreamDiscardsTheWaitingFiles()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QString log = Write(QStringLiteral("tail.jsonl"), Lines(5, 1));
        session.Loader()->OpenFiles({
            WriteGzip(QStringLiteral("big.jsonl.gz"), Lines(0, MANY_ROWS)),
            Write(QStringLiteral("next.jsonl"), Lines(1, 1)),
        });
        session.Loader()->OpenLiveTail(log);
        QVERIFY(reports.HasStatus(QStringLiteral("Discarded 1 queued file")));
        QTRY_COMPARE_WITH_TIMEOUT(session.Model()->rowCount(), 1, TIMEOUT_MS);
        QCOMPARE(SourceFiles(session), QStringList{logapp::CanonicalDisplayPath(log)});
    }

    void TestLongRotatedFilesWarnThatRowsMayBeTrimmed()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        constexpr int LIMIT = static_cast<int>(loglib::MIN_RETENTION_LINES);
        const auto restore = qScopeGuard([] { TestSettings().SetRetentionLines(loglib::DEFAULT_RETENTION_LINES); });
        const QString log = Write(QStringLiteral("app.log"), Lines(LIMIT + 1, 1));
        QVERIFY(!Write(QStringLiteral("app.log.1"), Lines(0, LIMIT + 1)).isEmpty());
        session.Loader()->OpenLiveTail(log);
        TestSettings().SetRetentionLines(LIMIT);
        QTRY_VERIFY_WITH_TIMEOUT(session.Source().IsLive(), TIMEOUT_MS);
        // The system locale decides how the number is written.
        const QString limit = QLocale().toString(static_cast<qulonglong>(loglib::MIN_RETENTION_LINES));
        QVERIFY(reports.HasStatus(QStringLiteral("exceeds the stream retention cap (%1)").arg(limit)));
        QTRY_COMPARE_WITH_TIMEOUT(Numbers(session).constLast(), LIMIT + 1, TIMEOUT_MS);
        QCOMPARE(session.Model()->rowCount(), LIMIT);
    }

    static void TestANetworkStreamGetsTheChosenFormat()
    {
        using Format = NetworkStreamConfig::Format;
        const auto open = [](Format format) {
            NetworkStreamConfig config;
            config.bindAddress = QStringLiteral("127.0.0.1");
            config.format = format;
            config.regex.pattern = QStringLiteral("(?P<msg>.*)");
            return OpenNetworkListener(config, std::nullopt, {});
        };
        const LiveStream logfmt = open(Format::Logfmt);
        QVERIFY(!logfmt.detectFormat);
        QCOMPARE(logfmt.source.format.format, loglib::LogFormat::Logfmt);
        QCOMPARE(logfmt.source.format.continuation, loglib::ContinuationMode::Indented);
        QCOMPARE(open(Format::Csv).source.format.format, loglib::LogFormat::Csv);
        const LiveStream regex = open(Format::Regex);
        QCOMPARE(regex.source.format.format, loglib::LogFormat::Regex);
        QCOMPARE(regex.source.format.regex.pattern, std::string("(?P<msg>.*)"));
        QVERIFY(open(Format::AutoDetect).detectFormat);
    }

    void TestAnEncryptedStreamNeedsItsCertificate()
    {
        NetworkStreamConfig config;
        config.bindAddress = QStringLiteral("127.0.0.1");
        config.tlsEnabled = true;
        config.tlsCertChainPath = mDir->filePath(QStringLiteral("missing.pem"));
        config.tlsPrivateKeyPath = config.tlsCertChainPath;
        QVERIFY_THROWS_EXCEPTION(std::exception, (void)OpenNetworkListener(config, std::nullopt, {}));
    }

    void TestAFailedTailIsReported()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        session.Loader()->OpenLiveTail(mDir->filePath(QStringLiteral("missing.log")));
        QCOMPARE(
            FailuresOf(session),
            QStringList{QStringLiteral("Could not follow \"missing.log\": the file does not exist.")}
        );
        QVERIFY(IsDone(session));
        QVERIFY(!session.Source().Descriptor().has_value());
    }

    void TestASavedLiveTailIsFollowedAgain()
    {
        const QString log = Write(QStringLiteral("app.log"), Lines(1, 1));
        LogSession before(Services().Session());
        before.Loader()->OpenLiveTail(log);
        QTRY_COMPARE_WITH_TIMEOUT(before.Model()->rowCount(), 1, TIMEOUT_MS);
        loglib::LogConfiguration saved = SavedConfigurationOf(before);
        saved.view.highlightRules.push_back(
            {.name = "kept", .condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
        );
        saved.view.sort = {.columnKeys = {"n"}, .direction = loglib::SortDirection::Descending};
        before.Loader()->ResetForNewSource();

        // The log was rotated while the program did not run.
        QVERIFY(QFile::rename(log, log + QStringLiteral(".1")));
        QVERIFY(!Write(QStringLiteral("app.log"), Lines(2, 1)).isEmpty());

        LogSession session(Services().Session());
        session.Loader()->OpenSession(saved, QStringLiteral("saved.json"));
        QVERIFY(SavedConfigurationOf(session).source.value().follow);
        QTRY_COMPARE_WITH_TIMEOUT(session.Model()->rowCount(), 2, TIMEOUT_MS);
        QVERIFY(session.Source().IsLive());
        QCOMPARE(Numbers(session), QList<int>({1, 2}));
        QCOMPARE(session.FilterProxy()->SortColumn(), 0);
        QCOMPARE(session.FilterProxy()->SortOrder(), Qt::DescendingOrder);
        QCOMPARE(session.View().highlightRules, saved.view.highlightRules);
        QCOMPARE(SourceFiles(session).constLast(), QString::fromStdString(saved.source->locators.back().path));

        QFile file(log);
        QVERIFY(file.open(QIODevice::Append));
        QVERIFY(file.write(Lines(3, 1)) > 0);
        file.close();
        QTRY_COMPARE_WITH_TIMEOUT(session.Model()->rowCount(), 3, TIMEOUT_MS);
    }

    void TestASavedLiveTailWithoutItsFileKeepsItsView()
    {
        const QString log = Write(QStringLiteral("app.log"), Lines(1, 1));
        LogSession before(Services().Session());
        before.Loader()->OpenLiveTail(log);
        loglib::LogConfiguration saved = SavedConfigurationOf(before);
        saved.view.highlightRules.push_back(
            {.name = "kept", .condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
        );
        before.Loader()->ResetForNewSource();
        // The rotated file must not take the place of the missing one.
        QVERIFY(QFile::rename(log, log + QStringLiteral(".1")));

        LogSession session(Services().Session());
        const Reports reports(session);
        session.Loader()->OpenSession(saved, QStringLiteral("saved.json"));
        QVERIFY(IsDone(session));
        QCOMPARE(
            FailuresOf(session), QStringList{QStringLiteral("Could not follow \"app.log\": the file does not exist.")}
        );
        QCOMPARE(session.Model()->rowCount(), 0);

        // The next restart tries again.
        QVERIFY(SavedConfigurationOf(session).source.value().follow);
        QCOMPARE(SourceFiles(session), QStringList{QString::fromStdString(saved.source->locators.front().path)});
        QCOMPARE(SavedConfigurationOf(session).view.highlightRules, saved.view.highlightRules);
    }

    void TestTheRetentionReachesOnlyAStream()
    {
        constexpr int ROWS = static_cast<int>(loglib::MIN_RETENTION_LINES) + 50;
        const auto restore = qScopeGuard([] { TestSettings().SetRetentionLines(loglib::DEFAULT_RETENTION_LINES); });
        LogSession session(Services().Session());
        const Reports reports(session);
        bool changedWhileLoading = false;
        connect(session.Model(), &QAbstractItemModel::rowsInserted, &session, [&session, &changedWhileLoading] {
            changedWhileLoading = changedWhileLoading || session.Source().State() == SourceState::Loading;
            TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES);
        });
        session.Loader()->OpenFiles({Write(QStringLiteral("a.jsonl"), Lines(0, ROWS))});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QVERIFY(changedWhileLoading);
        disconnect(session.Model(), &QAbstractItemModel::rowsInserted, &session, nullptr);
        QCOMPARE(session.Model()->rowCount(), ROWS);

        session.Loader()->OpenLiveTail(Write(QStringLiteral("tail.jsonl"), Lines(0, 5)));
        TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES + 1);
        QCOMPARE(session.Model()->RetentionCap(), loglib::MIN_RETENTION_LINES + 1);
    }

    void TestASavedSessionOpensItsFilesInItsOrder()
    {
        loglib::LogConfiguration saved;
        saved.columns.push_back({.header = "number", .keys = {"n"}});
        saved.view.sort = {.columnKeys = {"n"}, .direction = loglib::SortDirection::Descending};
        loglib::SourceDescriptor source;
        source.kind = loglib::SourceDescriptor::Kind::File;
        for (const QString &path :
             {Write(QStringLiteral("b.jsonl"), Lines(0, 2)), Write(QStringLiteral("a.jsonl"), Lines(5, 1))})
        {
            source.locators.push_back({.path = path.toStdString(), .key = logapp::PathKeyOf(path)});
        }
        saved.source = std::move(source);

        LogSession session(Services().Session());
        const Reports reports(session);
        session.Loader()->OpenSession(saved, QStringLiteral("saved.json"));
        const QSignalSpy sorted(&session, &LogSession::sortRestored);
        // Rows that arrive one file at a time would be sorted again and again.
        QCOMPARE(session.FilterProxy()->SortColumn(), -1);
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        QCOMPARE(Numbers(session), QList<int>({0, 1, 5}));
        QCOMPARE(session.FilterProxy()->SortColumn(), 0);
        QCOMPARE(session.FilterProxy()->SortOrder(), Qt::DescendingOrder);
        QCOMPARE(sorted.count(), 1);
    }

    void TestASavedSessionRemembersThatRotatedFilesAreLeftOut()
    {
        const QString log = Write(QStringLiteral("app.log"), Lines(0, 2));
        loglib::LogConfiguration saved;
        {
            LogSession session(Services().Session());
            session.Loader()->OpenFiles({log}, SessionLoader::RotatedHistory::Off);
            QTRY_VERIFY_WITH_TIMEOUT(IsDone(session), TIMEOUT_MS);
            saved = SavedConfigurationOf(session);
        }
        QVERIFY(saved.source.has_value());
        QVERIFY(!saved.source->followRotationSiblings);

        LogSession session(Services().Session());
        session.Loader()->OpenSession(saved, QStringLiteral("saved.json"));
        QTRY_VERIFY_WITH_TIMEOUT(IsDone(session), TIMEOUT_MS);
        QCOMPARE(session.Model()->rowCount(), 2);
        QVERIFY(!session.Loader()->FollowsRotatedFiles());
    }

    void TestAConfigurationKeepsTheOpenRows()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        session.Loader()->OpenFiles({Write(QStringLiteral("a.jsonl"), Lines(0, 2))});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);

        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "number", .keys = {"n"}});
        const QStringList files = SourceFiles(session);
        session.Loader()->ApplyConfiguration(configuration, QStringLiteral("view.json"));
        QCOMPARE(session.Model()->rowCount(), 2);
        QCOMPARE(session.Model()->headerData(0, Qt::Horizontal).toString(), QStringLiteral("number"));
        QCOMPARE(SourceFiles(session), files);
    }

    void TestAConfigurationKeepsTheColumnsOfTheLog()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        const QByteArray lines = "{\"n\":1,\"level\":\"info\",\"host\":\"a\"}\n"
                                 "{\"n\":2,\"level\":\"error\",\"host\":\"b\"}\n";
        session.Loader()->OpenFiles({Write(QStringLiteral("a.jsonl"), lines)});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        const auto columnType = [&session](const char *key) {
            const int column = FindColumnByKeys(*session.Model(), {key});
            return column < 0 ? loglib::ColumnType::Any
                              : session.Model()->Layout().Columns()[static_cast<std::size_t>(column)].type;
        };
        const loglib::ColumnType levelType = columnType("level");
        const auto keys = [&session] {
            QStringList all;
            for (const loglib::Column &column : session.Model()->Layout().Columns())
            {
                all.append(QString::fromStdString(column.keys.front()));
            }
            return all;
        };

        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "bytes", .keys = {"bytes"}});
        configuration.columns.push_back({.header = "server", .keys = {"host"}});
        session.Loader()->ApplyConfiguration(configuration, QStringLiteral("view.json"));

        // First what both have, then the rest of the log, then what only the configuration has.
        QCOMPARE(keys().front(), QStringLiteral("host"));
        QCOMPARE(keys().back(), QStringLiteral("bytes"));
        QCOMPARE(keys().size(), 4);
        QCOMPARE(columnType("level"), levelType);
        QCOMPARE(session.Model()->rowCount(), 2);

        // One that does not fit at all leaves the columns of the log in front.
        loglib::LogConfiguration other;
        other.columns.push_back({.header = "unknown", .keys = {"unknown"}});
        session.Loader()->ApplyConfiguration(other, QStringLiteral("other.json"));
        QCOMPARE(keys().size(), 5);
        QCOMPARE(keys().at(3), QStringLiteral("unknown"));
        QCOMPARE(keys().back(), QStringLiteral("bytes"));
    }

    /** A bundle brings its own view, but not when the user opens it together with a configuration. */
    void TestAGivenConfigurationWinsOverTheOneInABundle()
    {
        LogSession session(Services().Session());
        const Reports reports(session);
        session.Loader()->OpenFiles({Write(QStringLiteral("a.jsonl"), Lines(0, 2))});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 1, TIMEOUT_MS);
        loglib::LogConfiguration embedded;
        embedded.columns.push_back({.header = "embedded", .keys = {"n"}});
        const QString bundle = mDir->filePath(QStringLiteral("a.slvbundle"));
        loglib::WriteSessionBundle(session.Model()->Table(), embedded, bundle.toStdString(), {});
        const auto header = [&session] { return session.Model()->headerData(0, Qt::Horizontal).toString(); };

        session.Loader()->ReplaceWithFiles({bundle});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 2, TIMEOUT_MS);
        QCOMPARE(header(), QStringLiteral("embedded"));

        loglib::LogConfiguration given;
        given.columns.push_back({.header = "given", .keys = {"n"}});
        session.Loader()->ReplaceWithFiles(given, QStringLiteral("view.json"), {bundle});
        QTRY_COMPARE_WITH_TIMEOUT(reports.finished.count(), 3, TIMEOUT_MS);
        QCOMPARE(header(), QStringLiteral("given"));
        QCOMPARE(session.Model()->rowCount(), 2);
    }
};

QTEST_MAIN(SessionLoaderTest)
#include "session_loader_test.moc"
