#include "apptest_support.hpp"
#include "commands/column_menus.hpp"
#include "commands/row_actions.hpp"
#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/network_stream_dialog.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "models/log_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/input_files.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "tabs/session_opener.hpp"
#include "test_services.hpp"
#include "views/column_view.hpp"
#include "views/find_bar.hpp"
#include "views/find_record_widget.hpp"
#include "views/goto_navigator.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_session_view.hpp"
#include "views/record_details_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>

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
#include <QDateEdit>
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
#include <QRadioButton>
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
#include <QTimeEdit>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUuid>
#include <QVariant>
#include <QWheelEvent>

#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class NetworkStreamDialogWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // The dialog returns the picked template's pattern with its continuation settings, and for a custom pattern the
    // settings the user entered, even when the custom pattern equals a template's pattern.
    void TestNetworkDialogReturnsItsTemplateAsOneValue()
    {
        const loglib::RegexTemplate *withContinuation = nullptr;
        for (const loglib::RegexTemplate &tmpl : loglib::RegexTemplateCatalog::Builtin().Builtins())
        {
            if (tmpl.continuation != loglib::ContinuationMode::None)
            {
                withContinuation = &tmpl;
                break;
            }
        }
        QVERIFY2(withContinuation != nullptr, "a built-in template with continuation lines must exist");

        NetworkStreamDialog dialog(TestPrompts(), TestRemembered(), Services().templates);
        auto *templates = dialog.findChild<QComboBox *>(QStringLiteral("networkRegexTemplate"));
        auto *pattern = dialog.findChild<QLineEdit *>(QStringLiteral("networkRegexPattern"));
        auto *continuation = dialog.findChild<QComboBox *>(QStringLiteral("networkRegexContinuation"));
        auto *anchor = dialog.findChild<QLineEdit *>(QStringLiteral("networkRegexHeaderAnchor"));
        QVERIFY(templates != nullptr && pattern != nullptr && continuation != nullptr && anchor != nullptr);

        const int templateIdx = templates->findData(QString::fromStdString(withContinuation->name));
        QVERIFY(templateIdx >= 0);
        templates->setCurrentIndex(templateIdx);
        NetworkStreamDialog::Config picked = dialog.Configuration();
        QCOMPARE(picked.regex.pattern.toStdString(), withContinuation->regex.pattern);
        QCOMPARE(picked.regex.continuationMode, withContinuation->continuation);
        QCOMPARE(picked.regex.headerAnchor.toStdString(), withContinuation->regex.headerAnchor);

        // Custom pattern with the template's own pattern text and other settings.
        templates->setCurrentIndex(templates->findData(QString{}));
        pattern->setText(QString::fromStdString(withContinuation->regex.pattern));
        continuation->setCurrentIndex(continuation->findData(static_cast<int>(loglib::ContinuationMode::None)));
        anchor->setText(QString{});
        const NetworkStreamDialog::Config custom = dialog.Configuration();
        QCOMPARE(custom.regex.pattern.toStdString(), withContinuation->regex.pattern);
        QCOMPARE(custom.regex.continuationMode, loglib::ContinuationMode::None);
        QVERIFY(custom.regex.headerAnchor.isEmpty());
    }

    // A server that requires client certificates cannot check them without a CA bundle, so the dialog refuses the
    // choice and says which file is missing.
    void TestNetworkDialogRefusesRequiredClientCertificateWithoutCa()
    {
#ifndef LOGLIB_HAS_TLS
        QSKIP("This build has no TLS support.");
#else
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto writeFile = [&dir](const QString &name) {
            QFile file(dir.filePath(name));
            return file.open(QIODevice::WriteOnly) ? file.fileName() : QString{};
        };
        const QString certPath = writeFile(QStringLiteral("cert.pem"));
        const QString keyPath = writeFile(QStringLiteral("key.pem"));
        QVERIFY(!certPath.isEmpty() && !keyPath.isEmpty());

        NetworkStreamDialog dialog(TestPrompts(), TestRemembered(), Services().templates);
        auto *tcp = dialog.findChild<QRadioButton *>(QStringLiteral("networkTcpRadio"));
        auto *format = dialog.findChild<QComboBox *>(QStringLiteral("networkFormat"));
        auto *enable = dialog.findChild<QCheckBox *>(QStringLiteral("networkTlsEnable"));
        auto *cert = dialog.findChild<QLineEdit *>(QStringLiteral("networkTlsCertPath"));
        auto *key = dialog.findChild<QLineEdit *>(QStringLiteral("networkTlsKeyPath"));
        auto *ca = dialog.findChild<QLineEdit *>(QStringLiteral("networkTlsCaPath"));
        auto *requireClient = dialog.findChild<QCheckBox *>(QStringLiteral("networkTlsRequireClientCert"));
        auto *buttons = dialog.findChild<QDialogButtonBox *>();
        QVERIFY(tcp != nullptr && format != nullptr && enable != nullptr && cert != nullptr);
        QVERIFY(key != nullptr && ca != nullptr && requireClient != nullptr && buttons != nullptr);

        tcp->setChecked(true);
        format->setCurrentIndex(format->findData(static_cast<int>(NetworkStreamDialog::Format::Json)));
        enable->setChecked(true);
        cert->setText(certPath);
        key->setText(keyPath);
        ca->clear();
        requireClient->setChecked(true);

        buttons->button(QDialogButtonBox::Ok)->click();

        QCOMPARE(TestPrompts().Messages().size(), 1);
        QVERIFY(TestPrompts().Messages().first().text.contains(QStringLiteral("CA bundle")));
        QVERIFY(dialog.result() != QDialog::Accepted);
#endif
    }

    /** A user who opens the same stream every day should not have to type it again. */
    void TestNetworkDialogRemembersTheLastStream()
    {
        {
            NetworkStreamDialog dialog(TestPrompts(), TestRemembered(), Services().templates);
            auto *udp = dialog.findChild<QRadioButton *>(QStringLiteral("networkUdpRadio"));
            auto *format = dialog.findChild<QComboBox *>(QStringLiteral("networkFormat"));
            auto *listenOn = dialog.findChild<QComboBox *>(QStringLiteral("networkListenOn"));
            auto *bind = dialog.findChild<QLineEdit *>(QStringLiteral("networkBindAddress"));
            const auto *buttons = dialog.findChild<QDialogButtonBox *>();
            QVERIFY(
                udp != nullptr && format != nullptr && listenOn != nullptr && bind != nullptr && buttons != nullptr
            );
            udp->setChecked(true);
            format->setCurrentIndex(format->findData(static_cast<int>(NetworkStreamDialog::Format::Logfmt)));
            listenOn->setCurrentIndex(2);
            bind->setText(QStringLiteral("::1"));
            buttons->button(QDialogButtonBox::Ok)->click();
            QCOMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        }
        const NetworkStreamDialog::Config next =
            NetworkStreamDialog(TestPrompts(), TestRemembered(), Services().templates).Configuration();
        QCOMPARE(next.protocol, NetworkStreamDialog::Protocol::Udp);
        QCOMPARE(next.format, NetworkStreamDialog::Format::Logfmt);
        QCOMPARE(next.bindAddress, QStringLiteral("::1"));
    }

    static void TestNetworkStreamListensOnThisComputerByDefault()
    {
        NetworkStreamDialog dialog(TestPrompts(), TestRemembered(), Services().templates);
        const auto label = [&dialog](const char *name) {
            return dialog.findChild<QLabel *>(QString::fromLatin1(name));
        };
        auto *const listenOn = dialog.findChild<QComboBox *>(QStringLiteral("networkListenOn"));
        auto *const address = dialog.findChild<QLineEdit *>(QStringLiteral("networkBindAddress"));
        const auto *const ok = dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
        const QLabel *const note = label("networkAddressNote");
        const QLabel *const problem = label("networkAddressProblem");
        dialog.show();
        QCOMPARE(dialog.Configuration().bindAddress, QStringLiteral("127.0.0.1"));
        QVERIFY(!address->isVisible() && !note->isVisible() && !problem->isVisible());

        listenOn->setCurrentIndex(1);
        QCOMPARE(dialog.Configuration().bindAddress, QStringLiteral("0.0.0.0"));
        QVERIFY(note->isVisible());
        QVERIFY(note->text().contains(QStringLiteral("not encrypted")));
#ifdef LOGLIB_HAS_TLS
        dialog.findChild<QCheckBox *>(QStringLiteral("networkTlsEnable"))->setChecked(true);
        QVERIFY(!note->text().contains(QStringLiteral("not encrypted")));
#endif

        listenOn->setCurrentIndex(2);
        QVERIFY(address->isVisible());
        QVERIFY(!ok->isEnabled());
        QTest::keyClicks(address, QStringLiteral("10.0.0"));
        address->setText(QStringLiteral("not an address"));
        QVERIFY(problem->isVisible() && !note->isVisible() && !ok->isEnabled());
        address->setText(QStringLiteral(" 10.0.0.7 "));
        QVERIFY(!problem->isVisible() && note->isVisible() && ok->isEnabled());
        QCOMPARE(dialog.Configuration().bindAddress, QStringLiteral("10.0.0.7"));
    }

    static void TestSavedNetworkAddressIsKept_data()
    {
        QTest::addColumn<QString>("address");
        QTest::addColumn<int>("choice");
        QTest::newRow("this computer") << QStringLiteral("127.0.0.1") << 0;
        QTest::newRow("all interfaces") << QStringLiteral("0.0.0.0") << 1;
        QTest::newRow("all interfaces with IPv6") << QStringLiteral("::") << 2;
        QTest::newRow("another address") << QStringLiteral("192.168.1.20") << 2;
    }

    static void TestSavedNetworkAddressIsKept()
    {
        QFETCH(const QString, address);
        QFETCH(const int, choice);
        const auto forget = qScopeGuard([] { TestStore().remove(QStringLiteral("networkStream/bindAddress")); });
        TestStore().setValue(QStringLiteral("networkStream/bindAddress"), address);
        NetworkStreamDialog dialog(TestPrompts(), TestRemembered(), Services().templates);
        QCOMPARE(dialog.findChild<QComboBox *>(QStringLiteral("networkListenOn"))->currentIndex(), choice);
        QCOMPARE(dialog.Configuration().bindAddress, address);
        dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        QCOMPARE(TestStore().value(QStringLiteral("networkStream/bindAddress")).toString(), address);
    }

    // A network session keeps the continuation settings of the dialog's value. A custom pattern equal to a built-in
    // template's pattern is not given that template's settings.
    void TestNetworkSessionKeepsUserContinuationSettings()
    {
        const loglib::RegexTemplate &tmpl = loglib::RegexTemplateCatalog::Builtin().Builtins().front();
        const loglib::ContinuationMode userMode = tmpl.continuation == loglib::ContinuationMode::Indented
                                                      ? loglib::ContinuationMode::None
                                                      : loglib::ContinuationMode::Indented;

        NetworkStreamDialog::Config cfg;
        cfg.protocol = NetworkStreamDialog::Protocol::Udp;
        cfg.format = NetworkStreamDialog::Format::Regex;
        cfg.regex.pattern = QString::fromStdString(tmpl.regex.pattern);
        cfg.regex.continuationMode = userMode;
        cfg.bindAddress = QStringLiteral("127.0.0.1");
        cfg.port = 0;

        mWindow->Opener()->OpenNetworkStream(cfg, 1024 * 1024);
        const auto &source = mWindow->ActiveSession()->Source().Descriptor();
        QVERIFY(source.has_value());
        QCOMPARE(source->format.regex.pattern, tmpl.regex.pattern);
        QCOMPARE(source->format.continuation, userMode);
        QVERIFY(source->format.regex.headerAnchor.empty());
        mWindow->Trigger("actionNewSession");
        QCoreApplication::processEvents();
    }

    // A network session whose producer queue is tiny cannot keep every byte. The status bar then says how many bytes
    // were dropped, and its tooltip says why.
    void TestNetworkSessionShowsDroppedBytes()
    {
        NetworkStreamDialog::Config cfg;
        cfg.protocol = NetworkStreamDialog::Protocol::Tcp;
        cfg.format = NetworkStreamDialog::Format::Json;
        cfg.bindAddress = QStringLiteral("127.0.0.1");
        cfg.port = 0;
        mWindow->Opener()->OpenNetworkStream(cfg, /*maxQueueBytes=*/64);

        auto *label = mWindow->findChild<QLabel *>(QStringLiteral("streamingStatusLabel"));
        QVERIFY(label != nullptr);
        QVERIFY(!label->text().contains(QStringLiteral("bytes dropped")));

        const QRegularExpressionMatch portMatch =
            QRegularExpression(QStringLiteral(R"(:(\d+)$)")).match(mWindow->ActiveSession()->Source().Name());
        QVERIFY2(portMatch.hasMatch(), qPrintable(mWindow->ActiveSession()->Source().Name()));
        const auto port = static_cast<uint16_t>(portMatch.captured(1).toUInt());

        std::string blob;
        while (blob.size() < 256 * 1024)
        {
            blob += "{\"msg\": \"a line that is long enough to overflow the tiny queue\"}\n";
        }
        test_common::TcpLogClient client("127.0.0.1", port);
        QVERIFY(test_common::WaitUntil([&] {
            client.SendRaw(blob);
            QCoreApplication::processEvents();
            return label->text().contains(QStringLiteral("bytes dropped"));
        }));
        QVERIFY(label->toolTip().contains(QStringLiteral("more slowly")));

        mWindow->Trigger("actionNewSession");
        QCoreApplication::processEvents();
    }

    // The address of a network stream is not the name of a file.
    // The opened session listens on it.
    void TestOpeningARecentNetworkStreamListensOnItsAddress()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));

        loglib::LogConfiguration builder;
        {
            loglib::ColumnLayout builderLayout;
            builderLayout.AppendKeys({"msg"});
            builder.columns = builderLayout.Columns();
        }
        builder.source = (loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::NetworkStream,
            .locators = {{.path = "tcp://127.0.0.1:0", .key = "tcp://127.0.0.1:0"}},
        });
        const QString id = SaveListedSession(manager, builder);

        auto wired = std::make_unique<TestWindow>(mTheme, &manager);

        wired->Opener()->OpenRecent(id);
        QCoreApplication::processEvents();

        QVERIFY(TestPrompts().Messages().isEmpty());
        QVERIFY(wired->ActiveSession()->Model()->IsStreamingActive());
        QCOMPARE(wired->ActiveSession()->SessionId(), id);
    }
};

QTEST_MAIN(NetworkStreamDialogWindowTest)
#include "network_stream_dialog_window_test.moc"
