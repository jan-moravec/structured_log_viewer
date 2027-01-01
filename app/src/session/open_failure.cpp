#include "session/open_failure.hpp"

#include <loglib/core/error.hpp>

#include <QDir>
#include <QFileInfo>
#include <QLatin1Char>

#include <system_error>

namespace logapp
{

namespace
{

/** Ports below this one need special rights on most systems. */
constexpr std::uint16_t FIRST_UNPRIVILEGED_PORT = 1024;

/** Ends the text with a period, so that it reads as a sentence. */
QString AsSentence(QString text)
{
    if (!text.isEmpty() && !text.endsWith(QLatin1Char('.')))
    {
        text += QLatin1Char('.');
    }
    return text;
}

} // namespace

QString OpenFailure::Text() const
{
    switch (kind)
    {
    case Kind::File:
    case Kind::UnknownFormat:
        return tr("Could not open \"%1\": %2").arg(name, reason);
    case Kind::FollowedFile:
        return tr("Could not follow \"%1\": %2").arg(name, reason);
    case Kind::StandardInput:
        return tr("Could not read from standard input: %1").arg(reason);
    case Kind::Listener:
        return tr("Could not listen on %1: %2").arg(name, reason);
    }
    return reason;
}

OpenFailure OpenFailure::OfFile(Kind kind, const QString &path, const QString &error)
{
    // Some file managers end the path of a folder with a slash, which would leave no name.
    const QFileInfo file(QDir::cleanPath(path));
    QString reason;
    if (!file.exists())
    {
        reason = tr("the file does not exist.");
    }
    else if (file.isDir())
    {
        reason = tr("it is a folder.");
    }
    else if (!file.isReadable())
    {
        reason = tr("you do not have permission to read it.");
    }
    else
    {
        reason = AsSentence(error);
    }
    return {.kind = kind, .name = file.fileName(), .reason = reason, .listener = std::nullopt};
}

OpenFailure OpenFailure::OfUnknownFormat(const QString &path)
{
    return {
        .kind = Kind::UnknownFormat,
        .name = QFileInfo(path).fileName(),
        .reason =
            tr("the format was not recognized. JSON Lines, logfmt and CSV work without setup; other formats "
               "need a regex template."),
        .listener = std::nullopt,
    };
}

OpenFailure OpenFailure::OfStandardInput(const QString &reason)
{
    return {.kind = Kind::StandardInput, .name = {}, .reason = AsSentence(reason), .listener = std::nullopt};
}

OpenFailure OpenFailure::OfListener(const NetworkStreamConfig &config, const std::exception &error)
{
    const QString &host = config.bindAddress;
    const QString shownHost = host.contains(QLatin1Char(':')) ? QStringLiteral("[%1]").arg(host) : host;
    return {
        .kind = Kind::Listener,
        // The address is typed by the user and may hold a percent sign, so it is not used as a pattern.
        .name = shownHost + QLatin1Char(':') + QString::number(config.port),
        .reason = ListenReason(error, config.port),
        .listener = config,
    };
}

QString OpenFailure::ListenReason(const std::exception &error, std::uint16_t port)
{
    if (const auto *const io = dynamic_cast<const loglib::IoError *>(&error); io != nullptr)
    {
        const std::error_code code = io->Code();
        if (code == std::errc::address_in_use)
        {
            return tr("another program uses this port.");
        }
        if (code == std::errc::permission_denied)
        {
            return port < FIRST_UNPRIVILEGED_PORT ? tr("ports below 1024 need special rights.")
                                                  : tr("this program may not listen there.");
        }
        if (code == std::errc::address_not_available)
        {
            return tr("this computer does not have this address.");
        }
    }
    return AsSentence(QString::fromUtf8(error.what()));
}

} // namespace logapp
