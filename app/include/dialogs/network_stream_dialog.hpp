#pragma once

#include "session/live_stream.hpp"
#include "settings/remembered_state.hpp"

#include <QDialog>
#include <QString>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QGroupBox;
class RegexTemplateRegistry;
class UserPrompts;
namespace loglib
{
struct RegexTemplate;
}
/// Modal dialog for `MainWindow::OpenNetworkStream`. Lets the user
/// pick a protocol (TCP or UDP), a bind address + port, and (TCP-only,
/// only when the binary is built with TLS support) optional TLS cert /
/// key paths. The next dialog begins with the inputs of
/// the last one.
///
/// The dialog is intentionally programmatically constructed (not from
/// a `.ui` file): the layout is small, gating the TLS group on a
/// build-time `LOGLIB_HAS_TLS` flag is awkward in static UI XML, and
/// keeping it here makes the test surface (constructor + getters)
/// trivially mockable.
class NetworkStreamDialog : public QDialog
{
    Q_OBJECT

public:
    /** @brief The choices, which are those of the stream that is opened with them. */
    using Config = NetworkStreamConfig;
    using Protocol = Config::Protocol;
    using Format = Config::Format;
    using RegexChoice = Config::RegexChoice;

    /// @p registry feeds the regex template picker (built-ins ∪
    /// user templates), snapshotted at construction — later
    /// registry changes don't update an open dialog. Pass nullptr
    /// (tests and minimal-fixture entry points) to fall back to
    /// the library's built-in catalog only.
    explicit NetworkStreamDialog(
        UserPrompts &prompts,
        RememberedState &remembered,
        RegexTemplateRegistry *registry = nullptr,
        QWidget *parent = nullptr
    );

    /** @brief Fills in the choices of a stream that was opened before, in place of the last inputs. */
    void ShowConfiguration(const Config &config);

    /// Snapshot of the user's choices. Only meaningful after `exec()`
    /// returned `Accepted`.
    [[nodiscard]] Config Configuration() const;

private slots:
    void OnProtocolChanged();
    void OnTlsToggled();
    void OnFormatChanged();
    void OnRegexTemplateChanged();
    void BrowseCertChain();
    void BrowsePrivateKey();
    void BrowseCaBundle();
    void Accepted();

private:
    void ShowLastInputs();
    void ShowInputs(const RememberedState::NetworkInputs &inputs);

    /** @brief Enables and shows the inputs that the current choices need. */
    void UpdateInputs();

    /** @brief The name of the template that parses the same way as the given choice. Empty if there is none. */
    [[nodiscard]] QString TemplateNameOf(const RegexChoice &regex) const;

    void RememberInputs() const;

    /** @brief The address of the current choice. */
    [[nodiscard]] QString Address() const;

    /** @brief Selects the choice that stands for an address. */
    void ShowAddress(const QString &address);

    /** @brief Shows the notes for the current address, and allows OK only if it is one. */
    void CheckAddress();

    /** @brief Tells what is wrong with an input and puts the cursor there. */
    void Refuse(QWidget *input, const QString &reason);

    /** @brief Lets the user choose a file for one of the TLS inputs. */
    void ChooseFile(QLineEdit *input, const QString &title, const QString &filter);

    /// Shows a template's pattern, continuation mode and header anchor.
    void ShowTemplate(const loglib::RegexTemplate &tmpl);

    UserPrompts &mPrompts;
    RememberedState &mRemembered;
    QRadioButton *mTcpRadio = nullptr;
    QRadioButton *mUdpRadio = nullptr;
    QComboBox *mFormat = nullptr;
    /// Regex template picker; visible only when `Format::Regex` is
    /// selected. Combobox userData holds the template's display
    /// `name` (stable across rebuilds); a sentinel "Custom..."
    /// entry with empty userData enables `mRegexPattern` below.
    /// Template CRUD lives in `RegexTemplatesEditor`
    /// (`Settings -> Regex templates...`); this dialog is
    /// read-only against the catalog.
    QGroupBox *mRegexGroup = nullptr;
    QComboBox *mRegexTemplate = nullptr;
    QLineEdit *mRegexPattern = nullptr;
    /// Continuation mode and header anchor of the regex. Filled from the
    /// template and read-only for a template; editable for a custom pattern.
    QComboBox *mRegexContinuation = nullptr;
    QLineEdit *mRegexHeaderAnchor = nullptr;

    /** @brief Who can send data: this computer, everyone who reaches it, or whoever reaches the typed address. */
    QComboBox *mListenOn = nullptr;

    /** @brief The typed address. Its row is shown only while the choice needs it. */
    QLineEdit *mBindAddress = nullptr;
    QFormLayout *mBindForm = nullptr;

    /** @brief Warns that other computers can send data. */
    QLabel *mAddressNote = nullptr;

    /** @brief Says what is wrong with the typed address. */
    QLabel *mAddressProblem = nullptr;
    QPushButton *mOkButton = nullptr;
    QSpinBox *mPort = nullptr;
    QSpinBox *mMaxConcurrentClients = nullptr;

    QGroupBox *mTlsGroup = nullptr;
    QCheckBox *mTlsEnable = nullptr;
    QLineEdit *mTlsCertPath = nullptr;
    QLineEdit *mTlsKeyPath = nullptr;
    QLineEdit *mTlsCaPath = nullptr;
    QCheckBox *mTlsRequireClientCert = nullptr;

    /// Captured TCP TLS state so we can restore it when the user
    /// toggles UDP -> TCP after disabling TLS in the UDP step.
    /// `OnProtocolChanged` writes the prior TCP TLS-enable state here
    /// before forcing the checkbox off for UDP, then reads it back when
    /// returning to TCP.
    bool mTcpTlsEnableRemembered = false;

    /// Non-owning. The app's regex template registry (built-ins +
    /// user templates), constructed once in `main()` and outliving
    /// this dialog. Null in tests; the dialog then falls back to
    /// the library's built-in catalog only.
    RegexTemplateRegistry *mRegistry = nullptr;
};
