/** Tests for the states that a session goes through as it opens its sources. They need no window. */

#include "models/log_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/live_stream.hpp"
#include "session/log_session.hpp"
#include "session/session_description.hpp"
#include "session/session_loader.hpp"
#include "session/session_source.hpp"
#include "settings/app_settings.hpp"
#include "support/uuid_utils.hpp"
#include "test_services.hpp"
#include "test_window.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QFile>
#include <QList>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <zlib.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr int TIMEOUT_MS = 60000;

/** Enough rows that they arrive in more than one batch. */
constexpr int MANY_ROWS = 200000;

/** JSON lines that count up from zero in the field n. */
[[nodiscard]] QByteArray Lines(int count)
{
    QByteArray lines;
    for (int i = 0; i < count; ++i)
    {
        lines += "{\"n\":" + QByteArray::number(i) + "}\n";
    }
    return lines;
}

/** Notes each state that a source goes through, and what the tab said the session did in it. */
struct History
{
    explicit History(const LogSession &session)
    {
        states.append(session.Source().State());
        QObject::connect(&session.Source(), &SessionSource::changed, &context, [this, &session] {
            if (session.Source().State() != states.back())
            {
                states.append(session.Source().State());
            }
        });
    }

    QObject context;
    QList<SourceState> states;
};

/** The settings of a listener on a free port of this computer. */
[[nodiscard]] NetworkStreamConfig LocalListener()
{
    NetworkStreamConfig config;
    config.protocol = NetworkStreamConfig::Protocol::Tcp;
    config.bindAddress = QStringLiteral("127.0.0.1");
    config.port = 0;
    return config;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionSourceTest : public QObject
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

    [[nodiscard]] static bool WaitForState(const LogSession &session, SourceState state)
    {
        return QTest::qWaitFor([&session, state] { return session.Source().State() == state; }, TIMEOUT_MS);
    }

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        mDir = std::make_unique<QTemporaryDir>();
        QVERIFY(mDir->isValid());
    }

    void cleanup()
    {
        ResetServices();
    }

    static void TestANewSessionHasNoSource()
    {
        const LogSession session(Services().Session());
        const SessionSource &source = session.Source();
        QCOMPARE(source.State(), SourceState::None);
        QVERIFY(source.HasNoLog());
        QVERIFY(!source.IsActive());
        QVERIFY(!source.Descriptor().has_value());
        QVERIFY(source.Name().isEmpty());
    }

    void TestOpeningAFileLoadsAndFinishes()
    {
        LogSession session(Services().Session());
        const History history(session);
        session.Loader()->OpenFiles({Write(QStringLiteral("a.jsonl"), Lines(3))});
        QCOMPARE(session.Source().State(), SourceState::Loading);

        QVERIFY(WaitForState(session, SourceState::Finished));
        QCOMPARE(history.states, QList<SourceState>({SourceState::None, SourceState::Loading, SourceState::Finished}));
        QVERIFY(session.Source().Descriptor().has_value());
        QVERIFY(session.Source().Name().isEmpty());
        QCOMPARE(session.Model()->rowCount(), 3);

        session.Loader()->OpenFiles({Write(QStringLiteral("b.jsonl"), Lines(2))});
        QCOMPARE(session.Source().State(), SourceState::Loading);
        QVERIFY(WaitForState(session, SourceState::Finished));
        QCOMPARE(session.Source().Descriptor()->locators.size(), std::size_t{2});
        QCOMPARE(session.Model()->rowCount(), 5);
    }

    /** A compressed file is unpacked first, and the session is loading for that time too. */
    void TestAFileThatIsUnpackedCountsAsLoading()
    {
        LogSession session(Services().Session());
        const History history(session);
        session.Loader()->OpenFiles({WriteGzip(QStringLiteral("a.jsonl.gz"), Lines(3))});
        QCOMPARE(session.Source().State(), SourceState::Loading);
        QVERIFY(!session.Source().Descriptor().has_value());
        QCOMPARE(ActivityOf(session), SessionActivity::Decompressing);

        QVERIFY(WaitForState(session, SourceState::Finished));
        QCOMPARE(history.states, QList<SourceState>({SourceState::None, SourceState::Loading, SourceState::Finished}));
    }

    void TestASecondFileIsUnpackedWhileTheRowsOfTheFirstShow()
    {
        LogSession session(Services().Session());
        QList<std::pair<SourceState, SessionActivity>> unpacking;
        connect(session.Loader(), &SessionLoader::stateChanged, this, [&session, &unpacking] {
            if (session.Loader()->IsOpeningFile() && session.Model()->rowCount() == 3)
            {
                unpacking.append({session.Source().State(), ActivityOf(session)});
            }
        });
        session.Loader()->OpenFiles(
            {Write(QStringLiteral("a.jsonl"), Lines(3)), WriteGzip(QStringLiteral("b.jsonl.gz"), Lines(5))}
        );

        QVERIFY(WaitForState(session, SourceState::Finished));
        QCOMPARE(session.Model()->rowCount(), 8);
        QVERIFY(!unpacking.isEmpty());
        QCOMPARE(unpacking.front(), std::pair(SourceState::Loading, SessionActivity::Decompressing));
    }

    void TestAFileIsParsedUntilItsLastRow()
    {
        LogSession session(Services().Session());
        QList<SessionActivity> withRows;
        connect(session.Model(), &LogModel::lineCountChanged, this, [&session, &withRows] {
            if (session.Source().IsActive())
            {
                withRows.append(ActivityOf(session));
            }
        });
        session.Loader()->OpenFiles({Write(QStringLiteral("a.jsonl"), Lines(MANY_ROWS))});
        QVERIFY(WaitForState(session, SourceState::Finished));

        QVERIFY(!withRows.isEmpty());
        QCOMPARE(withRows.count(SessionActivity::Parsing), withRows.size());
        QCOMPARE(ActivityOf(session), SessionActivity::Idle);
    }

    void TestAFollowedFileLoadsItsRotatedFilesAndIsLiveUntilItIsStopped()
    {
        LogSession session(Services().Session());
        const History history(session);
        const QString log = Write(QStringLiteral("app.log"), Lines(1));
        QVERIFY(!Write(QStringLiteral("app.log.1"), Lines(1)).isEmpty());

        session.Loader()->OpenLiveTail(log);
        QCOMPARE(session.Source().State(), SourceState::Loading);

        QVERIFY(WaitForState(session, SourceState::Live));
        QVERIFY(session.Source().IsFileTail());
        QVERIFY(session.Source().SinceLive().isValid());
        QCOMPARE(session.Source().Name(), QStringLiteral("app.log"));

        session.StopStreaming();
        QVERIFY(WaitForState(session, SourceState::Finished));
        QCOMPARE(
            history.states,
            QList<SourceState>({SourceState::None, SourceState::Loading, SourceState::Live, SourceState::Finished})
        );
        QVERIFY(session.Source().IsFileTail());
    }

    /** Its rows are a stream from the start, so they are not shown in the order of files first. */
    void TestTheRowsOfAFollowedFileAreInTheOrderForStreamsFromTheStart()
    {
        TestSettings().SetFileNewestFirst(true);
        TestSettings().SetStreamNewestFirst(false);
        LogSession session(Services().Session());
        const QString log = Write(QStringLiteral("app.log"), Lines(1));
        QVERIFY(!Write(QStringLiteral("app.log.1"), Lines(1)).isEmpty());

        session.Loader()->OpenLiveTail(log);
        QCOMPARE(session.Source().State(), SourceState::Loading);
        QVERIFY(!session.RowOrderProxy()->IsReversed());
        QVERIFY(WaitForState(session, SourceState::Live));
        QVERIFY(!session.RowOrderProxy()->IsReversed());
    }

    void TestAFileAddedAfterAStoppedTailEndsTheFollowing()
    {
        LogSession session(Services().Session());
        session.Loader()->OpenLiveTail(Write(QStringLiteral("app.log"), Lines(1)));
        QVERIFY(WaitForState(session, SourceState::Live));
        QTRY_COMPARE_WITH_TIMEOUT(session.Model()->rowCount(), 1, TIMEOUT_MS);
        session.StopStreaming();
        QVERIFY(WaitForState(session, SourceState::Finished));
        QVERIFY(session.Source().IsFileTail());

        session.Loader()->OpenFiles({Write(QStringLiteral("other.jsonl"), Lines(2))});
        QVERIFY(WaitForState(session, SourceState::Finished));
        QVERIFY(!session.Source().IsFileTail());
        QCOMPARE(session.Model()->rowCount(), 3);
    }

    static void TestListeningIsLiveAndStoppingFinishes()
    {
        LogSession session(Services().Session());
        const History history(session);
        QVERIFY(session.Loader()->Listen(LocalListener()));
        QCOMPARE(session.Source().State(), SourceState::Live);
        QVERIFY(session.Source().IsNetworkStream());
        QVERIFY(!session.CanStartListening());

        session.StopStreaming();
        QVERIFY(WaitForState(session, SourceState::Finished));
        QCOMPARE(history.states.back(), SourceState::Finished);
        // Without rows, the address can be used again.
        QVERIFY(session.CanStartListening());
    }

    /** The source stays available for a stream that ends on its own, whatever it delivered. */
    void TestALostStreamKeepsItsSource()
    {
        LogSession session(Services().Session());
        const QString log = Write(QStringLiteral("app.log"), Lines(1));
        session.Loader()->OpenLiveTail(log);
        QVERIFY(WaitForState(session, SourceState::Live));
        QTRY_COMPARE_WITH_TIMEOUT(session.Model()->rowCount(), 1, TIMEOUT_MS);

        QVERIFY(QFile::remove(log));
        QTRY_VERIFY_WITH_TIMEOUT(session.Source().IsWaiting(), TIMEOUT_MS);
        QCOMPARE(session.Source().State(), SourceState::Live);
        QCOMPARE(ActivityOf(session), SessionActivity::Waiting);

        emit session.Model()->streamingFinished(StreamingResult::Failed);
        QCOMPARE(session.Source().State(), SourceState::Finished);
        QVERIFY(!session.Source().IsWaiting());
        QVERIFY(session.Source().Descriptor().has_value());
    }

    void TestAFileThatCannotBeOpenedLeavesTheSessionAsItWas()
    {
        LogSession session(Services().Session());
        const History history(session);
        session.Loader()->OpenFiles({mDir->filePath(QStringLiteral("missing.log"))});
        QVERIFY(QTest::qWaitFor([&session] { return !session.Source().IsActive(); }, TIMEOUT_MS));
        QCOMPARE(session.Source().State(), SourceState::None);
        QCOMPARE(session.Loader()->OpenFailures().size(), std::size_t{1});

        // Nor does it change a session with a log.
        session.Loader()->OpenFiles({Write(QStringLiteral("a.jsonl"), Lines(3))});
        QVERIFY(WaitForState(session, SourceState::Finished));
        session.Loader()->OpenFiles({mDir->filePath(QStringLiteral("missing.log"))});
        QVERIFY(QTest::qWaitFor([&session] { return !session.Source().IsActive(); }, TIMEOUT_MS));
        QCOMPARE(session.Source().State(), SourceState::Finished);
        QCOMPARE(session.Model()->rowCount(), 3);
    }

    static void TestAConfigurationNamesASourceWithoutOpeningIt()
    {
        LogSession session(Services().Session());
        loglib::LogConfiguration configuration;
        configuration.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::File,
            .locators = {{.path = "/no/such/app.log", .key = "/no/such/app.log"}},
        };
        session.Loader()->ApplyConfiguration(configuration, QStringLiteral("view.json"));

        QCOMPARE(session.Source().State(), SourceState::Named);
        QVERIFY(session.Source().HasNoLog());
        QVERIFY(session.Source().Descriptor().has_value());
    }

    void TestClearingForgetsTheSource()
    {
        LogSession session(Services().Session());
        session.Loader()->OpenFiles({Write(QStringLiteral("a.jsonl"), Lines(3))});
        QVERIFY(WaitForState(session, SourceState::Finished));

        session.Clear();
        QCOMPARE(session.Source().State(), SourceState::None);
        QVERIFY(!session.Source().Descriptor().has_value());
        QCOMPARE(session.Model()->rowCount(), 0);
    }

    static void TestOneChangeIsAnnouncedOnce()
    {
        SessionSource source(nullptr);
        QSignalSpy changed(&source, &SessionSource::changed);

        source.Describe(std::nullopt);
        source.SetWaiting(false);
        source.Unload();
        source.Forget();
        source.Abandon();
        QCOMPARE(changed.count(), 0);

        const std::string key = logapp::PathKeyOf(QStringLiteral("b"));
        source.StartFile(
            {.kind = loglib::SourceDescriptor::Kind::File, .locators = {{.path = "a", .key = "a"}}}, QStringLiteral("a")
        );
        QCOMPARE(changed.count(), 1);
        QVERIFY(changed.back().front().toBool());
        source.ContinueWithFile("b", key, QStringLiteral("b"));
        QCOMPARE(changed.count(), 2);
        QVERIFY(changed.back().front().toBool());
        source.ContinueWithFile("b", key, QStringLiteral("b"));
        QVERIFY(!changed.back().front().toBool());
        source.SetWaiting(true);
        source.SetWaiting(true);
        QCOMPARE(changed.count(), 4);
    }

private:
    std::unique_ptr<QTemporaryDir> mDir;
};

QTEST_MAIN(SessionSourceTest)
#include "session_source_test.moc"
