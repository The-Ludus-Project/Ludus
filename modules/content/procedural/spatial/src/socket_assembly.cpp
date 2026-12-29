#include <ludus/content/procedural/spatial/socket_assembly.h>

#include "internal/byte_codec.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <cmath>

namespace ludus::content::procedural
{
namespace
{
namespace math = ludus::foundation::math;
using foundation::float64;

[[nodiscard]] bool IsFiniteVector3(const math::Vector3& value) noexcept
{
    return math::IsFinite(value.X) && math::IsFinite(value.Y) && math::IsFinite(value.Z);
}

[[nodiscard]] bool IsUnitQuaternion(const math::Quaternion& rotation) noexcept
{
    if (math::IsFinite(rotation) == false)
    {
        return false;
    }
    const float64 squaredNorm = static_cast<float64>(rotation.X) * static_cast<float64>(rotation.X) +
                                static_cast<float64>(rotation.Y) * static_cast<float64>(rotation.Y) +
                                static_cast<float64>(rotation.Z) * static_cast<float64>(rotation.Z) +
                                static_cast<float64>(rotation.W) * static_cast<float64>(rotation.W);
    return std::fabs(squaredNorm - 1.0) <= SOCKET_ROTATION_UNIT_TOLERANCE;
}

[[nodiscard]] float64 ComputeRotationAngleRadians(const math::Quaternion& rotation) noexcept
{
    const float64 vectorLength = std::sqrt(static_cast<float64>(rotation.X) * static_cast<float64>(rotation.X) +
                                           static_cast<float64>(rotation.Y) * static_cast<float64>(rotation.Y) +
                                           static_cast<float64>(rotation.Z) * static_cast<float64>(rotation.Z));
    const float64 absW = std::fabs(static_cast<float64>(rotation.W));
    return 2.0 * std::atan2(vectorLength, absW);
}

[[nodiscard]] const SocketDescriptor* FindSocketById(foundation::BorrowedView<const SocketDescriptor> sockets,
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

void SortIndicesBySocketId(foundation::BorrowedView<const SocketDescriptor> sockets,
                           foundation::StaticArray<usize, MAX_ASSEMBLY_SOCKETS>& inoutOrder) noexcept
{
    const usize count = sockets.GetSize();
    for (usize i = 0; i < count; ++i)
    {
        inoutOrder[i] = i;
    }
    for (usize i = 1; i < count; ++i)
    {
        const usize key = inoutOrder[i];
        usize j = i;
        while (j > 0 && sockets[inoutOrder[j - 1]].SocketId > sockets[key].SocketId)
        {
            inoutOrder[j] = inoutOrder[j - 1];
            --j;
        }
        inoutOrder[j] = key;
    }
}

void SortIndicesByPartId(foundation::BorrowedView<const PartSocketAttachment> attachments,
                         foundation::StaticArray<usize, MAX_SOCKET_ATTACHMENTS>& inoutOrder) noexcept
{
    const usize count = attachments.GetSize();
    for (usize i = 0; i < count; ++i)
    {
        inoutOrder[i] = i;
    }
    for (usize i = 1; i < count; ++i)
    {
        const usize key = inoutOrder[i];
        usize j = i;
        while (j > 0 && attachments[inoutOrder[j - 1]].PartId > attachments[key].PartId)
        {
            inoutOrder[j] = inoutOrder[j - 1];
            --j;
        }
        inoutOrder[j] = key;
    }
}

[[nodiscard]] bool IsValidRange(const TransformRange& range) noexcept
{
    if (IsFiniteVector3(range.MinimumOffset) == false || IsFiniteVector3(range.MaximumOffset) == false)
    {
        return false;
    }
    if (math::IsFinite(range.MaxAngleRadians) == false || range.MaxAngleRadians < 0.0 ||
        range.MaxAngleRadians > SOCKET_MAX_ANGLE_RADIANS)
    {
        return false;
    }
    return range.MinimumOffset.X <= range.MaximumOffset.X && range.MinimumOffset.Y <= range.MaximumOffset.Y &&
           range.MinimumOffset.Z <= range.MaximumOffset.Z;
}
} // namespace

bool IsValidSocketFrame(const SocketFrame& frame) noexcept
{
    return IsFiniteVector3(frame.Translation) && IsUnitQuaternion(frame.Rotation);
}

bool TryComposeSocketFrames(const SocketFrame& outer, const SocketFrame& inner, SocketFrame& outFrame) noexcept
{
    if (IsValidSocketFrame(outer) == false || IsValidSocketFrame(inner) == false)
    {
        return false;
    }
    const math::Vector3 rotatedOffset = math::Rotate(outer.Rotation, inner.Translation);
    const math::Vector3 translation = outer.Translation + rotatedOffset;
    const math::Quaternion product = outer.Rotation * inner.Rotation;
    math::Quaternion normalized;
    if (math::TryNormalize(product, normalized) != math::MathStatus::Success)
    {
        return false;
    }
    if (IsFiniteVector3(translation) == false || IsUnitQuaternion(normalized) == false)
    {
        return false;
    }
    outFrame.Translation = translation;
    outFrame.Rotation = normalized;
    return true;
}

bool TryValidateSockets(foundation::BorrowedView<const SocketDescriptor> sockets,
                        SocketDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (sockets.GetSize() > MAX_ASSEMBLY_SOCKETS)
    {
        outDiagnostic.Issue = SocketIssue::LimitExceeded;
        outDiagnostic.Value = static_cast<float64>(sockets.GetSize());
        outDiagnostic.Limit = static_cast<float64>(MAX_ASSEMBLY_SOCKETS);
        return false;
    }
    if (sockets.GetSize() == 0)
    {
        return true;
    }
    if (sockets.GetDataOrNull() == nullptr)
    {
        outDiagnostic.Issue = SocketIssue::InvalidId;
        return false;
    }
    foundation::StaticArray<usize, MAX_ASSEMBLY_SOCKETS> order{};
    SortIndicesBySocketId(sockets, order);
    for (usize i = 0; i < sockets.GetSize(); ++i)
    {
        const SocketDescriptor& socket = sockets[order[i]];
        if (socket.SocketId == 0 || socket.TypeId == 0)
        {
            outDiagnostic.Issue = SocketIssue::InvalidId;
            outDiagnostic.SocketId = socket.SocketId;
            return false;
        }
        if (i > 0 && sockets[order[i - 1]].SocketId == socket.SocketId)
        {
            outDiagnostic.Issue = SocketIssue::DuplicateSocket;
            outDiagnostic.SocketId = socket.SocketId;
            return false;
        }
        if (IsValidSocketFrame(socket.LocalFrame) == false || IsValidRange(socket.AllowedRange) == false)
        {
            outDiagnostic.Issue = SocketIssue::InvalidTransform;
            outDiagnostic.SocketId = socket.SocketId;
            return false;
        }
        if (math::IsFinite(socket.ClearanceRadiusMetres) == false || socket.ClearanceRadiusMetres < 0.0)
        {
            outDiagnostic.Issue = SocketIssue::InvalidTransform;
            outDiagnostic.SocketId = socket.SocketId;
            outDiagnostic.Value = socket.ClearanceRadiusMetres;
            return false;
        }
    }
    return true;
}

bool TryValidateSocketAttachments(foundation::BorrowedView<const SocketDescriptor> sockets,
                                  foundation::BorrowedView<const PartSocketAttachment> attachments,
                                  bool shouldCheckClearance,
                                  SocketDiagnostic& outDiagnostic) noexcept
{
    if (TryValidateSockets(sockets, outDiagnostic) == false)
    {
        return false;
    }
    if (attachments.GetSize() > MAX_SOCKET_ATTACHMENTS)
    {
        outDiagnostic.Issue = SocketIssue::LimitExceeded;
        outDiagnostic.Value = static_cast<float64>(attachments.GetSize());
        outDiagnostic.Limit = static_cast<float64>(MAX_SOCKET_ATTACHMENTS);
        return false;
    }
    if (attachments.GetSize() == 0)
    {
        return true;
    }
    if (attachments.GetDataOrNull() == nullptr)
    {
        outDiagnostic.Issue = SocketIssue::InvalidId;
        return false;
    }
    foundation::StaticArray<usize, MAX_SOCKET_ATTACHMENTS> order{};
    SortIndicesByPartId(attachments, order);
    foundation::StaticArray<SocketFrame, MAX_SOCKET_ATTACHMENTS> worldFrames{};
    for (usize i = 0; i < attachments.GetSize(); ++i)
    {
        const PartSocketAttachment& attachment = attachments[order[i]];
        if (attachment.PartId == 0 || attachment.SocketId == 0 || attachment.TypeId == 0)
        {
            outDiagnostic.Issue = SocketIssue::InvalidId;
            outDiagnostic.PartId = attachment.PartId;
            outDiagnostic.SocketId = attachment.SocketId;
            return false;
        }
        if (i > 0 && attachments[order[i - 1]].PartId == attachment.PartId)
        {
            outDiagnostic.Issue = SocketIssue::InvalidId;
            outDiagnostic.PartId = attachment.PartId;
            outDiagnostic.SocketId = attachment.SocketId;
            return false;
        }
        const SocketDescriptor* socketOrNull = FindSocketById(sockets, attachment.SocketId);
        if (socketOrNull == nullptr)
        {
            outDiagnostic.Issue = SocketIssue::MissingSocket;
            outDiagnostic.PartId = attachment.PartId;
            outDiagnostic.SocketId = attachment.SocketId;
            return false;
        }
        if (attachment.TypeId != socketOrNull->TypeId)
        {
            outDiagnostic.Issue = SocketIssue::TypeMismatch;
            outDiagnostic.PartId = attachment.PartId;
            outDiagnostic.SocketId = attachment.SocketId;
            outDiagnostic.Value = static_cast<float64>(attachment.TypeId);
            outDiagnostic.Limit = static_cast<float64>(socketOrNull->TypeId);
            return false;
        }
        if ((attachment.CompatibilityMask & socketOrNull->CompatibilityMask) == 0)
        {
            outDiagnostic.Issue = SocketIssue::IncompatibleMask;
            outDiagnostic.PartId = attachment.PartId;
            outDiagnostic.SocketId = attachment.SocketId;
            return false;
        }
        if (IsValidSocketFrame(attachment.LocalOffset) == false ||
            math::IsFinite(attachment.ClearanceRadiusMetres) == false || attachment.ClearanceRadiusMetres < 0.0)
        {
            outDiagnostic.Issue = SocketIssue::InvalidTransform;
            outDiagnostic.PartId = attachment.PartId;
            outDiagnostic.SocketId = attachment.SocketId;
            return false;
        }
        const TransformRange& range = socketOrNull->AllowedRange;
        const math::Vector3& offset = attachment.LocalOffset.Translation;
        if (offset.X < range.MinimumOffset.X || offset.X > range.MaximumOffset.X || offset.Y < range.MinimumOffset.Y ||
            offset.Y > range.MaximumOffset.Y || offset.Z < range.MinimumOffset.Z || offset.Z > range.MaximumOffset.Z)
        {
            outDiagnostic.Issue = SocketIssue::OutOfRangeOffset;
            outDiagnostic.PartId = attachment.PartId;
            outDiagnostic.SocketId = attachment.SocketId;
            return false;
        }
        const float64 angle = ComputeRotationAngleRadians(attachment.LocalOffset.Rotation);
        if (angle > range.MaxAngleRadians)
        {
            outDiagnostic.Issue = SocketIssue::OutOfRangeRotation;
            outDiagnostic.PartId = attachment.PartId;
            outDiagnostic.SocketId = attachment.SocketId;
            outDiagnostic.Value = angle;
            outDiagnostic.Limit = range.MaxAngleRadians;
            return false;
        }
        if (TryComposeSocketFrames(socketOrNull->LocalFrame, attachment.LocalOffset, worldFrames[i]) == false)
        {
            outDiagnostic.Issue = SocketIssue::InvalidTransform;
            outDiagnostic.PartId = attachment.PartId;
            outDiagnostic.SocketId = attachment.SocketId;
            return false;
        }
    }
    if (shouldCheckClearance == false)
    {
        return true;
    }
    for (usize i = 0; i < attachments.GetSize(); ++i)
    {
        const PartSocketAttachment& first = attachments[order[i]];
        if (first.ClearanceRadiusMetres <= 0.0)
        {
            continue;
        }
        for (usize j = i + 1; j < attachments.GetSize(); ++j)
        {
            const PartSocketAttachment& second = attachments[order[j]];
            if (second.ClearanceRadiusMetres <= 0.0)
            {
                continue;
            }
            const float64 deltaX =
                static_cast<float64>(worldFrames[i].Translation.X) - static_cast<float64>(worldFrames[j].Translation.X);
            const float64 deltaY =
                static_cast<float64>(worldFrames[i].Translation.Y) - static_cast<float64>(worldFrames[j].Translation.Y);
            const float64 deltaZ =
                static_cast<float64>(worldFrames[i].Translation.Z) - static_cast<float64>(worldFrames[j].Translation.Z);
            const float64 distance = std::sqrt(deltaX * deltaX + deltaY * deltaY + deltaZ * deltaZ);
            const float64 minimumDistance = first.ClearanceRadiusMetres + second.ClearanceRadiusMetres;
            if (distance < minimumDistance)
            {
                outDiagnostic.Issue = SocketIssue::ClearanceOverlap;
                outDiagnostic.PartId = first.PartId;
                outDiagnostic.OtherPartId = second.PartId;
                outDiagnostic.SocketId = first.SocketId;
                outDiagnostic.Value = distance;
                outDiagnostic.Limit = minimumDistance;
                return false;
            }
        }
    }
    return true;
}

void WriteSocketFrame(GenerationByteWriter& inoutWriter, const SocketFrame& frame) noexcept
{
    detail::WriteVector3(inoutWriter, frame.Translation);
    detail::WriteQuaternion(inoutWriter, frame.Rotation);
}

SocketFrame ReadSocketFrame(GenerationByteReader& inoutReader) noexcept
{
    SocketFrame frame;
    frame.Translation = detail::ReadVector3(inoutReader);
    frame.Rotation = detail::ReadQuaternion(inoutReader);
    return frame;
}
} // namespace ludus::content::procedural
