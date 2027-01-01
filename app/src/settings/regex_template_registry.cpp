#include "settings/regex_template_registry.hpp"

#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <string_view>
#include <utility>
#include <vector>

namespace logapp
{

namespace
{

std::vector<UserFileLibrary<loglib::RegexTemplate>::Item> BuiltinTemplates()
{
    std::vector<UserFileLibrary<loglib::RegexTemplate>::Item> templates;
    for (const loglib::RegexTemplate &tmpl : loglib::RegexTemplateCatalog::Builtin().Builtins())
    {
        templates.push_back({.entry = tmpl, .fromUser = false, .path = {}});
    }
    return templates;
}

UserFileLibrary<loglib::RegexTemplate>::Format TemplateFormat()
{
    return {
        .kind = QStringLiteral("regex template"),
        .parse = [](std::string_view content) { return loglib::ParseRegexTemplate(content); },
        .serialize = [](const loglib::RegexTemplate &tmpl) { return loglib::SerializeRegexTemplate(tmpl); },
    };
}

} // namespace

RegexTemplateRegistry::RegexTemplateRegistry(const QDir &folder, QObject *parent)
    : QObject(parent), mTemplates(folder, BuiltinTemplates(), TemplateFormat())
{
    RebuildCatalog();
}

QList<RegexTemplateRegistry::Listing> RegexTemplateRegistry::Available() const
{
    QList<Listing> out;
    out.reserve(static_cast<qsizetype>(mTemplates.Items().size()));
    for (const auto &[name, item] : mTemplates.Items())
    {
        out.append(
            Listing{
                .name = name,
                .fromUser = item.fromUser,
                .priority = item.entry.priority,
                .autoDetect = item.entry.autoDetect,
            }
        );
    }
    return out;
}

std::optional<loglib::RegexTemplate> RegexTemplateRegistry::Load(const QString &name) const
{
    const auto *const item = mTemplates.Find(name);
    return item != nullptr ? std::optional(item->entry) : std::nullopt;
}

QDir RegexTemplateRegistry::UserTemplatesDir() const
{
    return mTemplates.Folder();
}

bool RegexTemplateRegistry::RevealUserTemplatesDir() const
{
    return RevealFolder(mTemplates.Folder());
}

void RegexTemplateRegistry::SaveUserTemplate(const QString &name, loglib::RegexTemplate tmpl)
{
    mTemplates.Save(name, std::move(tmpl));
    Publish();
}

void RegexTemplateRegistry::Reload()
{
    mTemplates.Reload();
    Publish();
}

void RegexTemplateRegistry::DeleteUserTemplate(const QString &name)
{
    mTemplates.Delete(name);
    Publish();
}

bool RegexTemplateRegistry::IsUserTemplate(const QString &name) const
{
    return mTemplates.IsFromUser(name);
}

bool RegexTemplateRegistry::WouldReplaceUserTemplate(const QString &name) const
{
    return mTemplates.WouldReplace(name);
}

void RegexTemplateRegistry::Publish()
{
    RebuildCatalog();
    emit templatesChanged();
}

void RegexTemplateRegistry::RebuildCatalog()
{
    // Only user templates are extras. The built-ins are already in the catalog.
    std::vector<loglib::RegexTemplate> extras;
    extras.reserve(mTemplates.Items().size());
    for (const auto &[name, item] : mTemplates.Items())
    {
        if (item.fromUser)
        {
            extras.push_back(item.entry);
        }
    }
    mCatalog = loglib::RegexTemplateCatalog::Builtin().WithExtras(std::move(extras));
}

} // namespace logapp
