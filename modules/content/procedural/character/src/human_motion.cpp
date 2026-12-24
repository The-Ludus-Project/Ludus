#include <ludus/content/procedural/character/human_motion.h>

#include "internal/human_rig_model.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace ludus::content::procedural
{
namespace
{
using namespace human;
using animation::AnimationStatus;
using foundation::Array;
using namespace foundation::math;
using foundation::parsing::JsonArrayReader;

constexpr uint64 MOTION_VERSION = 1;
constexpr usize QUATERNION_COMPONENTS = 4;
constexpr usize PLANAR_COMPONENTS = 2;
/// Largest root offset or travel component, in leg lengths.
constexpr float64 MAX_LEG_LENGTHS = 10;
/// Largest difference between an authored rotation's length and one.
constexpr float64 ROTATION_UNIT_TOLERANCE = 1e-4;

/// Rotations of one joint relative to its rest pose, one per sample.
struct MotionTrack final
{
    ResourceId Id;
    uint32 Joint = 0;
    Array<Quaternion> Rotations;
};

/// A validated rest-relative motion resolved against one rig.
struct MotionModel final
{
    ResourceId Motion;
    uint64 Revision = 0;
    uint64 ClipId = 0;
    animation::ClipWrapMode Wrap = animation::ClipWrapMode::Clamp;
    float64 Duration = 0;
    float64 SampleRate = 0;
    /// Travel along X and Z over the whole duration, in leg lengths.
    Vector3d Travel;
    /// Offsets from the rest root, in leg lengths.
    Array<Vector3d> RootOffsets;
    Array<MotionTrack> Tracks;
    Array<HumanContact> Contacts;
};

GenerationStatus RejectMotion(HumanMotionIssue issue, GenerationStatus status, HumanMotionReport& outReport) noexcept
{
    outReport.Issue = issue;
    return status;
}

GenerationStatus RejectDocument(std::string_view subject, HumanMotionReport& outReport) noexcept
{
    SetReportId(subject, outReport.Subject);
    return RejectMotion(HumanMotionIssue::InvalidDocument, GenerationStatus::InvalidInput, outReport);
}

bool TryReadRotation(JsonValue value, Quaternion& outRotation) noexcept
{
    StaticArray<float64, QUATERNION_COMPONENTS> components{};
    if (value.Count() != QUATERNION_COMPONENTS)
    {
        return false;
    }
    float64 square = 0;
    for (usize i = 0; i < QUATERNION_COMPONENTS; ++i)
    {
        if (TryReadFinite(value.At(i), components[i]) == false)
        {
            return false;
        }
        square += components[i] * components[i];
    }
    const Quaternion rotation = {static_cast<float32>(components[0]),
                                 static_cast<float32>(components[1]),
                                 static_cast<float32>(components[2]),
                                 static_cast<float32>(components[QUATERNION_COMPONENTS - 1])};
    return Abs(Sqrt(square) - 1) <= ROTATION_UNIT_TOLERANCE &&
           TryNormalize(rotation, outRotation) == MathStatus::Success;
}

bool TryReadLegLengths(JsonValue value, float64& outValue) noexcept
{
    return TryReadFinite(value, outValue) == true && Abs(outValue) <= MAX_LEG_LENGTHS;
}

bool TryReadTimeline(JsonValue root, MotionModel& inoutModel) noexcept
{
    std::string_view wrap;
    const JsonValue travel = root.Get("travel");
    const JsonValue offsets = root.Get("rootOffsets");
    if (root.Get("wrap").String(wrap) == false || (wrap != "loop" && wrap != "clamp") ||
        TryReadFinite(root.Get("durationSeconds"), inoutModel.Duration) == false || inoutModel.Duration <= 0 ||
        TryReadFinite(root.Get("sampleRateHertz"), inoutModel.SampleRate) == false || inoutModel.SampleRate <= 0 ||
        travel.Count() != PLANAR_COMPONENTS || TryReadLegLengths(travel.At(0), inoutModel.Travel.X) == false ||
        TryReadLegLengths(travel.At(1), inoutModel.Travel.Z) == false || offsets.Count() == 0 ||
        offsets.Count() > MAX_HUMAN_MOTION_SAMPLES || inoutModel.RootOffsets.TryResize(offsets.Count()) == false)
    {
        return false;
    }
    inoutModel.Wrap = wrap == "loop" ? animation::ClipWrapMode::Loop : animation::ClipWrapMode::Clamp;
    JsonArrayReader reader(offsets);
    for (Vector3d& offset : inoutModel.RootOffsets)
    {
        if (TryReadVector(reader.ReadNext(), offset) == false || Length(offset) > MAX_LEG_LENGTHS)
        {
            return false;
        }
    }
    return true;
}

GenerationStatus
TryReadTracks(JsonValue root, const HumanRig& rig, MotionModel& inoutModel, HumanMotionReport& outReport) noexcept
{
    const JsonValue records = root.Get("tracks");
    if (TryReadOrder(root.Get("trackOrder"), records, MAX_HUMAN_GUIDES, inoutModel.Tracks) == false)
    {
        return RejectDocument({}, outReport);
    }
    for (MotionTrack& track : inoutModel.Tracks)
    {
        const std::string_view name = track.Id.View();
        const JsonValue samples = records.Get(name);
        track.Joint = NO_INDEX;
        for (usize j = 0; j < rig.Joints.GetSize(); ++j)
        {
            if (rig.Joints[j].View() == name)
            {
                track.Joint = static_cast<uint32>(j);
            }
        }
        if (track.Joint == NO_INDEX || samples.Count() != inoutModel.RootOffsets.GetSize())
        {
            return RejectDocument(name, outReport);
        }
        if (track.Rotations.TryResize(samples.Count()) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        JsonArrayReader reader(samples);
        for (Quaternion& rotation : track.Rotations)
        {
            if (TryReadRotation(reader.ReadNext(), rotation) == false)
            {
                return RejectDocument(name, outReport);
            }
        }
    }
    return GenerationStatus::Success;
}

GenerationStatus
TryReadContacts(JsonValue records, const HumanRig& rig, MotionModel& inoutModel, HumanMotionReport& outReport) noexcept
{
    if (records.Array() == false || records.Count() > MAX_HUMAN_CONTACTS)
    {
        return RejectDocument({}, outReport);
    }
    if (inoutModel.Contacts.TryResize(records.Count()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize i = 0; i < records.Count(); ++i)
    {
        const JsonValue record = records.At(i);
        HumanContact& contact = inoutModel.Contacts[i];
        std::string_view name;
        if (record.Fields({"socket", "beginSeconds", "endSeconds", "ground"}) == false ||
            TryReadId(record.Get("socket"), name) == false)
        {
            return RejectDocument({}, outReport);
        }
        for (const HumanSocket& socket : rig.Sockets)
        {
            if (socket.Socket.View() == name)
            {
                contact.SocketId = socket.SocketId;
            }
        }
        if (contact.SocketId == 0 || TryReadFinite(record.Get("beginSeconds"), contact.BeginSeconds) == false ||
            TryReadFinite(record.Get("endSeconds"), contact.EndSeconds) == false ||
            record.Get("ground").Boolean(contact.IsGrounded) == false || contact.BeginSeconds < 0 ||
            contact.EndSeconds <= contact.BeginSeconds || contact.EndSeconds > inoutModel.Duration)
        {
            return RejectDocument(name, outReport);
        }
    }
    return GenerationStatus::Success;
}

GenerationStatus
TryReadMotion(Input motion, const HumanRig& rig, MotionModel& outModel, HumanMotionReport& outReport) noexcept
{
    JsonDocument document;
    const GenerationStatus parsed = ReadDocument(motion, MAX_HUMAN_MOTION_BYTES, document);
    if (parsed != GenerationStatus::Success)
    {
        return parsed == GenerationStatus::InvalidInput ? RejectDocument({}, outReport) : parsed;
    }
    const JsonValue root = document.Root();
    uint64 schema = 0;
    uint64 rigRevision = 0;
    std::string_view motionId;
    std::string_view rigId;
    if (root.Fields({"schema",
                     "motion",
                     "revision",
                     "clipId",
                     "rig",
                     "rigRevision",
                     "attribution",
                     "license",
                     "wrap",
                     "durationSeconds",
                     "sampleRateHertz",
                     "travel",
                     "contacts",
                     "trackOrder",
                     "rootOffsets",
                     "tracks"}) == false ||
        root.Get("schema").Integer(schema) == false || schema != MOTION_VERSION ||
        TryReadId(root.Get("motion"), motionId) == false || outModel.Motion.Set(motionId) == false ||
        root.Get("revision").Integer(outModel.Revision) == false || outModel.Revision == 0 ||
        root.Get("clipId").Integer(outModel.ClipId) == false || outModel.ClipId == 0 ||
        TryReadId(root.Get("rig"), rigId) == false || root.Get("rigRevision").Integer(rigRevision) == false ||
        IsReadableText(root.Get("attribution")) == false || IsReadableText(root.Get("license")) == false)
    {
        return RejectDocument({}, outReport);
    }
    if (rigId != rig.Rig.View() || rigRevision != rig.Revision)
    {
        SetReportId(rigId, outReport.Subject);
        return RejectMotion(HumanMotionIssue::StaleMotion, GenerationStatus::ConstraintFailed, outReport);
    }
    if (TryReadTimeline(root, outModel) == false)
    {
        return RejectDocument({}, outReport);
    }
    const GenerationStatus status = TryReadTracks(root, rig, outModel, outReport);
    return status == GenerationStatus::Success ? TryReadContacts(root.Get("contacts"), rig, outModel, outReport)
                                               : status;
}

/// Samples and trajectory of a clip package, sample-major in skeleton track order.
struct ClipBuffers final
{
    Array<uint64> JointIds;
    Array<TransformTRS> Samples;
    Array<animation::RootTransform> Root;
    animation::RootTransform End;
};

// The root is always tracked because its translation carries the offsets; other joints only when authored.
bool TryComposeTracks(const MotionModel& motion, const HumanRig& rig, ClipBuffers& outBuffers) noexcept
{
    const BorrowedView<const animation::SkeletonJointRecord> joints = rig.Skeleton.GetJoints();
    StaticArray<uint32, MAX_HUMAN_GUIDES> tracks{};
    StaticArray<uint32, MAX_HUMAN_GUIDES> tracked{};
    usize trackCount = 0;
    for (uint32 j = 0; j < joints.GetSize(); ++j)
    {
        uint32 track = NO_INDEX;
        for (usize t = 0; t < motion.Tracks.GetSize(); ++t)
        {
            if (motion.Tracks[t].Joint == j)
            {
                track = static_cast<uint32>(t);
            }
        }
        if (track == NO_INDEX && j != 0)
        {
            continue;
        }
        tracks[trackCount] = track;
        tracked[trackCount] = j;
        ++trackCount;
        if (outBuffers.JointIds.TryAdd(joints[j].JointId) == false)
        {
            return false;
        }
    }
    const usize sampleCount = motion.RootOffsets.GetSize();
    if (outBuffers.Samples.TryResize(sampleCount * trackCount) == false)
    {
        return false;
    }
    for (usize s = 0; s < sampleCount; ++s)
    {
        for (usize t = 0; t < trackCount; ++t)
        {
            TransformTRS& sample = outBuffers.Samples[(s * trackCount) + t];
            sample = joints[tracked[t]].RestLocal;
            if (tracked[t] == 0)
            {
                sample.Translation = sample.Translation + ToSingle(motion.RootOffsets[s] * rig.LegLength);
            }
            if (tracks[t] != NO_INDEX && TryNormalize(sample.Rotation * motion.Tracks[tracks[t]].Rotations[s],
                                                      sample.Rotation) != MathStatus::Success)
            {
                return false;
            }
        }
    }
    return true;
}

bool TryComposeTravel(const MotionModel& motion, const HumanRig& rig, ClipBuffers& outBuffers) noexcept
{
    const Vector3d travel = motion.Travel * rig.LegLength;
    outBuffers.End.Translation = ToSingle(travel);
    if (outBuffers.Root.TryResize(motion.RootOffsets.GetSize()) == false)
    {
        return false;
    }
    for (usize s = 0; s < outBuffers.Root.GetSize(); ++s)
    {
        const float64 time = static_cast<float64>(s) / motion.SampleRate;
        const bool isEnd = Abs(time - motion.Duration) <= animation::CLIP_SAMPLE_TIME_TOLERANCE_SECONDS;
        outBuffers.Root[s].Translation =
            isEnd == true ? outBuffers.End.Translation : ToSingle(travel * (time / motion.Duration));
    }
    return true;
}
} // namespace

GenerationStatus TryCookHumanClip(BorrowedView<const uint8> motion,
                                  const HumanRig& rig,
                                  HumanClip& inoutClip,
                                  HumanClipOutcome& outOutcome,
                                  HumanMotionReport& outReport) noexcept
{
    outReport = {};
    if (rig.Skeleton.IsPrepared() == false)
    {
        return GenerationStatus::InvalidInput;
    }
    if (motion.GetSize() > MAX_HUMAN_MOTION_BYTES)
    {
        return GenerationStatus::CapacityExceeded;
    }
    MotionModel model;
    const GenerationStatus status = TryReadMotion(motion, rig, model, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const GenerationDigest source = ComputeGenerationDigest(motion);
    if (inoutClip.Clip.IsPrepared() == true && inoutClip.Source == source &&
        inoutClip.Clip.GetSkeletonCompatibility() == rig.Skeleton.GetCompatibility())
    {
        outOutcome = HumanClipOutcome::Reused;
        return GenerationStatus::Success;
    }

    ClipBuffers buffers;
    if (TryComposeTracks(model, rig, buffers) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    const bool hasTravel = model.Travel.X != 0 || model.Travel.Z != 0;
    if (hasTravel == true && TryComposeTravel(model, rig, buffers) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    const animation::ClipPackage package =
    {
        .Identity =
        {
            .AuthoringId = model.ClipId,
            .Revision = model.Revision,
        },
        .DurationSeconds = model.Duration,
        .SampleRateHertz = model.SampleRate,
        .SampleCount = static_cast<uint32>(model.RootOffsets.GetSize()),
        .WrapMode = model.Wrap,
        .TrackJointIds = {buffers.JointIds.GetData(), buffers.JointIds.GetSize()},
        .Samples = {buffers.Samples.GetData(), buffers.Samples.GetSize()},
        .Events = {nullptr, 0},
        .RootMode = hasTravel == true ? animation::RootMotionMode::Planar : animation::RootMotionMode::None,
        .RootSamples = {buffers.Root.GetData(), buffers.Root.GetSize()},
        .RootEnd = buffers.End,
    };
    HumanClip clip;
    const AnimationStatus prepared =
        animation::TryPrepareClip(package, rig.Skeleton, { .MaxSamples = MAX_HUMAN_MOTION_SAMPLES }, clip.Clip);
    if (prepared != AnimationStatus::Success)
    {
        outReport.Animation = prepared;
        return RejectMotion(HumanMotionIssue::InvalidClip,
                            prepared == AnimationStatus::OutOfMemory ? GenerationStatus::OutOfMemory
                                                                     : GenerationStatus::ConstraintFailed,
                            outReport);
    }
    clip.Motion = model.Motion;
    clip.Source = source;
    clip.Contacts = foundation::Move(model.Contacts);
    inoutClip = foundation::Move(clip);
    outOutcome = HumanClipOutcome::Cooked;
    return GenerationStatus::Success;
}
} // namespace ludus::content::procedural
