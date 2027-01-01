/**
 * @brief The TLS settings of a network stream: whether to encrypt, the files, and whether clients need a certificate.
 *
 * NetworkStreamDialog contains one. TLS works with TCP only and only in a build that has it, and the widget handles
 * both: it turns itself off for UDP and brings the choice back for TCP.
 */
#pragma once

#include "dialogs/input_problem.hpp"
#include "session/live_stream.hpp"
#include "settings/remembered_state.hpp"

#include <QGroupBox>

#include <optional>

class QCheckBox;
class QFormLayout;
class QLineEdit;

namespace logapp
{

class UserPrompts;

/** @brief A group of fields for TLS. */
class NetworkTlsFields : public QGroupBox
{
    Q_OBJECT

public:
    /** @brief Creates the fields, with TLS off. The prompts choose the files and must outlive the widget. */
    NetworkTlsFields(UserPrompts &prompts, QWidget *parent);

    /** @brief Says which protocol the stream uses. */
    void SetTcp(bool isTcp);

    /** @brief Fills the fields with earlier inputs. Call SetTcp afterwards. */
    void Show(const RememberedState::NetworkInputs &inputs);

    /** @brief Writes the fields into the inputs to remember. The choice is kept while UDP has TLS off. */
    void Remember(RememberedState::NetworkInputs &inputs) const;

    /** @brief Writes the fields into the settings of a stream. */
    void Configure(NetworkStreamConfig &config) const;

    /** @brief Whether the stream will be encrypted. */
    [[nodiscard]] bool IsEncrypted() const;

    /** @brief What keeps the files from being used, if the stream is to be encrypted. */
    [[nodiscard]] std::optional<InputProblem> Problem() const;

signals:
    /** @brief Whether the stream is encrypted may have changed. */
    void encryptionChanged();

private:
    /** @brief Adds a row for the path of a file, with a button that opens the file picker. */
    [[nodiscard]] QLineEdit *AddPathRow(
        QFormLayout *layout,
        const QString &label,
        const QString &buttonText,
        const QString &buttonName,
        const QString &pickerTitle,
        const QString &filter
    );

    /** @brief Enables the fields that the choice needs. */
    void UpdateEnabled();

    UserPrompts &mPrompts;
    QCheckBox *mEnable = nullptr;
    QLineEdit *mCertPath = nullptr;
    QLineEdit *mKeyPath = nullptr;
    QLineEdit *mCaPath = nullptr;
    QCheckBox *mRequireClientCert = nullptr;

    bool mIsTcp = true;

    // The choice for TCP, while UDP has TLS off.
    bool mTcpChoice = false;
};

} // namespace logapp
