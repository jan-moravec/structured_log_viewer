/**
 * @brief The regular expression of a network stream: a template, or an own pattern with its continuation.
 *
 * NetworkStreamDialog contains one and shows it while the format of the stream is a regular expression. The templates
 * are only read here. RegexTemplatesEditor changes them.
 */
#pragma once

#include "dialogs/input_problem.hpp"
#include "session/live_stream.hpp"
#include "settings/remembered_state.hpp"

#include <QGroupBox>
#include <QString>

#include <optional>

class QComboBox;
class QLineEdit;

namespace logapp
{

class RegexTemplateRegistry;

/** @brief A group of fields for a regular expression. */
class NetworkRegexFields : public QGroupBox
{
    Q_OBJECT

public:
    /** @brief Lists the templates as they are now. The registry must outlive the widget. */
    NetworkRegexFields(const RegexTemplateRegistry &templates, QWidget *parent);

    /**
     * @brief Fills the fields with earlier inputs.
     *
     * A template that is no longer there, or none, means an own pattern, which comes back as the user left it.
     */
    void Show(const RememberedState::NetworkInputs &inputs);

    /** @brief Writes the fields into the inputs to remember. */
    void Remember(RememberedState::NetworkInputs &inputs) const;

    /** @brief How the fields say to parse. */
    [[nodiscard]] NetworkStreamConfig::RegexChoice Choice() const;

    /** @brief The name of the template that parses the same way as the given choice. Empty if there is none. */
    [[nodiscard]] QString TemplateNameOf(const NetworkStreamConfig::RegexChoice &regex) const;

    /** @brief Trims the pattern, and says what keeps it from being used. */
    [[nodiscard]] std::optional<InputProblem> TrimAndCheck();

private:
    /** @brief Fills the fields of the picked template, or frees them for an own pattern. */
    void OnTemplatePicked();

    const RegexTemplateRegistry &mRegistry;

    // The user data of an entry is the name of the template, and empty for an own pattern.
    QComboBox *mTemplate = nullptr;
    QLineEdit *mPattern = nullptr;
    QComboBox *mContinuation = nullptr;
    QLineEdit *mHeaderAnchor = nullptr;
};

} // namespace logapp
