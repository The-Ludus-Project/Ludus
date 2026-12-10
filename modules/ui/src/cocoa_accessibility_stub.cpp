#include <ludus/ui/cocoa_accessibility.h>

namespace ludus::ui
{
CocoaAccessibility::~CocoaAccessibility() noexcept = default;

Status CocoaAccessibility::TryAttach(void*, RouteEvent, void*) noexcept
{
    return Status::InvalidState;
}
void CocoaAccessibility::Detach() noexcept {}
void CocoaAccessibility::Publish(const Context&) noexcept {}
void CocoaAccessibility::BindTextField(WidgetId, void*) noexcept {}
} // namespace ludus::ui
