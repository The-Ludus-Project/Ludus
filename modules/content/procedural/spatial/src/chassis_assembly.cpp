#include <ludus/content/procedural/spatial/chassis_assembly.h>

#include "internal/byte_codec.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <cmath>

namespace ludus::content::procedural
{
namespace
{
namespace math = ludus::foundation::math;
using foundation::float64;

constexpr usize MATRIX_DIM = 3;

[[nodiscard]] bool IsFiniteVector3d(const math::Vector3d& value) noexcept
{
    return math::IsFinite(value.X) && math::IsFinite(value.Y) && math::IsFinite(value.Z);
}

[[nodiscard]] const SocketDescriptor* FindSocket(foundation::BorrowedView<const SocketDescriptor> sockets,
                                                 uint32 socketId) noexcept
{
    for (usize i = 0; i < sockets.GetSize(); ++i)
    {
        if (sockets[i].SocketId == socketId)
        {
            return &sockets[i];
        }
    }
    return nullptr;
}

[[nodiscard]] const ChassisPartDescriptor* FindPartBySocket(const foundation::Array<ChassisPartDescriptor>& parts,
                                                            uint32 socketId) noexcept
{
    for (usize i = 0; i < parts.GetSize(); ++i)
    {
        if (parts[i].SocketId == socketId)
        {
            return &parts[i];
        }
    }
    return nullptr;
}

[[nodiscard]] bool IsWheelKind(ChassisPartKind kind) noexcept
{
    return kind == ChassisPartKind::Wheel || kind == ChassisPartKind::SteeringWheel;
}

[[nodiscard]] bool ValidateMassProperties(const MassProperties& mass, ChassisDiagnostic& outDiagnostic) noexcept
{
    if (math::IsFinite(mass.MassKg) == false || mass.MassKg < MIN_CHASSIS_PART_MASS_KG)
    {
        outDiagnostic.Issue = ChassisIssue::InvalidMass;
        outDiagnostic.Value = mass.MassKg;
        outDiagnostic.Limit = MIN_CHASSIS_PART_MASS_KG;
        detail::SetMessage(outDiagnostic.Message, "Part mass must be finite and at least MIN_CHASSIS_PART_MASS_KG.");
        return false;
    }
    if (IsFiniteVector3d(mass.CenterOfMassLocal) == false)
    {
        outDiagnostic.Issue = ChassisIssue::InvalidMass;
        detail::SetMessage(outDiagnostic.Message, "Part center of mass contains nonfinite values.");
        return false;
    }
    const math::Vector3d& inertia = mass.PrincipalInertiaLocal;
    if (IsFiniteVector3d(inertia) == false || inertia.X <= 0.0 || inertia.Y <= 0.0 || inertia.Z <= 0.0)
    {
        outDiagnostic.Issue = ChassisIssue::InvalidInertia;
        detail::SetMessage(outDiagnostic.Message, "Principal moments of inertia must be finite and positive.");
        return false;
    }
    const float64 scale = inertia.X + inertia.Y + inertia.Z;
    const float64 slack = CHASSIS_INERTIA_TOLERANCE * scale;
    if (inertia.X + inertia.Y + slack < inertia.Z || inertia.Y + inertia.Z + slack < inertia.X ||
        inertia.Z + inertia.X + slack < inertia.Y)
    {
        outDiagnostic.Issue = ChassisIssue::InvalidInertia;
        detail::SetMessage(outDiagnostic.Message, "Principal moments of inertia violate the triangle inequality.");
        return false;
    }
    return true;
}

[[nodiscard]] foundation::StaticArray<float64, CHASSIS_INERTIA_ELEMENT_COUNT>
RotatePrincipalInertia(const math::Vector3d& principal, const math::Quaternion& rotation) noexcept
{
    const math::Matrix3 basis = math::ToMatrix3(rotation);
    foundation::StaticArray<float64, CHASSIS_INERTIA_ELEMENT_COUNT> result{};
    const foundation::StaticArray<float64, MATRIX_DIM> diagonal{{principal.X, principal.Y, principal.Z}};
    for (usize column = 0; column < MATRIX_DIM; ++column)
    {
        for (usize row = 0; row < MATRIX_DIM; ++row)
        {
            float64 sum = 0.0;
            for (usize k = 0; k < MATRIX_DIM; ++k)
            {
                const float64 left = static_cast<float64>(basis.At(row, k));
                const float64 right = static_cast<float64>(basis.At(column, k));
                sum += left * diagonal[k] * right;
            }
            result[column * MATRIX_DIM + row] = sum;
        }
    }
    return result;
}

void AccumulateParallelAxis(foundation::StaticArray<float64, CHASSIS_INERTIA_ELEMENT_COUNT>& inoutTensor,
                            float64 massKg,
                            const math::Vector3d& offset) noexcept
{
    const float64 dotSelf = offset.X * offset.X + offset.Y * offset.Y + offset.Z * offset.Z;
    const foundation::StaticArray<float64, MATRIX_DIM> vector{{offset.X, offset.Y, offset.Z}};
    for (usize column = 0; column < MATRIX_DIM; ++column)
    {
        for (usize row = 0; row < MATRIX_DIM; ++row)
        {
            const float64 identityEntry = row == column ? 1.0 : 0.0;
            inoutTensor[column * MATRIX_DIM + row] += massKg * (dotSelf * identityEntry - vector[row] * vector[column]);
        }
    }
}

void SortPartsById(foundation::Array<ChassisPartDescriptor>& inoutParts) noexcept
{
    for (usize i = 1; i < inoutParts.GetSize(); ++i)
    {
        const ChassisPartDescriptor key = inoutParts[i];
        usize j = i;
        while (j > 0 && inoutParts[j - 1].PartId > key.PartId)
        {
            inoutParts[j] = inoutParts[j - 1];
            --j;
        }
        inoutParts[j] = key;
    }
}

[[nodiscard]] GenerationDigest ComputePhysicsDigest(const CookedChassisAssembly& assembly) noexcept
{
    GenerationByteWriter writer;
    writer.WriteUInt32(CHASSIS_BINARY_MAGIC);
    writer.WriteUInt32(CHASSIS_BINARY_VERSION);
    writer.WriteUInt32(assembly.FamilyId);
    detail::WriteFloat64(writer, assembly.WheelbaseMetres);
    detail::WriteFloat64(writer, assembly.MinGroundClearanceMetres);
    detail::WriteFloat64(writer, assembly.Physics.TotalMassKg);
    detail::WriteVector3d(writer, assembly.Physics.CenterOfMassChassis);
    for (usize i = 0; i < CHASSIS_INERTIA_ELEMENT_COUNT; ++i)
    {
        detail::WriteFloat64(writer, assembly.Physics.InertiaTensorChassis[i]);
    }
    writer.WriteUInt32(static_cast<uint32>(assembly.ResolvedParts.GetSize()));
    for (usize i = 0; i < assembly.ResolvedParts.GetSize(); ++i)
    {
        const ChassisPartDescriptor& part = assembly.ResolvedParts[i];
        // Exclude VisualMeshId and VisualMaterialId so decorative swaps preserve physics identity.
        writer.WriteUInt32(part.PartId);
        writer.WriteUInt8(static_cast<uint8>(part.Kind));
        writer.WriteUInt32(part.SocketId);
        detail::WriteFloat64(writer, part.Mass.MassKg);
        detail::WriteVector3d(writer, part.Mass.CenterOfMassLocal);
        detail::WriteVector3d(writer, part.Mass.PrincipalInertiaLocal);
        detail::WriteFloat64(writer, part.WheelRadiusMetres);
        detail::WriteFloat64(writer, part.SuspensionTravelMetres);
        detail::WriteFloat64(writer, part.MaxSteerAngleRadians);
        detail::WriteFloat64(writer, part.SweepRadiusMetres);
        WriteSocketFrame(writer, part.AttachmentOffset);
    }
    return writer.ComputeDigest();
}
} // namespace

GenerationStatus TryAssembleChassis(const ChassisFamilySpec& family,
                                    CookedChassisAssembly& outAssembly,
                                    ChassisDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (family.Parts.GetSize() > MAX_CHASSIS_PARTS || family.Axles.GetSize() > MAX_CHASSIS_AXLES ||
        family.Sockets.GetSize() > MAX_ASSEMBLY_SOCKETS)
    {
        outDiagnostic.Issue = ChassisIssue::LimitExceeded;
        detail::SetMessage(outDiagnostic.Message, "Chassis specification exceeds policy limits.");
        return GenerationStatus::InvalidInput;
    }
    if (math::IsFinite(family.MinWheelbaseMetres) == false || math::IsFinite(family.MaxWheelbaseMetres) == false ||
        family.MinWheelbaseMetres < 0.0 || family.MaxWheelbaseMetres < family.MinWheelbaseMetres ||
        math::IsFinite(family.MinGroundClearanceMetres) == false || math::IsFinite(family.FrameHeightMetres) == false ||
        family.FrameHeightMetres <= 0.0)
    {
        outDiagnostic.Issue = ChassisIssue::GroundClearance;
        detail::SetMessage(outDiagnostic.Message, "Invalid chassis wheelbase or ground-clearance envelope.");
        return GenerationStatus::InvalidInput;
    }

    foundation::Array<ChassisPartDescriptor> sortedParts;
    if (sortedParts.TryEnsureCapacity(family.Parts.GetSize()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize i = 0; i < family.Parts.GetSize(); ++i)
    {
        if (sortedParts.TryAdd(family.Parts[i]) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    SortPartsById(sortedParts);

    foundation::Array<PartSocketAttachment> attachments;
    if (attachments.TryEnsureCapacity(sortedParts.GetSize()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    bool hasFrame = false;
    for (usize i = 0; i < sortedParts.GetSize(); ++i)
    {
        const ChassisPartDescriptor& part = sortedParts[i];
        if (i > 0 && sortedParts[i - 1].PartId == part.PartId)
        {
            outDiagnostic.Issue = ChassisIssue::DuplicateId;
            outDiagnostic.PartId = part.PartId;
            detail::SetMessage(outDiagnostic.Message, "Duplicate chassis part ID.");
            return GenerationStatus::InvalidInput;
        }
        if (part.Kind == ChassisPartKind::Frame)
        {
            hasFrame = true;
        }
        if (math::IsFinite(part.SweepRadiusMetres) == false || part.SweepRadiusMetres < 0.0)
        {
            outDiagnostic.Issue = ChassisIssue::SweepOverlap;
            outDiagnostic.PartId = part.PartId;
            detail::SetMessage(outDiagnostic.Message, "Part sweep clearance radius must be finite and nonnegative.");
            return GenerationStatus::InvalidInput;
        }
        if (ValidateMassProperties(part.Mass, outDiagnostic) == false)
        {
            outDiagnostic.PartId = part.PartId;
            outDiagnostic.SocketId = part.SocketId;
            return GenerationStatus::InvalidInput;
        }
        PartSocketAttachment attachment;
        attachment.PartId = part.PartId;
        attachment.SocketId = part.SocketId;
        attachment.TypeId = part.SocketTypeId;
        attachment.LocalOffset = part.AttachmentOffset;
        attachment.ClearanceRadiusMetres = part.SweepRadiusMetres;
        attachment.CompatibilityMask = part.CompatibilityMask;
        if (attachments.TryAdd(attachment) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    if (hasFrame == false)
    {
        outDiagnostic.Issue = ChassisIssue::MissingFrame;
        detail::SetMessage(outDiagnostic.Message, "Chassis requires at least one Frame part.");
        return GenerationStatus::InvalidInput;
    }

    SocketDiagnostic socketDiagnostic;
    const foundation::BorrowedView<const SocketDescriptor> socketsView(family.Sockets.GetData(),
                                                                       family.Sockets.GetSize());
    if (TryValidateSocketAttachments(socketsView,
                                     {attachments.GetData(), attachments.GetSize()},
                                     true,
                                     socketDiagnostic) == false)
    {
        outDiagnostic.Issue = socketDiagnostic.Issue == SocketIssue::ClearanceOverlap ? ChassisIssue::SweepOverlap
                                                                                      : ChassisIssue::InvalidSocket;
        outDiagnostic.PartId = socketDiagnostic.PartId;
        outDiagnostic.OtherPartId = socketDiagnostic.OtherPartId;
        outDiagnostic.SocketId = socketDiagnostic.SocketId;
        outDiagnostic.Value = socketDiagnostic.Value;
        outDiagnostic.Limit = socketDiagnostic.Limit;
        detail::SetMessage(outDiagnostic.Message,
                           socketDiagnostic.Issue == SocketIssue::ClearanceOverlap
                               ? "Chassis part sweep clearance volumes overlap."
                               : "Chassis socket attachment validation failed.");
        return socketDiagnostic.Issue == SocketIssue::ClearanceOverlap ? GenerationStatus::ConstraintFailed
                                                                       : GenerationStatus::InvalidInput;
    }

    // Validate axles, track widths, wheel radii and longitudinal wheelbase.
    float64 minAxleZ = 0.0;
    float64 maxAxleZ = 0.0;
    float64 minCompressedClearance = family.FrameHeightMetres;
    for (usize i = 0; i < family.Axles.GetSize(); ++i)
    {
        const ChassisAxleSpec& axle = family.Axles[i];
        if (axle.AxleId == 0)
        {
            outDiagnostic.Issue = ChassisIssue::InvalidAxle;
            detail::SetMessage(outDiagnostic.Message, "Axle ID must be nonzero.");
            return GenerationStatus::InvalidInput;
        }
        for (usize j = i + 1; j < family.Axles.GetSize(); ++j)
        {
            if (axle.AxleId == family.Axles[j].AxleId)
            {
                outDiagnostic.Issue = ChassisIssue::DuplicateId;
                outDiagnostic.PartId = axle.AxleId;
                detail::SetMessage(outDiagnostic.Message, "Duplicate axle ID.");
                return GenerationStatus::InvalidInput;
            }
        }
        const SocketDescriptor* leftSocketOrNull = FindSocket(socketsView, axle.LeftSocketId);
        const SocketDescriptor* rightSocketOrNull = FindSocket(socketsView, axle.RightSocketId);
        if (leftSocketOrNull == nullptr || rightSocketOrNull == nullptr || axle.LeftSocketId == axle.RightSocketId)
        {
            outDiagnostic.Issue = ChassisIssue::InvalidAxle;
            outDiagnostic.PartId = axle.AxleId;
            detail::SetMessage(outDiagnostic.Message, "Axle must reference two distinct sockets in the chassis.");
            return GenerationStatus::InvalidInput;
        }
        const ChassisPartDescriptor* leftPartOrNull = FindPartBySocket(sortedParts, axle.LeftSocketId);
        const ChassisPartDescriptor* rightPartOrNull = FindPartBySocket(sortedParts, axle.RightSocketId);
        if (leftPartOrNull == nullptr || rightPartOrNull == nullptr || IsWheelKind(leftPartOrNull->Kind) == false ||
            IsWheelKind(rightPartOrNull->Kind) == false)
        {
            outDiagnostic.Issue = ChassisIssue::InvalidAxle;
            outDiagnostic.PartId = axle.AxleId;
            detail::SetMessage(outDiagnostic.Message, "Both axle sockets must mount wheel parts.");
            return GenerationStatus::ConstraintFailed;
        }
        const foundation::StaticArray<const ChassisPartDescriptor*, 2> wheelPair{{leftPartOrNull, rightPartOrNull}};
        for (usize side = 0; side < wheelPair.GetSize(); ++side)
        {
            const ChassisPartDescriptor& wheel = *wheelPair[side];
            if (math::IsFinite(wheel.WheelRadiusMetres) == false ||
                wheel.WheelRadiusMetres < axle.MinWheelRadiusMetres ||
                wheel.WheelRadiusMetres > axle.MaxWheelRadiusMetres)
            {
                outDiagnostic.Issue = ChassisIssue::InvalidWheelRadius;
                outDiagnostic.PartId = wheel.PartId;
                outDiagnostic.SocketId = wheel.SocketId;
                outDiagnostic.Value = wheel.WheelRadiusMetres;
                outDiagnostic.Limit = wheel.WheelRadiusMetres < axle.MinWheelRadiusMetres ? axle.MinWheelRadiusMetres
                                                                                          : axle.MaxWheelRadiusMetres;
                detail::SetMessage(outDiagnostic.Message, "Wheel radius falls outside axle bounds.");
                return GenerationStatus::ConstraintFailed;
            }
            if (math::IsFinite(wheel.SuspensionTravelMetres) == false || wheel.SuspensionTravelMetres < 0.0)
            {
                outDiagnostic.Issue = ChassisIssue::InvalidWheelRadius;
                outDiagnostic.PartId = wheel.PartId;
                outDiagnostic.SocketId = wheel.SocketId;
                detail::SetMessage(outDiagnostic.Message, "Wheel suspension travel must be finite and nonnegative.");
                return GenerationStatus::InvalidInput;
            }
            const float64 compressedClearance = family.FrameHeightMetres - wheel.SuspensionTravelMetres;
            if (compressedClearance < minCompressedClearance)
            {
                minCompressedClearance = compressedClearance;
            }
        }

        SocketFrame leftWorld;
        SocketFrame rightWorld;
        if (TryComposeSocketFrames(leftSocketOrNull->LocalFrame, leftPartOrNull->AttachmentOffset, leftWorld) ==
                false ||
            TryComposeSocketFrames(rightSocketOrNull->LocalFrame, rightPartOrNull->AttachmentOffset, rightWorld) ==
                false)
        {
            outDiagnostic.Issue = ChassisIssue::InvalidSocket;
            outDiagnostic.PartId = axle.AxleId;
            return GenerationStatus::InvalidInput;
        }
        const float64 trackX =
            static_cast<float64>(leftWorld.Translation.X) - static_cast<float64>(rightWorld.Translation.X);
        const float64 trackZ =
            static_cast<float64>(leftWorld.Translation.Z) - static_cast<float64>(rightWorld.Translation.Z);
        const float64 trackWidth = std::sqrt(trackX * trackX + trackZ * trackZ);
        if (trackWidth < axle.MinTrackMetres || trackWidth > axle.MaxTrackMetres)
        {
            outDiagnostic.Issue = ChassisIssue::InvalidTrack;
            outDiagnostic.PartId = axle.AxleId;
            outDiagnostic.Value = trackWidth;
            outDiagnostic.Limit = trackWidth < axle.MinTrackMetres ? axle.MinTrackMetres : axle.MaxTrackMetres;
            detail::SetMessage(outDiagnostic.Message, "Axle track width falls outside family limits.");
            return GenerationStatus::ConstraintFailed;
        }
        const float64 axleZ =
            0.5 * (static_cast<float64>(leftWorld.Translation.Z) + static_cast<float64>(rightWorld.Translation.Z));
        if (i == 0)
        {
            minAxleZ = axleZ;
            maxAxleZ = axleZ;
        }
        else
        {
            if (axleZ < minAxleZ)
            {
                minAxleZ = axleZ;
            }
            if (axleZ > maxAxleZ)
            {
                maxAxleZ = axleZ;
            }
        }
    }

    const float64 wheelbase = family.Axles.GetSize() >= 2 ? maxAxleZ - minAxleZ : 0.0;
    if (family.Axles.GetSize() >= 2 && (wheelbase < family.MinWheelbaseMetres || wheelbase > family.MaxWheelbaseMetres))
    {
        outDiagnostic.Issue = ChassisIssue::InvalidWheelbase;
        outDiagnostic.Value = wheelbase;
        outDiagnostic.Limit =
            wheelbase < family.MinWheelbaseMetres ? family.MinWheelbaseMetres : family.MaxWheelbaseMetres;
        detail::SetMessage(outDiagnostic.Message, "Chassis wheelbase falls outside family limits.");
        return GenerationStatus::ConstraintFailed;
    }
    if (minCompressedClearance < family.MinGroundClearanceMetres)
    {
        outDiagnostic.Issue = ChassisIssue::GroundClearance;
        outDiagnostic.Value = minCompressedClearance;
        outDiagnostic.Limit = family.MinGroundClearanceMetres;
        detail::SetMessage(outDiagnostic.Message, "Chassis ground clearance at full compression is below minimum.");
        return GenerationStatus::ConstraintFailed;
    }

    // Aggregate mass and center of mass in the common chassis frame.
    float64 totalMassKg = 0.0;
    math::Vector3d weightedPosition{};
    foundation::Array<math::Vector3d> partCenters;
    foundation::Array<math::Quaternion> partRotations;
    if (partCenters.TryEnsureCapacity(sortedParts.GetSize()) == false ||
        partRotations.TryEnsureCapacity(sortedParts.GetSize()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize i = 0; i < sortedParts.GetSize(); ++i)
    {
        const ChassisPartDescriptor& part = sortedParts[i];
        const SocketDescriptor* socketOrNull = FindSocket(socketsView, part.SocketId);
        SocketFrame worldFrame;
        if (socketOrNull == nullptr ||
            TryComposeSocketFrames(socketOrNull->LocalFrame, part.AttachmentOffset, worldFrame) == false)
        {
            outDiagnostic.Issue = ChassisIssue::InvalidSocket;
            outDiagnostic.PartId = part.PartId;
            return GenerationStatus::InvalidInput;
        }
        const math::Vector3 localCenterF32{static_cast<foundation::float32>(part.Mass.CenterOfMassLocal.X),
                                           static_cast<foundation::float32>(part.Mass.CenterOfMassLocal.Y),
                                           static_cast<foundation::float32>(part.Mass.CenterOfMassLocal.Z)};
        const math::Vector3 rotatedCenter = math::Rotate(worldFrame.Rotation, localCenterF32);
        const math::Vector3d centerChassis{
            static_cast<float64>(worldFrame.Translation.X) + static_cast<float64>(rotatedCenter.X),
            static_cast<float64>(worldFrame.Translation.Y) + static_cast<float64>(rotatedCenter.Y),
            static_cast<float64>(worldFrame.Translation.Z) + static_cast<float64>(rotatedCenter.Z)};
        if (IsFiniteVector3d(centerChassis) == false)
        {
            outDiagnostic.Issue = ChassisIssue::InvalidMass;
            outDiagnostic.PartId = part.PartId;
            return GenerationStatus::InvalidInput;
        }
        totalMassKg += part.Mass.MassKg;
        weightedPosition.X += part.Mass.MassKg * centerChassis.X;
        weightedPosition.Y += part.Mass.MassKg * centerChassis.Y;
        weightedPosition.Z += part.Mass.MassKg * centerChassis.Z;
        if (partCenters.TryAdd(centerChassis) == false || partRotations.TryAdd(worldFrame.Rotation) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }

    const math::Vector3d centerOfMass{weightedPosition.X / totalMassKg,
                                      weightedPosition.Y / totalMassKg,
                                      weightedPosition.Z / totalMassKg};
    foundation::StaticArray<float64, CHASSIS_INERTIA_ELEMENT_COUNT> inertiaChassis{};
    for (usize i = 0; i < sortedParts.GetSize(); ++i)
    {
        const ChassisPartDescriptor& part = sortedParts[i];
        const foundation::StaticArray<float64, CHASSIS_INERTIA_ELEMENT_COUNT> rotated =
            RotatePrincipalInertia(part.Mass.PrincipalInertiaLocal, partRotations[i]);
        for (usize element = 0; element < CHASSIS_INERTIA_ELEMENT_COUNT; ++element)
        {
            inertiaChassis[element] += rotated[element];
        }
        const math::Vector3d offset{partCenters[i].X - centerOfMass.X,
                                    partCenters[i].Y - centerOfMass.Y,
                                    partCenters[i].Z - centerOfMass.Z};
        AccumulateParallelAxis(inertiaChassis, part.Mass.MassKg, offset);
    }

    CookedChassisAssembly assembly;
    assembly.FamilyId = family.FamilyId;
    assembly.WheelbaseMetres = wheelbase;
    assembly.MinGroundClearanceMetres = minCompressedClearance;
    assembly.Physics.TotalMassKg = totalMassKg;
    assembly.Physics.CenterOfMassChassis = centerOfMass;
    assembly.Physics.InertiaTensorChassis = inertiaChassis;
    assembly.ResolvedParts = static_cast<foundation::Array<ChassisPartDescriptor>&&>(sortedParts);
    assembly.PhysicsDigest = ComputePhysicsDigest(assembly);
    outAssembly = static_cast<CookedChassisAssembly&&>(assembly);
    return GenerationStatus::Success;
}

GenerationStatus TryWriteChassisBinary(const CookedChassisAssembly& assembly, GenerationByteWriter& outWriter) noexcept
{
    outWriter.Clear();
    outWriter.WriteUInt32(CHASSIS_BINARY_MAGIC);
    outWriter.WriteUInt32(CHASSIS_BINARY_VERSION);
    outWriter.WriteUInt32(assembly.FamilyId);
    detail::WriteFloat64(outWriter, assembly.WheelbaseMetres);
    detail::WriteFloat64(outWriter, assembly.MinGroundClearanceMetres);
    detail::WriteFloat64(outWriter, assembly.Physics.TotalMassKg);
    detail::WriteVector3d(outWriter, assembly.Physics.CenterOfMassChassis);
    for (usize i = 0; i < CHASSIS_INERTIA_ELEMENT_COUNT; ++i)
    {
        detail::WriteFloat64(outWriter, assembly.Physics.InertiaTensorChassis[i]);
    }
    outWriter.WriteDigest(assembly.PhysicsDigest);
    outWriter.WriteUInt32(static_cast<uint32>(assembly.ResolvedParts.GetSize()));
    for (usize i = 0; i < assembly.ResolvedParts.GetSize(); ++i)
    {
        const ChassisPartDescriptor& part = assembly.ResolvedParts[i];
        outWriter.WriteUInt32(part.PartId);
        outWriter.WriteUInt8(static_cast<uint8>(part.Kind));
        outWriter.WriteUInt32(part.SocketId);
        outWriter.WriteUInt32(part.SocketTypeId);
        outWriter.WriteUInt32(part.VisualMeshId);
        outWriter.WriteUInt32(part.VisualMaterialId);
        detail::WriteFloat64(outWriter, part.Mass.MassKg);
        detail::WriteVector3d(outWriter, part.Mass.CenterOfMassLocal);
        detail::WriteVector3d(outWriter, part.Mass.PrincipalInertiaLocal);
        detail::WriteFloat64(outWriter, part.WheelRadiusMetres);
        detail::WriteFloat64(outWriter, part.SuspensionTravelMetres);
        detail::WriteFloat64(outWriter, part.MaxSteerAngleRadians);
        detail::WriteFloat64(outWriter, part.SweepRadiusMetres);
        WriteSocketFrame(outWriter, part.AttachmentOffset);
        outWriter.WriteUInt64(part.CompatibilityMask);
    }
    return outWriter.HasFailed() ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
}

GenerationStatus TryReadChassisBinary(foundation::BorrowedView<const uint8> bytes,
                                      CookedChassisAssembly& outAssembly) noexcept
{
    GenerationByteReader reader(bytes);
    const uint32 magic = reader.ReadUInt32();
    const uint32 version = reader.ReadUInt32();
    if (reader.HasFailed() || magic != CHASSIS_BINARY_MAGIC || version != CHASSIS_BINARY_VERSION)
    {
        return GenerationStatus::InvalidInput;
    }
    CookedChassisAssembly assembly;
    assembly.FamilyId = reader.ReadUInt32();
    assembly.WheelbaseMetres = detail::ReadFloat64(reader);
    assembly.MinGroundClearanceMetres = detail::ReadFloat64(reader);
    assembly.Physics.TotalMassKg = detail::ReadFloat64(reader);
    assembly.Physics.CenterOfMassChassis = detail::ReadVector3d(reader);
    for (usize i = 0; i < CHASSIS_INERTIA_ELEMENT_COUNT; ++i)
    {
        assembly.Physics.InertiaTensorChassis[i] = detail::ReadFloat64(reader);
    }
    assembly.PhysicsDigest = reader.ReadDigest();
    const uint32 partCount = reader.ReadUInt32();
    if (reader.HasFailed() || partCount > MAX_CHASSIS_PARTS)
    {
        return GenerationStatus::InvalidInput;
    }
    if (assembly.ResolvedParts.TryEnsureCapacity(partCount) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (uint32 i = 0; i < partCount; ++i)
    {
        ChassisPartDescriptor part;
        part.PartId = reader.ReadUInt32();
        const uint8 kindByte = reader.ReadUInt8();
        if (kindByte > static_cast<uint8>(ChassisPartKind::Decorative))
        {
            return GenerationStatus::InvalidInput;
        }
        part.Kind = static_cast<ChassisPartKind>(kindByte);
        part.SocketId = reader.ReadUInt32();
        part.SocketTypeId = reader.ReadUInt32();
        part.VisualMeshId = reader.ReadUInt32();
        part.VisualMaterialId = reader.ReadUInt32();
        part.Mass.MassKg = detail::ReadFloat64(reader);
        part.Mass.CenterOfMassLocal = detail::ReadVector3d(reader);
        part.Mass.PrincipalInertiaLocal = detail::ReadVector3d(reader);
        part.WheelRadiusMetres = detail::ReadFloat64(reader);
        part.SuspensionTravelMetres = detail::ReadFloat64(reader);
        part.MaxSteerAngleRadians = detail::ReadFloat64(reader);
        part.SweepRadiusMetres = detail::ReadFloat64(reader);
        part.AttachmentOffset = ReadSocketFrame(reader);
        part.CompatibilityMask = reader.ReadUInt64();
        if (reader.HasFailed() || assembly.ResolvedParts.TryAdd(part) == false)
        {
            return GenerationStatus::InvalidInput;
        }
    }
    if (reader.HasFailed() || reader.IsAtEnd() == false)
    {
        return GenerationStatus::InvalidInput;
    }
    if (ComputePhysicsDigest(assembly) != assembly.PhysicsDigest)
    {
        return GenerationStatus::InvalidInput;
    }
    outAssembly = static_cast<CookedChassisAssembly&&>(assembly);
    return GenerationStatus::Success;
}
} // namespace ludus::content::procedural
