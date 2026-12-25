#include "internal/human_rig_model.h"

#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

// Canonical bytes of the H5 stage parameters and products. Every decoder bounds its counts and indices, so a damaged
// cache record is rejected and cooked again.

namespace ludus::content::procedural::human
{
namespace
{
using animation::SkeletonJointRecord;
using animation::SkinBindingJointRecord;
using foundation::Array;
using foundation::math::IsFinite;
using foundation::math::Quaternion;

constexpr usize AFFINE_COLUMNS = 3;

void WriteIndices(const Array<uint32>& indices, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(indices.GetSize()));
    for (const uint32 index : indices)
    {
        inoutWriter.WriteUInt32(index);
    }
}

bool TryReadIdText(GenerationByteReader& inoutReader, ResourceId& outId) noexcept
{
    StaticArray<char, MAX_RESOURCE_ID_BYTES> text{};
    const uint32 length = inoutReader.ReadUInt32();
    if (length > text.GetSize())
    {
        return false;
    }
    for (uint32 i = 0; i < length; ++i)
    {
        text[i] = static_cast<char>(inoutReader.ReadUInt8());
    }
    const std::string_view id{text.GetData(), length};
    return inoutReader.HasFailed() == false && ValidId(id) == true && outId.Set(id) == true;
}

/// Read a count of at most countLimit and size the array.
template <typename Record>
bool TryReadRecords(GenerationByteReader& inoutReader, usize countLimit, Array<Record>& outRecords) noexcept
{
    const uint32 count = inoutReader.ReadUInt32();
    return inoutReader.HasFailed() == false && count <= countLimit && outRecords.TryResize(count) == true;
}

// Writers mirror the readers below, one component at a time in single precision.
void WriteSingle(Vector3 value, GenerationByteWriter& inoutWriter) noexcept
{
    WriteVector(ToDouble(value), inoutWriter);
}

Vector3 ReadSingle(GenerationByteReader& inoutReader) noexcept
{
    return ToSingle(ReadVector(inoutReader));
}

float32 ReadSingleFloat(GenerationByteReader& inoutReader) noexcept
{
    return static_cast<float32>(ReadFloat(inoutReader));
}

bool IsIncreasing(const Array<uint32>& values) noexcept
{
    for (usize i = 1; i < values.GetSize(); ++i)
    {
        if (values[i - 1] >= values[i])
        {
            return false;
        }
    }
    return true;
}

bool TryReadSkinVertex(GenerationByteReader& inoutReader, usize paletteSize, HumanSkinVertex& outVertex) noexcept
{
    for (usize i = 0; i < MAX_HUMAN_INFLUENCES; ++i)
    {
        outVertex.Palette[i] = inoutReader.ReadUInt16();
        outVertex.Weights[i] = ReadSingleFloat(inoutReader);
        const bool isBounded = outVertex.Weights[i] >= 0 && outVertex.Weights[i] <= 1;
        if (outVertex.Palette[i] >= paletteSize || isBounded == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace

void WriteTransferParameters(const RigModel& model, GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt32(static_cast<uint32>(model.Joints.GetSize()));
    outWriter.WriteUInt32(static_cast<uint32>(model.Influences.GetSize()));
    for (const RigInfluences& influences : model.Influences)
    {
        outWriter.WriteUInt32(static_cast<uint32>(influences.Count));
        for (usize i = 0; i < influences.Count; ++i)
        {
            outWriter.WriteUInt32(influences.Joints[i]);
            WriteFloat(influences.Weights[i], outWriter);
        }
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.Corrections.GetSize()));
    for (const RigCorrection& correction : model.Corrections)
    {
        WriteText(correction.Id.View(), outWriter);
        outWriter.WriteUInt32(correction.From);
        outWriter.WriteUInt32(correction.To);
        WriteFloat(correction.Fraction, outWriter);
        WriteIndices(correction.Vertices, outWriter);
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.Levels.GetSize()));
    for (const RigLevel& level : model.Levels)
    {
        WriteText(level.Id.View(), outWriter);
        outWriter.WriteUInt32(static_cast<uint32>(level.Faces.GetSize()));
        for (const Triangle& face : level.Faces)
        {
            for (const uint32 corner : face)
            {
                outWriter.WriteUInt32(corner);
            }
        }
    }
}

bool TryDecodeTransferParameters(Input parameters, RigModel& outModel) noexcept
{
    GenerationByteReader reader(parameters);
    // Joint definitions belong to the skeleton stage; this stage needs only their count.
    if (TryReadRecords(reader, MAX_HUMAN_GUIDES, outModel.Joints) == false ||
        TryReadRecords(reader, MAX_HUMAN_VERTICES, outModel.Influences) == false)
    {
        return false;
    }
    const usize jointCount = outModel.Joints.GetSize();
    for (RigInfluences& influences : outModel.Influences)
    {
        influences.Count = reader.ReadUInt32();
        if (influences.Count == 0 || influences.Count > MAX_HUMAN_INFLUENCES)
        {
            return false;
        }
        for (usize i = 0; i < influences.Count; ++i)
        {
            influences.Joints[i] = reader.ReadUInt32();
            influences.Weights[i] = ReadFloat(reader);
            if (influences.Joints[i] >= jointCount || influences.Weights[i] <= 0 ||
                IsFinite(influences.Weights[i]) == false)
            {
                return false;
            }
        }
    }
    if (TryReadRecords(reader, MAX_HUMAN_WEIGHT_CORRECTIONS, outModel.Corrections) == false)
    {
        return false;
    }
    const usize vertexCount = outModel.Influences.GetSize();
    for (RigCorrection& correction : outModel.Corrections)
    {
        if (TryReadIdText(reader, correction.Id) == false)
        {
            return false;
        }
        correction.From = reader.ReadUInt32();
        correction.To = reader.ReadUInt32();
        correction.Fraction = ReadFloat(reader);
        if (correction.From >= jointCount || correction.To >= jointCount || IsFinite(correction.Fraction) == false ||
            TryReadIndices(reader, vertexCount, vertexCount, correction.Vertices) == false)
        {
            return false;
        }
    }
    if (TryReadRecords(reader, MAX_HUMAN_LEVELS, outModel.Levels) == false)
    {
        return false;
    }
    for (RigLevel& level : outModel.Levels)
    {
        if (TryReadIdText(reader, level.Id) == false ||
            TryReadRecords(reader, MAX_HUMAN_TRIANGLES, level.Faces) == false)
        {
            return false;
        }
        for (Triangle& face : level.Faces)
        {
            for (uint32& corner : face)
            {
                corner = reader.ReadUInt32();
                if (corner >= vertexCount)
                {
                    return false;
                }
            }
        }
    }
    return reader.IsAtEnd();
}

void WriteSkeletonParameters(const RigModel& model, GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt64(model.SkeletonId);
    outWriter.WriteUInt64(model.Revision);
    outWriter.WriteUInt32(static_cast<uint32>(model.Joints.GetSize()));
    for (const RigJoint& joint : model.Joints)
    {
        WriteText(joint.Id.View(), outWriter);
        outWriter.WriteUInt64(joint.JointId);
        outWriter.WriteUInt32(joint.Guide);
        outWriter.WriteUInt32(joint.Parent);
        outWriter.WriteUInt32(joint.Aim);
        WriteVector(joint.Pole, outWriter);
        WriteVector(joint.Offset, outWriter);
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.Sockets.GetSize()));
    for (const RigSocket& socket : model.Sockets)
    {
        outWriter.WriteUInt32(socket.Joint);
        outWriter.WriteUInt32(static_cast<uint32>(socket.VertexCount));
        for (usize i = 0; i < socket.VertexCount; ++i)
        {
            outWriter.WriteUInt32(socket.Vertices[i]);
        }
        WriteVector(socket.Offset, outWriter);
    }
}

bool TryDecodeSkeletonParameters(Input parameters, RigModel& outModel) noexcept
{
    GenerationByteReader reader(parameters);
    outModel.SkeletonId = reader.ReadUInt64();
    outModel.Revision = reader.ReadUInt64();
    if (TryReadRecords(reader, MAX_HUMAN_GUIDES, outModel.Joints) == false)
    {
        return false;
    }
    const usize jointCount = outModel.Joints.GetSize();
    for (RigJoint& joint : outModel.Joints)
    {
        if (TryReadIdText(reader, joint.Id) == false)
        {
            return false;
        }
        joint.JointId = reader.ReadUInt64();
        joint.Guide = reader.ReadUInt32();
        joint.Parent = reader.ReadUInt32();
        joint.Aim = reader.ReadUInt32();
        joint.Pole = ReadVector(reader);
        joint.Offset = ReadVector(reader);
        const bool hasParent = joint.Parent == NO_PARENT || joint.Parent < jointCount;
        const bool hasAim = joint.Aim == NO_INDEX || joint.Aim < jointCount;
        if (hasParent == false || hasAim == false || IsFinite(joint.Pole) == false || IsFinite(joint.Offset) == false)
        {
            return false;
        }
    }
    if (TryReadRecords(reader, MAX_HUMAN_SOCKETS, outModel.Sockets) == false)
    {
        return false;
    }
    for (RigSocket& socket : outModel.Sockets)
    {
        socket.Joint = reader.ReadUInt32();
        socket.VertexCount = reader.ReadUInt32();
        if (socket.Joint >= jointCount || socket.VertexCount == 0 || socket.VertexCount > MAX_HUMAN_SOCKET_VERTICES)
        {
            return false;
        }
        for (usize i = 0; i < socket.VertexCount; ++i)
        {
            socket.Vertices[i] = reader.ReadUInt32();
        }
        socket.Offset = ReadVector(reader);
        if (IsFinite(socket.Offset) == false)
        {
            return false;
        }
    }
    return reader.IsAtEnd();
}

void WriteTransfer(const Array<SkinTransfer>& levels, GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt32(static_cast<uint32>(levels.GetSize()));
    for (const SkinTransfer& level : levels)
    {
        WriteText(level.Id.View(), outWriter);
        WriteIndices(level.SourceVertices, outWriter);
        WriteIndices(level.Indices, outWriter);
        WriteIndices(level.Palette, outWriter);
        for (const HumanSkinVertex& vertex : level.Vertices)
        {
            for (usize i = 0; i < MAX_HUMAN_INFLUENCES; ++i)
            {
                outWriter.WriteUInt16(vertex.Palette[i]);
                WriteFloat(static_cast<float64>(vertex.Weights[i]), outWriter);
            }
        }
    }
}

bool TryReadTransfer(Input product, Array<SkinTransfer>& outLevels) noexcept
{
    GenerationByteReader reader(product);
    (void)reader.ReadDigest();
    if (TryReadRecords(reader, MAX_HUMAN_LEVELS, outLevels) == false || outLevels.IsEmpty() == true)
    {
        return false;
    }
    for (SkinTransfer& level : outLevels)
    {
        if (TryReadIdText(reader, level.Id) == false ||
            TryReadIndices(reader, MAX_HUMAN_VERTICES, MAX_HUMAN_VERTICES, level.SourceVertices) == false ||
            TryReadIndices(reader, MAX_HUMAN_TRIANGLES * CORNERS, level.SourceVertices.GetSize(), level.Indices) ==
                false ||
            level.Indices.GetSize() % CORNERS != 0 || IsIncreasing(level.SourceVertices) == false ||
            TryReadIndices(reader, MAX_HUMAN_GUIDES, MAX_HUMAN_GUIDES, level.Palette) == false ||
            IsIncreasing(level.Palette) == false || level.Vertices.TryResize(level.SourceVertices.GetSize()) == false)
        {
            return false;
        }
        for (HumanSkinVertex& vertex : level.Vertices)
        {
            if (TryReadSkinVertex(reader, level.Palette.GetSize(), vertex) == false)
            {
                return false;
            }
        }
    }
    return reader.IsAtEnd();
}

void WriteFrames(const SkeletonFrames& frames, GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt64(frames.Compatibility.Low);
    outWriter.WriteUInt64(frames.Compatibility.High);
    outWriter.WriteUInt32(static_cast<uint32>(frames.Joints.GetSize()));
    for (usize i = 0; i < frames.Joints.GetSize(); ++i)
    {
        const JointFrame& frame = frames.Frames[i];
        for (const Vector3d& column : {frame.X, frame.Y, frame.Z, frame.Origin})
        {
            WriteVector(column, outWriter);
        }
        const SkeletonJointRecord& joint = frames.Joints[i];
        outWriter.WriteUInt64(joint.JointId);
        outWriter.WriteUInt32(joint.ParentIndex);
        outWriter.WriteUInt32(joint.SubtreeEnd);
        WriteSingle(joint.RestLocal.Translation, outWriter);
        const Quaternion rotation = joint.RestLocal.Rotation;
        WriteSingle({rotation.X, rotation.Y, rotation.Z}, outWriter);
        WriteFloat(static_cast<float64>(rotation.W), outWriter);
    }
    outWriter.WriteUInt32(static_cast<uint32>(frames.Sockets.GetSize()));
    for (const SocketPlacement& socket : frames.Sockets)
    {
        WriteSingle(socket.Anchor, outWriter);
        WriteSingle(socket.Offset, outWriter);
    }
}

bool TryReadFrames(Input product, SkeletonFrames& outFrames) noexcept
{
    GenerationByteReader reader(product);
    (void)reader.ReadDigest();
    outFrames.Compatibility.Low = reader.ReadUInt64();
    outFrames.Compatibility.High = reader.ReadUInt64();
    if (TryReadRecords(reader, MAX_HUMAN_GUIDES, outFrames.Joints) == false ||
        outFrames.Frames.TryResize(outFrames.Joints.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < outFrames.Joints.GetSize(); ++i)
    {
        JointFrame& frame = outFrames.Frames[i];
        for (Vector3d* column : {&frame.X, &frame.Y, &frame.Z, &frame.Origin})
        {
            *column = ReadVector(reader);
            if (IsFinite(*column) == false)
            {
                return false;
            }
        }
        // Animation validates the records when the skeleton is prepared.
        SkeletonJointRecord& joint = outFrames.Joints[i];
        joint.JointId = reader.ReadUInt64();
        joint.ParentIndex = reader.ReadUInt32();
        joint.SubtreeEnd = reader.ReadUInt32();
        joint.RestLocal.Translation = ReadSingle(reader);
        const Vector3 imaginary = ReadSingle(reader);
        joint.RestLocal.Rotation = {imaginary.X, imaginary.Y, imaginary.Z, ReadSingleFloat(reader)};
    }
    if (TryReadRecords(reader, MAX_HUMAN_SOCKETS, outFrames.Sockets) == false)
    {
        return false;
    }
    for (SocketPlacement& socket : outFrames.Sockets)
    {
        socket.Anchor = ReadSingle(reader);
        socket.Offset = ReadSingle(reader);
        if (IsFinite(socket.Anchor) == false || IsFinite(socket.Offset) == false)
        {
            return false;
        }
    }
    return reader.IsAtEnd();
}

void WriteBindings(foundation::Fingerprint128 compatibility,
                   const Array<LevelBinding>& levels,
                   GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt64(compatibility.Low);
    outWriter.WriteUInt64(compatibility.High);
    outWriter.WriteUInt32(static_cast<uint32>(levels.GetSize()));
    for (const LevelBinding& level : levels)
    {
        WriteFloat(level.BindError, outWriter);
        outWriter.WriteUInt32(static_cast<uint32>(level.Palette.GetSize()));
        for (usize i = 0; i < level.Palette.GetSize(); ++i)
        {
            const SkinBindingJointRecord& entry = level.Palette[i];
            outWriter.WriteUInt64(entry.JointId);
            for (const Vector3& column : entry.InverseBindComponent.Columns)
            {
                WriteSingle(column, outWriter);
            }
            WriteSingle(entry.InverseBindComponent.Translation, outWriter);
            WriteSingle(level.Bounds[i].Minimum, outWriter);
            WriteSingle(level.Bounds[i].Maximum, outWriter);
        }
    }
}

bool TryReadBindings(Input product,
                     foundation::Fingerprint128& outCompatibility,
                     Array<LevelBinding>& outLevels) noexcept
{
    GenerationByteReader reader(product);
    (void)reader.ReadDigest();
    outCompatibility.Low = reader.ReadUInt64();
    outCompatibility.High = reader.ReadUInt64();
    if (TryReadRecords(reader, MAX_HUMAN_LEVELS, outLevels) == false)
    {
        return false;
    }
    for (LevelBinding& level : outLevels)
    {
        level.BindError = ReadFloat(reader);
        if (IsFinite(level.BindError) == false || TryReadRecords(reader, MAX_HUMAN_GUIDES, level.Palette) == false ||
            level.Bounds.TryResize(level.Palette.GetSize()) == false)
        {
            return false;
        }
        for (usize i = 0; i < level.Palette.GetSize(); ++i)
        {
            // Animation validates the transforms when the binding is prepared.
            SkinBindingJointRecord& entry = level.Palette[i];
            entry.JointId = reader.ReadUInt64();
            for (usize c = 0; c < AFFINE_COLUMNS; ++c)
            {
                entry.InverseBindComponent.Columns[c] = ReadSingle(reader);
            }
            entry.InverseBindComponent.Translation = ReadSingle(reader);
            HumanJointBounds& bounds = level.Bounds[i];
            bounds.Minimum = ReadSingle(reader);
            bounds.Maximum = ReadSingle(reader);
            const bool isOrdered = bounds.Minimum.X <= bounds.Maximum.X && bounds.Minimum.Y <= bounds.Maximum.Y &&
                                   bounds.Minimum.Z <= bounds.Maximum.Z;
            if (isOrdered == false)
            {
                return false;
            }
        }
    }
    return reader.IsAtEnd();
}
} // namespace ludus::content::procedural::human
