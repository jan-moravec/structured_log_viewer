#include "session/live_stream.hpp"

#include "session/input_files.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"

#include <loglib/input/stdin_bytes_producer.hpp>
#include <loglib/input/tailing_bytes_producer.hpp>
#include <loglib/input/tcp_server_producer.hpp>
#include <loglib/input/udp_server_producer.hpp>

#include <QFileInfo>

#include <string>
#include <utility>

namespace
{

/** Describes a source that has no path. Its name is also what identifies it. */
[[nodiscard]] LiveStream DescribeStream(
    std::shared_ptr<loglib::BytesProducer> producer,
    loglib::SourceDescriptor::Kind kind,
    loglib::FormatSpec format,
    bool detectFormat
)
{
    const std::string name = producer->DisplayName();
    return {
        .producer = std::move(producer),
        .source = {.kind = kind, .format = std::move(format), .locators = {{.path = name, .key = name}}},
        .name = QString::fromStdString(name),
        .identity = std::filesystem::path(name),
        .detectFormat = detectFormat,
    };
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

} // namespace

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
    return DescribeStream(
        std::make_shared<loglib::StdinBytesProducer>(std::move(options)),
        loglib::SourceDescriptor::Kind::Stdin,
        loglib::FormatSpec(),
        /*detectFormat=*/true
    );
}

LiveStream OpenNetworkListener(
    const NetworkStreamConfig &config, std::optional<std::size_t> maxQueueBytes, const jspdlog::json_logger &logger
)
{
    std::shared_ptr<loglib::BytesProducer> producer;
    if (config.protocol == NetworkStreamConfig::Protocol::Tcp)
    {
        loglib::TcpServerProducer::Options options;
        options.logger = logger;
        options.bindAddress = config.bindAddress.toStdString();
        options.port = config.port;
        options.maxConcurrentClients = config.maxConcurrentClients;
        options.maxQueueBytes = maxQueueBytes.value_or(options.maxQueueBytes);
        if (config.tlsEnabled)
        {
            options.tls.emplace();
            options.tls->certificateChain = config.tlsCertChainPath.toStdString();
            options.tls->privateKey = config.tlsPrivateKeyPath.toStdString();
            options.tls->caBundle = config.tlsCaBundlePath.toStdString();
            options.tls->requireClientCertificate = config.tlsRequireClientCertificate;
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
    return DescribeStream(
        std::move(producer),
        loglib::SourceDescriptor::Kind::NetworkStream,
        FormatOf(config),
        config.format == NetworkStreamConfig::Format::AutoDetect
    );
}
