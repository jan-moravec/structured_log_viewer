/**
 * @brief Keeps the regular expression templates of the program and of the user.
 *
 * A template tells how to read a log format that is only text. The program brings some, and the user can save more as
 * files. The editor changes them here, the network dialog lists them, and every session passes the catalog to format
 * detection.
 */
#pragma once

#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <QDir>
#include <QList>
#include <QObject>
#include <QString>

#include <map>
#include <optional>

/**
 * @brief The templates of the program together with those that the user saved.
 *
 * A template of the user hides one of the program with the same name in the list. Detection still tries the templates
 * of the program first.
 */
class RegexTemplateRegistry : public QObject
{
    Q_OBJECT

public:
    /** @brief Reads the templates of the user from folder. */
    explicit RegexTemplateRegistry(QDir folder, QObject *parent = nullptr);

    /** @brief What a list of templates shows about one of them. */
    struct Listing
    {
        QString name;
        bool fromUser = false;
        int priority = 0;
        bool autoDetect = true;
    };

    /** @brief All templates, sorted by name. A template that the user replaced appears once, as one of the user. */
    [[nodiscard]] QList<Listing> Available() const;

    /** @brief The template with this name. The one of the user wins. */
    [[nodiscard]] std::optional<loglib::RegexTemplate> Load(const QString &name) const;

    /**
     * @brief The templates in the form that format detection needs.
     *
     * Copy it for a worker. That is cheap, and the copy does not change when the files are read again.
     */
    [[nodiscard]] const loglib::RegexTemplateCatalog &Catalog() const noexcept
    {
        return mCatalog;
    }

    /** @brief The folder with the files of the user. It is created if it does not exist. */
    [[nodiscard]] QDir UserTemplatesDir() const;

    /** @brief Shows the folder of the user in the file manager. Returns false if that failed. */
    [[nodiscard]] bool RevealUserTemplatesDir() const;

    /**
     * @brief Saves a template of the user and makes it available.
     *
     * @param name Also becomes the name of the file and of the template itself.
     * @throws std::runtime_error If SanitiseTemplateName refuses the name, or if the file cannot be written.
     */
    void SaveUserTemplate(const QString &name, loglib::RegexTemplate tmpl);

    /** @brief Reads the files of the user again, for when they were changed outside of the program. */
    void Reload();

    /**
     * @brief Deletes the file of a template of the user. It is no error if the file is already gone.
     *
     * @throws std::runtime_error If the user has no template with this name, or if the file cannot be deleted.
     */
    void DeleteUserTemplate(const QString &name);

    /** @brief Whether the user has a template with this name, which can then be edited and deleted. */
    [[nodiscard]] bool IsUserTemplate(const QString &name) const;

    /**
     * @brief Whether saving under this name would replace a template of the user.
     *
     * That includes a file that is not listed because it could not be read.
     */
    [[nodiscard]] bool WouldReplaceUserTemplate(const QString &name) const;

    /**
     * @brief Checks that a name can be used as the name of a file on every system.
     *
     * The rules are the same as for the names of themes.
     *
     * @return The unchanged name.
     * @throws std::runtime_error If the name cannot be used. The message tells why.
     */
    [[nodiscard]] static QString SanitiseTemplateName(const QString &name);

signals:
    /** @brief The files were read again, so the templates may have changed. */
    void templatesChanged();

private:
    /** @brief Reads the files of the user, and builds the index and the catalog from them. */
    void Discover();
    void RebuildCatalog();

    struct IndexEntry
    {
        loglib::RegexTemplate tmpl;
        bool fromUser = false;
    };
    QDir mFolder;
    /** @brief All templates by name. */
    std::map<QString, IndexEntry> mIndex;
    loglib::RegexTemplateCatalog mCatalog = loglib::RegexTemplateCatalog::Builtin();
};
