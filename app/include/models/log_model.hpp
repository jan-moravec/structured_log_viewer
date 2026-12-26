/**
 * @brief The rows of a log as a Qt table model.
 *
 * LogModel is where loglib meets Qt. It owns the LogTable, runs the parse on a worker thread and announces new rows to
 * the views. Each session has one. RowOrderProxyModel and LogFilterModel sit between it and the table view.
 */
#pragma once

#include "models/anchor_manager.hpp"
#include "models/row_batch_receiver.hpp"

#include <loglib/config/format_spec.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>

#include <jspdlog/jspdlog.h>

#include <QAbstractTableModel>
#include <QFuture>
#include <QIcon>
#include <QStringList>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

template <typename T> class QFutureWatcher;
class HighlightRuleSet;
class QtStreamingLogSink;
class ThemeControl;

/** @brief The data roles of the model in addition to those of Qt. */
// NOLINTNEXTLINE(cppcoreguidelines-use-enum-class): Qt takes a role as an int.
enum LogModelItemDataRole
{
    UserRole = Qt::UserRole,
    SortRole,
    CopyLine,
    /** @brief The row in the model, which decides between rows that sort as equal. */
    InsertionOrderRole,
    /**
     * @brief The enumeration value id of a cell as a qint32, or an invalid variant if it has none.
     *
     * The filters do not use it. They read the LogTable.
     */
    EnumValueRole,
};

/** @brief How a parse ended. Reported by LogModel::streamingFinished. */
enum class StreamingResult : int
{
    Success = 0,
    Cancelled = 1,
    Failed = 2,
};

/**
 * @brief What happened to an enumeration column. Reported by LogModel::enumColumnsChanged.
 *
 * Promoted means that a column became an enumeration. Filters on it can now compare value ids and should be compiled
 * again.
 *
 * Grew means that the dictionary has new values. A filter needs to be compiled again only if it selects a value that
 * was not in the dictionary before.
 *
 * Demoted means that the column lost its dictionary, so cached orderings must be dropped and filters compiled again. A
 * Level column that becomes an enumeration is reported this way too, although it keeps its dictionary.
 */
enum class EnumColumnsChangeReason : int
{
    Promoted = 0,
    Grew = 1,
    Demoted = 2,
};

/**
 * @brief Shows a LogTable to Qt and fills it from a parse.
 *
 * Use it on the GUI thread. The parse worker reaches it only through the sink, apart from StreamKeys.
 */
class LogModel : public QAbstractTableModel, public RowBatchReceiver
{
    Q_OBJECT

public:
    /**
     * @brief Creates an empty model.
     *
     * The model borrows the other three, and each may be null. The theme colors rows by level, the highlights color the
     * rows that a rule matches, and the anchors color marked rows. An anchor wins over a highlight, and a highlight
     * over the level. The model repaints when the anchors or the highlights change.
     */
    explicit LogModel(
        QObject *parent = nullptr,
        ThemeControl *theme = nullptr,
        AnchorManager *anchors = nullptr,
        HighlightRuleSet *highlights = nullptr
    );
    /** @brief Creates a model whose sink holds only pendingCapacity batches. For tests. */
    LogModel(
        QObject *parent,
        std::size_t pendingCapacity,
        ThemeControl *theme = nullptr,
        AnchorManager *anchors = nullptr,
        HighlightRuleSet *highlights = nullptr
    );
    ~LogModel() override;

    /**
     * @brief Sets the zone in which the model shows times and reads times that carry no offset.
     *
     * A model starts in UTC. The owner of the model passes the application's zone. Call it before rows arrive.
     */
    void SetTimeZone(loglib::TimeZoneContext timeZone);

    /** @brief The zone the model shows times in. */
    [[nodiscard]] const loglib::TimeZoneContext &TimeZone() const noexcept;

    /**
     * @brief The key of a row for AnchorManager, or nullopt if the row does not exist.
     *
     * The locator is empty for a source without a path. Painting calls this, so it does not throw. It gives nullopt if
     * memory runs out. The locators are worked out when a source is added.
     */
    [[nodiscard]] std::optional<AnchorManager::Key> AnchorKeyForRow(int row) const noexcept;

    /** @brief The first row with this key, or -1 if it is not loaded. It looks at every row. */
    [[nodiscard]] int SourceRowForAnchorKey(const AnchorManager::Key &key) const noexcept;

    /**
     * @brief The number of the anchored line as people count it, from one.
     *
     * It works for a line that is not loaded, or not loaded yet, and then takes it for a line of a file.
     */
    [[nodiscard]] uint64_t LineNumberForAnchor(std::string_view locator, uint64_t lineId) const noexcept;

    /**
     * @brief Whether the rows of this locator come from a stream, such as a live tail.
     *
     * The line ids of a stream count from where it started, so they mean nothing once the stream is closed.
     */
    [[nodiscard]] bool IsStreamLocator(std::string_view locator) const noexcept;

    /**
     * @brief The palette slot of the anchor on a row, or nullopt if the row has none. It costs almost nothing while
     * there are no anchors.
     */
    [[nodiscard]] std::optional<uint8_t> AnchorSlotForRow(int row) const noexcept;

    /**
     * @brief The note of the anchor on a row, or nullopt if the row has no anchor.
     *
     * An anchor without a note gives an empty string. Painting calls this for tooltips, so it does not throw. It gives
     * nullopt if memory runs out.
     */
    [[nodiscard]] std::optional<QString> AnchorNoteForRow(int row) const noexcept;

    /**
     * @brief Stops the parse and empties the model.
     *
     * Emits lineCountChanged and errorCountChanged with zero, and streamingFinished if a parse was still running.
     */
    void Reset();

    /** @brief Stops the parse and keeps the rows, so they can still be sorted, filtered and copied. */
    void StopAndKeepRows();

    /**
     * @brief Starts to load a file into an empty model.
     *
     * It runs parseCallable on a worker thread. The model keeps the source and waits for the worker before it lets the
     * source go. An exception from the callable is reported as a parse error, and the parse still ends.
     *
     * @return The token that stops the parse.
     */
    loglib::StopToken BeginStreaming(
        std::unique_ptr<loglib::FileLineSource> source, std::function<void(loglib::StopToken)> parseCallable
    );

    /**
     * @brief Loads another file behind the rows that are there.
     *
     * It keeps the keys, so the columns of all files line up. Rows of files are never dropped, so the retention cap is
     * cleared.
     */
    loglib::StopToken AppendStreaming(
        std::unique_ptr<loglib::FileLineSource> source, std::function<void(loglib::StopToken)> parseCallable
    );

    /**
     * @brief Starts a live tail in an empty model.
     *
     * The worker reads from producer in the given format. The bytes in readAhead come first, because format detection
     * has already taken them from the producer. If format is empty, the worker finds the format from the first bytes
     * and streamFormatDetected reports it.
     *
     * To stop, the model stops the producer first and then the parser. The parser token alone would not wake a worker
     * that waits for input. The model sets the stop token in options itself.
     *
     * @param retentionCap How many rows to keep. It must not be zero, because a live tail has no end.
     */
    loglib::StopToken BeginStreaming(
        std::shared_ptr<loglib::BytesProducer> producer,
        std::unique_ptr<loglib::StreamLineSource> source,
        loglib::ParserOptions options,
        std::optional<loglib::FormatSpec> format = loglib::FormatSpec(),
        std::string readAhead = {},
        loglib::StreamDetection detection = loglib::StreamDetection(),
        size_t retentionCap = loglib::DEFAULT_RETENTION_LINES
    );

    /**
     * @brief Starts a live tail behind the rows that are there.
     *
     * Rows, keys and the retention cap stay as they are. A cap set later can drop rows that were there before the tail.
     */
    loglib::StopToken AppendStreaming(
        std::shared_ptr<loglib::BytesProducer> producer,
        std::unique_ptr<loglib::StreamLineSource> source,
        loglib::ParserOptions options,
        std::optional<loglib::FormatSpec> format = loglib::FormatSpec(),
        std::string readAhead = {},
        loglib::StreamDetection detection = {}
    );

    /**
     * @brief The bytes that the live source dropped so far.
     *
     * It stays readable after the stream stops, until Reset. It is zero for files and for sources that never drop
     * anything.
     */
    [[nodiscard]] std::size_t DroppedByteCount() const noexcept;

    /** @brief Sets the logger that records a parse worker that ends on an exception. The default writes nothing. */
    void SetLogger(jspdlog::json_logger logger);

    /**
     * @brief Prepares a parse without starting a worker, so a test can deliver the batches itself.
     *
     * End it with EndStreaming or Reset.
     */
    loglib::StopToken BeginStreamingForSyncTest(std::unique_ptr<loglib::LineSource> source);

    /**
     * @brief Appends the rows of a batch and announces them.
     *
     * With a retention cap it first drops the oldest rows to make room. If the batch alone is larger than the cap, the
     * start of the batch is dropped too.
     */
    void AppendBatch(loglib::RowBatch batch) override;

    /** @brief Ends the parse and emits streamingFinished. */
    void EndStreaming(bool cancelled) override;

    [[nodiscard]] loglib::KeyIndex &StreamKeys() override;

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    template <typename T> std::optional<std::pair<T, T>> GetMinMaxValues(int column) const;

    const loglib::LogTable &Table() const;
    loglib::LogTable &Table();
    const loglib::LogData &Data() const;
    const loglib::ColumnLayout &Layout() const;

    /** @brief The sink that the parse delivers to. The model owns it. */
    QtStreamingLogSink *Sink();

    /**
     * @brief The parse errors since the last Reset or BeginStreaming.
     *
     * If batches were lost when a parse was stopped, the list also has an error that says so.
     */
    const std::vector<loglib::ParseError> &StreamingErrors() const;

    /** @brief Whether a parse is running. */
    [[nodiscard]] bool IsStreamingActive() const noexcept;

    /**
     * @brief Limits how many rows a live tail keeps. Zero means no limit.
     *
     * A running stream drops its oldest rows at once if there are too many. A paused stream trims its buffer, so that
     * the shown and the buffered rows together fit. Without a stream the value is only stored, and most parses replace
     * it when they start. BeginStreaming uses the limit from the preferences for a live tail, and files have no limit.
     * Only a live tail that starts with AppendStreaming keeps the value.
     */
    void SetRetentionCap(size_t cap);

    /** @brief The most rows that a live tail keeps, or zero for no limit. GUI thread. */
    [[nodiscard]] size_t RetentionCap() const noexcept;

    /**
     * @brief Whether the batches so far arrived in the order of their timestamps.
     *
     * LogSession::FindFirstRowAtOrAfterTimestamp can then search by halves instead of looking at every row. It turns
     * false at the first step back in time, for example when a second file starts earlier, and stays false until the
     * next session. Rows without a timestamp are ignored.
     */
    [[nodiscard]] bool TimestampsAreMonotonic() const noexcept;

#ifdef LOGAPP_BUILD_TESTING
    /** @brief Makes the timestamps count as out of order, so a test needs no log that really is. */
    void ForceNonMonotonicTimestampsForTest() noexcept
    {
        mTimestampsMonotonic = false;
    }
#endif

    /** @brief Returns UTF-8 text the way a cell shows it, on one line and without repeated spaces. */
    static QString ConvertToSingleLineCompactQString(std::string_view bytes);

    /**
     * @brief Whether a cell would show exactly these bytes.
     *
     * That is so for plain ASCII without control characters, repeated spaces, or spaces at the ends. Most log lines are
     * like that, so callers can skip the conversion.
     */
    [[nodiscard]] static bool IsSingleLineAsciiTrim(std::string_view bytes) noexcept;

    /**
     * @brief Moves a column to a new place.
     *
     * The index destIndex is where the column ends up, which differs from the way Qt counts. Filters name their column
     * by keys, so they need no change.
     *
     * @return False if an index does not exist or the column is already there.
     */
    bool MoveColumn(int srcIndex, int destIndex);

    /**
     * @brief Replaces the columns of the table, for example after loading a configuration.
     *
     * The model is reset around the change, so the view rebuilds its header. Rows are not converted.
     */
    void ReplaceLayout(loglib::ColumnLayout layout);

    /**
     * @brief How well the values of a column fit its type, or nullopt if RefreshColumnHealth has not run yet.
     *
     * The header tooltip, its warning icon and the status bar use it.
     */
    [[nodiscard]] std::optional<loglib::ColumnTypeHealth> ColumnHealth(int section) const;

    /**
     * @brief Sets the titles of the active filters of each column, for the filter icon and the tooltip in the header.
     *
     * A column without filters has an empty list. Only the headers that changed are announced.
     */
    void SetColumnFilterDetails(std::vector<QStringList> perColumnTitles);

    /** @brief Whether the column has an active filter. */
    [[nodiscard]] bool HasFilterForColumn(int section) const noexcept;

    /** @brief Draws the filter icons again. Call it after the theme changed. */
    void RefreshHeaderIcons();

    /**
     * @brief Works out again how well the values of every column fit its type.
     *
     * It reads the whole table, so call it after loading and not for every batch. Emits columnHealthChanged if
     * something changed.
     */
    void RefreshColumnHealth();

    /** @brief Announces that the header, type or visibility of a column was changed in the table directly. */
    void NotifyColumnEdited(int columnIndex);

    /**
     * @brief Changes the type of a column and converts the loaded rows to it.
     *
     * Emits enumColumnsChanged if the column became an enumeration or stopped being one, and refreshes the column
     * health.
     */
    void ApplyColumnTypeEdit(int columnIndex, loglib::ColumnType newType, bool newAutoDetect);

    /**
     * @brief Announces that the colors and fonts of all cells changed.
     *
     * The window calls it after a theme change. Only repainting the view would leave colors that the view has cached.
     */
    void RefreshAllRowStyles();

    /**
     * @brief Whether the roles of a dataChanged signal concern only the look of the cells.
     *
     * Listeners that care only about values, such as the find results, skip such a signal. An empty list means in Qt
     * that anything may have changed, so it gives false. A change that names only these roles must not change values.
     */
    [[nodiscard]] static bool IsStyleOnlyRoleChange(const QList<int> &roles) noexcept;

    /** @brief The first Level column, or -1 if there is none. */
    [[nodiscard]] int FirstLevelColumnIndex() const noexcept;

    /**
     * @brief Sets whether the level column shows icons instead of text. It has an effect only if the theme has such
     * icons.
     */
    void SetShowLevelIcons(bool show);

    /** @brief The user preference alone. IsLevelIconModeActive tells whether the theme supports it as well. */
    [[nodiscard]] bool ShowLevelIcons() const noexcept
    {
        return mShowLevelIcons;
    }

    /**
     * @brief Whether the level column is shown as icons now, which takes both the preference and a theme with icons.
     */
    [[nodiscard]] bool IsLevelIconModeActive() const noexcept;

signals:
    /** @brief A batch brought parse errors. The count is that of all errors so far. */
    void errorCountChanged(qsizetype count);

    /** @brief The number of rows changed. */
    void lineCountChanged(qsizetype count);

    /** @brief The parse ended. Reset emits it too if it stops a parse. */
    void streamingFinished(StreamingResult result);

    /** @brief The file of the live tail was rotated. */
    void rotationDetected();

    /** @brief The format was found for a stream that started without one. The session saves it. */
    void streamFormatDetected(const loglib::FormatSpec &format);

    /** @brief The live source started or stopped waiting for its input. */
    void sourceStatusChanged(loglib::SourceStatus status);

    /**
     * @brief An enumeration column or its dictionary changed.
     *
     * It is emitted for each column. An index of -1 means that any column may have changed.
     */
    void enumColumnsChanged(EnumColumnsChangeReason reason, int columnIndex);

    /** @brief The health of at least one column changed. The status bar and the diagnostics dialog follow it. */
    void columnHealthChanged();

private:
    /**
     * @brief What every way to start in an empty model has in common. It empties the model, takes the source and arms
     * the sink.
     */
    void BeginStreamingShared(std::unique_ptr<loglib::LineSource> source);

    /** @brief Stops the parse, and empties the table if resetTable is set. */
    void TeardownStreamingSessionInternal(bool resetTable);

    /**
     * @brief Checks whether the rows from firstNewRow to before endNewRow continue in the order of their timestamps.
     */
    void UpdateTimestampMonotonicity(int firstNewRow, int endNewRow);

    /** @brief The level of a row, or nullopt if there is no Level column or the value is not a known level. */
    [[nodiscard]] std::optional<loglib::LogLevel> LevelForRow(int row) const noexcept;

    /**
     * @brief Like LevelForRow, but a value that is not a known level gives Unknown, so that it gets an icon. A missing
     * value still gives nullopt.
     */
    [[nodiscard]] std::optional<loglib::LogLevel> DisplayLevelForRow(int row) const noexcept;

    /** @brief Looks for the first Level column. Gives LEVEL_COLUMN_NONE if there is none. */
    [[nodiscard]] int ComputeFirstLevelColumnIndex() const noexcept;

    static constexpr int LEVEL_COLUMN_UNCACHED = -2;
    static constexpr int LEVEL_COLUMN_NONE = -1;

    loglib::LogTable mLogTable;
    QtStreamingLogSink *mSink = nullptr;

    /** @brief Watches the parse worker. */
    QFutureWatcher<void> *mStreamingWatcher = nullptr;

    /**
     * @brief The producer of the live tail.
     *
     * The worker reads from it while the GUI thread may stop it, so both hold a reference. It is kept after a stop so
     * that its counters stay readable, until Reset.
     */
    std::shared_ptr<loglib::BytesProducer> mProducer;

    /** @brief The program's diagnostics logger for this model's session. */
    jspdlog::json_logger mLog;

    /**
     * @brief Starts the worker of a live tail and passes on what the producer reports.
     *
     * Arm the sink and set the stop token in options before the call. If format is empty, the worker detects it with
     * detection.
     */
    void StartLiveWorker(
        loglib::StreamLineSource &source,
        loglib::ParserOptions options,
        std::optional<loglib::FormatSpec> format,
        std::string readAhead,
        loglib::StreamDetection detection
    );

    /** @brief The producer of the live tail, or null. */
    [[nodiscard]] loglib::BytesProducer *ActiveProducer() noexcept;

    qsizetype mErrorCount = 0;

    /**
     * @brief Whether a parse is running, as the GUI thread sees it.
     *
     * The watcher reports the end of the worker before the last batches have reached the GUI thread, so it cannot
     * answer this.
     */
    bool mStreamingActive = false;

    mutable std::vector<loglib::ParseError> mStreamingErrors;

    /** @brief How many of the batches lost at a stop are already in the error list. */
    mutable std::size_t mLastReportedShutdownDropCount = 0;

    /** @brief The most rows to keep, or zero for no limit. */
    size_t mRetentionCap = 0;

    /** @brief The answer of TimestampsAreMonotonic. It only goes from true to false. */
    bool mTimestampsMonotonic = true;

    /**
     * @brief The last timestamp appended so far, in microseconds since 1970.
     *
     * The first timestamp of the next batch is compared with it. Dropping old rows does not change it.
     */
    std::optional<int64_t> mLastAppendedTimestampMicros;

    /** @brief Moves the errors to the end of the error list. */
    void AppendStreamingErrors(std::vector<loglib::ParseError> &errors);

    /** @brief Announces what an append or a type change did to the columns, in order. */
    void EmitColumnEvents(const std::vector<loglib::ColumnEvent> &events);

    /** @brief Moves columns the way the library asks for. */
    void ApplyColumnMoves(const std::vector<loglib::ColumnMove> &moves);

    /** @brief The health of each column. Empty until RefreshColumnHealth runs. */
    std::vector<loglib::ColumnTypeHealth> mColumnHealth;

    /** @brief The titles of the active filters of each column. */
    std::vector<QStringList> mColumnFilterDetails;

    /** @brief The filter icon, drawn when it is first needed. */
    mutable QIcon mFunnelIconCache;

    /** @brief Whether drawing the filter icon was tried, so a missing resource is not looked up for every paint. */
    mutable bool mFunnelIconAttempted = false;

    /**
     * @brief The first Level column, or LEVEL_COLUMN_UNCACHED if it has to be looked up. Every change of the columns
     * sets it back.
     */
    mutable int mFirstLevelColumnCache = LEVEL_COLUMN_UNCACHED;

    /** @brief The preference to show level icons. */
    bool mShowLevelIcons = true;

    /** @brief The colors and icons, or null for a model without them. */
    ThemeControl *mTheme = nullptr;

    /** @brief The marked rows, or null for a model without them. */
    AnchorManager *mAnchors = nullptr;

    /** @brief The highlight rules, or null for a model without them. */
    HighlightRuleSet *mHighlights = nullptr;

    /** @brief Announces new colors and fonts for all rows, after the highlights changed. */
    void RefreshAllHighlightRows();

    /** @brief Announces new colors and a new tooltip for the rows with this key. */
    void RefreshRowsForAnchor(const AnchorManager::Key &key);

    /** @brief Announces a new tooltip for the rows with this key, after a note changed. */
    void RefreshTooltipRowsForAnchor(const AnchorManager::Key &key);

    /** @brief Announces the given roles for the rows with this key. */
    void EmitRolesForAnchorKey(const AnchorManager::Key &key, const QList<int> &roles);

    /**
     * @brief The anchors on the first dropCount rows.
     *
     * Collect them before the rows are removed, but remove the anchors afterwards. Their signal makes listeners read
     * the model, which must not still have the rows then.
     */
    [[nodiscard]] std::vector<AnchorManager::Key> CollectAnchorKeysInPrefix(int dropCount) const;

    /** @brief Announces new colors for all rows, after many anchors changed. */
    void RefreshAllAnchorRows();

    /**
     * @brief Works out the locator of every source that is new. Call it after a source was added, so that painting does
     * not have to.
     */
    void PrewarmCanonicalLocatorCache();

    /**
     * @brief Like AnchorKeyForRow, but without copying the locator, for scans over many rows.
     *
     * The locator points into the cache, so use the key before the sources of the model change.
     */
    [[nodiscard]] std::optional<AnchorManager::KeyView> AnchorKeyViewForRow(int row) const noexcept;

    /**
     * @brief The locator of each source. It is emptied when the table is, because a new source could get the address of
     * an old one.
     */
    mutable std::unordered_map<const loglib::LineSource *, std::string> mCanonicalLocatorCache;
};

Q_DECLARE_METATYPE(StreamingResult)
Q_DECLARE_METATYPE(EnumColumnsChangeReason)
Q_DECLARE_METATYPE(loglib::SourceStatus)
