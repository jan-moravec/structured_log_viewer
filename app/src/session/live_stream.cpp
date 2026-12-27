#include "session/live_stream.hpp"

#include "session/input_files.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"

#include <loglib/input/stdin_bytes_producer.hpp>
#include <loglib/input/tailing_bytes_producer.hpp>
#include <loglib/input/tcp_server_producer.hpp>
#include <loglib/input/udp_server_producer.hpp>

#include <QFileInfo>

#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace
{

constexpr std::string_view TCP_SCHEME = "tcp://";
constexpr std::string_view TLS_SCHEME = "tcp+tls://";
constexpr std::string_view UDP_SCHEME = "udp://";

/** The address as the producers name it. An IPv6 address needs brackets before the port. */
[[nodiscard]] std::string AddressOf(const NetworkStreamConfig &config)
{
    const bool isTcp = config.protocol == NetworkStreamConfig::Protocol::Tcp;
    const std::string_view tcpScheme = config.tlsEnabled ? TLS_SCHEME : TCP_SCHEME;
    std::string address(isTcp ? tcpScheme : UDP_SCHEME);
    const std::string host = config.bindAddress.toStdString();
    address += host.contains(':') ? "[" + host + "]" : host;
    return address + ":" + std::to_string(config.port);
}

/** Reads the protocol, the address and the port. Returns false if the text is not such an address. */
[[nodiscard]] bool ReadAddress(std::string_view text, NetworkStreamConfig &config)
{
    if (text.starts_with(TLS_SCHEME))
    {
        config.tlsEnabled = true;
        text.remove_prefix(TLS_SCHEME.size());
    }
    else if (text.starts_with(TCP_SCHEME))
    {
        text.remove_prefix(TCP_SCHEME.size());
    }
    else if (text.starts_with(UDP_SCHEME))
    {
        config.protocol = NetworkStreamConfig::Protocol::Udp;
        text.remove_prefix(UDP_SCHEME.size());
    }
    else
    {
        return false;
    }
    const std::size_t colon = text.rfind(':');
    if (colon == std::string_view::npos)
    {
        return false;
    }
    std::string_view host = text.substr(0, colon);
    if (host.starts_with('[') && host.ends_with(']'))
    {
        host = host.substr(1, host.size() - 2);
    }
    const std::string_view port = text.substr(colon + 1);
    const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), config.port);
    config.bindAddress = QString::fromUtf8(host.data(), static_cast<qsizetype>(host.size()));
    return !host.empty() && error == std::errc() && end == port.data() + port.size();
}

[[nodiscard]] std::string AbsolutePath(const QString &path)
{
    return path.trimmed().isEmpty() ? std::string() : QFileInfo(path.trimmed()).absoluteFilePath().toStdString();
}

/** The format that the user chose. JSON stands for a format that is still to be detected. */
[[nodiscard]] loglib::FormatSpec FormatOf(const NetworkStreamConfig &config)
{
    using Format = NetworkStreamConfig::Format;
    switch (config.format)
    {
    case Format::Logfmt:
        // Indented lines belong to the record above them, as with a detected logfmt.
        return {
            .format = loglib::LogFormat::Logfmt,
            .regex = loglib::RegexSettings(),
            .continuation = loglib::ContinuationMode::Indented,
        };
    case Format::Csv:
        return {.format = loglib::LogFormat::Csv, .regex = {}};
    case Format::Regex:
        return {
            .format = loglib::LogFormat::Regex,
            .regex =
                {
                    .pattern = config.regex.pattern.toStdString(),
                    .headerAnchor = config.regex.headerAnchor.toStdString(),
                },
            .continuation = config.regex.continuationMode,
        };
    case Format::Json:
    case Format::AutoDetect:
        break;
    }
    return {};
}

/** Tells the dialog and the listener which format the saved one stands for. */
void SetFormat(NetworkStreamConfig &config, const loglib::FormatSpec &format)
{
    using Format = NetworkStreamConfig::Format;
    switch (format.format)
    {
    case loglib::LogFormat::Json:
        config.format = Format::Json;
        break;
    case loglib::LogFormat::Logfmt:
        config.format = Format::Logfmt;
        break;
    case loglib::LogFormat::Csv:
        config.format = Format::Csv;
        break;
    case loglib::LogFormat::Regex:
        config.format = Format::Regex;
        config.regex = {
            .pattern = QString::fromStdString(format.regex.pattern),
            .continuationMode = format.continuation,
            .headerAnchor = QString::fromStdString(format.regex.headerAnchor),
        };
        break;
    }
}

} // namespace

loglib::SourceDescriptor DescribeListener(const NetworkStreamConfig &config)
{
    const std::string address = AddressOf(config);
    loglib::ListenerSettings listener{
        .detectFormat = config.format == NetworkStreamConfig::Format::AutoDetect,
        .maxClients = config.maxConcurrentClients,
    };
    if (config.protocol == NetworkStreamConfig::Protocol::Tcp && config.tlsEnabled)
    {
        listener.tls = loglib::ListenerTls{
            .certificateChain = AbsolutePath(config.tlsCertChainPath),
            .privateKey = AbsolutePath(config.tlsPrivateKeyPath),
            .caBundle = AbsolutePath(config.tlsCaBundlePath),
            .requireClientCertificate = config.tlsRequireClientCertificate,
        };
    }
    return {
        .kind = loglib::SourceDescriptor::Kind::NetworkStream,
        .format = FormatOf(config),
        .locators = {{.path = address, .key = address}},
        .listener = std::move(listener),
    };
}

std::optional<NetworkStreamConfig> ListenerConfigOf(const loglib::SourceDescriptor &source)
{
    NetworkStreamConfig config;
    if (source.kind != loglib::SourceDescriptor::Kind::NetworkStream || source.locators.empty() ||
        !ReadAddress(source.locators.front().path, config))
    {
        return std::nullopt;
    }
    SetFormat(config, source.format);
    if (!source.listener.has_value())
    {
        // JSON is also what is saved while the format is not known.
        if (config.format == NetworkStreamConfig::Format::Json)
        {
            config.format = NetworkStreamConfig::Format::AutoDetect;
        }
        return config;
    }
    if (source.listener->detectFormat)
    {
        config.format = NetworkStreamConfig::Format::AutoDetect;
    }
    config.maxConcurrentClients = std::max<std::size_t>(source.listener->maxClients, 1);
    if (const auto &tls = source.listener->tls; tls.has_value())
    {
        // An address that does not mention the encryption must not turn it off.
        config.tlsEnabled = config.protocol == NetworkStreamConfig::Protocol::Tcp;
        config.tlsCertChainPath = QString::fromStdString(tls->certificateChain);
        config.tlsPrivateKeyPath = QString::fromStdString(tls->privateKey);
        config.tlsCaBundlePath = QString::fromStdString(tls->caBundle);
        config.tlsRequireClientCertificate = tls->requireClientCertificate;
    }
    return config;
}

LiveStream OpenFileTail(
    const QString &file,
    std::size_t retention,
    const loglib::RegexTemplateCatalog &templates,
    const jspdlog::json_logger &logger
)
{
    const std::filesystem::path path = logapp::QStringToFsPath(file);
    auto producer = std::make_shared<loglib::TailingBytesProducer>(
        path, retention, loglib::TailingBytesProducer::Options{.logger = logger}
    );
    return {
        .producer = std::move(producer),
        .source =
            {
                .kind = loglib::SourceDescriptor::Kind::File,
                .format = DetectFileFormat(path, templates),
                .locators =
                    {{.path = logapp::CanonicalDisplayPath(file).toStdString(), .key = logapp::PathKeyOf(file)}},
                .follow = true,
            },
        .name = QFileInfo(file).fileName(),
        .identity = path,
        .detectFormat = false,
    };
}

LiveStream OpenStandardInput(const jspdlog::json_logger &logger)
{
    loglib::StdinBytesProducer::Options options;
    options.logger = logger;
    // The program at the other end of the pipe may take any time to write its first bytes, so the format is detected
    // when they arrive.
    auto producer = std::make_shared<loglib::StdinBytesProducer>(std::move(options));
    const std::string name = producer->DisplayName();
    return {
        .producer = std::move(producer),
        .source = {.kind = loglib::SourceDescriptor::Kind::Stdin, .locators = {{.path = name, .key = name}}},
        .name = QString::fromStdString(name),
        .identity = std::filesystem::path(name),
        .detectFormat = true,
    };
}

LiveStream OpenNetworkListener(
    const NetworkStreamConfig &config, std::optional<std::size_t> maxQueueBytes, const jspdlog::json_logger &logger
)
{
    loglib::SourceDescriptor source = DescribeListener(config);
    std::shared_ptr<loglib::BytesProducer> producer;
    if (config.protocol == NetworkStreamConfig::Protocol::Tcp)
    {
        loglib::TcpServerProducer::Options options;
        options.logger = logger;
        options.bindAddress = config.bindAddress.toStdString();
        options.port = config.port;
        options.maxConcurrentClients = config.maxConcurrentClients;
        options.maxQueueBytes = maxQueueBytes.value_or(options.maxQueueBytes);
        if (source.listener.has_value() && source.listener->tls.has_value())
        {
            const auto path = [](const std::string &file) {
                return logapp::QStringToFsPath(QString::fromStdString(file));
            };
            const loglib::ListenerTls &tls = *source.listener->tls;
            options.tls.emplace();
            options.tls->certificateChain = path(tls.certificateChain);
            options.tls->privateKey = path(tls.privateKey);
            options.tls->caBundle = path(tls.caBundle);
            options.tls->requireClientCertificate = tls.requireClientCertificate;
        }
        producer = std::make_shared<loglib::TcpServerProducer>(std::move(options));
    }
    else
    {
        loglib::UdpServerProducer::Options options;
        options.logger = logger;
        options.bindAddress = config.bindAddress.toStdString();
        options.port = config.port;
        options.maxQueueBytes = maxQueueBytes.value_or(options.maxQueueBytes);
        producer = std::make_shared<loglib::UdpServerProducer>(std::move(options));
    }
    // The name has the port that the system chose if the configuration left that open.
    const std::string name = producer->DisplayName();
    source.locators = {{.path = name, .key = name}};
    return {
        .producer = std::move(producer),
        .source = std::move(source),
        .name = QString::fromStdString(name),
        .identity = std::filesystem::path(name),
        .detectFormat = config.format == NetworkStreamConfig::Format::AutoDetect,
    };
}
