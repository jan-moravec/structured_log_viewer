/**
 * @brief Prepares the sources that keep delivering rows: a followed file, standard input and the network.
 *
 * Each function opens its source and describes it in a LiveStream, so that everything after that is the same for all
 * three. SessionLoader takes the result and starts the stream in its session. Opening comes first, because a source
 * that cannot be opened must not replace the log that is shown.
 */
#pragma once

#include <loglib/config/source_descriptor.hpp>

#include <jspdlog/jspdlog.h>

#include <QString>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>

namespace loglib
{
class BytesProducer;
class RegexTemplateCatalog;
} // namespace loglib

namespace logapp
{

/** @brief An opened source that delivers rows until it ends or the user stops it. */
struct LiveStream
{
    /** @brief Delivers the bytes. */
    std::shared_ptr<loglib::BytesProducer> producer;
    /** @brief What is saved with the session about the source. */
    loglib::SourceDescriptor source;
    /** @brief The name of the source for the user. */
    QString name;
    /** @brief Identifies the source of a row. For a followed file it is the path, otherwise any unique text. */
    std::filesystem::path identity;
    /** @brief Whether to detect the format from the first bytes instead of using the one in the description. */
    bool detectFormat = false;
};

/** @brief Where to listen for a log from the network, and in what format it comes. */
struct NetworkStreamConfig
{
    /** @brief The transport protocol. Only TCP can be encrypted. */
    enum class Protocol
    {
        Tcp,
        Udp,
    };

    /** @brief The format of the rows. */
    enum class Format
    {
        /** @brief Detected from the first bytes that arrive. */
        AutoDetect,
        Json,
        Logfmt,
        Csv,
        /** @brief Described by the regex of this configuration. */
        Regex,
    };

    /** @brief A regular expression for the rows, from a template or entered by the user. */
    struct RegexChoice
    {
        QString pattern;
        loglib::ContinuationMode continuationMode = loglib::ContinuationMode::None;
        /** @brief Matches the first line of a record that has several lines. If empty, the pattern does. */
        QString headerAnchor;
    };

    Protocol protocol = Protocol::Tcp;
    Format format = Format::AutoDetect;
    /** @brief Only used with the format Regex. */
    RegexChoice regex;
    QString bindAddress;
    std::uint16_t port = 0;
    /** @brief Only used with TCP. */
    std::size_t maxConcurrentClients = loglib::ListenerSettings::DEFAULT_MAX_CLIENTS;

    bool tlsEnabled = false;
    QString tlsCertChainPath;
    QString tlsPrivateKeyPath;
    QString tlsCaBundlePath;
    bool tlsRequireClientCertificate = false;
};

/**
 * @brief Follows a file as it grows and is rotated. Throws if the file cannot be opened.
 *
 * @param retention How many of the last lines to read at the start.
 */
[[nodiscard]] LiveStream OpenFileTail(
    const QString &file,
    std::size_t retention,
    const loglib::RegexTemplateCatalog &templates,
    const jspdlog::json_logger &logger
);

/**
 * @brief Describes a listener, so that it can be saved with the session and opened again.
 *
 * The paths of the certificates become absolute, because the next start can happen in another folder.
 */
[[nodiscard]] loglib::SourceDescriptor DescribeListener(const NetworkStreamConfig &config);

/**
 * @brief The opposite of DescribeListener. Empty if the source is not a network stream or its address makes no sense.
 *
 * An encrypted stream that was saved without its certificates gives a configuration that cannot be opened, and not one
 * that listens without encryption.
 */
[[nodiscard]] std::optional<NetworkStreamConfig> ListenerConfigOf(const loglib::SourceDescriptor &source);

/** @brief Reads standard input. Throws if the program has none. */
[[nodiscard]] LiveStream OpenStandardInput(const jspdlog::json_logger &logger);

/**
 * @brief Listens on the network. Throws if the address is taken or a certificate cannot be used.
 *
 * @param maxQueueBytes How many bytes may wait for the parser before the oldest are dropped. The default if not set.
 */
[[nodiscard]] LiveStream OpenNetworkListener(
    const NetworkStreamConfig &config, std::optional<std::size_t> maxQueueBytes, const jspdlog::json_logger &logger
);

} // namespace logapp
