#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/graphics/rhi/profile.h>
#include <ludus/platform/native_window.h>

#include <string>

namespace ludus::graphics::rhi
{
struct ApplicationInfo final
{
    std::string Name;
    ludus::foundation::uint32 Version = 0;
};

using WindowInfo = ludus::platform::NativeWindowInfo;

/// Renderer backend selected for a session; availability depends on target and startup.
enum class Backend : ludus::foundation::uint8
{
    Vulkan,
    WebGPU,
    WebGL2,
    /// Native macOS renderer using Metal for Cocoa and headless targets.
    Metal,
    /// @brief Native Windows renderer using Direct3D 12 for Win32 and headless targets.
    ///
    /// After startup reaches Ready, use GetDeviceInfo to check whether the device
    /// enabled portable raster and compute. Use GetFormatCapabilities for each
    /// resource format and GetRayCapabilities for native ray tracing support.
    /// See docs/architecture/windows-direct3d12.md.
    Direct3D12
};
/// Browser backend policy. Native accepts only Auto, selecting Vulkan on Linux, Metal on macOS
/// and Direct3D 12 on Windows.
/// Auto attempts WebGPU (including its compatibility retry) and, only on a
/// capability/startup failure, makes exactly one WebGL 2 attempt. A forced
/// selection fails explicitly rather than silently switching backends.
enum class BackendSelection : ludus::foundation::uint8
{
    Auto,
    WebGPU,
    WebGL2
};
enum class StartupState : ludus::foundation::uint8
{
    Idle,
    Pending,
    Ready,
    Failed,
    DeviceLost
};
enum class StartupError : ludus::foundation::uint8
{
    None,
    InvalidWindow,
    InstanceUnavailable,
    AdapterUnavailable,
    DeviceUnavailable,
    SurfaceUnavailable,
    RenderingUnavailable,
    Validation,
    DeviceLost,
    GenerationExhausted,
    BackendUnavailable,
    RequirementsUnsatisfied,
};
enum class StartStatus : ludus::foundation::uint8
{
    Pending,
    Ready,
    Failed,
    Busy
};
enum class FrameStatus : ludus::foundation::uint8
{
    Ready,
    NotReady,
    InvalidState,
    Unsupported,
    Failed,
    Skipped
};
/// @brief Bounded per-backend attempt diagnostics for an Auto session.
///
/// Each attempt records whether it ran and its final error; the engine never asserts the GPU itself is unsupported.
/// QA reads these; ordinary player text does not.
struct AttemptInfo final
{
    bool Attempted = false;
    StartupError Error = StartupError::None;
    /// Required profile failure for this browser attempt; None for other outcomes.
    ProfileDiagnostic ProfileFailure;
};
/// @brief Effective limits of the implemented fullscreen API, not raw adapter limits.
///
/// Available only while Ready; zero in all other states. Sizes are bytes.
/// A dimension limit is an upper bound, not a reservation or surface guarantee.
struct DeviceCapabilities final
{
    ludus::foundation::uint32 MaxFrameDimension2D = 0;
    ludus::foundation::uint32 MaxUniformBufferSize = 0;
    ludus::foundation::uint32 UniformBufferSizeAlignment = 0;
    ludus::foundation::uint32 MaxShaders = 0;
    ludus::foundation::uint32 MaxUniformBuffers = 0;
    ludus::foundation::uint32 MaxPipelines = 0;
    ludus::foundation::uint32 MaxDrawsPerFrame = 0;
    /// True when this session admits shaders requiring native binary64 arithmetic.
    bool HasShaderFloat64 = false;
};
/// @brief Copied at Start; zero imposes no additional requirement.
///
/// Negotiation completes before Ready and before callers can create resources. Auto checks every attempt.
/// Validates enabled limits; this slice retains WebGPU's default device policy.
struct DeviceRequirements final
{
    ludus::foundation::uint32 MinFrameDimension2D = 0;
    ludus::foundation::uint32 MinUniformBufferSize = 0;
};
enum class RequirementFailure : ludus::foundation::uint8
{
    None,
    FrameDimension2D,
    UniformBufferSize,
    /// Required portable raster profile is unavailable on the negotiated device.
    PortableRaster,
    /// Required buffer compute/indirect profile is unavailable on this backend.
    Compute,
    /// A required general raster/compute limit or format/use constraint was unmet.
    Profile,
};
/// Maximum bytes for adapter selection diagnostics, including two bounded driver names
/// and instructions for resolving a conflicting selection.
inline constexpr ludus::foundation::usize MAX_ADAPTER_SELECTION_MESSAGE_BYTES = 768;

struct StartupInfo final
{
    /// The backend actually selected for this session (not merely requested).
    Backend SelectedBackend = Backend::Vulkan;
    StartupState State = StartupState::Idle;
    StartupError Error = StartupError::None;
    ludus::foundation::uint32 MaxTextureDimension2D = 0;
    BackendSelection Requested = BackendSelection::Auto;
    AttemptInfo WebGpu;
    AttemptInfo WebGL2;
    DeviceCapabilities Capabilities;
    DeviceRequirements Requirements;
    /// First unmet requirement of the final attempt; None for other failures.
    RequirementFailure UnmetRequirement = RequirementFailure::None;
    /// First unmet required profile constraint of the final attempt; preserved on failure.
    ProfileDiagnostic ProfileFailure;
    /// Details and repair for an ambiguous adapter selection. Empty on unrelated startup outcomes.
    ludus::foundation::StaticString<MAX_ADAPTER_SELECTION_MESSAGE_BYTES> AdapterSelectionMessage;
};
/// @brief Start the main-thread session using Auto backend selection.
///
/// Native Auto selects Vulkan on Linux, Metal on macOS and Direct3D 12 on Windows. Duplicate calls are
/// Busy until Shutdown, including failed/lost sessions. The window/canvas must
/// outlive the session. Browser startup is asynchronous; poll GetStartup.
[[nodiscard]] StartStatus Start(const ApplicationInfo& appInfo, const WindowInfo& windowInfo) noexcept;
/// Explicit browser backend selection. Native rejects forced browser backends.
[[nodiscard]] StartStatus
Start(const ApplicationInfo& appInfo, const WindowInfo& windowInfo, BackendSelection selection) noexcept;
[[nodiscard]] StartStatus Start(const ApplicationInfo& appInfo,
                                const WindowInfo& windowInfo,
                                BackendSelection selection,
                                const DeviceRequirements& requirements) noexcept;
[[nodiscard]] StartupInfo GetStartup() noexcept;
/// @brief Surface settings for the next frame.
///
/// Zero dimensions skip opening a frame.
/// Call only between frames after Ready; dimensions must fit negotiated limits.
/// Native Vulkan negotiates/clamps the requested extent against surface limits.
/// Browser backends set the canvas width and height to a presented target when its
/// frame begins, which clears the canvas. Platform already sizes the canvases it
/// owns. Leave any other canvas's dimensions alone: it then keeps showing the last
/// presented image until that frame.
struct FrameTarget final
{
    ludus::foundation::uint32 Width = 0;
    ludus::foundation::uint32 Height = 0;
    ludus::foundation::float64 Red = 0;
    ludus::foundation::float64 Green = 0;
    ludus::foundation::float64 Blue = 0;
    ludus::foundation::float64 Alpha = 1;
    /// False records an offscreen-only frame without acquiring, clearing or
    /// presenting the surface. Every backend supports this mode while the
    /// drawable is unavailable, including when a native window is minimized.
    /// Offscreen and presented submissions share the same frame slots and resource
    /// retirement.
    /// Dimensions still describe the logical frame extent and must be nonzero
    /// to open a frame. Surface passes and compatibility fullscreen draws are
    /// invalid in this mode; explicit texture passes and compute remain usable.
    bool ShouldPresentToSurface = true;
};
[[nodiscard]] FrameStatus SetFrameTarget(const FrameTarget& target) noexcept;
[[nodiscard]] FrameStatus BeginFrameStatus() noexcept;
[[nodiscard]] FrameStatus EndFrameStatus() noexcept;

/// Idempotent; invalidates callbacks and ordinary RHI handles before native cleanup.
/// Native interop device/read leases defer physical cleanup until consumer GPU completion
/// and final lease release. Startup remains Busy while that retirement is pending.
void Shutdown() noexcept;
} // namespace ludus::graphics::rhi
