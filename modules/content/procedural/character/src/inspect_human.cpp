// The measurements are the command's output, including in Release. Use the logging
// header's Info threshold in this translation unit even when the engine strips Info.
#if defined(LUDUS_COMPILED_LOG_LEVEL)
#    undef LUDUS_COMPILED_LOG_LEVEL
#endif

#include <ludus/content/procedural/character/human_body.h>
#include <ludus/content/procedural/character/human_dialogue.h>
#include <ludus/content/procedural/character/human_face.h>
#include <ludus/content/procedural/character/human_family.h>

#include "internal/inspect_human.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#include <string_view>

namespace
{
using namespace ludus::content;
using namespace ludus::content::procedural;
using namespace ludus::foundation::logging;
using ludus::foundation::StaticArray;

constexpr LogCategory HUMAN_LOG{"Human"};
constexpr usize FACE_STAGE_COUNT = 3;
constexpr usize COMBINED_STAGE_COUNT = FACE_STAGE_COUNT + 2;
constexpr GenerationCacheLimits CACHE_LIMITS{COMBINED_STAGE_COUNT, usize{1} << 20U};
// Program name plus the family directory, optionally followed by a recipe path.
constexpr int FAMILY_ARGUMENT_COUNT = 2;
constexpr int BODY_ARGUMENT_COUNT = 3;
// Program name, directory, --face and a recipe, optionally followed by a transient pose.
constexpr int FACE_ARGUMENT_COUNT = 4;
constexpr int POSE_ARGUMENT_COUNT = 5;
constexpr int RECIPE_ARGUMENT = 3;
constexpr int POSE_ARGUMENT = 4;
constexpr int DIALOGUE_ARGUMENT_COUNT = 6;
constexpr int OUTPUT_ARGUMENT = 5;
constexpr std::string_view DIALOGUE_OPTION = "--dialogue";
// Program name, directory, --rig and a body recipe, optionally followed by a motion.
constexpr int RIG_ARGUMENT_COUNT = 4;
constexpr int MOTION_ARGUMENT_COUNT = 5;
constexpr int MOTION_ARGUMENT = 4;
constexpr std::string_view FACE_OPTION = "--face";
constexpr std::string_view BODY_OPTION = "--body";
constexpr int BODY_OPTION_ARGUMENTS = 2;

int InspectFamily(const char* directory) noexcept
{
    Bytes manifest;
    Bytes mesh;
    if (ReadFile(directory, "family.json", MAX_HUMAN_MANIFEST_BYTES, manifest) != Status::Ok ||
        ReadFile(directory, "mesh.json", MAX_HUMAN_MESH_BYTES, mesh) != Status::Ok)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Check {}/family.json (up to {} bytes) and mesh.json (up to {} bytes) are readable.",
                        directory,
                        MAX_HUMAN_MANIFEST_BYTES,
                        MAX_HUMAN_MESH_BYTES);
        return 1;
    }
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    GenerationTrace trace(1);
    HumanInspection inspection;
    const GenerationStatus status = TryCookHumanFamily({manifest.Data().data(), manifest.Data().size()},
                                                       {mesh.Data().data(), mesh.Data().size()},
                                                       coordinator,
                                                       trace,
                                                       inspection);
    if (status != GenerationStatus::Success)
    {
        if (status == GenerationStatus::CapacityExceeded)
        {
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} exceeds an H0 limit. Check the JSON budgets and reduce the mesh to at most {} vertices "
                            "and {} triangles.",
                            directory,
                            MAX_HUMAN_VERTICES,
                            MAX_HUMAN_TRIANGLES);
        }
        else if (status == GenerationStatus::ConstraintFailed)
        {
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Check {} for mismatched SHA-256 values, a broken neck loop or swapped landmarks. Restore "
                            "the matching mesh and family revision.",
                            directory);
        }
        else if (status == GenerationStatus::OutOfMemory)
        {
            LUDUS_LOG_ERROR(HUMAN_LOG, "Free memory before inspecting {} again.", directory);
        }
        else
        {
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Invalid family in {}. Check the version-one fields, unique IDs, guide order, triangle "
                            "indices and weights against the neutral-human fixture.",
                            directory);
        }
        return 1;
    }
    const auto report = [](const char* name, ludus::foundation::math::Vector3d point) noexcept {
        LUDUS_LOG_INFO(HUMAN_LOG, "{} = ({}, {}, {}) m", name, point.X, point.Y, point.Z);
    };
    report("Crown", inspection.Crown);
    report("Sole", inspection.Sole);
    report("Left shoulder", inspection.LeftShoulder);
    report("Right shoulder", inspection.RightShoulder);
    report("Left eye", inspection.LeftEye);
    report("Right eye", inspection.RightEye);
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Stature {} m, shoulder breadth {} m, eye separation {} m",
                   inspection.Stature,
                   inspection.ShoulderBreadth,
                   inspection.EyeSeparation);
    return 0;
}
const char* GetDocumentName(HumanBodyDocument document) noexcept
{
    switch (document)
    {
        case HumanBodyDocument::Family:
            return "family.json or mesh.json";
        case HumanBodyDocument::Body:
            return "body.json";
        case HumanBodyDocument::Targets:
            return "targets.json";
        case HumanBodyDocument::Recipe:
            return "the recipe";
        default:
            return "the inputs";
    }
}

const char* GetCheckName(HumanBodyIssue issue) noexcept
{
    switch (issue)
    {
        case HumanBodyIssue::CollapsedTriangle:
            return "Triangle area ratio below the minimum";
        case HumanBodyIssue::StretchedTriangle:
            return "Triangle area ratio above the maximum";
        case HumanBodyIssue::InvertedTriangle:
            return "Triangle normal alignment below the minimum";
        case HumanBodyIssue::StretchedSeam:
            return "Neck seam stretch above the maximum";
        case HumanBodyIssue::DetachedGuide:
            return "Guide drift above the maximum";
        case HumanBodyIssue::ShortBone:
            return "Bone length below the minimum";
        default:
            return "New self-intersection";
    }
}

} // namespace

namespace ludus::content::procedural::human
{
void ReportBodyFailure(GenerationStatus status, const HumanBodyReport& report) noexcept
{
    const std::string_view first = report.FirstControl.View();
    const std::string_view second = report.SecondControl.View();
    const std::string_view measurement = report.Measurement.View();
    const std::string_view repair = report.RepairControl.View();
    switch (report.Issue)
    {
        case HumanBodyIssue::InvalidDocument:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "Invalid {}. Check its version-one fields, IDs, ranges and offsets against the neutral-human "
                "fixture.",
                GetDocumentName(report.Document));
            return;
        case HumanBodyIssue::StaleTargets:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "{} does not match the family revision, topology or targets.json bytes. Re-export the targets "
                "for this family and update familyRevision, trianglesSha256 and targetsSha256 in body.json.",
                GetDocumentName(report.Document));
            return;
        case HumanBodyIssue::UnknownControl:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Control '{}' is not declared. Use an ID from controlOrder in body.json.",
                            first);
            return;
        case HumanBodyIssue::ControlOutOfRange:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} = {} is outside [{}, {}]. Set {} to {}.",
                            first,
                            report.Value,
                            report.SupportedMinimum,
                            report.SupportedMaximum,
                            repair,
                            report.RepairValue);
            return;
        case HumanBodyIssue::UnknownMeasurement:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Measurement '{}' has no calibrated control. Request one listed under calibration in "
                            "body.json, or set the control directly.",
                            measurement);
            return;
        case HumanBodyIssue::DuplicateRequest:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} is set directly and through the {} request. Remove one of them from the recipe.",
                            first,
                            measurement);
            return;
        case HumanBodyIssue::UnreachableMeasurement:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "{} {} m is outside the {} to {} m that {} reaches with the other controls. Set {} to {}, or "
                "change the other controls.",
                measurement,
                report.Value,
                report.SupportedMinimum,
                report.SupportedMaximum,
                first,
                repair,
                report.RepairValue);
            return;
        case HumanBodyIssue::IncompatibleControls:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} and {} sum to {}, above their combined limit {}. Set {} to {}.",
                            first,
                            second,
                            report.Value,
                            report.Limit,
                            repair,
                            report.RepairValue);
            return;
        case HumanBodyIssue::MeasurementMismatch:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} reached {} m instead of {} m. Request it alone or set {} directly.",
                            measurement,
                            report.Value,
                            report.Limit,
                            first);
            return;
        case HumanBodyIssue::None:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "The body cook stopped in {} (status {}). Check the input budgets and free memory, then retry.",
                GetDocumentName(report.Document),
                static_cast<uint32>(status));
            return;
        default:
            break;
    }
    if (report.HasRepair == true)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "{} at element {} ({} against limit {}), driven by {} {}. Set {} to {}, the largest value that "
                        "passes every check.",
                        GetCheckName(report.Issue),
                        report.Element,
                        report.Value,
                        report.Limit,
                        first,
                        second,
                        repair,
                        report.RepairValue);
        return;
    }
    LUDUS_LOG_ERROR(HUMAN_LOG,
                    "{} at element {} ({} against limit {}), driven by {} {}. Restore the last accepted controls.",
                    GetCheckName(report.Issue),
                    report.Element,
                    report.Value,
                    report.Limit,
                    first,
                    second);
}
} // namespace ludus::content::procedural::human

namespace
{
int InspectBody(const char* directory, const char* recipePath) noexcept
{
    Bytes family;
    Bytes mesh;
    Bytes body;
    Bytes targets;
    Bytes recipe;
    if (ReadFile(directory, "family.json", MAX_HUMAN_MANIFEST_BYTES, family) != Status::Ok ||
        ReadFile(directory, "mesh.json", MAX_HUMAN_MESH_BYTES, mesh) != Status::Ok ||
        ReadFile(directory, "body.json", MAX_HUMAN_BODY_BYTES, body) != Status::Ok ||
        ReadFile(directory, "targets.json", MAX_HUMAN_TARGETS_BYTES, targets) != Status::Ok ||
        ReadFile(directory, recipePath, MAX_HUMAN_RECIPE_BYTES, recipe) != Status::Ok)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Check {} holds family.json, mesh.json, body.json (up to {} bytes), targets.json (up to {} "
                        "bytes) and the recipe {} (a relative path, up to {} bytes).",
                        directory,
                        MAX_HUMAN_BODY_BYTES,
                        MAX_HUMAN_TARGETS_BYTES,
                        recipePath,
                        MAX_HUMAN_RECIPE_BYTES);
        return 1;
    }
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    GenerationTrace trace(2);
    HumanBody person;
    HumanBodyReport report;
    const HumanBodyInputs inputs
    {
        .Family = {family.Data().data(), family.Data().size()},
        .Mesh = {mesh.Data().data(), mesh.Data().size()},
        .Body = {body.Data().data(), body.Data().size()},
        .Targets = {targets.Data().data(), targets.Data().size()},
        .Recipe = {recipe.Data().data(), recipe.Data().size()},
    };
    const GenerationStatus status = TryCookHumanBody(inputs, coordinator, trace, person, report);
    if (status != GenerationStatus::Success)
    {
        human::ReportBodyFailure(status, report);
        return 1;
    }
    const HumanBodyMeasurements& m = person.Measurements;
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Stature {} m, shoulder breadth {} m, eye separation {} m",
                   m.Stature,
                   m.ShoulderBreadth,
                   m.EyeSeparation);
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Arms {} / {} m, legs {} / {} m (left / right)",
                   m.LeftArmLength,
                   m.RightArmLength,
                   m.LeftLegLength,
                   m.RightLegLength);
    LUDUS_LOG_INFO(HUMAN_LOG, "Girths: chest {} m, waist {} m, hip {} m", m.ChestGirth, m.WaistGirth, m.HipGirth);
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Silhouette {} m wide, {} m deep, {} m high",
                   m.SilhouetteWidth,
                   m.SilhouetteDepth,
                   m.SilhouetteHeight);
    const HumanBodyQuality& q = person.Quality;
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Area ratio {} to {}, normal alignment {}, seam stretch {}, guide drift {} m, shortest bone {} m, "
                   "new intersections {}",
                   q.MinimumAreaRatio,
                   q.MaximumAreaRatio,
                   q.MinimumNormalAlignment,
                   q.MaximumSeamStretch,
                   q.MaximumGuideDrift,
                   q.MinimumBoneLength,
                   q.NewIntersections);
    for (usize i = 0; i < person.ControlCount; ++i)
    {
        LUDUS_LOG_INFO(HUMAN_LOG, "Control {} in body.json controlOrder = {}", i, person.Controls[i]);
    }
    return 0;
}
const char* GetFaceDocumentName(HumanFaceDocument document) noexcept
{
    switch (document)
    {
        case HumanFaceDocument::Family:
            return "family.json or mesh.json";
        case HumanFaceDocument::Face:
            return "face.json";
        case HumanFaceDocument::Targets:
            return "face-targets.json";
        case HumanFaceDocument::Recipe:
            return "the face recipe";
        case HumanFaceDocument::Pose:
            return "the pose";
        default:
            return "the inputs";
    }
}

const char* GetFaceCheckName(HumanFaceIssue issue) noexcept
{
    switch (issue)
    {
        case HumanFaceIssue::InvertedTriangle:
            return "Triangle normal alignment below the minimum";
        case HumanFaceIssue::CollapsedTriangle:
            return "Triangle area ratio below the minimum";
        case HumanFaceIssue::StretchedTriangle:
            return "Triangle area ratio above the maximum";
        case HumanFaceIssue::StretchedTransition:
            return "Neck transition edge stretch above the maximum";
        case HumanFaceIssue::CrossedEyelid:
            return "Upper eyelid below the lower eyelid";
        case HumanFaceIssue::UnexpectedLidState:
            return "Eyelids open or closed against the pose test";
        case HumanFaceIssue::GlobePenetration:
            return "Eyelid inside the eye globe";
        case HumanFaceIssue::DetachedEyelid:
            return "Eyelid clearance from the globe above the maximum";
        case HumanFaceIssue::CrossedLips:
            return "Upper lip below the lower lip";
        case HumanFaceIssue::UnexpectedLipState:
            return "Lips sealed or open against the pose test";
        case HumanFaceIssue::TeethThroughLips:
            return "Teeth clearance behind the lips below the minimum";
        case HumanFaceIssue::MisplacedAnchor:
            return "Feature drift from its attachment above the maximum";
        default:
            return "New self-intersection";
    }
}

void ReportFaceFailure(GenerationStatus status, const HumanFaceReport& report) noexcept
{
    const std::string_view first = report.FirstControl.View();
    const std::string_view second = report.SecondControl.View();
    const std::string_view repair = report.RepairControl.View();
    // Identity checks run on the face at rest; expression checks name their pose test.
    const std::string_view state = report.PoseTest.Length == 0 ? std::string_view{"rest"} : report.PoseTest.View();
    switch (report.Issue)
    {
        case HumanFaceIssue::RejectedBody:
            human::ReportBodyFailure(status, report.Body);
            return;
        case HumanFaceIssue::InvalidHeadHeight:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Include the crown in the face region and keep it above the neck in the body targets.");
            return;
        case HumanFaceIssue::InvalidDocument:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Invalid {}. Check its version-one fields, IDs, ranges, features and offsets against "
                            "the neutral-human fixture.",
                            GetFaceDocumentName(report.Document));
            return;
        case HumanFaceIssue::StaleTargets:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} does not match the family revision, topology or face-targets.json bytes. Re-export "
                            "the face targets and update familyRevision, trianglesSha256 and targetsSha256 in "
                            "face.json.",
                            GetFaceDocumentName(report.Document));
            return;
        case HumanFaceIssue::UnknownControl:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Control '{}' is not declared. Use an ID from controlOrder in face.json.",
                            first);
            return;
        case HumanFaceIssue::UnknownExpression:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Expression '{}' is not declared. Use an ID from expressionOrder in face.json.",
                            first);
            return;
        case HumanFaceIssue::ExpressionInRecipe:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Expression '{}' is transient and cannot be saved in a face recipe. Move it to a pose.",
                            first);
            return;
        case HumanFaceIssue::ControlInPose:
            LUDUS_LOG_ERROR(HUMAN_LOG, "Identity control '{}' cannot be posed. Move it to the face recipe.", first);
            return;
        case HumanFaceIssue::ControlOutOfRange:
        case HumanFaceIssue::ExpressionOutOfRange:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} = {} is outside [{}, {}]. Set {} to {}.",
                            first,
                            report.Value,
                            report.SupportedMinimum,
                            report.SupportedMaximum,
                            repair,
                            report.RepairValue);
            return;
        case HumanFaceIssue::IdentityMismatch:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The recipe does not reproduce the cooked identity. Pose the face with the recipe it "
                            "was cooked from.");
            return;
        case HumanFaceIssue::None:
            LUDUS_LOG_ERROR(
                HUMAN_LOG,
                "The face cook stopped in {} (status {}). Check the input budgets and free memory, then retry.",
                GetFaceDocumentName(report.Document),
                static_cast<uint32>(status));
            return;
        default:
            break;
    }
    if (report.HasRepair == true)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "{} at {} element {} under {} ({} against limit {}), driven by {} {}. Set {} to {}, "
                        "the value closest to the request that passes every check.",
                        GetFaceCheckName(report.Issue),
                        report.Feature.View(),
                        report.Element,
                        state,
                        report.Value,
                        report.Limit,
                        first,
                        second,
                        repair,
                        report.RepairValue);
        return;
    }
    LUDUS_LOG_ERROR(HUMAN_LOG,
                    "{} at {} element {} under {} ({} against limit {}), driven by {} {}. Correct the "
                    "target in face-targets.json or restore the last accepted controls.",
                    GetFaceCheckName(report.Issue),
                    report.Feature.View(),
                    report.Element,
                    state,
                    report.Value,
                    report.Limit,
                    first,
                    second);
}

void LogFaceMeasurements(const HumanFaceMeasurements& m, const HumanFaceQuality& q) noexcept
{
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Eye separation {} m, globe radius {} / {} m, lid gap {} / {} m (left / right)",
                   m.EyeSeparation,
                   m.LeftGlobeRadius,
                   m.RightGlobeRadius,
                   m.LeftLidGap,
                   m.RightLidGap);
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Lip gap {} m, mouth width {} m, nose projection {} m, jaw width {} m",
                   m.LipGap,
                   m.MouthWidth,
                   m.NoseProjection,
                   m.JawWidth);
    constexpr StaticArray<const char*, HUMAN_FACE_CAMERA_COUNT> CAMERA_NAMES{{"Front", "Three-quarter", "Profile"}};
    for (usize camera = 0; camera < HUMAN_FACE_CAMERA_COUNT; ++camera)
    {
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "{} view {} m wide, {} m high",
                       CAMERA_NAMES[camera],
                       m.Views[camera].Width,
                       m.Views[camera].Height);
    }
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Area ratio {} to {}, normal alignment {}, transition stretch {}, seam displacement {} m, lid "
                   "clearance {} to {} m, teeth clearance {} m, anchor drift {} m, new intersections {}",
                   q.MinimumAreaRatio,
                   q.MaximumAreaRatio,
                   q.MinimumNormalAlignment,
                   q.MaximumTransitionStretch,
                   q.MaximumSeamDisplacement,
                   q.MinimumLidClearance,
                   q.MaximumLidClearance,
                   q.MinimumTeethClearance,
                   q.MaximumAnchorDrift,
                   q.NewIntersections);
}

struct FaceOptions final
{
    const char* OutputPathOrNull = nullptr;
    const char* PosePathOrNull = nullptr;
    const char* BodyPathOrNull = nullptr;
};

int InspectFace(const char* directory, const char* recipePath, const FaceOptions& options) noexcept
{
    Bytes family;
    Bytes mesh;
    Bytes face;
    Bytes targets;
    Bytes recipe;
    Bytes pose;
    const usize poseLimit = options.OutputPathOrNull == nullptr ? MAX_HUMAN_FACE_POSE_BYTES : MAX_HUMAN_DIALOGUE_BYTES;
    Bytes body;
    Bytes bodyTargets;
    Bytes bodyRecipe;
    if (options.BodyPathOrNull != nullptr &&
        (ReadFile(directory, "body.json", MAX_HUMAN_BODY_BYTES, body) != Status::Ok ||
         ReadFile(directory, "targets.json", MAX_HUMAN_TARGETS_BYTES, bodyTargets) != Status::Ok ||
         ReadFile(directory, options.BodyPathOrNull, MAX_HUMAN_RECIPE_BYTES, bodyRecipe) != Status::Ok ||
         body.Data().empty() == true || bodyTargets.Data().empty() == true || bodyRecipe.Data().empty() == true))
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Check {} contains body.json, targets.json and {} with nonempty body data.",
                        directory,
                        options.BodyPathOrNull);
        return 1;
    }
    if (ReadFile(directory, "family.json", MAX_HUMAN_MANIFEST_BYTES, family) != Status::Ok ||
        ReadFile(directory, "mesh.json", MAX_HUMAN_MESH_BYTES, mesh) != Status::Ok ||
        ReadFile(directory, "face.json", MAX_HUMAN_FACE_BYTES, face) != Status::Ok ||
        ReadFile(directory, "face-targets.json", MAX_HUMAN_FACE_TARGETS_BYTES, targets) != Status::Ok ||
        ReadFile(directory, recipePath, MAX_HUMAN_FACE_RECIPE_BYTES, recipe) != Status::Ok ||
        (options.PosePathOrNull != nullptr &&
         ReadFile(directory, options.PosePathOrNull, poseLimit, pose) != Status::Ok))
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Check {} holds family.json, mesh.json, face.json (up to {} bytes), face-targets.json (up "
                        "to {} bytes), the recipe {} and any pose or clip (relative path, up to {} bytes).",
                        directory,
                        MAX_HUMAN_FACE_BYTES,
                        MAX_HUMAN_FACE_TARGETS_BYTES,
                        recipePath,
                        poseLimit);
        return 1;
    }
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    GenerationTrace trace(COMBINED_STAGE_COUNT);
    HumanFace identity;
    HumanFaceReport report;
    const HumanFaceInputs inputs
    {
        .Family = {family.Data().data(), family.Data().size()},
        .Mesh = {mesh.Data().data(), mesh.Data().size()},
        .Face = {face.Data().data(), face.Data().size()},
        .Targets = {targets.Data().data(), targets.Data().size()},
        .Recipe = {recipe.Data().data(), recipe.Data().size()},
        .Body = {body.Data().data(), body.Data().size()},
        .BodyTargets = {bodyTargets.Data().data(), bodyTargets.Data().size()},
        .BodyRecipe = {bodyRecipe.Data().data(), bodyRecipe.Data().size()},
    };
    GenerationStatus status = TryCookHumanFace(inputs, coordinator, trace, identity, report);
    if (status != GenerationStatus::Success)
    {
        ReportFaceFailure(status, report);
        return 1;
    }
    if (options.BodyPathOrNull != nullptr)
    {
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "Body {} with stature {} m",
                       options.BodyPathOrNull,
                       identity.Body.Measurements.Stature);
    }
    LogFaceMeasurements(identity.Measurements, identity.Quality);
    for (usize i = 0; i < identity.ControlCount; ++i)
    {
        LUDUS_LOG_INFO(HUMAN_LOG, "Control {} in face.json controlOrder = {}", i, identity.Controls[i]);
    }
    for (usize i = 0; i < identity.PoseTestCount; ++i)
    {
        const HumanFacePoseResult& result = identity.PoseTests[i];
        LUDUS_LOG_INFO(HUMAN_LOG, "Pose test '{}' passed:", result.PoseTest.View());
        LogFaceMeasurements(result.Measurements, result.Quality);
    }
    if (options.PosePathOrNull == nullptr)
    {
        return 0;
    }
    if (options.OutputPathOrNull != nullptr)
    {
        return human::InspectDialogue(inputs,
                                      identity,
                                      {pose.Data().data(), pose.Data().size()},
                                      options.OutputPathOrNull);
    }
    HumanFacePose posed;
    status = TryPoseHumanFace(inputs, {pose.Data().data(), pose.Data().size()}, identity, posed, report);
    if (status != GenerationStatus::Success)
    {
        ReportFaceFailure(status, report);
        return 1;
    }
    LUDUS_LOG_INFO(HUMAN_LOG, "Pose {}:", options.PosePathOrNull);
    LogFaceMeasurements(posed.Measurements, posed.Quality);
    return 0;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    LogConfig config{};
    config.EnableConsole = true;
    config.EnableFile = false;
    (void)LogSystem::Initialize(config);
    int result = 1;
    const bool hasBody = (argumentCount == FACE_ARGUMENT_COUNT + BODY_OPTION_ARGUMENTS ||
                          argumentCount == POSE_ARGUMENT_COUNT + BODY_OPTION_ARGUMENTS) &&
                         std::string_view(arguments[argumentCount - BODY_OPTION_ARGUMENTS]) == BODY_OPTION;
    const int faceArguments = hasBody == true ? argumentCount - BODY_OPTION_ARGUMENTS : argumentCount;
    if (argumentCount == FAMILY_ARGUMENT_COUNT)
    {
        result = InspectFamily(arguments[1]);
    }
    else if (argumentCount == BODY_ARGUMENT_COUNT)
    {
        result = InspectBody(arguments[1], arguments[2]);
    }
    else if (argumentCount == DIALOGUE_ARGUMENT_COUNT && std::string_view(arguments[2]) == DIALOGUE_OPTION)
    {
        const FaceOptions options
        {
            .OutputPathOrNull = arguments[OUTPUT_ARGUMENT],
            .PosePathOrNull = arguments[POSE_ARGUMENT],
        };
        result = InspectFace(arguments[1], arguments[RECIPE_ARGUMENT], options);
    }
    else if ((faceArguments == FACE_ARGUMENT_COUNT || faceArguments == POSE_ARGUMENT_COUNT) &&
             std::string_view(arguments[2]) == FACE_OPTION)
    {
        const FaceOptions options
        {
            .PosePathOrNull = faceArguments == POSE_ARGUMENT_COUNT ? arguments[POSE_ARGUMENT] : nullptr,
            .BodyPathOrNull = hasBody == true ? arguments[argumentCount - 1] : nullptr,
        };
        result = InspectFace(arguments[1], arguments[RECIPE_ARGUMENT], options);
    }
    else if ((argumentCount == RIG_ARGUMENT_COUNT || argumentCount == MOTION_ARGUMENT_COUNT) &&
             std::string_view(arguments[2]) == human::RIG_OPTION)
    {
        const char* motionPathOrNull = argumentCount == MOTION_ARGUMENT_COUNT ? arguments[MOTION_ARGUMENT] : nullptr;
        result = human::InspectRig(arguments[1], arguments[RECIPE_ARGUMENT], motionPathOrNull);
    }
    else
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Run ludus_inspect_human <directory containing family.json and mesh.json> [recipe relative to "
                        "the directory, with body.json and targets.json beside the family], or ludus_inspect_human "
                        "<directory> --face <face recipe> [pose] [--body <body recipe>], with face.json and "
                        "face-targets.json beside the family, --dialogue <face recipe> <clip> <new output.json> "
                        "for a sampled performance, or ludus_inspect_human <directory> --rig <body recipe> [motion], "
                        "with rig.json and "
                        "rig-skin.json beside the body documents.");
    }
    (void)LogSystem::Shutdown();
    return result;
}
