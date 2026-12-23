#include "commands.hpp"

#include "ansi.hpp"
#include "cli_filter.hpp"
#include "console.hpp"
#include "diagnostics.hpp"
#include "load_table.hpp"
#include "platform.hpp"
#include "session_config.hpp"
#include "text_util.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/stdin_bytes_producer.hpp>
#include <loglib/input/stdin_peek.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/input/tailing_bytes_producer.hpp>
#include <loglib/input/tcp_server_producer.hpp>
#include <loglib/input/udp_server_producer.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/table/log_table.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace slp
{

namespace
{

/** @brief Rows held back while a filter or column flag waits for its column; beyond this the run fails. */
constexpr std::size_t MAX_DEFERRED_ROWS = 10'000;

enum class Rendering
{
    Jsonl,
    Text,
};

/** @brief Opens @p path for appending in binary mode, or returns null. */
[[nodiscard]] std::FILE *OpenAppend(const std::filesystem::path &path)
{
#ifdef _WIN32
    std::FILE *file = nullptr;
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the stream is closed by `OutputStream`.
    if (_wfopen_s(&file, path.c_str(), L"ab") != 0)
    {
        return nullptr;
    }
    return file;
#else
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the stream is closed by `OutputStream`.
    return std::fopen(path.c_str(), "ab");
#endif
}

/** @brief Output stream that closes the file it opened and leaves stdout alone. */
class OutputStream
{
public:
    OutputStream() = default;
    explicit OutputStream(std::FILE *file, bool owned) noexcept
        : mFile(file), mOwned(owned)
    {
    }

    ~OutputStream()
    {
        if (mOwned && mFile != nullptr)
        {
            // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): closes the stream `OpenAppend` returned.
            (void)std::fclose(mFile);
        }
    }

    OutputStream(const OutputStream &) = delete;
    OutputStream &operator=(const OutputStream &) = delete;
    OutputStream(OutputStream &&) = delete;
    OutputStream &operator=(OutputStream &&) = delete;

    [[nodiscard]] std::FILE *Get() const noexcept
    {
        return mFile;
    }

private:
    std::FILE *mFile = nullptr;
    bool mOwned = false;
};

/**
 * @brief Turns external stop requests into a stop of the parse loop.
 *
 * Polls the signal token and the `--for` deadline, and when either
 * fires requests stop on the local source and stops the attached
 * producer so a parked read returns at once. It polls because the
 * POSIX signal handler requests stop, and a callback run from that
 * handler could not safely lock or stop a producer.
 */
class StopWatcher
{
public:
    StopWatcher(loglib::StopToken external, loglib::StopSource &local, std::optional<std::chrono::milliseconds> limit)
        : mExternal(std::move(external)), mLocal(local), mLimit(limit), mThread([this] { Run(); })
    {
    }

    ~StopWatcher()
    {
        {
            const std::scoped_lock lock(mMutex);
            mDone = true;
        }
        mWake.notify_all();
        mThread.join();
    }

    StopWatcher(const StopWatcher &) = delete;
    StopWatcher &operator=(const StopWatcher &) = delete;
    StopWatcher(StopWatcher &&) = delete;
    StopWatcher &operator=(StopWatcher &&) = delete;

    /** @brief Producer to stop once a stop is requested. Must outlive the watcher. */
    void Attach(loglib::BytesProducer *producer) noexcept
    {
        mProducer.store(producer);
    }

    /** @brief Whether the `--for` deadline, not a signal or row cap, ended the run. */
    [[nodiscard]] bool TimedOut() const noexcept
    {
        return mTimedOut.load();
    }

private:
    void Run()
    {
        constexpr auto POLL = std::chrono::milliseconds(10);
        const auto started = std::chrono::steady_clock::now();
        bool stopping = false;
        std::unique_lock<std::mutex> lock(mMutex);
        while (!mDone)
        {
            if (!stopping)
            {
                if (mLimit && std::chrono::steady_clock::now() - started >= *mLimit)
                {
                    mTimedOut.store(true);
                    stopping = true;
                }
                else if (mExternal.StopRequested() || mLocal.StopRequested())
                {
                    stopping = true;
                }
                if (stopping)
                {
                    mLocal.RequestStop();
                }
            }
            if (stopping)
            {
                if (loglib::BytesProducer *producer = mProducer.load())
                {
                    producer->Stop();
                }
            }
            mWake.wait_for(lock, POLL, [this] { return mDone; });
        }
    }

    loglib::StopToken mExternal;
    loglib::StopSource &mLocal;
    std::optional<std::chrono::milliseconds> mLimit;
    std::atomic<loglib::BytesProducer *> mProducer{nullptr};
    std::atomic<bool> mTimedOut{false};
    std::mutex mMutex;
    std::condition_variable mWake;
    bool mDone = false;
    std::thread mThread;
};

/**
 * @brief Whether @p column holds log levels.
 *
 * Streaming inference promotes a level column one batch late, so a
 * level-named key counts before its type is `Level`.
 */
[[nodiscard]] bool IsLevelColumn(const loglib::Column &column)
{
    return column.type == loglib::ColumnType::Level || std::ranges::any_of(column.keys, loglib::IsLevelKeyName);
}

/** @brief Column roles used by the one-line text rendering. */
struct TextLayout
{
    int time = -1;
    int level = -1;
    int message = -1;
    std::vector<std::size_t> rest;
};

[[nodiscard]] bool IsMessageHeader(std::string_view header)
{
    const std::string lowered = AsciiLower(header);
    return lowered == "message" || lowered == "msg" || lowered == "text" || lowered == "event";
}

[[nodiscard]] TextLayout MakeTextLayout(const loglib::LogTable &table, const std::vector<std::size_t> &visible)
{
    const auto &columns = table.Layout().Columns();
    TextLayout layout;
    for (const std::size_t index : visible)
    {
        const loglib::Column &column = columns[index];
        if (layout.time < 0 && column.type == loglib::ColumnType::Time)
        {
            layout.time = static_cast<int>(index);
        }
        else if (layout.level < 0 && IsLevelColumn(column))
        {
            layout.level = static_cast<int>(index);
        }
        else if (layout.message < 0 && IsMessageHeader(column.header))
        {
            layout.message = static_cast<int>(index);
        }
        else
        {
            layout.rest.push_back(index);
        }
    }
    return layout;
}

/** @brief Replaces line breaks so one row stays on one output line. */
[[nodiscard]] std::string SingleLine(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (const char ch : text)
    {
        if (ch == '\n')
        {
            out += "\\n";
        }
        else if (ch == '\r')
        {
            out += "\\r";
        }
        else
        {
            out.push_back(ch);
        }
    }
    return out;
}

[[nodiscard]] std::string QuoteIfNeeded(std::string value)
{
    const bool plain = !value.empty() && std::ranges::none_of(value, [](char ch) {
        return ch == ' ' || ch == '=' || ch == '"' || ch == '\t';
    });
    if (plain)
    {
        return value;
    }
    std::string quoted = "\"";
    for (const char ch : value)
    {
        if (ch == '"' || ch == '\\')
        {
            quoted.push_back('\\');
        }
        quoted.push_back(ch);
    }
    quoted.push_back('"');
    return quoted;
}

void AppendField(std::string &line, std::string_view text)
{
    if (text.empty())
    {
        return;
    }
    if (!line.empty())
    {
        line.push_back(' ');
    }
    line.append(text);
}

[[nodiscard]] std::string RenderTextLine(
    const loglib::LogTable &table, std::size_t row, const TextLayout &layout, bool color
)
{
    const auto &columns = table.Layout().Columns();
    std::string line;
    if (layout.time >= 0)
    {
        AppendField(line, SingleLine(table.FormattedValueAt(row, static_cast<std::size_t>(layout.time))));
    }
    if (layout.level >= 0)
    {
        const auto column = static_cast<std::size_t>(layout.level);
        const std::string value = SingleLine(table.FormattedValueAt(row, column));
        if (color && !value.empty())
        {
            const auto level = loglib::ParseLevelName(value).value_or(loglib::LogLevel::Unknown);
            const std::string_view prefix = LevelAnsiPrefix(level);
            std::string styled;
            if (!prefix.empty())
            {
                styled.append(prefix);
                styled.append(value);
                styled.append(ANSI_RESET);
            }
            else
            {
                styled = value;
            }
            AppendField(line, styled);
        }
        else
        {
            AppendField(line, value);
        }
    }
    if (layout.message >= 0)
    {
        AppendField(line, SingleLine(table.FormattedValueAt(row, static_cast<std::size_t>(layout.message))));
    }
    for (const std::size_t index : layout.rest)
    {
        const std::string value = SingleLine(table.FormattedValueAt(row, index));
        if (value.empty())
        {
            continue;
        }
        AppendField(line, columns[index].header + "=" + QuoteIfNeeded(value));
    }
    line.push_back('\n');
    return line;
}

/**
 * @brief Filters, renders, and retains each batch as it arrives.
 *
 * Rows are emitted before they are evicted, so retention bounds memory
 * without dropping output. A filter or column flag whose column has not
 * appeared yet holds its rows back; the run fails with that flag's
 * message once the stream ends or too many rows are waiting.
 */
class TailSink final : public loglib::ParseSink
{
public:
    TailSink(
        const TailOptions &options,
        const RuntimeContext &runtime,
        loglib::LogTable &table,
        std::FILE *output,
        Rendering rendering,
        bool color,
        std::size_t retentionCap,
        loglib::StopSource &stop
    )
        : mOptions(&options),
          mRuntime(&runtime),
          mTable(&table),
          mOutput(output),
          mRendering(rendering),
          mColor(color),
          mRetentionCap(retentionCap),
          mStop(&stop),
          mSessionFilter(options.filter)
    {
        mSessionFilter.minLevel.reset();
        if (options.filter.minLevel)
        {
            mMinLevel = loglib::ParseLevelName(*options.filter.minLevel);
        }
    }

    loglib::KeyIndex &Keys() override
    {
        return mTable->Keys();
    }

    void OnBatch(loglib::RowBatch batch) override
    {
        if (mFailure || mDone)
        {
            return;
        }
        loglib::LogTable::AppendBatchResult result = mTable->AppendBatch(std::move(batch));
        RememberLevelValues(result.events);
        mTable->ApplyColumnMoves(result.columnMoves);
        // A long tail of bad lines must not grow memory, so keep the first errors and count the rest.
        mErrorCount += result.errors.size();
        for (loglib::ParseError &error : result.errors)
        {
            if (mErrors.size() >= loglib::MAX_STORED_PARSE_ERRORS)
            {
                break;
            }
            mErrors.push_back(std::move(error));
        }
        Process(false);
        Evict();
    }

    void OnFinished(bool /*cancelled*/) override
    {
    }

    /** @brief Emits rows still held back, after the stream has ended. */
    void Finish()
    {
        if (mFailure || mDone)
        {
            return;
        }
        if (mNextRow < mTable->RowCount())
        {
            loglib::LogTable::FinishTypeDetectionResult result = mTable->FinishTypeDetection();
            RememberLevelValues(result.events);
            mTable->ApplyColumnMoves(result.columnMoves);
            Process(true);
        }
    }

    [[nodiscard]] const std::optional<slp::Failure> &Failed() const noexcept
    {
        return mFailure;
    }

    /** @brief The first parse errors, at most MAX_STORED_PARSE_ERRORS of them. */
    [[nodiscard]] const std::vector<loglib::ParseError> &ParseErrors() const noexcept
    {
        return mErrors;
    }

    /** @brief How many lines failed to parse, the ones ParseErrors does not hold included. */
    [[nodiscard]] std::uint64_t ParseErrorCount() const noexcept
    {
        return mErrorCount;
    }

    [[nodiscard]] std::uint64_t Emitted() const noexcept
    {
        return mEmitted;
    }

private:
    /** @brief The raw values each level had in a column when it stopped being a Level column. */
    struct FormerLevelColumn
    {
        std::vector<std::string> keys;
        std::unordered_map<loglib::LogLevel, std::vector<std::string>> rawValues;
    };

    /** @brief Keeps the level values of columns that lost the Level type. Call it before the columns move. */
    void RememberLevelValues(std::vector<loglib::ColumnEvent> &events)
    {
        for (loglib::ColumnEvent &event : events)
        {
            if (event.levelValuesBeforeDemotion.empty())
            {
                continue;
            }
            const std::vector<std::string> &keys = mTable->Layout().Columns()[event.firstColumn].keys;
            std::erase_if(mFormerLevelColumns, [&keys](const FormerLevelColumn &former) {
                return former.keys == keys;
            });
            mFormerLevelColumns.push_back({.keys = keys, .rawValues = std::move(event.levelValuesBeforeDemotion)});
        }
    }

    /**
     * @brief The filter for the current column types.
     *
     * A filter that names levels must keep its rows when more rows turn the Level column into an Enumeration. The
     * session keeps the names, so they count again if the column gets its Level type back.
     */
    [[nodiscard]] loglib::FilterExpression FilterForColumnTypes(loglib::FilterExpression expression) const
    {
        const loglib::ColumnLayout &layout = mTable->Layout();
        for (const FormerLevelColumn &former : mFormerLevelColumns)
        {
            const std::optional<std::size_t> column = loglib::FindColumnByKeys(former.keys, layout.Columns());
            if (column && layout.Columns()[*column].type != loglib::ColumnType::Level)
            {
                loglib::ReplaceLevelNames(expression, layout, *column, former.rawValues);
            }
        }
        return expression;
    }

    /** @brief Resolves the session when the column set changed. Returns it, or null when it cannot be resolved yet. */
    [[nodiscard]] const EffectiveSession *EnsureSession()
    {
        const auto &columns = mTable->Layout().Columns();
        std::vector<std::string> headers;
        headers.reserve(columns.size());
        for (const loglib::Column &column : columns)
        {
            headers.push_back(column.header);
        }
        if (mSession && headers == mHeaders)
        {
            return &*mSession;
        }
        const loglib::SessionView noSeed;
        auto resolved =
            ApplySessionConfiguration(mSessionFilter, mOptions->view, noSeed, *mTable, *mRuntime, TailOptions::NAME);
        if (!resolved)
        {
            mSessionError = std::move(resolved.error());
            mSession.reset();
            return nullptr;
        }
        if (mMinLevel)
        {
            const auto level = std::ranges::find_if(columns, IsLevelColumn);
            if (level == columns.end())
            {
                mSessionError = MakeFailure(
                    ExitCode::Usage,
                    TailOptions::NAME,
                    std::format(
                        "'--min-level' needs a level column; available columns are {}.", AvailableColumnList(columns)
                    )
                );
                mSession.reset();
                return nullptr;
            }
            mLevelColumn = static_cast<std::size_t>(level - columns.begin());
        }
        mSession = std::move(*resolved);
        mHeaders = std::move(headers);
        mLayout = MakeTextLayout(*mTable, mSession->visibleColumns);
        return &*mSession;
    }

    void Fail(slp::Failure failure)
    {
        mFailure = std::move(failure);
        mStop->RequestStop();
    }

    void Process(bool final)
    {
        const std::size_t total = mTable->RowCount();
        if (mNextRow >= total)
        {
            return;
        }
        const EffectiveSession *const session = EnsureSession();
        if (session == nullptr)
        {
            if (final || total - mNextRow > MAX_DEFERRED_ROWS)
            {
                Fail(std::move(mSessionError));
            }
            return;
        }

        const auto compiled = loglib::CompileFilter(FilterForColumnTypes(session->expression), *mTable);
        std::vector<std::size_t> accepted;
        std::string buffer;
        for (std::size_t row = mNextRow; row < total; ++row)
        {
            // `--min-level` is applied here, by level text, because streaming inference
            // may not have typed the column as `Level` yet. `--invert` negates the
            // whole combination, so it also negates the level test.
            const bool expressionMatch = loglib::EvaluateExpression(compiled, *mTable, row);
            bool levelOk = true;
            if (mMinLevel)
            {
                const auto level = loglib::ParseLevelName(mTable->TextAt(row, mLevelColumn, buffer));
                levelOk = level && *level != loglib::LogLevel::Unknown && *level >= *mMinLevel;
            }
            const bool match = mOptions->filter.invert ? (expressionMatch || !levelOk) : (expressionMatch && levelOk);
            if (match)
            {
                accepted.push_back(row);
            }
        }
        mNextRow = total;

        if (mOptions->maxRows)
        {
            const std::uint64_t remaining = *mOptions->maxRows - mEmitted;
            if (accepted.size() > remaining)
            {
                accepted.resize(static_cast<std::size_t>(remaining));
            }
        }
        if (!accepted.empty())
        {
            Write(accepted, *session);
            mEmitted += accepted.size();
        }
        if (mOptions->maxRows && mEmitted >= *mOptions->maxRows)
        {
            mDone = true;
            mStop->RequestStop();
        }
    }

    void Write(const std::vector<std::size_t> &rows, const EffectiveSession &session)
    {
        try
        {
            WriteRows(rows, session);
        }
        catch (const std::runtime_error &ex)
        {
            Fail(MakeFailure(ExitCode::Output, TailOptions::NAME, ex.what()));
        }
    }

    /** @brief Writes @p rows as one flushed chunk. A closed pipe throws `BrokenPipe`. */
    void WriteRows(const std::vector<std::size_t> &rows, const EffectiveSession &session)
    {
        loglib::StreamSink sink(mOutput);
        if (mRendering == Rendering::Jsonl)
        {
            loglib::ExportRequest request;
            request.format = loglib::ExportFormat::JsonLines;
            request.rows = rows;
            request.columns = session.visibleColumns;
            request.includeAllFieldsForJson = !mOptions->view.columns.has_value();
            request.table = mTable;
            loglib::ExportRows(request, sink);
        }
        else
        {
            std::string text;
            for (const std::size_t row : rows)
            {
                text += RenderTextLine(*mTable, row, mLayout, mColor);
            }
            sink.Write(text);
        }
        // One flush per batch so a piped consumer sees rows promptly.
        sink.Finish();
    }

    void Evict()
    {
        if (mRetentionCap == 0)
        {
            return;
        }
        const std::size_t total = mTable->RowCount();
        if (total <= mRetentionCap)
        {
            return;
        }
        // Only rows already considered may go; held-back rows stay.
        const std::size_t drop = std::min(total - mRetentionCap, mNextRow);
        if (drop == 0)
        {
            return;
        }
        mTable->EvictPrefixRows(drop);
        mNextRow -= drop;
    }

    const TailOptions *mOptions;
    const RuntimeContext *mRuntime;
    loglib::LogTable *mTable;
    std::FILE *mOutput;
    Rendering mRendering;
    bool mColor;
    std::size_t mRetentionCap;
    loglib::StopSource *mStop;
    /** @brief Row flags without `--min-level`, which the sink applies itself. */
    FilterOptions mSessionFilter;
    std::optional<loglib::LogLevel> mMinLevel;
    std::size_t mLevelColumn = 0;

    std::optional<EffectiveSession> mSession;
    std::vector<std::string> mHeaders;
    std::vector<FormerLevelColumn> mFormerLevelColumns;
    TextLayout mLayout;
    slp::Failure mSessionError;
    std::optional<slp::Failure> mFailure;
    std::vector<loglib::ParseError> mErrors;
    std::uint64_t mErrorCount = 0;
    std::size_t mNextRow = 0;
    std::uint64_t mEmitted = 0;
    bool mDone = false;
};

/**
 * @brief A producer that passes everything through and reports each line that opens like a TLS handshake record.
 *
 * A TLS client opens its connection with one handshake record, so each report stands for one TLS peer. The check looks
 * at the first three bytes of every line: record type 0x16 and protocol version 3.0 to 3.4. The callback runs on the
 * thread that reads.
 */
class TlsHandshakeNotice final : public loglib::BytesProducer
{
public:
    TlsHandshakeNotice(std::unique_ptr<loglib::BytesProducer> inner, std::function<void()> onHandshake)
        : mInner(std::move(inner)), mOnHandshake(std::move(onHandshake))
    {
    }

    std::size_t Read(std::span<char> buffer) override
    {
        const std::size_t count = mInner->Read(buffer);
        for (const char character : buffer.first(count))
        {
            Step(static_cast<unsigned char>(character));
        }
        return count;
    }

    void WaitForBytes(std::chrono::milliseconds timeout) override
    {
        mInner->WaitForBytes(timeout);
    }

    void Stop() noexcept override
    {
        mInner->Stop();
    }

    [[nodiscard]] bool IsClosed() const noexcept override
    {
        return mInner->IsClosed();
    }

    [[nodiscard]] std::string DisplayName() const override
    {
        return mInner->DisplayName();
    }

    void SetRotationCallback(const std::function<void()> &callback) override
    {
        mInner->SetRotationCallback(callback);
    }

    void SetStatusCallback(const std::function<void(loglib::SourceStatus)> &callback) override
    {
        mInner->SetStatusCallback(callback);
    }

    [[nodiscard]] std::size_t DroppedByteCount() const noexcept override
    {
        return mInner->DroppedByteCount();
    }

private:
    /** @brief How much of the TLS record header the current line has matched so far. */
    enum class Match : std::uint8_t
    {
        LineStart,
        SawType,
        SawMajorVersion,
        NoMatch,
    };

    void Step(unsigned char byte)
    {
        constexpr unsigned char HANDSHAKE_RECORD_TYPE = 0x16;
        constexpr unsigned char MAJOR_VERSION = 0x03;
        constexpr unsigned char MAX_MINOR_VERSION = 0x04;
        if (byte == '\n')
        {
            mMatch = Match::LineStart;
            return;
        }
        switch (mMatch)
        {
        case Match::LineStart:
            mMatch = byte == HANDSHAKE_RECORD_TYPE ? Match::SawType : Match::NoMatch;
            break;
        case Match::SawType:
            mMatch = byte == MAJOR_VERSION ? Match::SawMajorVersion : Match::NoMatch;
            break;
        case Match::SawMajorVersion:
            if (byte <= MAX_MINOR_VERSION)
            {
                mOnHandshake();
            }
            mMatch = Match::NoMatch;
            break;
        case Match::NoMatch:
            break;
        }
    }

    std::unique_ptr<loglib::BytesProducer> mInner;
    std::function<void()> mOnHandshake;
    Match mMatch = Match::LineStart;
};

/** @brief Live byte source with the label used in messages. */
struct LiveSource
{
    std::unique_ptr<loglib::BytesProducer> producer;
    std::filesystem::path displayName;
    std::string label;
    bool network = false;
};

[[nodiscard]] std::expected<LiveSource, slp::Failure> OpenLiveSource(
    const TailOptions &options, const Console &console, const SourceSpec &spec, const jspdlog::json_logger &logger
)
{
    LiveSource live;
    switch (spec.kind)
    {
    case SourceKind::Path:
    {
        std::error_code ec;
        if (!std::filesystem::exists(spec.path, ec) || ec)
        {
            return std::unexpected(
                console.Fail(ExitCode::Input, std::format("source '{}': does not exist", spec.path.string()))
            );
        }
        if (std::filesystem::is_directory(spec.path, ec))
        {
            return std::unexpected(
                console.Fail(ExitCode::Input, std::format("source '{}': is a directory", spec.path.string()))
            );
        }
        // The producer pre-fills the last retained rows before it follows the file.
        std::size_t prefill = loglib::DEFAULT_RETENTION_LINES;
        if (options.retention)
        {
            prefill =
                *options.retention == 0 ? loglib::MAX_RETENTION_LINES : static_cast<std::size_t>(*options.retention);
        }
        try
        {
            live.producer = std::make_unique<loglib::TailingBytesProducer>(
                spec.path, prefill, loglib::TailingBytesProducer::Options{.logger = logger}
            );
        }
        catch (const std::exception &ex)
        {
            return std::unexpected(
                console.Fail(ExitCode::Input, std::format("source '{}': {}", spec.path.string(), ex.what()))
            );
        }
        live.displayName = spec.path;
        live.label = spec.path.string();
        break;
    }
    case SourceKind::Stdin:
    {
        if (loglib::IsStdinInteractive())
        {
            return std::unexpected(console.Fail(
                ExitCode::Input, "standard input is a terminal; pipe log data into slp or redirect from a file"
            ));
        }
        try
        {
            loglib::StdinBytesProducer::Options stdinOptions;
            stdinOptions.logger = logger;
            live.producer = std::make_unique<loglib::StdinBytesProducer>(std::move(stdinOptions));
        }
        catch (const std::exception &ex)
        {
            return std::unexpected(
                console.Fail(ExitCode::Input, std::format("failed to attach to stdin: {}", ex.what()))
            );
        }
        live.displayName = "-";
        live.label = "-";
        break;
    }
    case SourceKind::Tcp:
    case SourceKind::Udp:
    {
        const std::string host = spec.host.empty() ? std::string("0.0.0.0") : spec.host;
        try
        {
            if (spec.kind == SourceKind::Tcp)
            {
                loglib::TcpServerProducer::Options tcp;
                tcp.logger = logger;
                tcp.bindAddress = host;
                tcp.port = spec.port;
                if (options.queueLimit)
                {
                    tcp.maxQueueBytes = static_cast<std::size_t>(*options.queueLimit);
                }
                live.producer = std::make_unique<loglib::TcpServerProducer>(std::move(tcp));
            }
            else
            {
                loglib::UdpServerProducer::Options udp;
                udp.logger = logger;
                udp.bindAddress = host;
                udp.port = spec.port;
                if (options.queueLimit)
                {
                    udp.maxQueueBytes = static_cast<std::size_t>(*options.queueLimit);
                }
                live.producer = std::make_unique<loglib::UdpServerProducer>(std::move(udp));
            }
        }
        catch (const std::exception &ex)
        {
            return std::unexpected(console.Fail(
                ExitCode::Input,
                std::format(
                    "cannot listen on {}://{}:{}: {}",
                    spec.kind == SourceKind::Tcp ? "tcp" : "udp",
                    host,
                    spec.port,
                    ex.what()
                )
            ));
        }
        live.displayName = live.producer->DisplayName();
        live.label = live.producer->DisplayName();
        live.network = true;
        break;
    }
    case SourceKind::Bundle:
        return std::unexpected(
            console.Fail(ExitCode::Usage, "a .slvbundle cannot be followed; use `slp query` instead.")
        );
    }
    return live;
}

} // namespace

ExitCode RunTail(
    const TailOptions &options, const GlobalOptions &global, Console &console, const RuntimeContext &runtime
)
{
    const loglib::RegexTemplateCatalog catalog = LoadUserTemplates(global, console);

    if (options.input.sources.size() != 1)
    {
        return console.Report(console.Fail(ExitCode::Usage, "tail follows exactly one source."));
    }
    const SourceSpec &spec = options.input.sources.front();

    // Reject malformed flags before any socket is bound or file is opened.
    if (auto failure = CheckFilterSyntax(options.filter, runtime.timeZone))
    {
        return console.Report(*failure);
    }
    if (options.maxRows && *options.maxRows == 0)
    {
        return ExitCode::Success;
    }

    const bool toStdout = !options.output.has_value();
    Rendering rendering = Rendering::Jsonl;
    if (options.outputFormat == TailFormat::Text ||
        (options.outputFormat == TailFormat::Auto && toStdout && IsTerminal(console.Out())))
    {
        rendering = Rendering::Text;
    }
    const bool color = rendering == Rendering::Text &&
                       (toStdout ? console.ColorFor(console.Out()) : console.Color() == ColorMode::Always);

    std::unique_ptr<OutputStream> fileOutput;
    std::FILE *stream = console.Out();
    if (!toStdout)
    {
        std::FILE *file = OpenAppend(*options.output);
        if (file == nullptr)
        {
            return console.Report(console.Fail(
                ExitCode::Output, std::format("could not open output '{}' for appending.", options.output->string())
            ));
        }
        fileOutput = std::make_unique<OutputStream>(file, true);
        stream = file;
    }

    const auto format = StreamFormat(global, options.input, catalog);
    if (!format)
    {
        return console.Report(format.error());
    }

    auto live = OpenLiveSource(options, console, spec, runtime.logger);
    if (!live)
    {
        return console.Report(live.error());
    }
    if (live->network)
    {
        console.Note(std::format("slp tail: listening on {}\n", live->label));
    }

    loglib::StopSource stop;
    loglib::LogTable table;
    loglib::BytesProducer *producer = live->producer.get();
    if (spec.kind == SourceKind::Tcp)
    {
        // TLS is not supported. Say so when a handshake arrives, not when the run ends, so a user who points a TLS
        // client at the port learns why nothing shows up.
        live->producer =
            std::make_unique<TlsHandshakeNotice>(std::move(live->producer), [&console, label = live->label] {
                console.Warn(
                    std::format(
                        "a peer of '{}' speaks TLS, but slp tail does not support TLS, so a TLS-only peer cannot be "
                        "read",
                        label
                    )
                );
            });
    }
    // The producer stays here for the whole parse; the table keeps only the lines.
    auto source = std::make_unique<loglib::StreamLineSource>(live->displayName);
    loglib::StreamLineSource *rawSource = source.get();
    table.SetTimeSettings({.displayZone = runtime.timeZone, .sourceTime = {.zone = runtime.timeZone}});
    table.AddSource(std::move(source));

    std::size_t retentionCap = loglib::DEFAULT_RETENTION_LINES;
    if (options.retention)
    {
        retentionCap = static_cast<std::size_t>(*options.retention);
    }

    TailSink sink(options, runtime, table, stream, rendering, color, retentionCap, stop);
    StopWatcher watcher(runtime.stop, stop, options.duration);
    watcher.Attach(producer);

    const loglib::ParserOptions parserOptions =
        MakeParserOptions(global, options.input, table, stop.GetToken(), runtime.logger);
    if (format->has_value())
    {
        loglib::ParseStream(*live->producer, *rawSource, **format, sink, parserOptions);
    }
    else
    {
        static_cast<void>(loglib::DetectAndParseStream(
            *live->producer,
            *rawSource,
            sink,
            parserOptions,
            loglib::StreamDetection{
                .templates = catalog,
                .onDetected = [&options](loglib::FormatSpec &detected) {
                    ApplyLogfmtContinuation(detected, options.input);
                },
            }
        ));
    }
    sink.Finish();

    // A network listener never slows its senders, so it drops the oldest data when the parser falls behind, and a
    // listener or a followed file drops lines longer than its limit. Say so.
    if (const std::size_t dropped = live->producer->DroppedByteCount(); dropped > 0)
    {
        console.Warn(std::format("dropped {} bytes because the reader fell behind or a line was too long", dropped));
    }

    if (sink.Failed())
    {
        return console.Report(*sink.Failed());
    }

    const auto &parseErrors = sink.ParseErrors();
    if (parseErrors.empty())
    {
        return ExitCode::Success;
    }
    console.ParseErrors(parseErrors, sink.ParseErrorCount());
    return options.strict ? ExitCode::Data : ExitCode::Success;
}

} // namespace slp
