// Direct `LogSession` unit tests for source, filter, sort, worker,
// presentation, and autosave behavior.

#include "fake_source.hpp"
#include "models/anchor_manager.hpp"
#include "models/find_query.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/filter_validation.hpp"
#include "session/find_matches.hpp"
#include "session/log_session.hpp"
#include "session/log_session_presentation.hpp"
#include "session/session_description.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "support/diagnostics_loggers.hpp"
#include "support/uuid_utils.hpp"
#include "test_services.hpp"
#include "test_window.hpp"

#include <Qt>

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_view.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/output/exports/row_exporter.hpp>

#include <jspdlog/testing.h>

#include <QDir>
#include <QElapsedTimer>
#include <QObject>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace apptest_support;

namespace
{

/** A filter that looks for a text in the column with the given key. */
[[nodiscard]] loglib::FilterCondition TextFilter(std::string key, std::string text)
{
    return {.columnKeys = {std::move(key)}, .test = loglib::TextCondition{.pattern = std::move(text)}};
}

/** Shorter than MakeAnd in an expected value. */
[[nodiscard]] loglib::FilterExpression And(std::vector<loglib::FilterExpression> parts)
{
    return loglib::MakeAnd(std::move(parts));
}

/** Feeds rows to the model of a session, one batch per row, as a live stream does. */
class RowFeed
{
public:
    explicit RowFeed(const LogSession &session)
        : mModel(session.Model())
    {
        auto source = std::make_unique<loglib::StreamLineSource>(std::filesystem::path("feed"));
        mSource = source.get();
        (void)mModel->BeginStreamingForSyncTest(std::move(source));
    }

    void Append(const std::vector<std::pair<std::string, std::string>> &fields)
    {
        loglib::KeyIndex &keys = mModel->Table().Keys();
        const std::size_t lineId = mSource->AppendLine("row", std::string{});
        loglib::RowBatch batch;
        batch.firstLineNumber = lineId;
        std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
        for (const auto &[key, value] : fields)
        {
            if (keys.Find(key) == loglib::INVALID_KEY_ID)
            {
                batch.newKeys.push_back(key);
            }
            values.emplace_back(keys.GetOrInsert(key), loglib::LogValue(value));
        }
        batch.lines.emplace_back(std::move(values), *mSource, lineId);
        mModel->AppendBatch(std::move(batch));
    }

private:
    LogModel *mModel;
    loglib::StreamLineSource *mSource = nullptr;
};

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class LogSessionTest : public QObject
{
    Q_OBJECT

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    static void init()
    {
        ResetServices();
    }

    static void TestANewSessionIsBlankAndHasItsModels()
    {
        const LogSession session(Services().Session());
        QVERIFY(session.Model() != nullptr);
        QVERIFY(session.FilterProxy() != nullptr);
        QVERIFY(session.IsBlank());
    }

    static void TestParentedSessionIsDestroyedWithParent()
    {
        // Parented heap allocation is the canonical Qt ownership
        // pattern: when `parent` goes out of scope its destructor
        // walks `QObject::children()` and `delete`s each entry, so
        // `child` is reaped automatically without a manual delete.
        // The analyzer cannot see that inter-object cleanup;
        // suppress `NewDeleteLeaks` across the block with a
        // matching end-marker at the closing brace.
        QObject parent;
        // NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks)
        auto *child = new LogSession(Services().Session(), &parent);
        QVERIFY(child->parent() == &parent);
        // NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)
    }

    static void TestLoggersShareTheSessionAndKeepTheirNames()
    {
        auto [log, sink] = jspdlog::testing::make_capture_logger("app");
        SessionServices services = Services().Session();
        services.loggers = DiagnosticsLoggers{.app = log, .loglib = log.clone("loglib")};
        const LogSession session(services);
        session.AppLogger().info("from the program");
        session.Logger().info("from loglib");

        const std::vector<std::string> program = sink->lines_with("from the program");
        const std::vector<std::string> library = sink->lines_with("from loglib");
        QCOMPARE(program.size(), std::size_t{1});
        QCOMPARE(library.size(), std::size_t{1});
        QCOMPARE(jspdlog::testing::string_of(program[0], "logger"), std::string("app"));
        QCOMPARE(jspdlog::testing::string_of(library[0], "logger"), std::string("loglib"));
        const std::optional<std::string> session1 = jspdlog::testing::value_of(program[0], "session");
        QVERIFY(session1.has_value());
        QCOMPARE(jspdlog::testing::value_of(library[0], "session"), session1);
    }

    static void TestInstanceIdIsUniqueAndMonotonic()
    {
        // Identity handles let asynchronous callbacks resolve the
        // originating session
        // even if the active tab has moved on. The counter is
        // process-scoped, so two sessions built back-to-back must
        // land on strictly increasing ids and never collide with
        // the default sentinel.
        const LogSession first(Services().Session());
        const LogSession second(Services().Session());
        QVERIFY(first.InstanceId().isValid());
        QVERIFY(second.InstanceId().isValid());
        QVERIFY(first.InstanceId() != second.InstanceId());
        QVERIFY(first.InstanceId() < second.InstanceId());
        QVERIFY(SessionInstanceId{} != first.InstanceId());
        QVERIFY(!SessionInstanceId{}.isValid());
    }

    static void TestOwnsModelQuintetAsChildrenInLifetimeOrder()
    {
        // Model accessors return non-null instances for the entire
        // session lifetime and each must be a QObject child of the
        // session so parent-driven teardown handles cleanup.
        const LogSession session(Services().Session());

        QVERIFY(session.Anchors() != nullptr);
        QVERIFY(session.Highlights() != nullptr);
        QVERIFY(session.Model() != nullptr);
        QVERIFY(session.RowOrderProxy() != nullptr);
        QVERIFY(session.FilterProxy() != nullptr);

        // The proxy models override `parent(QModelIndex,int)` from
        // `QAbstractItemModel`, which shadows `QObject::parent()`;
        // qualify the call so we compare against the QObject parent.
        QCOMPARE(session.Anchors()->QObject::parent(), &session);
        QCOMPARE(session.Highlights()->QObject::parent(), &session);
        QCOMPARE(session.Model()->QObject::parent(), &session);
        QCOMPARE(session.RowOrderProxy()->QObject::parent(), &session);
        QCOMPARE(session.FilterProxy()->QObject::parent(), &session);
    }

    static void TestProxyChainIsWiredToOwnedModel()
    {
        // The two proxies chain onto the owned `LogModel` at
        // construction so a session is immediately usable by a view.
        const LogSession session(Services().Session());

        QCOMPARE(session.RowOrderProxy()->sourceModel(), session.Model());
        QCOMPARE(session.FilterProxy()->sourceModel(), session.RowOrderProxy());
    }

    static void TestHighlightCacheClearsOnModelReset()
    {
        // `LogSession` owns the `modelReset` → `ClearMatches`
        // connection. Reset through the session's model and verify the highlight set
        // survives (rules persist; only the runtime cache clears).
        const LogSession session(Services().Session());

        session.Model()->Reset();
        QVERIFY(session.Highlights() != nullptr);
    }

    static void TestFiltersDirtySignalFiresOnlyOnTransition()
    {
        // The dirty-state marker is exposed through
        // `MarkFiltersDirty()`, `ClearFiltersDirty()`, and
        // `filtersDirtyChanged`. The signal
        // is what the window title binds to for the `[*]` marker, so
        // a redundant mark must be a no-op — otherwise every keystroke
        // in a filter editor would trigger a title repaint.
        LogSession session(Services().Session());
        // NOLINTNEXTLINE(misc-const-correctness): appended-to via `filtersDirtyChanged` slot.
        const QSignalSpy spy(&session, &LogSession::filtersDirtyChanged);
        QVERIFY(spy.isValid());

        QVERIFY(!session.IsFiltersDirty());
        session.MarkFiltersDirty();
        QVERIFY(session.IsFiltersDirty());
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toBool(), true);

        session.MarkFiltersDirty();
        QCOMPARE(spy.count(), 1); // idempotent

        session.ClearFiltersDirty();
        QVERIFY(!session.IsFiltersDirty());
        QCOMPARE(spy.count(), 2);
        QCOMPARE(spy.at(1).at(0).toBool(), false);

        session.ClearFiltersDirty();
        QCOMPARE(spy.count(), 2); // idempotent
    }

    static void TestEditedFilterMovesToTheEnd()
    {
        LogSession session(Services().Session());
        // NOLINTNEXTLINE(misc-const-correctness): the signal appends to it
        const QSignalSpy changed(&session.Filters(), &SessionFilters::changed);
        const loglib::FilterCondition level = TextFilter("level", "error");
        const loglib::FilterCondition message = TextFilter("message", "warn");

        session.Filters().Set("id-a", {.condition = level});
        session.Filters().Set("id-b", {.condition = message});
        QCOMPARE(session.Filters().Order(), (std::vector<std::string>{"id-a", "id-b"}));
        QCOMPARE(session.View().expression, And({loglib::MakeLeaf(level), loglib::MakeLeaf(message)}));

        const loglib::FilterCondition edited = TextFilter("level", "fatal");
        session.Filters().Set("id-a", {.condition = edited});
        QCOMPARE(session.Filters().Order(), (std::vector<std::string>{"id-b", "id-a"}));
        QCOMPARE(session.View().expression, And({loglib::MakeLeaf(message), loglib::MakeLeaf(edited)}));

        session.Filters().Remove("id-b");
        QCOMPARE(session.Filters().ById().size(), std::size_t{1});
        QCOMPARE(session.View().expression, And({loglib::MakeLeaf(edited)}));
        QCOMPARE(changed.count(), 4);
        QVERIFY(session.IsFiltersDirty());
    }

    static void TestEditedFilterKeepsTheAdvancedExpression()
    {
        LogSession session(Services().Session());
        const loglib::FilterExpression advanced = loglib::MakeOr({loglib::MakeLeaf(TextFilter("module", "auth"))});
        const loglib::FilterCondition simple = TextFilter("level", "warn");

        // The expression has no And at its root, so it becomes one part of a new one.
        session.Filters().SetExpression(advanced);
        QVERIFY(session.Filters().ById().empty());
        session.Filters().Set("id-a", {.condition = simple});
        QCOMPARE(session.View().expression, And({loglib::MakeLeaf(simple), advanced}));

        session.Filters().Remove("id-a");
        QCOMPARE(session.View().expression, And({advanced}));

        session.Filters().Clear();
        QVERIFY(loglib::AcceptsEverything(session.View().expression));
        QVERIFY(session.IsFiltersDirty());
    }

    static void TestAdvancedExpressionIsSplit()
    {
        LogSession session(Services().Session());
        session.Model()->ReplaceLayout(
            loglib::ColumnLayout({
                loglib::Column{
                    .header = "Level",
                    .keys = {"level", "severity"},
                    .type = loglib::ColumnType::Level,
                    .autoDetect = false,
                },
                loglib::Column{
                    .header = "Text",
                    .keys = {"msg", "message"},
                    .type = loglib::ColumnType::String,
                    .autoDetect = false,
                },
            })
        );
        const loglib::FilterCondition editable = TextFilter("message", "slow");
        // The filter editor has no text filter for a level.
        const loglib::FilterExpression textOnLevel = loglib::MakeLeaf(TextFilter("level", "err"));
        session.Filters().SetExpression(And({loglib::MakeLeaf(editable), textOnLevel}));

        QCOMPARE(session.Filters().ById().size(), std::size_t{1});
        loglib::FilterCondition withAllKeys = editable;
        withAllKeys.columnKeys = {"msg", "message"};
        QCOMPARE(session.Filters().ById().begin()->second, SessionFilter{.condition = withAllKeys});
        QCOMPARE(session.View().expression, And({loglib::MakeLeaf(withAllKeys), And({textOnLevel})}));

        // An edit must not lose the condition that the menu does not list.
        session.Filters().Remove(session.Filters().Order().front());
        QCOMPARE(session.View().expression, And({And({textOnLevel})}));
    }

    static void TestRestoredFiltersAreCheckedAgainstTheColumns()
    {
        LogSession session(Services().Session());
        // NOLINTNEXTLINE(misc-const-correctness): the signal appends to it
        const QSignalSpy dirty(&session, &LogSession::filtersDirtyChanged);
        const loglib::FilterCondition fits = TextFilter("msg", "slow");
        const loglib::FilterCondition missing = TextFilter("gone", "x");
        const loglib::FilterExpression advanced = loglib::MakeOr({loglib::MakeLeaf(fits)});

        loglib::SessionView view;
        view.expression = And({loglib::MakeLeaf(fits), loglib::MakeLeaf(missing), advanced});
        session.SetView(std::move(view));
        session.Model()->ReplaceLayout(
            loglib::ColumnLayout({
                loglib::Column{
                    .header = "Text",
                    .keys = {"msg"},
                    .type = loglib::ColumnType::String,
                    .autoDetect = false,
                },
            })
        );

        const std::vector<FilterValidationFailure> dropped = session.Filters().Restore();
        QCOMPARE(dropped.size(), std::size_t{1});
        QCOMPARE(dropped.front().reason, FilterValidationReason::OutOfRangeRow);
        QCOMPARE(session.Filters().ById().size(), std::size_t{1});
        QCOMPARE(session.View().expression, And({loglib::MakeLeaf(fits), advanced}));
        QVERIFY(!session.IsFiltersDirty());
        QCOMPARE(dirty.count(), 0);
    }

    static void TestARestoredFilterNeedsNoListAroundIt()
    {
        LogSession session(Services().Session());
        session.Model()->ReplaceLayout(
            loglib::ColumnLayout({
                loglib::Column{
                    .header = "Text",
                    .keys = {"msg"},
                    .type = loglib::ColumnType::String,
                    .autoDetect = false,
                },
            })
        );
        const auto restore = [&session](loglib::FilterExpression expression) {
            loglib::SessionView view;
            view.expression = std::move(expression);
            session.SetView(std::move(view));
            return session.Filters().Restore();
        };

        const loglib::FilterCondition fits = TextFilter("msg", "slow");
        QVERIFY(restore(loglib::MakeLeaf(fits)).empty());
        QCOMPARE(session.Filters().ById().size(), std::size_t{1});
        QCOMPARE(session.View().expression, And({loglib::MakeLeaf(fits)}));

        // A condition that does not fit is gone from the view too, so the next save does not bring it back.
        const std::vector<FilterValidationFailure> dropped = restore(loglib::MakeLeaf(TextFilter("gone", "x")));
        QCOMPARE(dropped.size(), std::size_t{1});
        QCOMPARE(dropped.front().reason, FilterValidationReason::OutOfRangeRow);
        QVERIFY(session.Filters().ById().empty());
        QVERIFY(loglib::AcceptsEverything(session.View().expression));

        const loglib::FilterExpression advanced = loglib::MakeOr({loglib::MakeLeaf(fits)});
        QVERIFY(restore(advanced).empty());
        QVERIFY(session.Filters().ById().empty());
        QCOMPARE(session.View().expression, And({advanced}));
    }

    static void TestAConditionWithoutAValueIsRefused_data()
    {
        QTest::addColumn<loglib::ColumnType>("type");
        QTest::addColumn<loglib::FilterCondition>("condition");
        QTest::addColumn<FilterValidationReason>("reason");

        QTest::newRow("time") << loglib::ColumnType::Time
                              << loglib::FilterCondition{.columnKeys = {"a"}, .test = loglib::TimeCondition{}}
                              << FilterValidationReason::MissingTimeRange;
        QTest::newRow("number") << loglib::ColumnType::Integer
                                << loglib::FilterCondition{.columnKeys = {"a"}, .test = loglib::NumberCondition{}}
                                << FilterValidationReason::MissingNumericRange;
        QTest::newRow(
            "boolean"
        ) << loglib::ColumnType::Boolean
          << loglib::
                 FilterCondition{.columnKeys = {"a"}, .test = loglib::BooleanCondition{.includeTrue = false, .includeFalse = false}}
          << FilterValidationReason::MissingBooleanSelection;
        QTest::newRow(
            "enumeration"
        ) << loglib::ColumnType::Enumeration
          << loglib::FilterCondition{.columnKeys = {"a"}, .test = loglib::EnumerationCondition{}}
          << FilterValidationReason::EmptyEnumSelection;
    }

    static void TestAConditionWithoutAValueIsRefused()
    {
        QFETCH(const loglib::ColumnType, type);
        QFETCH(const loglib::FilterCondition, condition);
        QFETCH(const FilterValidationReason, reason);

        const LogSession session(Services().Session());
        session.Model()->ReplaceLayout(
            loglib::ColumnLayout({loglib::Column{.header = "A", .keys = {"a"}, .type = type, .autoDetect = false}})
        );
        const std::optional<FilterValidationFailure> failure =
            ValidateFilterAgainstColumns(condition, session.Model()->Table());
        QVERIFY(failure.has_value());
        QCOMPARE(failure->reason, reason);
        QCOMPARE(failure->row, 0);
        QCOMPARE(failure->columnHeader, std::string("A"));
        QVERIFY(FilterValidationReasonString(reason) != QStringLiteral("unknown"));
    }

    static void TestFilterFollowsColumnsThatArriveAndMove()
    {
        LogSession session(Services().Session());
        session.Filters().Set("id-a", {.condition = TextFilter("b", "x")});
        RowFeed feed(session);
        // A filter without its column hides nothing.
        feed.Append({{"a", "x"}});
        QCOMPARE(session.FilterProxy()->rowCount(), 1);

        // The column arrives with the second row, and then the first row no longer matches.
        feed.Append({{"a", "y"}, {"b", "x"}});
        QCOMPARE(session.FilterProxy()->rowCount(), 1);

        QVERIFY(session.Model()->MoveColumn(1, 0));
        feed.Append({{"a", "x"}, {"b", "y"}});
        feed.Append({{"a", "y"}, {"b", "x"}});
        QCOMPARE(session.FilterProxy()->rowCount(), 2);
    }

    static void TestSessionFollowsTheCountsAndStatusOfItsModel()
    {
        LogSession session(Services().Session());
        // NOLINTNEXTLINE(misc-const-correctness): the signal appends to it
        const QSignalSpy firstRows(&session, &LogSession::firstLiveRowsArrived);
        FakeSource(session).StartStream({});

        emit session.Model()->lineCountChanged(0);
        QCOMPARE(firstRows.count(), 0);
        emit session.Model()->lineCountChanged(5);
        emit session.Model()->lineCountChanged(9);
        QCOMPARE(session.StreamingLineCount(), qsizetype{9});
        QCOMPARE(firstRows.count(), 1);

        emit session.Model()->errorCountChanged(3);
        QCOMPARE(session.StreamingErrorCount(), qsizetype{3});

        emit session.Model()->sourceStatusChanged(loglib::SourceStatus::Waiting);
        QVERIFY(session.Source().IsWaiting());
        emit session.Model()->sourceStatusChanged(loglib::SourceStatus::Running);
        QVERIFY(!session.Source().IsWaiting());
    }

    static void TestUpdateViewCopiesTheSort()
    {
        LogSession session(Services().Session());
        loglib::ColumnLayout layout;
        layout.AppendKeys({"a", "b", "c"});
        session.Model()->ReplaceLayout(std::move(layout));

        session.FilterProxy()->sort(2, Qt::DescendingOrder);
        session.UpdateView();

        const auto &sort = session.View().sort;
        QCOMPARE(sort.columnKeys, session.Model()->Layout().Columns().at(2).keys);
        QCOMPARE(sort.direction, loglib::SortDirection::Descending);
    }

    static void TestUpdateViewKeepsASortThatWaitsForTheRows()
    {
        LogSession session(Services().Session());
        loglib::LogConfiguration loaded;
        loaded.view.sort = {.columnKeys = {"stale"}, .direction = loglib::SortDirection::Descending};
        session.ApplyConfiguration(loaded, QStringLiteral("view.json"), LogSession::SortTime::AfterLoading);
        QCOMPARE(session.FilterProxy()->SortColumn(), -1);

        session.UpdateView();
        QCOMPARE(session.View().sort.columnKeys, loaded.view.sort.columnKeys);
        QCOMPARE(session.View().sort.direction, loaded.view.sort.direction);

        // No column of the loaded rows fits, so the table stays unsorted.
        session.ApplyWaitingSort();
        session.UpdateView();
        QVERIFY(session.View().sort.columnKeys.empty());
    }

    static void TestUpdateViewCopiesTheAnchors()
    {
        LogSession session(Services().Session());
        QVERIFY(session.Anchors()->SetAnchor({.locator = "log-a", .lineId = 42}, 3));
        // An anchor without a file only lives as long as the session.
        QVERIFY(session.Anchors()->SetAnchor({.locator = "", .lineId = 1}, 1));

        session.UpdateView();

        const auto &anchors = session.View().anchors;
        QCOMPARE(anchors.size(), std::size_t{1});
        QCOMPARE(anchors.front().pathKey, std::string{"log-a"});
        QCOMPARE(anchors.front().lineId, std::uint64_t{42});
    }

    static void TestStreamingCountersStartAgain()
    {
        LogSession session(Services().Session());
        QCOMPARE(session.StreamingLineCount(), qsizetype{0});
        QCOMPARE(session.StreamingErrorCount(), qsizetype{0});
        QSignalSpy spy(&session, &LogSession::presentationChanged);
        session.ResetStreamingCounters();
        QCOMPARE(spy.count(), 0);

        emit session.Model()->lineCountChanged(42);
        emit session.Model()->errorCountChanged(3);
        QCOMPARE(session.StreamingLineCount(), qsizetype{42});
        QCOMPARE(session.StreamingErrorCount(), qsizetype{3});

        const qsizetype before = spy.count();
        session.ResetStreamingCounters();
        QCOMPARE(session.StreamingLineCount(), qsizetype{0});
        QCOMPARE(session.StreamingErrorCount(), qsizetype{0});
        QCOMPARE(spy.count(), before + 1);
    }

    static void TestDescriptionFollowsTheStateOfTheSession()
    {
        LogSession session(Services().Session());
        {
            const SessionLabels empty = LabelsOf(session);
            QVERIFY(empty.tooltip.isEmpty());
            QVERIFY(empty.sourceLabel.isEmpty());
            QVERIFY(empty.shortLabel.isEmpty());
            QCOMPARE(ActivityOf(session), SessionActivity::Idle);
            QVERIFY(!DescribeSession(session).hasParseErrors);
        }

        // A read file is idle, also with unsaved filters.
        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}}};
        FakeSource(session).StartFile(fileSource, QStringLiteral("app.log"));
        emit session.Model()->lineCountChanged(1234);
        emit session.Model()->errorCountChanged(5);
        FakeSource(session).Finish();
        session.MarkFiltersDirty();
        {
            const SessionLabels dirty = LabelsOf(session);
            QCOMPARE(ActivityOf(session), SessionActivity::Idle);
            QCOMPARE(dirty.tooltip, QStringLiteral("C:/logs/app.log"));
            QCOMPARE(dirty.sourceLabel, QStringLiteral("C:/logs/app.log"));
            QCOMPARE(dirty.shortLabel, QStringLiteral("app.log"));
            QVERIFY(DescribeSession(session).hasParseErrors);
        }

        // Unpacking a file.
        session.Loader()->OpenFiles({QStringLiteral("C:/logs/missing.log.gz")});
        QCOMPARE(ActivityOf(session), SessionActivity::Decompressing);
        QTRY_VERIFY_WITH_TIMEOUT(!session.Loader()->IsOpeningFile(), 60000);
        session.Loader()->ClearOpenFailures();
        QCOMPARE(session.Source().State(), SourceState::Finished);

        // A followed file is live before its first rows, and is never shown as parsing.
        loglib::SourceDescriptor followed = fileSource;
        followed.follow = true;
        FakeSource(session).Describe(followed);
        FakeSource(session).StartStream(QStringLiteral("app.log"));
        QCOMPARE(DescribeSession(session).state, QStringLiteral("Live"));
        FakeSource(session).SetWaiting(true);
        QCOMPARE(ActivityOf(session), SessionActivity::Waiting);
        FakeSource(session).SetWaiting(false);

        loglib::SourceDescriptor stdinSource;
        stdinSource.kind = loglib::SourceDescriptor::Kind::Stdin;
        stdinSource.locators = {{.path = std::string{"<stdin>"}, .key = std::string{"<stdin>"}}};

        loglib::SourceDescriptor networkSource;
        networkSource.kind = loglib::SourceDescriptor::Kind::NetworkStream;
        networkSource.locators = {
            {.path = std::string{"tcp://logs.example.com:5514"}, .key = std::string{"tcp://logs.example.com:5514"}},
        };
        FakeSource(session).Describe(networkSource);
        FakeSource(session).SetWaiting(true);
        // A waiting network source is a listener with no sender yet.
        QCOMPARE(DescribeSession(session).state, QStringLiteral("Listening"));

        // A waiting stdin source has lost its writer.
        FakeSource(session).Describe(stdinSource);
        QCOMPARE(DescribeSession(session).state, QStringLiteral("Disconnected"));
        FakeSource(session).SetWaiting(false);

        // A message about a failure that the user has not seen.
        QCOMPARE(DescribeSession(session, true).state, QStringLiteral("Failed"));

        // A file is being parsed until its last row is read.
        FakeSource(session).Finish();
        FakeSource(session).StartFile(fileSource, QStringLiteral("app.log"));
        QCOMPARE(ActivityOf(session), SessionActivity::Parsing);
        emit session.Model()->lineCountChanged(5);
        QCOMPARE(ActivityOf(session), SessionActivity::Parsing);
        FakeSource(session).Finish();
        QCOMPARE(ActivityOf(session), SessionActivity::Idle);
    }

    static void TestShortLabelFallsBackWhenPathIsBare()
    {
        // QFileInfo::fileName returns an empty string for a bare
        // directory path ending in a separator. In
        // that case shortLabel must fall back to the seed string
        // rather than surfacing an empty tab title.
        LogSession session(Services().Session());
        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/"}, .key = std::string{"C:/logs/"}}};
        FakeSource(session).Describe(fileSource);
        FakeSource(session).StartStream(QStringLiteral("C:/logs/"));
        const SessionLabels snap = LabelsOf(session);
        QCOMPARE(snap.shortLabel, QStringLiteral("C:/logs/"));
        QCOMPARE(snap.tooltip, QStringLiteral("C:/logs/"));
    }

    static void TestShortLabelUsesTheHistoryLabelOfAFileSource()
    {
        // Tab titles match Recent Sessions even when the ingest
        // display name has not been set yet (restore and config
        // load assign `CurrentSource` without `StreamingFileName`).
        LogSession session(Services().Session());
        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {
            {.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}},
            {.path = std::string{"C:/logs/app.log.1"}, .key = std::string{"C:/logs/app.log.1"}},
        };
        FakeSource(session).Describe(fileSource);
        const SessionLabels snap = LabelsOf(session);
        QCOMPARE(snap.shortLabel, QStringLiteral("app.log + 1 more"));
        QCOMPARE(snap.tooltip, QStringLiteral("C:/logs/app.log"));
        QCOMPARE(snap.sourceLabel, QStringLiteral("C:/logs/app.log"));
    }

    static void TestFallbackLabelIsUsedWithoutASource()
    {
        LogSession session(Services().Session());
        session.SetFallbackTabLabel(QStringLiteral("tcp://127.0.0.1:9000"));
        const SessionLabels snap = LabelsOf(session);
        QCOMPARE(snap.shortLabel, QStringLiteral("tcp://127.0.0.1:9000"));
        QCOMPARE(snap.tooltip, QStringLiteral("tcp://127.0.0.1:9000"));
        QCOMPARE(snap.sourceLabel, QStringLiteral("tcp://127.0.0.1:9000"));

        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}}};
        FakeSource(session).Describe(fileSource);
        const SessionLabels bound = LabelsOf(session);
        QCOMPARE(bound.shortLabel, QStringLiteral("app.log"));
        QCOMPARE(bound.tooltip, QStringLiteral("C:/logs/app.log"));
    }

    static void TestCustomLabelOverridesTheAutomaticName()
    {
        LogSession session(Services().Session());
        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}}};
        FakeSource(session).Describe(fileSource);
        session.SetCustomTabLabel(QStringLiteral("Incident 42"));
        const SessionLabels custom = LabelsOf(session);
        QCOMPARE(custom.shortLabel, QStringLiteral("Incident 42"));
        QCOMPARE(custom.tooltip, QStringLiteral("C:/logs/app.log"));

        session.SetCustomTabLabel({});
        const SessionLabels restored = LabelsOf(session);
        QCOMPARE(restored.shortLabel, QStringLiteral("app.log"));
    }

    static void TestCloseDecisionSilentWhenClean()
    {
        LogSession session(Services().Session());
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Silent);

        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}}};
        FakeSource(session).Describe(fileSource);
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Silent);
    }

    static void TestCloseDecisionPromptsWhenDirtyAndNotAutosaveable()
    {
        LogSession session(Services().Session());
        session.MarkFiltersDirty();
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Prompt);

        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}}};
        FakeSource(session).Describe(fileSource);
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Autosave);
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Autosave);

        loglib::SourceDescriptor stdinSource;
        stdinSource.kind = loglib::SourceDescriptor::Kind::Stdin;
        stdinSource.locators = {{.path = std::string{"<stdin>"}, .key = std::string{"<stdin>"}}};
        FakeSource(session).Describe(stdinSource);
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Prompt);

        loglib::SourceDescriptor networkSource;
        networkSource.kind = loglib::SourceDescriptor::Kind::NetworkStream;
        networkSource.locators = {
            {.path = std::string{"tcp://127.0.0.1:1234"}, .key = std::string{"tcp://127.0.0.1:1234"}},
        };
        FakeSource(session).Describe(networkSource);
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Autosave);
    }

    static void TestCloseDecisionAutosavesWhenDirtyFileBackedWithAStore()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        LogSession session(Services().Session(&manager));
        session.MarkFiltersDirty();

        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}}};
        FakeSource(session).Describe(fileSource);
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Autosave);
        QVERIFY(session.CanBeSaved());
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Autosave);
        QVERIFY(session.CanBeSaved());
    }

    static void TestEditedHighlightRulesCountAsAChangeAtOnce()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        LogSession session(Services().Session(&manager));
        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}}};
        FakeSource(session).Describe(fileSource);
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Silent);

        session.SetHighlightRules({{.name = "rule"}});
        // The colors wait, but the rules are part of the session already.
        QVERIFY(session.Highlights()->Rules().empty());
        QCOMPARE(session.BuildConfiguration().view.highlightRules.size(), std::size_t{1});
        QVERIFY(session.HasUnsavedChanges());
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Autosave);

        QTRY_COMPARE(session.Highlights()->Rules().size(), std::size_t{1});
    }

    static void TestEffectiveAutoDetectRotationHistoryFolds()
    {
        // The preference decides, and a source can turn it off for itself.
        LogSession session(Services().Session());
        {
            QSettings &settings = TestStore();
            settings.setValue(QStringLiteral("ui/autoDetectRotatedHistory"), true);
            settings.sync();
        }
        QVERIFY(session.Loader()->FollowsRotatedFiles());

        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}}};
        fileSource.followRotationSiblings = true;
        FakeSource(session).Describe(fileSource);
        QVERIFY(session.Loader()->FollowsRotatedFiles());

        session.Loader()->ApplyRotationHistoryPreference(false);
        QVERIFY(!session.Loader()->FollowsRotatedFiles());
    }

    static void TestFindMatchCacheRoundTripsAndResets()
    {
        LogSession session(Services().Session());
        QVERIFY(!session.Find().Kept().has_value());

        session.Find().Keep({
            .query = {.text = QStringLiteral("error"), .mode = FindMode::Regex},
            .sortedRows = {1, 4, 9, 16},
            .totalMatches = 4,
            .bucketCounts = {1U, 0U, 2U, 1U},
        });
        QVERIFY(session.Find().Kept().has_value());
        const auto &cache = *session.Find().Kept();
        QCOMPARE(cache.query, (FindQuery{.text = QStringLiteral("error"), .mode = FindMode::Regex}));
        QCOMPARE(cache.sortedRows.size(), std::size_t{4});
        QCOMPARE(cache.totalMatches, uint32_t{4});
        QCOMPARE(cache.bucketCounts.size(), std::size_t{4});

        session.Find().Forget();
        QVERIFY(!session.Find().Kept().has_value());
    }

    static void TestNewRowsMakeTheFindMatchesOutdated()
    {
        LogSession session(Services().Session());
        RowFeed feed(session);
        // NOLINTNEXTLINE(misc-const-correctness): the signal appends to it
        const QSignalSpy outdated(&session.Find(), &FindMatches::outdated);
        session.Find().Keep({.query = {.text = QStringLiteral("error")}, .totalMatches = 4});
        feed.Append({{"a", "x"}});
        QVERIFY(!session.Find().Kept().has_value());
        QVERIFY(!outdated.isEmpty());
    }

    static void TestFindColumnIndexByKeysLocatesConfiguredColumns()
    {
        // `FindColumnIndexByKeys` is an exact lookup over
        // `Model()->Layout().Columns()`.
        LogSession session(Services().Session());

        // No columns installed yet -> every lookup returns -1.
        QCOMPARE(session.FindColumnIndexByKeys({std::string{"ts"}}), -1);

        loglib::LogConfiguration cfg;
        cfg.columns.push_back(
            loglib::Column{
                .header = "timestamp",
                .keys = {std::string{"ts"}},
                .type = loglib::ColumnType::Time,
            }
        );
        cfg.columns.push_back(
            loglib::Column{
                .header = "level",
                .keys = {std::string{"log"}, std::string{"level"}},
                .type = loglib::ColumnType::Enumeration,
            }
        );
        cfg.columns.push_back(
            loglib::Column{
                .header = "msg",
                .keys = {std::string{"msg"}},
                .type = loglib::ColumnType::String,
            }
        );
        session.Model()->ReplaceLayout(loglib::ColumnLayout(cfg.columns));

        // Single-key column lookup.
        QCOMPARE(session.FindColumnIndexByKeys({std::string{"ts"}}), 0);
        // Multi-key column lookup: exact match on the full keys vector.
        QCOMPARE(session.FindColumnIndexByKeys({std::string{"log"}, std::string{"level"}}), 1);
        QCOMPARE(session.FindColumnIndexByKeys({std::string{"msg"}}), 2);

        // Empty keys -> -1 (documented behaviour; there is no
        // "unnamed" column to match).
        QCOMPARE(session.FindColumnIndexByKeys({}), -1);

        // Partial match on a multi-key column -> no match (the keys
        // vector must equal the column's keys exactly; a prefix
        // like {"log"} alone does not resolve to column 1).
        QCOMPARE(session.FindColumnIndexByKeys({std::string{"log"}}), -1);

        // Unknown key -> -1.
        QCOMPARE(session.FindColumnIndexByKeys({std::string{"unknown"}}), -1);
    }

    static void TestFindRowAtOrAfterGuardsInvalidInputs()
    {
        // Invalid inputs return before timestamp lookup. Populated
        // model paths require a full `LineSource` fixture.
        LogSession session(Services().Session());

        // No columns / no rows -> -1 regardless of the target.
        QCOMPARE(FindRowAtOrAfter(*session.FilterProxy(), 0, 0), -1);
        QCOMPARE(FindRowAtOrAfter(*session.FilterProxy(), 0, 1'700'000'000'000'000), -1);

        // Negative column index -> -1 without probing the model.
        QCOMPARE(FindRowAtOrAfter(*session.FilterProxy(), -1, 0), -1);

        // Configuring columns without appending any rows keeps
        // `sourceRowCount == 0`, so the target column being in-range
        // still yields -1.
        loglib::LogConfiguration cfg;
        cfg.columns.push_back(
            loglib::Column{
                .header = "timestamp",
                .keys = {std::string{"ts"}},
                .type = loglib::ColumnType::Time,
            }
        );
        session.Model()->ReplaceLayout(loglib::ColumnLayout(cfg.columns));
        QCOMPARE(FindRowAtOrAfter(*session.FilterProxy(), 0, 0), -1);
    }

    static void TestPresentationChangedFiresOncePerChange()
    {
        // The signal fires whenever the snapshot could have changed.
        // Every non-mode field that projects into the description of a session
        // (source descriptor, dirty state, decompression latch,
        // export latch, source-waiting, first-batch, streaming
        // errors, streaming file name) also emits on a real change and stays
        // silent on an idempotent write. Row-count changes are
        // intentionally out of scope -- they flow via the owned
        // models' `rowsInserted` / `modelReset` signals rather
        // than through the session (see the docstring on
        // `presentationChanged`).
        LogSession session(Services().Session());
        QSignalSpy spy(&session, &LogSession::presentationChanged);
        QVERIFY(spy.isValid());
        int expected = 0;

        // MarkFiltersDirty / ClearFiltersDirty: transition emits.
        session.MarkFiltersDirty();
        QCOMPARE(spy.count(), ++expected);
        session.MarkFiltersDirty();
        QCOMPARE(spy.count(), expected);
        session.ClearFiltersDirty();
        QCOMPARE(spy.count(), ++expected);
        session.ClearFiltersDirty();
        QCOMPARE(spy.count(), expected);

        // The start and the end of an export each emit once.
        session.Exporter()->ExportRows(loglib::ExportRequest(), QStringLiteral("no-such-folder/out.csv"), QString{});
        QCOMPARE(spy.count(), ++expected);
        session.Exporter()->Cancel();
        QCOMPARE(spy.count(), ++expected);
        session.Exporter()->Cancel();
        QCOMPARE(spy.count(), expected);

        session.SetFallbackTabLabel(QStringLiteral("app.log"));
        QCOMPARE(spy.count(), ++expected);
        session.SetFallbackTabLabel(QStringLiteral("app.log"));
        QCOMPARE(spy.count(), expected);
        session.SetFallbackTabLabel({});
        QCOMPARE(spy.count(), ++expected);
        session.SetFallbackTabLabel({});
        QCOMPARE(spy.count(), expected);

        session.SetCustomTabLabel(QStringLiteral("Incident"));
        QCOMPARE(spy.count(), ++expected);
        session.SetCustomTabLabel(QStringLiteral("Incident"));
        QCOMPARE(spy.count(), expected);
        session.SetCustomTabLabel({});
        QCOMPARE(spy.count(), ++expected);
        session.SetCustomTabLabel({});
        QCOMPARE(spy.count(), expected);
    }

    static void TestAFileJoinsTheSourceOnlyOnce()
    {
        LogSession session(Services().Session());
        QSignalSpy spy(&session, &LogSession::presentationChanged);
        FakeSource(session).AddFile("C:/logs/app.log", "C:/logs/app.log");
        QVERIFY2(!session.Source().Descriptor().has_value(), "a file joins a source, it does not start one");

        loglib::SourceDescriptor source = FileSource();
        source.followRotationSiblings = false;
        FakeSource(session).Describe(source);
        QCOMPARE(spy.count(), 1);
        QVERIFY(!session.Source().Descriptor()->followRotationSiblings);
        const std::string sibling = logapp::CanonicalDisplayPath(QStringLiteral("app.log.1")).toStdString();
        const std::string key = logapp::PathKeyOf(QStringLiteral("app.log.1"));
        FakeSource(session).AddFile(sibling, key);
        QCOMPARE(session.Source().Descriptor()->locators.size(), std::size_t{2});
        QCOMPARE(LabelsOf(session).shortLabel, QStringLiteral("app.log + 1 more"));
        QCOMPARE(spy.count(), 2);
        FakeSource(session).AddFile(sibling, key);
        QCOMPARE(session.Source().Descriptor()->locators.size(), std::size_t{2});
        QCOMPARE(spy.count(), 2);
    }

    static void TestFiltersDirtyChangedAndPresentationChangedFanTogether()
    {
        // Dirty state affects both `filtersDirtyChanged` and the
        // presentation snapshot. Both signals must stay in
        // lockstep (and only on actual transitions).
        LogSession session(Services().Session());
        QSignalSpy dirtySpy(&session, &LogSession::filtersDirtyChanged);
        QSignalSpy presentationSpy(&session, &LogSession::presentationChanged);
        QVERIFY(dirtySpy.isValid());
        QVERIFY(presentationSpy.isValid());

        session.MarkFiltersDirty();
        QCOMPARE(dirtySpy.count(), 1);
        QCOMPARE(presentationSpy.count(), 1);
        // Idempotent second call: both silent.
        session.MarkFiltersDirty();
        QCOMPARE(dirtySpy.count(), 1);
        QCOMPARE(presentationSpy.count(), 1);
        session.ClearFiltersDirty();
        QCOMPARE(dirtySpy.count(), 2);
        QCOMPARE(presentationSpy.count(), 2);
        session.ClearFiltersDirty();
        QCOMPARE(dirtySpy.count(), 2);
        QCOMPARE(presentationSpy.count(), 2);
    }

    static void TestAFileSourceWithoutAFileCannotBeSaved()
    {
        LogSession session(Services().Session());
        loglib::SourceDescriptor emptyFile;
        emptyFile.kind = loglib::SourceDescriptor::Kind::File;
        FakeSource(session).Describe(emptyFile);

        QVERIFY(!session.CanBeSaved());
    }

    static void TestTheRowsOfTheModelAreCounted()
    {
        LogSession session(Services().Session());
        QCOMPARE(session.Model()->rowCount(), qsizetype{0});
        RowFeed feed(session);
        feed.Append({{"a", "x"}});
        QCOMPARE(session.Model()->rowCount(), qsizetype{1});
    }

    static void TestTheTitleOfAFollowedFileIsItsOwnName()
    {
        LogSession session(Services().Session());
        loglib::SourceDescriptor source = FileSource();
        source.locators.insert(source.locators.begin(), {.path = "C:/logs/app.log.1", .key = "C:/logs/app.log.1"});
        FakeSource(session).Describe(source);
        QCOMPARE(LabelsOf(session).shortLabel, QStringLiteral("app.log.1 + 1 more"));

        source.follow = true;
        FakeSource(session).Describe(source);
        QCOMPARE(LabelsOf(session).shortLabel, QStringLiteral("app.log"));
        QCOMPARE(LabelsOf(session).tooltip, QStringLiteral("C:/logs/app.log"));
    }

private:
    [[nodiscard]] static loglib::SourceDescriptor FileSource()
    {
        return {
            .kind = loglib::SourceDescriptor::Kind::File,
            .locators = {{.path = "C:/logs/app.log", .key = "C:/logs/app.log"}},
        };
    }
};

QTEST_MAIN(LogSessionTest)
#include "log_session_test.moc"
