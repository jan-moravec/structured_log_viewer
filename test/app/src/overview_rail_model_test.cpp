#include "models/anchor_manager.hpp"
#include "models/find_matcher.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "overview_rail_helpers.hpp"
#include "row_rules.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "support/time_zones.hpp"
#include "test_services.hpp"
#include "views/find_record_widget.hpp"
#include "views/log_session_view.hpp"
#include "views/overview_rail_widget.hpp"

#include <loglib/core/log_level.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/query/time_histogram.hpp>

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QFile>
#include <QImage>
#include <QItemSelectionModel>
#include <QMetaObject>
#include <QModelIndex>
#include <QPainter>
#include <QRect>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
#include <QVariant>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class OverviewRailModelTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QVERIFY2(logapp::InitializeTimeZones(), "Failed to initialise timezone database; see qCritical above.");
        // Route every QSettings / QStandardPaths lookup this
        // suite makes to a throw-away location. Prevents the
        // MainWindow toggle test from writing real registry keys
        // on Windows, and pins the test's org / app name so slot
        // ordering can't leak state between tests.
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("StructuredLogViewerTest"));
        QCoreApplication::setApplicationName(QStringLiteral("OverviewRailModelTest"));
    }

    static void init()
    {
        ResetServices();
    }

    /// Empty model + no anchors -> zero row count, no anchor
    /// ticks. Confirms `Rebuild()` doesn't populate spurious
    /// buckets when there's nothing to bucket.
    static void TestEmptyModelHasNoBuckets()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(32);
        QCOMPARE(rail.BucketCount(), static_cast<std::size_t>(32));
        QCOMPARE(rail.ProxyRowCount(), 0);
        QVERIFY(!rail.HasAnchorTicks());
        QVERIFY(!rail.HasMatchTicks());
        for (const auto &bucket : rail.Buckets())
        {
            QCOMPARE(bucket.levels.Total(), static_cast<std::uint32_t>(0));
            QCOMPARE(bucket.matchCount, static_cast<std::uint32_t>(0));
            QVERIFY(bucket.anchorSlots.none());
        }
    }

    /**
     * After streaming 40 rows the rail has as many rows as the proxy, and its buckets hold all of them. At least one
     * bucket has a level, so a count that takes every row for Unknown is caught.
     */
    static void TestBucketsPopulateFromStream()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        constexpr std::size_t BUCKET_COUNT = 40;
        rail.SetBucketCount(BUCKET_COUNT);

        constexpr int ROWS = 40;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);

        QCOMPARE(rail.ProxyRowCount(), ROWS);
        std::uint32_t total = 0;
        int nonUnknownBuckets = 0;
        for (const auto &bucket : rail.Buckets())
        {
            total += bucket.levels.Total();
            if (bucket.levels.Total() > 0)
            {
                const loglib::LogLevel dom = rail.DominantLevel(&bucket - rail.Buckets().data());
                if (dom != loglib::LogLevel::Unknown)
                {
                    ++nonUnknownBuckets;
                }
            }
        }
        QCOMPARE(total, static_cast<std::uint32_t>(ROWS));
        QVERIFY2(nonUnknownBuckets > 0, "every bucket resolved to Unknown -- level lookup is broken");
    }

    /**
     * A row mapped by arithmetic must be the row that the walk through the proxies gives, or the rail and the sorts are
     * wrong.
     */
    static void TestRailFollowsRowOrderFilterAndSort()
    {
        LogModel model(Services().theme);
        RowOrderProxyModel rowOrder(model);
        LogFilterModel filter(rowOrder);
        OverviewRailModel rail(&filter, &model, /*anchors=*/nullptr);
        constexpr std::size_t BUCKET_COUNT = 7;
        rail.SetBucketCount(BUCKET_COUNT);
        const RailFixture fixture(50);
        StreamJsonPathInto(model, fixture.Path());

        rail.RebuildNow();
        const int levelColumn = model.LevelColumnInfo().Index();
        QVERIFY(levelColumn >= 0);

        const auto checkAgainstProxyWalk = [&](int expectedRows) {
            QCOMPARE(filter.rowCount(), expectedRows);
            const std::vector<std::size_t> logRows = filter.LogRowsInDisplayOrder();
            QCOMPARE(logRows.size(), static_cast<std::size_t>(expectedRows));
            std::vector<loglib::LevelBucket> expected(BUCKET_COUNT);
            for (int row = 0; row < expectedRows; ++row)
            {
                QModelIndex index = filter.mapToSource(filter.index(row, 0));
                index = rowOrder.mapToSource(index);
                QCOMPARE(static_cast<int>(logRows[static_cast<std::size_t>(row)]), index.row());
                const auto level =
                    model.Table()
                        .LevelAt(static_cast<std::size_t>(index.row()), static_cast<std::size_t>(levelColumn))
                        .value_or(loglib::LogLevel::Unknown);
                const std::size_t bucket = static_cast<std::size_t>(row) * BUCKET_COUNT / logRows.size();
                ++expected[bucket].counts[static_cast<std::size_t>(level)];
            }
            rail.RebuildNow();
            for (std::size_t bucket = 0; bucket < BUCKET_COUNT; ++bucket)
            {
                QVERIFY(rail.Buckets()[bucket].levels.counts == expected[bucket].counts);
            }
        };

        checkAgainstProxyWalk(50);
        rowOrder.SetReversed(true);
        checkAgainstProxyWalk(50);
        QCOMPARE(filter.LogRowsInDisplayOrder().front(), std::size_t{49});

        // Two of the four levels stay: info and error, which are every second row.
        std::vector<loglib::RowPredicate> rules;
        rules.emplace_back(
            std::in_place_type<loglib::TextRowPredicate>,
            static_cast<std::size_t>(levelColumn),
            [](std::string_view text) { return text == "info" || text == "error"; }
        );
        SetFilterRules(filter, std::move(rules));
        checkAgainstProxyWalk(25);
        filter.sort(levelColumn, Qt::DescendingOrder);
        checkAgainstProxyWalk(25);
        rowOrder.SetReversed(false);
        checkAgainstProxyWalk(25);
    }

    /// `SetMatchProxyRows` folds match ticks into the bucket
    /// vector and flips `HasMatchTicks`. Rows outside the proxy
    /// range are silently ignored (protects the drag scrub from
    /// stale cached rows).
    static void TestMatchRowsFoldIntoBuckets()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);
        QCOMPARE(rail.ProxyRowCount(), ROWS);

        QVERIFY(!rail.HasMatchTicks());
        // Rows 5, 10, 15, plus out-of-range 999 (must be dropped
        // silently) and negative -1 (also dropped).
        const QSignalSpy matchSpy(&rail, &OverviewRailModel::matchesChanged);
        rail.SetMatchProxyRows({-1, 5, 10, 15, 999});
        QVERIFY(rail.HasMatchTicks());
        QCOMPARE(matchSpy.count(), 1);

        std::uint32_t totalMatches = 0;
        for (const auto &bucket : rail.Buckets())
        {
            totalMatches += bucket.matchCount;
        }
        QCOMPARE(totalMatches, static_cast<std::uint32_t>(3));

        // Clearing drops ticks.
        rail.SetMatchProxyRows({});
        QVERIFY(!rail.HasMatchTicks());

        // `HasMatchTicks` reflects the *bucketed* count, not the
        // raw list. A caller pushing only out-of-range rows (all
        // silently dropped by the folder) must NOT see ticks.
        rail.SetMatchProxyRows({-1, 999, -5, 42});
        QVERIFY2(!rail.HasMatchTicks(), "all-out-of-range match rows must fold to zero ticks");
    }

    /// `SetMatchProxyRows` is the find-bar hot path — every
    /// keystroke calls it, so it must NOT walk the whole proxy
    /// to re-fill level counts / anchor bits. Pin the invariant
    /// by capturing per-bucket level counts, calling
    /// `SetMatchProxyRows`, and asserting the level counts are
    /// bit-for-bit unchanged (only `matchCount` moved).
    static void TestSetMatchProxyRowsLeavesLevelCountsUntouched()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);
        QCOMPARE(rail.ProxyRowCount(), ROWS);

        std::vector<loglib::LevelBucket> baseline;
        baseline.reserve(rail.BucketCount());
        for (const auto &bucket : rail.Buckets())
        {
            baseline.push_back(bucket.levels);
        }

        rail.SetMatchProxyRows({2, 7, 11});

        std::size_t i = 0;
        for (const auto &bucket : rail.Buckets())
        {
            QCOMPARE(bucket.levels.counts, baseline[i].counts);
            ++i;
        }
    }

    /// `Rebuild()` is coalesced through a 50 ms timer, so a
    /// burst of proxy signals must collapse to a single
    /// `bucketsChanged` emission (and a single walk of the
    /// row set). Without the coalesce, `LogFilterModel`'s
    /// per-row `rowsInserted` volley under an active sort would
    /// pay `O(rowCount)` per row.
    static void TestRebuildIsCoalesced()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(16);

        constexpr int ROWS = 16;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);

        // Fire many rebuild requests inside one quiet window.
        // A single timeout should suffice for all of them.
        QSignalSpy spy(&rail, &OverviewRailModel::bucketsChanged);
        for (int i = 0; i < 10; ++i)
        {
            rail.Rebuild();
        }
        QVERIFY(spy.wait(60000));
        QCOMPARE_LE(spy.count(), 1);
    }

    /// `SetBucketCount(0)` -- the mechanism
    /// `LogSessionView::SetOverviewRailVisible(false)` uses to stop
    /// paying rebuild cost while the rail is hidden -- must make
    /// subsequent proxy signals cheap. Assert `BucketCount()` is
    /// zero after the drop; the `RebuildInternal` short-circuit
    /// on `mBuckets.empty()` is what makes the hidden state free.
    static void TestSetBucketCountZeroDropsBuckets()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(32);
        QCOMPARE(rail.BucketCount(), static_cast<std::size_t>(32));

        rail.SetBucketCount(0);
        QCOMPARE(rail.BucketCount(), static_cast<std::size_t>(0));
        QVERIFY(rail.Buckets().empty());
    }

    /// `ProxyRowForYPixel` maps rail Y linearly onto proxy rows,
    /// bypassing the bucket step. A click near the top of a
    /// bucket-spanning range must resolve to a lower row than a
    /// click near the bottom of the same range (klogg-style
    /// sub-bucket precision so scrubbing feels smooth).
    static void TestProxyRowForYPixelSubBucketPrecision()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        // Deliberately fewer buckets than rows so each bucket
        // spans several rows -- the sub-bucket mapping is only
        // observable under that ratio.
        rail.SetBucketCount(10);

        constexpr int ROWS = 100;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);

        // Bucket 0 spans rows [0, 10). Y=0 should land row 0,
        // Y=9 should land row >= 4 (a bucket-first mapping would
        // return 0 for both).
        QCOMPARE(rail.ProxyRowForYPixel(0, 100), 0);
        const int nearBucketBottom = rail.ProxyRowForYPixel(9, 100);
        QVERIFY2(nearBucketBottom >= 4, "sub-bucket precision must move within a single bucket");
    }

    /// Adding an anchor via `AnchorManager` flows into the
    /// rail's bit set and flips `HasAnchorTicks`. Reset drops
    /// the ticks and lowers the flag.
    static void TestAnchorTicksFollowAnchorManager()
    {
        AnchorManager anchors;
        // Model must be wired to the anchor manager so
        // `AnchorSlotForRow` resolves the slot the rail reads.
        LogModel model(Services().theme, /*parent=*/nullptr, &anchors);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, &anchors);
        rail.SetBucketCount(16);

        constexpr int ROWS = 16;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);

        QVERIFY(!rail.HasAnchorTicks());
        // Anchor row 8; the source model's canonical locator is
        // the temp file path. The proxy chain preserves row 8 as
        // proxy row 8 (no sort / filter installed).
        const auto keyOpt = model.Anchors().KeyOf(8);
        QVERIFY2(keyOpt.has_value(), "row 8 must have an anchor key after streaming");
        if (!keyOpt.has_value())
        {
            return;
        }
        // Anchor mutations flow through `Rebuild()`, which is
        // coalesced through the 50 ms rebuild timer. Waiting on
        // the signal spy synchronises the test against the timer
        // without hard-coding a sleep.
        QSignalSpy anchorSpy(&rail, &OverviewRailModel::anchorBucketsChanged);
        anchors.SetAnchor(*keyOpt, 3);
        QVERIFY2(anchorSpy.wait(60000), "anchor rebuild must emit anchorBucketsChanged within the timeout");
        QVERIFY(rail.HasAnchorTicks());

        anchors.ClearAll();
        QVERIFY2(anchorSpy.wait(60000), "anchor clear must emit anchorBucketsChanged within the timeout");
        QVERIFY(!rail.HasAnchorTicks());
    }

    /// `ProxyRowForYPixel` maps rail Y linearly onto proxy rows,
    /// clamped into `[0, rowCount)`, and `FirstProxyRowInBucket`
    /// inverts the mapping consistently.
    static void TestProxyRowForYPixelClampsAndInverts()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(100);

        constexpr int ROWS = 100;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);

        // Top of the rail resolves to row 0.
        QCOMPARE(rail.ProxyRowForYPixel(0, 100), 0);
        // Middle resolves to row ~50.
        const int mid = rail.ProxyRowForYPixel(50, 100);
        QVERIFY2(mid >= 40 && mid <= 60, "midpoint Y must land near the middle row");
        // Overshoot clamps into the row range.
        QCOMPARE(rail.ProxyRowForYPixel(1000, 100), ROWS - 1);

        // Round trip through FirstProxyRowInBucket for bucket 0
        // should return row 0.
        QCOMPARE(rail.FirstProxyRowInBucket(0), 0);
        // The last bucket must resolve to a row <= last proxy row.
        const int lastFirst = rail.FirstProxyRowInBucket(rail.BucketCount() - 1);
        QVERIFY(lastFirst >= 0);
        QVERIFY(lastFirst < ROWS);
    }

    /// Toggling the rail off (`SetBucketCount(0)`) drops the
    /// bucket vector but preserves the cached match rows.
    /// Toggling back on (`SetBucketCount(H)`) folds the cached
    /// ticks into fresh buckets so the widget doesn't paint a
    /// blank match band. Pins the "hide, keep find results,
    /// reveal, ticks restored" cycle used by
    /// `LogSessionView::SetOverviewRailVisible`.
    static void TestHideAndShowRestoresMatchTicks()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);
        QCOMPARE(rail.ProxyRowCount(), ROWS);

        rail.SetMatchProxyRows({4, 9, 14});
        QVERIFY(rail.HasMatchTicks());

        // Hide: bucket vector drops, `HasMatchTicks` -> false
        // (bucketed count is zero because there are no buckets
        // to fold into), but the raw match list is retained.
        rail.SetBucketCount(0);
        QCOMPARE(rail.BucketCount(), static_cast<std::size_t>(0));
        QVERIFY2(!rail.HasMatchTicks(), "hidden rail must report no match ticks");

        // Reveal: `SetBucketCount(H)` reallocates buckets,
        // `RebuildInternal` folds the retained match list into
        // them, and `HasMatchTicks` flips back on without the
        // caller re-pushing the list.
        rail.SetBucketCount(20);
        QVERIFY2(rail.HasMatchTicks(), "revealed rail must restore the cached match ticks");
        std::uint32_t totalMatches = 0;
        for (const auto &bucket : rail.Buckets())
        {
            totalMatches += bucket.matchCount;
        }
        QCOMPARE(totalMatches, static_cast<std::uint32_t>(3));
    }

    /// Installing a filter on the outer proxy fires
    /// `layoutChanged`, which the rail wires to `Rebuild`.
    /// Assert we get a `bucketsChanged` emit within the
    /// coalesce window (pins the wiring path that
    /// `TestRebuildIsCoalesced` doesn't exercise).
    static void TestLayoutChangedTriggersRebuild()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(16);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);
        QCOMPARE(rail.ProxyRowCount(), ROWS);

        // Install a callback filter on column 0 that drops
        // every other source row. The rules change fires
        // `layoutChanged` on `LogFilterModel`, which the rail
        // wires to `Rebuild` -> coalesce timer.
        QSignalSpy spy(&rail, &OverviewRailModel::bucketsChanged);
        QVERIFY(spy.isValid());
        std::vector<loglib::RowPredicate> rules;
        rules.emplace_back(
            std::in_place_type<loglib::TextRowPredicate>,
            /*columnIndex=*/static_cast<std::size_t>(0),
            /*match=*/
            [callCount = std::make_shared<std::size_t>(0)](std::string_view) mutable {
                return ((*callCount)++ % 2) == 0;
            }
        );
        SetFilterRules(*chain.filter, std::move(rules));

        QVERIFY2(spy.wait(60000), "layoutChanged must trigger a rebuild via the coalesce timer");
        QVERIFY2(rail.ProxyRowCount() < ROWS, "filter must reduce the proxy row count");
    }

    /// Duplicate entries in the match-rows list must not
    /// double-count into their bucket. Pins the `sort + unique`
    /// normalisation in `SetMatchProxyRows`.
    static void TestSetMatchProxyRowsDedupsDuplicates()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);

        // Same three unique rows, plus assorted duplicates and
        // out-of-order entries.
        rail.SetMatchProxyRows({5, 10, 5, 15, 10, 5, 15, 15});
        QVERIFY(rail.HasMatchTicks());
        std::uint32_t total = 0;
        for (const auto &bucket : rail.Buckets())
        {
            total += bucket.matchCount;
        }
        QCOMPARE(total, static_cast<std::uint32_t>(3));
    }

    /// `enumColumnsChanged(Grew, ...)` never moves the level
    /// column (only `Promoted` / `Demoted` do), so it must not
    /// schedule a rebuild. Regression against a wide-log parse
    /// paying `O(nColumns)` scans on every dictionary grow.
    static void TestEnumGrewDoesNotTriggerRebuild()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(16);

        constexpr int ROWS = 16;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);

        const QSignalSpy spy(&rail, &OverviewRailModel::bucketsChanged);
        QVERIFY(spy.isValid());
        // Fire a synthetic `Grew` on the level column (the
        // wide-log worst case). The rail's connect explicitly
        // short-circuits `Grew` so the coalesce timer must not
        // arm.
        emit model.enumColumnsChanged(EnumColumnsChangeReason::Grew, /*columnIndex=*/0);

        // Wait > coalesce interval to be sure we didn't
        // just miss a scheduled emit. 200 ms is well past the
        // 50 ms timer plus event-loop slack.
        QTest::qWait(200);
        QCOMPARE_LE(spy.count(), 0);
    }

    /// `SetMatchBucketCounts` installs pre-bucketed match counts
    /// directly, without going through the raw-row fold path.
    /// This is the API `MainWindow::UpdateFindMatchCount` uses to
    /// feed the rail unbiased ticks when a broad needle would
    /// otherwise fill an O(matches) row vector on the GUI thread.
    static void TestSetMatchBucketCountsBasic()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);
        QCOMPARE(rail.ProxyRowCount(), ROWS);
        QVERIFY(!rail.HasMatchTicks());

        std::vector<uint32_t> counts(20, uint32_t{0});
        counts[3] = 7;
        counts[19] = 42;

        const QSignalSpy matchSpy(&rail, &OverviewRailModel::matchesChanged);
        rail.SetMatchBucketCounts(counts, /*totalMatches=*/49);
        QCOMPARE(matchSpy.count(), 1);
        QVERIFY(rail.HasMatchTicks());

        std::size_t i = 0;
        for (const auto &bucket : rail.Buckets())
        {
            QCOMPARE(bucket.matchCount, counts[i]);
            ++i;
        }

        // Zeroing every bucket flips `HasMatchTicks` back off,
        // matching the row-list path.
        rail.SetMatchBucketCounts(std::vector<uint32_t>(20, uint32_t{0}), /*totalMatches=*/0);
        QVERIFY(!rail.HasMatchTicks());
    }

    /// `SetMatchBucketCounts` must leave the level counts and
    /// anchor bits untouched; only the tick counters move.
    /// Mirrors `TestSetMatchProxyRowsLeavesLevelCountsUntouched`
    /// for the bucketed API so future refactors can't silently
    /// tie a match-set push to a full rebuild.
    static void TestSetMatchBucketCountsLeavesLevelCountsUntouched()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);
        QCOMPARE(rail.ProxyRowCount(), ROWS);

        std::vector<loglib::LevelBucket> baseline;
        baseline.reserve(rail.BucketCount());
        for (const auto &bucket : rail.Buckets())
        {
            baseline.push_back(bucket.levels);
        }

        std::vector<uint32_t> counts(20, uint32_t{0});
        counts[5] = 3;
        counts[10] = 5;
        rail.SetMatchBucketCounts(counts, /*totalMatches=*/8);

        std::size_t i = 0;
        for (const auto &bucket : rail.Buckets())
        {
            QCOMPARE(bucket.levels.counts, baseline[i].counts);
            ++i;
        }
    }

    /// Size mismatch (mid-resize race, or a caller with stale
    /// bucket-count info) must be dropped silently so a half-
    /// applied vector cannot leak into the rail. Pins the
    /// defensive size check on `SetMatchBucketCounts`.
    static void TestSetMatchBucketCountsSizeMismatchDropsSilently()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);
        QCOMPARE(rail.ProxyRowCount(), ROWS);

        // Prime the rail with a known set of ticks so we can
        // prove the mismatched call didn't overwrite them.
        rail.SetMatchProxyRows({5, 10, 15});
        QVERIFY(rail.HasMatchTicks());
        const uint32_t baselineTotal = [&]() {
            uint32_t sum = 0;
            for (const auto &bucket : rail.Buckets())
            {
                sum += bucket.matchCount;
            }
            return sum;
        }();
        QCOMPARE(baselineTotal, static_cast<uint32_t>(3));

        const QSignalSpy matchSpy(&rail, &OverviewRailModel::matchesChanged);
        // Off-by-one on the vector size: rail has 20 buckets.
        rail.SetMatchBucketCounts(std::vector<uint32_t>(19, uint32_t{7}), /*totalMatches=*/133);
        QCOMPARE(matchSpy.count(), 0);

        // Original tick totals must survive the rejected push.
        uint32_t survivedTotal = 0;
        for (const auto &bucket : rail.Buckets())
        {
            survivedTotal += bucket.matchCount;
        }
        QCOMPARE(survivedTotal, baselineTotal);
    }

    /// After `SetMatchBucketCounts` the raw-rows vector must be
    /// cleared *and* the durable bucket counts retained, so a
    /// follow-up full rebuild (anchor edit, coalesced proxy
    /// change, hide→show at the same H) re-applies the same
    /// ticks without double-folding a stale row list on top.
    static void TestSetMatchBucketCountsClearsRawRowsSoRebuildDoesNotDoubleFold()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);

        // Seed the raw-rows path so `mMatchProxyRows` is
        // non-empty going in.
        rail.SetMatchProxyRows({2, 4, 6, 8});
        QCOMPARE(rail.HasMatchTicks(), true);

        // Now overwrite via the bucketed API. The buckets should
        // reflect the new counts exactly, not "new counts + old
        // row-list fold".
        std::vector<uint32_t> counts(20, uint32_t{0});
        counts[10] = 1;
        rail.SetMatchBucketCounts(counts, /*totalMatches=*/1);

        // Force a synchronous full rebuild. Durable bucket counts
        // must survive (same H); the cleared raw-rows list must
        // not resurrect the earlier {2,4,6,8} fold on top.
        rail.RebuildNow();
        uint32_t afterRebuild = 0;
        for (const auto &bucket : rail.Buckets())
        {
            afterRebuild += bucket.matchCount;
        }
        QCOMPARE(afterRebuild, static_cast<uint32_t>(1));
        QCOMPARE(rail.Buckets()[10].matchCount, static_cast<uint32_t>(1));
        QVERIFY(rail.HasMatchTicks());
    }

    /// Bucket-counts path mirrors `TestHideAndShowRestoresMatchTicks`:
    /// `SetBucketCount(0)` drops the live vector but keeps durable
    /// counts, and `SetBucketCount(H)` re-applies them without the
    /// caller re-pushing.
    static void TestSetMatchBucketCountsSurviveHideAndShow()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);

        std::vector<uint32_t> counts(20, uint32_t{0});
        counts[3] = 5;
        counts[17] = 2;
        rail.SetMatchBucketCounts(counts, /*totalMatches=*/7);
        QVERIFY(rail.HasMatchTicks());

        rail.SetBucketCount(0);
        QVERIFY2(!rail.HasMatchTicks(), "hidden rail must report no match ticks");

        rail.SetBucketCount(20);
        QVERIFY2(rail.HasMatchTicks(), "revealed rail must restore durable bucket counts");
        QCOMPARE(rail.Buckets()[3].matchCount, static_cast<uint32_t>(5));
        QCOMPARE(rail.Buckets()[17].matchCount, static_cast<uint32_t>(2));
        uint32_t total = 0;
        for (const auto &bucket : rail.Buckets())
        {
            total += bucket.matchCount;
        }
        QCOMPARE(total, static_cast<uint32_t>(7));
    }

    /// Changing H invalidates durable bucket counts (size mismatch).
    /// Rebuild must not invent ticks; the caller (MainWindow) is
    /// responsible for rescanning against the new bucket count.
    static void TestSetMatchBucketCountsDroppedOnBucketCountChange()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);

        std::vector<uint32_t> counts(20, uint32_t{0});
        counts[5] = 4;
        rail.SetMatchBucketCounts(counts, /*totalMatches=*/4);
        QVERIFY(rail.HasMatchTicks());

        rail.SetBucketCount(30);
        QVERIFY2(!rail.HasMatchTicks(), "H change must drop size-mismatched durable counts");
    }

    /// Regression for the "stale proxy row count misplaces ticks"
    /// bug. `RefreshMatchTicks` / `FoldMatchTicksIntoBuckets` use
    /// `mProxyRowCount`, which was only written inside the
    /// coalesced `RebuildInternal`. A `SetMatchProxyRows` call
    /// scheduled between a filter/insert layout change and the
    /// next rebuild would fold rows referenced to the live row
    /// count against a stale denominator, dropping hits (when
    /// the proxy grew) or misplacing them into the last bucket
    /// (either direction).
    ///
    /// The fix: `SetMatchProxyRows` refreshes `mProxyRowCount`
    /// from the live proxy at entry, so the fold uses the same
    /// denominator the caller scanned against.
    ///
    /// We drive the divergence with a filter install: it fires
    /// `layoutChanged` on `LogFilterModel`, which the rail wires
    /// to `Rebuild` -> `ScheduleRebuild` (50 ms coalesce timer).
    /// Between `SetFilterRules` returning and the timer firing,
    /// no event-loop iteration happens in this test, so the
    /// cached `mProxyRowCount` is guaranteed to be stale when
    /// we call `SetMatchProxyRows` on the next line.
    static void TestSetMatchProxyRowsRefreshesRowCountAfterProxyChurn()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 40;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);
        QCOMPARE(rail.ProxyRowCount(), ROWS);

        // Keep even-numbered `body` values (`msg 0`, `msg 2`, …).
        // A call-count predicate is not row-stable: extra
        // `MatchesRow` evaluations change which rows survive.
        int bodyCol = -1;
        for (int c = 0; c < model.columnCount(); ++c)
        {
            if (model.headerData(c, Qt::Horizontal).toString() == QLatin1String("body"))
            {
                bodyCol = c;
                break;
            }
        }
        QVERIFY2(bodyCol >= 0, "fixture must expose a body column");

        std::vector<loglib::RowPredicate> rules;
        rules.emplace_back(
            std::in_place_type<loglib::TextRowPredicate>,
            static_cast<std::size_t>(bodyCol),
            [](std::string_view value) {
                if (value.empty())
                {
                    return false;
                }
                const char last = value.back();
                return last >= '0' && last <= '9' && ((last - '0') % 2) == 0;
            }
        );
        SetFilterRules(*chain.filter, std::move(rules));
        const int liveRowCount = chain.filter->rowCount();
        QVERIFY2(liveRowCount > 0 && liveRowCount < ROWS, "filter must reduce the proxy row count");

        // `SetMatchProxyRows` refreshes `mProxyRowCount` so the
        // last surviving row folds against the filtered count,
        // not the pre-filter cache of 40.
        rail.SetMatchProxyRows({liveRowCount - 1});
        QCOMPARE(rail.ProxyRowCount(), liveRowCount);
        QVERIFY(rail.HasMatchTicks());

        uint32_t totalTicks = 0;
        std::size_t highestBucketWithTick = 0;
        for (std::size_t i = 0; i < rail.BucketCount(); ++i)
        {
            const uint32_t c = rail.Buckets()[i].matchCount;
            totalTicks += c;
            if (c > 0)
            {
                highestBucketWithTick = i;
            }
        }
        QCOMPARE(totalTicks, static_cast<uint32_t>(1));
        const std::size_t expectedBucket =
            (static_cast<std::size_t>(liveRowCount - 1) * rail.BucketCount()) / static_cast<std::size_t>(liveRowCount);
        QCOMPARE(highestBucketWithTick, expectedBucket);
    }

    /// Companion regression for the bucketed API: same stale-
    /// denominator failure mode, checked through
    /// `SetMatchBucketCounts` (which is what `MainWindow`
    /// actually calls under the fix).
    static void TestSetMatchBucketCountsRefreshesRowCountAfterProxyChurn()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, /*anchors=*/nullptr);
        rail.SetBucketCount(20);

        constexpr int ROWS = 40;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(rail);
        QCOMPARE(rail.ProxyRowCount(), ROWS);

        std::vector<loglib::RowPredicate> rules;
        rules.emplace_back(
            std::in_place_type<loglib::TextRowPredicate>,
            static_cast<std::size_t>(0),
            [callCount = std::make_shared<std::size_t>(0)](std::string_view) mutable {
                return ((*callCount)++ % 2) == 0;
            }
        );
        SetFilterRules(*chain.filter, std::move(rules));
        const int liveRowCount = chain.filter->rowCount();
        QVERIFY2(liveRowCount > 0 && liveRowCount < ROWS, "filter must reduce the proxy row count");

        std::vector<uint32_t> counts(rail.BucketCount(), uint32_t{0});
        counts[rail.BucketCount() - 1] = 3;
        rail.SetMatchBucketCounts(counts, /*totalMatches=*/3);

        // The row count must refresh independently of the raw-
        // rows path: `SetMatchBucketCounts` has its own
        // `mProxyRowCount = mProxyModel->rowCount()` assignment
        // so downstream `HasMatchTicks` / `BucketForProxyRow`
        // math sees the current denominator.
        QCOMPARE(rail.ProxyRowCount(), liveRowCount);
        QVERIFY(rail.HasMatchTicks());
    }

    /// `LogFilterModel::ForEachMatchingRow` walks every matching
    /// row without allocating a `QList<QModelIndex>`, which is
    /// how `MainWindow::UpdateFindMatchCount` avoids the memory
    /// spike on a broad needle. Pin the contract: the callback
    /// fires once per matching row, in ascending order, and
    /// returning `false` stops the walk mid-stream. Removing the
    /// hard 10 000-hit cap on the sorted-rows cache is only safe
    /// if callers can accumulate counters cheaply without the
    /// intermediate list.
    static void TestForEachMatchingRowStreamsWithoutMaterializing()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);

        constexpr int ROWS = 30;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        QCOMPARE(chain.filter->rowCount(), ROWS);

        // Every fixture row carries a `"msg N"` body, so "msg"
        // matches every row.
        const QModelIndex start = chain.filter->index(0, 0);
        QVERIFY(start.isValid());

        std::vector<int> seenRows;
        seenRows.reserve(ROWS);
        chain.filter->ForEachMatchingRow(
            start,
            FindMatcher({.text = QStringLiteral("msg")}),
            /*forward=*/true,
            /*skipFirstN=*/0,
            [&](const QModelIndex &proxyIndex) -> bool {
                seenRows.push_back(proxyIndex.row());
                return true;
            }
        );

        QCOMPARE(static_cast<int>(seenRows.size()), ROWS);
        QVERIFY2(std::ranges::is_sorted(seenRows), "ForEachMatchingRow must yield rows in ascending order");
        QVERIFY2(std::ranges::adjacent_find(seenRows) == seenRows.end(), "ForEachMatchingRow must not repeat a row");

        // Returning `false` stops the walk on the first hit. The
        // caller has full control over the accumulator shape.
        int visitedCount = 0;
        chain.filter->ForEachMatchingRow(
            start,
            FindMatcher({.text = QStringLiteral("msg")}),
            /*forward=*/true,
            /*skipFirstN=*/0,
            [&](const QModelIndex &) -> bool {
                ++visitedCount;
                return false;
            }
        );
        QCOMPARE(visitedCount, 1);
    }

    /// Regression for the "uncapped find scan" bug. Pin the two
    /// consumer patterns `MainWindow::UpdateFindMatchCount` uses
    /// to avoid the O(matches) allocation while keeping the rail
    /// unbiased:
    ///   1. A capped row vector for the "*i* of *N*" binary
    ///      search (never grows past `SCAN_CAP` regardless of
    ///      total hits).
    ///   2. An `nBuckets`-sized counter vector for the rail (sees
    ///      every hit, including tail rows past the row-vector
    ///      cap).
    ///
    /// This test drives `ForEachMatchingRow` with a broad needle
    /// that matches every row and asserts both invariants
    /// simultaneously.
    static void TestForEachMatchingRowFeedsCappedListPlusUnbiasedBuckets()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);

        constexpr int ROWS = 60;
        constexpr int SCAN_CAP = 10;
        constexpr std::size_t BUCKETS = 6;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        QCOMPARE(chain.filter->rowCount(), ROWS);

        const QModelIndex start = chain.filter->index(0, 0);
        QVERIFY(start.isValid());

        std::vector<int> cappedRows;
        cappedRows.reserve(SCAN_CAP);
        std::vector<uint32_t> bucketCounts(BUCKETS, uint32_t{0});
        uint32_t totalMatches = 0;
        chain.filter->ForEachMatchingRow(
            start,
            FindMatcher({.text = QStringLiteral("msg")}),
            /*forward=*/true,
            /*skipFirstN=*/0,
            [&](const QModelIndex &proxyIndex) -> bool {
                ++totalMatches;
                const std::size_t bucket =
                    (static_cast<std::size_t>(proxyIndex.row()) * BUCKETS) / static_cast<std::size_t>(ROWS);
                ++bucketCounts[std::min(bucket, BUCKETS - 1)];
                if (static_cast<int>(cappedRows.size()) < SCAN_CAP)
                {
                    cappedRows.push_back(proxyIndex.row());
                }
                return true;
            }
        );

        QCOMPARE(totalMatches, static_cast<uint32_t>(ROWS));
        QCOMPARE(static_cast<int>(cappedRows.size()), SCAN_CAP);
        // The capped list holds only the first N rows, biased to
        // the top of the log (this is the trade-off the row cap
        // makes -- the "*i* of *N*" navigator degrades past the
        // cap, but the total count and the rail stay accurate).
        QCOMPARE(cappedRows.front(), 0);
        QCOMPARE(cappedRows.back(), SCAN_CAP - 1);

        // Bucket sum must equal total (no matches dropped). Every
        // bucket must carry at least one hit since matches are
        // spread across all rows -- this is the "unbiased rail"
        // property that the cap on `cappedRows` alone would have
        // broken.
        uint32_t summedFromBuckets = 0;
        for (std::size_t i = 0; i < BUCKETS; ++i)
        {
            summedFromBuckets += bucketCounts[i];
            QVERIFY2(
                bucketCounts[i] > 0, qPrintable(QStringLiteral("bucket %1 must carry at least one match tick").arg(i))
            );
        }
        QCOMPARE(summedFromBuckets, totalMatches);
    }

    /// Pins the early-exit policy `UpdateFindMatchCount` uses so a
    /// common needle cannot force a full proxy walk on the GUI
    /// thread: once the navigator list is past its cap *and* every
    /// rail bucket already has a presence tick, the walk stops.
    /// Paint is presence-only, so further density is irrelevant;
    /// sparse needles (not every bucket lit) still scan to the end.
    static void TestFindMatchScanEarlyExitsWhenRailPresenceSettled()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);

        constexpr int ROWS = 60;
        constexpr int SCAN_CAP = 10;
        constexpr std::size_t BUCKETS = 6;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        QCOMPARE(chain.filter->rowCount(), ROWS);

        const QModelIndex start = chain.filter->index(0, 0);
        QVERIFY(start.isValid());

        std::vector<int> cappedRows;
        cappedRows.reserve(SCAN_CAP);
        std::vector<uint32_t> bucketCounts(BUCKETS, uint32_t{0});
        uint32_t totalMatches = 0;
        std::size_t bucketsHit = 0;
        bool scanExhausted = true;
        int callbackInvocations = 0;
        chain.filter->ForEachMatchingRow(
            start,
            FindMatcher({.text = QStringLiteral("msg")}),
            /*forward=*/true,
            /*skipFirstN=*/0,
            [&](const QModelIndex &proxyIndex) -> bool {
                ++callbackInvocations;
                ++totalMatches;
                const std::size_t bucket =
                    (static_cast<std::size_t>(proxyIndex.row()) * BUCKETS) / static_cast<std::size_t>(ROWS);
                uint32_t &slot = bucketCounts[std::min(bucket, BUCKETS - 1)];
                if (slot == 0)
                {
                    ++bucketsHit;
                }
                ++slot;
                if (static_cast<int>(cappedRows.size()) < SCAN_CAP)
                {
                    cappedRows.push_back(proxyIndex.row());
                }
                if (totalMatches > static_cast<uint32_t>(SCAN_CAP) && bucketsHit >= BUCKETS)
                {
                    scanExhausted = false;
                    return false;
                }
                return true;
            }
        );

        QVERIFY2(!scanExhausted, "dense needle must early-exit once every bucket has a tick");
        QVERIFY2(callbackInvocations < ROWS, "early-exit must stop before visiting every matching row");
        QCOMPARE(static_cast<int>(cappedRows.size()), SCAN_CAP);
        QCOMPARE(bucketsHit, BUCKETS);
        for (std::size_t i = 0; i < BUCKETS; ++i)
        {
            QVERIFY2(bucketCounts[i] > 0, "every bucket must carry a presence tick after early-exit");
        }

        // Sparse needle: only the first few rows match a unique
        // body token, so not every bucket lights up and the walk
        // must exhaust the proxy (no early-exit).
        int sparseInvocations = 0;
        bool sparseExhausted = true;
        chain.filter->ForEachMatchingRow(
            start,
            FindMatcher({.text = QStringLiteral("msg 0")}),
            /*forward=*/true,
            /*skipFirstN=*/0,
            [&](const QModelIndex &) -> bool {
                ++sparseInvocations;
                // Cap proven + "all buckets hit" can never both be
                // true for a single-row hit set spanning one bucket.
                if (sparseInvocations > SCAN_CAP)
                {
                    sparseExhausted = false;
                    return false;
                }
                return true;
            }
        );
        QVERIFY2(sparseExhausted, "sparse needle must not take the dense early-exit path");
        QCOMPARE(sparseInvocations, 1);
    }
};

QTEST_MAIN(OverviewRailModelTest)
#include "overview_rail_model_test.moc"
