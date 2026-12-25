#pragma once

#include "human_appearance_model.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/character/human_hair.h>

// Private H4 hair model shared by the parser (human_hair_model.cpp), the card placement and measurement
// (human_hair_fit.cpp) and the cook's stages (human_hair.cpp).
// Contract: docs/architecture/human-character-generation.md#h4-hair-and-facial-parts.

namespace ludus::content::procedural::human
{
/// Vertices across a card.
inline constexpr usize CARD_COLUMNS = 2;
/// Points that define a frame: its origin, a point along X and a point on the +Y side.
inline constexpr usize FRAME_POINTS = 3;

/// One vertex pair of a card in its root frame, in metres. Texture U grows along HalfWidth.
struct HairRow final
{
    Vector3d Center;
    Vector3d HalfWidth;
};

/// An authored card.
struct HairCard final
{
    /// Skin triangle and barycentric weights of the root.
    uint32 Triangle = 0;
    Vector3d Weights;
    HumanHairFrame Frame = HumanHairFrame::Surface;
    /// Texture U at the two sides.
    float64 FirstU = 0;
    float64 LastU = 0;
    /// Range in HairCards::Rows.
    uint32 RowBegin = 0;
    uint32 RowCount = 0;
};

/// A part's cards. Empty for an excluded region.
struct HairCards final
{
    foundation::Array<HairCard> Cards;
    foundation::Array<HairRow> Rows;
};

/// A named set of skin triangles hair may root in; a triangle belongs to at most one.
struct HairCoverage final
{
    ResourceId Id;
};

/// A hairline: one bit per HairModel::Coverage entry it leaves bare.
struct Hairline final
{
    ResourceId Id;
    uint32 Excluded = 0;
};

/// A dye that colours the strands.
struct HairDye final
{
    ResourceId Id;
    Vector3d BaseColor;
    float64 Roughness = 0;
};

/// A declared part.
struct HairPart final
{
    ResourceId Id;
    ResourcePath File;
    HumanHairRegion Region = HumanHairRegion::Scalp;
    uint64 Revision = 0;
    GenerationDigest Content;
    /// One bit per HairModel::Coverage entry the part may root in.
    uint32 Coverage = 0;
    /// One bit per HairModel::Parts entry that occupies the same skin.
    uint32 Conflicts = 0;
};

/// A validated `hair.json`.
struct HairModel final
{
    ResourceId Library;
    uint64 Revision = 0;
    ResourceId Family;
    uint64 FamilyRevision = 0;
    ResourceId Face;
    uint64 FaceRevision = 0;
    ResourceId Surface;
    uint64 SurfaceRevision = 0;
    GenerationDigest SurfaceLayout;
    MessageText Attribution;
    MessageText License;
    foundation::Array<SurfaceMap> Maps;
    uint32 CoverageMap = 0;
    uint32 ShadeMap = 0;
    ResourceId UvRevision;
    float64 AlphaCutoff = 0;
    foundation::Array<HairCoverage> Coverage;
    /// Per skin triangle, its index in Coverage or NO_INDEX. Sized to the largest listed triangle plus one.
    foundation::Array<uint32> TriangleCoverage;
    foundation::Array<Hairline> Hairlines;
    foundation::Array<HairPart> Parts;
    foundation::Array<HairDye> Dyes;
    StaticArray<HumanHairLimits, HUMAN_HAIR_REGION_COUNT> Limits{};
};

/// A region's parsed choice; Part is NO_INDEX for an explicit exclusion.
struct HairChoice final
{
    uint32 Part = NO_INDEX;
    uint32 Dye = 0;
    bool IsLocked = false;
};

/// A parsed hair recipe.
struct HairChoices final
{
    uint32 Hairline = 0;
    StaticArray<HairChoice, HUMAN_HAIR_REGION_COUNT> Regions{};
};

/// The points a card hangs from: its root triangle's corners and the three points of its frame.
struct HairAnchor final
{
    StaticArray<Vector3d, CORNERS> Corners{};
    StaticArray<Vector3d, FRAME_POINTS> Frame{};
};

/// The head's outline seen by one comparison camera.
struct HeadOutline final
{
    float64 MinimumX = 0;
    float64 MaximumX = 0;
    float64 MaximumY = 0;
};

/// An eyeball.
struct Globe final
{
    Vector3d Center;
    float64 Radius = 0;
};

/// Both eyes, left first.
inline constexpr usize EYE_COUNT = 2;

/// The shaped head in one expression.
struct HairPose final
{
    /// Skin vertices in render-surface order.
    foundation::Array<Vector3d> Skin;
    /// Frame points of the left, then the right lid: globe, upper lid and outer canthus.
    StaticArray<StaticArray<Vector3d, FRAME_POINTS>, EYE_COUNT> Lids{};
    StaticArray<Globe, EYE_COUNT> Globes{};
    StaticArray<HeadOutline, HUMAN_FACE_CAMERA_COUNT> Outlines{};
};

/// The skin that hair is measured against, in every checked expression.
struct HairSubject final
{
    foundation::Array<Triangle> Triangles;
    /// The first vertex bound to the same surface point, per skin vertex; UV seams share one.
    foundation::Array<uint32> Groups;
    /// The neutral expression, then the pose tests.
    foundation::Array<HairPose> Poses;
};

/// The first check a fit failed, with its worst card.
struct HairFailure final
{
    HumanHairIssue Issue = HumanHairIssue::None;
    uint32 Pose = 0;
    uint32 Card = 0;
    uint32 Row = 0;
    uint32 Camera = 0;
    float64 Value = 0;
    float64 Limit = 0;
};

/// Measurements per expression; the pose names stay with the caller.
struct HairFits final
{
    StaticArray<HumanHairFit, MAX_HUMAN_HAIR_FITS> Fits{};
    usize Count = 0;
};

// Parsing and canonical encoding (human_hair_model.cpp).

/// Record a failure in the report and return its status.
GenerationStatus RejectHair(HumanHairDocument document,
                            HumanHairIssue issue,
                            GenerationStatus status,
                            HumanHairReport& outReport) noexcept;
/// Parse `hair.json`. Fills outReport on a domain failure.
GenerationStatus TryReadHairLibrary(Input library, HairModel& outModel, HumanHairReport& outReport) noexcept;
/// Parse a recipe and check its hairline, fit revisions and conflicts. Fills outReport on a domain failure.
GenerationStatus
TryReadHairRecipe(Input recipe, const HairModel& model, HairChoices& outChoices, HumanHairReport& outReport) noexcept;
/// Parse a part whose roots must lie inside its declared coverage; false for any violation or allocation failure.
GenerationStatus
TryReadHairPart(Input file, const HairModel& model, const HairPart& part, HairCards& outCards) noexcept;
/// Whether a part leaves the hairline's excluded coverage bare.
LUDUS_INLINE bool SuitsHairline(const HairPart& part, const Hairline& hairline) noexcept
{
    return (part.Coverage & hairline.Excluded) == 0;
}
/// Whether another choice in the recipe occupies the part's skin.
bool HasConflict(const HairModel& model, const HairChoices& choices, uint32 part) noexcept;
/// Write cards and rows.
void WriteHairCards(const HairCards& cards, GenerationByteWriter& inoutWriter) noexcept;
/// Decode WriteHairCards; false for malformed bytes.
bool TryReadHairCards(GenerationByteReader& inoutReader, HairCards& outCards) noexcept;

// Placement and measurement (human_hair_fit.cpp).

/// The points a card hangs from in one expression.
HairAnchor
ResolveHairAnchor(const HairCard& card, const foundation::Array<Triangle>& triangles, const HairPose& pose) noexcept;
/// Place every card on its anchor and build the region's mesh. outFailure names the first degenerate frame. False on
/// allocation failure.
bool TryFitHairCards(const HairCards& cards,
                     const foundation::Array<HairAnchor>& anchors,
                     HumanHairMesh& outMesh,
                     HairFailure& outFailure) noexcept;
/// Place and measure the cards in every expression of the subject and compare them with the limits. fittedOrNull
/// supplies the neutral expression's mesh; null places it again. False on allocation failure.
bool TryMeasureHair(const HairCards& cards,
                    const HairSubject& subject,
                    const HumanHairLimits& limits,
                    const HumanHairMesh* fittedOrNull,
                    HairFits& outFits,
                    HairFailure& outFailure) noexcept;
} // namespace ludus::content::procedural::human
