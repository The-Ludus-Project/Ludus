#include <ludus/content/procedural/character/human_dialogue.h>

#include "internal/human_face_model.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <string_view>

namespace ludus::content::procedural
{
namespace
{
using namespace human;
using namespace foundation::math;
using foundation::Array;

constexpr uint64 MAPPING_VERSION = 1;
constexpr std::string_view FACE_ID = "ludus/neutral-adult/face";
constexpr uint64 FACE_REVISION = 1;
constexpr float64 MAX_YAW_DEGREES = 10;
constexpr float64 MAX_AIM_DEGREES = 20;
constexpr float64 BROW_HEIGHT = 0.019;
constexpr float64 BROW_TRAVEL = 0.006;
constexpr float64 CORNER_LIFT = 0.005;
constexpr float64 CORNER_PULL = 0.002;
constexpr float64 ROUND_INSET = 0.004;
constexpr float64 ROUND_DEPTH = 0.003;

struct Controls final
{
    float64 LeftLid = 0;
    float64 RightLid = 0;
    float64 LeftBrow = 0;
    float64 RightBrow = 0;
    float64 AimX = 0;
    float64 AimY = 0;
    float64 LeftCorner = 0;
    float64 RightCorner = 0;
    float64 Seal = 0;
    float64 Round = 0;
    float64 Jaw = 0;
    float64 Yaw = 0;
};

struct Channel final
{
    std::string_view Name;
    float64 Controls::* Field;
    float64 Minimum = 0;
    float64 Maximum = 1;
};

constexpr usize CHANNEL_COUNT = 12;
constexpr StaticArray<Channel, CHANNEL_COUNT> CHANNELS{{
    {"left-lid", &Controls::LeftLid},
    {"right-lid", &Controls::RightLid},
    {"left-brow", &Controls::LeftBrow, -1},
    {"right-brow", &Controls::RightBrow, -1},
    {"aim-x", &Controls::AimX, -1},
    {"aim-y", &Controls::AimY, -1},
    {"left-corner", &Controls::LeftCorner, -1},
    {"right-corner", &Controls::RightCorner, -1},
    {"lip-seal", &Controls::Seal},
    {"round", &Controls::Round},
    {"jaw-open", &Controls::Jaw},
    {"yaw-degrees", &Controls::Yaw, -MAX_YAW_DEGREES, MAX_YAW_DEGREES},
}};

// Validate through the last key even when sampling the first frame.
bool TrySampleCurve(JsonValue keys,
                    uint32 lastFrame,
                    const Channel& channel,
                    float64 frame,
                    float64& outValue,
                    HumanFaceReport& inoutReport) noexcept
{
    if (keys.Array() == false || keys.Count() == 0 || keys.Count() > lastFrame + 1)
    {
        return false;
    }
    foundation::parsing::JsonArrayReader reader(keys);
    float64 previous = 0;
    float64 previousValue = 0;
    for (usize i = 0; i < keys.Count(); ++i)
    {
        const JsonValue key = reader.ReadNext();
        uint64 index = 0;
        float64 value = 0;
        if (key.Count() != 2 || key.At(0).Integer(index) == false || index > lastFrame ||
            TryReadFinite(key.At(1), value) == false)
        {
            return false;
        }
        const float64 time = static_cast<float64>(index);
        if (i != 0 && time <= previous)
        {
            return false;
        }
        if (value < channel.Minimum || value > channel.Maximum)
        {
            inoutReport.Issue = HumanFaceIssue::ExpressionOutOfRange;
            inoutReport.SupportedMinimum = channel.Minimum;
            inoutReport.SupportedMaximum = channel.Maximum;
            inoutReport.Value = value;
            inoutReport.Element = static_cast<uint32>(index);
            return false;
        }
        if (i == 0 || frame >= time)
        {
            outValue = value;
        }
        else if (frame > previous)
        {
            outValue = Lerp(previousValue, value, (frame - previous) / (time - previous));
        }
        previous = time;
        previousValue = value;
    }
    return true;
}

GenerationStatus
ReadClip(Input bytes, float64 frame, Controls& outControls, uint32& outLastFrame, HumanFaceReport& outReport) noexcept
{
    outReport = {};
    outReport.Document = HumanFaceDocument::Pose;
    outReport.Issue = HumanFaceIssue::InvalidDocument;
    JsonDocument document;
    const GenerationStatus status = ReadDocument(bytes, MAX_HUMAN_DIALOGUE_BYTES, document);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const JsonValue root = document.Root();
    const JsonValue curves = root.Get("curves");
    uint64 mapping = 0;
    uint64 last = 0;
    if (root.Fields({"mapping", "lastFrame", "curves"}) == false || root.Get("mapping").Integer(mapping) == false ||
        mapping != MAPPING_VERSION || root.Get("lastFrame").Integer(last) == false || last > MAX_HUMAN_DIALOGUE_FRAME ||
        IsFinite(frame) == false || frame < 0 || frame > static_cast<float64>(last) || curves.Object() == false)
    {
        return GenerationStatus::InvalidInput;
    }
    outLastFrame = static_cast<uint32>(last);
    StaticArray<bool, CHANNEL_COUNT> seen{};
    for (usize i = 0; i < curves.MemberCount(); ++i)
    {
        std::string_view name;
        JsonValue keys;
        if (curves.MemberAt(i, name, keys) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        usize slot = 0;
        while (slot < CHANNEL_COUNT && CHANNELS[slot].Name != name)
        {
            ++slot;
        }
        if (slot == CHANNEL_COUNT)
        {
            SetReportId(name, outReport.FirstControl);
            outReport.Issue = HumanFaceIssue::UnknownExpression;
            return GenerationStatus::InvalidInput;
        }
        const Channel& channel = CHANNELS[slot];
        if (seen[slot] == true ||
            TrySampleCurve(keys, outLastFrame, channel, frame, outControls.*channel.Field, outReport) == false)
        {
            SetReportId(name, outReport.FirstControl);
            return GenerationStatus::InvalidInput;
        }
        seen[slot] = true;
    }
    outReport = {};
    return GenerationStatus::Success;
}

constexpr usize Index(HumanFaceFeature feature) noexcept
{
    return static_cast<usize>(feature);
}

void PoseMouth(const Controls& controls, Array<Vector3d>& inoutFeatures) noexcept
{
    using enum HumanFaceFeature;
    Vector3d& upper = inoutFeatures[Index(UpperLip)];
    Vector3d& lower = inoutFeatures[Index(LowerLip)];
    // Meet halfway without moving the teeth or undoing the underlying H2 jaw.
    const Vector3d contact = (upper + lower) * 0.5;
    upper = upper + (contact - upper) * controls.Seal;
    lower = lower + (contact - lower) * controls.Seal;
    upper.Z += controls.Round * ROUND_DEPTH;
    lower.Z += controls.Round * ROUND_DEPTH;
    for (HumanFaceFeature side : {LeftMouthCorner, RightMouthCorner})
    {
        const bool isLeft = side == LeftMouthCorner;
        const float64 lift = isLeft == true ? controls.LeftCorner : controls.RightCorner;
        Vector3d& corner = inoutFeatures[Index(side)];
        corner.X += (isLeft == true ? 1 : -1) * (lift * CORNER_PULL - controls.Round * ROUND_INSET);
        corner.Y += lift * CORNER_LIFT;
    }
}

struct Turn final
{
    Vector3d Pivot;
    float64 Cosine;
    float64 Sine;
};

Vector3d RotatePoint(const Turn& turn, Vector3d point) noexcept
{
    if (turn.Sine == 0)
    {
        return point;
    }
    const Vector3d delta = point - turn.Pivot;
    return {turn.Pivot.X + turn.Cosine * delta.X + turn.Sine * delta.Z,
            point.Y,
            turn.Pivot.Z - turn.Sine * delta.X + turn.Cosine * delta.Z};
}

bool TryTurnHead(const FaceModel& model,
                 const FaceSurface& surface,
                 const Controls& controls,
                 HumanDialoguePose& inoutPose) noexcept
{
    if (inoutPose.Points.TryAddRange({surface.Points.GetData(), surface.Points.GetSize()}) == false)
    {
        return false;
    }
    Vector3d pivot{};
    for (uint32 vertex : model.Neck)
    {
        pivot = pivot + surface.Points[vertex];
    }
    pivot = pivot * (1.0 / static_cast<float64>(model.Neck.GetSize()));
    const float64 yaw = DegreesToRadians(controls.Yaw);
    const Turn turn{pivot, Cos(yaw), Sin(yaw)};
    for (uint32 vertex : model.Region)
    {
        inoutPose.Points[vertex] = RotatePoint(turn, surface.Points[vertex]);
    }
    // The first ring above the fixed seam shares the twist with the upper neck.
    for (uint32 vertex : model.Transition)
    {
        const Vector3d point = surface.Points[vertex];
        inoutPose.Points[vertex] = point + (inoutPose.Points[vertex] - point) * 0.5;
    }
    for (usize i = 0; i < HUMAN_FACE_FEATURE_COUNT; ++i)
    {
        inoutPose.Features[i] = RotatePoint(turn, surface.Features[i]);
    }
    const float64 horizontal = DegreesToRadians(controls.AimX * MAX_AIM_DEGREES);
    const float64 vertical = DegreesToRadians(controls.AimY * MAX_AIM_DEGREES);
    const Vector3d gaze{Sin(horizontal) * Cos(vertical), Sin(vertical), Cos(horizontal) * Cos(vertical)};
    using enum HumanFaceFeature;
    const Vector3d left = surface.Features[Index(LeftGlobe)];
    const Vector3d right = surface.Features[Index(RightGlobe)];
    inoutPose.LeftIris = RotatePoint(turn, left + gaze * inoutPose.Measurements.LeftGlobeRadius);
    inoutPose.RightIris = RotatePoint(turn, right + gaze * inoutPose.Measurements.RightGlobeRadius);
    inoutPose.LeftBrow = RotatePoint(turn, left + Vector3d{0, BROW_HEIGHT + controls.LeftBrow * BROW_TRAVEL, 0});
    inoutPose.RightBrow = RotatePoint(turn, right + Vector3d{0, BROW_HEIGHT + controls.RightBrow * BROW_TRAVEL, 0});
    return true;
}
} // namespace

GenerationStatus TrySampleHumanDialogue(const HumanFaceInputs& inputs,
                                        const HumanFace& identity,
                                        Input clip,
                                        float64 frame,
                                        HumanDialoguePose& outPose,
                                        HumanFaceReport& outReport) noexcept
{
    HumanDialoguePose candidate;
    Controls controls;
    GenerationStatus status = ReadClip(clip, frame, controls, candidate.LastFrame, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    FaceInputs parsed;
    status = TryReadFaceInputs(inputs, parsed, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const FaceModel& model = parsed.Model;
    const uint32 jaw = FindId(model.Controls, "jaw-open");
    if (model.Face.View() != FACE_ID || model.Revision != FACE_REVISION || jaw == NO_INDEX ||
        IsExpression(model, jaw) == false || model.Neck.IsEmpty() == true)
    {
        outReport.Issue = HumanFaceIssue::StaleTargets;
        outReport.Document = HumanFaceDocument::Face;
        return GenerationStatus::InvalidInput;
    }
    FaceSurface surface;
    if (TryEvaluateFace(model, parsed.Identity, surface) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    // Some identity edits move only landmarks, leaving the mesh digest unchanged.
    bool isMatch = identity.Topology == model.Topology && identity.Positions == DigestPositions(surface.Points);
    for (usize i = 0; i < HUMAN_FACE_FEATURE_COUNT; ++i)
    {
        isMatch = isMatch == true && identity.Features[i] == surface.Features[i];
    }
    if (isMatch == false)
    {
        outReport.Issue = HumanFaceIssue::IdentityMismatch;
        outReport.Document = HumanFaceDocument::Recipe;
        return GenerationStatus::ConstraintFailed;
    }
    FaceValues values = parsed.Identity;
    values[jaw] = controls.Jaw;
    if (TryEvaluateFace(model, values, surface) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    // Close against each identity's actual lower margin, including asymmetric eye height and droop.
    using enum HumanFaceFeature;
    Vector3d& left = surface.Features[Index(LeftUpperLid)];
    Vector3d& right = surface.Features[Index(RightUpperLid)];
    left = left + (surface.Features[Index(LeftLowerLid)] - left) * controls.LeftLid;
    right = right + (surface.Features[Index(RightLowerLid)] - right) * controls.RightLid;
    PoseMouth(controls, surface.Features);
    candidate.Measurements = MeasureFace(model, surface);
    Array<uint64> neutralPairs;
    FaceFailure failure;
    if (TryTurnHead(model, surface, controls, candidate) == false ||
        TryFindIntersections(model.Points, model.Faces, neutralPairs) == false ||
        TryCheckFace(model,
                     surface,
                     neutralPairs,
                     FaceOpening::Any,
                     FaceOpening::Any,
                     candidate.Quality,
                     failure,
                     &candidate.Points) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    if (failure.Issue != HumanFaceIssue::None)
    {
        outReport.Document = HumanFaceDocument::Pose;
        outReport.Issue = failure.Issue;
        outReport.Element = failure.Element;
        outReport.OtherElement = failure.OtherElement;
        outReport.Value = failure.Value;
        outReport.Limit = failure.Limit;
        return GenerationStatus::ConstraintFailed;
    }
    outPose = foundation::Move(candidate);
    return GenerationStatus::Success;
}
} // namespace ludus::content::procedural
