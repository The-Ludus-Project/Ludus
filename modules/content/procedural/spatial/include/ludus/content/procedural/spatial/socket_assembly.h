#pragma once

// Shared socket assembly contracts for procedural wardrobe, character and chassis
// assemblies (Generation P3). Validates unique socket IDs, normalized right-handed
// +Y-up local frames, permitted offset/angle ranges, type and compatibility masks,
// and non-overlapping clearance volumes independently of source ordering.
// Contract: docs/architecture/procedural-content-generation.md#vehicles-and-mechanical-assemblies.

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/procedural/core/generation_bytes.h>

namespace ludus::content::procedural
{
/// Largest squared-norm drift tolerated for a unit socket rotation quaternion.
inline constexpr foundation::float64 SOCKET_ROTATION_UNIT_TOLERANCE = 1e-4;
/// Most sockets accepted in one layout validation call.
inline constexpr usize MAX_ASSEMBLY_SOCKETS = 64;
/// Most socket attachments validated in one call.
inline constexpr usize MAX_SOCKET_ATTACHMENTS = 64;
/// Default maximum allowed local offset along any axis, in metres.
inline constexpr foundation::float64 DEFAULT_SOCKET_MAX_OFFSET_METRES = 10.0;
/// Full half-turn limit in radians, the largest meaningful angular deviation.
inline constexpr foundation::float64 SOCKET_MAX_ANGLE_RADIANS = foundation::math::kPi;

/// @brief Right-handed +Y-up rigid local frame in metres with a unit Hamilton quaternion.
struct SocketFrame final
{
    /// Local translation in metres.
    foundation::math::Vector3 Translation;
    /// Unit Hamilton rotation (x, y, z, w).
    foundation::math::Quaternion Rotation = foundation::math::QuaternionIdentity();

    /// Exact field equality.
    [[nodiscard]] friend constexpr bool operator==(const SocketFrame&, const SocketFrame&) noexcept = default;
};

/// @brief Permitted attachment deviation from a socket's nominal local frame.
struct TransformRange final
{
    /// Minimum local translation offset in metres along each axis.
    foundation::math::Vector3 MinimumOffset;
    /// Maximum local translation offset in metres along each axis.
    foundation::math::Vector3 MaximumOffset;
    /// Largest allowed angular deviation from the socket rotation, in radians.
    foundation::float64 MaxAngleRadians = 0;
};

/// @brief Authored attachment point owned by a rig, outfit base or chassis family.
struct SocketDescriptor final
{
    /// Nonzero persistent socket identity, unique within its layout.
    uint32 SocketId = 0;
    /// Connector semantic type (for example dorsal fin, harness, wheel hub).
    uint32 TypeId = 0;
    /// Socket frame in the parent's local coordinates (metres, right-handed +Y up).
    SocketFrame LocalFrame;
    /// Permitted attachment offset and angular deviation from LocalFrame.
    TransformRange AllowedRange;
    /// Nominal clearance radius reserved around the socket origin, in metres.
    foundation::float64 ClearanceRadiusMetres = 0;
    /// Bitmask of compatible part families; attachment requires a nonzero intersection.
    uint64 CompatibilityMask = 0;
};

/// @brief Request to attach one part to one socket with an optional local adjustment.
struct PartSocketAttachment final
{
    /// Nonzero persistent part identity.
    uint32 PartId = 0;
    /// Target socket identity inside the layout.
    uint32 SocketId = 0;
    /// Connector semantic type required by the part; must equal the socket's TypeId.
    uint32 TypeId = 0;
    /// Local adjustment relative to the socket frame.
    SocketFrame LocalOffset;
    /// Clearance radius of the attached part around its origin, in metres.
    foundation::float64 ClearanceRadiusMetres = 0;
    /// Bitmask of socket families this part supports.
    uint64 CompatibilityMask = 0;
};

/// @brief Reason a socket layout or attachment validation failed.
enum class SocketIssue : uint8
{
    /// No issue detected.
    None,
    /// A socket or part ID is zero or repeated.
    InvalidId,
    /// Two sockets share the same persistent ID.
    DuplicateSocket,
    /// An attachment references a socket absent from the layout.
    MissingSocket,
    /// Attachment connector type differs from the socket's connector type.
    TypeMismatch,
    /// Attachment and socket compatibility masks share no bit.
    IncompatibleMask,
    /// A translation or rotation contains a nonfinite or non-unit value.
    InvalidTransform,
    /// Local offset falls outside the socket's TransformRange.
    OutOfRangeOffset,
    /// Local rotation angle exceeds the socket's MaxAngleRadians.
    OutOfRangeRotation,
    /// Two attached parts have overlapping clearance spheres.
    ClearanceOverlap,
    /// Input count exceeds MAX_ASSEMBLY_SOCKETS or MAX_SOCKET_ATTACHMENTS.
    LimitExceeded,
};

/// @brief Explains one socket validation failure.
struct SocketDiagnostic final
{
    /// Failure classification.
    SocketIssue Issue = SocketIssue::None;
    /// Socket involved, when applicable.
    uint32 SocketId = 0;
    /// Primary part involved, when applicable.
    uint32 PartId = 0;
    /// Conflicting part for ClearanceOverlap, otherwise zero.
    uint32 OtherPartId = 0;
    /// Measured offending value (distance, offset or angle in metres/radians).
    foundation::float64 Value = 0;
    /// Declared limit that Value violated.
    foundation::float64 Limit = 0;
};

/// @brief Check whether a socket frame is finite and has a unit rotation.
/// @param frame Frame to test.
/// @return True when translation and rotation are finite and |q|^2 is within SOCKET_ROTATION_UNIT_TOLERANCE of one.
[[nodiscard]] bool IsValidSocketFrame(const SocketFrame& frame) noexcept;

/// @brief Compose two socket frames: apply inner first, then outer.
/// @param outer Parent frame.
/// @param inner Child offset frame.
/// @param outFrame Replaced only on Success.
/// @return True when both inputs are valid and the composed frame is finite.
[[nodiscard]] bool
TryComposeSocketFrames(const SocketFrame& outer, const SocketFrame& inner, SocketFrame& outFrame) noexcept;

/// @brief Validate socket descriptors alone (IDs, frames, ranges, radii, masks).
/// @param sockets Borrowed descriptors in any order.
/// @param outDiagnostic Receives the first failure in canonical ID order; cleared on Success.
/// @return True when every socket descriptor is valid.
[[nodiscard]] bool TryValidateSockets(foundation::BorrowedView<const SocketDescriptor> sockets,
                                      SocketDiagnostic& outDiagnostic) noexcept;

/// @brief Validate attachments against a socket layout, independent of input order.
/// @param sockets Borrowed socket layout.
/// @param attachments Borrowed part attachments in any order.
/// @param shouldCheckClearance When true, reject pairs whose clearance spheres overlap.
/// @param outDiagnostic Receives the first failure in canonical order; cleared on Success.
/// @return True when every socket and attachment passes validation.
[[nodiscard]] bool TryValidateSocketAttachments(foundation::BorrowedView<const SocketDescriptor> sockets,
                                                foundation::BorrowedView<const PartSocketAttachment> attachments,
                                                bool shouldCheckClearance,
                                                SocketDiagnostic& outDiagnostic) noexcept;

/// @brief Write a canonical socket frame to a little-endian byte stream.
void WriteSocketFrame(GenerationByteWriter& inoutWriter, const SocketFrame& frame) noexcept;

/// @brief Read a canonical socket frame from a little-endian byte stream.
[[nodiscard]] SocketFrame ReadSocketFrame(GenerationByteReader& inoutReader) noexcept;
} // namespace ludus::content::procedural
