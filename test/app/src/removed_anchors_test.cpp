/** Tests for bringing removed anchors back. */

#include "models/anchor_manager.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "session/session_loader.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"

#include <QSignalSpy>
#include <QTest>
#include <QTimer>

#include <optional>
#include <string>
#include <vector>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr auto LINES = "{\"n\":0}\n{\"n\":1}\n{\"n\":2}\n";

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class RemovedAnchorsTest : public QObject
{
    Q_OBJECT

private:
    static std::vector<AnchorManager::Key> KeysOf(const TestTab &tab)
    {
        std::vector<AnchorManager::Key> keys;
        for (int row = 0; row < tab.Model()->rowCount(); ++row)
        {
            keys.push_back(tab.Model()->Anchors().KeyOf(row).value());
        }
        return keys;
    }

    std::optional<TestTab> mTab;
    AnchorManager *mAnchors = nullptr;
    RemovedAnchors *mRemovals = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        mTab.emplace();
        QVERIFY(mTab->Open(LINES));
        mAnchors = mTab->session.Anchors();
        mRemovals = mTab->session.AnchorRemovals();
        QVERIFY(mAnchors->SetAnchors(KeysOf(*mTab), 4));
    }

    void cleanup()
    {
        mTab.reset();
    }

    void TestTheOfferEndsButUndoStays()
    {
        QCOMPARE(mRemovals->OfferedCount(), 0);
        mRemovals->RemoveAll();
        QCOMPARE(mRemovals->OfferedCount(), 3);
        auto *const offer = mRemovals->findChild<QTimer *>();
        const QSignalSpy changed(mRemovals, &RemovedAnchors::changed);
        QVERIFY(offer != nullptr);
        QCOMPARE(offer->intervalAsDuration(), RemovedAnchors::OFFER_TIMEOUT);
        offer->setInterval(0);
        QTRY_COMPARE(changed.count(), 1);
        QCOMPARE(mRemovals->OfferedCount(), 0);
        QVERIFY(mRemovals->CanUndo());
        mRemovals->Undo();
        QCOMPARE(changed.count(), 2);
        QCOMPARE(mAnchors->Count(), 3);
        QCOMPARE(mRemovals->OfferedCount(), 0);
    }

    void TestRemovingNothingOffersNothing()
    {
        const auto keys = KeysOf(*mTab);
        mAnchors->ClearAll();
        const QSignalSpy changed(mRemovals, &RemovedAnchors::changed);
        mRemovals->RemoveAll();
        mRemovals->Remove(keys);
        mRemovals->Undo();
        QCOMPARE(changed.count(), 0);
        QVERIFY(!mRemovals->CanUndo());
        QVERIFY(mAnchors->Empty());
    }

    void TestOtherChangesKeepTheCopy()
    {
        const auto keys = KeysOf(*mTab);
        mRemovals->Remove(std::vector{keys[0]});
        // Another color or note is no new anchor.
        QVERIFY(mAnchors->SetAnchor(keys[1], 6));
        QVERIFY(mAnchors->SetAnchorNote(keys[2], "later"));
        QVERIFY(mRemovals->CanUndo());
        mRemovals->Undo();
        QCOMPARE(int{mAnchors->ColorFor(keys[0]).value()}, 4);
        QCOMPARE(int{mAnchors->ColorFor(keys[1]).value()}, 6);
        QCOMPARE(mAnchors->NoteFor(keys[2]).value(), std::string("later"));
    }

    void TestANewAnchorDropsTheCopies()
    {
        const auto keys = KeysOf(*mTab);
        mRemovals->Remove(std::vector{keys[0]});
        mRemovals->Remove(std::vector{keys[1]});
        QVERIFY(mAnchors->SetAnchor(keys[0], 1));
        QVERIFY(!mRemovals->CanUndo());
        QCOMPARE(mRemovals->OfferedCount(), 0);
    }

    void TestANewLogDropsTheCopies()
    {
        mRemovals->RemoveAll();
        mTab->session.Loader()->ResetForNewSource();
        QVERIFY(!mRemovals->CanUndo());
    }

    void TestAnchorsOfDroppedRowsStayAway()
    {
        TestTab tail;
        QVERIFY(tail.Follow(LINES));
        QTRY_COMPARE_WITH_TIMEOUT(tail.Model()->rowCount(), 3, TestTab::TIMEOUT_MS);
        const auto keys = KeysOf(tail);
        AnchorManager *const anchors = tail.session.Anchors();
        QVERIFY(anchors->SetAnchors(keys, 0));
        tail.session.AnchorRemovals()->RemoveAll();
        tail.session.Model()->SetRetentionCap(1);
        QCOMPARE(tail.Model()->rowCount(), 1);
        tail.session.AnchorRemovals()->Undo();
        QCOMPARE(anchors->Count(), 1);
        QVERIFY(anchors->ColorFor(keys[2]).has_value());
    }
};

QTEST_MAIN(RemovedAnchorsTest)

#include "removed_anchors_test.moc"
