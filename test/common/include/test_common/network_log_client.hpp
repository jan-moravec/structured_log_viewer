/**
 * @brief Small blocking TCP and UDP clients that send log lines to a server.
 *
 * The tests of the network producers and the log generator tool need to send lines to a listening port. These clients
 * connect or create a socket in the constructor and send one line per call. They are single-threaded and block, which
 * is what a test wants. TcpLogClient can use TLS.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace test_common
{

namespace internal
{
class TcpLogClientImpl;
class UdpLogClientImpl;
} // namespace internal

/**
 * @brief A blocking TCP client that connects when it is constructed and sends one log line per call.
 *
 * The implementation owns an asio io_context that runs on the calling thread during a send.
 */
class TcpLogClient
{
public:
    /** @brief The TLS settings of a connection. */
    struct TlsOptions
    {
        /**
         * @brief A CA bundle to verify the server certificate with.
         *
         * An empty path means the system trust store. A self-signed certificate needs a bundle here or
         * insecureSkipVerify.
         */
        std::filesystem::path caBundle;

        /** @brief Skips the check of the server certificate. For tests with self-signed certificates only. */
        bool insecureSkipVerify = false;

        /** @brief The client certificate for mutual TLS. Leave both certificate and key empty to send none. */
        std::filesystem::path clientCert;
        /** @brief The private key that goes with the client certificate. */
        std::filesystem::path clientKey;

        /** @brief The server name to send in the handshake. Empty means the host of the connection. */
        std::string serverNameIndication;
    };

    /**
     * @brief Connects to the host, and runs the TLS handshake when tls is set.
     *
     * Throws std::runtime_error when the connection or the handshake fails, and when tls is set in a build without TLS
     * support.
     */
    TcpLogClient(const std::string &host, uint16_t port, std::optional<TlsOptions> tls = std::nullopt);

    ~TcpLogClient();

    TcpLogClient(const TcpLogClient &) = delete;
    TcpLogClient &operator=(const TcpLogClient &) = delete;
    TcpLogClient(TcpLogClient &&) noexcept;
    TcpLogClient &operator=(TcpLogClient &&) noexcept;

    /** @brief Sends the line, with a newline added if it does not end in one. Throws when the write fails. */
    void Send(std::string_view line);

    /**
     * @brief Sends the bytes as they are, without adding a newline.
     *
     * Tests use it to split a line across writes, and to send byte patterns that the line framing must tolerate.
     */
    void SendRaw(std::string_view bytes);

    /** @brief Shuts the connection down cleanly. Safe to call twice. The destructor calls it. */
    void Close();

private:
    std::unique_ptr<internal::TcpLogClientImpl> mImpl;
};

/**
 * @brief A blocking UDP client. Each send is exactly one datagram.
 *
 * A newline is added to a line that lacks one, so the framing of the matching UDP server producer is kept.
 */
class UdpLogClient
{
public:
    /**
     * @brief Resolves the host and creates an unconnected UDP socket. Throws std::runtime_error if the host is unknown.
     */
    UdpLogClient(const std::string &host, uint16_t port);

    ~UdpLogClient();

    UdpLogClient(const UdpLogClient &) = delete;
    UdpLogClient &operator=(const UdpLogClient &) = delete;
    UdpLogClient(UdpLogClient &&) noexcept;
    UdpLogClient &operator=(UdpLogClient &&) noexcept;

    /**
     * @brief Sends the line as one datagram and returns the number of bytes sent, the line length plus one if a
     * newline was added.
     *
     * Throws when the send fails for good. Short-lived errors that Windows reports from ICMP are ignored.
     */
    size_t Send(std::string_view line);

    /** @brief Closes the socket. Safe to call twice. */
    void Close();

private:
    std::unique_ptr<internal::UdpLogClientImpl> mImpl;
};

} // namespace test_common
