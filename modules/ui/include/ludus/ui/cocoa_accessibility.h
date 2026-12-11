#pragma once

#include <ludus/foundation/base/config.h>

#include <ludus/ui/context.h>

namespace ludus::ui
{
/// macOS accessibility projection for one runtime UI surface. All methods and host actions run on the main thread.
/// Attach to a view whose accessibility children are owned by the application. The bridge owns one child view and
/// does not own the window. When the host view is first responder, the bridge can forward native keyboard focus to
/// the retained control or bound editor. Detach before destroying the view or event callback context.
class CocoaAccessibility final
{
public:
    /// Host adapter called for a native focus or button action. Return true if the current UI accepted it.
    using RouteEvent = bool (*)(void* contextOrNull, Event event) noexcept;

    /// An unattached bridge, valid on every platform.
    CocoaAccessibility() noexcept = default;
#if defined(LUDUS_PLATFORM_MACOS)
    /// Detach and release native elements.
    ~CocoaAccessibility() noexcept;
#else
    /// Destroy the unattached bridge on platforms without AppKit.
    ~CocoaAccessibility() noexcept = default;
#endif
    /// The installed native view has one bridge owner.
    CocoaAccessibility(const CocoaAccessibility&) = delete;
    /// A bridge cannot copy another bridge's installed native view.
    CocoaAccessibility& operator=(const CocoaAccessibility&) = delete;
    /// Retain the bridge at a fixed ownership boundary while its native view is installed.
    CocoaAccessibility(CocoaAccessibility&&) = delete;
    /// The native attachment and its callback cannot transfer between bridge instances.
    CocoaAccessibility& operator=(CocoaAccessibility&&) = delete;

    /// Attach to a borrowed NSView using its logical point coordinates. Returns InvalidState off macOS or if already
    /// attached. Returns InvalidDescription for null view/callback. The adapter borrows the callback context.
    [[nodiscard]] Status TryAttach(void* viewOrNull, RouteEvent routeOrNull, void* contextOrNull) noexcept;
    /// Release the adapter's native child view and invalidate requests from previously published elements.
    void Detach() noexcept;
    /// Project the current tree without retaining any borrowed semantic views. Announce changes to existing Status
    /// nodes by stable ID without changing focus. Offscreen controls may request focus through the ordinary UI route.
    void Publish(const Context& context) noexcept;
    /// Bind one native editing view to the TextField with this ID. The view participates in AppKit text input and
    /// accessibility value/selection. The bridge reparents it only while the field is visible.
    /// Pass null and zero to clear the binding. The native editing view is retained until unbound or detached.
    void BindTextField(WidgetId id, void* viewOrNull) noexcept;

#if defined(LUDUS_PLATFORM_MACOS)
private:
    void* mContainerOrNull = nullptr;
#endif
};
} // namespace ludus::ui
