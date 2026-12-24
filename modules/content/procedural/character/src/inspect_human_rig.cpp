// The measurements are the command's output, including in Release. Use the logging
// header's Info threshold in this translation unit even when the engine strips Info.
#if defined(LUDUS_COMPILED_LOG_LEVEL)
#    undef LUDUS_COMPILED_LOG_LEVEL
#endif

#include <ludus/content/procedural/character/human_motion.h>
#include <ludus/content/procedural/character/human_rig.h>

#include "internal/inspect_human.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#include <string_view>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::BorrowedView;
using foundation::logging::LogCategory;

constexpr LogCategory HUMAN_LOG{"Human"};
/// Body, weight, skeleton, binding and definition stages.
constexpr usize RIG_STAGE_COUNT = 6;
constexpr GenerationCacheLimits CACHE_LIMITS{RIG_STAGE_COUNT, usize{1} << 20U};
/// Matched times of the inspected motion: every 1/64 of its duration.
constexpr uint32 INSPECTION_SAMPLES = 65;
constexpr std::string_view HEX = "0123456789abcdef";
constexpr uint32 HEX_BITS = 4;
constexpr uint32 HEX_MASK = 15;

BorrowedView<const uint8> Borrow(const Bytes& bytes) noexcept
{
    return {bytes.Data().data(), bytes.Data().size()};
}

Text<GENERATION_DIGEST_BYTES * 2> FormatDigest(const GenerationDigest& digest) noexcept
{
    Text<GENERATION_DIGEST_BYTES * 2> text;
    for (usize i = 0; i < GENERATION_DIGEST_BYTES; ++i)
    {
        text.Data[i * 2] = HEX[digest.Data[i] >> HEX_BITS];
        text.Data[(i * 2) + 1] = HEX[digest.Data[i] & HEX_MASK];
    }
    text.Length = GENERATION_DIGEST_BYTES * 2;
    return text;
}

const char* GetDocumentName(HumanRigDocument document) noexcept
{
    return document == HumanRigDocument::Skin ? "rig-skin.json" : "rig.json";
}

void ReportRigFailure(GenerationStatus status, const HumanRigReport& report) noexcept
{
    const std::string_view subject = report.Subject.View();
    switch (report.Issue)
    {
        case HumanRigIssue::RejectedBody:
            ReportBodyFailure(status, report.Body);
            return;
        case HumanRigIssue::InvalidDocument:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "Invalid {} at '{}'. Check its version-one fields, IDs, vertices and tolerances against the "
                "neutral-human fixture.",
                GetDocumentName(report.Document),
                subject);
            return;
        case HumanRigIssue::StaleRig:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "{} does not match the family revision, topology or rig-skin.json bytes. Review the weights "
                "for this mesh, then update familyRevision, trianglesSha256 and skinSha256 in rig.json.",
                GetDocumentName(report.Document));
            return;
        case HumanRigIssue::InvalidPersistentId:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "'{}' uses ID {}, which is zero or already taken. Give it an unused nonzero ID.",
                            subject,
                            report.Element);
            return;
        case HumanRigIssue::DegenerateFrame:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "Joint '{}' has no usable frame ({} against minimum {}). Aim it at a separate joint and give "
                "it a pole that is not parallel to the bone.",
                subject,
                report.Value,
                report.Limit);
            return;
        case HumanRigIssue::InvalidSkeleton:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Animation rejected the skeleton (status {}). List every parent before its children in "
                            "jointOrder, one branch at a time.",
                            static_cast<uint32>(report.Animation));
            return;
        case HumanRigIssue::InvalidInfluence:
        case HumanRigIssue::UnnormalizedInfluence:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Vertex {} in rig-skin.json has invalid influences ({} against {}). Give it one to {} "
                            "distinct joints with positive weights that sum to one.",
                            report.Element,
                            report.Value,
                            report.Limit,
                            MAX_HUMAN_INFLUENCES);
            return;
        case HumanRigIssue::InvalidCorrection:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Correction '{}' cannot move weight at vertex {}. Remove the vertex, or choose a source "
                            "joint that influences it and keep at most {} influences.",
                            subject,
                            report.Element,
                            MAX_HUMAN_INFLUENCES);
            return;
        case HumanRigIssue::CollapsedLevel:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "Triangle {} of level '{}' turned over on this build (alignment {} against {}). Restore the "
                "last accepted controls or retriangulate that level.",
                report.Element,
                subject,
                report.Value,
                report.Limit);
            return;
        case HumanRigIssue::BindMismatch:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "Vertex {} of level '{}' moves {} m in the bind pose (limit {} m). Restore the last accepted "
                "rig.",
                report.Element,
                subject,
                report.Value,
                report.Limit);
            return;
        case HumanRigIssue::InvalidBinding:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Animation rejected the skin binding of level '{}' (status {}). Restore the last accepted "
                            "rig.",
                            subject,
                            static_cast<uint32>(report.Animation));
            return;
        default:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The rig cook stopped in {} (status {}). Check the input budgets and free memory, then "
                            "retry.",
                            GetDocumentName(report.Document),
                            static_cast<uint32>(status));
            return;
    }
}

const char* GetCheckName(HumanMotionIssue issue) noexcept
{
    switch (issue)
    {
        case HumanMotionIssue::ContactSlip:
            return "Contact slip above the maximum (m)";
        case HumanMotionIssue::GroundGap:
            return "Distance from the sole plane above the maximum (m)";
        case HumanMotionIssue::SocketDrift:
            return "Socket drift above the maximum (m)";
        case HumanMotionIssue::CollapsedJoint:
            return "Joint loop ratio below the minimum";
        case HumanMotionIssue::StretchedJoint:
            return "Joint loop ratio above the maximum";
        case HumanMotionIssue::EscapedBounds:
            return "Distance outside the joint bounds above the maximum (m)";
        default:
            return "Level distance above the maximum (m)";
    }
}

void ReportMotionFailure(GenerationStatus status, const HumanMotionReport& report) noexcept
{
    switch (report.Issue)
    {
        case HumanMotionIssue::None:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The motion stopped (status {}). Keep the document within {} bytes and {} samples and free "
                            "memory, then retry.",
                            static_cast<uint32>(status),
                            MAX_HUMAN_MOTION_BYTES,
                            MAX_HUMAN_MOTION_SAMPLES);
            return;
        case HumanMotionIssue::InvalidDocument:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "Invalid motion at '{}'. Check its version-one fields, sample counts, unit rotations, joint "
                "and socket names and contact times against the neutral-human walk.",
                report.Subject.View());
            return;
        case HumanMotionIssue::StaleMotion:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The motion was authored for another revision of rig '{}'. Review it on this rig, then "
                            "update rig and rigRevision.",
                            report.Subject.View());
            return;
        case HumanMotionIssue::InvalidClip:
        case HumanMotionIssue::StaleClip:
        case HumanMotionIssue::InvalidPose:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "Animation rejected the motion at {} s (status {}). Check its duration and sample rate, then "
                "cook it again for this rig.",
                report.TimeSeconds,
                static_cast<uint32>(report.Animation));
            return;
        default:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "{}: '{}' vertex {} at {} s measured {} against {}. Correct the motion or the weights there, "
                "or restore the last accepted build.",
                GetCheckName(report.Issue),
                report.Subject.View(),
                report.Element,
                report.TimeSeconds,
                report.Value,
                report.Limit);
            return;
    }
}

void LogRig(const HumanRig& rig) noexcept
{
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Rig {} revision {}, {} joints, leg length {} m",
                   rig.Rig.View(),
                   rig.Revision,
                   rig.Skeleton.GetJointCount(),
                   rig.LegLength);
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Skeleton compatibility {}, {}",
                   rig.Skeleton.GetCompatibility().High,
                   rig.Skeleton.GetCompatibility().Low);
    const BorrowedView<const animation::SkeletonJointRecord> joints = rig.Skeleton.GetJoints();
    for (usize j = 0; j < rig.Joints.GetSize(); ++j)
    {
        const foundation::math::Vector3 rest = joints[j].RestLocal.Translation;
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "Joint {} '{}' rests at ({}, {}, {}) m from its parent",
                       joints[j].JointId,
                       rig.Joints[j].View(),
                       rest.X,
                       rest.Y,
                       rest.Z);
    }
    for (const HumanSocket& socket : rig.Sockets)
    {
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "Socket {} '{}' on '{}' at ({}, {}, {}) m",
                       socket.SocketId,
                       socket.Socket.View(),
                       rig.Joints[socket.Joint].View(),
                       socket.Local.Translation.X,
                       socket.Local.Translation.Y,
                       socket.Local.Translation.Z);
    }
    for (const HumanSkinLevel& level : rig.Levels)
    {
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "Level '{}': {} vertices, {} indices, {} palette entries, bind error {} m",
                       level.Level.View(),
                       level.Positions.GetSize(),
                       level.Indices.GetSize(),
                       level.Binding.GetPaletteSize(),
                       level.BindError);
    }
    LUDUS_LOG_INFO(HUMAN_LOG, "Weights {}", FormatDigest(rig.Weights).View());
    LUDUS_LOG_INFO(HUMAN_LOG, "Definition {}", FormatDigest(rig.Definition).View());
}

void LogMotion(const HumanRig& rig, const HumanClip& clip, const HumanMotionMeasurements& m) noexcept
{
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Motion {} over {} s at {} matched times",
                   clip.Motion.View(),
                   clip.Clip.GetDurationSeconds(),
                   m.SampleCount);
    for (usize c = 0; c < clip.Contacts.GetSize(); ++c)
    {
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "Contact {} of socket {}, {} to {} s: slip {} m, ground gap {} m",
                       c,
                       clip.Contacts[c].SocketId,
                       clip.Contacts[c].BeginSeconds,
                       clip.Contacts[c].EndSeconds,
                       m.ContactSlip[c].Value,
                       m.GroundGap[c].Value);
    }
    for (usize s = 0; s < rig.Sockets.GetSize(); ++s)
    {
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "Socket '{}' drifts up to {} m at {} s",
                       rig.Sockets[s].Socket.View(),
                       m.SocketDrift[s].Value,
                       m.SocketDrift[s].TimeSeconds);
    }
    for (usize i = 0; i < rig.Loops.GetSize(); ++i)
    {
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "Loop '{}' perimeter ratio {} to {}, level distance {} m at {} s",
                       rig.Loops[i].Loop.View(),
                       m.Loops[i].MinimumRatio,
                       m.Loops[i].MaximumRatio,
                       m.Loops[i].LevelDistance.Value,
                       m.Loops[i].LevelDistance.TimeSeconds);
    }
    for (usize l = 1; l < rig.Levels.GetSize(); ++l)
    {
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "Switching to '{}' moves the surface up to {} m at {} s (vertex {})",
                       rig.Levels[l].Level.View(),
                       m.LevelDistance[l].Value,
                       m.LevelDistance[l].TimeSeconds,
                       m.LevelDistance[l].Element);
    }
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Bounds ({}, {}, {}) to ({}, {}, {}) m, largest escape {} m",
                   m.BoundsMinimum.X,
                   m.BoundsMinimum.Y,
                   m.BoundsMinimum.Z,
                   m.BoundsMaximum.X,
                   m.BoundsMaximum.Y,
                   m.BoundsMaximum.Z,
                   m.BoundsEscape.Value);
}
} // namespace

int InspectRig(const char* directory, const char* recipePath, const char* motionPathOrNull) noexcept
{
    Bytes family;
    Bytes mesh;
    Bytes body;
    Bytes targets;
    Bytes recipe;
    Bytes rigManifest;
    Bytes skin;
    Bytes motion;
    if (ReadFile(directory, "family.json", MAX_HUMAN_MANIFEST_BYTES, family) != Status::Ok ||
        ReadFile(directory, "mesh.json", MAX_HUMAN_MESH_BYTES, mesh) != Status::Ok ||
        ReadFile(directory, "body.json", MAX_HUMAN_BODY_BYTES, body) != Status::Ok ||
        ReadFile(directory, "targets.json", MAX_HUMAN_TARGETS_BYTES, targets) != Status::Ok ||
        ReadFile(directory, recipePath, MAX_HUMAN_RECIPE_BYTES, recipe) != Status::Ok ||
        ReadFile(directory, "rig.json", MAX_HUMAN_RIG_BYTES, rigManifest) != Status::Ok ||
        ReadFile(directory, "rig-skin.json", MAX_HUMAN_SKIN_BYTES, skin) != Status::Ok ||
        (motionPathOrNull != nullptr &&
         ReadFile(directory, motionPathOrNull, MAX_HUMAN_MOTION_BYTES, motion) != Status::Ok))
    {
        LUDUS_LOG_ERROR(
            HUMAN_LOG,
            "Check {} holds family.json, mesh.json, body.json, targets.json, rig.json (up to {} bytes), "
            "rig-skin.json (up to {} bytes), the recipe {} and any motion (relative paths, up to {} bytes).",
            directory,
            MAX_HUMAN_RIG_BYTES,
            MAX_HUMAN_SKIN_BYTES,
            recipePath,
            MAX_HUMAN_MOTION_BYTES);
        return 1;
    }
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    GenerationTrace trace(RIG_STAGE_COUNT);
    const HumanRigInputs inputs
    {
        .Body =
        {
            .Family = Borrow(family),
            .Mesh = Borrow(mesh),
            .Body = Borrow(body),
            .Targets = Borrow(targets),
            .Recipe = Borrow(recipe),
        },
        .Rig = Borrow(rigManifest),
        .Skin = Borrow(skin),
    };
    HumanRig rig;
    HumanRigReport report;
    GenerationStatus status = TryCookHumanRig(inputs, coordinator, trace, rig, report);
    if (status != GenerationStatus::Success)
    {
        ReportRigFailure(status, report);
        return 1;
    }
    LogRig(rig);
    if (motionPathOrNull == nullptr)
    {
        return 0;
    }
    HumanClip clip;
    HumanClipOutcome outcome = HumanClipOutcome::Reused;
    HumanMotionReport motionReport;
    HumanMotionMeasurements measurements;
    status = TryCookHumanClip(Borrow(motion), rig, clip, outcome, motionReport);
    if (status == GenerationStatus::Success)
    {
        status = TryEvaluateHumanMotion(rig, clip, INSPECTION_SAMPLES, measurements, motionReport);
    }
    if (status != GenerationStatus::Success)
    {
        ReportMotionFailure(status, motionReport);
        return 1;
    }
    LogMotion(rig, clip, measurements);
    return 0;
}
} // namespace ludus::content::procedural::human
