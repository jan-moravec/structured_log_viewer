#include "dialogs/network_stream_dialog.hpp"

#include "dialogs/network_regex_fields.hpp"
#include "dialogs/network_tls_fields.hpp"
#include "settings/remembered_state.hpp"
#include "support/user_prompts.hpp"
#include "theme/color_math.hpp"

#include <loglib/parse/regex_templates.hpp>

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace logapp
{

namespace
{
/** The names of the formats in the settings. */
constexpr std::array<std::pair<NetworkStreamConfig::Format, const char *>, 5> FORMAT_NAMES{
    {
        {NetworkStreamConfig::Format::AutoDetect, "auto"},
        {NetworkStreamConfig::Format::Json, "json"},
        {NetworkStreamConfig::Format::Logfmt, "logfmt"},
        {NetworkStreamConfig::Format::Csv, "csv"},
        {NetworkStreamConfig::Format::Regex, "regex"},
    },
};

/** An unknown name means that the format is detected. */
[[nodiscard]] NetworkStreamConfig::Format FormatNamed(const QString &name)
{
    for (const auto &[format, savedName] : FORMAT_NAMES)
    {
        if (name.compare(QLatin1String(savedName), Qt::CaseInsensitive) == 0)
        {
            return format;
        }
    }
    return NetworkStreamConfig::Format::AutoDetect;
}

[[nodiscard]] QString NameOf(NetworkStreamConfig::Format format)
{
    for (const auto &[candidate, savedName] : FORMAT_NAMES)
    {
        if (candidate == format)
        {
            return QString::fromLatin1(savedName);
        }
    }
    Q_UNREACHABLE_RETURN({});
}

constexpr auto THIS_COMPUTER = "127.0.0.1";
constexpr auto ALL_INTERFACES = "0.0.0.0";

constexpr int MAX_PORT_NUMBER = 65535;
constexpr int DEFAULT_PORT_NUMBER = 5141;
constexpr int MAX_CONCURRENT_CLIENTS_UPPER = 4096;

} // namespace

NetworkStreamDialog::NetworkStreamDialog(
    UserPrompts &prompts, RememberedState &remembered, const RegexTemplateRegistry &templates, QWidget *parent
)
    : QDialog(parent), mPrompts(prompts), mRemembered(remembered)
{
    setWindowTitle(tr("Open Network Stream"));
    setModal(true);

    auto *outerLayout = new QVBoxLayout(this);
    // Who can send data is the most important choice, so it comes first.
    auto *bindBox = new QGroupBox(tr("Address"), this);
    outerLayout->addWidget(bindBox);

    // The parts are created in the order that the Tab key follows.
    outerLayout->addWidget(CreateProtocolBox());
    outerLayout->addWidget(CreateFormatBox());
    mRegex = new NetworkRegexFields(templates, this);
    outerLayout->addWidget(mRegex);
    CreateAddressForm(bindBox);
    mTls = new NetworkTlsFields(prompts, this);
    outerLayout->addWidget(mTls);
    connect(mTls, &NetworkTlsFields::encryptionChanged, this, &NetworkStreamDialog::CheckAddress);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    mOkButton = buttons->button(QDialogButtonBox::Ok);
    connect(buttons, &QDialogButtonBox::accepted, this, &NetworkStreamDialog::Accepted);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    outerLayout->addWidget(buttons);

    ShowLastInputs();
}

QWidget *NetworkStreamDialog::CreateProtocolBox()
{
    auto *box = new QGroupBox(tr("Protocol"), this);
    auto *layout = new QHBoxLayout(box);
    mTcpRadio = new QRadioButton(tr("&TCP"), box);
    mTcpRadio->setObjectName(QStringLiteral("networkTcpRadio"));
    mUdpRadio = new QRadioButton(tr("&UDP"), box);
    mUdpRadio->setObjectName(QStringLiteral("networkUdpRadio"));
    mTcpRadio->setChecked(true);
    layout->addWidget(mTcpRadio);
    layout->addWidget(mUdpRadio);
    layout->addStretch(1);
    connect(mTcpRadio, &QRadioButton::toggled, this, &NetworkStreamDialog::OnProtocolChanged);
    return box;
}

QWidget *NetworkStreamDialog::CreateFormatBox()
{
    auto *box = new QGroupBox(tr("Format"), this);
    auto *layout = new QHBoxLayout(box);
    mFormat = new QComboBox(box);
    mFormat->setObjectName(QStringLiteral("networkFormat"));
    mFormat->addItem(tr("Auto-detect (recommended)"), static_cast<int>(Format::AutoDetect));
    mFormat->addItem(tr("JSON Lines"), static_cast<int>(Format::Json));
    mFormat->addItem(tr("logfmt"), static_cast<int>(Format::Logfmt));
    mFormat->addItem(tr("CSV"), static_cast<int>(Format::Csv));
    mFormat->addItem(tr("Regex template"), static_cast<int>(Format::Regex));
    mFormat->setToolTip(
        tr("Wire format of the bytes flowing over the socket. "
           "Auto-detect chooses the parser the same way file and stdin sources do; "
           "override manually only when the initial line is ambiguous or you need a specific regex "
           "template. "
           "For CSV, the first inbound line is treated as the header; if multiple TCP clients "
           "connect, the first arriving line sets the column schema for every client \u2014 "
           "coordinate the header across producers or restrict CSV to a single producer. "
           "Regex template lets you pick a built-in PCRE2 pattern (syslog, Apache/nginx access "
           "log, ...) or supply a custom one with named capture groups.")
    );
    mFormat->setAccessibleName(tr("Wire format"));
    layout->addWidget(mFormat);
    layout->addStretch(1);
    connect(mFormat, &QComboBox::currentIndexChanged, this, &NetworkStreamDialog::OnFormatChanged);
    return box;
}

void NetworkStreamDialog::CreateAddressForm(QGroupBox *box)
{
    mBindForm = new QFormLayout(box);

    mListenOn = new QComboBox(box);
    mListenOn->setObjectName(QStringLiteral("networkListenOn"));
    mListenOn->addItem(tr("This computer only"), QString::fromLatin1(THIS_COMPUTER));
    mListenOn->addItem(tr("All network interfaces"), QString::fromLatin1(ALL_INTERFACES));
    mListenOn->addItem(tr("Other address"));
    mListenOn->setToolTip(tr("Which computers can send data to this port."));
    mBindForm->addRow(tr("&Listen on:"), mListenOn);

    mBindAddress = new QLineEdit(box);
    mBindAddress->setObjectName(QStringLiteral("networkBindAddress"));
    mBindAddress->setToolTip(
        tr("The IPv4 or IPv6 address of one network interface of this computer. The address :: stands for all of them.")
    );
    mBindAddress->setPlaceholderText(tr("For example 192.168.1.20 or ::1"));
    mBindForm->addRow(tr("A&ddress:"), mBindAddress); // codespell:ignore

    mAddressProblem = new QLabel(box);
    mAddressProblem->setObjectName(QStringLiteral("networkAddressProblem"));
    mBindForm->addRow(QString{}, mAddressProblem);

    mAddressNote = new QLabel(box);
    mAddressNote->setObjectName(QStringLiteral("networkAddressNote"));
    mBindForm->addRow(QString{}, mAddressNote);

    mPort = new QSpinBox(box);
    mPort->setRange(0, MAX_PORT_NUMBER);
    mPort->setValue(DEFAULT_PORT_NUMBER);
    mPort->setToolTip(tr("0 requests an OS-assigned ephemeral port (useful for testing)"));
    mPort->setAccessibleName(tr("Bind port"));
    mBindForm->addRow(tr("Po&rt:"), mPort);

    mMaxConcurrentClients = new QSpinBox(box);
    mMaxConcurrentClients->setRange(1, MAX_CONCURRENT_CLIENTS_UPPER);
    mMaxConcurrentClients->setValue(static_cast<int>(loglib::ListenerSettings::DEFAULT_MAX_CLIENTS));
    mMaxConcurrentClients->setToolTip(tr("TCP only: maximum simultaneously-connected clients"));
    mMaxConcurrentClients->setAccessibleName(tr("Maximum concurrent TCP clients"));
    mBindForm->addRow(tr("Max &concurrent clients (TCP):"), mMaxConcurrentClients);

    connect(mListenOn, &QComboBox::currentIndexChanged, this, [this] {
        CheckAddress();
        if (mBindAddress->isVisible())
        {
            mBindAddress->setFocus();
        }
    });
    connect(mBindAddress, &QLineEdit::textChanged, this, &NetworkStreamDialog::CheckAddress);
}

void NetworkStreamDialog::UpdateInputs()
{
    OnProtocolChanged();
    OnFormatChanged();
}

void NetworkStreamDialog::OnProtocolChanged()
{
    const bool isTcp = mTcpRadio->isChecked();
    mMaxConcurrentClients->setEnabled(isTcp);
    // The radio buttons exist before the fields for TLS.
    if (mTls != nullptr)
    {
        mTls->SetTcp(isTcp);
    }
}

QString NetworkStreamDialog::Address() const
{
    const QString chosen = mListenOn->currentData().toString();
    return chosen.isEmpty() ? mBindAddress->text().trimmed() : chosen;
}

void NetworkStreamDialog::ShowAddress(const QString &address)
{
    const int choice = address.isEmpty() ? -1 : mListenOn->findData(address);
    if (choice < 0)
    {
        mBindAddress->setText(address);
    }
    // The last choice is the one with the text field.
    mListenOn->setCurrentIndex(choice >= 0 ? choice : mListenOn->count() - 1);
    CheckAddress();
}

void NetworkStreamDialog::CheckAddress()
{
    const bool isTyped = mListenOn->currentData().toString().isEmpty();
    mBindForm->setRowVisible(mBindAddress, isTyped);

    QHostAddress address;
    const bool isValid = address.setAddress(Address());
    // An empty field explains itself.
    const bool hasProblem = !isValid && !Address().isEmpty();
    mAddressProblem->setText(hasProblem ? tr("This is not an IPv4 or IPv6 address.") : QString());
    mAddressProblem->setStyleSheet(
        QStringLiteral("color: %1;").arg(ErrorTextColorHex(palette().color(QPalette::Window)))
    );
    mBindForm->setRowVisible(mAddressProblem, hasProblem);

    const bool isOpen = isValid && !address.isLoopback();
    QString note = tr("Other computers on your network can send data to this port.");
    if (!mTls->IsEncrypted())
    {
        note += QLatin1Char('\n') + tr("The data is not encrypted.");
    }
    mAddressNote->setText(isOpen ? note : QString());
    mBindForm->setRowVisible(mAddressNote, isOpen);
    mOkButton->setEnabled(isValid);
    if (isVisible())
    {
        // Rows came or went.
        layout()->activate();
        resize(width(), sizeHint().height());
    }
}

void NetworkStreamDialog::OnFormatChanged()
{
    const bool isRegex = mFormat->currentData().toInt() == static_cast<int>(Format::Regex);
    // The combo box for the format exists before the fields for the regular expression.
    if (mRegex != nullptr)
    {
        mRegex->setVisible(isRegex);
    }
}

void NetworkStreamDialog::Refuse(const InputProblem &problem)
{
    mPrompts.Show(this, UserPrompts::Severity::Warning, windowTitle(), problem.reason);
    problem.input->setFocus();
}

void NetworkStreamDialog::Accepted()
{
    // Refuse here what would fail after the dialog closed and the inputs were saved.
    std::optional<InputProblem> problem;
    if (mFormat->currentData().toInt() == static_cast<int>(Format::Regex))
    {
        problem = mRegex->TrimAndCheck();
    }
    if (!problem.has_value())
    {
        problem = mTls->Problem();
    }
    if (problem.has_value())
    {
        Refuse(*problem);
        return;
    }
    RememberInputs();
    accept();
}

void NetworkStreamDialog::ShowLastInputs()
{
    ShowInputs(mRemembered.LoadNetworkInputs({
        .protocol = QStringLiteral("tcp"),
        .format = NameOf(Format::AutoDetect),
        .regexContinuation = static_cast<int>(loglib::ContinuationMode::None),
        .bindAddress = QString::fromLatin1(THIS_COMPUTER),
        .port = mPort->value(),
        .maxClients = mMaxConcurrentClients->value(),
    }));
}

void NetworkStreamDialog::ShowConfiguration(const Config &config)
{
    ShowInputs({
        .protocol = config.protocol == Protocol::Tcp ? QStringLiteral("tcp") : QStringLiteral("udp"),
        .format = NameOf(config.format),
        .regexTemplate = mRegex->TemplateNameOf(config.regex),
        .regexPattern = config.regex.pattern,
        .regexContinuation = static_cast<int>(config.regex.continuationMode),
        .regexHeaderAnchor = config.regex.headerAnchor,
        .bindAddress = config.bindAddress,
        .port = config.port,
        .maxClients =
            static_cast<int>(std::min<std::size_t>(config.maxConcurrentClients, MAX_CONCURRENT_CLIENTS_UPPER)),
        .useTls = config.tlsEnabled,
        .certificatePath = config.tlsCertChainPath,
        .privateKeyPath = config.tlsPrivateKeyPath,
        .caPath = config.tlsCaBundlePath,
        .requireClientCertificate = config.tlsRequireClientCertificate,
    });
}

void NetworkStreamDialog::ShowInputs(const RememberedState::NetworkInputs &inputs)
{
    const bool isUdp = inputs.protocol.compare(QLatin1String("udp"), Qt::CaseInsensitive) == 0;
    (isUdp ? mUdpRadio : mTcpRadio)->setChecked(true);
    mFormat->setCurrentIndex(mFormat->findData(static_cast<int>(FormatNamed(inputs.format))));
    mRegex->Show(inputs);
    ShowAddress(inputs.bindAddress);
    mPort->setValue(inputs.port);
    mMaxConcurrentClients->setValue(inputs.maxClients);
    mTls->Show(inputs);
    UpdateInputs();
}

void NetworkStreamDialog::RememberInputs() const
{
    RememberedState::NetworkInputs inputs;
    inputs.protocol = mTcpRadio->isChecked() ? QStringLiteral("tcp") : QStringLiteral("udp");
    inputs.format = NameOf(static_cast<Format>(mFormat->currentData().toInt()));
    inputs.bindAddress = Address();
    inputs.port = mPort->value();
    inputs.maxClients = mMaxConcurrentClients->value();
    mRegex->Remember(inputs);
    mTls->Remember(inputs);
    mRemembered.SaveNetworkInputs(inputs);
}

NetworkStreamDialog::Config NetworkStreamDialog::Configuration() const
{
    Config out;
    out.protocol = mTcpRadio->isChecked() ? Protocol::Tcp : Protocol::Udp;
    out.format = static_cast<Format>(mFormat->currentData().toInt());
    out.regex = mRegex->Choice();
    out.bindAddress = Address();
    out.port = static_cast<uint16_t>(mPort->value());
    out.maxConcurrentClients = static_cast<size_t>(mMaxConcurrentClients->value());
    mTls->Configure(out);
    return out;
}

} // namespace logapp
