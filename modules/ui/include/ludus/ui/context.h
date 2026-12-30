#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>

#include <span>

namespace ludus::ui
{
using foundation::float32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

using WidgetId = uint64; // Nonzero, application-owned identity. Never an address or display string.
inline constexpr usize kRoot = static_cast<usize>(-1);

struct Rect final
{
    float32 X = 0;
    float32 Y = 0;
    float32 Width = 0;
    float32 Height = 0;
};
struct Color final
{
    float32 R = 0;
    float32 G = 0;
    float32 B = 0;
    float32 A = 0; ///< Straight alpha, linear RGB. Backend performs attachment conversion.
};
enum class Unit : uint8
{
    Pixels,
    Fraction
};
struct Length final
{
    float32 Value = 0;
    Unit Units = Unit::Pixels;
};
enum class Align : uint8
{
    Start,
    Center,
    End
};
enum class Flow : uint8
{
    Overlay,
    Row,
    Column
};
enum class Role : uint8
{
    Decoration, ///< Layout or paint only; omitted from the semantic tree.
    Button,     ///< Focusable action.
    Group,      ///< Named semantic grouping.
    Dialog,     ///< Named grouping eligible to be the active modal.
    Text,       ///< Readable static text.
    TextField,  ///< Focusable editable value.
    Status      ///< Game-owned feedback which a native adapter may announce.
};
struct Layout final
{
    Length Width;
    Length Height;
    float32 OffsetX = 0;
    float32 OffsetY = 0;
    Align Horizontal = Align::Start;
    Align Vertical = Align::Start;
    Flow Children = Flow::Overlay;
    float32 Padding = 0;
    float32 Gap = 0;
};
struct Element final
{
    WidgetId Id = 0;
    usize Parent = kRoot; ///< Parent's index must precede this element. Submission order is paint order.
    Layout Placement;
    Color Fill;
    Role SemanticRole = Role::Decoration;
    bool Visible = true;
    bool Enabled = true;
    bool ClipChildren = true;
    bool BlockPointer = false; ///< Decorations are input-transparent unless explicitly blocking.
    /// Semantic UTF-8 name. Copy takes place during TrySetDocument.
    foundation::BorrowedView<const char> Name;
    /// Semantic UTF-8 value. Copy takes place during TrySetDocument.
    foundation::BorrowedView<const char> Value;
    /// Applied vertical offset in logical pixels. The game republishes a requested offset.
    float32 ScrollOffset = 0;
    /// Largest accepted offset in logical pixels. A positive value establishes a clipped scroll panel.
    float32 ScrollMaximum = 0;
};
struct Viewport final
{
    Rect Bounds; ///< Logical pixels, top-left origin, +Y down; caller has removed safe-area insets.
};
struct LayoutBox final
{
    WidgetId Id = 0;
    Rect Bounds;
    Rect Clip;
    Role SemanticRole = Role::Decoration;
    bool Visible = false;
    bool Enabled = false;
};
/// Options copied on successful publication. IDs are from the submitted document.
struct DocumentOptions final
{
    WidgetId Modal = 0;        ///< Active Dialog, or zero for unrestricted interaction.
    WidgetId InitialFocus = 0; ///< Preferred child on opening. The first eligible control is the default.
    WidgetId FallbackFocus =
        0;               ///< Preferred recovery if the opener disappears. The first eligible control is the default.
    WidgetId Cancel = 0; ///< Optional active modal button invoked by the Cancel command.
};

/// One meaningful element, in submission order. Decorative wrappers do not create nodes.
struct SemanticNode final
{
    WidgetId Id = 0;                            ///< Stable authored identity.
    WidgetId Parent = 0;                        ///< Nearest meaningful ancestor in the active scope, or zero.
    Role SemanticRole = Role::Decoration;       ///< Native adapters map this to the host role.
    Rect Bounds;                                ///< Visible portion in logical pixels. May be empty in a scroll panel.
    bool IsEnabled = false;                     ///< Effective enabled state, including inheritance.
    foundation::BorrowedView<const char> Name;  ///< Counted UTF-8; borrowed from the Context snapshot.
    foundation::BorrowedView<const char> Value; ///< Counted UTF-8; borrowed from the Context snapshot.
};

struct PaintCommand final
{
    WidgetId Id = 0;
    Rect Bounds; ///< Already intersected with Clip. Solid rectangles only in U0.
    Color Fill;
    /// Effective ancestor and viewport clip in logical pixels, identical to the clip hit testing uses.
    /// Render adapters derive the command's scissor from it; Bounds never extends outside it.
    Rect Clip;
};
enum class Status : uint8
{
    Ok,
    InvalidState,
    InvalidDescription,
    DuplicateId,
    CapacityExceeded,
    OutOfMemory
};
enum class EventKind : uint8
{
    PointerDown,
    PointerUp,
    PointerCancel,
    FocusNext,
    FocusPrevious,
    Activate,
    /// The host stopped receiving input, for example because its window lost key focus. Held controls and pointer
    /// capture end without release edges; the focused control is kept so input resumes there when focus returns.
    FocusLost,
    FocusLeft,              ///< Move in the indicated screen-space direction.
    FocusRight,             ///< Move in the indicated screen-space direction.
    FocusUp,                ///< Move in the indicated screen-space direction.
    FocusDown,              ///< Move in the indicated screen-space direction.
    Cancel,                 ///< Invoke the active modal's declared cancel action.
    Scroll,                 ///< Scroll the containing panel at X and Y by ScrollDelta.
    SemanticFocus,          ///< Focus the requested semantic Target in the active scope.
    SemanticActivate,       ///< Invoke the requested button by stable Target.
    SemanticScrollIntoView, ///< Reveal a meaningful Target without moving keyboard focus.
    TextInput               ///< Own an editing or IME gesture for the focused field.
};
/// Phase of an independently identified keyboard or controller control.
enum class ControlPhase : uint8
{
    Pulse,  ///< A complete or synthetic action with no physical release.
    Press,  ///< A new physical press.
    Repeat, ///< An optional repeat of an already owned press.
    Release ///< Ends the physical gesture without issuing an action.
};
struct Event final
{
    EventKind Kind = EventKind::PointerCancel;
    float32 X = 0;
    float32 Y = 0;
    uint32 Pointer = 0;
    /// Nonzero stable physical control identity for Press/Repeat/Release. Include the device in the ID.
    uint64 Control = 0;
    ControlPhase Phase = ControlPhase::Pulse; ///< Physical ownership policy for non-pointer events.
    WidgetId Target = 0;                      ///< Stable identity for semantic events.
    float32 ScrollDelta = 0;                  ///< Logical pixels; positive shows content farther down.
};
/// Proposed scroll position, to be applied by the game on the next document submission.
struct ScrollRequest final
{
    WidgetId Panel = 0; ///< Zero when no scroll is requested.
    float32 Offset = 0; ///< Absolute offset in logical pixels.
};
struct InputResult final
{
    bool Consumed = false;
    WidgetId Activated = 0; ///< Apply game commands after Route returns; no reentrant callbacks.
    WidgetId Focused = 0;
    ScrollRequest Scroll{}; ///< Proposed offset from scrolling or revealing new focus.
};
struct Stats final
{
    usize Elements = 0;
    usize PaintCommands = 0;
    usize LayoutVisits = 0;
};

/// @brief One main-thread context per surface.
///
/// Initialization allocates bounded storage; document resolution/input never allocate. Documents are copied, with
/// no borrows retained. Failure preserves the last committed layout and input state. Spans expire on the next
/// successful TrySetDocument or context destruction.
class Context final
{
public:
    Context() noexcept = default;
    ~Context() noexcept;
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;
    [[nodiscard]] Status TryInitialize(usize capacity) noexcept;
    [[nodiscard]] Status TrySetDocument(std::span<const Element> elements, Viewport viewport) noexcept;
    /// Publish UI with an optional modal scope. Names and values are copied and validated as UTF-8.
    /// Each element admits up to MAXIMUM_SEMANTIC_BYTES combined. Failure preserves all live state.
    [[nodiscard]] Status TrySetDocument(foundation::BorrowedView<const Element> elements,
                                        Viewport viewport,
                                        DocumentOptions options) noexcept;
    /// Active semantic tree. The view and its text expire on the next successful publication or destruction.
    [[nodiscard]] foundation::BorrowedView<const SemanticNode> GetSemanticNodes() const noexcept;
    /// Stable ID of the focused control, or zero, sampled independently of the semantic tree.
    [[nodiscard]] WidgetId GetFocused() const noexcept;
    /// Stable ID of the control a pointer is holding, or zero. Draw it differently so a press is visible before its
    /// release activates it. The hold ends on release, PointerCancel, FocusLost, CancelInput, a change of modal, or
    /// when the control is removed or disabled. Pointer movement is not tracked, so a pointer dragged off the control
    /// still holds it until release. Keyboard and controller activation is immediate and never holds a control.
    [[nodiscard]] WidgetId GetHeld() const noexcept;
    /// Monotonic document revision, starting at zero and incrementing on every successful TrySetDocument.
    [[nodiscard]] uint64 GetRevision() const noexcept;
    /// Largest combined byte count of semantic name and value per element, excluding terminators.
    static constexpr usize MAXIMUM_SEMANTIC_BYTES = 512;
    [[nodiscard]] std::span<const LayoutBox> GetLayout() const noexcept;
    [[nodiscard]] std::span<const PaintCommand> GetPaintCommands() const noexcept;
    [[nodiscard]] Stats GetStats() const noexcept;
    [[nodiscard]] InputResult Route(Event event) noexcept;
    [[nodiscard]] bool TryFocus(WidgetId id) noexcept;
    /// End all input: clear focus, pointer capture and every held control. Use FocusLost instead when the host only
    /// stops receiving input for a while and the player should return to the same control.
    void CancelInput() noexcept;

private:
    struct State;
    State* mState = nullptr;
};
} // namespace ludus::ui
