#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_appearance.h>
#include <ludus/content/procedural/character/human_face.h>
#include <ludus/content/procedural/core/generation_executor.h>

#include <string_view>

namespace ludus::content::procedural
{
/// Input budget for one hair library manifest (`hair.json`).
inline constexpr usize MAX_HUMAN_HAIR_BYTES = usize{32} * 1024;
/// Input budget for one hair part (`hair/<part>.json`).
inline constexpr usize MAX_HUMAN_HAIR_PART_BYTES = usize{512} * 1024;
/// Input budget for one hair recipe.
inline constexpr usize MAX_HUMAN_HAIR_RECIPE_BYTES = usize{4} * 1024;
/// Most parts in one hair library.
inline constexpr usize MAX_HUMAN_HAIR_PARTS = 32;
/// Most cards in one part.
inline constexpr usize MAX_HUMAN_HAIR_CARDS = 1024;
/// Most vertex pairs along one card.
inline constexpr usize MAX_HUMAN_HAIR_ROWS = 16;
/// Most named coverage regions in one hair library.
inline constexpr usize MAX_HUMAN_HAIR_COVERAGE = 32;
/// Most hairlines in one hair library.
inline constexpr usize MAX_HUMAN_HAIRLINES = 8;
/// Most dyes in one hair library.
inline constexpr usize MAX_HUMAN_HAIR_DYES = 16;
/// Most files one hair library declares: its parts and the two strand maps.
inline constexpr usize MAX_HUMAN_HAIR_FILES = MAX_HUMAN_HAIR_PARTS + MAX_HUMAN_MAPS;
/// Number of hair regions; see HumanHairRegion.
inline constexpr usize HUMAN_HAIR_REGION_COUNT = 4;
/// Most expressions a fit is measured in: the neutral expression and every declared pose test of the face.
inline constexpr usize MAX_HUMAN_HAIR_FITS = 1 + MAX_HUMAN_FACE_POSE_TESTS;

/// @brief Parts of the head that carry one hair style each, in recipe and report order.
enum class HumanHairRegion : uint8
{
    /// Hair of the head; `scalp` in documents.
    Scalp,
    /// Both eyebrows; `brows`.
    Brows,
    /// Upper lashes of both eyes; `lashes`.
    Lashes,
    /// Moustache, beard and sideburns; `facial-hair`.
    FacialHair,
};

/// @brief What a card's local frame follows when the face changes.
enum class HumanHairFrame : uint8
{
    /// The skin triangle the card is rooted in.
    Surface,
    /// The left upper lid as it turns about the globe.
    LeftLid,
    /// The right upper lid as it turns about the globe.
    RightLid,
};

/// @brief The document a hair failure refers to.
enum class HumanHairDocument : uint8
{
    /// No document: the failure is not tied to one input, or the call succeeded.
    None,
    /// One of the H2 face or H3 surface inputs; HumanHairReport::Appearance explains it.
    Appearance,
    /// The hair library manifest.
    Library,
    /// The part named by HumanHairReport::Style.
    Part,
    /// The strand map named by HumanHairReport::File.
    Map,
    /// The hair recipe.
    Recipe,
};

/// @brief Why a hair cook rejected its inputs.
enum class HumanHairIssue : uint8
{
    /// Accepted, or the failure is an executor or allocation failure.
    None,
    /// The face or surface inputs are invalid or do not reproduce the accepted face; see HumanHairReport::Appearance.
    InvalidAppearance,
    /// The document is malformed or exceeds a schema limit.
    InvalidDocument,
    /// The library was authored for another family, face, surface or surface layout.
    StaleLibrary,
    /// The recipe names a style the library does not declare for the region. RepairStyle holds a compatible one unless
    /// the choice is locked.
    UnknownStyle,
    /// The recipe names an undeclared dye. RepairDye holds a declared one.
    UnknownDye,
    /// The recipe names an undeclared hairline. RepairHairline holds a declared one.
    UnknownHairline,
    /// The part changed after the choice was fitted. RepairRevision accepts the current revision.
    StaleFit,
    /// The style covers skin the hairline leaves bare: Coverage names it. RepairHairline keeps the style; RepairStyle
    /// keeps the hairline and is empty for a locked choice.
    IncompatibleHairline,
    /// Two styles occupy the same skin. OtherRegion and OtherStyle name the second one. Style is the unlocked one of
    /// the two when only one is locked.
    ConflictingStyles,
    /// A part or map the recipe needs was not supplied; see HumanHairReport::File.
    MissingFile,
    /// A part's or map's bytes differ from the digest the library declares.
    ChangedFile,
    /// A strand map's header, size, encoding, UV revision or texels do not suit its use.
    InvalidMap,
    /// A card's root triangle or lid collapsed, so its strand direction is undefined.
    DegenerateFrame,
    /// A root floats above the skin by more than the declared limit.
    RootGap,
    /// A root lies under the skin by more than the declared limit.
    RootPenetration,
    /// A card enters the skin by more than the declared limit.
    CardPenetration,
    /// A card enters an eyeball by more than the declared limit.
    EyePenetration,
    /// A style reaches past the head's outline by more than the declared limit in one comparison camera.
    Silhouette,
};

/// @brief Explains a rejected hair recipe or fit and, where one exists, the recipe edit that repairs it.
///
/// Fields an issue does not use stay at their defaults. A failure never changes the recipe or the accepted hair, and
/// a repair never replaces a locked style.
struct HumanHairReport final
{
    /// What failed.
    HumanHairIssue Issue = HumanHairIssue::None;
    /// The input the failure was found in.
    HumanHairDocument Document = HumanHairDocument::None;
    /// The region the failure belongs to.
    HumanHairRegion Region = HumanHairRegion::Scalp;
    /// The style, dye or hairline the recipe chose.
    ResourceId Style;
    /// Whether the recipe locks Style.
    bool IsLocked = false;
    /// The hairline involved in an UnknownHairline or IncompatibleHairline failure.
    ResourceId Hairline;
    /// The coverage region the hairline excludes.
    ResourceId Coverage;
    /// The dye involved in an UnknownDye failure.
    ResourceId Dye;
    /// The second region of a conflict.
    HumanHairRegion OtherRegion = HumanHairRegion::Scalp;
    /// The second style of a conflict.
    ResourceId OtherStyle;
    /// A style for Region that removes this failure; empty when there is none or the choice is locked.
    ResourceId RepairStyle;
    /// A hairline that removes this failure; empty when there is none.
    ResourceId RepairHairline;
    /// A declared dye that removes this failure; empty when it does not apply.
    ResourceId RepairDye;
    /// The part's current revision for StaleFit; otherwise zero.
    uint64 RepairRevision = 0;
    /// The file involved, as the library declares it.
    ResourcePath File;
    /// The pose test in which a fit failed; empty for the neutral expression.
    ResourceId Pose;
    /// The failing card of the part, counted from zero.
    uint32 Card = 0;
    /// The vertex pair along the failing card; zero is the root.
    uint32 Row = 0;
    /// The comparison camera of a Silhouette failure.
    HumanFaceCamera Camera = HumanFaceCamera::Front;
    /// The measured distance in metres, or the fit revision the recipe stores.
    foundation::float64 Value = 0;
    /// The declared limit Value broke, in metres.
    foundation::float64 Limit = 0;
    /// The H3 or H2 explanation of an InvalidAppearance failure.
    HumanAppearanceReport Appearance;
};

/// A supplied library file: the name the library declares and the file's bytes.
struct HumanHairFile final
{
    /// The file exactly as `hair.json` spells it.
    std::string_view File;
    /// The file's bytes: at most MAX_HUMAN_HAIR_PART_BYTES for a part and MAX_HUMAN_MAP_BYTES for a map.
    foundation::BorrowedView<const uint8> Bytes;
};

/// @brief Borrowed inputs of one hair cook. Every view must stay alive and unchanged during the call.
struct HumanHairInputs final
{
    /// The inputs that produced the accepted face.
    HumanFaceInputs Face;
    /// Surface manifest (`surface.json`), at most MAX_HUMAN_SURFACE_BYTES.
    foundation::BorrowedView<const uint8> Surface;
    /// Render-surface layout (`surface-mesh.json`), at most MAX_HUMAN_SURFACE_MESH_BYTES.
    foundation::BorrowedView<const uint8> SurfaceMesh;
    /// Hair library (`hair.json`), at most MAX_HUMAN_HAIR_BYTES.
    foundation::BorrowedView<const uint8> Library;
    /// The available parts and maps. Only the files the recipe uses must be present; other parts serve as repairs.
    foundation::BorrowedView<const HumanHairFile> Files;
    /// Hair recipe, at most MAX_HUMAN_HAIR_RECIPE_BYTES.
    foundation::BorrowedView<const uint8> Recipe;
};

/// The authored limits of one region, in metres.
struct HumanHairLimits final
{
    /// Largest distance of a root above the skin.
    foundation::float64 RootGap = 0;
    /// Largest depth of a root row under the skin.
    foundation::float64 RootPenetration = 0;
    /// Largest depth of the rest of a card under the skin.
    foundation::float64 CardPenetration = 0;
    /// Largest depth of a card inside an eyeball.
    foundation::float64 EyePenetration = 0;
    /// Largest reach past the head's left, right or top outline in any comparison camera.
    foundation::float64 Silhouette = 0;
};

/// @brief What one region measured in one expression, in metres.
///
/// Distances are sampled at each card's vertices, row centres and the centres between rows, against the closest point
/// of the skin; positive depths lie under the skin.
struct HumanHairFit final
{
    /// The pose test; empty for the neutral expression.
    ResourceId Pose;
    /// Largest distance of a root centre above the skin.
    foundation::float64 RootGap = 0;
    /// Largest depth of a root row under the skin.
    foundation::float64 RootPenetration = 0;
    /// Largest depth of a card past its root row.
    foundation::float64 CardPenetration = 0;
    /// Largest depth inside an eyeball.
    foundation::float64 EyePenetration = 0;
    /// Reach past the head's left, right or top outline per HumanFaceCamera; zero when the hair stays inside.
    foundation::StaticArray<foundation::float64, HUMAN_FACE_CAMERA_COUNT> Silhouette{};
};

/// The accepted style of one region.
struct HumanHairAssignment final
{
    /// Whether the recipe explicitly leaves the region bare. The remaining fields then stay at their defaults, apart
    /// from Limits.
    bool IsExcluded = false;
    /// The style the recipe chose.
    ResourceId Style;
    /// The part revision the fit was made with.
    uint64 FitRevision = 0;
    /// Whether the recipe locks the style against replacement.
    bool IsLocked = false;
    /// The dye the recipe chose.
    ResourceId Dye;
    /// Linear Rec.709 dye colour that multiplies the strand texture.
    foundation::math::Vector3d BaseColor;
    /// Perceptual roughness of the dyed strands.
    foundation::float64 Roughness = 0;
    /// Number of cards.
    uint32 CardCount = 0;
    /// Vertices in the region's mesh.
    uint32 VertexCount = 0;
    /// Triangles in the region's mesh.
    uint32 TriangleCount = 0;
    /// Output digest of the region's fit stage: root bindings, frames and mesh. Dye edits never change it.
    GenerationDigest Mesh;
    /// The authored limits the fits were checked against.
    HumanHairLimits Limits;
    /// Measurements in the neutral expression, then each pose test in the face's `poseTestOrder`.
    foundation::StaticArray<HumanHairFit, MAX_HUMAN_HAIR_FITS> Fits{};
    /// Number of measured expressions.
    usize FitCount = 0;
};

/// @brief The accepted hair: one assignment per region.
///
/// The meshes and texels stay in the coordinator's accepted manifest; read them with TryReadHumanHairMesh and
/// TryReadHumanHairTexture.
struct HumanHair final
{
    /// The library the styles come from.
    ResourceId Library;
    /// The library's revision.
    uint64 LibraryRevision = 0;
    /// The library's attribution.
    MessageText Attribution;
    /// The library's license.
    MessageText License;
    /// The chosen hairline.
    ResourceId Hairline;
    /// Assignments in HumanHairRegion order.
    foundation::StaticArray<HumanHairAssignment, HUMAN_HAIR_REGION_COUNT> Regions{};
    /// The strand layout of the texture. V runs from root to tip, so strands follow the texture's V axis.
    ResourceId UvRevision;
    /// Coverage below this value is transparent.
    foundation::float64 AlphaCutoff = 0;
    /// SHA-256 of the strand texels.
    GenerationDigest Texture;
    /// HumanFace::Positions of the identity the hair was fitted to.
    GenerationDigest FacePositions;
    /// Output digest of the definition stage binding every fit, the texture, dyes, locks and exclusions.
    GenerationDigest Definition;
};

/// @brief A card's root binding and fitted local frame.
///
/// A posed or simulated card keeps its shape by moving with this frame about Root. The axes are orthonormal and
/// right-handed.
struct HumanHairCard final
{
    /// The triangle of the skin slot's mesh that holds the root.
    uint32 SkinTriangle = 0;
    /// Barycentric weights of the root in the triangle's corner order.
    foundation::math::Vector3d Weights;
    /// What the axes follow.
    HumanHairFrame Frame = HumanHairFrame::Surface;
    /// The root in family space.
    foundation::math::Vector3d Root;
    /// The frame's first axis.
    foundation::math::Vector3d AxisX;
    /// The frame's second axis.
    foundation::math::Vector3d AxisY;
    /// The frame's third axis; the skin triangle's outward normal for a Surface frame.
    foundation::math::Vector3d AxisZ;
    /// The first of the card's vertices in the region's mesh. Each row holds two vertices.
    uint32 FirstVertex = 0;
    /// Vertex pairs from root to tip.
    uint32 RowCount = 0;
};

/// A region's fitted cards. Both containers are empty for an excluded region.
struct HumanHairMesh final
{
    /// Two-sided cards in family metres. V runs from root to tip.
    HumanSlotMesh Mesh;
    /// Root bindings in part order.
    foundation::Array<HumanHairCard> Cards;
};

/// @brief A square RGBA strand texture: sRGB-encoded shade in the colour channels and linear coverage in alpha.
struct HumanHairTexture final
{
    /// Width and height in texels.
    uint32 Size = 0;
    /// Size * Size * 4 bytes, top row first.
    foundation::Array<uint8> Texels;
};

/// The region's name in documents: `scalp`, `brows`, `lashes` or `facial-hair`.
[[nodiscard]] std::string_view GetHumanHairRegionId(HumanHairRegion region) noexcept;
/// The region's slot name in exported glTF files and Worlds: `Hair`, `Brows`, `Lashes` or `Facial hair`.
[[nodiscard]] std::string_view GetHumanHairSlotName(HumanHairRegion region) noexcept;

/// @brief List the part and map files a hair library declares, parts first, each in manifest order.
///
/// Load the listed files and pass those that exist to TryCookHumanHair, which reports a file only when the recipe
/// needs it.
/// @param library `hair.json`, at most MAX_HUMAN_HAIR_BYTES.
/// @param outFiles Replaced on Success; unchanged on failure.
/// @param outReport Receives the failure explanation.
/// @return Success; InvalidInput with outReport set; CapacityExceeded; or OutOfMemory.
[[nodiscard]] GenerationStatus TryListHumanHairFiles(foundation::BorrowedView<const uint8> library,
                                                     foundation::Array<ResourcePath>& outFiles,
                                                     HumanHairReport& outReport) noexcept;

/// @brief Fit a hair recipe to an accepted face and publish it through the coordinator.
///
/// The cook re-evaluates the face inputs, which must reproduce face.Positions, validates the library against the
/// family, face and surface layout, then checks the recipe's hairline, conflicts and fit revisions. Each region has
/// one stage that places its cards on the shaped skin and one that measures them against the region's limits in the
/// neutral expression and every pose test of the face. A fit stage reads only the skin triangles and lids its roots
/// use, so a shape edit refits only the regions it moves. Dyes and locks reach only the definition stage, so changing
/// them reuses every fit, measurement and texture. Give the coordinator a cache of at least 10 entries and 4 MiB, and
/// use it for one person's hair at a time.
/// On Success, outHair holds the accepted assignments and outReport is reset. On any failure the accepted generation
/// and outHair are unchanged, and outReport explains a domain failure and, where one exists, the recipe repair. See
/// the H4 section of docs/architecture/human-character-generation.md.
/// @param inputs The face, surface, library, files and recipe; every view must stay alive and unchanged.
/// @param face The accepted face from TryCookHumanFace for inputs.Face.
/// @param inoutCoordinator A dedicated, single-owner coordinator.
/// @param inoutTrace Receives one record per evaluated stage, also for a failed request.
/// @param outHair Receives the accepted assignments on Success.
/// @param outReport Receives the failure explanation.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded for an oversized input;
///         OutOfMemory; or an executor failure.
[[nodiscard]] GenerationStatus TryCookHumanHair(const HumanHairInputs& inputs,
                                                const HumanFace& face,
                                                GenerationCoordinator& inoutCoordinator,
                                                GenerationTrace& inoutTrace,
                                                HumanHair& outHair,
                                                HumanHairReport& outReport) noexcept;

/// @brief Copy a region's fitted cards out of accepted hair.
/// @param accepted The accepted manifest of the coordinator that cooked the hair.
/// @param region The region to read.
/// @param outMesh Replaced on true, with empty containers for an excluded region; unchanged on false.
/// @return False when the manifest holds no valid hair or an allocation fails.
[[nodiscard]] bool
TryReadHumanHairMesh(const GenerationManifest& accepted, HumanHairRegion region, HumanHairMesh& outMesh) noexcept;

/// @brief Copy the strand texture out of accepted hair.
/// @param accepted The accepted manifest of the coordinator that cooked the hair.
/// @param outTexture Replaced on true; unchanged on false.
/// @return False when the manifest holds no valid hair or an allocation fails.
[[nodiscard]] bool TryReadHumanHairTexture(const GenerationManifest& accepted, HumanHairTexture& outTexture) noexcept;

/// @brief Fit the hair to a transient expression without publishing anything.
///
/// The pose passes the TryPoseHumanFace checks first, then the fitted cards pass the same limits as the declared pose
/// tests. Vertex order and texture coordinates match the accepted meshes.
/// @param inputs The inputs of the accepted hair.
/// @param pose `{"schema": 1, "expressions": {...}}`, at most MAX_HUMAN_FACE_POSE_BYTES.
/// @param face The accepted face from TryCookHumanFace for inputs.Face.
/// @param outMeshes Meshes in HumanHairRegion order; replaced on Success and unchanged on failure.
/// @param outReport Receives the failure explanation. Its Pose stays empty, because the pose has no declared name.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded for an oversized input; or
///         OutOfMemory.
[[nodiscard]] GenerationStatus
TryPoseHumanHair(const HumanHairInputs& inputs,
                 foundation::BorrowedView<const uint8> pose,
                 const HumanFace& face,
                 foundation::StaticArray<HumanHairMesh, HUMAN_HAIR_REGION_COUNT>& outMeshes,
                 HumanHairReport& outReport) noexcept;
} // namespace ludus::content::procedural
