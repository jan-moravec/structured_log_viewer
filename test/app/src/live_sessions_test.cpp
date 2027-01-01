/** Tests for sessions of followed files and network streams that are saved and opened again. */

#include "dialogs/network_stream_dialog.hpp"
#include "fake_source.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/parse_error_model.hpp"
#include "session/live_stream.hpp"
#include "session/session_database.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session_edits.hpp"
#include "support/uuid_utils.hpp"
#include "tabs/session_archive.hpp"
#include "tabs/session_opener.hpp"
#include "test_services.hpp"
#include "test_session_tabs.hpp"
#include "test_window.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <test_common/network_log_client.hpp>

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QSqlQuery>
#include <QTcpServer>
#include <QTest>
#include <QTimer>
#include <QUdpSocket>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

using namespace logapp;

using namespace apptest_support;
using Protocol = NetworkStreamConfig::Protocol;

namespace
{

constexpr int TIMEOUT_MS = TestSessionTabs::TIMEOUT_MS;

/** A port that nothing listens on now. */
[[nodiscard]] std::uint16_t FreePort(Protocol protocol)
{
    if (protocol == Protocol::Udp)
    {
        QUdpSocket socket;
        return socket.bind(QHostAddress::LocalHost, 0) ? socket.localPort() : std::uint16_t{0};
    }
    QTcpServer server;
    return server.listen(QHostAddress::LocalHost, 0) ? server.serverPort() : std::uint16_t{0};
}

[[nodiscard]] NetworkStreamConfig LocalStream(Protocol protocol, std::uint16_t port)
{
    NetworkStreamConfig config;
    config.protocol = protocol;
    config.format = NetworkStreamConfig::Format::Json;
    config.bindAddress = QStringLiteral("127.0.0.1");
    config.port = port;
    return config;
}

/** Sends one line and waits until the session has it. */
[[nodiscard]] bool SendAndWait(const LogSession *session, const NetworkStreamConfig &config, const std::string &line)
{
    const int expected = session->Model()->rowCount() + 1;
    if (config.protocol == Protocol::Udp)
    {
        test_common::UdpLogClient("127.0.0.1", config.port).Send(line);
    }
    else
    {
        test_common::TcpLogClient("127.0.0.1", config.port).Send(line);
    }
    return QTest::qWaitFor([session, expected] { return session->Model()->rowCount() == expected; }, TIMEOUT_MS);
}

/** Gives a session a filter, a sort order and a highlight rule, as the user would. */
void ChangeView(LogSession *session)
{
    session->Filters().Set("range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 2.0}}});
    session->SetHighlightRules(
        {{.name = "kept", .condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 3.0}}}}
    );
    session->FilterProxy()->sort(FindColumnByKeys(*session->Model(), {"n"}), Qt::DescendingOrder);
}

[[nodiscard]] QString Contents(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

/** Does something with the next dialog, once it is open. */
void UseNextDialog(const std::function<void(QDialog &)> &action)
{
    QTimer::singleShot(0, qApp, [action] {
        auto *const dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (dialog == nullptr)
        {
            UseNextDialog(action);
            return;
        }
        action(*dialog);
    });
}

void Accept(const QDialog &dialog)
{
    dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class LiveSessionsTest : public QObject
{
    Q_OBJECT

private:
    std::optional<TestSessionTabs> mTest;
    SessionOpener *mOpener = nullptr;

    [[nodiscard]] LogSession *Session() const
    {
        return mTest->tabs->ActiveSession();
    }

    [[nodiscard]] QList<RecentSession> Entries() const
    {
        return mTest->sessions.Recent();
    }

    /** Closes the selected tab without a question, as the user does. An empty one takes its place. */
    void CloseTab() const
    {
        QVERIFY(mTest->archive->PrepareClose(Session()));
        QVERIFY(TestPrompts().Questions().isEmpty());
        mTest->tabs->AddTab();
        mTest->tabs->RemoveTab(0);
        QCOMPARE(mTest->tabs->count(), 1);
    }

    [[nodiscard]] bool Follow(const QString &path) const
    {
        QFile file(path);
        return file.open(QIODevice::Append) && file.write("{\"n\":9}\n") > 0;
    }

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        TestPrompts().Clear();
        mTest.emplace();
        mOpener = new SessionOpener(mTest->tabs, mTest->archive, mTest->services, &mTest->window);
    }

    void cleanup()
    {
        mTest.reset();
    }

    void TestAFollowedFileIsFollowedAgain()
    {
        const QString log = mTest->WriteLog(QStringLiteral("app.log"), 4);
        QVERIFY(!mTest->WriteLog(QStringLiteral("app.log.1"), 2).isEmpty());
        Session()->Loader()->OpenLiveTail(log);
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 6, TIMEOUT_MS);
        ChangeView(Session());
        const loglib::SessionView view = SavedConfigurationOf(*Session()).view;
        CloseTab();

        QCOMPARE(Entries().size(), 1);
        const RecentSession entry = Entries().first();
        QCOMPARE(entry.kind, RecentSession::Kind::FollowedFile);
        QCOMPARE(entry.label, QStringLiteral("app.log"));

        mOpener->OpenRecent(entry.id);
        QCOMPARE(mTest->tabs->count(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 6, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Session()->Source().IsLive(), TIMEOUT_MS);
        QCOMPARE(Session()->View().expression, view.expression);
        QCOMPARE(Session()->View().highlightRules, view.highlightRules);
        QCOMPARE(Session()->FilterProxy()->SortOrder(), Qt::DescendingOrder);
        QVERIFY(Follow(log));
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 7, TIMEOUT_MS);
        QCOMPARE(Entries().size(), 1);
        QCOMPARE(Entries().first().id, entry.id);
    }

    void TestTheSameFileHasOneEntry()
    {
        const QString log = mTest->WriteLog(QStringLiteral("app.log"), 4);
        for (int i = 0; i < 2; ++i)
        {
            Session()->Loader()->OpenLiveTail(log);
            QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 4, TIMEOUT_MS);
            CloseTab();
            QCOMPARE(Entries().size(), 1);
        }
        // Reading the file once is something else than following it.
        mOpener->Open({log});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 4));
        QCOMPARE(Entries().size(), 2);
        QCOMPARE(Entries().first().kind, RecentSession::Kind::Files);
    }

    /** Filters that were changed after the start of a stream are saved without a question. */
    void TestClosingSavesTheLastFilters()
    {
        const QString log = mTest->WriteLog(QStringLiteral("app.log"), 4);
        Session()->Loader()->OpenLiveTail(log);
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 4, TIMEOUT_MS);
        const QString id = Entries().first().id;
        QVERIFY(SavedConfiguration(mTest->sessions, id).view.highlightRules.empty());
        ChangeView(Session());
        QVERIFY(Session()->HasUnsavedChanges());
        CloseTab();
        QCOMPARE(SavedConfiguration(mTest->sessions, id).view.highlightRules.size(), std::size_t{1});
    }

    static void TestANetworkStreamListensAgain_data()
    {
        QTest::addColumn<bool>("isUdp");
        QTest::newRow("tcp") << false;
        QTest::newRow("udp") << true;
    }

    void TestANetworkStreamListensAgain()
    {
        QFETCH(const bool, isUdp);
        const Protocol protocol = isUdp ? Protocol::Udp : Protocol::Tcp;
        const NetworkStreamConfig config = LocalStream(protocol, FreePort(protocol));
        mOpener->OpenNetworkStream(config);
        QCOMPARE(Entries().size(), 1);
        QVERIFY(SendAndWait(Session(), config, R"({"n":4})"));
        ChangeView(Session());
        const loglib::SessionView view = SavedConfigurationOf(*Session()).view;
        CloseTab();

        QCOMPARE(Entries().size(), 1);
        const RecentSession entry = Entries().first();
        QCOMPARE(entry.kind, RecentSession::Kind::NetworkStream);

        mOpener->OpenRecent(entry.id);
        QVERIFY(Session()->Model()->IsStreamingActive());
        QCOMPARE(Session()->Model()->rowCount(), 0);
        QCOMPARE(Session()->View().expression, view.expression);
        QCOMPARE(Session()->View().highlightRules, view.highlightRules);
        QVERIFY(SendAndWait(Session(), config, R"({"n":5})"));
        QVERIFY(SendAndWait(Session(), config, R"({"n":1})"));
        QCOMPARE(Session()->FilterProxy()->rowCount(), 1);
        QCOMPARE(Session()->FilterProxy()->SortOrder(), Qt::DescendingOrder);
        QCOMPARE(Entries().size(), 1);
        QCOMPARE(Entries().first().id, entry.id);
    }

    void TestTheSameAddressHasOneEntry()
    {
        const NetworkStreamConfig config = LocalStream(Protocol::Udp, FreePort(Protocol::Udp));
        mOpener->OpenNetworkStream(config);
        CloseTab();
        const QString uuid = Entries().first().id;
        mOpener->OpenNetworkStream(config);
        QCOMPARE(Entries().size(), 1);
        QCOMPARE(Entries().first().id, uuid);
        QCOMPARE(Session()->SessionId(), uuid);
    }

    void TestStandardInputIsNotListed()
    {
        FakeSource(*Session())
            .Describe(
                loglib::SourceDescriptor{
                    .kind = loglib::SourceDescriptor::Kind::Stdin,
                    .locators = {{.path = "<stdin>", .key = "<stdin>"}},
                }
            );
        QVERIFY(Session()->SaveSnapshot(SessionStore::Listing::MoveToTop));
        QVERIFY(Entries().isEmpty());
    }

    /** The settings for encryption are saved, but the certificate and the key stay in their files. */
    void TestEncryptionSettingsAreSavedAsPaths()
    {
        const auto write = [this](const QString &name) {
            QFile file(mTest->Path(name));
            return file.open(QIODevice::WriteOnly) && file.write("TOP-SECRET") > 0 ? file.fileName() : QString();
        };
        NetworkStreamConfig config = LocalStream(Protocol::Tcp, 6514);
        config.maxConcurrentClients = 3;
        config.tlsEnabled = true;
        config.tlsCertChainPath = write(QStringLiteral("cert.pem"));
        config.tlsPrivateKeyPath = write(QStringLiteral("key.pem"));
        config.tlsCaBundlePath = write(QStringLiteral("ca.pem"));
        config.tlsRequireClientCertificate = true;
        loglib::LogConfiguration saved;
        saved.source = DescribeListener(config);
        const QString id = SaveListedSession(mTest->sessions, saved);
        QSqlQuery row = SessionDatabase(mTest->sessions.DatabasePath())
                            .Run(QStringLiteral("SELECT configuration FROM session WHERE id = ?"), {id});
        QVERIFY(row.next());
        QVERIFY(row.value(0).toString().contains(QStringLiteral("key.pem")));
        QVERIFY(!row.value(0).toString().contains(QStringLiteral("TOP-SECRET")));

        const std::optional<loglib::SourceDescriptor> source = SavedConfiguration(mTest->sessions, id).source;
        QVERIFY(source.has_value());
        const std::optional<NetworkStreamConfig> loaded = ListenerConfigOf(*source);
        QVERIFY(loaded.has_value());
        QCOMPARE(loaded->protocol, Protocol::Tcp);
        QCOMPARE(loaded->format, NetworkStreamConfig::Format::Json);
        QCOMPARE(loaded->bindAddress, config.bindAddress);
        QCOMPARE(loaded->port, config.port);
        QCOMPARE(loaded->maxConcurrentClients, config.maxConcurrentClients);
        QVERIFY(loaded->tlsEnabled && loaded->tlsRequireClientCertificate);
        QCOMPARE(loaded->tlsCertChainPath, config.tlsCertChainPath);
        QCOMPARE(loaded->tlsPrivateKeyPath, config.tlsPrivateKeyPath);
        QCOMPARE(loaded->tlsCaBundlePath, config.tlsCaBundlePath);
    }

    static void TestAStreamIsDescribedCompletely_data()
    {
        using Format = NetworkStreamConfig::Format;
        QTest::addColumn<bool>("isUdp");
        QTest::addColumn<QString>("host");
        QTest::addColumn<int>("format");
        QTest::addColumn<QString>("address");
        QTest::newRow("detected") << false << "127.0.0.1" << static_cast<int>(Format::AutoDetect)
                                  << "tcp://127.0.0.1:5514";
        QTest::newRow("json") << true << "0.0.0.0" << static_cast<int>(Format::Json) << "udp://0.0.0.0:5514";
        QTest::newRow("logfmt") << false << "::1" << static_cast<int>(Format::Logfmt) << "tcp://[::1]:5514";
        QTest::newRow("csv") << true << "::" << static_cast<int>(Format::Csv) << "udp://[::]:5514";
        QTest::newRow("regex") << false << "127.0.0.1" << static_cast<int>(Format::Regex) << "tcp://127.0.0.1:5514";
    }

    static void TestAStreamIsDescribedCompletely()
    {
        QFETCH(const bool, isUdp);
        QFETCH(const QString, host);
        QFETCH(const int, format);
        QFETCH(const QString, address);
        NetworkStreamConfig config = LocalStream(isUdp ? Protocol::Udp : Protocol::Tcp, 5514);
        config.bindAddress = host;
        config.format = static_cast<NetworkStreamConfig::Format>(format);
        if (config.format == NetworkStreamConfig::Format::Regex)
        {
            config.regex = {
                .pattern = QStringLiteral("(?P<msg>.*)"),
                .continuationMode = loglib::ContinuationMode::Indented,
                .headerAnchor = QStringLiteral("^x"),
            };
        }
        const loglib::SourceDescriptor source = DescribeListener(config);
        QCOMPARE(QString::fromStdString(source.locators.front().path), address);
        const std::optional<NetworkStreamConfig> read = ListenerConfigOf(source);
        QVERIFY(read.has_value());
        QCOMPARE(read->protocol, config.protocol);
        QCOMPARE(read->bindAddress, config.bindAddress);
        QCOMPARE(read->port, config.port);
        QCOMPARE(read->format, config.format);
        QCOMPARE(read->regex.pattern, config.regex.pattern);
        QCOMPARE(read->regex.continuationMode, config.regex.continuationMode);
        QCOMPARE(read->regex.headerAnchor, config.regex.headerAnchor);
        QVERIFY(!read->tlsEnabled);
    }

    static void TestABrokenAddressIsReported_data()
    {
        QTest::addColumn<QString>("address");
        QTest::newRow("protocol") << "http://127.0.0.1:80";
        QTest::newRow("no port") << "tcp://localhost";
        QTest::newRow("no host") << "tcp://:5514";
        QTest::newRow("port too large") << "tcp://127.0.0.1:99999";
        QTest::newRow("text after the port") << "udp://127.0.0.1:5514x";
    }

    void TestABrokenAddressIsReported()
    {
        QFETCH(const QString, address);
        loglib::LogConfiguration saved;
        saved.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::NetworkStream,
            .locators = {{.path = address.toStdString(), .key = address.toStdString()}},
        };
        QVERIFY(!ListenerConfigOf(*saved.source).has_value());
        Session()->Loader()->OpenSession(saved, QStringLiteral("saved.json"));
        QVERIFY(!Session()->Loader()->ListenError().isEmpty());
        QVERIFY(Session()->CanStartListening());
    }

    /** Older versions saved only the address and the format. */
    void TestAnOlderSessionOfAStreamListens()
    {
        loglib::LogConfiguration saved;
        saved.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::NetworkStream,
            .locators = {{.path = "udp://127.0.0.1:0", .key = "udp://127.0.0.1:0"}},
        };
        const std::optional<NetworkStreamConfig> config = ListenerConfigOf(*saved.source);
        QVERIFY(config.has_value());
        QVERIFY2(
            config->format == NetworkStreamConfig::Format::AutoDetect, "JSON was also saved for a format not known yet"
        );
        Session()->Loader()->OpenSession(saved, QStringLiteral("saved.json"));
        QVERIFY(Session()->Model()->IsStreamingActive());

        // An encrypted stream without its certificates must not listen without encryption.
        saved.source->locators = {{.path = "tcp+tls://127.0.0.1:0", .key = "tcp+tls://127.0.0.1:0"}};
        Session()->Loader()->OpenSession(saved, QStringLiteral("saved.json"));
        QVERIFY(!Session()->Model()->IsStreamingActive());
        QVERIFY(!Session()->Loader()->ListenError().isEmpty());

        // The same is true if only the settings say that the stream is encrypted.
        saved.source->locators = {{.path = "tcp://127.0.0.1:0", .key = "tcp://127.0.0.1:0"}};
        saved.source->listener = loglib::ListenerSettings{.tls = loglib::ListenerTls{}};
        Session()->Loader()->OpenSession(saved, QStringLiteral("saved.json"));
        QVERIFY(!Session()->Model()->IsStreamingActive());
        QVERIFY(!Session()->Loader()->ListenError().isEmpty());
    }

    void TestTwoTabsOfTheSameFileAreSavedApart()
    {
        const QString log = mTest->WriteLog(QStringLiteral("app.log"), 4);
        Session()->Loader()->OpenLiveTail(log);
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 4, TIMEOUT_MS);
        const QString first = Session()->SessionId();
        ChangeView(Session());

        // The entry opens in another tab, which must not overwrite the filters of the first one.
        mOpener->OpenRecent(first);
        QCOMPARE(mTest->tabs->count(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 4, TIMEOUT_MS);
        QVERIFY(!Session()->SessionId().isEmpty());
        QVERIFY(Session()->SessionId() != first);
        QCOMPARE(mTest->tabs->SessionAt(0)->SessionId(), first);
    }

    /** The user cleared the list, so only closing the tab lists its session again. */
    void TestAClearedEntryStaysAwayWhileTheTabIsOpen()
    {
        Session()->Loader()->OpenLiveTail(mTest->WriteLog(QStringLiteral("app.log"), 4));
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 4, TIMEOUT_MS);
        mTest->sessions.ClearRecent();
        ChangeView(Session());
        QVERIFY(Session()->SaveSnapshot(SessionStore::Listing::Unchanged));
        QVERIFY(Entries().isEmpty());
        CloseTab();
        QCOMPARE(Entries().size(), 1);
    }

    /** A log is empty right after it was rotated. Its format is still known from the last time. */
    void TestAnEmptyFileKeepsItsFormat()
    {
        const auto write = [this](QIODevice::OpenMode mode, const QByteArray &text) {
            QFile file(mTest->Path(QStringLiteral("app.log")));
            return file.open(mode) && file.write(text) == text.size();
        };
        QVERIFY(write(QIODevice::WriteOnly, "level=info n=1\nlevel=info n=2\n"));
        Session()->Loader()->OpenLiveTail(mTest->Path(QStringLiteral("app.log")));
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 2, TIMEOUT_MS);
        CloseTab();

        QVERIFY(write(QIODevice::WriteOnly, ""));
        mOpener->OpenRecent(Entries().first().id);
        QVERIFY(Session()->Source().IsLive());
        QVERIFY(write(QIODevice::Append, "level=info n=3\n"));
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 1, TIMEOUT_MS);
        QCOMPARE(Session()->Source().Descriptor()->format.format, loglib::LogFormat::Logfmt);
        QCOMPARE(Session()->ParseErrors()->rowCount(), 0);
    }

    /** The rotated files stay open, and the next time the program tries to follow the log again. */
    void TestALogThatVanishesWhileItsRotatedFilesLoadIsStillNamed()
    {
        const QString log = mTest->WriteLog(QStringLiteral("app.log"), 4);
        QVERIFY(!mTest->WriteLog(QStringLiteral("app.log.1"), 2).isEmpty());
        Session()->Loader()->OpenLiveTail(log);
        QCOMPARE(Session()->Loader()->FileToFollow(), logapp::CanonicalDisplayPath(log));
        QVERIFY(QFile::remove(log));
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 2));
        QTRY_VERIFY_WITH_TIMEOUT(Session()->Loader()->FileToFollow().isEmpty(), TIMEOUT_MS);
        QVERIFY(Session()->Source().IsFileTail());
        QCOMPARE(Session()->Source().Descriptor()->locators.size(), std::size_t{2});
        QCOMPARE(Entries().size(), 1);
        QCOMPARE(Entries().first().label, QStringLiteral("app.log"));
    }

    void TestOnlyAStreamHasAnAddressToChange()
    {
        mOpener->ChangeAddress();
        QVERIFY(!Session()->Loader()->StartListening());
        QVERIFY(!Session()->Source().Descriptor().has_value());
        QVERIFY(TestPrompts().Messages().isEmpty());
    }

    void TestAMissingCertificateKeepsTheTab()
    {
        NetworkStreamConfig config = LocalStream(Protocol::Tcp, 0);
        config.tlsEnabled = true;
        config.tlsCertChainPath = mTest->Path(QStringLiteral("missing.pem"));
        config.tlsPrivateKeyPath = config.tlsCertChainPath;
        loglib::LogConfiguration saved;
        saved.columns.push_back({.header = "number", .keys = {"n"}});
        saved.view.expression = loglib::MakeLeaf({.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}});
        saved.source = DescribeListener(config);
        const QString uuid = SaveListedSession(mTest->sessions, saved);

        mOpener->OpenRecent(uuid);
        QVERIFY(!Session()->Model()->IsStreamingActive());
        QVERIFY(!Session()->Loader()->ListenError().isEmpty());
        QCOMPARE(Session()->Filters().ById().size(), std::size_t{1});
        QCOMPARE(Entries().size(), 1);
        QCOMPARE(Session()->SessionId(), uuid);
    }

    /** The tab says what is wrong, and its button works once the port is free. */
    void TestAPortInUseKeepsTheTab()
    {
        const NetworkStreamConfig config = LocalStream(Protocol::Udp, FreePort(Protocol::Udp));
        mOpener->OpenNetworkStream(config);
        QVERIFY(SendAndWait(Session(), config, R"({"n":4})"));
        ChangeView(Session());
        CloseTab();
        const QString uuid = Entries().first().id;

        auto other = std::make_unique<QUdpSocket>();
        QVERIFY(other->bind(QHostAddress::LocalHost, config.port, QUdpSocket::DontShareAddress));
        mOpener->OpenRecent(uuid);
        QVERIFY(!Session()->Model()->IsStreamingActive());
        QCOMPARE(Session()->Filters().ById().size(), std::size_t{1});
        QCOMPARE(Entries().size(), 1);
        const LogSessionView *const view = mTest->tabs->ActiveView();
        const auto *const label = view->findChild<QLabel *>(QStringLiteral("listenLabel"));
        QVERIFY(label != nullptr && !label->isHidden());
        QVERIFY(label->text().contains(Session()->Loader()->ListenError()));
        QVERIFY(!Session()->Loader()->ListenError().isEmpty());

        other = nullptr;
        QVERIFY(Session()->Loader()->StartListening());
        QVERIFY(Session()->Loader()->ListenError().isEmpty());
        QVERIFY(view->findChild<QWidget *>(QStringLiteral("listenStrip"))->isHidden());
        QVERIFY(SendAndWait(Session(), config, R"({"n":5})"));
        QCOMPARE(Session()->SessionId(), uuid);
    }

    /** A file from somebody else must not open a port. */
    void TestASessionFileWaitsForTheUser()
    {
        const NetworkStreamConfig config = LocalStream(Protocol::Udp, FreePort(Protocol::Udp));
        loglib::LogConfiguration saved;
        saved.columns.push_back({.header = "number", .keys = {"n"}});
        saved.source = DescribeListener(config);
        const QString path = mTest->Path(QStringLiteral("session.json"));
        loglib::SaveConfiguration(saved, path.toStdString(), loglib::SaveScope::Full);

        QCOMPARE(mOpener->Open({path}), SessionOpener::Outcome::OpenedSession);
        QVERIFY(Session()->CanStartListening());
        const auto *const strip = mTest->tabs->ActiveView()->findChild<QWidget *>(QStringLiteral("listenStrip"));
        QVERIFY(strip != nullptr && !strip->isHidden());

        // Neither a restart nor Recent Sessions may start it as long as the user has not.
        QVERIFY(Session()->SaveSnapshot(SessionStore::Listing::Unchanged));
        const QString uuid = Session()->SessionId();
        CloseTab();
        mOpener->OpenRecent(uuid);
        QVERIFY(Session()->CanStartListening());

        QVERIFY(Session()->Loader()->StartListening());
        QVERIFY(SendAndWait(Session(), config, R"({"n":1})"));
        CloseTab();
        mOpener->OpenRecent(uuid);
        QVERIFY2(Session()->Model()->IsStreamingActive(), "the user has agreed to this address");

        CloseTab();
        mOpener->LoadConfiguration(path);
        QVERIFY(Session()->CanStartListening());
    }

    /** The columns of a session can be used for another log. Its address must not start by that. */
    void TestASessionFileThatIsOpenedWithALogWaitsForTheUser()
    {
        loglib::LogConfiguration saved;
        saved.columns.push_back({.header = "number", .keys = {"n"}});
        saved.source = DescribeListener(LocalStream(Protocol::Udp, FreePort(Protocol::Udp)));
        const QString path = mTest->Path(QStringLiteral("session.json"));
        loglib::SaveConfiguration(saved, path.toStdString(), loglib::SaveScope::Full);

        // The log cannot be opened, so the session still names the address when it is saved.
        QCOMPARE(
            mOpener->Open({path, mTest->Path(QStringLiteral("missing.log"))}),
            SessionOpener::Outcome::AppliedConfigurationToLogs
        );
        QTRY_VERIFY_WITH_TIMEOUT(!Session()->Loader()->IsOpeningFile(), TIMEOUT_MS);
        QVERIFY(Session()->SaveSnapshot(SessionStore::Listing::Unchanged));
        const QString uuid = Session()->SessionId();
        QVERIFY(!uuid.isEmpty());
        CloseTab();
        mOpener->OpenRecent(uuid);
        QVERIFY(!Session()->Model()->IsStreamingActive());
        QVERIFY(Session()->CanStartListening());
    }

    /** The files take the place of a source that could not be opened, but not its entry in Recent Sessions. */
    void TestFilesDoNotReplaceTheEntryOfALiveSource()
    {
        const QString log = mTest->WriteLog(QStringLiteral("app.log"), 4);
        Session()->Loader()->OpenLiveTail(log);
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 4, TIMEOUT_MS);
        const QString followed = Session()->SessionId();
        CloseTab();
        QVERIFY(QFile::remove(log));
        mOpener->OpenRecent(followed);
        QCOMPARE(Session()->SessionId(), followed);

        // A file that cannot be opened changes nothing.
        mOpener->Open({mTest->Path(QStringLiteral("missing.log"))});
        QTRY_VERIFY_WITH_TIMEOUT(!Session()->Loader()->IsOpeningFile(), TIMEOUT_MS);
        QVERIFY(Session()->Source().IsFileTail());
        QCOMPARE(Session()->SessionId(), followed);

        mOpener->Open({mTest->WriteLog(QStringLiteral("other.log"), 2)});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 2));
        QVERIFY(!Session()->Source().IsFileTail());
        QVERIFY(Session()->SessionId() != followed);
        QCOMPARE(Entries().size(), 2);
        QCOMPARE(Entries().last().id, followed);
        QCOMPARE(Entries().last().kind, RecentSession::Kind::FollowedFile);
        CloseTab();

        NetworkStreamConfig config = LocalStream(Protocol::Udp, 5514);
        config.bindAddress = QStringLiteral("not an address");
        loglib::LogConfiguration saved;
        saved.source = DescribeListener(config);
        const QString stream = SaveListedSession(mTest->sessions, saved);
        mOpener->OpenRecent(stream);
        QVERIFY(!Session()->Loader()->ListenError().isEmpty());
        mOpener->Open({mTest->Path(QStringLiteral("other.log"))});
        QVERIFY(TestSessionTabs::WaitForRows(Session(), 2));
        QVERIFY(Session()->SessionId() != stream);
        const loglib::LogConfiguration kept = SavedConfiguration(mTest->sessions, stream);
        QCOMPARE(kept.source->kind, loglib::SourceDescriptor::Kind::NetworkStream);
    }

    void TestChangeAddressKeepsTheTab()
    {
        const NetworkStreamConfig config = LocalStream(Protocol::Udp, FreePort(Protocol::Udp));
        mOpener->OpenNetworkStream(config);
        QVERIFY(SendAndWait(Session(), config, R"({"n":4})"));
        ChangeView(Session());
        const QString uuid = Session()->SessionId();
        LogSession *const session = Session();

        // Cancelling the dialog or the question about the lines changes nothing.
        UseNextDialog([](QDialog &dialog) { dialog.reject(); });
        mOpener->ChangeAddress();
        UseNextDialog(Accept);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        mOpener->ChangeAddress();
        QCOMPARE(TestPrompts().Questions().size(), 1);
        QVERIFY(session->Model()->IsStreamingActive());
        QCOMPARE(session->Model()->rowCount(), 1);

        // The dialog shows the address, and the same port can be used again at once.
        std::uint16_t shownPort = 0;
        UseNextDialog([&shownPort](QDialog &dialog) {
            const QList<QSpinBox *> numbers = dialog.findChildren<QSpinBox *>();
            shownPort = static_cast<std::uint16_t>(numbers.first()->value());
            Accept(dialog);
        });
        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        mOpener->ChangeAddress();
        QCOMPARE(shownPort, config.port);
        QCOMPARE(Session(), session);
        QCOMPARE(session->Model()->rowCount(), 0);
        QCOMPARE(session->Filters().ById().size(), std::size_t{1});
        QCOMPARE(session->View().highlightRules.size(), std::size_t{1});
        QCOMPARE(session->SessionId(), uuid);
        QVERIFY(SendAndWait(session, config, R"({"n":5})"));
        QCOMPARE(session->FilterProxy()->rowCount(), 1);

        // Another address gets an entry of its own.
        const NetworkStreamConfig next = LocalStream(Protocol::Udp, FreePort(Protocol::Udp));
        QVERIFY(session->Loader()->Listen(next));
        QCOMPARE(Entries().size(), 2);
        QVERIFY(session->SessionId() != uuid);
        QCOMPARE(session->Filters().ById().size(), std::size_t{1});
        QVERIFY(SendAndWait(session, next, R"({"n":6})"));
        QCOMPARE(mTest->tabs->count(), 1);
    }

    void TestAFailedChangeOfTheAddressKeepsTheView()
    {
        NetworkStreamConfig config = LocalStream(Protocol::Udp, FreePort(Protocol::Udp));
        mOpener->OpenNetworkStream(config);
        QVERIFY(SendAndWait(Session(), config, R"({"n":4})"));
        ChangeView(Session());
        config.bindAddress = QStringLiteral("not an address");
        QVERIFY(!Session()->Loader()->Listen(config));
        QVERIFY(!Session()->Loader()->ListenError().isEmpty());
        QCOMPARE(Session()->Filters().ById().size(), std::size_t{1});
        QVERIFY(Session()->CanStartListening());
        QCOMPARE(Entries().size(), 1);
    }

    void TestAPortThatIsTakenIsNamed()
    {
        const NetworkStreamConfig config = LocalStream(Protocol::Udp, FreePort(Protocol::Udp));
        auto other = std::make_unique<QUdpSocket>();
        QVERIFY(other->bind(QHostAddress::LocalHost, config.port, QUdpSocket::DontShareAddress));
        mOpener->OpenNetworkStream(config);

        QCOMPARE(Session()->Loader()->OpenFailures().size(), std::size_t{1});
        const QString text = Session()->Loader()->OpenFailures().front().Text();
        QVERIFY2(text.contains(QString::number(config.port)), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("another program uses this port")), qPrintable(text));
        QVERIFY2(!text.contains(QStringLiteral("Producer")), qPrintable(text));

        // The stream never started, so the button asks with the same choices and opens what is chosen.
        other = nullptr;
        std::uint16_t shownPort = 0;
        const NetworkStreamConfig next = LocalStream(Protocol::Udp, FreePort(Protocol::Udp));
        UseNextDialog([&shownPort, &next](QDialog &dialog) {
            QSpinBox *const port = dialog.findChildren<QSpinBox *>().first();
            shownPort = static_cast<std::uint16_t>(port->value());
            port->setValue(next.port);
            Accept(dialog);
        });
        mOpener->ChangeFailedAddress();
        QCOMPARE(shownPort, config.port);
        QVERIFY(Session()->Loader()->OpenFailures().empty());
        QVERIFY(SendAndWait(Session(), next, R"({"n":1})"));
    }

    /** A stream that failed to start leaves the one of the tab alone, and the menu command means the latter. */
    void TestTheMenuChangesTheStreamOfTheTab()
    {
        const NetworkStreamConfig own = LocalStream(Protocol::Udp, FreePort(Protocol::Udp));
        mOpener->OpenNetworkStream(own);
        const LogSession *const session = Session();
        QVERIFY(session->Source().IsLive());
        QUdpSocket other;
        QVERIFY(other.bind(QHostAddress::LocalHost, 0, QUdpSocket::DontShareAddress));
        mOpener->OpenNetworkStream(LocalStream(Protocol::Udp, other.localPort()));
        QCOMPARE(Session(), session);
        QCOMPARE(session->Loader()->OpenFailures().size(), std::size_t{1});

        std::uint16_t shownPort = 0;
        const auto readPort = [&shownPort](QDialog &dialog) {
            shownPort = static_cast<std::uint16_t>(dialog.findChildren<QSpinBox *>().first()->value());
            dialog.reject();
        };
        UseNextDialog(readPort);
        mOpener->ChangeAddress();
        QCOMPARE(shownPort, own.port);
        UseNextDialog(readPort);
        mOpener->ChangeFailedAddress();
        QCOMPARE(shownPort, other.localPort());
    }

    static void TestTheDialogShowsAConfiguration()
    {
        NetworkStreamConfig config = LocalStream(Protocol::Tcp, 5514);
        config.format = NetworkStreamConfig::Format::Regex;
        config.regex = {
            .pattern = QStringLiteral("(?P<msg>.*)"),
            .continuationMode = loglib::ContinuationMode::Indented,
            .headerAnchor = QStringLiteral("^x"),
        };
        config.maxConcurrentClients = 5;
        NetworkStreamDialog dialog(TestPrompts(), TestRemembered(), Services().templates);
        dialog.ShowConfiguration(config);
        const NetworkStreamConfig shown = dialog.Configuration();
        QCOMPARE(shown.protocol, config.protocol);
        QCOMPARE(shown.format, config.format);
        QCOMPARE(shown.regex.pattern, config.regex.pattern);
        QCOMPARE(shown.regex.continuationMode, config.regex.continuationMode);
        QCOMPARE(shown.regex.headerAnchor, config.regex.headerAnchor);
        QCOMPARE(shown.bindAddress, config.bindAddress);
        QCOMPARE(shown.port, config.port);
        QCOMPARE(shown.maxConcurrentClients, config.maxConcurrentClients);
    }

    /** Whoever loads a configuration first and then opens a stream wants to use both. */
    void TestAStreamKeepsTheLoadedConfiguration()
    {
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "number", .keys = {"n"}});
        configuration.view.expression =
            loglib::MakeLeaf({.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 2.0}});
        const QString path = mTest->Path(QStringLiteral("view.json"));
        loglib::SaveConfiguration(configuration, path.toStdString(), loglib::SaveScope::Full);

        mOpener->LoadConfiguration(path);
        TestPrompts().ChooseNext({mTest->WriteLog(QStringLiteral("app.log"), 4)});
        mOpener->ChooseFileToFollow();
        QCOMPARE(mTest->tabs->count(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(Session()->Model()->rowCount(), 4, TIMEOUT_MS);
        QCOMPARE(Session()->Filters().ById().size(), std::size_t{1});
        QCOMPARE(Session()->FilterProxy()->rowCount(), 2);
        QCOMPARE(Session()->Model()->headerData(0, Qt::Horizontal).toString(), QStringLiteral("number"));
        CloseTab();

        mOpener->LoadConfiguration(path);
        const NetworkStreamConfig config = LocalStream(Protocol::Udp, FreePort(Protocol::Udp));
        mOpener->OpenNetworkStream(config);
        QCOMPARE(mTest->tabs->count(), 1);
        QVERIFY(SendAndWait(Session(), config, R"({"n":1})"));
        QVERIFY(SendAndWait(Session(), config, R"({"n":3})"));
        QCOMPARE(Session()->FilterProxy()->rowCount(), 1);

        // A tab with a log is left alone.
        TestPrompts().ChooseNext({mTest->Path(QStringLiteral("app.log"))});
        mOpener->ChooseFileToFollow();
        QCOMPARE(mTest->tabs->count(), 2);
        QVERIFY(Session()->Filters().ById().empty());
    }
};

QTEST_MAIN(LiveSessionsTest)

#include "live_sessions_test.moc"
