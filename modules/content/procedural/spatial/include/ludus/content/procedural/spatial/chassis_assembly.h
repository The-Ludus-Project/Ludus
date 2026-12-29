#pragma once

// Chassis and mechanical assembly validation with rigid-body physical aggregation
// (Generation P3). Validates attachment sockets, axle track/wheelbase/wheel-radius
// ranges, ground clearance, steering/door sweep envelopes, and aggregates mass,
// center of mass and the rotated parallel-axis inertia tensor in a common
// right-handed +Y-up metre/kilogram frame. Decorative visual edits leave handling
// and physical outputs unchanged unless a part's physical descriptor changes.
// Contract: docs/architecture/procedural-content-generation.md#vehicles-and-mechanical-assemblies.

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/core/generation_trace.h>
#include <ludus/content/procedural/spatial/socket_assembly.h>

namespace ludus::content::procedural
{
/// Version tag of serialized cooked chassis assemblies.
inline constexpr uint32 CHASSIS_BINARY_VERSION = 1;
/// Magic tag (`LCHS`) identifying a serialized cooked chassis assembly.
inline constexpr uint32 CHASSIS_BINARY_MAGIC = 0x4C434853;
/// Most parts in one chassis assembly.
inline constexpr usize MAX_CHASSIS_PARTS = 32;
/// Most axles validated in one chassis family.
inline constexpr usize MAX_CHASSIS_AXLES = 8;
/// Element count of the 3x3 column-major chassis inertia tensor.
inline constexpr usize CHASSIS_INERTIA_ELEMENT_COUNT = 9;
/// Smallest admitted mass for a physical part, in kilograms.
inline constexpr foundation::float64 MIN_CHASSIS_PART_MASS_KG = 1e-3;
/// Relative tolerance used when checking the inertia tensor triangle inequalities.
inline constexpr foundation::float64 CHASSIS_INERTIA_TOLERANCE = 1e-9;

/// @brief Functional role of a part inside a chassis assembly.
enum class ChassisPartKind : uint8
{
    /// Primary structural body or frame.
    Frame,
    /// Fixed rolling wheel.
    Wheel,
    /// Steerable wheel swept by MaxSteerAngleRadians around +Y.
    SteeringWheel,
    /// Articulated hatch or door with a swept clearance volume.
    Door,
    /// Cargo or equipment module contributing mass and inertia.
    Cargo,
    /// Cosmetic trim; visual mesh/material edits never alter physics unless Mass changes.
    Decorative,
};

/// @brief Physical mass properties in a part's local frame (SI units: kg, m, kg*m^2).
struct MassProperties final
{
    /// Part mass in kilograms (must be finite and >= MIN_CHASSIS_PART_MASS_KG).
    foundation::float64 MassKg = 0;
    /// Center of mass in the part's local coordinates, in metres.
    foundation::math::Vector3d CenterOfMassLocal;
    /// Principal diagonal moments of inertia (Ixx, Iyy, Izz) about CenterOfMassLocal, in kg*m^2.
    foundation::math::Vector3d PrincipalInertiaLocal;
};

/// @brief One chassis part combining socket attachment, visual reference and physical descriptor.
struct ChassisPartDescriptor final
{
    /// Nonzero persistent part identity.
    uint32 PartId = 0;
    /// Human-readable part label.
    ResourceId Name;
    /// Functional classification.
    ChassisPartKind Kind = ChassisPartKind::Frame;
    /// Target socket identity inside the chassis family.
    uint32 SocketId = 0;
    /// Connector type expected on the target socket.
    uint32 SocketTypeId = 0;
    /// Visual mesh ID (excluded from physical digest so decorative swaps preserve physics).
    uint32 VisualMeshId = 0;
    /// Visual material ID (excluded from physical digest).
    uint32 VisualMaterialId = 0;
    /// Part mass properties in local coordinates.
    MassProperties Mass;
    /// Wheel outer radius in metres (used for Wheel and SteeringWheel).
    foundation::float64 WheelRadiusMetres = 0;
    /// Maximum vertical suspension travel in metres (used for Wheel and SteeringWheel).
    foundation::float64 SuspensionTravelMetres = 0;
    /// Maximum steering angle about +Y in radians (used for SteeringWheel).
    foundation::float64 MaxSteerAngleRadians = 0;
    /// Conservative sweep clearance radius in metres (used for clearance overlap tests).
    foundation::float64 SweepRadiusMetres = 0;
    /// Local offset relative to the target socket frame.
    SocketFrame AttachmentOffset;
    /// Bitmask of compatible socket families.
    uint64 CompatibilityMask = 0;
};

/// @brief One axle pairing a left and right wheel socket with dimensional constraints.
struct ChassisAxleSpec final
{
    /// Nonzero persistent axle identity.
    uint32 AxleId = 0;
    /// Socket holding the left wheel.
    uint32 LeftSocketId = 0;
    /// Socket holding the right wheel.
    uint32 RightSocketId = 0;
    /// Minimum permitted left-to-right wheel spacing, in metres.
    foundation::float64 MinTrackMetres = 0;
    /// Maximum permitted left-to-right wheel spacing, in metres.
    foundation::float64 MaxTrackMetres = 0;
    /// Minimum permitted wheel radius on this axle, in metres.
    foundation::float64 MinWheelRadiusMetres = 0;
    /// Maximum permitted wheel radius on this axle, in metres.
    foundation::float64 MaxWheelRadiusMetres = 0;
};

/// @brief Complete authored chassis family input validated and aggregated by TryAssembleChassis.
struct ChassisFamilySpec final
{
    /// Nonzero persistent chassis family identity.
    uint32 FamilyId = 0;
    /// Minimum longitudinal wheelbase between extreme axles, in metres.
    foundation::float64 MinWheelbaseMetres = 0;
    /// Maximum longitudinal wheelbase between extreme axles, in metres.
    foundation::float64 MaxWheelbaseMetres = 0;
    /// Minimum permitted vertical clearance between frame bottom and ground plane (Y = 0), in metres.
    foundation::float64 MinGroundClearanceMetres = 0;
    /// Nominal ground clearance Y coordinate of the chassis frame origin above Y = 0, in metres.
    foundation::float64 FrameHeightMetres = 0;
    /// Attachment sockets in any order.
    foundation::Array<SocketDescriptor> Sockets;
    /// Axle definitions in any order.
    foundation::Array<ChassisAxleSpec> Axles;
    /// Attached parts in any order.
    foundation::Array<ChassisPartDescriptor> Parts;
};

/// @brief Classification of a chassis assembly validation failure.
enum class ChassisIssue : uint8
{
    /// No issue detected.
    None,
    /// Socket descriptor or attachment validation failed.
    InvalidSocket,
    /// Mass is nonfinite or below MIN_CHASSIS_PART_MASS_KG.
    InvalidMass,
    /// Inertia components are nonfinite, nonpositive or violate the triangle inequality.
    InvalidInertia,
    /// Axle references missing sockets or lacks a wheel part.
    InvalidAxle,
    /// Longitudinal wheelbase falls outside [MinWheelbaseMetres, MaxWheelbaseMetres].
    InvalidWheelbase,
    /// Axle track width falls outside [MinTrackMetres, MaxTrackMetres].
    InvalidTrack,
    /// Wheel radius or suspension travel is invalid or out of axle limits.
    InvalidWheelRadius,
    /// Chassis ground clearance falls below MinGroundClearanceMetres.
    GroundClearance,
    /// Two parts' swept clearance volumes overlap.
    SweepOverlap,
    /// Chassis lacks a Frame part.
    MissingFrame,
    /// Duplicate ID detected.
    DuplicateId,
    /// Input count exceeds a chassis policy limit.
    LimitExceeded,
};

/// @brief Explains a rejected chassis assembly.
struct ChassisDiagnostic final
{
    /// Failure classification.
    ChassisIssue Issue = ChassisIssue::None;
    /// Primary part or axle ID involved.
    uint32 PartId = 0;
    /// Conflicting part ID for SweepOverlap.
    uint32 OtherPartId = 0;
    /// Socket ID involved, when applicable.
    uint32 SocketId = 0;
    /// Measured value.
    foundation::float64 Value = 0;
    /// Declared limit that Value violated.
    foundation::float64 Limit = 0;
    /// Human-readable diagnostic message.
    MessageText Message;
};

/// @brief Aggregated rigid-body properties in the common chassis coordinate frame.
struct ChassisPhysicsSummary final
{
    /// Total mass in kilograms.
    foundation::float64 TotalMassKg = 0;
    /// Combined center of mass in chassis coordinates (metres).
    foundation::math::Vector3d CenterOfMassChassis;
    /// Symmetric 3x3 inertia tensor about CenterOfMassChassis in column-major order (kg*m^2).
    foundation::StaticArray<foundation::float64, CHASSIS_INERTIA_ELEMENT_COUNT> InertiaTensorChassis{};
};

/// @brief Validated immutable chassis assembly product.
struct CookedChassisAssembly final
{
    /// Chassis family ID.
    uint32 FamilyId = 0;
    /// Longitudinal wheelbase between extreme axles, in metres.
    foundation::float64 WheelbaseMetres = 0;
    /// Computed vertical clearance above the ground plane at full suspension compression, in metres.
    foundation::float64 MinGroundClearanceMetres = 0;
    /// Aggregated mass, center of mass and inertia tensor.
    ChassisPhysicsSummary Physics;
    /// SHA-256 over the canonical physical assembly (invariant under visual mesh/material edits and input reordering).
    GenerationDigest PhysicsDigest;
    /// Resolved parts sorted in ascending PartId order.
    foundation::Array<ChassisPartDescriptor> ResolvedParts;
};

/// @brief Validate sockets, axles, clearances and aggregate rigid-body mass properties.
/// @param family Authored chassis specification.
/// @param outAssembly Replaced only on Success.
/// @param outDiagnostic Populated on failure; cleared on Success.
/// @return Success, InvalidInput or ConstraintFailed on physical/clearance rejection.
[[nodiscard]] GenerationStatus TryAssembleChassis(const ChassisFamilySpec& family,
                                                  CookedChassisAssembly& outAssembly,
                                                  ChassisDiagnostic& outDiagnostic) noexcept;

/// @brief Serialize a cooked chassis assembly field-by-field in little-endian byte order.
[[nodiscard]] GenerationStatus TryWriteChassisBinary(const CookedChassisAssembly& assembly,
                                                     GenerationByteWriter& outWriter) noexcept;

/// @brief Deserialize and verify a cooked chassis assembly.
[[nodiscard]] GenerationStatus TryReadChassisBinary(foundation::BorrowedView<const uint8> bytes,
                                                    CookedChassisAssembly& outAssembly) noexcept;
} // namespace ludus::content::procedural
