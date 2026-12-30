#include <ludus/ui/context.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/strings/utf8.hpp>

#include <cstring>

#include <new>
#include <string_view>

// Thanks to Gero Gerber, "A Flexible User Interface Layout System for Divergent
// Environments", Game Programming Gems 8, 4.10, pp. 442-452: safe regions and
// logical dimensions inform this explicit viewport/anchor contract; no XML
// condition hierarchy or stretched virtual screen is adopted.
// Thanks to Greg Seegert, "Real-Time Input and UI in 3D Games", Game Programming
// Gems 3, 1.13, pp. 109-116: ordered events and identity independent of labels
// inform routing; platform-specific character synthesis is not adopted.
// Thanks to Hyunwoo Ki, "Optimizing a 3D UI Engine for Mobile Devices", GPU Pro 1,
// VI.4, pp. 397-411: clipping informs paint emission; translucent order is kept
// rather than globally sorting by texture. These are original implementations.
// Details and source review: docs/architecture/ui.md.
// Thanks also to Omar Cornut's "About the IMGUI paradigm" (Dear ImGui wiki),
// https://github.com/ocornut/imgui/wiki/About-the-IMGUI-paradigm, and the RmlUi
// team's "Render Interface", https://mikke89.github.io/RmlUiDoc/pages/cpp_manual/
// interfaces/render.html: value submission with retained state and a separate
// renderer boundary inform the subsystem split, not feature or speed parity.

namespace ludus::ui
{
namespace
{
using foundation::BorrowedView;
using foundation::float64;
using foundation::core::Array;
using foundation::core::StaticArray;
using foundation::math::IsFinite;
using foundation::math::Max;
using foundation::math::Min;
constexpr usize MAXIMUM_CAPACITY = 65536;
constexpr usize MAXIMUM_OWNED_CONTROLS = 64;

struct ElementInteraction final
{
    bool IsInScope = false;
    usize ScrollPanel = kRoot;
    WidgetId SemanticAncestor = 0;
};

using SemanticBytes = StaticArray<char, Context::MAXIMUM_SEMANTIC_BYTES>;
using OwnedControls = StaticArray<uint64, MAXIMUM_OWNED_CONTROLS>;

bool IsValid(Rect rect) noexcept
{
    return IsFinite(rect.X) && IsFinite(rect.Y) && IsFinite(rect.Width) && IsFinite(rect.Height) && rect.Width >= 0 &&
           rect.Height >= 0 && IsFinite(rect.X + rect.Width) && IsFinite(rect.Y + rect.Height);
}
bool IsValid(Length length) noexcept
{
    return IsFinite(length.Value) && length.Value >= 0 &&
           (length.Units == Unit::Pixels || (length.Units == Unit::Fraction && length.Value <= 1));
}
bool IsValid(Color color) noexcept
{
    const float32 channels[] = {color.R, color.G, color.B, color.A};
    for (const auto channel : channels)
    {
        if (IsFinite(channel) == false || channel < 0 || channel > 1)
        {
            return false;
        }
    }
    return true;
}
bool IsValid(const Element& element) noexcept
{
    const auto& layout = element.Placement;
    return element.Id != 0 && IsValid(layout.Width) && IsValid(layout.Height) && IsValid(element.Fill) &&
           IsFinite(layout.OffsetX) && IsFinite(layout.OffsetY) && IsFinite(layout.Padding) && layout.Padding >= 0 &&
           IsFinite(layout.Gap) && layout.Gap >= 0 && layout.Horizontal <= Align::End &&
           layout.Vertical <= Align::End && layout.Children <= Flow::Column && element.SemanticRole <= Role::Status &&
           IsFinite(element.ScrollMaximum) && IsFinite(element.ScrollOffset) && element.ScrollMaximum >= 0 &&
           element.ScrollOffset >= 0 && element.ScrollOffset <= element.ScrollMaximum &&
           (element.ScrollMaximum == 0 || element.ClipChildren == true);
}
Rect Intersect(Rect first, Rect second) noexcept
{
    const auto x = Max(first.X, second.X);
    const auto y = Max(first.Y, second.Y);
    return {x,
            y,
            Max(0.0f, Min(first.X + first.Width, second.X + second.Width) - x),
            Max(0.0f, Min(first.Y + first.Height, second.Y + second.Height) - y)};
}
bool Contains(Rect rect, const Event& event) noexcept
{
    return event.X >= rect.X && event.Y >= rect.Y && event.X < rect.X + rect.Width && event.Y < rect.Y + rect.Height;
}
float32 ResolveLength(Length length, float32 extent) noexcept
{
    return length.Units == Unit::Fraction ? length.Value * extent : length.Value;
}
float32 ResolveAlignment(Align align, float32 available) noexcept
{
    return align == Align::End ? available : (align == Align::Center ? available * 0.5f : 0.0f);
}
bool IsInteractive(Role role) noexcept
{
    return role == Role::Button || role == Role::TextField;
}

bool IsValidText(BorrowedView<const char> bytes) noexcept
{
    if (bytes.IsValid() == false)
    {
        return false;
    }
    if (bytes.IsEmpty() == true)
    {
        return true;
    }
    const std::string_view view(bytes.GetDataOrNull(), bytes.GetSize());
    foundation::Utf8View validated;
    usize errorOffset = 0;
    return foundation::ValidateUtf8(view, validated, errorOffset) == foundation::StringStatus::Ok &&
           foundation::ValidateCString(view) == foundation::StringStatus::Ok;
}

BorrowedView<const char> CopyText(char* destination, BorrowedView<const char> bytes) noexcept
{
    if (bytes.IsEmpty() == true)
    {
        return {};
    }
    std::memcpy(destination, bytes.GetDataOrNull(), bytes.GetSize());
    return {destination, bytes.GetSize()};
}

bool IsDirectional(EventKind kind) noexcept
{
    return kind >= EventKind::FocusLeft && kind <= EventKind::FocusDown;
}

ScrollRequest RequestScroll(const Element& panel, float64 delta) noexcept
{
    const float64 offset = static_cast<float64>(panel.ScrollOffset) + delta;
    const float32 boundedOffset =
        static_cast<float32>(Min(static_cast<float64>(panel.ScrollMaximum), Max(0.0, offset)));
    return boundedOffset == panel.ScrollOffset ? ScrollRequest{} : ScrollRequest{panel.Id, boundedOffset};
}

// Thanks to W3C WAI's Dialog (Modal) Pattern, https://www.w3.org/WAI/ARIA/apg/patterns/dialog-modal/:
// modal focus wraps within the scope and returns to the opener or an authored recovery target.
} // namespace

struct Context::State final
{
    struct Buffer final
    {
        Array<Element> Elements;
        Array<LayoutBox> Boxes;
        Array<PaintCommand> Paint;
        Array<float32> Cursors;
        Array<ElementInteraction> Interactions;
        Array<SemanticNode> Semantics;
        Array<SemanticBytes> Text;
        usize Count = 0;
        usize PaintCount = 0;
        usize SemanticCount = 0;
        DocumentOptions Options;

        bool TryInitialize(usize capacity) noexcept
        {
            return Elements.TryResize(capacity) && Boxes.TryResize(capacity) && Paint.TryResize(capacity) &&
                   Cursors.TryResize(capacity) && Interactions.TryResize(capacity) && Semantics.TryResize(capacity) &&
                   Text.TryResize(capacity);
        }

        [[nodiscard]] usize Find(WidgetId id) const noexcept
        {
            if (id != 0)
            {
                for (usize index = 0; index < Count; ++index)
                {
                    if (Boxes[index].Id == id)
                    {
                        return index;
                    }
                }
            }
            return kRoot;
        }

        [[nodiscard]] Rect GetScrollClip(usize panel) const noexcept
        {
            return Intersect(Boxes[panel].Bounds, Boxes[panel].Clip);
        }

        [[nodiscard]] bool CanFocus(usize index) const noexcept
        {
            if (index == kRoot || Interactions[index].IsInScope == false || Elements[index].Visible == false ||
                Boxes[index].Enabled == false || IsInteractive(Boxes[index].SemanticRole) == false)
            {
                return false;
            }
            const LayoutBox& box = Boxes[index];
            if (box.Visible == true)
            {
                return true;
            }
            const usize panel = Interactions[index].ScrollPanel;
            if (panel == kRoot || box.Bounds.Width <= 0 || box.Bounds.Height <= 0)
            {
                return false;
            }
            const Rect clip = GetScrollClip(panel);
            const Element& element = Elements[panel];
            const float64 top = static_cast<float64>(box.Bounds.Y) + static_cast<float64>(element.ScrollOffset);
            return clip.Width > 0 && clip.Height > 0 && box.Bounds.X < clip.X + clip.Width &&
                   box.Bounds.X + box.Bounds.Width > clip.X &&
                   top + static_cast<float64>(box.Bounds.Height) > static_cast<float64>(clip.Y) &&
                   top - static_cast<float64>(element.ScrollMaximum) <
                       static_cast<float64>(clip.Y) + static_cast<float64>(clip.Height);
        }

        [[nodiscard]] ScrollRequest Reveal(usize index) const noexcept
        {
            if (index == kRoot)
            {
                return {};
            }
            const usize panel = Interactions[index].ScrollPanel;
            if (panel == kRoot)
            {
                return {};
            }
            const Rect clip = GetScrollClip(panel);
            const Rect bounds = Boxes[index].Bounds;
            const float64 topDelta = static_cast<float64>(bounds.Y) - static_cast<float64>(clip.Y);
            const float64 bottomDelta =
                topDelta + static_cast<float64>(Min(bounds.Height, clip.Height)) - static_cast<float64>(clip.Height);
            const float64 delta = topDelta < 0 ? topDelta : Max(0.0, bottomDelta);
            return RequestScroll(Elements[panel], delta);
        }

        [[nodiscard]] WidgetId RecoverFocus(WidgetId preferred) const noexcept
        {
            if (CanFocus(Find(preferred)) == true)
            {
                return preferred;
            }
            for (usize index = 0; index < Count; ++index)
            {
                if (CanFocus(index) == true)
                {
                    return Boxes[index].Id;
                }
            }
            return 0;
        }

        [[nodiscard]] usize FindNavigationTarget(WidgetId focused, EventKind kind) const noexcept
        {
            const usize current = Find(focused);
            if (IsDirectional(kind) == true && current != kRoot)
            {
                const Rect origin = Boxes[current].Bounds;
                const bool isHorizontal = kind == EventKind::FocusLeft || kind == EventKind::FocusRight;
                const bool isForward = kind == EventKind::FocusDown || kind == EventKind::FocusRight;
                usize target = kRoot;
                float64 bestScore = 0;
                bool hasBestOverlap = false;
                for (usize index = 0; index < Count; ++index)
                {
                    if (index == current || CanFocus(index) == false)
                    {
                        continue;
                    }
                    const Rect candidate = Boxes[index].Bounds;
                    const float64 deltaX =
                        static_cast<float64>(candidate.X) - static_cast<float64>(origin.X) +
                        (static_cast<float64>(candidate.Width) - static_cast<float64>(origin.Width)) * 0.5;
                    const float64 deltaY =
                        static_cast<float64>(candidate.Y) - static_cast<float64>(origin.Y) +
                        (static_cast<float64>(candidate.Height) - static_cast<float64>(origin.Height)) * 0.5;
                    const float64 primary = (isHorizontal ? deltaX : deltaY) * (isForward ? 1 : -1);
                    if (primary <= 0)
                    {
                        continue;
                    }
                    const float64 cross = isHorizontal ? deltaY : deltaX;
                    const float64 crossExtent =
                        isHorizontal ? static_cast<float64>(candidate.Height) + static_cast<float64>(origin.Height)
                                     : static_cast<float64>(candidate.Width) + static_cast<float64>(origin.Width);
                    const bool hasOverlap = cross * cross < crossExtent * crossExtent * 0.5 * 0.5;
                    const float64 score = primary * primary + cross * cross;
                    if (target == kRoot || (hasOverlap == true && hasBestOverlap == false) ||
                        (hasOverlap == hasBestOverlap && score < bestScore))
                    {
                        target = index;
                        bestScore = score;
                        hasBestOverlap = hasOverlap;
                    }
                }
                return target;
            }
            const bool isForward = kind != EventKind::FocusPrevious;
            usize index = current == kRoot ? (isForward == true && Count != 0 ? Count - 1 : 0) : current;
            for (usize step = 0; step < Count; ++step)
            {
                index = isForward ? (index + 1) % Count : (index + Count - 1) % Count;
                if (CanFocus(index) == true)
                {
                    return index;
                }
            }
            return kRoot;
        }
    };

    static constexpr usize BUFFER_COUNT = 2;
    StaticArray<Buffer, BUFFER_COUNT> Buffers;
    Array<WidgetId> Ids;
    OwnedControls Controls{};
    usize Capacity = 0;
    usize Current = 0;
    WidgetId Focus = 0;
    WidgetId Opener = 0;
    WidgetId Fallback = 0;
    WidgetId Capture = 0;
    uint32 Pointer = 0;
    uint64 Revision = 0;
    bool IsPointerOwned = false;
    bool HasControlOverflow = false;

    [[nodiscard]] InputResult RouteAction(Event event) noexcept;
};

Context::~Context() noexcept
{
    delete mState;
}
Status Context::TryInitialize(usize capacity) noexcept
{
    if (mState != nullptr)
    {
        return Status::InvalidState;
    }
    if (capacity == 0 || capacity > MAXIMUM_CAPACITY)
    {
        return Status::InvalidDescription;
    }
    State* stateOrNull = new (std::nothrow) State;
    if (stateOrNull == nullptr)
    {
        return Status::OutOfMemory;
    }
    usize tableSize = 1;
    while (tableSize < capacity * 2)
    {
        tableSize *= 2;
    }
    if (stateOrNull->Buffers[0].TryInitialize(capacity) == false ||
        stateOrNull->Buffers[1].TryInitialize(capacity) == false || stateOrNull->Ids.TryResize(tableSize) == false)
    {
        delete stateOrNull;
        return Status::OutOfMemory;
    }
    stateOrNull->Capacity = capacity;
    mState = stateOrNull;
    return Status::Ok;
}
Status Context::TrySetDocument(std::span<const Element> elements, Viewport viewport) noexcept
{
    return TrySetDocument({elements.data(), elements.size()}, viewport, {});
}

Status
Context::TrySetDocument(BorrowedView<const Element> elements, Viewport viewport, DocumentOptions options) noexcept
{
    if (mState == nullptr)
    {
        return Status::InvalidState;
    }
    if (elements.IsValid() == false)
    {
        return Status::InvalidDescription;
    }
    if (elements.GetSize() > mState->Capacity)
    {
        return Status::CapacityExceeded;
    }
    if (IsValid(viewport.Bounds) == false)
    {
        return Status::InvalidDescription;
    }
    State::Buffer& buffer = mState->Buffers[1 - mState->Current];
    for (auto& id : mState->Ids)
    {
        id = 0;
    }
    buffer.PaintCount = 0;
    buffer.SemanticCount = 0;
    bool hasModal = options.Modal == 0;
    for (usize index = 0; index < elements.GetSize(); ++index)
    {
        const auto& element = elements[index];
        if (IsValid(element) == false || (element.Parent != kRoot && element.Parent >= index))
        {
            return Status::InvalidDescription;
        }
        // Multiplicative hash, bounded open addressing. IDs may be arbitrary values.
        usize slot = static_cast<usize>((element.Id ^ (element.Id >> 32)) * 11400714819323198485ULL) &
                     (mState->Ids.GetSize() - 1);
        while (mState->Ids[slot] != 0 && mState->Ids[slot] != element.Id)
        {
            slot = (slot + 1) & (mState->Ids.GetSize() - 1);
        }
        if (mState->Ids[slot] != 0)
        {
            return Status::DuplicateId;
        }
        mState->Ids[slot] = element.Id;
        if (element.Name.GetSize() > MAXIMUM_SEMANTIC_BYTES ||
            element.Value.GetSize() > MAXIMUM_SEMANTIC_BYTES - element.Name.GetSize() ||
            IsValidText(element.Name) == false || IsValidText(element.Value) == false)
        {
            return Status::InvalidDescription;
        }
        buffer.Elements[index] = element;
        buffer.Elements[index].Name = {};
        buffer.Elements[index].Value = {};
        buffer.Cursors[index] = 0;
        Rect parent = viewport.Bounds;
        Rect clip = viewport.Bounds;
        bool isVisible = element.Visible;
        bool isEnabled = element.Enabled;
        ElementInteraction interaction;
        interaction.IsInScope = options.Modal == 0;
        Flow flow = Flow::Overlay;
        if (element.Parent != kRoot)
        {
            const auto& parentBox = buffer.Boxes[element.Parent];
            const auto& parentElement = buffer.Elements[element.Parent];
            parent = parentBox.Bounds;
            const auto padding = parentElement.Placement.Padding;
            parent.X += padding;
            parent.Y += padding;
            parent.Width = Max(0.0f, parent.Width - 2 * padding);
            parent.Height = Max(0.0f, parent.Height - 2 * padding);
            clip = parentElement.ClipChildren ? Intersect(parentBox.Clip, parentBox.Bounds) : parentBox.Clip;
            // Visibility propagates from the authored parent, not its clipped geometry:
            // unclipped children may remain visible outside an offscreen parent.
            isVisible = isVisible == true && parentElement.Visible == true;
            isEnabled = isEnabled == true && parentBox.Enabled == true;
            interaction = buffer.Interactions[element.Parent];
            if (parentElement.ScrollMaximum > 0)
            {
                interaction.ScrollPanel = element.Parent;
            }
            flow = parentElement.Placement.Children;
        }
        const auto& layout = element.Placement;
        Rect bounds;
        bounds.Width = ResolveLength(layout.Width, parent.Width);
        bounds.Height = ResolveLength(layout.Height, parent.Height);
        bounds.X = parent.X + layout.OffsetX + ResolveAlignment(layout.Horizontal, parent.Width - bounds.Width);
        bounds.Y = parent.Y + layout.OffsetY + ResolveAlignment(layout.Vertical, parent.Height - bounds.Height);
        if (element.Parent != kRoot && isVisible == true && flow != Flow::Overlay)
        {
            auto& cursor = buffer.Cursors[element.Parent];
            if (flow == Flow::Row)
            {
                bounds.X = parent.X + layout.OffsetX + cursor;
            }
            else
            {
                bounds.Y = parent.Y + layout.OffsetY + cursor;
            }
            cursor +=
                (flow == Flow::Row ? bounds.Width : bounds.Height) + buffer.Elements[element.Parent].Placement.Gap;
            if (IsFinite(cursor) == false)
            {
                return Status::InvalidDescription;
            }
        }
        if (element.Parent != kRoot)
        {
            bounds.Y -= buffer.Elements[element.Parent].ScrollOffset;
        }
        if (IsValid(parent) == false || IsValid(bounds) == false)
        {
            return Status::InvalidDescription;
        }
        const auto painted = Intersect(bounds, clip);
        // Store inherited authored visibility for the next descendant.
        buffer.Elements[index].Visible = isVisible;
        const bool isOnScreen = isVisible == true && painted.Width > 0 && painted.Height > 0;
        buffer.Boxes[index] = {element.Id, bounds, clip, element.SemanticRole, isOnScreen, isEnabled};
        if (element.Id == options.Modal)
        {
            if (element.SemanticRole != Role::Dialog || isOnScreen == false || isEnabled == false)
            {
                return Status::InvalidDescription;
            }
            hasModal = true;
            interaction.IsInScope = true;
            interaction.SemanticAncestor = 0;
        }
        if (interaction.IsInScope == true && isVisible == true && element.SemanticRole != Role::Decoration)
        {
            SemanticBytes& storage = buffer.Text[buffer.SemanticCount];
            buffer.Semantics[buffer.SemanticCount++] =
            {
                .Id = element.Id,
                .Parent = interaction.SemanticAncestor,
                .SemanticRole = element.SemanticRole,
                .Bounds = painted,
                .IsEnabled = isEnabled,
                .Name = CopyText(storage.GetData(), element.Name),
                .Value = CopyText(storage.GetData() + element.Name.GetSize(), element.Value),
            };
            interaction.SemanticAncestor = element.Id;
        }
        buffer.Interactions[index] = interaction;
        if (isOnScreen == true && element.Fill.A > 0)
        {
            buffer.Paint[buffer.PaintCount++] = {element.Id, painted, element.Fill, clip};
        }
    }
    if (hasModal == false)
    {
        return Status::InvalidDescription;
    }
    buffer.Count = elements.GetSize();
    buffer.Options = options;
    if (options.Cancel != 0)
    {
        const usize cancel = buffer.Find(options.Cancel);
        if (options.Modal == 0 || cancel == kRoot || buffer.Interactions[cancel].IsInScope == false ||
            buffer.Boxes[cancel].SemanticRole != Role::Button)
        {
            return Status::InvalidDescription;
        }
    }

    const WidgetId previousModal = mState->Buffers[mState->Current].Options.Modal;
    mState->Current = 1 - mState->Current;
    if (options.Modal != previousModal)
    {
        if (options.Modal != 0)
        {
            if (previousModal == 0)
            {
                mState->Opener = mState->Focus;
            }
            mState->Fallback = options.FallbackFocus;
            mState->Focus = buffer.RecoverFocus(options.InitialFocus);
        }
        else
        {
            const WidgetId target =
                buffer.CanFocus(buffer.Find(mState->Opener)) == true ? mState->Opener : mState->Fallback;
            mState->Focus = buffer.RecoverFocus(target);
            mState->Opener = 0;
            mState->Fallback = 0;
        }
        mState->Capture = 0;
    }
    else if (buffer.CanFocus(buffer.Find(mState->Focus)) == false)
    {
        mState->Focus = options.Modal == 0 ? 0 : buffer.RecoverFocus(options.InitialFocus);
    }
    if (buffer.CanFocus(buffer.Find(mState->Capture)) == false)
    {
        mState->Capture = 0;
    }
    ++mState->Revision;
    // Ownership survives publication, even if the original target or modal is gone.
    return Status::Ok;
}

uint64 Context::GetRevision() const noexcept
{
    return mState == nullptr ? 0 : mState->Revision;
}

BorrowedView<const SemanticNode> Context::GetSemanticNodes() const noexcept
{
    if (mState == nullptr)
    {
        return {};
    }
    const State::Buffer& buffer = mState->Buffers[mState->Current];
    return {buffer.Semantics.GetData(), buffer.SemanticCount};
}

WidgetId Context::GetFocused() const noexcept
{
    return mState == nullptr ? 0 : mState->Focus;
}

WidgetId Context::GetHeld() const noexcept
{
    return mState == nullptr ? 0 : mState->Capture;
}

std::span<const LayoutBox> Context::GetLayout() const noexcept
{
    if (mState == nullptr)
    {
        return {};
    }
    const auto& buffer = mState->Buffers[mState->Current];
    return {buffer.Boxes.GetData(), buffer.Count};
}
std::span<const PaintCommand> Context::GetPaintCommands() const noexcept
{
    if (mState == nullptr)
    {
        return {};
    }
    const auto& buffer = mState->Buffers[mState->Current];
    return {buffer.Paint.GetData(), buffer.PaintCount};
}
Stats Context::GetStats() const noexcept
{
    return {GetLayout().size(), GetPaintCommands().size(), GetLayout().size()};
}
bool Context::TryFocus(WidgetId id) noexcept
{
    if (mState == nullptr)
    {
        return false;
    }
    const State::Buffer& buffer = mState->Buffers[mState->Current];
    if (id == 0 ? buffer.Options.Modal != 0 : buffer.CanFocus(buffer.Find(id)) == false)
    {
        return false;
    }
    mState->Focus = id;
    return true;
}

void Context::CancelInput() noexcept
{
    if (mState == nullptr)
    {
        return;
    }
    mState->Capture = 0;
    mState->IsPointerOwned = false;
    mState->Focus = 0;
    mState->HasControlOverflow = false;
    for (uint64& control : mState->Controls)
    {
        control = 0;
    }
}

InputResult Context::Route(Event event) noexcept
{
    if (mState == nullptr)
    {
        return {};
    }
    if (event.Kind == EventKind::FocusLost)
    {
        // The host window stopped receiving input. Its held controls and pointer capture end without
        // release edges, but logical focus stays so input resumes at the same control when focus returns.
        mState->Capture = 0;
        mState->IsPointerOwned = false;
        mState->HasControlOverflow = false;
        for (uint64& control : mState->Controls)
        {
            control = 0;
        }
        InputResult result;
        result.Focused = mState->Focus;
        return result;
    }
    if (event.Phase == ControlPhase::Pulse)
    {
        return mState->RouteAction(event);
    }
    InputResult result;
    result.Focused = mState->Focus;
    if (event.Control == 0 || event.Phase > ControlPhase::Release)
    {
        return result;
    }
    usize slot = MAXIMUM_OWNED_CONTROLS;
    for (usize index = 0; index < MAXIMUM_OWNED_CONTROLS; ++index)
    {
        uint64& control = mState->Controls[index];
        if (control == event.Control)
        {
            result.Consumed = true;
            if (event.Phase == ControlPhase::Release)
            {
                control = 0;
            }
            if (event.Phase == ControlPhase::Repeat &&
                (IsDirectional(event.Kind) == true || event.Kind == EventKind::TextInput ||
                 event.Kind == EventKind::Scroll))
            {
                result = mState->RouteAction(event);
                result.Consumed = true;
            }
            return result;
        }
        if (control == 0 && slot == MAXIMUM_OWNED_CONTROLS)
        {
            slot = index;
        }
    }
    if (mState->HasControlOverflow == true)
    {
        result.Consumed = true;
        return result;
    }
    if (event.Phase != ControlPhase::Press)
    {
        return result;
    }
    if (slot == MAXIMUM_OWNED_CONTROLS)
    {
        // Fail closed until the adapter resets physical input on window focus loss.
        mState->HasControlOverflow = true;
        result.Consumed = true;
        return result;
    }
    result = mState->RouteAction(event);
    if (result.Consumed == true)
    {
        mState->Controls[slot] = event.Control;
    }
    return result;
}

InputResult Context::State::RouteAction(Event event) noexcept
{
    const Buffer& buffer = Buffers[Current];
    const bool hasModal = buffer.Options.Modal != 0;
    InputResult result;
    if (event.Kind == EventKind::PointerCancel)
    {
        if (IsPointerOwned == true && event.Pointer == Pointer)
        {
            result.Consumed = true;
            Capture = 0;
            IsPointerOwned = false;
        }
    }
    else if (event.Kind == EventKind::PointerDown || event.Kind == EventKind::PointerUp)
    {
        const bool hasPosition = IsFinite(event.X) && IsFinite(event.Y);
        if (IsPointerOwned == true && event.Pointer == Pointer)
        {
            result.Consumed = true;
            if (event.Kind == EventKind::PointerUp)
            {
                const usize captured = buffer.Find(Capture);
                if (hasPosition == true && buffer.CanFocus(captured) == true &&
                    buffer.Boxes[captured].SemanticRole == Role::Button &&
                    Contains(Intersect(buffer.Boxes[captured].Bounds, buffer.Boxes[captured].Clip), event))
                {
                    result.Activated = Capture;
                }
                IsPointerOwned = false;
                Capture = 0;
            }
        }
        else if (event.Kind == EventKind::PointerDown && IsPointerOwned == false)
        {
            for (usize index = buffer.Count; hasPosition == true && index > 0; --index)
            {
                const usize candidate = index - 1;
                const LayoutBox& box = buffer.Boxes[candidate];
                const Element& element = buffer.Elements[candidate];
                if (buffer.Interactions[candidate].IsInScope == true && box.Visible == true &&
                    Contains(Intersect(box.Bounds, box.Clip), event) &&
                    (element.BlockPointer == true || IsInteractive(element.SemanticRole)))
                {
                    result.Consumed = true;
                    Capture = buffer.CanFocus(candidate) == true ? box.Id : 0;
                    if (Capture != 0)
                    {
                        Focus = Capture;
                    }
                    break;
                }
            }
            if (result.Consumed == true || hasModal == true)
            {
                result.Consumed = true;
                IsPointerOwned = true;
                Pointer = event.Pointer;
            }
        }
        else if (hasModal == true)
        {
            result.Consumed = true;
        }
    }
    else if (event.Kind == EventKind::FocusNext || event.Kind == EventKind::FocusPrevious ||
             IsDirectional(event.Kind) == true || event.Kind == EventKind::SemanticFocus)
    {
        const usize target = event.Kind == EventKind::SemanticFocus ? buffer.Find(event.Target)
                                                                    : buffer.FindNavigationTarget(Focus, event.Kind);
        result.Consumed = hasModal;
        if (buffer.CanFocus(target) == true)
        {
            Focus = buffer.Boxes[target].Id;
            result.Consumed = true;
            result.Scroll = buffer.Reveal(target);
        }
    }
    else if (event.Kind == EventKind::Activate || event.Kind == EventKind::Cancel ||
             event.Kind == EventKind::SemanticActivate || event.Kind == EventKind::TextInput)
    {
        WidgetId target = Focus;
        if (event.Kind == EventKind::Cancel)
        {
            target = buffer.Options.Cancel;
        }
        else if (event.Kind == EventKind::SemanticActivate)
        {
            target = event.Target;
        }
        result.Consumed = hasModal;
        const usize index = buffer.Find(target);
        if (buffer.CanFocus(index) == true)
        {
            const Role role = buffer.Boxes[index].SemanticRole;
            if (event.Kind == EventKind::TextInput)
            {
                result.Consumed = role == Role::TextField || hasModal == true;
            }
            else if (role == Role::Button)
            {
                result.Consumed = true;
                result.Activated = target;
                result.Scroll = buffer.Reveal(index);
                if (event.Kind == EventKind::SemanticActivate)
                {
                    Focus = target;
                }
            }
        }
    }
    else if (event.Kind == EventKind::SemanticScrollIntoView)
    {
        const usize target = buffer.Find(event.Target);
        if (target != kRoot && buffer.Interactions[target].IsInScope == true &&
            buffer.Elements[target].Visible == true && buffer.Boxes[target].SemanticRole != Role::Decoration)
        {
            result.Consumed = true;
            result.Scroll = buffer.Reveal(target);
        }
    }
    else if (event.Kind == EventKind::Scroll)
    {
        result.Consumed = hasModal;
        if (IsFinite(event.ScrollDelta) && event.Target != 0)
        {
            const usize panel = buffer.Find(event.Target);
            if (panel != kRoot && buffer.Interactions[panel].IsInScope == true && buffer.Boxes[panel].Visible == true &&
                buffer.Elements[panel].ScrollMaximum > 0)
            {
                result.Consumed = true;
                result.Scroll = RequestScroll(buffer.Elements[panel], static_cast<float64>(event.ScrollDelta));
            }
        }
        else if (IsFinite(event.X) && IsFinite(event.Y) && IsFinite(event.ScrollDelta))
        {
            for (usize index = buffer.Count; index > 0; --index)
            {
                const usize panel = index - 1;
                const Element& element = buffer.Elements[panel];
                if (element.ScrollMaximum > 0 && buffer.Interactions[panel].IsInScope == true &&
                    buffer.Boxes[panel].Visible == true && Contains(buffer.GetScrollClip(panel), event))
                {
                    result.Consumed = true;
                    result.Scroll = RequestScroll(element, static_cast<float64>(event.ScrollDelta));
                    break;
                }
            }
        }
    }
    result.Focused = Focus;
    return result;
}
} // namespace ludus::ui
