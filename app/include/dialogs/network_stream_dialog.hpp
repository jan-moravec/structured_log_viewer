/**
 * @brief The dialog that asks how to receive a log over the network.
 *
 * SessionOpener shows it and opens the stream with the choices.
 */
#pragma once

#include "dialogs/input_problem.hpp"
#include "session/live_stream.hpp"
#include "settings/remembered_state.hpp"

#include <QDialog>
#include <QString>

class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QGroupBox;

namespace logapp
{

class NetworkRegexFields;
class NetworkTlsFields;
class RegexTemplateRegistry;
class UserPrompts;

/**
 * @brief Lets the user choose the protocol, the address and port, the format, and for TCP a certificate and key for
 * TLS.
 *
 * The fields for TLS are there only in a build with TLS support. The next dialog begins with the inputs of the last
 * one.
 */
class NetworkStreamDialog : public QDialog
{
    Q_OBJECT

public:
    /** @brief The choices, which are those of the stream that is opened with them. */
    using Config = NetworkStreamConfig;
    using Protocol = Config::Protocol;
    using Format = Config::Format;
    using RegexChoice = Config::RegexChoice;

    /** @brief Creates the dialog with the inputs of the last time. The templates fill the list of formats. */
    explicit NetworkStreamDialog(
        UserPrompts &prompts,
        RememberedState &remembered,
        const RegexTemplateRegistry &templates,
        QWidget *parent = nullptr
    );

    /** @brief Fills in the choices of a stream that was opened before, in place of the last inputs. */
    void ShowConfiguration(const Config &config);

    /** @brief Returns the choices. Use it after the dialog was accepted. */
    [[nodiscard]] Config Configuration() const;

private slots:
    void OnProtocolChanged();
    void OnFormatChanged();
    void Accepted();

private:
    /** @brief Creates the choice between TCP and UDP. */
    [[nodiscard]] QWidget *CreateProtocolBox();

    /** @brief Creates the list of the formats. */
    [[nodiscard]] QWidget *CreateFormatBox();

    /** @brief Creates the fields for the address, the port and the number of clients. */
    void CreateAddressForm(QGroupBox *box);

    void ShowLastInputs();
    void ShowInputs(const RememberedState::NetworkInputs &inputs);

    /** @brief Enables and shows the inputs that the current choices need. */
    void UpdateInputs();

    void RememberInputs() const;

    /** @brief The address of the current choice. */
    [[nodiscard]] QString Address() const;

    /** @brief Selects the choice that stands for an address. */
    void ShowAddress(const QString &address);

    /** @brief Shows the notes for the current address, and allows OK only if it is one. */
    void CheckAddress();

    /** @brief Tells what is wrong with an input and puts the cursor there. */
    void Refuse(const InputProblem &problem);

    UserPrompts &mPrompts;
    RememberedState &mRemembered;
    QRadioButton *mTcpRadio = nullptr;
    QRadioButton *mUdpRadio = nullptr;
    QComboBox *mFormat = nullptr;

    /** @brief Shown while the format is a regular expression. */
    NetworkRegexFields *mRegex = nullptr;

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

    NetworkTlsFields *mTls = nullptr;
};

} // namespace logapp
