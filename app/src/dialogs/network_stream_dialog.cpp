#include "dialogs/network_stream_dialog.hpp"

#include "settings/regex_template_registry.hpp"
#include "settings/remembered_state.hpp"
#include "support/user_prompts.hpp"
#include "theme/theme_control.hpp"

#include <loglib/parse/regex_pattern_checks.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPalette>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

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

/// Sentinel combobox userData that means "use the custom-pattern
/// line edit". Real templates carry their `name` as userData, so
/// the sentinel is the empty QString — no `name` field can ever
/// resolve to empty (the registry back-fills a basename otherwise).
/// A function (not a static constant) so no QString lives in static
/// storage (clang-tidy `cert-err58-cpp` flags throwing static init).
[[nodiscard]] QString RegexTemplateCustomData()
{
    return QString{};
}

// Numeric defaults / bounds for the spin boxes. Pulled into named
// constants because clang-tidy's `cppcoreguidelines-avoid-magic-numbers`
// would otherwise flag the literals inline, and naming them also
// documents the intent for the next reader.
/** Wide enough for the end of most paths. */
constexpr int PATH_LETTERS = 50;

constexpr auto THIS_COMPUTER = "127.0.0.1";
constexpr auto ALL_INTERFACES = "0.0.0.0";

constexpr int MAX_PORT_NUMBER = 65535;
constexpr int DEFAULT_PORT_NUMBER = 5141;
constexpr int MAX_CONCURRENT_CLIENTS_UPPER = 4096;

/// Add a "..." browse button next to @p edit that opens a file picker
/// rooted at the edit's current text and writes the selection back.
/// `parent` becomes the dialog's parent so the file picker is modal
/// over the network-stream dialog. @p accessibleName is set on the
/// button so screen readers can disambiguate the three TLS-row Browse
/// buttons (which all share the same visible label).
QHBoxLayout *PathRow(
    QWidget *parent,
    QLineEdit *edit,
    void (NetworkStreamDialog::*browseSlot)(),
    QObject *receiver,
    const QString &buttonText,
    const QString &accessibleName
)
{
    auto *row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(edit, 1);
    edit->setMinimumWidth(edit->fontMetrics().averageCharWidth() * PATH_LETTERS);
    // The end of a path tells more than its start, and the cursor keeps it in view.
    QObject::connect(edit, &QLineEdit::textChanged, edit, &QWidget::setToolTip);
    QObject::connect(edit, &QLineEdit::editingFinished, edit, [edit] { edit->end(false); });
    auto *button = new QPushButton(buttonText, parent);
    button->setAccessibleName(accessibleName);
    button->setToolTip(accessibleName);
    QObject::connect(button, &QPushButton::clicked, receiver, browseSlot);
    row->addWidget(button);
    return row;
}

} // namespace

NetworkStreamDialog::NetworkStreamDialog(
    UserPrompts &prompts, RememberedState &remembered, RegexTemplateRegistry *registry, QWidget *parent
)
    : QDialog(parent), mPrompts(prompts), mRemembered(remembered), mRegistry(registry)
{
    setWindowTitle(tr("Open Network Stream"));
    setModal(true);

    auto *outerLayout = new QVBoxLayout(this);
    // Who can send data is the most important choice, so it comes first.
    auto *bindBox = new QGroupBox(tr("Address"), this);
    outerLayout->addWidget(bindBox);

    // Protocol picker.
    auto *protoBox = new QGroupBox(tr("Protocol"), this);
    auto *protoLayout = new QHBoxLayout(protoBox);
    mTcpRadio = new QRadioButton(tr("&TCP"), protoBox);
    mTcpRadio->setObjectName(QStringLiteral("networkTcpRadio"));
    mUdpRadio = new QRadioButton(tr("&UDP"), protoBox);
    mUdpRadio->setObjectName(QStringLiteral("networkUdpRadio"));
    mTcpRadio->setChecked(true);
    protoLayout->addWidget(mTcpRadio);
    protoLayout->addWidget(mUdpRadio);
    protoLayout->addStretch(1);
    outerLayout->addWidget(protoBox);

    connect(mTcpRadio, &QRadioButton::toggled, this, &NetworkStreamDialog::OnProtocolChanged);

    // Format picker with auto-detect and manual overrides.
    auto *formatBox = new QGroupBox(tr("Format"), this);
    auto *formatLayout = new QHBoxLayout(formatBox);
    mFormat = new QComboBox(formatBox);
    mFormat->setObjectName(QStringLiteral("networkFormat"));
    mFormat->addItem(tr("Auto-detect (recommended)"), QVariant::fromValue(static_cast<int>(Format::AutoDetect)));
    mFormat->addItem(tr("JSON Lines"), QVariant::fromValue(static_cast<int>(Format::Json)));
    mFormat->addItem(tr("logfmt"), QVariant::fromValue(static_cast<int>(Format::Logfmt)));
    mFormat->addItem(tr("CSV"), QVariant::fromValue(static_cast<int>(Format::Csv)));
    mFormat->addItem(tr("Regex template"), QVariant::fromValue(static_cast<int>(Format::Regex)));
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
    formatLayout->addWidget(mFormat);
    formatLayout->addStretch(1);
    outerLayout->addWidget(formatBox);
    connect(mFormat, &QComboBox::currentIndexChanged, this, &NetworkStreamDialog::OnFormatChanged);

    // Regex template picker + custom-pattern field. Hidden unless
    // `Format::Regex` is selected. Populated from the merged
    // registry (built-ins ∪ user templates) when available,
    // otherwise from the library's built-in catalog (test path).
    // The trailing "Custom\u2026" entry unlocks the line-edit for a
    // user-supplied pattern.
    mRegexGroup = new QGroupBox(tr("Regex template"), this);
    auto *regexLayout = new QFormLayout(mRegexGroup);
    mRegexTemplate = new QComboBox(mRegexGroup);
    if (mRegistry != nullptr)
    {
        const QList<RegexTemplateRegistry::Listing> entries = mRegistry->Available();
        for (const auto &row : entries)
        {
            QString label = row.name;
            if (row.fromUser)
            {
                label = tr("%1 (user)").arg(row.name);
            }
            if (!row.autoDetect)
            {
                label = tr("%1 (manual only)").arg(label);
            }
            mRegexTemplate->addItem(label, QVariant(row.name));
        }
    }
    else
    {
        for (const loglib::RegexTemplate &t : loglib::RegexTemplateCatalog::Builtin().Builtins())
        {
            const QString name = QString::fromStdString(t.name);
            mRegexTemplate->addItem(name, QVariant(name));
        }
    }
    mRegexTemplate->addItem(tr("Custom\u2026"), QVariant(RegexTemplateCustomData()));
    mRegexTemplate->setToolTip(
        tr("Pick a built-in or user PCRE2 template, or 'Custom\u2026' to write your own. "
           "A user template replaces a built-in one with the same name.")
    );
    mRegexTemplate->setAccessibleName(tr("Regex template"));
    mRegexTemplate->setObjectName(QStringLiteral("networkRegexTemplate"));
    regexLayout->addRow(tr("Te&mplate:"), mRegexTemplate); // codespell:ignore

    mRegexPattern = new QLineEdit(mRegexGroup);
    mRegexPattern->setPlaceholderText(tr(R"(PCRE2 pattern, e.g. ^(?<Level>\w+) (?<Message>.*)$)"));
    mRegexPattern->setToolTip(
        tr("PCRE2 regex with `(?<Name>...)` named capture groups; each group becomes a column. "
           "Read-only when a built-in template is selected (the pattern preview comes from "
           "the registry).")
    );
    mRegexPattern->setAccessibleName(tr("Regex pattern"));
    mRegexPattern->setObjectName(QStringLiteral("networkRegexPattern"));
    regexLayout->addRow(tr("&Pattern:"), mRegexPattern);

    mRegexContinuation = new QComboBox(mRegexGroup);
    mRegexContinuation->addItem(tr("None"), QVariant(static_cast<int>(loglib::ContinuationMode::None)));
    mRegexContinuation->addItem(tr("Indented lines"), QVariant(static_cast<int>(loglib::ContinuationMode::Indented)));
    mRegexContinuation->addItem(
        tr("Until next header"), QVariant(static_cast<int>(loglib::ContinuationMode::UntilNextHeader))
    );
    mRegexContinuation->setToolTip(tr("How lines that do not start a record are joined to the record before them."));
    mRegexContinuation->setAccessibleName(tr("Regex continuation"));
    mRegexContinuation->setObjectName(QStringLiteral("networkRegexContinuation"));
    regexLayout->addRow(tr("Co&ntinuation:"), mRegexContinuation);

    mRegexHeaderAnchor = new QLineEdit(mRegexGroup);
    mRegexHeaderAnchor->setPlaceholderText(tr("Pattern of the first line of a record; empty uses the pattern above"));
    mRegexHeaderAnchor->setAccessibleName(tr("Regex: record starts with"));
    mRegexHeaderAnchor->setObjectName(QStringLiteral("networkRegexHeaderAnchor"));
    regexLayout->addRow(tr("Record st&arts with:"), mRegexHeaderAnchor);
    connect(mRegexContinuation, &QComboBox::currentIndexChanged, this, [this] {
        mRegexHeaderAnchor->setEnabled(
            !mRegexPattern->isReadOnly() &&
            mRegexContinuation->currentData().toInt() == static_cast<int>(loglib::ContinuationMode::UntilNextHeader)
        );
    });

    // Signpost pointing at the dedicated editor. Template CRUD
    // lives behind `Settings -> Regex Templates\u2026`; showing the
    // hint here saves the user from hunting through menus when
    // they want to save a tweaked pattern.
    auto *templatesHint =
        new QLabel(tr("Manage templates from <b>Settings &rarr; Regex Templates\u2026</b>"), mRegexGroup);
    templatesHint->setToolTip(
        tr("Use the dedicated editor (Settings menu) to create, edit, validate, or delete "
           "regex templates. This dialog only consumes the catalog.")
    );
    templatesHint->setTextFormat(Qt::RichText);
    templatesHint->setWordWrap(true);
    regexLayout->addRow(QString{}, templatesHint);

    outerLayout->addWidget(mRegexGroup);
    connect(mRegexTemplate, &QComboBox::currentIndexChanged, this, &NetworkStreamDialog::OnRegexTemplateChanged);

    // Common bind / port / max-clients form.
    auto *bindForm = new QFormLayout(bindBox);
    mBindForm = bindForm;

    mListenOn = new QComboBox(bindBox);
    mListenOn->setObjectName(QStringLiteral("networkListenOn"));
    mListenOn->addItem(tr("This computer only"), QString::fromLatin1(THIS_COMPUTER));
    mListenOn->addItem(tr("All network interfaces"), QString::fromLatin1(ALL_INTERFACES));
    mListenOn->addItem(tr("Other address"));
    mListenOn->setToolTip(tr("Which computers can send data to this port."));
    bindForm->addRow(tr("&Listen on:"), mListenOn);

    mBindAddress = new QLineEdit(bindBox);
    mBindAddress->setObjectName(QStringLiteral("networkBindAddress"));
    mBindAddress->setToolTip(
        tr("The IPv4 or IPv6 address of one network interface of this computer. The address :: stands for all of them.")
    );
    mBindAddress->setPlaceholderText(tr("For example 192.168.1.20 or ::1"));
    bindForm->addRow(tr("A&ddress:"), mBindAddress); // codespell:ignore

    mAddressProblem = new QLabel(bindBox);
    mAddressProblem->setObjectName(QStringLiteral("networkAddressProblem"));
    bindForm->addRow(QString{}, mAddressProblem);

    mAddressNote = new QLabel(bindBox);
    mAddressNote->setObjectName(QStringLiteral("networkAddressNote"));
    bindForm->addRow(QString{}, mAddressNote);

    mPort = new QSpinBox(bindBox);
    mPort->setRange(0, MAX_PORT_NUMBER);
    mPort->setValue(DEFAULT_PORT_NUMBER);
    mPort->setToolTip(tr("0 requests an OS-assigned ephemeral port (useful for testing)"));
    mPort->setAccessibleName(tr("Bind port"));
    bindForm->addRow(tr("Po&rt:"), mPort);

    mMaxConcurrentClients = new QSpinBox(bindBox);
    mMaxConcurrentClients->setRange(1, MAX_CONCURRENT_CLIENTS_UPPER);
    mMaxConcurrentClients->setValue(static_cast<int>(loglib::ListenerSettings::DEFAULT_MAX_CLIENTS));
    mMaxConcurrentClients->setToolTip(tr("TCP only: maximum simultaneously-connected clients"));
    mMaxConcurrentClients->setAccessibleName(tr("Maximum concurrent TCP clients"));
    bindForm->addRow(tr("Max &concurrent clients (TCP):"), mMaxConcurrentClients);

    // TLS group. The widgets are always created so the layout doesn't
    // shift between TLS-on / TLS-off builds, but the whole group is
    // disabled (and a "not built in" hint shown) when LOGLIB_HAS_TLS
    // is undefined. Selecting UDP also disables it (TLS is TCP-only;
    // DTLS is out of scope per the design).
    mTlsGroup = new QGroupBox(tr("TLS (TCP only)"), this);
    auto *tlsLayout = new QFormLayout(mTlsGroup);
    mTlsEnable = new QCheckBox(tr("&Enable TLS"), mTlsGroup);
    mTlsEnable->setObjectName(QStringLiteral("networkTlsEnable"));
    mTlsEnable->setAccessibleName(tr("Enable TLS for this TCP listener"));
    tlsLayout->addRow(mTlsEnable);

    mTlsCertPath = new QLineEdit(mTlsGroup);
    mTlsCertPath->setObjectName(QStringLiteral("networkTlsCertPath"));
    mTlsCertPath->setPlaceholderText(tr("PEM file with the server certificate chain"));
    mTlsCertPath->setAccessibleName(tr("TLS certificate chain path"));
    auto *tlsCertLabel = new QLabel(tr("Certificate c&hain:"), mTlsGroup);
    tlsCertLabel->setBuddy(mTlsCertPath);
    tlsLayout->addRow(
        tlsCertLabel,
        PathRow(
            this,
            mTlsCertPath,
            &NetworkStreamDialog::BrowseCertChain,
            this,
            tr("Bro&wse\u2026"),
            tr("Browse for certificate chain")
        )
    );

    mTlsKeyPath = new QLineEdit(mTlsGroup);
    mTlsKeyPath->setObjectName(QStringLiteral("networkTlsKeyPath"));
    mTlsKeyPath->setPlaceholderText(tr("PEM file with the server private key"));
    mTlsKeyPath->setAccessibleName(tr("TLS private key path"));
    auto *tlsKeyLabel = new QLabel(tr("Private &key:"), mTlsGroup);
    tlsKeyLabel->setBuddy(mTlsKeyPath);
    tlsLayout->addRow(
        tlsKeyLabel,
        PathRow(
            this,
            mTlsKeyPath,
            &NetworkStreamDialog::BrowsePrivateKey,
            this,
            tr("Brow&se\u2026"),
            tr("Browse for private key")
        )
    );

    mTlsCaPath = new QLineEdit(mTlsGroup);
    mTlsCaPath->setObjectName(QStringLiteral("networkTlsCaPath"));
    mTlsCaPath->setPlaceholderText(tr("PEM CA bundle, needed to check client certificates"));
    mTlsCaPath->setAccessibleName(tr("TLS CA bundle path"));
    auto *tlsCaLabel = new QLabel(tr("CA &bundle:"), mTlsGroup);
    tlsCaLabel->setBuddy(mTlsCaPath);
    tlsLayout->addRow(
        tlsCaLabel,
        PathRow(
            this,
            mTlsCaPath,
            &NetworkStreamDialog::BrowseCaBundle,
            this,
            tr("Br&owse\u2026"),
            tr("Browse for CA bundle")
        )
    );

    mTlsRequireClientCert = new QCheckBox(tr("Require &valid client certificate"), mTlsGroup);
    mTlsRequireClientCert->setObjectName(QStringLiteral("networkTlsRequireClientCert"));
    mTlsRequireClientCert->setAccessibleName(tr("Require valid client certificate"));
    tlsLayout->addRow(mTlsRequireClientCert);

#ifndef LOGLIB_HAS_TLS
    // Surface the build-time absence so users do not silently lose
    // TLS when they expect it. `setEnabled(false)` greys the whole
    // group; the tooltip explains why.
    mTlsGroup->setEnabled(false);
    mTlsGroup->setToolTip(tr("This build was compiled without LOGLIB_NETWORK_TLS=ON; rebuild with TLS to enable."));
#endif

    connect(mTlsEnable, &QCheckBox::toggled, this, &NetworkStreamDialog::OnTlsToggled);
    connect(mListenOn, &QComboBox::currentIndexChanged, this, [this] {
        CheckAddress();
        if (mBindAddress->isVisible())
        {
            mBindAddress->setFocus();
        }
    });
    connect(mBindAddress, &QLineEdit::textChanged, this, &NetworkStreamDialog::CheckAddress);

    outerLayout->addWidget(mTlsGroup);

    // OK / Cancel.
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    mOkButton = buttons->button(QDialogButtonBox::Ok);
    connect(buttons, &QDialogButtonBox::accepted, this, &NetworkStreamDialog::Accepted);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    outerLayout->addWidget(buttons);

    ShowLastInputs();
}

void NetworkStreamDialog::UpdateInputs()
{
    // Seed the remembered TCP TLS toggle from whatever ShowInputs
    // applied, so the first UDP -> TCP roundtrip restores the same
    // value. Without this seed, switching to UDP first and back to TCP
    // would always restore "off" regardless of the persisted choice.
    mTcpTlsEnableRemembered = mTlsEnable->isChecked();
    OnProtocolChanged();
    OnTlsToggled();
    // Sync initial regex-group visibility and pattern preview to
    // the loaded format / template selection.
    OnFormatChanged();
    OnRegexTemplateChanged();
}

void NetworkStreamDialog::OnProtocolChanged()
{
    const bool isTcp = mTcpRadio->isChecked();
    mMaxConcurrentClients->setEnabled(isTcp);
#ifdef LOGLIB_HAS_TLS
    constexpr bool TLS_BUILT_IN = true;
#else
    constexpr bool TLS_BUILT_IN = false;
#endif
    mTlsGroup->setEnabled(isTcp && TLS_BUILT_IN);
    if (!isTcp)
    {
        // Remember whatever TCP-side TLS choice the user had so we
        // can put it back on the next TCP toggle. Capture
        // unconditionally: gating on `mTlsEnable->isChecked()` would
        // leave a stale `true` here if the user disabled TLS on TCP
        // before switching to UDP, which would then re-enable TLS on
        // the next UDP -> TCP roundtrip and (worse) persist that
        // stale `true` for the next use of the dialog. Forcing the
        // checkbox off keeps the UDP view tidy regardless.
        mTcpTlsEnableRemembered = mTlsEnable->isChecked();
        mTlsEnable->setChecked(false);
    }
    else if (mTcpTlsEnableRemembered && TLS_BUILT_IN)
    {
        mTlsEnable->setChecked(true);
    }
    OnTlsToggled();
}

void NetworkStreamDialog::OnTlsToggled()
{
    const bool tlsActive = mTlsGroup->isEnabled() && mTlsEnable->isChecked();
    mTlsCertPath->setEnabled(tlsActive);
    mTlsKeyPath->setEnabled(tlsActive);
    mTlsCaPath->setEnabled(tlsActive);
    mTlsRequireClientCert->setEnabled(tlsActive);
    // The note depends on whether the data is encrypted.
    CheckAddress();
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
        QStringLiteral("color: %1;").arg(ThemeControl::ErrorTextColorHex(palette().color(QPalette::Window)))
    );
    mBindForm->setRowVisible(mAddressProblem, hasProblem);

    const bool isOpen = isValid && !address.isLoopback();
    QString note = tr("Other computers on your network can send data to this port.");
    if (!mTlsGroup->isEnabled() || !mTlsEnable->isChecked())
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
    mRegexGroup->setVisible(isRegex);
}

void NetworkStreamDialog::OnRegexTemplateChanged()
{
    const QString templateName = mRegexTemplate->currentData().toString();
    if (templateName.isEmpty())
    {
        // "Custom\u2026" sentinel: hand the field back to the user
        // without clobbering whatever they already typed (a prior
        // custom session may have persisted text worth keeping).
        mRegexPattern->setReadOnly(false);
        mRegexContinuation->setEnabled(true);
        mRegexHeaderAnchor->setEnabled(
            mRegexContinuation->currentData().toInt() == static_cast<int>(loglib::ContinuationMode::UntilNextHeader)
        );
        return;
    }
    // Resolve by name. Prefer the merged registry (built-ins ∪
    // user templates); fall back to the library catalog when
    // constructed without one (tests).
    if (mRegistry != nullptr)
    {
        const auto tmpl = mRegistry->Load(templateName);
        if (tmpl.has_value())
        {
            ShowTemplate(*tmpl);
        }
    }
    else
    {
        const std::string stdName = templateName.toStdString();
        for (const loglib::RegexTemplate &t : loglib::RegexTemplateCatalog::Builtin().Builtins())
        {
            if (t.name == stdName)
            {
                ShowTemplate(t);
                break;
            }
        }
    }
    mRegexPattern->setReadOnly(true);
    mRegexContinuation->setEnabled(false);
    mRegexHeaderAnchor->setEnabled(false);
}

void NetworkStreamDialog::ShowTemplate(const loglib::RegexTemplate &tmpl)
{
    mRegexPattern->setText(QString::fromStdString(tmpl.regex.pattern));
    mRegexContinuation->setCurrentIndex(
        std::max(0, mRegexContinuation->findData(QVariant(static_cast<int>(tmpl.continuation))))
    );
    mRegexHeaderAnchor->setText(QString::fromStdString(tmpl.regex.headerAnchor));
}

void NetworkStreamDialog::Refuse(QWidget *input, const QString &reason)
{
    mPrompts.Show(this, UserPrompts::Severity::Warning, windowTitle(), reason);
    input->setFocus();
}

void NetworkStreamDialog::ChooseFile(QLineEdit *input, const QString &title, const QString &filter)
{
    const QString file = mPrompts.ChooseFileToOpen(this, {.title = title, .folder = input->text(), .filter = filter});
    if (!file.isEmpty())
    {
        input->setText(file);
    }
}

void NetworkStreamDialog::BrowseCertChain()
{
    ChooseFile(mTlsCertPath, tr("Select Certificate Chain (PEM)"), tr("PEM files (*.pem *.crt);;All files (*)"));
}

void NetworkStreamDialog::BrowsePrivateKey()
{
    ChooseFile(mTlsKeyPath, tr("Select Private Key (PEM)"), tr("PEM files (*.pem *.key);;All files (*)"));
}

void NetworkStreamDialog::BrowseCaBundle()
{
    ChooseFile(mTlsCaPath, tr("Select CA Bundle (PEM)"), tr("PEM files (*.pem *.crt);;All files (*)"));
}

void NetworkStreamDialog::Accepted()
{
    // Front-load every validation that would otherwise surface as a
    // post-accept exception inside `MainWindow::OpenNetworkStream`
    // (where the dialog has already been dismissed and the bad config
    // remembered). Each failure pops a warning and
    // returns; the dialog stays open so the user can fix the field.
    if (mFormat->currentData().toInt() == static_cast<int>(Format::Regex))
    {
        // Trim early so the same value is persisted, handed to
        // `MainWindow::OpenNetworkStream`, and compiled by PCRE2
        // below. Without this, leading/trailing whitespace would
        // leak into the saved pattern (and the parser at restore).
        const QString trimmedPattern = mRegexPattern->text().trimmed();
        if (trimmedPattern != mRegexPattern->text())
        {
            mRegexPattern->setText(trimmedPattern);
        }
        if (trimmedPattern.isEmpty())
        {
            Refuse(
                mRegexPattern,
                tr("A regex pattern is required when the wire format is 'Regex template'. "
                   "Pick a built-in template or write a custom PCRE2 pattern with `(?<Name>...)` groups.")
            );
            return;
        }
        // Pre-compile so syntax errors and "no named capture
        // groups" surface here rather than as a single error on
        // the first inbound line (at which point the dialog is
        // gone and the bad pattern already persisted).
        if (const auto checked = loglib::ValidateRegexPattern(trimmedPattern.toStdString()); !checked)
        {
            Refuse(
                mRegexPattern,
                tr("The regex pattern is not valid:\n\n%1").arg(QString::fromStdString(checked.error().message))
            );
            return;
        }
    }

    if (mTcpRadio->isChecked() && mTlsGroup->isEnabled() && mTlsEnable->isChecked())
    {
        const QString cert = mTlsCertPath->text().trimmed();
        const QString key = mTlsKeyPath->text().trimmed();
        if (cert.isEmpty() || key.isEmpty())
        {
            Refuse(
                cert.isEmpty() ? mTlsCertPath : mTlsKeyPath,
                tr("TLS is enabled but the certificate chain and private key are required.")
            );
            return;
        }
        // Path-existence checks: cheap, run on the GUI thread, and
        // give a clearer diagnostic than OpenSSL's "cannot open file"
        // returned from the producer constructor.
        if (!QFileInfo::exists(cert))
        {
            Refuse(mTlsCertPath, tr("Certificate chain file does not exist:\n%1").arg(cert));
            return;
        }
        if (!QFileInfo::exists(key))
        {
            Refuse(mTlsKeyPath, tr("Private key file does not exist:\n%1").arg(key));
            return;
        }
        const QString ca = mTlsCaPath->text().trimmed();
        if (!ca.isEmpty() && !QFileInfo::exists(ca))
        {
            Refuse(mTlsCaPath, tr("CA bundle file does not exist:\n%1").arg(ca));
            return;
        }
        if (ca.isEmpty() && mTlsRequireClientCert->isChecked())
        {
            Refuse(mTlsCaPath, tr("Requiring a client certificate needs a CA bundle to check it against."));
            return;
        }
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

QString NetworkStreamDialog::TemplateNameOf(const RegexChoice &regex) const
{
    const loglib::RegexTemplateCatalog &catalog =
        mRegistry != nullptr ? mRegistry->Catalog() : loglib::RegexTemplateCatalog::Builtin();
    const loglib::RegexTemplate *const match = catalog.FindByPattern(regex.pattern.toStdString());
    const bool isSame = match != nullptr && match->continuation == regex.continuationMode &&
                        match->regex.headerAnchor == regex.headerAnchor.toStdString();
    return isSame ? QString::fromStdString(match->name) : QString();
}

void NetworkStreamDialog::ShowConfiguration(const Config &config)
{
    ShowInputs({
        .protocol = config.protocol == Protocol::Tcp ? QStringLiteral("tcp") : QStringLiteral("udp"),
        .format = NameOf(config.format),
        .regexTemplate = TemplateNameOf(config.regex),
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

    // A template that is no longer in the catalog, or none, means a custom pattern: its text, continuation mode and
    // header anchor come back as the user left them.
    int templateIndex = inputs.regexTemplate.isEmpty() ? -1 : mRegexTemplate->findData(QVariant(inputs.regexTemplate));
    if (templateIndex < 0)
    {
        templateIndex = mRegexTemplate->findData(QVariant(RegexTemplateCustomData()));
    }
    if (templateIndex >= 0)
    {
        mRegexTemplate->setCurrentIndex(templateIndex);
    }
    if (mRegexTemplate->currentData().toString().isEmpty())
    {
        mRegexPattern->setText(inputs.regexPattern);
        mRegexContinuation->setCurrentIndex(
            std::max(0, mRegexContinuation->findData(QVariant(inputs.regexContinuation)))
        );
        mRegexHeaderAnchor->setText(inputs.regexHeaderAnchor);
    }

    ShowAddress(inputs.bindAddress);
    mPort->setValue(inputs.port);
    mMaxConcurrentClients->setValue(inputs.maxClients);

    mTlsEnable->setChecked(inputs.useTls);
    mTlsCertPath->setText(inputs.certificatePath);
    mTlsKeyPath->setText(inputs.privateKeyPath);
    mTlsCaPath->setText(inputs.caPath);
    mTlsRequireClientCert->setChecked(inputs.requireClientCertificate);
    UpdateInputs();
}

void NetworkStreamDialog::RememberInputs() const
{
    mRemembered.SaveNetworkInputs({
        .protocol = mTcpRadio->isChecked() ? QStringLiteral("tcp") : QStringLiteral("udp"),
        .format = NameOf(static_cast<Format>(mFormat->currentData().toInt())),
        // The template is stored by name, so a custom pattern that equals a template's pattern stays custom.
        .regexTemplate = mRegexTemplate->currentData().toString(),
        .regexPattern = mRegexPattern->text(),
        .regexContinuation = mRegexContinuation->currentData().toInt(),
        .regexHeaderAnchor = mRegexHeaderAnchor->text(),
        .bindAddress = Address(),
        .port = mPort->value(),
        .maxClients = mMaxConcurrentClients->value(),
        // While UDP is chosen the box is off, but the choice for TCP is still the one to remember.
        .useTls = mTcpRadio->isChecked() ? mTlsEnable->isChecked() : mTcpTlsEnableRemembered,
        .certificatePath = mTlsCertPath->text(),
        .privateKeyPath = mTlsKeyPath->text(),
        .caPath = mTlsCaPath->text(),
        .requireClientCertificate = mTlsRequireClientCert->isChecked(),
    });
}

NetworkStreamDialog::Config NetworkStreamDialog::Configuration() const
{
    Config out;
    out.protocol = mTcpRadio->isChecked() ? Protocol::Tcp : Protocol::Udp;
    out.format = static_cast<Format>(mFormat->currentData().toInt());
    out.regex.pattern = mRegexPattern->text();
    out.regex.continuationMode = static_cast<loglib::ContinuationMode>(mRegexContinuation->currentData().toInt());
    out.regex.headerAnchor = mRegexHeaderAnchor->text();
    out.bindAddress = Address();
    out.port = static_cast<uint16_t>(mPort->value());
    out.maxConcurrentClients = static_cast<size_t>(mMaxConcurrentClients->value());
    out.tlsEnabled = mTlsGroup->isEnabled() && mTlsEnable->isChecked();
    out.tlsCertChainPath = mTlsCertPath->text();
    out.tlsPrivateKeyPath = mTlsKeyPath->text();
    out.tlsCaBundlePath = mTlsCaPath->text();
    out.tlsRequireClientCertificate = mTlsRequireClientCert->isChecked();
    return out;
}
