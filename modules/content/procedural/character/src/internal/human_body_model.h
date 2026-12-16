#pragma once

#include "human_mesh.h"

#include <ludus/content/procedural/character/human_body.h>

// Private H1 body model shared by the parser, the surface kernel and failure diagnosis. The surface stage's
// parameters are the canonical encoding of this model and the resolved control values, so the kernel evaluates
// exactly what the cook validated. Contract: docs/architecture/human-character-generation.md#h1-body-shape.

namespace ludus::content::procedural::human
{
/// Index meaning "none" for controls, targets and guides.
inline constexpr uint32 NO_INDEX = 0xFFFFFFFFU;
/// Girth loops in BodyModel::Girths order.
inline constexpr usize CHEST_GIRTH = 0;
inline constexpr usize WAIST_GIRTH = 1;
inline constexpr usize HIP_GIRTH = 2;
inline constexpr usize GIRTH_COUNT = 3;
/// Guides of the four measured limb chains: shoulder, elbow, wrist, then hip, knee, ankle, left before right.
inline constexpr usize LIMB_CHAIN_GUIDES = 3;
inline constexpr usize LIMB_CHAINS = 4;
inline constexpr usize LIMB_GUIDE_COUNT = LIMB_CHAIN_GUIDES * LIMB_CHAINS;
/// Measurements in HumanBodyMeasurements field order; calibration keys use these names.
inline constexpr usize MEASUREMENT_COUNT = 13;
/// Quality ratios and distances in HumanBodyQuality field order, before the intersection count.
inline constexpr usize QUALITY_VALUE_COUNT = 6;
/// Nearest neutral vertices whose centroid anchors a joint guide.
inline constexpr usize GUIDE_ANCHOR_VERTICES = 3;

/// One knot of a piecewise-linear response curve.
struct ResponseKnot final
{
    float64 Control = 0;
    float64 Weight = 0;
};

/// A vertex or guide displacement in metres.
struct ShapeOffset final
{
    uint32 Index = 0;
    Vector3d Offset;
};

/// A shape control with its declared range; zero is the neutral value.
struct BodyControl final
{
    ResourceId Id;
    float64 Minimum = 0;
    float64 Maximum = 0;
};

/// A primary target driven by one control, or a corrective weighted by the product of two primary targets.
struct BodyShape final
{
    ResourceId Id;
    /// The driving control of a primary target; NO_INDEX for a corrective.
    uint32 Control = NO_INDEX;
    /// The primary targets of a corrective; NO_INDEX for a primary target.
    uint32 FirstTarget = NO_INDEX;
    uint32 SecondTarget = NO_INDEX;
    StaticArray<ResponseKnot, MAX_HUMAN_RESPONSE_KNOTS> Knots{};
    usize KnotCount = 0;
    /// Ranges in BodyModel::VertexOffsets and BodyModel::GuideOffsets.
    usize VertexBegin = 0;
    usize VertexEnd = 0;
    usize GuideBegin = 0;
    usize GuideEnd = 0;
};

/// A combination rule: the two control values may sum to at most MaximumSum.
struct BodyExclusion final
{
    uint32 First = 0;
    uint32 Second = 0;
    float64 MaximumSum = 0;
};

/// Declared limits of the shaped result.
struct BodyTolerances final
{
    float64 MaximumOffset = 0;
    float64 MinimumAreaRatio = 0;
    float64 MaximumAreaRatio = 0;
    float64 MinimumNormalAlignment = 0;
    float64 MaximumSeamStretch = 0;
    float64 MaximumGuideDrift = 0;
    float64 MinimumBone = 0;
    float64 Measurement = 0;
};

/// A validated family and body shape manifest.
struct BodyModel final
{
    foundation::Array<Vector3d> Points;
    foundation::Array<Triangle> Faces;
    StaticArray<FamilyLandmark, LANDMARK_COUNT> Landmarks{};
    foundation::Array<uint32> Neck;
    foundation::Array<uint32> GuideParents;
    foundation::Array<Vector3d> Guides;
    StaticArray<uint32, LIMB_GUIDE_COUNT> LimbGuides{};
    GenerationDigest Topology;
    GenerationDigest Positions;
    foundation::Array<BodyControl> Controls;
    foundation::Array<BodyShape> Targets;
    foundation::Array<BodyShape> Correctives;
    foundation::Array<ShapeOffset> VertexOffsets;
    foundation::Array<ShapeOffset> GuideOffsets;
    foundation::Array<BodyExclusion> Exclusions;
    StaticArray<uint32, MEASUREMENT_COUNT> Calibration{};
    StaticArray<foundation::Array<uint32>, GIRTH_COUNT> Girths;
    BodyTolerances Tolerances;
    ResourceId Body;
    uint64 Revision = 0;
};

/// Control values in the body's control order.
using ControlValues = StaticArray<float64, MAX_HUMAN_CONTROLS>;

/// A requested measurement in metres.
struct MeasurementRequest final
{
    uint32 Measurement = 0;
    float64 Value = 0;
};

/// A parsed recipe: explicit control values and measurement requests in measurement order.
struct BodyRecipe final
{
    ControlValues Values{};
    StaticArray<bool, MAX_HUMAN_CONTROLS> IsExplicit{};
    StaticArray<MeasurementRequest, MEASUREMENT_COUNT> Requests{};
    usize RequestCount = 0;
};

/// The shaped surface, guides and the weights that produced them.
struct BodySurface final
{
    foundation::Array<Vector3d> Points;
    foundation::Array<Vector3d> Guides;
    StaticArray<float64, MAX_HUMAN_SHAPE_TARGETS> TargetWeights{};
    StaticArray<float64, MAX_HUMAN_CORRECTIVES> CorrectiveWeights{};
};

/// The first check a shaped surface failed.
struct BodyFailure final
{
    HumanBodyIssue Issue = HumanBodyIssue::None;
    uint32 Element = 0;
    uint32 OtherElement = 0;
    float64 Value = 0;
    float64 Limit = 0;
};

/// The calibration and report name of a measurement.
std::string_view GetMeasurementName(usize measurement) noexcept;
/// A measurement by HumanBodyMeasurements field order.
float64 GetMeasurement(const HumanBodyMeasurements& measurements, usize measurement) noexcept;
/// Copy a validated ID into a report field.
void SetReportId(std::string_view id, ResourceId& outField) noexcept;

/// Parse body.json and targets.json against a validated family. Fills outReport on a domain failure.
GenerationStatus TryReadBody(Input body,
                             Input targets,
                             const FamilyModel& family,
                             BodyModel& outModel,
                             HumanBodyReport& outReport) noexcept;
/// Parse a recipe against the body's controls and calibration. Fills outReport on a domain failure.
GenerationStatus
TryReadRecipe(Input recipe, const BodyModel& model, BodyRecipe& outRecipe, HumanBodyReport& outReport) noexcept;

/// Write the surface stage parameters: the geometry the kernel evaluates and the resolved control values.
void WriteBodyParameters(const BodyModel& model, const ControlValues& values, GenerationByteWriter& outWriter) noexcept;
/// Decode WriteBodyParameters; false for malformed or inconsistent bytes.
bool TryDecodeBodyParameters(Input parameters, BodyModel& outModel, ControlValues& outValues) noexcept;

/// A target's weight for a control value, linear between knots.
float64 EvaluateResponse(const BodyShape& target, float64 control) noexcept;
/// Apply every target and corrective in declared order; false on allocation failure.
bool TryEvaluateBody(const BodyModel& model, const ControlValues& values, BodySurface& outSurface) noexcept;
/// Landmarks and measurements of a shaped surface.
HumanBodyMeasurements
MeasureBody(const BodyModel& model, const BodySurface& surface, HumanInspection& outLandmarks) noexcept;
/// Measure triangle, seam and guide quality and report the first failed check; false on allocation failure.
bool TryCheckBody(const BodyModel& model,
                  const BodySurface& surface,
                  HumanBodyQuality& outQuality,
                  BodyFailure& outFailure) noexcept;
/// The two controls whose weighted displacements contribute most to a failed element, or NO_INDEX.
void RankContributions(const BodyModel& model,
                       const BodySurface& surface,
                       const BodyFailure& failure,
                       uint32& outFirst,
                       uint32& outSecond) noexcept;
} // namespace ludus::content::procedural::human
