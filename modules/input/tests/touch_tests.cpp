#include <ludus/input/touch.h>
#include <ludus/input/touch_actions.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::input;

TouchIngestStatus
Send(TouchReducer& inoutReducer, uint64 key, TouchPhase phase, float32 xPixel = 0, uint64 generation = 1) noexcept
{
    return inoutReducer.Ingest({RecordSource::Synthetic, phase, ContactKind::Finger, key, generation, {xPixel, 1}});
}
} // namespace

TEST_CASE("Touch identity survives moves and pointer-key reuse", "[input][touch]")
{
    TouchReducer reducer;
    reducer.RequestReset(1);
    REQUIRE(Send(reducer, 0, TouchPhase::Began) == TouchIngestStatus::Accepted);
    REQUIRE(Send(reducer, 1, TouchPhase::Began) == TouchIngestStatus::Accepted);
    REQUIRE(reducer.ConsumeStep(1));
    const TouchId first = reducer.GetEvents()[0].Id;
    const TouchId second = reducer.GetEvents()[1].Id;
    CHECK(first != second);

    REQUIRE(Send(reducer, 0, TouchPhase::Ended) == TouchIngestStatus::Accepted);
    REQUIRE(Send(reducer, 1, TouchPhase::Moved, 2) == TouchIngestStatus::Accepted);
    REQUIRE(Send(reducer, 1, TouchPhase::Moved, 3) == TouchIngestStatus::Accepted);
    REQUIRE(Send(reducer, 0, TouchPhase::Began) == TouchIngestStatus::Accepted);
    CHECK_FALSE(reducer.ConsumeStep(1));
    REQUIRE(reducer.ConsumeStep(2));

    const ludus::foundation::BorrowedView<const TouchEvent> events = reducer.GetEvents();
    REQUIRE(events.GetSize() == 3);
    CHECK(events[0].Id == first);
    CHECK(events[0].Phase == TouchPhase::Ended);
    CHECK(events[1].Id == second);
    CHECK(events[1].PositionPixel.X == 3);
    CHECK(events[2].Id > second);
    REQUIRE(reducer.ConsumeStep(3));
    CHECK(reducer.GetContacts().GetSize() == 2);
    CHECK(reducer.GetEvents().IsEmpty());
    CHECK_FALSE(reducer.GetContacts()[0].HasBegun);
}

TEST_CASE("Touch reset cancels old contacts without a late release", "[input][touch]")
{
    TouchReducer reducer;
    reducer.RequestReset(1);
    REQUIRE(Send(reducer, 10, TouchPhase::Began) == TouchIngestStatus::Accepted);
    REQUIRE(Send(reducer, 20, TouchPhase::Began) == TouchIngestStatus::Accepted);
    REQUIRE(reducer.ConsumeStep(1));
    const TouchId old = reducer.GetContacts()[1].Id;

    reducer.RequestReset(2);
    CHECK(Send(reducer, 10, TouchPhase::Ended) == TouchIngestStatus::RejectedInvalid);
    CHECK(Send(reducer, 20, TouchPhase::Ended, 0, 2) == TouchIngestStatus::RejectedInvalid);
    REQUIRE(Send(reducer, 20, TouchPhase::Began, 0, 2) == TouchIngestStatus::Accepted);
    REQUIRE(Send(reducer, 20, TouchPhase::Ended, 0, 2) == TouchIngestStatus::Accepted);
    REQUIRE(reducer.ConsumeStep(2));

    const ludus::foundation::BorrowedView<const TouchState> contacts = reducer.GetContacts();
    REQUIRE(contacts.GetSize() == 3);
    for (usize index = 0; index < 2; ++index)
    {
        CHECK(contacts[index].HasCancelled);
        CHECK_FALSE(contacts[index].HasEnded);
    }
    CHECK(contacts[2].Id > old);
    CHECK(contacts[2].HasBegun);
    CHECK(contacts[2].HasEnded);
    CHECK_FALSE(contacts[2].IsDown);
}

TEST_CASE("Touch capacity suppression and overflow recover without stuck touches", "[input][touch]")
{
    TouchReducer reducer;
    reducer.RequestReset(1);
    for (usize key = 0; key < TOUCH_CONTACT_CAPACITY; ++key)
    {
        REQUIRE(Send(reducer, key, TouchPhase::Began) == TouchIngestStatus::Accepted);
    }
    REQUIRE(reducer.ConsumeStep(1));
    REQUIRE(Send(reducer, TOUCH_CONTACT_CAPACITY, TouchPhase::Began) == TouchIngestStatus::RejectedCapacity);
    REQUIRE(Send(reducer, 0, TouchPhase::Ended) == TouchIngestStatus::Accepted);
    CHECK(Send(reducer, TOUCH_CONTACT_CAPACITY, TouchPhase::Began) == TouchIngestStatus::RejectedCapacity);
    CHECK(Send(reducer, TOUCH_CONTACT_CAPACITY, TouchPhase::Ended) == TouchIngestStatus::RejectedCapacity);
    REQUIRE(reducer.ConsumeStep(2));

    for (usize index = 0; index < TOUCH_PENDING_CAPACITY / 2; ++index)
    {
        REQUIRE(Send(reducer, 0, TouchPhase::Began) == TouchIngestStatus::Accepted);
        REQUIRE(Send(reducer, 0, TouchPhase::Ended) == TouchIngestStatus::Accepted);
    }
    CHECK(Send(reducer, 0, TouchPhase::Began) == TouchIngestStatus::RecoveredWithLoss);
    CHECK(Send(reducer, 1, TouchPhase::Ended) == TouchIngestStatus::RejectedCapacity);
    REQUIRE(Send(reducer, 1, TouchPhase::Began) == TouchIngestStatus::Accepted);
    REQUIRE(reducer.ConsumeStep(3));
    REQUIRE(reducer.GetEvents().GetSize() == TOUCH_CONTACT_CAPACITY);
    CHECK(reducer.GetLossCount() == 1);
    CHECK(reducer.GetEvents()[0].Phase == TouchPhase::Cancelled);
    CHECK(reducer.GetEvents()[TOUCH_CONTACT_CAPACITY - 1].Phase == TouchPhase::Began);
    CHECK(reducer.GetContacts()[TOUCH_CONTACT_CAPACITY - 1].IsDown);
}

TEST_CASE("Touch regions capture independently and confirm only an inside release", "[input][touch]")
{
    TouchActions actions;
    const TouchActionRegion regions[]{
        {{0, 0, 10, 10}},
        {{10, 0, 20, 10}, ActionKind::Button, true},
        {{20, 0, 30, 10}, ActionKind::Axis1D},
    };
    REQUIRE(actions.SetRegions(regions));
    actions.Apply({1, TouchPhase::Began, ContactKind::Finger, {5, 5}});
    actions.Apply({2, TouchPhase::Began, ContactKind::Finger, {15, 5}});
    actions.Apply({1, TouchPhase::Moved, ContactKind::Finger, {15, 5}});
    actions.Apply({2, TouchPhase::Ended, ContactKind::Finger, {15, 5}});
    CHECK(actions.GetAction(0).Value == 1);
    CHECK(actions.GetConfirmationCount(1) == 1);

    actions.BeginStep();
    actions.Apply({3, TouchPhase::Began, ContactKind::Finger, {15, 5}});
    actions.Apply({3, TouchPhase::Cancelled, ContactKind::Finger, {15, 5}});
    actions.Apply({3, TouchPhase::Ended, ContactKind::Finger, {15, 5}});
    CHECK(actions.GetAction(1).Cancelled);
    CHECK_FALSE(actions.GetAction(1).Released);
    CHECK(actions.GetConfirmationCount(1) == 0);

    actions.Apply({4, TouchPhase::Began, ContactKind::Stylus, {25, 5}});
    actions.Apply({4, TouchPhase::Moved, ContactKind::Stylus, {30, 5}, {25, 5}});
    REQUIRE(actions.GetOwner(2) == 4);
    CHECK(actions.GetAction(2).Value == 0.5F);
    actions.Apply({4, TouchPhase::Cancelled, ContactKind::Stylus, {30, 5}});
    CHECK(actions.GetAction(2).Cancelled);
    CHECK(actions.GetAction(2).Value == 0);
}
