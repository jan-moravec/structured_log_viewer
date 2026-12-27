#include "support/translations.hpp"

#include "support/log_warning.hpp"

#include <QCoreApplication>
#include <QTranslator>

namespace logapp
{

void InstallTranslations()
{
    QCoreApplication *const application = QCoreApplication::instance();
    const QString name = QStringLiteral("pluralForms");
    if (application->findChild<QTranslator *>(name, Qt::FindDirectChildrenOnly) != nullptr)
    {
        return;
    }
    auto *const translator = new QTranslator(application);
    translator->setObjectName(name);
    if (!translator->load(QStringLiteral(":/i18n/structured_log_viewer_en.qm")) ||
        !QCoreApplication::installTranslator(translator))
    {
        LogWarning() << "the plural forms could not be loaded";
    }
}

} // namespace logapp
