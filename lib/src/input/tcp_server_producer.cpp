#include "loglib/input/tcp_server_producer.hpp"
#include "loglib/core/diagnostic_fields.hpp"
#include "loglib/core/error.hpp"
#include "loglib/core/internal/path_encoding.hpp"

#include "loglib/input/internal/queued_producer_state.hpp"

#include <asio.hpp>
#ifdef LOGLIB_HAS_TLS
#include <asio/ssl.hpp>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace loglib::internal
{

namespace
{

/** The address and port of the other end of a socket, as text for a log field. */
std::string PeerName(const asio::ip::tcp::socket &socket)
{
    asio::error_code ec;
    const asio::ip::tcp::endpoint peer = socket.remote_endpoint(ec);
    if (ec)
    {
        return "unknown";
    }
    const std::string address = peer.address().to_string();
    const std::string port = std::to_string(peer.port());
    return peer.address().is_v6() ? "[" + address + "]:" + port : address + ":" + port;
}

} // namespace

class TcpServerProducerImpl;

/**
 * Type-erased session handle. It lets the implementation keep plain and TLS sessions in one map and close them the same
 * way during Stop, without naming the session type. The only virtual call is Close, so the indirection costs little
 * next to the network I/O.
 */
// NOLINTNEXTLINE(misc-use-internal-linkage)
class SessionBase
{
public:
    SessionBase() = default;
    virtual ~SessionBase() = default;

    SessionBase(const SessionBase &) = delete;
    SessionBase &operator=(const SessionBase &) = delete;
    SessionBase(SessionBase &&) = delete;
    SessionBase &operator=(SessionBase &&) = delete;

    /**
     * Cancels a read in flight and closes the socket. The read handler sees operation_aborted and finalizes the
     * session.
     */
    virtual void Close() noexcept = 0;
};

/** The state of one connection. It is shared, so the Asio handlers in flight keep it alive until the read ends. */
// NOLINTNEXTLINE(misc-use-internal-linkage): TU-local async session type for TcpServerProducerImpl.
template <class Stream> class Session : public SessionBase, public std::enable_shared_from_this<Session<Stream>>
{
public:
    Session(Stream stream, TcpServerProducerImpl *impl, size_t id, size_t readChunkBytes, jspdlog::json_logger log);

    /** Starts the session. A TLS session does the handshake first, and a plain one goes straight to reading. */
    void Start();

    void Close() noexcept override;

private:
    void DoRead();
    void OnRead(const asio::error_code &ec, std::size_t bytes);

    /**
     * Flushes the carry buffer of the client, adding a newline if it is missing, and removes the session. Safe to
     * repeat.
     */
    void Finalize();

    Stream mStream;
    TcpServerProducerImpl *mImpl;
    size_t mId;
    jspdlog::json_logger mLog;
    size_t mReceivedBytes = 0;

    std::vector<char> mReadBuffer;
    std::string mCarry;
    bool mSkippingOversizedLine = false;
    bool mFinalized = false;
};

class TcpServerProducerImpl : public QueuedProducerState
{
public:
    explicit TcpServerProducerImpl(TcpServerProducer::Options options);
    ~TcpServerProducerImpl();

    TcpServerProducerImpl(const TcpServerProducerImpl &) = delete;
    TcpServerProducerImpl &operator=(const TcpServerProducerImpl &) = delete;
    TcpServerProducerImpl(TcpServerProducerImpl &&) = delete;
    TcpServerProducerImpl &operator=(TcpServerProducerImpl &&) = delete;

    void Stop() noexcept;
    [[nodiscard]] uint16_t BoundPort() const noexcept;
    [[nodiscard]] size_t ActiveClientCount() const noexcept;
    [[nodiscard]] size_t TotalClientsAccepted() const noexcept;
    [[nodiscard]] size_t TotalClientsRejected() const noexcept;

    /**
     * Called by a session's read handler. Pushes complete lines into the shared queue, dropping the oldest lines when
     * it is full.
     */
    void OnSessionLines(std::string_view completeLines);

    /** Counts the bytes of a line that a session dropped for exceeding maxLineBytes. */
    void OnOversizedLineBytes(size_t bytes) noexcept;

    /**
     * Called by a session's Finalize. Forgets the session and wakes callers waiting in WaitForBytes, so they see the
     * end.
     */
    void OnSessionEnded(size_t sessionId);

    [[nodiscard]] size_t ReadChunkBytes() const noexcept
    {
        return mOptions.readChunkBytes;
    }

    [[nodiscard]] size_t MaxLineBytes() const noexcept
    {
        return mOptions.maxLineBytes;
    }

private:
    void StartAccept();

#ifdef LOGLIB_HAS_TLS
    void OnAcceptTls(const asio::error_code &ec, asio::ip::tcp::socket socket);
#endif
    void OnAcceptPlain(const asio::error_code &ec, asio::ip::tcp::socket socket);

    /** Closes the new socket and counts a rejection if the client cap is reached. Otherwise starts a session on it. */
    bool AdmitOrReject(asio::ip::tcp::socket &socket);

    TcpServerProducer::Options mOptions;

    /** Has the listen address bound, so it is assigned once the port is known. */
    jspdlog::json_logger mLog;

    asio::io_context mIoContext;
    asio::ip::tcp::acceptor mAcceptor;

#ifdef LOGLIB_HAS_TLS
    /** Built in the constructor when TLS is configured. Empty for plain TCP. */
    std::optional<asio::ssl::context> mSslContext;
#endif

    /**
     * The active sessions by id. The mutex guards it, so Stop can copy and close them without racing the accept
     * handler.
     */
    std::unordered_map<size_t, std::shared_ptr<SessionBase>> mActiveSessions;
    size_t mNextSessionId = 1;

    std::atomic<size_t> mTotalAccepted{0};
    std::atomic<size_t> mTotalRejected{0};

    uint16_t mBoundPort = 0;

    std::thread mWorker;
};

template <class Stream>
Session<Stream>::Session(
    Stream stream, TcpServerProducerImpl *impl, size_t id, size_t readChunkBytes, jspdlog::json_logger log
)
    : mStream(std::move(stream)), mImpl(impl), mId(id), mLog(std::move(log)), mReadBuffer(readChunkBytes)
{
}

template <class Stream> void Session<Stream>::Start()
{
    auto self = this->shared_from_this();
    mLog.info("client connected");
#ifdef LOGLIB_HAS_TLS
    if constexpr (std::is_same_v<Stream, asio::ssl::stream<asio::ip::tcp::socket>>)
    {
        mStream.async_handshake(asio::ssl::stream_base::server, [self](const asio::error_code &ec) {
            if (ec)
            {
                // Stop closes the socket under a handshake in flight, which is not a failure of the client.
                if (ec != asio::error::operation_aborted)
                {
                    self->mLog.warn(ec, "TLS handshake failed");
                }
                self->Finalize();
                return;
            }
            self->DoRead();
        });
    }
    else
    {
        DoRead();
    }
#else
    DoRead();
#endif
}

// NOLINTNEXTLINE(misc-no-recursion): async continuation chain; not stack recursion.
template <class Stream> void Session<Stream>::DoRead()
{
    auto self = this->shared_from_this();
    // NOLINTNEXTLINE(misc-no-recursion): Asio completion handler re-arms reads asynchronously.
    mStream.async_read_some(asio::buffer(mReadBuffer), [self](const asio::error_code &ec, std::size_t n) {
        self->OnRead(ec, n);
    });
}

// NOLINTNEXTLINE(misc-no-recursion): async continuation chain; not stack recursion.
template <class Stream> void Session<Stream>::OnRead(const asio::error_code &ec, std::size_t bytes)
{
    if (ec)
    {
        // EOF, a peer reset, or our own close from Stop(). All paths converge on a clean shutdown of the session.
        if (ec != asio::error::eof && ec != asio::error::operation_aborted)
        {
            mLog.debug(ec, "reading from the client failed");
        }
        Finalize();
        return;
    }
    if (bytes == 0)
    {
        // NOLINTNEXTLINE(misc-no-recursion): async re-arm; not synchronous stack recursion.
        DoRead();
        return;
    }

    mReceivedBytes += bytes;

    // Append into the carry of the session, then split out only the complete lines (ended by a newline) and forward
    // those to the shared queue. The trailing partial line stays in the carry until the next chunk, which keeps lines
    // from concurrent peers from tearing in the shared queue.
    std::string_view incoming(mReadBuffer.data(), bytes);
    if (mSkippingOversizedLine)
    {
        const size_t newline = incoming.find('\n');
        const size_t skipped = newline == std::string_view::npos ? incoming.size() : newline + 1;
        mImpl->OnOversizedLineBytes(skipped);
        incoming.remove_prefix(skipped);
        mSkippingOversizedLine = newline == std::string_view::npos;
    }

    // Only the new bytes can hold a newline, because earlier ones were split off.
    const size_t priorCarry = mCarry.size();
    mCarry.append(incoming);
    if (const auto lastNewline = incoming.rfind('\n'); lastNewline != std::string_view::npos)
    {
        const size_t completeBytes = priorCarry + lastNewline + 1;
        mImpl->OnSessionLines(std::string_view(mCarry.data(), completeBytes));
        mCarry.erase(0, completeBytes);
    }
    if (mCarry.size() > mImpl->MaxLineBytes())
    {
        mImpl->OnOversizedLineBytes(mCarry.size());
        mCarry.clear();
        mSkippingOversizedLine = true;
    }

    // NOLINTNEXTLINE(misc-no-recursion): async re-arm; not synchronous stack recursion.
    DoRead();
}

template <class Stream> void Session<Stream>::Close() noexcept
{
    asio::error_code ec;
    if constexpr (std::is_same_v<Stream, asio::ip::tcp::socket>)
    {
        mStream.close(ec);
    }
#ifdef LOGLIB_HAS_TLS
    else if constexpr (std::is_same_v<Stream, asio::ssl::stream<asio::ip::tcp::socket>>)
    {
        mStream.lowest_layer().close(ec);
    }
#endif
}

template <class Stream> void Session<Stream>::Finalize()
{
    if (mFinalized)
    {
        return;
    }
    mFinalized = true;

    // Flush the carry as a synthetic last line, so that a peer that disconnects in the middle of a record does not
    // silently lose its trailing line.
    if (!mCarry.empty())
    {
        if (mCarry.back() != '\n')
        {
            mCarry.push_back('\n');
        }
        mImpl->OnSessionLines(std::string_view(mCarry));
        mCarry.clear();
    }

    Close();
    mLog.info({field::BYTES, mReceivedBytes}, "client disconnected");
    mImpl->OnSessionEnded(mId);
}

#ifdef LOGLIB_HAS_TLS
namespace
{

/** Builds the server TLS context from the options. Throws IoError if a certificate or key file is missing or malformed.
 */
asio::ssl::context BuildSslContext(const TcpServerProducer::TlsOptions &tls)
{
    // Without a CA bundle no client certificate can be checked, so the requirement would be ignored and every client
    // accepted.
    if (tls.requireClientCertificate && tls.caBundle.empty())
    {
        throw IoError("TcpServerProducer: requiring a client certificate needs a CA bundle to check it against");
    }
    // On Windows, opening an empty path sets no error code, so the calls below would report success and the listener
    // would start without a certificate.
    if (tls.certificateChain.empty() || tls.privateKey.empty())
    {
        throw IoError("TcpServerProducer: TLS needs a certificate chain and a private key");
    }

    asio::ssl::context ctx(asio::ssl::context::tls_server);
    // Disable the old, broken protocols. TLS 1.0 and TLS 1.1 are deprecated, and only TLS 1.2 and TLS 1.3 remain
    // enabled with this combination.
    ctx.set_options(
        asio::ssl::context::default_workarounds | asio::ssl::context::no_sslv2 | asio::ssl::context::no_sslv3 |
        asio::ssl::context::no_tlsv1 | asio::ssl::context::no_tlsv1_1 | asio::ssl::context::single_dh_use
    );

    asio::error_code ec;
    ctx.use_certificate_chain_file(internal::PathToUtf8(tls.certificateChain), ec);
    if (ec)
    {
        throw IoError(
            "TcpServerProducer: failed to load certificate chain '" + internal::PathToUtf8(tls.certificateChain) + "'",
            ec
        );
    }
    ctx.use_private_key_file(internal::PathToUtf8(tls.privateKey), asio::ssl::context::pem, ec);
    if (ec)
    {
        throw IoError(
            "TcpServerProducer: failed to load private key '" + internal::PathToUtf8(tls.privateKey) + "'", ec
        );
    }

    if (!tls.caBundle.empty())
    {
        ctx.load_verify_file(internal::PathToUtf8(tls.caBundle), ec);
        if (ec)
        {
            throw IoError(
                "TcpServerProducer: failed to load CA bundle '" + internal::PathToUtf8(tls.caBundle) + "'", ec
            );
        }
        int verifyMode = asio::ssl::verify_peer;
        if (tls.requireClientCertificate)
        {
            verifyMode |= asio::ssl::verify_fail_if_no_peer_cert;
        }
        ctx.set_verify_mode(verifyMode);

        // A server that asks for client certificates needs a session ID context. Without one OpenSSL fails the
        // handshake of every client that resumes a session.
        constexpr std::string_view SESSION_ID_CONTEXT = "loglib-tcp-server";
        if (SSL_CTX_set_session_id_context(
                ctx.native_handle(),
                reinterpret_cast<const unsigned char *>(SESSION_ID_CONTEXT.data()),
                static_cast<unsigned int>(SESSION_ID_CONTEXT.size())
            ) != 1)
        {
            throw IoError("TcpServerProducer: failed to set the TLS session id context");
        }
    }
    else
    {
        ctx.set_verify_mode(asio::ssl::verify_none);
    }
    return ctx;
}

} // namespace
#endif // LOGLIB_HAS_TLS

TcpServerProducerImpl::TcpServerProducerImpl(TcpServerProducer::Options options)
    : QueuedProducerState(QueueFullPolicy::DropOldestLines, options.maxQueueBytes),
      mOptions(std::move(options)),
      mAcceptor(mIoContext)
{
    if (mOptions.tls.has_value())
    {
#ifdef LOGLIB_HAS_TLS
        mSslContext.emplace(BuildSslContext(*mOptions.tls));
#else
        throw IoError("TcpServerProducer: TLS support is not built in (rebuild with LOGLIB_NETWORK_TLS=ON)");
#endif
    }

    asio::error_code ec;
    const asio::ip::address bindAddr = asio::ip::make_address(mOptions.bindAddress, ec);
    if (ec)
    {
        throw IoError("TcpServerProducer: invalid bind address '" + mOptions.bindAddress + "'", ec);
    }

    const asio::ip::tcp::endpoint endpoint(bindAddr, mOptions.port);
    mAcceptor.open(endpoint.protocol(), ec);
    if (ec)
    {
        throw IoError("TcpServerProducer: acceptor open failed", ec);
    }
#ifndef _WIN32
    // POSIX needs SO_REUSEADDR to listen again while old connections sit in TIME_WAIT. On Windows the same option lets
    // a second socket take a port that is in use, so the default is kept there and a busy port fails to bind.
    mAcceptor.set_option(asio::socket_base::reuse_address(true), ec);
#endif
    mAcceptor.bind(endpoint, ec);
    if (ec)
    {
        throw IoError(
            "TcpServerProducer: bind failed for " + mOptions.bindAddress + ":" + std::to_string(mOptions.port), ec
        );
    }
    mAcceptor.listen(asio::socket_base::max_listen_connections, ec);
    if (ec)
    {
        throw IoError("TcpServerProducer: listen failed", ec);
    }
    mBoundPort = mAcceptor.local_endpoint().port();

    mDisplayName =
        internal::ListenerName(mOptions.tls.has_value() ? "tcp+tls://" : "tcp://", mOptions.bindAddress, mBoundPort);

    mLog = mOptions.logger.with({field::LISTEN, mDisplayName});
    mLog.info("listening");

    StartAccept();
    mWorker = std::thread([this] {
        try
        {
            mIoContext.run();
        }
        catch (...)
        {
            // Asio handlers in this TU never throw; defensive only.
            mLog.error(std::current_exception(), "the network worker stopped on an exception");
        }
        mLog.info(
            {field::CLIENTS, mTotalAccepted.load(std::memory_order_acquire), field::DROPPED_BYTES, DroppedByteCount()},
            "stopped listening"
        );
        mWorkerExited.store(true, std::memory_order_release);
        mCv.notify_all();
    });
}

TcpServerProducerImpl::~TcpServerProducerImpl()
{
    Stop();
    if (mWorker.joinable())
    {
        mWorker.join();
    }
}

/**
 * asio::io_context::stop() may throw in rare error paths. The function is noexcept by the producer contract, and the
 * catch block below is the safety net.
 */
// NOLINTNEXTLINE(bugprone-exception-escape)
void TcpServerProducerImpl::Stop() noexcept
{
    if (mStopRequested.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }
    // Post the close work onto the io_context, so that the acceptor and the session sockets are touched only on the
    // worker thread, which also owns the in-flight async operations. This avoids a hard mIoContext.stop() that would
    // abandon queued handlers. Instead every in-flight async_accept and async_read_some completes with
    // operation_aborted, and the Finalize path of each session runs cleanly and flushes its carry buffer as a synthetic
    // last line. Once every session has finalized and the acceptor is closed, the outstanding work count of the
    // io_context drops to zero and run() returns by itself.
    try
    {
        asio::post(mIoContext, [this] {
            asio::error_code ec;
            mAcceptor.close(ec);

            std::vector<std::shared_ptr<SessionBase>> snapshot;
            {
                const std::scoped_lock lock(mMutex);
                snapshot.reserve(mActiveSessions.size());
                for (auto &kv : mActiveSessions)
                {
                    snapshot.push_back(kv.second);
                }
            }
            for (auto &session : snapshot)
            {
                if (session)
                {
                    session->Close();
                }
            }
        });
    }
    catch (...)
    {
        // asio::post can theoretically throw on allocator failure. Fall back to a hard stop then, so that the producer
        // still ends and the worker thread does not hang.
        mLog.error(std::current_exception(), "posting the stop failed, stopping hard");
        mIoContext.stop();
    }
    WakeWaiters();
}

uint16_t TcpServerProducerImpl::BoundPort() const noexcept
{
    return mBoundPort;
}

size_t TcpServerProducerImpl::ActiveClientCount() const noexcept
{
    const std::scoped_lock lock(mMutex);
    return mActiveSessions.size();
}

size_t TcpServerProducerImpl::TotalClientsAccepted() const noexcept
{
    return mTotalAccepted.load(std::memory_order_acquire);
}

size_t TcpServerProducerImpl::TotalClientsRejected() const noexcept
{
    return mTotalRejected.load(std::memory_order_acquire);
}

void TcpServerProducerImpl::OnSessionLines(std::string_view completeLines)
{
    if (completeLines.empty())
    {
        return;
    }
    AppendFromWorker(completeLines);
    MarkRunning();
}

void TcpServerProducerImpl::OnOversizedLineBytes(size_t bytes) noexcept
{
    mDroppedByteCount.fetch_add(bytes, std::memory_order_acq_rel);
}

void TcpServerProducerImpl::OnSessionEnded(size_t sessionId)
{
    {
        const std::scoped_lock lock(mMutex);
        mActiveSessions.erase(sessionId);
    }
    mCv.notify_all();
}

void TcpServerProducerImpl::StartAccept()
{
    if (mStopRequested.load(std::memory_order_acquire))
    {
        return;
    }
#ifdef LOGLIB_HAS_TLS
    if (mSslContext.has_value())
    {
        mAcceptor.async_accept([this](const asio::error_code &ec, asio::ip::tcp::socket socket) {
            OnAcceptTls(ec, std::move(socket));
        });
        return;
    }
#endif
    mAcceptor.async_accept([this](const asio::error_code &ec, asio::ip::tcp::socket socket) {
        OnAcceptPlain(ec, std::move(socket));
    });
}

bool TcpServerProducerImpl::AdmitOrReject(asio::ip::tcp::socket &socket)
{
    const std::scoped_lock lock(mMutex);
    if (mActiveSessions.size() >= mOptions.maxConcurrentClients)
    {
        mLog.warn(
            {field::PEER, PeerName(socket), field::CLIENTS, mActiveSessions.size()}, "client rejected, too many clients"
        );
        asio::error_code closeEc;
        socket.close(closeEc);
        mTotalRejected.fetch_add(1, std::memory_order_acq_rel);
        return false;
    }
    return true;
}

void TcpServerProducerImpl::OnAcceptPlain(const asio::error_code &ec, asio::ip::tcp::socket socket)
{
    if (mStopRequested.load(std::memory_order_acquire))
    {
        return;
    }
    if (ec)
    {
        // An acceptor closed during shutdown is benign. Other errors are logged and the listener stays alive across
        // them, so a single bad connection cannot wedge the producer.
        if (ec != asio::error::operation_aborted)
        {
            mLog.warn(ec, "accepting a client failed");
            StartAccept();
        }
        return;
    }
    if (AdmitOrReject(socket))
    {
        size_t id = 0;
        std::shared_ptr<Session<asio::ip::tcp::socket>> session;
        {
            const std::scoped_lock lock(mMutex);
            id = mNextSessionId++;
            jspdlog::json_logger log = mLog.with({field::PEER, PeerName(socket)});
            session = std::make_shared<Session<asio::ip::tcp::socket>>(
                std::move(socket), this, id, mOptions.readChunkBytes, std::move(log)
            );
            mActiveSessions[id] = session;
        }
        mTotalAccepted.fetch_add(1, std::memory_order_acq_rel);
        session->Start();
    }
    StartAccept();
}

#ifdef LOGLIB_HAS_TLS
void TcpServerProducerImpl::OnAcceptTls(const asio::error_code &ec, asio::ip::tcp::socket socket)
{
    if (mStopRequested.load(std::memory_order_acquire))
    {
        return;
    }
    if (ec)
    {
        if (ec != asio::error::operation_aborted)
        {
            mLog.warn(ec, "accepting a client failed");
            StartAccept();
        }
        return;
    }
    if (AdmitOrReject(socket))
    {
        using TlsStream = asio::ssl::stream<asio::ip::tcp::socket>;
        size_t id = 0;
        std::shared_ptr<Session<TlsStream>> session;
        {
            const std::scoped_lock lock(mMutex);
            id = mNextSessionId++;
            jspdlog::json_logger log = mLog.with({field::PEER, PeerName(socket)});
            TlsStream stream(std::move(socket), *mSslContext);
            session = std::make_shared<Session<TlsStream>>(
                std::move(stream), this, id, mOptions.readChunkBytes, std::move(log)
            );
            mActiveSessions[id] = session;
        }
        mTotalAccepted.fetch_add(1, std::memory_order_acq_rel);
        session->Start();
    }
    StartAccept();
}
#endif // LOGLIB_HAS_TLS

} // namespace loglib::internal

namespace loglib
{

TcpServerProducer::TcpServerProducer(Options options)
    // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDelete): Asio win_thread false positive under MSVC headers.
    : mImpl(std::make_unique<internal::TcpServerProducerImpl>(std::move(options)))
{
}

TcpServerProducer::~TcpServerProducer() = default;

size_t TcpServerProducer::Read(std::span<char> buffer)
{
    return mImpl->Read(buffer);
}

void TcpServerProducer::WaitForBytes(std::chrono::milliseconds timeout)
{
    mImpl->WaitForBytes(timeout);
}

void TcpServerProducer::Stop() noexcept
{
    mImpl->Stop();
}

bool TcpServerProducer::IsClosed() const noexcept
{
    return mImpl->IsClosed();
}

std::string TcpServerProducer::DisplayName() const
{
    return mImpl->DisplayName();
}

void TcpServerProducer::SetStatusCallback(const std::function<void(SourceStatus)> &callback)
{
    mImpl->SetStatusCallback(callback);
}

uint16_t TcpServerProducer::BoundPort() const noexcept
{
    return mImpl->BoundPort();
}

size_t TcpServerProducer::ActiveClientCount() const noexcept
{
    return mImpl->ActiveClientCount();
}

size_t TcpServerProducer::TotalClientsAccepted() const noexcept
{
    return mImpl->TotalClientsAccepted();
}

size_t TcpServerProducer::TotalClientsRejected() const noexcept
{
    return mImpl->TotalClientsRejected();
}

size_t TcpServerProducer::DroppedByteCount() const noexcept
{
    return mImpl->DroppedByteCount();
}

} // namespace loglib
