#include "session/source_label.hpp"

#include "session/input_files.hpp"

#include <QFileInfo>

namespace logapp
{

QString LabelOf(const std::optional<loglib::SourceDescriptor> &source)
{
    if (!source.has_value() || source->locators.empty())
    {
        return QStringLiteral("(no source)");
    }

    QString label = QString::fromStdString(MainLocatorOf(*source).path);
    // An address has no file name.
    if (source->kind == loglib::SourceDescriptor::Kind::File)
    {
        if (const QString fileName = QFileInfo(label).fileName(); !fileName.isEmpty())
        {
            label = fileName;
        }
    }
    const auto extra = static_cast<int>(source->locators.size()) - 1;
    // Which rotated files a followed file has changes while it is open.
    if (extra <= 0 || source->follow)
    {
        return label;
    }
    return QStringLiteral("%1 + %2 more").arg(label).arg(extra);
}

QString LiveKeyOf(const std::optional<loglib::SourceDescriptor> &source)
{
    if (!source.has_value() || source->locators.empty())
    {
        return {};
    }
    if (source->kind == loglib::SourceDescriptor::Kind::NetworkStream)
    {
        // Such a session comes from a file and must not replace the entry of a stream that the user opened.
        if (source->listener.has_value() && source->listener->askBeforeStart)
        {
            return {};
        }
        // Only one listener can have the port, with or without encryption.
        QString address = QString::fromStdString(source->locators.front().key);
        return address.replace(QStringLiteral("tcp+tls://"), QStringLiteral("tcp://"));
    }
    return source->follow ? QString::fromStdString(MainLocatorOf(*source).key) : QString();
}

} // namespace logapp
