#include <ludus/ui/context.h>
#include <ludus/ui/text_edit.h>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace
{
using namespace ludus::ui;
using ludus::foundation::BorrowedView;

constexpr Viewport VIEWPORT{{0, 0, 320, 200}};
constexpr WidgetId OPENER = 10;
constexpr WidgetId FALLBACK = 11;
constexpr WidgetId DIALOG = 12;
constexpr WidgetId WRAPPER = 13;
constexpr WidgetId FIELD = 14;
constexpr WidgetId UNAVAILABLE = 15;
constexpr WidgetId CANCEL = 16;
constexpr WidgetId CONFIRM = 17;
constexpr WidgetId HIDDEN = 18;
constexpr uint64 ENTER_KEY = 10;
constexpr uint64 CONTROLLER_BUTTON = 20;
constexpr usize ELEMENT_COUNT = 9;

BorrowedView<const char> GetBytes(std::string_view text) noexcept
{
    return {text.data(), text.size()};
}

std::string_view GetString(BorrowedView<const char> text) noexcept
{
    return text.IsEmpty() == true ? std::string_view{} : std::string_view{text.GetDataOrNull(), text.GetSize()};
}

Element MakeElement(WidgetId id, Role role, std::string_view name, Rect rect, usize parent = kRoot) noexcept
{
    Element element;
    element.Id = id;
    element.Parent = parent;
    element.SemanticRole = role;
    element.Name = GetBytes(name);
    element.Placement.Width = {rect.Width, Unit::Pixels};
    element.Placement.Height = {rect.Height, Unit::Pixels};
    element.Placement.OffsetX = rect.X;
    element.Placement.OffsetY = rect.Y;
    return element;
}

Event MakeControl(EventKind kind, uint64 control, ControlPhase phase = ControlPhase::Press) noexcept
{
    return { .Kind = kind, .Control = control, .Phase = phase };
}

struct Journey final
{
    static constexpr usize DIALOG_INDEX = 2;
    static constexpr usize WRAPPER_INDEX = 3;
    static constexpr usize UNAVAILABLE_INDEX = 5;
    static constexpr usize HIDDEN_INDEX = 8;

    Element Elements[ELEMENT_COUNT] = {
        MakeElement(OPENER, Role::Button, "Open", {0, 0, 64, 24}),
        MakeElement(FALLBACK, Role::Button, "Return", {72, 0, 64, 24}),
        MakeElement(DIALOG, Role::Dialog, "Send message", {4, 40, 304, 120}),
        MakeElement(WRAPPER, Role::Decoration, {}, {0, 0, 304, 180}, DIALOG_INDEX),
        MakeElement(FIELD, Role::TextField, "Message", {0, 0, 180, 24}, WRAPPER_INDEX),
        MakeElement(UNAVAILABLE, Role::Button, "Unavailable", {120, 60, 96, 24}, WRAPPER_INDEX),
        MakeElement(CANCEL, Role::Button, "Cancel", {0, 60, 64, 24}, WRAPPER_INDEX),
        MakeElement(CONFIRM, Role::Button, "Confirm", {72, 128, 64, 24}, WRAPPER_INDEX),
        MakeElement(HIDDEN, Role::Button, "Hidden", {164, 60, 64, 24}, WRAPPER_INDEX),
    };

    Journey()
    {
        Elements[DIALOG_INDEX].Visible = false;
        Elements[DIALOG_INDEX].ScrollMaximum = 64;
        Elements[UNAVAILABLE_INDEX].Enabled = false;
        Elements[HIDDEN_INDEX].Visible = false;
    }

    Status Open(Context& inoutContext) noexcept
    {
        Elements[DIALOG_INDEX].Visible = true;
        return inoutContext.TrySetDocument(
            Elements,
            VIEWPORT,
            { .Modal = DIALOG, .InitialFocus = FIELD, .FallbackFocus = FALLBACK, .Cancel = CANCEL });
    }

    Status Close(Context& inoutContext) noexcept
    {
        Elements[DIALOG_INDEX].Visible = false;
        return inoutContext.TrySetDocument(Elements, VIEWPORT);
    }
};
} // namespace

TEST_CASE("Modal input switches device and consumes each closing release", "[ui][u2]")
{
    Context context;
    Journey fixture;
    REQUIRE(context.TryInitialize(ELEMENT_COUNT) == Status::Ok);
    REQUIRE(context.TrySetDocument(fixture.Elements, VIEWPORT) == Status::Ok);
    REQUIRE(context.TryFocus(OPENER));
    for (const bool shouldConfirm : {false, true})
    {
        const uint64 openControl = shouldConfirm ? ENTER_KEY : CONTROLLER_BUTTON;
        const uint64 closeControl = shouldConfirm ? CONTROLLER_BUTTON : ENTER_KEY;
        const EventKind closeKind = shouldConfirm ? EventKind::Activate : EventKind::Cancel;
        CHECK(context.Route(MakeControl(EventKind::Activate, openControl)).Activated == OPENER);
        REQUIRE(fixture.Open(context) == Status::Ok);
        CHECK(context.GetFocused() == FIELD);
        CHECK(context.Route(MakeControl(EventKind::Activate, openControl, ControlPhase::Repeat)).Activated == 0);
        CHECK(context.Route(MakeControl(EventKind::Activate, openControl, ControlPhase::Release)).Consumed);
        CHECK_FALSE(context.TryFocus(OPENER));
        CHECK(context.Route({ .Kind = EventKind::SemanticActivate, .Target = UNAVAILABLE }).Activated == 0);
        CHECK(context.Route({EventKind::FocusDown}).Focused == CANCEL);
        if (shouldConfirm)
        {
            const InputResult move = context.Route({EventKind::FocusDown});
            CHECK(move.Focused == CONFIRM);
            CHECK(move.Scroll.Panel == DIALOG);
            CHECK(move.Scroll.Offset == 32);
            fixture.Elements[Journey::DIALOG_INDEX].ScrollOffset = move.Scroll.Offset;
            REQUIRE(fixture.Open(context) == Status::Ok);
            CHECK(context.GetLayout()[7].Visible);
        }
        const InputResult action = context.Route(MakeControl(closeKind, closeControl));
        REQUIRE(action.Consumed);
        CHECK(action.Activated == (shouldConfirm ? CONFIRM : CANCEL));
        REQUIRE(fixture.Close(context) == Status::Ok);
        CHECK(context.GetFocused() == OPENER);
        CHECK(context.Route(MakeControl(closeKind, closeControl, ControlPhase::Repeat)).Activated == 0);
        CHECK(context.Route(MakeControl(closeKind, closeControl, ControlPhase::Release)).Consumed);
    }
}

TEST_CASE("Modal focus survives the host losing focus and the held key does not leak", "[ui][u2]")
{
    Context context;
    Journey fixture;
    REQUIRE(context.TryInitialize(ELEMENT_COUNT) == Status::Ok);
    REQUIRE(context.TrySetDocument(fixture.Elements, VIEWPORT) == Status::Ok);
    REQUIRE(context.TryFocus(OPENER));
    CHECK(context.Route(MakeControl(EventKind::Activate, ENTER_KEY)).Activated == OPENER);
    REQUIRE(fixture.Open(context) == Status::Ok);
    REQUIRE(context.GetFocused() == FIELD);
    // Another application takes key focus while the opening key is still held.
    CHECK(context.Route({EventKind::FocusLost}).Focused == FIELD);
    CHECK(context.GetFocused() == FIELD);
    // The held key's ownership ended with the focus loss, so its repeat is not routed as a new owned press.
    CHECK(context.Route(MakeControl(EventKind::Activate, ENTER_KEY, ControlPhase::Repeat)).Activated == 0);
    // Back in the game window, keyboard navigation continues inside the modal from the same control.
    CHECK(context.Route({EventKind::FocusNext}).Focused == CANCEL);
    CHECK_FALSE(context.TryFocus(OPENER));
    const InputResult cancel = context.Route(MakeControl(EventKind::Cancel, ENTER_KEY));
    CHECK(cancel.Activated == CANCEL);
    REQUIRE(fixture.Close(context) == Status::Ok);
    CHECK(context.GetFocused() == OPENER);
}

TEST_CASE("Modal semantics omit hidden content and decorative wrappers and retain focus on failure", "[ui][u2]")
{
    Context context;
    Journey fixture;
    REQUIRE(context.TryInitialize(ELEMENT_COUNT) == Status::Ok);
    REQUIRE(context.TrySetDocument(fixture.Elements, VIEWPORT) == Status::Ok);
    REQUIRE(context.TryFocus(OPENER));
    REQUIRE(fixture.Open(context) == Status::Ok);
    const BorrowedView<const SemanticNode> nodes = context.GetSemanticNodes();
    REQUIRE(nodes.GetSize() == 5);
    CHECK(nodes[0].Id == DIALOG);
    CHECK(nodes[1].Id == FIELD);
    CHECK(nodes[1].Parent == DIALOG);
    CHECK(GetString(nodes[1].Name) == "Message");
    CHECK(nodes[2].Id == UNAVAILABLE);
    CHECK_FALSE(nodes[2].IsEnabled);
    CHECK(nodes[4].Id == CONFIRM);
    CHECK(nodes[4].Bounds.Height == 0);
    CHECK(context.Route({EventKind::FocusPrevious}).Focused == CONFIRM);
    CHECK(context.Route({EventKind::FocusNext}).Focused == FIELD);
    CHECK(context.Route({ .Kind = EventKind::Scroll, .X = 20, .Y = 80, .ScrollDelta = 100 }).Scroll.Offset == 64);
    const InputResult keyboardScroll = context.Route(
    {
        .Kind = EventKind::Scroll,
        .Target = DIALOG,
        .ScrollDelta = 100,
    });
    CHECK(keyboardScroll.Scroll.Offset == 64);
    CHECK(keyboardScroll.Focused == FIELD);
    const char malformed[] = {static_cast<char>(0xC0), static_cast<char>(0xAF)};
    fixture.Elements[4].Name = malformed;
    CHECK(fixture.Open(context) == Status::InvalidDescription);
    CHECK(context.GetFocused() == FIELD);
    CHECK(GetString(nodes[1].Name) == "Message");
    fixture.Elements[4].Name = {};
    fixture.Elements[0].Visible = false;
    REQUIRE(fixture.Close(context) == Status::Ok);
    CHECK(context.GetFocused() == FALLBACK);
}

TEST_CASE("IME selection commits once and the physical confirmation stays with the field", "[ui][u2]")
{
    TextEdit edit;
    Context context;
    Journey fixture;
    REQUIRE(context.TryInitialize(ELEMENT_COUNT) == Status::Ok);
    REQUIRE(fixture.Open(context) == Status::Ok);
    constexpr std::string_view MIXED = "one cafe\u0301 \u05E9\u05DC\u05D5\u05DD cafe\u0301";
    REQUIRE(edit.TrySetText(GetBytes(MIXED)) == Status::Ok);
    CHECK(edit.TrySelect({MIXED.size() - 1, MIXED.size()}) == Status::InvalidDescription);
    REQUIRE(edit.TrySelect({MIXED.size() - 6, MIXED.size()}) == Status::Ok);
    REQUIRE(edit.TrySetComposition(GetBytes("\u304B"), {3, 3}) == Status::Ok);
    CHECK(GetString(edit.GetText()) == MIXED);
    CHECK(edit.GetComposition().IsActive);
    CHECK(edit.TryEdit(TextEditCommand::DeletePrevious) == Status::InvalidState);
    CHECK(context.Route(MakeControl(EventKind::TextInput, ENTER_KEY)).Consumed);
    REQUIRE(edit.TryCommitComposition(GetBytes("\u6D77")) == Status::Ok);
    CHECK(edit.TryCommitComposition(GetBytes("\u6D77")) == Status::InvalidState);
    CHECK(GetString(edit.GetText()) == "one cafe\u0301 \u05E9\u05DC\u05D5\u05DD \u6D77");
    CHECK(context.Route(MakeControl(EventKind::Activate, ENTER_KEY, ControlPhase::Repeat)).Activated == 0);
    CHECK(context.Route(MakeControl(EventKind::Activate, ENTER_KEY, ControlPhase::Release)).Consumed);
    CHECK(context.GetFocused() == FIELD);
    REQUIRE(context.TryFocus(CONFIRM));
    CHECK(context.Route(MakeControl(EventKind::Activate, ENTER_KEY)).Activated == CONFIRM);
}

TEST_CASE("Text edit removes whole emoji and rolls back cancelled composition", "[ui][u2]")
{
    TextEdit edit;
    constexpr std::string_view FAMILY = "\U0001F469\u200D\U0001F467";
    REQUIRE(edit.TrySetText(GetBytes("a")) == Status::Ok);
    REQUIRE(edit.TryReplaceSelection(GetBytes(FAMILY)) == Status::Ok);
    REQUIRE(edit.TrySetComposition(GetBytes("tentative"), {9, 9}) == Status::Ok);
    edit.CancelComposition();
    CHECK_FALSE(edit.GetComposition().IsActive);
    CHECK(edit.GetSelection().Caret == FAMILY.size() + 1);
    REQUIRE(edit.TryEdit(TextEditCommand::DeletePrevious) == Status::Ok);
    CHECK(GetString(edit.GetText()) == "a");
}
