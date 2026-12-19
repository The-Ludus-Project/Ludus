#pragma once

// Isolated material comparison preview for the World Material document (RW5).
// Renders bounded side-by-side images of the inherited and current/draft coatings
// on a sphere, plane, or the selected object's mesh without modifying the World,
// adding lights, moving the World camera, or claiming a second GPU device.

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QImage>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace ludus::editor
{
struct RenderScene;

/// Geometry used by the isolated comparison preview.
enum class IsolatedPreviewShape : foundation::uint8
{
    Sphere,
    Plane,
    SelectedMesh,
};

/// Lighting source used by the isolated comparison preview; never modifies the World.
enum class IsolatedPreviewLighting : foundation::uint8
{
    /// Read the presented World's authored lights and environment. Falls back to the
    /// labelled neutral rig only when the World provides neither lights nor environment.
    WorldLighting,
    /// Fixed isolated key + fill rig for comparing coatings when World lighting is dim or absent.
    NeutralRig,
};

/// Shading profile used by the isolated comparison preview, matching the World viewport's documented profiles.
enum class IsolatedPreviewProfile : foundation::uint8
{
    /// Exact mirror of renderer_lit.luslh EvaluateClearCoat / ComputeClearCoatTransmission.
    ClearCoatTrial,
    /// Exact mirror of renderer_lit.luslh EvaluateBrdf (roughness-only approximation).
    Lit,
    /// Conductor metallic approximation for CoatedConductor slots (omits the coat internal walk).
    CoatedConductorRaster,
};

/// Side length of each isolated comparison image in pixels.
inline constexpr foundation::int32 ISOLATED_PREVIEW_EXTENT = 160;
/// Largest mesh triangle count rasterized on the CPU for the SelectedMesh preview shape.
inline constexpr foundation::usize MAX_ISOLATED_PREVIEW_TRIANGLES = 20000;
/// Largest number of presented World lights accumulated per isolated preview pixel.
inline constexpr foundation::usize MAX_ISOLATED_PREVIEW_LIGHTS = 16;

/// One detached directional/point/spot light extracted read-only from RenderScene.
struct IsolatedPreviewLight final
{
    enum class Kind : foundation::uint8
    {
        Directional,
        Point,
        Spot,
    };

    Kind LightKind = Kind::Directional;
    foundation::math::Vector3 DirectionToLight{0, 0, 1};
    foundation::math::Vector3 PositionLocal{0, 0, 2};
    foundation::math::Vector3 RadianceRgb{1, 1, 1};
    foundation::float32 Range = 0;
    foundation::float32 InnerCos = 1;
    foundation::float32 OuterCos = 0;
};

/// Read-only lighting snapshot extracted from the presented World scene.
struct IsolatedPreviewLightingSummary final
{
    QVector<IsolatedPreviewLight> Lights;
    foundation::math::Vector3 EnvironmentRgb{};
    foundation::int32 DirectionalCount = 0;
    foundation::int32 PointCount = 0;
    foundation::int32 SpotCount = 0;
    foundation::int32 OmittedCount = 0;
    bool HasWorldLights = false;
    bool HasWorldEnvironment = false;
    QString Description;
};

/// Detached copy of the selected object's mesh, normalized into a unit box for isolated viewing.
struct IsolatedPreviewMesh final
{
    QString Name;
    QVector<foundation::math::Vector3> Positions;
    QVector<foundation::math::Vector3> Normals;
    QVector<foundation::uint32> Indices;
    foundation::usize TriangleCount = 0;
    bool IsValid = false;
    QString UnavailableReason;
};

/// Inputs for rendering one side-by-side inherited-vs-draft isolated comparison.
struct IsolatedPreviewInput final
{
    content::scene_format::MaterialModel Model = content::scene_format::MaterialModel::CoatedDiffuse;
    QJsonObject InheritedCoating;
    QJsonObject DraftCoating;
    foundation::math::Vector3 BaseColorLinear{0.5F, 0.5F, 0.5F};
    foundation::float32 BaseRoughness = 0.5F;
    foundation::float32 BaseMetallic = 0.0F;
    IsolatedPreviewShape Shape = IsolatedPreviewShape::Sphere;
    IsolatedPreviewLighting Lighting = IsolatedPreviewLighting::WorldLighting;
    IsolatedPreviewProfile Profile = IsolatedPreviewProfile::ClearCoatTrial;
    foundation::float32 ExposureMultiplier = 1.0F;
    QString ExposureLabel;
    QString WorldProfileLabel;
    IsolatedPreviewLightingSummary WorldLighting;
    IsolatedPreviewMesh SelectedMesh;
    foundation::int32 Extent = ISOLATED_PREVIEW_EXTENT;
};

/// Rendered comparison images and provenance labels shown in the Material document.
struct IsolatedPreviewResult final
{
    QImage InheritedImage;
    QImage DraftImage;
    /// Mean absolute per-channel sRGB difference in [0, 1] across covered pixels.
    foundation::float64 MeanAbsoluteDifference = 0.0;
    /// Maximum absolute per-channel sRGB difference in [0, 1] across covered pixels.
    foundation::float64 MaxChannelDifference = 0.0;
    QString ShapeLabel;
    QString LightingLabel;
    QString EnvironmentLabel;
    QString ExposureLabel;
    QString ProfileLabel;
    QString ProfileLimitation;
    bool HasFallbackShape = false;
    bool IsNeutralRigUsed = false;
    bool HasValidDraft = true;
};

/// Read the presented World's enabled directional/point/spot lights and environment colour without mutating the World.
[[nodiscard]] IsolatedPreviewLightingSummary ExtractIsolatedPreviewLighting(const RenderScene& presentedScene);

/// Copy and normalize the selected object's mesh when its triangle count fits MAX_ISOLATED_PREVIEW_TRIANGLES.
[[nodiscard]] IsolatedPreviewMesh ExtractIsolatedPreviewMesh(const RenderScene& presentedScene,
                                                             const QString& entityId);

/// Return the default isolated preview profile for a coated material model.
[[nodiscard]] IsolatedPreviewProfile GetDefaultIsolatedPreviewProfile(content::scene_format::MaterialModel model);

/// Return the concise user-facing label for a preview profile.
[[nodiscard]] QString DescribeIsolatedPreviewProfile(IsolatedPreviewProfile profile);

/// Return the explicit approximation/limitation note for a preview profile and model.
[[nodiscard]] QString DescribeIsolatedPreviewLimitation(content::scene_format::MaterialModel model,
                                                        IsolatedPreviewProfile profile);

/// Validate that a coating JSON object holds finite values within the coated schema's admitted bounds.
[[nodiscard]] bool IsCoatingValidForPreview(content::scene_format::MaterialModel model, const QJsonObject& coating);

/// Render side-by-side inherited and draft comparison images and provenance labels.
void RenderIsolatedMaterialPreview(const IsolatedPreviewInput& input, IsolatedPreviewResult& outResult);

} // namespace ludus::editor
