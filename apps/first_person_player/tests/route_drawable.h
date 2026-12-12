#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/platform/native_window.h>

namespace ludus::first_person
{
[[nodiscard]] bool ObserveRouteDrawable(const platform::NativeWindowInfo& native) noexcept;
[[nodiscard]] bool ReportRouteDrawable(const platform::NativeWindowInfo& native, foundation::uint32 frame) noexcept;
} // namespace ludus::first_person
