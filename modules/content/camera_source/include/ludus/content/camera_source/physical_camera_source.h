#pragma once

// JSON form of a physical camera: the `physical` block of a scene source camera, a World level's start view and a
// sequence camera track. Member names equal GetPhysicalCameraSettingName, so a diagnostic names the member to edit.
// The block is documented in docs/architecture/scene-source-format.md#physical-camera.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/gameplay/camera/physical_camera.hpp>

#include <span>
#include <string_view>

namespace ludus::content::camera_source
{
/// Name of the block's member in its owning camera object.
inline constexpr std::string_view PHYSICAL_CAMERA_MEMBER = "physical";
/// Bytes that always suffice for WritePhysicalCamera.
inline constexpr foundation::usize MAX_PHYSICAL_CAMERA_JSON_BYTES = 4096;
/// Capacity of a member path inside the block.
inline constexpr foundation::usize MAX_PHYSICAL_CAMERA_MEMBER_BYTES = 95;
/// Capacity of a diagnostic message.
inline constexpr foundation::usize MAX_PHYSICAL_CAMERA_MESSAGE_BYTES = 255;

/// Outcome of reading or writing a block.
enum class PhysicalCameraSourceStatus : foundation::uint8
{
    /// The settings or bytes were written.
    Success,
    /// The text is not JSON, or a member is unknown, missing or of the wrong type.
    Malformed,
    /// A well-formed value is outside its range or contradicts another member.
    InvalidValue,
    /// The output buffer is too small.
    CapacityExceeded,
};

/// First failure found in a block.
struct PhysicalCameraSourceError final
{
    /// Success until a failure is recorded.
    PhysicalCameraSourceStatus Status = PhysicalCameraSourceStatus::Success;
    /// Path of the member to edit relative to the block, for example "lens.f_number"; empty for the block itself.
    foundation::StaticString<MAX_PHYSICAL_CAMERA_MEMBER_BYTES> Member;
    /// What is wrong and how to repair it, without the member path.
    foundation::StaticString<MAX_PHYSICAL_CAMERA_MESSAGE_BYTES> Message;
};

/// What the vertical field of view beside a block means.
enum class VerticalFovRole : foundation::uint8
{
    /// The camera has no vertical field of view; the block must supply a focal length.
    Absent,
    /// The camera authors a vertical field of view, so a focal length in the block is a conflict.
    Authored,
    /// The camera stores a resolved vertical field of view for its other readers. It is the authored value of a block
    /// without a focal length and otherwise only a copy, which this reader ignores.
    Derived,
};

/// The vertical field of view stored beside a block.
struct CameraVerticalFov final
{
    /// How the value relates to the block's focal length.
    VerticalFovRole Role = VerticalFovRole::Absent;
    /// Total vertical field of view in radians; unused when Absent.
    foundation::float32 Radians = 0.0F;
};

/// Read and validate a block. Omitted members keep the Game default (`PhysicalCameraSettings{}`); unknown members,
/// both an exposure time and a shutter angle, and settings ValidatePhysicalCameraSettings rejects are failures.
/// Numbers narrow to binary32. No allocation or thread affinity.
/// @param block Borrowed JSON object; its document must outlive the call.
/// @param verticalFov Field of view stored beside the block.
/// @param outSettings Replaced on Success; unchanged on failure. Always valid settings.
/// @param outError Replaced on failure; unchanged on Success.
/// @return Success, Malformed for a member of the wrong type or name, or InvalidValue for a rejected setting.
[[nodiscard]] PhysicalCameraSourceStatus ReadPhysicalCamera(foundation::parsing::JsonValue block,
                                                            const CameraVerticalFov& verticalFov,
                                                            gameplay::camera::PhysicalCameraSettings& outSettings,
                                                            PhysicalCameraSourceError& outError) noexcept;

/// Parse a block from UTF-8 JSON text, then read it as ReadPhysicalCamera does. Allocates a small parse workspace.
/// @param text One JSON object of at most MAX_PHYSICAL_CAMERA_JSON_BYTES.
/// @param verticalFov Field of view stored beside the block.
/// @param outSettings Replaced on Success; unchanged on failure. Always valid settings.
/// @param outError Replaced on failure; unchanged on Success.
/// @return Malformed for text that is not one JSON object within the limits, otherwise ReadPhysicalCamera's status.
[[nodiscard]] PhysicalCameraSourceStatus ParsePhysicalCamera(std::string_view text,
                                                             const CameraVerticalFov& verticalFov,
                                                             gameplay::camera::PhysicalCameraSettings& outSettings,
                                                             PhysicalCameraSourceError& outError) noexcept;

/// Vertical field of view that a camera object stores beside a block for readers that know only a projection: the
/// authored one, or the one the focal length gives at the sensor's own desqueezed aspect. A view with another aspect
/// resolves its own from the settings.
/// @param settings Valid settings.
/// @return Total vertical field of view in radians, in (0, pi).
[[nodiscard]] foundation::float32
ComputeStoredVerticalFov(const gameplay::camera::PhysicalCameraSettings& settings) noexcept;

/// Write settings as canonical JSON text. Every section and applicable member is explicit, so a later change of a
/// default leaves a saved camera unchanged; members the authorities and policies leave unused are omitted. The vertical
/// field of view belongs to the owning camera object and is not written. Reading the text returns equal settings.
/// @param settings Valid settings; InvalidValue otherwise.
/// @param storage Receives the bytes; MAX_PHYSICAL_CAMERA_JSON_BYTES always suffice.
/// @param outText View into storage without a trailing newline; replaced only on Success.
/// @return Success, InvalidValue for invalid settings, or CapacityExceeded when storage is too small.
[[nodiscard]] PhysicalCameraSourceStatus WritePhysicalCamera(const gameplay::camera::PhysicalCameraSettings& settings,
                                                             std::span<foundation::uint8> storage,
                                                             std::string_view& outText) noexcept;

/// The number with the fewest significant decimal digits that narrows to value, as float64: 2.8, not
/// 2.799999952316284, for the binary32 nearest to 2.8. JSON writers use it to keep binary32 settings readable.
/// @param value Finite value; a nonfinite value is returned widened.
/// @return The shortest decimal as float64; converting it to float32 gives value again.
[[nodiscard]] foundation::float64 GetShortestDecimal(foundation::float32 value) noexcept;

/// Describe a rejected setting as one sentence with its value, accepted range and unit, for example
/// "0.1 is outside 0.5 to 128". The setting's name is not included; see GetPhysicalCameraSettingName.
/// @param diagnostic Diagnostic of a failed validation or resolution.
/// @param outMessage Replaced on every call.
void DescribePhysicalCameraDiagnostic(const gameplay::camera::PhysicalCameraDiagnostic& diagnostic,
                                      foundation::StaticString<MAX_PHYSICAL_CAMERA_MESSAGE_BYTES>& outMessage) noexcept;
} // namespace ludus::content::camera_source
