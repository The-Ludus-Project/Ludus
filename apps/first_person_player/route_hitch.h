#pragma once

#include <ludus/foundation/base/types.h>

#include <string_view>

namespace ludus::first_person
{
enum class RouteHitchSite : foundation::uint8
{
    Control,
    Idle,
    Doorway,
};

// Standalone opt-in capture for the existing deterministic native route fixture.
[[nodiscard]] bool ParseRouteHitchSite(std::string_view name, RouteHitchSite& outSite) noexcept;
[[nodiscard]] bool BeginRouteHitchCapture() noexcept;
class RouteHitchTrial final
{
public:
    explicit RouteHitchTrial(RouteHitchSite site) noexcept;
    void RecordProbe(foundation::uint32 frame, foundation::uint32 doorwayFrame) noexcept;

private:
    RouteHitchSite mSite;
    bool mHasRecordedIdle = false;
    bool mHasRecordedDoorway = false;
};
[[nodiscard]] bool RecordRouteHitchBoundary(foundation::uint32 frame) noexcept;
[[nodiscard]] bool FinishRouteHitchCapture(bool didComplete, std::string_view path) noexcept;
} // namespace ludus::first_person
