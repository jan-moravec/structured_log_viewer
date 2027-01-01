#include "dialogs/network_tls_fields.hpp"

#include "support/user_prompts.hpp"

#include <QCheckBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>

namespace logapp
{

namespace
{

/** Wide enough for the end of most paths. */
constexpr int PATH_LETTERS = 50;

#ifdef LOGLIB_HAS_TLS
constexpr bool TLS_BUILT_IN = true;
#else
constexpr bool TLS_BUILT_IN = false;
#endif

} // namespace

NetworkTlsFields::NetworkTlsFields(UserPrompts &prompts, QWidget *parent)
    : QGroupBox(tr("TLS (TCP only)"), parent), mPrompts(prompts)
{
    auto *const layout = new QFormLayout(this);
    mEnable = new QCheckBox(tr("&Enable TLS"), this);
    mEnable->setObjectName(QStringLiteral("networkTlsEnable"));
    mEnable->setAccessibleName(tr("Enable TLS for this TCP listener"));
    layout->addRow(mEnable);

    mCertPath = AddPathRow(
        layout,
        tr("Certificate c&hain:"),
        tr("Bro&wse\u2026"),
        tr("Browse for certificate chain"),
        tr("Select Certificate Chain (PEM)"),
        tr("PEM files (*.pem *.crt);;All files (*)")
    );
    mCertPath->setObjectName(QStringLiteral("networkTlsCertPath"));
    mCertPath->setPlaceholderText(tr("PEM file with the server certificate chain"));
    mCertPath->setAccessibleName(tr("TLS certificate chain path"));

    mKeyPath = AddPathRow(
        layout,
        tr("Private &key:"),
        tr("Brow&se\u2026"),
        tr("Browse for private key"),
        tr("Select Private Key (PEM)"),
        tr("PEM files (*.pem *.key);;All files (*)")
    );
    mKeyPath->setObjectName(QStringLiteral("networkTlsKeyPath"));
    mKeyPath->setPlaceholderText(tr("PEM file with the server private key"));
    mKeyPath->setAccessibleName(tr("TLS private key path"));

    mCaPath = AddPathRow(
        layout,
        tr("CA &bundle:"),
        tr("Br&owse\u2026"),
        tr("Browse for CA bundle"),
        tr("Select CA Bundle (PEM)"),
        tr("PEM files (*.pem *.crt);;All files (*)")
    );
    mCaPath->setObjectName(QStringLiteral("networkTlsCaPath"));
    mCaPath->setPlaceholderText(tr("PEM CA bundle, needed to check client certificates"));
    mCaPath->setAccessibleName(tr("TLS CA bundle path"));

    mRequireClientCert = new QCheckBox(tr("Require &valid client certificate"), this);
    mRequireClientCert->setObjectName(QStringLiteral("networkTlsRequireClientCert"));
    mRequireClientCert->setAccessibleName(tr("Require valid client certificate"));
    layout->addRow(mRequireClientCert);

    // The fields are there in every build, so that the dialog looks the same. Without TLS the group says why it is off.
    if (!TLS_BUILT_IN)
    {
        setToolTip(tr("This build was compiled without LOGLIB_NETWORK_TLS=ON; rebuild with TLS to enable."));
    }
    setEnabled(TLS_BUILT_IN);
    connect(mEnable, &QCheckBox::toggled, this, &NetworkTlsFields::UpdateEnabled);
}

QLineEdit *NetworkTlsFields::AddPathRow(
    QFormLayout *layout,
    const QString &label,
    const QString &buttonText,
    const QString &buttonName,
    const QString &pickerTitle,
    const QString &filter
)
{
    auto *const edit = new QLineEdit(this);
    edit->setMinimumWidth(edit->fontMetrics().averageCharWidth() * PATH_LETTERS);
    // The end of a path tells more than its start, and the cursor keeps it in view.
    connect(edit, &QLineEdit::textChanged, edit, &QWidget::setToolTip);
    connect(edit, &QLineEdit::editingFinished, edit, [edit] { edit->end(false); });

    // All three buttons say Browse, so screen readers need the name to tell them apart.
    auto *const button = new QPushButton(buttonText, this);
    button->setAccessibleName(buttonName);
    button->setToolTip(buttonName);
    connect(button, &QPushButton::clicked, this, [this, edit, pickerTitle, filter] {
        const QString file =
            mPrompts.ChooseFileToOpen(window(), {.title = pickerTitle, .folder = edit->text(), .filter = filter});
        if (!file.isEmpty())
        {
            edit->setText(file);
        }
    });

    auto *const row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(edit, 1);
    row->addWidget(button);
    auto *const caption = new QLabel(label, this);
    caption->setBuddy(edit);
    layout->addRow(caption, row);
    return edit;
}

void NetworkTlsFields::SetTcp(bool isTcp)
{
    mIsTcp = isTcp;
    setEnabled(isTcp && TLS_BUILT_IN);
    if (!isTcp)
    {
        // Keep the choice for TCP, also if it is off, and show UDP without TLS.
        mTcpChoice = mEnable->isChecked();
        mEnable->setChecked(false);
    }
    else if (mTcpChoice && TLS_BUILT_IN)
    {
        mEnable->setChecked(true);
    }
    UpdateEnabled();
}

void NetworkTlsFields::Show(const RememberedState::NetworkInputs &inputs)
{
    mEnable->setChecked(inputs.useTls);
    mTcpChoice = inputs.useTls;
    mCertPath->setText(inputs.certificatePath);
    mKeyPath->setText(inputs.privateKeyPath);
    mCaPath->setText(inputs.caPath);
    mRequireClientCert->setChecked(inputs.requireClientCertificate);
}

void NetworkTlsFields::Remember(RememberedState::NetworkInputs &inputs) const
{
    inputs.useTls = mIsTcp ? mEnable->isChecked() : mTcpChoice;
    inputs.certificatePath = mCertPath->text();
    inputs.privateKeyPath = mKeyPath->text();
    inputs.caPath = mCaPath->text();
    inputs.requireClientCertificate = mRequireClientCert->isChecked();
}

void NetworkTlsFields::Configure(NetworkStreamConfig &config) const
{
    config.tlsEnabled = IsEncrypted();
    config.tlsCertChainPath = mCertPath->text();
    config.tlsPrivateKeyPath = mKeyPath->text();
    config.tlsCaBundlePath = mCaPath->text();
    config.tlsRequireClientCertificate = mRequireClientCert->isChecked();
}

bool NetworkTlsFields::IsEncrypted() const
{
    return isEnabled() && mEnable->isChecked();
}

std::optional<InputProblem> NetworkTlsFields::Problem() const
{
    if (!mIsTcp || !IsEncrypted())
    {
        return std::nullopt;
    }
    const QString cert = mCertPath->text().trimmed();
    const QString key = mKeyPath->text().trimmed();
    if (cert.isEmpty() || key.isEmpty())
    {
        return InputProblem{
            .input = cert.isEmpty() ? mCertPath : mKeyPath,
            .reason = tr("TLS is enabled but the certificate chain and private key are required."),
        };
    }
    // A missing file says more here than the error of the TLS library when the stream starts.
    if (!QFileInfo::exists(cert))
    {
        return InputProblem{.input = mCertPath, .reason = tr("Certificate chain file does not exist:\n%1").arg(cert)};
    }
    if (!QFileInfo::exists(key))
    {
        return InputProblem{.input = mKeyPath, .reason = tr("Private key file does not exist:\n%1").arg(key)};
    }
    const QString ca = mCaPath->text().trimmed();
    if (!ca.isEmpty() && !QFileInfo::exists(ca))
    {
        return InputProblem{.input = mCaPath, .reason = tr("CA bundle file does not exist:\n%1").arg(ca)};
    }
    if (ca.isEmpty() && mRequireClientCert->isChecked())
    {
        return InputProblem{
            .input = mCaPath,
            .reason = tr("Requiring a client certificate needs a CA bundle to check it against."),
        };
    }
    return std::nullopt;
}

void NetworkTlsFields::UpdateEnabled()
{
    const bool isActive = IsEncrypted();
    mCertPath->setEnabled(isActive);
    mKeyPath->setEnabled(isActive);
    mCaPath->setEnabled(isActive);
    mRequireClientCert->setEnabled(isActive);
    emit encryptionChanged();
}

} // namespace logapp
