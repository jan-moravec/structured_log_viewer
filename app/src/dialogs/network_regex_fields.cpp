#include "dialogs/network_regex_fields.hpp"

#include "settings/regex_template_registry.hpp"

#include <loglib/parse/regex_pattern_checks.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QList>

#include <algorithm>

namespace logapp
{

NetworkRegexFields::NetworkRegexFields(const RegexTemplateRegistry &templates, QWidget *parent)
    : QGroupBox(tr("Regex template"), parent), mRegistry(templates)
{
    auto *const layout = new QFormLayout(this);
    mTemplate = new QComboBox(this);
    for (const RegexTemplateRegistry::Listing &listed : mRegistry.Available())
    {
        QString label = listed.name;
        if (listed.fromUser)
        {
            label = tr("%1 (user)").arg(listed.name);
        }
        if (!listed.autoDetect)
        {
            label = tr("%1 (manual only)").arg(label);
        }
        mTemplate->addItem(label, listed.name);
    }
    mTemplate->addItem(tr("Custom\u2026"), QString());
    mTemplate->setToolTip(
        tr("Pick a built-in or user PCRE2 template, or 'Custom\u2026' to write your own. "
           "A user template replaces a built-in one with the same name.")
    );
    mTemplate->setAccessibleName(tr("Regex template"));
    mTemplate->setObjectName(QStringLiteral("networkRegexTemplate"));
    layout->addRow(tr("Te&mplate:"), mTemplate); // codespell:ignore

    mPattern = new QLineEdit(this);
    mPattern->setPlaceholderText(tr(R"(PCRE2 pattern, e.g. ^(?<Level>\w+) (?<Message>.*)$)"));
    mPattern->setToolTip(
        tr("PCRE2 regex with `(?<Name>...)` named capture groups; each group becomes a column. "
           "Read-only when a built-in template is selected (the pattern preview comes from "
           "the registry).")
    );
    mPattern->setAccessibleName(tr("Regex pattern"));
    mPattern->setObjectName(QStringLiteral("networkRegexPattern"));
    layout->addRow(tr("&Pattern:"), mPattern);

    mContinuation = new QComboBox(this);
    mContinuation->addItem(tr("None"), static_cast<int>(loglib::ContinuationMode::None));
    mContinuation->addItem(tr("Indented lines"), static_cast<int>(loglib::ContinuationMode::Indented));
    mContinuation->addItem(tr("Until next header"), static_cast<int>(loglib::ContinuationMode::UntilNextHeader));
    mContinuation->setToolTip(tr("How lines that do not start a record are joined to the record before them."));
    mContinuation->setAccessibleName(tr("Regex continuation"));
    mContinuation->setObjectName(QStringLiteral("networkRegexContinuation"));
    layout->addRow(tr("Co&ntinuation:"), mContinuation);

    mHeaderAnchor = new QLineEdit(this);
    mHeaderAnchor->setPlaceholderText(tr("Pattern of the first line of a record; empty uses the pattern above"));
    mHeaderAnchor->setAccessibleName(tr("Regex: record starts with"));
    mHeaderAnchor->setObjectName(QStringLiteral("networkRegexHeaderAnchor"));
    layout->addRow(tr("Record st&arts with:"), mHeaderAnchor);
    connect(mContinuation, &QComboBox::currentIndexChanged, this, [this] {
        mHeaderAnchor->setEnabled(
            !mPattern->isReadOnly() &&
            mContinuation->currentData().toInt() == static_cast<int>(loglib::ContinuationMode::UntilNextHeader)
        );
    });

    auto *const hint = new QLabel(tr("Manage templates from <b>Settings &rarr; Regex Templates\u2026</b>"), this);
    hint->setToolTip(
        tr("Use the dedicated editor (Settings menu) to create, edit, validate, or delete "
           "regex templates. This dialog only consumes the catalog.")
    );
    hint->setTextFormat(Qt::RichText);
    hint->setWordWrap(true);
    layout->addRow(QString{}, hint);

    connect(mTemplate, &QComboBox::currentIndexChanged, this, &NetworkRegexFields::OnTemplatePicked);
    OnTemplatePicked();
}

void NetworkRegexFields::Show(const RememberedState::NetworkInputs &inputs)
{
    int index = inputs.regexTemplate.isEmpty() ? -1 : mTemplate->findData(inputs.regexTemplate);
    if (index < 0)
    {
        index = mTemplate->findData(QString());
    }
    mTemplate->setCurrentIndex(index);
    if (mTemplate->currentData().toString().isEmpty())
    {
        mPattern->setText(inputs.regexPattern);
        mContinuation->setCurrentIndex(std::max(0, mContinuation->findData(inputs.regexContinuation)));
        mHeaderAnchor->setText(inputs.regexHeaderAnchor);
    }
    OnTemplatePicked();
}

void NetworkRegexFields::Remember(RememberedState::NetworkInputs &inputs) const
{
    // The template is stored by name, so an own pattern that equals a template's pattern stays an own one.
    inputs.regexTemplate = mTemplate->currentData().toString();
    inputs.regexPattern = mPattern->text();
    inputs.regexContinuation = mContinuation->currentData().toInt();
    inputs.regexHeaderAnchor = mHeaderAnchor->text();
}

NetworkStreamConfig::RegexChoice NetworkRegexFields::Choice() const
{
    NetworkStreamConfig::RegexChoice choice;
    choice.pattern = mPattern->text();
    choice.continuationMode = static_cast<loglib::ContinuationMode>(mContinuation->currentData().toInt());
    choice.headerAnchor = mHeaderAnchor->text();
    return choice;
}

QString NetworkRegexFields::TemplateNameOf(const NetworkStreamConfig::RegexChoice &regex) const
{
    const loglib::RegexTemplate *const match = mRegistry.Catalog().FindByPattern(regex.pattern.toStdString());
    const bool isSame = match != nullptr && match->continuation == regex.continuationMode &&
                        match->regex.headerAnchor == regex.headerAnchor.toStdString();
    return isSame ? QString::fromStdString(match->name) : QString();
}

std::optional<InputProblem> NetworkRegexFields::TrimAndCheck()
{
    // The trimmed pattern is what gets saved and compiled.
    if (const QString trimmed = mPattern->text().trimmed(); trimmed != mPattern->text())
    {
        mPattern->setText(trimmed);
    }
    if (mPattern->text().isEmpty())
    {
        return InputProblem{
            .input = mPattern,
            .reason =
                tr("A regex pattern is required when the wire format is 'Regex template'. "
                   "Pick a built-in template or write a custom PCRE2 pattern with `(?<Name>...)` groups."),
        };
    }
    // A bad pattern would otherwise show as an error on the first line that arrives, after it was saved.
    if (const auto checked = loglib::ValidateRegexPattern(mPattern->text().toStdString()); !checked)
    {
        return InputProblem{
            .input = mPattern,
            .reason = tr("The regex pattern is not valid:\n\n%1").arg(QString::fromStdString(checked.error().message)),
        };
    }
    return std::nullopt;
}

void NetworkRegexFields::OnTemplatePicked()
{
    const QString name = mTemplate->currentData().toString();
    const bool isOwn = name.isEmpty();
    if (!isOwn)
    {
        if (const auto picked = mRegistry.Load(name); picked.has_value())
        {
            mPattern->setText(QString::fromStdString(picked->regex.pattern));
            mContinuation->setCurrentIndex(
                std::max(0, mContinuation->findData(static_cast<int>(picked->continuation)))
            );
            mHeaderAnchor->setText(QString::fromStdString(picked->regex.headerAnchor));
        }
    }
    // An own pattern starts with whatever the fields hold, which may be worth keeping.
    mPattern->setReadOnly(!isOwn);
    mContinuation->setEnabled(isOwn);
    mHeaderAnchor->setEnabled(
        isOwn && mContinuation->currentData().toInt() == static_cast<int>(loglib::ContinuationMode::UntilNextHeader)
    );
}

} // namespace logapp
