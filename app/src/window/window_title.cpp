#include "window/window_title.hpp"

#include "models/log_model.hpp"
#include "session/input_files.hpp"
#include "session/log_session.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QCoreApplication>
#include <QFileInfo>
#include <QLocale>
#include <QWidget>

namespace logapp
{

namespace
{

/** Returns the path of the main file of a session, or an empty text if it does not show files. */
QString FilePath(const LogSession &session)
{
    const auto &source = session.Source().Descriptor();
    if (!source.has_value() || source->kind != loglib::SourceDescriptor::Kind::File || source->locators.empty())
    {
        return {};
    }
    return QString::fromStdString(MainLocatorOf(*source).path);
}

/** Returns the name of the file, or the address or label of a stream. */
QString SourceName(const LogSession &session)
{
    const auto &source = session.Source().Descriptor();
    if (!source.has_value() || source->locators.empty())
    {
        // A stream has a name before it has delivered anything.
        return session.Source().Name();
    }
    const QString name = QFileInfo(FilePath(session)).fileName();
    return name.isEmpty() ? QString::fromStdString(source->locators.front().path) : name;
}

QString Translate(const char *text)
{
    return QCoreApplication::translate("WindowTitle", text);
}

} // namespace

QString WindowTitle(const LogSession &session)
{
    const QString app = Translate("Structured Log Viewer");
    const QString changedMark = QStringLiteral("[*]");
    const QString source = SourceName(session);
    if (source.isEmpty())
    {
        return app + changedMark;
    }
    // The session counts the lines while they arrive. A file that is complete only has rows.
    const qsizetype counted = session.StreamingLineCount();
    const qsizetype lines = counted > 0 ? counted : session.Model()->rowCount();
    const QString count = QLocale::system().toString(static_cast<qlonglong>(lines));
    QString details;
    if (session.Source().IsLive())
    {
        details = Translate("Live tail \u00B7 %1 lines").arg(count);
    }
    else if (lines > 0)
    {
        details = Translate("%1 lines").arg(count);
    }
    if (details.isEmpty())
    {
        return QStringLiteral("%1 \u2014 %2").arg(source, app) + changedMark;
    }
    return Translate("%1 \u2014 %2 (%3)").arg(source, app, details) + changedMark;
}

void ShowWindowTitle(QWidget &window, const LogSession &session)
{
    window.setWindowTitle(WindowTitle(session));
    window.setWindowFilePath(FilePath(session));
}

} // namespace logapp
