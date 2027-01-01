/**
 * @brief Why a log could not be opened.
 *
 * A file, a followed file, standard input or a network stream can fail before it delivers a row. That is not a bad
 * line, so it does not go to the parse errors. SessionLoader and SessionOpener describe it in an OpenFailure,
 * LogSession keeps the failures of the last attempt, and OpenFailureStrip shows them in the tab.
 */
#pragma once

#include "session/live_stream.hpp"

#include <QCoreApplication>
#include <QString>

#include <cstdint>
#include <exception>
#include <optional>

namespace logapp
{

/** @brief A log that could not be opened, and why. */
struct OpenFailure
{
    /** @brief What could not be opened, which decides the words and what the user can do next. */
    enum class Kind : std::uint8_t
    {
        File,
        UnknownFormat,
        FollowedFile,
        StandardInput,
        Listener,
    };

    Kind kind = Kind::File;
    /** @brief The file name or address, as the user knows it. Empty for standard input. */
    QString name;
    /** @brief One sentence that says why. */
    QString reason;
    /** @brief The choices of a network stream that did not start, to try again with other ones. */
    std::optional<NetworkStreamConfig> listener;

    /** @brief The whole sentence: what could not be opened, and why. */
    [[nodiscard]] QString Text() const;

    /**
     * @brief Describes a file that could not be opened or followed.
     *
     * A file that is missing, a folder or not readable says so. Otherwise the reason is the given one.
     *
     * @param error What the library said.
     */
    [[nodiscard]] static OpenFailure OfFile(Kind kind, const QString &path, const QString &error);

    /** @brief Describes a file whose content no parser fits. */
    [[nodiscard]] static OpenFailure OfUnknownFormat(const QString &path);

    /** @brief Describes standard input that could not be read. */
    [[nodiscard]] static OpenFailure OfStandardInput(const QString &reason);

    /** @brief Describes a network stream that could not listen. */
    [[nodiscard]] static OpenFailure OfListener(const NetworkStreamConfig &config, const std::exception &error);

    /** @brief Why listening on a port failed, as one sentence. */
    [[nodiscard]] static QString ListenReason(const std::exception &error, std::uint16_t port);

    Q_DECLARE_TR_FUNCTIONS(logapp::OpenFailure)
};

} // namespace logapp
