#include <loglib/core/error.hpp>
#include <loglib/input/tcp_server_producer.hpp>
#include <test_common/temp_dir.hpp>
#include <test_common/wait.hpp>

#include <loglib_test/producers.hpp>
#include <test_common/network_log_client.hpp>

#include <asio/ssl.hpp>
#include <catch2/catch_all.hpp>
#include <asio.hpp>

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace loglib;
using namespace loglib_test;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::MessageMatches;

namespace
{

/** Writes a new RSA key and a self-signed certificate, valid for a year, to two PEM files. Throws if OpenSSL fails. */
void GenerateSelfSignedCert(const std::filesystem::path &certPath, const std::filesystem::path &keyPath)
{
    EVP_PKEY *pkey = EVP_RSA_gen(2048);
    if (!pkey)
    {
        throw std::runtime_error("EVP_RSA_gen failed");
    }

    X509 *x509 = X509_new();
    if (!x509)
    {
        EVP_PKEY_free(pkey);
        throw std::runtime_error("X509_new failed");
    }

    X509_set_version(x509, 2); // X509 v3
    ASN1_INTEGER_set(X509_get_serialNumber(x509), 1);
    X509_gmtime_adj(X509_getm_notBefore(x509), 0);
    X509_gmtime_adj(X509_getm_notAfter(x509), 60L * 60L * 24L * 365L);
    X509_set_pubkey(x509, pkey);

    // The name is built on its own and set as subject and issuer, because newer OpenSSL gives the name of a certificate
    // as const.
    X509_NAME *name = X509_NAME_new();
    if (!name)
    {
        X509_free(x509);
        EVP_PKEY_free(pkey);
        throw std::runtime_error("X509_NAME_new failed");
    }
    X509_NAME_add_entry_by_txt(name, "C", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("US"), -1, -1, 0);
    X509_NAME_add_entry_by_txt(
        name, "O", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("loglib-test"), -1, -1, 0
    );
    X509_NAME_add_entry_by_txt(
        name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("localhost"), -1, -1, 0
    );
    X509_set_subject_name(x509, name);
    X509_set_issuer_name(x509, name);
    X509_NAME_free(name);

    if (!X509_sign(x509, pkey, EVP_sha256()))
    {
        X509_free(x509);
        EVP_PKEY_free(pkey);
        throw std::runtime_error("X509_sign failed");
    }

    // The files are written through a BIO. Passing a FILE pointer to the OpenSSL library aborts on Windows when it uses
    // another C runtime than the test.
    BIO *certBio = BIO_new_file(certPath.string().c_str(), "wb");
    if (!certBio)
    {
        X509_free(x509);
        EVP_PKEY_free(pkey);
        throw std::runtime_error("BIO_new_file (cert) failed");
    }
    if (PEM_write_bio_X509(certBio, x509) <= 0)
    {
        BIO_free_all(certBio);
        X509_free(x509);
        EVP_PKEY_free(pkey);
        throw std::runtime_error("PEM_write_bio_X509 failed");
    }
    BIO_free_all(certBio);

    BIO *keyBio = BIO_new_file(keyPath.string().c_str(), "wb");
    if (!keyBio)
    {
        X509_free(x509);
        EVP_PKEY_free(pkey);
        throw std::runtime_error("BIO_new_file (key) failed");
    }
    if (PEM_write_bio_PrivateKey(keyBio, pkey, nullptr, nullptr, 0, nullptr, nullptr) <= 0)
    {
        BIO_free_all(keyBio);
        X509_free(x509);
        EVP_PKEY_free(pkey);
        throw std::runtime_error("PEM_write_bio_PrivateKey failed");
    }
    BIO_free_all(keyBio);

    X509_free(x509);
    EVP_PKEY_free(pkey);
}

/** A certificate and its private key. A self-signed certificate is also the CA bundle that trusts it. */
struct Identity
{
    std::filesystem::path cert;
    std::filesystem::path key;
};

/** The server identity, a client identity the tests trust and one they do not, made once per process. */
struct Identities
{
    Identity server;
    Identity trusted;
    Identity stranger;
};

const Identities &TestIdentities()
{
    static const test_common::TempDir DIR("tcp_tls");
    static const Identities IDENTITIES = [] {
        const auto make = [](const std::string &name) {
            Identity identity{.cert = DIR.Path() / (name + ".pem"), .key = DIR.Path() / (name + ".key")};
            GenerateSelfSignedCert(identity.cert, identity.key);
            return identity;
        };
        return Identities{.server = make("server"), .trusted = make("trusted"), .stranger = make("stranger")};
    }();
    return IDENTITIES;
}

TcpServerProducer::Options TlsServerOptions(const std::filesystem::path &caBundle = {}, bool requireClient = false)
{
    TcpServerProducer::Options options;
    options.bindAddress = "127.0.0.1";
    options.tls.emplace();
    options.tls->certificateChain = TestIdentities().server.cert;
    options.tls->privateKey = TestIdentities().server.key;
    options.tls->caBundle = caBundle;
    options.tls->requireClientCertificate = requireClient;
    return options;
}

/**
 * Connects, sends one line and returns what the server received. The server refuses a client certificate only after a
 * TLS 1.3 client has finished its handshake, so a send may fail or not.
 */
void SendLine(std::uint16_t port, const std::optional<Identity> &client, const std::string &line)
{
    test_common::TcpLogClient::TlsOptions tls;
    tls.insecureSkipVerify = true;
    if (client)
    {
        tls.clientCert = client->cert;
        tls.clientKey = client->key;
    }
    try
    {
        test_common::TcpLogClient connection("127.0.0.1", port, tls);
        connection.Send(line);
    }
    catch (const std::runtime_error &error)
    {
        // Shown if the next assertion of the case fails.
        UNSCOPED_INFO("the client failed: " << error.what());
    }
}

/** A TLS 1.2 client that can resume the session of an earlier connection, which TcpLogClient never does. */
class ResumingClient
{
public:
    explicit ResumingClient(const Identity &identity)
    {
        mContext.use_certificate_chain_file(identity.cert.string());
        mContext.use_private_key_file(identity.key.string(), asio::ssl::context::pem);
        mContext.set_verify_mode(asio::ssl::verify_none);
        // TLS 1.2 has the session right after the handshake. TLS 1.3 sends it later, and only a read picks it up.
        SSL_CTX_set_max_proto_version(mContext.native_handle(), TLS1_2_VERSION);
    }

    /** Sends the line on a new connection and returns whether that connection resumed the session of the last one. */
    bool Send(std::uint16_t port, const std::string &line)
    {
        asio::ssl::stream<asio::ip::tcp::socket> stream(mIo, mContext);
        stream.lowest_layer().connect({asio::ip::make_address("127.0.0.1"), port});
        if (mSession)
        {
            SSL_set_session(stream.native_handle(), mSession.get());
        }
        stream.handshake(asio::ssl::stream_base::client);
        const bool resumed = SSL_session_reused(stream.native_handle()) == 1;
        mSession.reset(SSL_get1_session(stream.native_handle()));
        asio::write(stream, asio::buffer(line));
        asio::error_code ignored;
        stream.shutdown(ignored);
        return resumed;
    }

private:
    struct SessionDeleter
    {
        void operator()(SSL_SESSION *session) const
        {
            SSL_SESSION_free(session);
        }
    };

    asio::io_context mIo;
    asio::ssl::context mContext{asio::ssl::context::tls_client};
    std::unique_ptr<SSL_SESSION, SessionDeleter> mSession;
};

} // namespace

TEST_CASE("A plaintext client cannot send data to a TLS server", "[tcp_server_producer_tls][tls][network]")
{
    TcpServerProducer producer(TlsServerOptions());

    CHECK(producer.DisplayName().starts_with("tcp+tls://"));

    // The connection itself is plain TCP, so it succeeds. The server then refuses the bytes as a handshake.
    test_common::TcpLogClient plain("127.0.0.1", producer.BoundPort());
    try
    {
        plain.Send("plaintext-into-tls\n");
    }
    catch (const std::exception &ex)
    {
        static_cast<void>(ex); // send may fail if the server side closes first
    }
    const std::string drained = DrainBytes(producer, /*target*/ 1, 500ms);
    CHECK(drained.empty());
}

TEST_CASE(
    "A TLS client sends data to a server with a self-signed certificate", "[tcp_server_producer_tls][tls][network]"
)
{
    TcpServerProducer producer(TlsServerOptions());

    test_common::TcpLogClient::TlsOptions tls;
    tls.insecureSkipVerify = true; // self-signed
    test_common::TcpLogClient client("127.0.0.1", producer.BoundPort(), tls);
    client.Send("encrypted-line\n");

    const std::string drained = DrainBytes(producer, /*target*/ 15, 3000ms);
    CHECK(drained == "encrypted-line\n");
    CHECK(producer.TotalClientsAccepted() == 1);
}

TEST_CASE(
    "A TLS server that requires client certificates takes a line from a trusted client",
    "[tcp_server_producer_tls][tls][network]"
)
{
    TcpServerProducer producer(TlsServerOptions(TestIdentities().trusted.cert, true));
    SendLine(producer.BoundPort(), TestIdentities().trusted, "trusted\n");
    CHECK(DrainBytes(producer, 8, 60000ms) == "trusted\n");
}

TEST_CASE(
    "A TLS server that requires client certificates refuses a client without a trusted one",
    "[tcp_server_producer_tls][tls][network]"
)
{
    TcpServerProducer producer(TlsServerOptions(TestIdentities().trusted.cert, true));
    SECTION("no certificate")
    {
        SendLine(producer.BoundPort(), std::nullopt, "refused\n");
    }
    SECTION("a certificate of another CA")
    {
        SendLine(producer.BoundPort(), TestIdentities().stranger, "refused\n");
    }
    // Once the server has counted the client and closed it, nothing of it can still arrive.
    REQUIRE(
        test_common::WaitUntil(
            [&] { return producer.TotalClientsAccepted() == 1 && producer.ActiveClientCount() == 0; }, 60000ms
        )
    );
    CHECK(DrainBytes(producer, 1, 0ms).empty());
}

TEST_CASE(
    "A TLS server with a CA bundle that requires no certificate takes a client without one",
    "[tcp_server_producer_tls][tls][network]"
)
{
    TcpServerProducer producer(TlsServerOptions(TestIdentities().trusted.cert, false));
    SendLine(producer.BoundPort(), std::nullopt, "anonymous\n");
    CHECK(DrainBytes(producer, 10, 60000ms) == "anonymous\n");
}

TEST_CASE("A TLS client that resumes its session is accepted", "[tcp_server_producer_tls][tls][network]")
{
    TcpServerProducer producer(TlsServerOptions(TestIdentities().trusted.cert, true));
    ResumingClient client(TestIdentities().trusted);

    REQUIRE_FALSE(client.Send(producer.BoundPort(), "first\n"));
    CHECK(DrainBytes(producer, 6, 60000ms) == "first\n");
    REQUIRE(client.Send(producer.BoundPort(), "second\n"));
    CHECK(DrainBytes(producer, 7, 60000ms) == "second\n");
}

TEST_CASE("A TLS server that cannot do what its options say does not start", "[tcp_server_producer_tls][tls][network]")
{
    const test_common::TempDir dir("tcp_tls_refused");
    const auto refusedWith = [](const TcpServerProducer::Options &options, const std::string &message) {
        CHECK_THROWS_MATCHES(TcpServerProducer(options), IoError, MessageMatches(ContainsSubstring(message)));
    };

    refusedWith(TlsServerOptions({}, true), "needs a CA bundle");
    refusedWith(TlsServerOptions(dir.Path() / "missing-ca.pem"), "failed to load CA bundle");
    refusedWith(TlsServerOptions(dir.Write("not-a-ca.pem", "not a certificate\n")), "failed to load CA bundle");

    TcpServerProducer::Options missingKey = TlsServerOptions();
    missingKey.tls->privateKey = dir.Path() / "missing.key";
    refusedWith(missingKey, "failed to load private key");

    TcpServerProducer::Options otherKey = TlsServerOptions();
    otherKey.tls->privateKey = TestIdentities().stranger.key;
    refusedWith(otherKey, "failed to load private key");
}

TEST_CASE(
    "TcpServerProducer throws IoError for a TLS certificate that does not exist",
    "[tcp_server_producer_tls][tls][network]"
)
{
    const test_common::TempDir dir("documented_exceptions_tls");
    TcpServerProducer::Options options;
    options.bindAddress = "127.0.0.1";
    options.tls.emplace();
    options.tls->certificateChain = dir.Path() / "missing-cert.pem";
    options.tls->privateKey = dir.Path() / "missing-key.pem";
    CHECK_THROWS_AS(TcpServerProducer(options), IoError);
}

TEST_CASE("A TLS server needs both a certificate and a key", "[tcp_server_producer_tls][tls][network]")
{
    const auto needsBoth = MessageMatches(ContainsSubstring("TLS needs a certificate chain and a private key"));

    TcpServerProducer::Options withoutCertificate = TlsServerOptions();
    withoutCertificate.tls->certificateChain.clear();
    CHECK_THROWS_MATCHES(TcpServerProducer(withoutCertificate), IoError, needsBoth);

    TcpServerProducer::Options withoutKey = TlsServerOptions();
    withoutKey.tls->privateKey.clear();
    CHECK_THROWS_MATCHES(TcpServerProducer(withoutKey), IoError, needsBoth);
}
