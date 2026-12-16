#include "terrain_motion_precision.h"

#include <ludus/content/terrain/terrain_surface.h>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::terrain::testing
{
using namespace foundation;
namespace content_terrain = content::terrain;

namespace
{
constexpr uint8 OPAQUE = 255;
constexpr uint8 COLOR_DOMINANCE_MARGIN = 60;
constexpr uint8 SKY_CHANNEL_CEILING = 20;
constexpr int64 FAR_FIRST_PAGE_X = 3124;
constexpr int64 NEAR_FIRST_PAGE_X = -1;
constexpr float64 MARKER_X_OFFSET_METRES = 0.45;
constexpr float64 MARKER_SUB_ULP_DETAIL_METRES = 0.001;
constexpr float64 MARKER_WIDTH_METRES = 0.14;
constexpr float64 MARKER_TILT_METRES = 0.035;
constexpr float64 MARKER_HEIGHT_METRES = 0.44;
constexpr float64 SOURCE_RIPPLE_AMPLITUDE_METRES = 0.005;
constexpr float64 SOURCE_SLOPE_PER_ROW_METRES = 0.00390625;
constexpr float64 SOURCE_PHASE_X = 0.7;
constexpr float64 SOURCE_PHASE_Z = 0.5;
constexpr float64 HELD_EPSILON_PIXELS = 1e-6;
constexpr usize RAY_CELL_BUDGET = 256;
constexpr usize COLLISION_SAMPLE_COUNT = 5;
constexpr float64 COLLISION_Z_START = 2;
constexpr float64 COLLISION_Z_STEP = 3;
constexpr float64 COLLISION_RAY_HEIGHT = 5;
constexpr float64 COLLISION_RAY_MAX_DISTANCE = 20;
constexpr usize MATRIX_DIM = 4;

struct Matrix4dGrid final
{
    StaticArray<StaticArray<float64, MATRIX_DIM>, MATRIX_DIM> Columns{};
};

using Vector4Double = StaticArray<float64, MATRIX_DIM>;

[[nodiscard]] Vector4Double MultiplyMatrixVector(const Matrix4dGrid& matrix, const Vector4Double& vector) noexcept
{
    return {matrix.Columns[0][0] * vector[0] + matrix.Columns[1][0] * vector[1] + matrix.Columns[2][0] * vector[2] +
                matrix.Columns[3][0] * vector[3],
            matrix.Columns[0][1] * vector[0] + matrix.Columns[1][1] * vector[1] + matrix.Columns[2][1] * vector[2] +
                matrix.Columns[3][1] * vector[3],
            matrix.Columns[0][2] * vector[0] + matrix.Columns[1][2] * vector[1] + matrix.Columns[2][2] * vector[2] +
                matrix.Columns[3][2] * vector[3],
            matrix.Columns[0][3] * vector[0] + matrix.Columns[1][3] * vector[1] + matrix.Columns[2][3] * vector[2] +
                matrix.Columns[3][3] * vector[3]};
}

[[nodiscard]] math::Vector4 MultiplyMatrixVectorFloat32(const math::Matrix4& matrix,
                                                        const math::Vector4& vector) noexcept
{
    // Explicit binary32 multiply-add rounding matching scalar float32 shader arithmetic.
    const auto dotRow = [&](usize row) noexcept -> float32 {
        const float32 term0 = static_cast<float32>(matrix.At(row, 0) * vector.X);
        const float32 term1 = static_cast<float32>(matrix.At(row, 1) * vector.Y);
        const float32 term2 = static_cast<float32>(matrix.At(row, 2) * vector.Z);
        const float32 term3 = static_cast<float32>(matrix.At(row, 3) * vector.W);
        const float32 sum01 = static_cast<float32>(term0 + term1);
        const float32 sum012 = static_cast<float32>(sum01 + term2);
        return static_cast<float32>(sum012 + term3);
    };
    return {dotRow(0), dotRow(1), dotRow(2), dotRow(3)};
}

[[nodiscard]] bool TryBuildWorldToClipDouble(const TerrainCameraDescription& camera,
                                             const math::Vector3d& originWorld,
                                             Matrix4dGrid& outMatrix) noexcept
{
    const math::Vector3d eyeLocal = camera.EyeWorld - originWorld;
    const math::Vector3d targetLocal = camera.TargetWorld - originWorld;
    const math::Vector3d backwardRaw = eyeLocal - targetLocal;
    const float64 backwardLength = math::Length(backwardRaw);
    if ((backwardLength > 0) == false)
    {
        return false;
    }
    const math::Vector3d backward = backwardRaw * (1 / backwardLength);
    const math::Vector3d rightRaw = math::Cross(camera.UpHintWorld, backward);
    const float64 rightLength = math::Length(rightRaw);
    if ((rightLength > 0) == false)
    {
        return false;
    }
    const math::Vector3d right = rightRaw * (1 / rightLength);
    const math::Vector3d up = math::Cross(backward, right);

    const float64 halfFov = camera.VerticalFovRadians * 0.5;
    const float64 tangent = math::Sin(halfFov) / math::Cos(halfFov);
    const float64 focalY = 1 / tangent;
    const float64 focalX = focalY / camera.AspectRatio;
    const float64 depthSpan = camera.FarPlaneMetres - camera.NearPlaneMetres;
    const float64 depthScale = camera.NearPlaneMetres / depthSpan;
    const float64 depthBias = (camera.FarPlaneMetres * camera.NearPlaneMetres) / depthSpan;

    const float64 translationX = -math::Dot(right, eyeLocal);
    const float64 translationY = -math::Dot(up, eyeLocal);
    const float64 translationZ = -math::Dot(backward, eyeLocal);

    outMatrix.Columns[0] = {focalX * right.X, focalY * up.X, depthScale * backward.X, -backward.X};
    outMatrix.Columns[1] = {focalX * right.Y, focalY * up.Y, depthScale * backward.Y, -backward.Y};
    outMatrix.Columns[2] = {focalX * right.Z, focalY * up.Z, depthScale * backward.Z, -backward.Z};
    const float64 column3X = focalX * translationX;
    const float64 column3Y = focalY * translationY;
    const float64 column3Z = depthScale * translationZ + depthBias;
    const float64 column3W = -translationZ;
    outMatrix.Columns[3] = {column3X, column3Y, column3Z, column3W};
    return true;
}

[[nodiscard]] math::Matrix4 NarrowMatrix(const Matrix4dGrid& matrix) noexcept
{
    math::Matrix4 output;
    for (usize column = 0; column < MATRIX_DIM; ++column)
    {
        output.Columns[column] = {static_cast<float32>(matrix.Columns[column][0]),
                                  static_cast<float32>(matrix.Columns[column][1]),
                                  static_cast<float32>(matrix.Columns[column][2]),
                                  static_cast<float32>(matrix.Columns[column][3])};
    }
    return output;
}

[[nodiscard]] bool TryProjectWorldPointDouble(const Matrix4dGrid& worldToClip,
                                              const math::Vector3d& pointWorld,
                                              float64& outPixelX,
                                              float64& outPixelY) noexcept
{
    const Vector4Double clip = MultiplyMatrixVector(worldToClip, {pointWorld.X, pointWorld.Y, pointWorld.Z, 1});
    if ((clip[3] > 0) == false)
    {
        return false;
    }
    const float64 ndcX = clip[0] / clip[3];
    const float64 ndcY = clip[1] / clip[3];
    outPixelX = (ndcX * 0.5 + 0.5) * MOTION_VIEW_WIDTH;
    outPixelY = (0.5 - ndcY * 0.5) * MOTION_VIEW_HEIGHT;
    return true;
}

struct ScanlineBand final
{
    uint32 Top = 0;
    uint32 Bottom = 0;
};

struct BandMeanResult final
{
    float64 ContinuousMeanX = 0;
    float64 RasterMeanX = 0;
};

/// Evaluate exact piecewise-linear continuous X(y) and pixel-center rasterized X(y) along a projected polyline.
[[nodiscard]] BandMeanResult EvaluatePolylineBand(BorrowedView<const float64> screenX,
                                                  BorrowedView<const float64> screenY,
                                                  ScanlineBand band) noexcept
{
    float64 continuousSum = 0;
    float64 rasterSum = 0;
    uint32 count = 0;
    for (uint32 row = band.Top; row < band.Bottom; ++row)
    {
        const float64 centerY = static_cast<float64>(row) + 0.5;
        bool hasCrossing = false;
        float64 crossingX = 0;
        for (usize segment = 0; segment + 1 < screenX.GetSize(); ++segment)
        {
            const float64 y0 = screenY[segment];
            const float64 y1 = screenY[segment + 1];
            const float64 lowY = math::Min(y0, y1);
            const float64 highY = math::Max(y0, y1);
            if (centerY >= lowY && centerY <= highY && y1 != y0)
            {
                const float64 fraction = (centerY - y0) / (y1 - y0);
                crossingX = screenX[segment] + fraction * (screenX[segment + 1] - screenX[segment]);
                hasCrossing = true;
                break;
            }
        }
        if (hasCrossing == true)
        {
            continuousSum += crossingX;
            // A pixel center at column + 0.5 lies strictly right of crossingX when column + 0.5 >= crossingX,
            // i.e. first east pixel is floor(crossingX + 0.5).
            rasterSum += math::Floor(crossingX + 0.5);
            ++count;
        }
    }
    return
    {
        .ContinuousMeanX = count != 0 ? continuousSum / count : 0,
        .RasterMeanX = count != 0 ? rasterSum / count : 0,
    };
}

enum class PixelClass : uint8
{
    Sky,
    WestTile,
    EastTile,
    Marker,
    Other,
};

[[nodiscard]] PixelClass ClassifyPixel(const uint8* pixel) noexcept
{
    const uint8 red = pixel[0];
    const uint8 green = pixel[1];
    const uint8 blue = pixel[2];
    if (red <= SKY_CHANNEL_CEILING && green <= SKY_CHANNEL_CEILING && blue <= SKY_CHANNEL_CEILING)
    {
        return PixelClass::Sky;
    }
    if (green > red + COLOR_DOMINANCE_MARGIN && green > blue + COLOR_DOMINANCE_MARGIN)
    {
        return PixelClass::Marker;
    }
    if (red > green + COLOR_DOMINANCE_MARGIN && red > blue + COLOR_DOMINANCE_MARGIN)
    {
        return PixelClass::WestTile;
    }
    if (blue > red + COLOR_DOMINANCE_MARGIN && blue > green + COLOR_DOMINANCE_MARGIN)
    {
        return PixelClass::EastTile;
    }
    return PixelClass::Other;
}

[[nodiscard]] float64 EvaluateSourceHeight(uint32 column, uint32 row) noexcept
{
    // Gentle linear Z slope plus sub-quantum sinusoidal detail so cooked pages have nonzero measurable
    // quantization error (<= 1/128 m) recorded separately from motion error.
    const float64 slope = static_cast<float64>(row) * SOURCE_SLOPE_PER_ROW_METRES;
    const float64 ripple = SOURCE_RIPPLE_AMPLITUDE_METRES * math::Sin(SOURCE_PHASE_X * column + SOURCE_PHASE_Z * row);
    return slope + ripple;
}
} // namespace

const StaticArray<MotionColor, MOTION_MATERIAL_COUNT> MOTION_TILE_COLORS{{
    {{230, 40, 40, OPAQUE}},
    {{40, 80, 220, OPAQUE}},
}};
const StaticArray<uint16, MOTION_MATERIAL_COUNT> MOTION_TILE_MATERIAL_IDS{1, 2};
const MotionColor MOTION_MARKER_COLOR{{40, 210, 60, OPAQUE}};

float64 GetMotionVerticalFovRadians() noexcept
{
    return 2 * math::Atan2(static_cast<float64>(MOTION_VIEW_HEIGHT) * 0.5, MOTION_FOCAL_PIXELS);
}

TerrainRenderAnchor GetMotionBoundaryAnchor(bool isFarOrigin, bool isEastOfBoundary) noexcept
{
    const int64 baseSampleX = isFarOrigin == true ? static_cast<int64>(MOTION_FAR_EDGE_X_METRES) : 0;
    const int64 halfSpacing = static_cast<int64>(MOTION_GRID_ANCHOR_SPACING_METRES * 0.5);
    const int64 sampleX = isEastOfBoundary == true ? baseSampleX + halfSpacing : baseSampleX - halfSpacing;
    return { .Sample = {sampleX, 0}, .HeightMetres = 0 };
}

bool TryBuildMotionTerrainFixture(bool isFarOrigin, MotionTerrainFixture& outFixture) noexcept
{
    MotionTerrainFixture fixture;
    fixture.EdgeXMetres = isFarOrigin == true ? MOTION_FAR_EDGE_X_METRES : 0;

    content_terrain::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.FirstPage = {isFarOrigin == true ? FAR_FIRST_PAGE_X : NEAR_FIRST_PAGE_X, 0};
    layout.PagesX = MOTION_PAGES_X;
    layout.PagesZ = MOTION_PAGES_Z;
    layout.CellsPerPage = MOTION_PAGE_CELLS;
    layout.SpacingMetres = MOTION_SPACING_METRES;
    layout.Codec =
    {
        .Encoding = content_terrain::TerrainHeightEncoding::Unsigned16,
        .OriginMetres = -1,
        .QuantumMetres = MOTION_HEIGHT_QUANTUM_METRES,
    };

    const uint32 columns = layout.PagesX * layout.CellsPerPage + 1;
    const uint32 rows = layout.PagesZ * layout.CellsPerPage + 1;
    Array<float32> sourceField;
    if (sourceField.TryResize(usize{columns} * rows, 0) == false)
    {
        return false;
    }
    for (uint32 row = 0; row < rows; ++row)
    {
        for (uint32 column = 0; column < columns; ++column)
        {
            sourceField[usize{row} * columns + column] = static_cast<float32>(EvaluateSourceHeight(column, row));
        }
    }
    if (TryCookField(layout, sourceField.AsView(), fixture.Cooked) == false)
    {
        return false;
    }

    // Record terrain height quantization detail lost during cooking, and cache decoded shared-edge heights.
    if (fixture.SharedEdgeHeightsMetres.TryResize(rows, 0) == false)
    {
        return false;
    }
    float64 maxHeightLoss = 0;
    for (usize pageIndex = 0; pageIndex < fixture.Cooked.Manifest.GetPageRecords().GetSize(); ++pageIndex)
    {
        content_terrain::TerrainPage page;
        if (TryReadFixturePage(fixture.Cooked, pageIndex, page) == false)
        {
            return false;
        }
        const uint32 firstColumn = static_cast<uint32>(pageIndex) * layout.CellsPerPage;
        for (uint32 row = 0; row <= layout.CellsPerPage; ++row)
        {
            for (uint32 column = 0; column <= layout.CellsPerPage; ++column)
            {
                float64 decoded = 0;
                if (content_terrain::TryGetTerrainPageHeight(page,
                                                             static_cast<int32>(column),
                                                             static_cast<int32>(row),
                                                             decoded) != content_terrain::TerrainCookStatus::Success)
                {
                    return false;
                }
                const float64 source = EvaluateSourceHeight(firstColumn + column, row);
                maxHeightLoss = math::Max(maxHeightLoss, math::Abs(decoded - source));
                if (pageIndex == 0 && column == layout.CellsPerPage)
                {
                    fixture.SharedEdgeHeightsMetres[row] = decoded;
                }
            }
        }
    }
    fixture.Cooking.MaximumTerrainHeightLossMetres = maxHeightLoss;

    fixture.Mesh =
    {
        .CellsPerPatch = MOTION_PAGE_CELLS,
        .MaterialPhaseSamples = MOTION_MATERIAL_PHASE_SAMPLES,
    };
    TerrainPatchGrid grid;
    if (TryGetTerrainPatchGrid(fixture.Cooked.Manifest.GetLayout(), fixture.Mesh, grid) != TerrainRenderStatus::Success)
    {
        return false;
    }
    const usize patchCount = usize{grid.PatchesX} * grid.PatchesZ;
    content_terrain::TerrainMaterialWeights solid;
    solid.Channels[0] = content_terrain::TERRAIN_MATERIAL_WEIGHT_ONE;
    if (fixture.Palettes.TryResize(patchCount) == false ||
        fixture.Weights.TryResize(patchCount * grid.VerticesPerPatch, solid) == false)
    {
        return false;
    }
    for (usize patchIndex = 0; patchIndex < patchCount; ++patchIndex)
    {
        content_terrain::TerrainPatchPalette& palette = fixture.Palettes[patchIndex];
        palette.MaterialIds = {MOTION_TILE_MATERIAL_IDS[patchIndex % MOTION_MATERIAL_COUNT],
                               content_terrain::TERRAIN_MATERIAL_NONE,
                               content_terrain::TERRAIN_MATERIAL_NONE,
                               content_terrain::TERRAIN_MATERIAL_NONE};
        palette.Count = 1;
    }
    outFixture = Move(fixture);
    return true;
}

void BuildMotionMarkerMesh(float64 edgeXMetres,
                           bool isBaked,
                           MotionMarkerMesh& outMesh,
                           MotionCookingReport& inoutCooking) noexcept
{
    // Local source corners include a 1 mm sub-ULP detail on X to measure static baking loss separately from motion.
    const StaticArray<math::Vector3d, MOTION_MARKER_VERTEX_COUNT> sourceLocal{{
        {MARKER_SUB_ULP_DETAIL_METRES, 0, 0},
        {MARKER_SUB_ULP_DETAIL_METRES + MARKER_WIDTH_METRES, 0, 0},
        {MARKER_SUB_ULP_DETAIL_METRES + MARKER_TILT_METRES, MARKER_HEIGHT_METRES, 0},
        {MARKER_SUB_ULP_DETAIL_METRES + MARKER_TILT_METRES + MARKER_WIDTH_METRES, MARKER_HEIGHT_METRES, 0},
    }};
    const math::Vector3d worldOrigin{edgeXMetres + MARKER_X_OFFSET_METRES, 0, MOTION_LANDMARK_Z_METRES};
    MotionMarkerMesh mesh;
    mesh.Indices = {0, 1, 2, 1, 3, 2};
    if (isBaked == true)
    {
        mesh.InstanceTranslationWorld = {0, 0, 0};
        float64 maxLoss = 0;
        for (usize i = 0; i < MOTION_MARKER_VERTEX_COUNT; ++i)
        {
            const math::Vector3d sourceWorld = worldOrigin + sourceLocal[i];
            const math::Vector3 baked{static_cast<float32>(sourceWorld.X),
                                      static_cast<float32>(sourceWorld.Y),
                                      static_cast<float32>(sourceWorld.Z)};
            mesh.Vertices[i] = baked;
            mesh.StoredWorldVertices[i] = {static_cast<float64>(baked.X),
                                           static_cast<float64>(baked.Y),
                                           static_cast<float64>(baked.Z)};
            maxLoss = math::Max(maxLoss, math::Length(mesh.StoredWorldVertices[i] - sourceWorld));
        }
        inoutCooking.BakedMarkerVertexLossMetres = maxLoss;
    }
    else
    {
        mesh.InstanceTranslationWorld = worldOrigin;
        float64 maxLoss = 0;
        for (usize i = 0; i < MOTION_MARKER_VERTEX_COUNT; ++i)
        {
            const math::Vector3 local{static_cast<float32>(sourceLocal[i].X),
                                      static_cast<float32>(sourceLocal[i].Y),
                                      static_cast<float32>(sourceLocal[i].Z)};
            mesh.Vertices[i] = local;
            const math::Vector3d storedLocal{static_cast<float64>(local.X),
                                             static_cast<float64>(local.Y),
                                             static_cast<float64>(local.Z)};
            mesh.StoredWorldVertices[i] = worldOrigin + storedLocal;
            maxLoss = math::Max(maxLoss, math::Length(storedLocal - sourceLocal[i]));
        }
        inoutCooking.InstancedMarkerVertexLossMetres = maxLoss;
    }
    outMesh = mesh;
}

bool TryBuildMotionCameraPass(const MotionTerrainFixture& fixture,
                              const MotionMarkerMesh& marker,
                              uint32 halfSteps,
                              Array<MotionCameraStep>& outSteps) noexcept
{
    if (halfSteps < 2 || fixture.SharedEdgeHeightsMetres.GetSize() != MOTION_PAGE_CELLS + 1)
    {
        return false;
    }
    const uint32 frameCount = 2 * halfSteps + 1;
    Array<MotionCameraStep> steps;
    if (steps.TryResize(frameCount) == false)
    {
        return false;
    }
    const float64 verticalFov = GetMotionVerticalFovRadians();
    const float64 aspectRatio = static_cast<float64>(MOTION_VIEW_WIDTH) / MOTION_VIEW_HEIGHT;
    const float64 cosPitch = math::Cos(MOTION_PITCH_RADIANS);
    const float64 sinPitch = math::Sin(MOTION_PITCH_RADIANS);
    const float64 halfSpan = static_cast<float64>(halfSteps) * 0.5;

    StaticArray<float64, MOTION_PAGE_CELLS + 1> edgeScreenX{};
    StaticArray<float64, MOTION_PAGE_CELLS + 1> edgeScreenY{};
    StaticArray<float64, 2> markerScreenX{};
    StaticArray<float64, 2> markerScreenY{};

    for (uint32 frame = 0; frame < frameCount; ++frame)
    {
        const uint32 pathStep = frame <= halfSteps ? frame : frameCount - 1 - frame;
        // Offset by +0.5 step so steps straddle EdgeX cleanly without landing exactly on the boundary.
        const float64 signedOffsetSteps = static_cast<float64>(pathStep) - halfSpan + 0.5;
        const float64 eyeX = fixture.EdgeXMetres + signedOffsetSteps * MOTION_LATERAL_STEP_METRES;
        const float64 yaw = MOTION_BASE_YAW_RADIANS + signedOffsetSteps * MOTION_YAW_STEP_RADIANS;
        const math::Vector3d direction{math::Sin(yaw) * cosPitch, sinPitch, -math::Cos(yaw) * cosPitch};
        const math::Vector3d eyeWorld{eyeX, MOTION_EYE_HEIGHT_METRES, MOTION_EYE_Z_METRES};

        MotionCameraStep& step = steps[frame];
        step.FrameIndex = frame;
        step.IsEastOfBoundary = eyeX >= fixture.EdgeXMetres;
        step.Camera =
        {
            .EyeWorld = eyeWorld,
            .TargetWorld = eyeWorld + direction,
            .UpHintWorld = {0, 1, 0},
            .VerticalFovRadians = verticalFov,
            .AspectRatio = aspectRatio,
            .NearPlaneMetres = MOTION_NEAR_METRES,
            .FarPlaneMetres = MOTION_FAR_METRES,
        };

        Matrix4dGrid worldToClip;
        if (TryBuildWorldToClipDouble(step.Camera, {0, 0, 0}, worldToClip) == false)
        {
            return false;
        }
        usize validSamples = 0;
        for (uint32 row = 0; row <= MOTION_PAGE_CELLS; ++row)
        {
            const math::Vector3d point{fixture.EdgeXMetres,
                                       fixture.SharedEdgeHeightsMetres[row],
                                       static_cast<float64>(row)};
            float64 px = 0;
            float64 py = 0;
            if (TryProjectWorldPointDouble(worldToClip, point, px, py) == true)
            {
                edgeScreenX[validSamples] = px;
                edgeScreenY[validSamples] = py;
                ++validSamples;
            }
        }
        const BandMeanResult edgeMeans =
            EvaluatePolylineBand({edgeScreenX.GetData(), validSamples},
                                 {edgeScreenY.GetData(), validSamples},
                                 { .Top = MOTION_EDGE_BAND_TOP, .Bottom = MOTION_EDGE_BAND_BOTTOM });
        step.ReferenceEdgeContinuousX = edgeMeans.ContinuousMeanX;
        step.ReferenceEdgeRasterX = edgeMeans.RasterMeanX;

        float64 bottomX = 0;
        float64 bottomY = 0;
        float64 topX = 0;
        float64 topY = 0;
        if (TryProjectWorldPointDouble(worldToClip, marker.StoredWorldVertices[0], bottomX, bottomY) == true &&
            TryProjectWorldPointDouble(worldToClip, marker.StoredWorldVertices[2], topX, topY) == true)
        {
            markerScreenX = {bottomX, topX};
            markerScreenY = {bottomY, topY};
            const BandMeanResult markerMeans =
                EvaluatePolylineBand({markerScreenX.GetData(), markerScreenX.GetSize()},
                                     {markerScreenY.GetData(), markerScreenY.GetSize()},
                                     { .Top = MOTION_MARKER_BAND_TOP, .Bottom = MOTION_MARKER_BAND_BOTTOM });
            step.ReferenceMarkerContinuousX = markerMeans.ContinuousMeanX;
            step.ReferenceMarkerRasterX = markerMeans.RasterMeanX;
        }
    }
    outSteps = Move(steps);
    return true;
}

TerrainRenderStatus TryBuildMotionTerrainView(const MotionTerrainFixture& fixture,
                                              const TerrainRenderAnchor& anchor,
                                              MotionTransformMode mode,
                                              float64 gridSpacingMetres,
                                              const TerrainCameraDescription& camera,
                                              TerrainView& outView) noexcept
{
    const content_terrain::TerrainRevisionLayout& layout = fixture.Cooked.Manifest.GetLayout();
    TerrainView view;
    view.SunDirectionWorld = {0, 1, 0};
    view.SunColor = {0, 0, 0};
    view.AmbientColor = {1, 1, 1};
    view.GridAnchorAnchor = {};

    if (mode == MotionTransformMode::OrdinaryFloat32)
    {
        math::Vector3 eyeAnchor;
        math::Vector3 targetAnchor;
        const TerrainRenderStatus eyeStatus = TryGetTerrainAnchorPosition(layout, anchor, camera.EyeWorld, eyeAnchor);
        if (eyeStatus != TerrainRenderStatus::Success)
        {
            return eyeStatus;
        }
        const TerrainRenderStatus targetStatus =
            TryGetTerrainAnchorPosition(layout, anchor, camera.TargetWorld, targetAnchor);
        if (targetStatus != TerrainRenderStatus::Success)
        {
            return targetStatus;
        }
        math::Matrix4 lookAt;
        math::Matrix4 projection;
        if (math::TryLookAt(eyeAnchor, targetAnchor, {0, 1, 0}, lookAt) != math::MathStatus::Success ||
            math::TryPerspectiveReverseZ(static_cast<float32>(camera.VerticalFovRadians),
                                         static_cast<float32>(camera.AspectRatio),
                                         static_cast<float32>(camera.NearPlaneMetres),
                                         static_cast<float32>(camera.FarPlaneMetres),
                                         projection) != math::MathStatus::Success)
        {
            return TerrainRenderStatus::InvalidArgument;
        }
        view.AnchorToClip = projection * lookAt;
        outView = view;
        return TerrainRenderStatus::Success;
    }

    math::Vector3 gridAnchor{};
    if (mode == MotionTransformMode::MeshGridAnchorFloat64)
    {
        const TerrainRenderStatus gridStatus =
            TryChooseTerrainGridAnchor(layout, anchor, camera.EyeWorld, gridSpacingMetres, gridAnchor);
        if (gridStatus != TerrainRenderStatus::Success)
        {
            return gridStatus;
        }
        view.GridAnchorAnchor = gridAnchor;
    }
    const TerrainRenderStatus matrixStatus =
        TryBuildTerrainAnchorToClip(layout, anchor, gridAnchor, camera, view.AnchorToClip);
    if (matrixStatus != TerrainRenderStatus::Success)
    {
        return matrixStatus;
    }
    outView = view;
    return TerrainRenderStatus::Success;
}

MotionFrameMeasurement MeasureMotionFrame(BorrowedView<const uint8> pixels, bool shouldMeasureMarker) noexcept
{
    MotionFrameMeasurement measurement;
    if (pixels.IsValid() == false || pixels.GetSize() != MOTION_IMAGE_BYTES)
    {
        return measurement;
    }
    const uint8* data = pixels.GetDataOrNull();
    // Search band around the shared edge (west half of the 320x192 image, well clear of the marker in the east half).
    constexpr uint32 EDGE_SEARCH_LEFT = 12;
    constexpr uint32 EDGE_SEARCH_RIGHT = 140;
    float64 edgeSum = 0;
    for (uint32 row = MOTION_EDGE_BAND_TOP; row < MOTION_EDGE_BAND_BOTTOM; ++row)
    {
        uint32 lastWest = 0;
        uint32 firstEast = MOTION_VIEW_WIDTH;
        bool hasWest = false;
        bool hasEast = false;
        for (uint32 column = EDGE_SEARCH_LEFT; column < EDGE_SEARCH_RIGHT; ++column)
        {
            const uint8* pixel = data + (usize{row} * MOTION_VIEW_WIDTH + column) * MOTION_IMAGE_CHANNELS;
            const PixelClass kind = ClassifyPixel(pixel);
            if (kind == PixelClass::WestTile)
            {
                lastWest = column;
                hasWest = true;
            }
            else if (kind == PixelClass::EastTile)
            {
                if (hasEast == false)
                {
                    firstEast = column;
                    hasEast = true;
                }
            }
            else if (kind == PixelClass::Sky)
            {
                if (hasWest == true && hasEast == false)
                {
                    ++measurement.SharedEdgeGapPixels;
                }
                else
                {
                    ++measurement.InteriorMissingPixels;
                }
            }
        }
        if (hasWest == true && hasEast == true && firstEast > lastWest)
        {
            edgeSum += static_cast<float64>(firstEast);
            ++measurement.EdgeCheckedRows;
            if (firstEast > lastWest + 1)
            {
                // Any non-tile pixel between lastWest and firstEast counts as a shared-edge seam gap.
                for (uint32 gap = lastWest + 1; gap < firstEast; ++gap)
                {
                    const uint8* pixel = data + (usize{row} * MOTION_VIEW_WIDTH + gap) * MOTION_IMAGE_CHANNELS;
                    if (ClassifyPixel(pixel) != PixelClass::Sky)
                    {
                        ++measurement.SharedEdgeGapPixels;
                    }
                }
            }
        }
    }
    if (measurement.EdgeCheckedRows != 0)
    {
        measurement.EdgeX = edgeSum / measurement.EdgeCheckedRows;
    }

    if (shouldMeasureMarker == true)
    {
        constexpr uint32 MARKER_SEARCH_LEFT = 150;
        constexpr uint32 MARKER_SEARCH_RIGHT = 290;
        float64 markerSum = 0;
        for (uint32 row = MOTION_MARKER_BAND_TOP; row < MOTION_MARKER_BAND_BOTTOM; ++row)
        {
            for (uint32 column = MARKER_SEARCH_LEFT; column < MARKER_SEARCH_RIGHT; ++column)
            {
                const uint8* pixel = data + (usize{row} * MOTION_VIEW_WIDTH + column) * MOTION_IMAGE_CHANNELS;
                if (ClassifyPixel(pixel) == PixelClass::Marker)
                {
                    markerSum += static_cast<float64>(column);
                    ++measurement.MarkerCheckedRows;
                    break;
                }
            }
        }
        if (measurement.MarkerCheckedRows != 0)
        {
            measurement.MarkerX = markerSum / measurement.MarkerCheckedRows;
        }
    }
    return measurement;
}

MotionPassSummary SummarizeMotionPass(BorrowedView<const MotionCameraStep> steps,
                                      BorrowedView<const MotionFrameMeasurement> measurements,
                                      bool isMarkerTrajectory) noexcept
{
    MotionPassSummary summary;
    if (steps.IsEmpty() == true || steps.GetSize() != measurements.GetSize())
    {
        return summary;
    }
    summary.Frames = static_cast<uint32>(steps.GetSize());
    summary.MinimumCheckedRows = isMarkerTrajectory == true ? MOTION_MARKER_BAND_BOTTOM - MOTION_MARKER_BAND_TOP
                                                            : MOTION_EDGE_BAND_BOTTOM - MOTION_EDGE_BAND_TOP;
    for (usize i = 0; i < steps.GetSize(); ++i)
    {
        const MotionCameraStep& step = steps[i];
        const MotionFrameMeasurement& frame = measurements[i];
        const float64 measured = isMarkerTrajectory == true ? frame.MarkerX : frame.EdgeX;
        const float64 refRaster = isMarkerTrajectory == true ? step.ReferenceMarkerRasterX : step.ReferenceEdgeRasterX;
        const float64 refCont =
            isMarkerTrajectory == true ? step.ReferenceMarkerContinuousX : step.ReferenceEdgeContinuousX;
        const uint32 checkedRows = isMarkerTrajectory == true ? frame.MarkerCheckedRows : frame.EdgeCheckedRows;

        summary.MinimumCheckedRows = math::Min(summary.MinimumCheckedRows, checkedRows);
        summary.TotalSharedEdgeGapPixels += frame.SharedEdgeGapPixels;
        summary.TotalInteriorMissingPixels += frame.InteriorMissingPixels;
        summary.MaxPositionErrorContinuousPixels =
            math::Max(summary.MaxPositionErrorContinuousPixels, math::Abs(measured - refCont));
        summary.MaxPositionErrorRasterPixels =
            math::Max(summary.MaxPositionErrorRasterPixels, math::Abs(measured - refRaster));
        if (i == 0)
        {
            summary.FirstX = measured;
            summary.PeakX = measured;
        }
        else
        {
            const MotionCameraStep& previousStep = steps[i - 1];
            const MotionFrameMeasurement& previousFrame = measurements[i - 1];
            const float64 previousMeasured = isMarkerTrajectory == true ? previousFrame.MarkerX : previousFrame.EdgeX;
            const float64 previousRefRaster =
                isMarkerTrajectory == true ? previousStep.ReferenceMarkerRasterX : previousStep.ReferenceEdgeRasterX;
            const float64 previousRefCont = isMarkerTrajectory == true ? previousStep.ReferenceMarkerContinuousX
                                                                       : previousStep.ReferenceEdgeContinuousX;
            const float64 deltaMeasured = measured - previousMeasured;
            const float64 deltaRefRaster = refRaster - previousRefRaster;
            const float64 deltaRefCont = refCont - previousRefCont;
            if (math::Abs(deltaMeasured) < HELD_EPSILON_PIXELS)
            {
                ++summary.HeldIntervals;
            }
            summary.MaxStepErrorRasterPixels =
                math::Max(summary.MaxStepErrorRasterPixels, math::Abs(deltaMeasured - deltaRefRaster));
            summary.MaxStepErrorContinuousPixels =
                math::Max(summary.MaxStepErrorContinuousPixels, math::Abs(deltaMeasured - deltaRefCont));
            if (step.IsEastOfBoundary != previousStep.IsEastOfBoundary)
            {
                ++summary.BoundaryCrossings;
            }
            if (math::Abs(measured - summary.FirstX) > math::Abs(summary.PeakX - summary.FirstX))
            {
                summary.PeakX = measured;
            }
        }
        summary.LastX = measured;
    }
    return summary;
}

MotionPassSummary EvaluateMotionCpuControl(const MotionTerrainFixture& fixture,
                                           const TerrainRenderAnchor& anchor,
                                           MotionTransformMode mode,
                                           float64 gridSpacingMetres,
                                           BorrowedView<const MotionCameraStep> steps) noexcept
{
    MotionPassSummary summary;
    if (steps.IsEmpty() == true)
    {
        return summary;
    }
    const content_terrain::TerrainRevisionLayout& layout = fixture.Cooked.Manifest.GetLayout();
    const float64 spacing = static_cast<float64>(layout.SpacingMetres);
    const float64 anchorX = static_cast<float64>(anchor.Sample.X) * spacing;
    const float64 anchorZ = static_cast<float64>(anchor.Sample.Z) * spacing;
    // Project the shared-edge polyline in simulated binary32 shader arithmetic for every frame.
    Array<MotionFrameMeasurement> simulated;
    if (simulated.TryResize(steps.GetSize()) == false)
    {
        return summary;
    }
    StaticArray<float64, MOTION_PAGE_CELLS + 1> screenX{};
    StaticArray<float64, MOTION_PAGE_CELLS + 1> screenY{};
    for (usize i = 0; i < steps.GetSize(); ++i)
    {
        TerrainView view;
        if (TryBuildMotionTerrainView(fixture, anchor, mode, gridSpacingMetres, steps[i].Camera, view) !=
            TerrainRenderStatus::Success)
        {
            return {};
        }
        usize validSamples = 0;
        for (uint32 row = 0; row <= MOTION_PAGE_CELLS; ++row)
        {
            const math::Vector3 positionAnchor{
                static_cast<float32>(fixture.EdgeXMetres - anchorX),
                static_cast<float32>(fixture.SharedEdgeHeightsMetres[row] - anchor.HeightMetres),
                static_cast<float32>(static_cast<float64>(row) - anchorZ)};
            const math::Vector3 positionGrid{static_cast<float32>(positionAnchor.X - view.GridAnchorAnchor.X),
                                             static_cast<float32>(positionAnchor.Y - view.GridAnchorAnchor.Y),
                                             static_cast<float32>(positionAnchor.Z - view.GridAnchorAnchor.Z)};
            const math::Vector4 clip =
                MultiplyMatrixVectorFloat32(view.AnchorToClip, {positionGrid.X, positionGrid.Y, positionGrid.Z, 1});
            if (clip.W > 0)
            {
                const float32 ndcX = static_cast<float32>(clip.X / clip.W);
                const float32 ndcY = static_cast<float32>(clip.Y / clip.W);
                screenX[validSamples] = static_cast<float64>(ndcX * 0.5F + 0.5F) * MOTION_VIEW_WIDTH;
                screenY[validSamples] = static_cast<float64>(0.5F - ndcY * 0.5F) * MOTION_VIEW_HEIGHT;
                ++validSamples;
            }
        }
        const BandMeanResult edgeMeans =
            EvaluatePolylineBand({screenX.GetData(), validSamples},
                                 {screenY.GetData(), validSamples},
                                 { .Top = MOTION_EDGE_BAND_TOP, .Bottom = MOTION_EDGE_BAND_BOTTOM });
        simulated[i].EdgeX = edgeMeans.ContinuousMeanX;
        simulated[i].EdgeCheckedRows = MOTION_EDGE_BAND_BOTTOM - MOTION_EDGE_BAND_TOP;
    }
    return SummarizeMotionPass(steps, simulated.AsView(), false);
}

MotionPassSummary EvaluateMarkerCpuControl(const MotionMarkerMesh& marker,
                                           float64 anchorXMetres,
                                           bool shouldSubtractBeforeRotation,
                                           BorrowedView<const MotionCameraStep> steps) noexcept
{
    MotionPassSummary summary;
    if (steps.IsEmpty() == true)
    {
        return summary;
    }
    Array<MotionFrameMeasurement> simulated;
    if (simulated.TryResize(steps.GetSize()) == false)
    {
        return summary;
    }
    StaticArray<float64, 2> screenX{};
    StaticArray<float64, 2> screenY{};
    for (usize i = 0; i < steps.GetSize(); ++i)
    {
        const TerrainCameraDescription& camera = steps[i].Camera;
        math::Matrix4 meshToClip;
        math::Vector3 meshSubtract{};
        if (shouldSubtractBeforeRotation == true)
        {
            // For instanced meshes, subtract camera from instance translation in float64 before narrowing;
            // for baked meshes, subtract grid anchor in mesh space before rotation and compensate in float64.
            const math::Vector3d originWorld = marker.InstanceTranslationWorld.X != 0
                                                   ? marker.InstanceTranslationWorld
                                                   : math::Vector3d{anchorXMetres, 0, 0};
            meshSubtract = marker.InstanceTranslationWorld.X != 0
                               ? math::Vector3{}
                               : math::Vector3{static_cast<float32>(anchorXMetres), 0, 0};
            Matrix4dGrid gridToClipDouble;
            if (TryBuildWorldToClipDouble(camera, originWorld, gridToClipDouble) == false)
            {
                return {};
            }
            meshToClip = NarrowMatrix(gridToClipDouble);
        }
        else
        {
            // Ordinary float32 Renderer path: WorldToClip * Matrix(Transform) in binary32.
            const math::Vector3 eyeFloat{static_cast<float32>(camera.EyeWorld.X),
                                         static_cast<float32>(camera.EyeWorld.Y),
                                         static_cast<float32>(camera.EyeWorld.Z)};
            const math::Vector3 targetFloat{static_cast<float32>(camera.TargetWorld.X),
                                            static_cast<float32>(camera.TargetWorld.Y),
                                            static_cast<float32>(camera.TargetWorld.Z)};
            math::Matrix4 lookAt;
            math::Matrix4 projection;
            if (math::TryLookAt(eyeFloat, targetFloat, {0, 1, 0}, lookAt) != math::MathStatus::Success ||
                math::TryPerspectiveReverseZ(static_cast<float32>(camera.VerticalFovRadians),
                                             static_cast<float32>(camera.AspectRatio),
                                             static_cast<float32>(camera.NearPlaneMetres),
                                             static_cast<float32>(camera.FarPlaneMetres),
                                             projection) != math::MathStatus::Success)
            {
                return {};
            }
            math::Matrix4 model = math::Matrix4::Identity();
            constexpr usize TRANSLATION_COLUMN = 3;
            model.Columns[TRANSLATION_COLUMN] = {static_cast<float32>(marker.InstanceTranslationWorld.X),
                                                 static_cast<float32>(marker.InstanceTranslationWorld.Y),
                                                 static_cast<float32>(marker.InstanceTranslationWorld.Z),
                                                 1};
            meshToClip = (projection * lookAt) * model;
        }
        const StaticArray<usize, 2> edgeIndices{0, 2};
        bool isValid = true;
        for (usize corner = 0; corner < edgeIndices.GetSize(); ++corner)
        {
            const math::Vector3 vertex = marker.Vertices[edgeIndices[corner]];
            const math::Vector3 shifted{static_cast<float32>(vertex.X - meshSubtract.X),
                                        static_cast<float32>(vertex.Y - meshSubtract.Y),
                                        static_cast<float32>(vertex.Z - meshSubtract.Z)};
            const math::Vector4 clip = MultiplyMatrixVectorFloat32(meshToClip, {shifted.X, shifted.Y, shifted.Z, 1});
            if ((clip.W > 0) == false)
            {
                isValid = false;
                break;
            }
            const float32 ndcX = static_cast<float32>(clip.X / clip.W);
            const float32 ndcY = static_cast<float32>(clip.Y / clip.W);
            screenX[corner] = static_cast<float64>(ndcX * 0.5F + 0.5F) * MOTION_VIEW_WIDTH;
            screenY[corner] = static_cast<float64>(0.5F - ndcY * 0.5F) * MOTION_VIEW_HEIGHT;
        }
        if (isValid == true)
        {
            const BandMeanResult markerMeans =
                EvaluatePolylineBand({screenX.GetData(), screenX.GetSize()},
                                     {screenY.GetData(), screenY.GetSize()},
                                     { .Top = MOTION_MARKER_BAND_TOP, .Bottom = MOTION_MARKER_BAND_BOTTOM });
            simulated[i].MarkerX = markerMeans.ContinuousMeanX;
            simulated[i].MarkerCheckedRows = MOTION_MARKER_BAND_BOTTOM - MOTION_MARKER_BAND_TOP;
        }
    }
    return SummarizeMotionPass(steps, simulated.AsView(), true);
}

bool TryVerifyMotionAnchorInvariants(const MotionTerrainFixture& fixture,
                                     const TerrainRenderAnchor& westAnchor,
                                     const TerrainRenderAnchor& eastAnchor,
                                     MotionInvariantReport& outReport) noexcept
{
    MotionInvariantReport report;
    report.AreAddressesFixed = true;
    report.IsMaterialPhaseFixed = true;
    report.AreNormalsFixed = true;
    report.IsSharedEdgeBitIdentical = true;
    report.AreCollisionSamplesFixed = true;

    const content_terrain::TerrainRevisionLayout& layout = fixture.Cooked.Manifest.GetLayout();
    TerrainPatchGrid grid;
    if (TryGetTerrainPatchGrid(layout, fixture.Mesh, grid) != TerrainRenderStatus::Success ||
        fixture.Cooked.Manifest.GetPageRecords().GetSize() != MOTION_PAGES_X)
    {
        return false;
    }

    content_terrain::TerrainPage westPage;
    content_terrain::TerrainPage eastPage;
    if (TryReadFixturePage(fixture.Cooked, 0, westPage) == false ||
        TryReadFixturePage(fixture.Cooked, 1, eastPage) == false)
    {
        return false;
    }
    const content_terrain::TerrainTileAddress westAddress = westPage.GetRecord().Address;
    const content_terrain::TerrainTileAddress eastAddress = eastPage.GetRecord().Address;
    report.AreAddressesFixed = westAddress.X == layout.FirstPage.X && eastAddress.X == layout.FirstPage.X + 1 &&
                               westAddress.Z == 0 && eastAddress.Z == 0;

    Array<TerrainVertex> westUnderA;
    Array<TerrainVertex> eastUnderA;
    Array<TerrainVertex> westUnderB;
    Array<TerrainVertex> eastUnderB;
    if (westUnderA.TryResize(grid.VerticesPerPatch) == false || eastUnderA.TryResize(grid.VerticesPerPatch) == false ||
        westUnderB.TryResize(grid.VerticesPerPatch) == false || eastUnderB.TryResize(grid.VerticesPerPatch) == false)
    {
        return false;
    }
    if (TryPrepareTerrainPatchVertices(layout, westPage, 0, 0, fixture.Mesh, westAnchor, {}, westUnderA.AsView()) !=
            TerrainRenderStatus::Success ||
        TryPrepareTerrainPatchVertices(layout, eastPage, 0, 0, fixture.Mesh, westAnchor, {}, eastUnderA.AsView()) !=
            TerrainRenderStatus::Success ||
        TryPrepareTerrainPatchVertices(layout, westPage, 0, 0, fixture.Mesh, eastAnchor, {}, westUnderB.AsView()) !=
            TerrainRenderStatus::Success ||
        TryPrepareTerrainPatchVertices(layout, eastPage, 0, 0, fixture.Mesh, eastAnchor, {}, eastUnderB.AsView()) !=
            TerrainRenderStatus::Success)
    {
        return false;
    }

    for (usize i = 0; i < grid.VerticesPerPatch; ++i)
    {
        if ((westUnderA[i].MaterialMetres == westUnderB[i].MaterialMetres) == false ||
            (eastUnderA[i].MaterialMetres == eastUnderB[i].MaterialMetres) == false)
        {
            report.IsMaterialPhaseFixed = false;
        }
        if ((westUnderA[i].NormalWorld == westUnderB[i].NormalWorld) == false ||
            (eastUnderA[i].NormalWorld == eastUnderB[i].NormalWorld) == false)
        {
            report.AreNormalsFixed = false;
        }
    }

    const uint32 samplesPerSide = fixture.Mesh.CellsPerPatch + 1;
    for (uint32 row = 0; row < samplesPerSide; ++row)
    {
        const usize westEdge = usize{row} * samplesPerSide + fixture.Mesh.CellsPerPatch;
        const usize eastEdge = usize{row} * samplesPerSide;
        if ((westUnderA[westEdge].PositionAnchor == eastUnderA[eastEdge].PositionAnchor) == false ||
            (westUnderB[westEdge].PositionAnchor == eastUnderB[eastEdge].PositionAnchor) == false ||
            (westUnderA[westEdge].NormalWorld == eastUnderA[eastEdge].NormalWorld) == false)
        {
            report.IsSharedEdgeBitIdentical = false;
        }
        ++report.SharedEdgeVerticesChecked;
    }

    // CPU surface samples and raycasts read the canonical decoded tiles directly, never the render anchor.
    // Verify west and east pages agree bit-identically on the shared edge and stay unchanged across anchor choice.
    const float64 tileSide = static_cast<float64>(layout.CellsPerPage) * static_cast<float64>(layout.SpacingMetres);
    for (usize i = 0; i < COLLISION_SAMPLE_COUNT; ++i)
    {
        const float64 zLocal = COLLISION_Z_START + static_cast<float64>(i) * COLLISION_Z_STEP;
        content_terrain::TerrainSurfaceSample westSample;
        content_terrain::TerrainSurfaceSample eastSample;
        if (content_terrain::TrySampleTerrainTile(westPage.GetTile(), tileSide, zLocal, westSample) !=
                content_terrain::TerrainTileStatus::Success ||
            content_terrain::TrySampleTerrainTile(eastPage.GetTile(), 0, zLocal, eastSample) !=
                content_terrain::TerrainTileStatus::Success ||
            westSample.HeightMetres != eastSample.HeightMetres)
        {
            report.AreCollisionSamplesFixed = false;
        }
        content_terrain::TerrainTileHit westHit;
        content_terrain::TerrainTileHit eastHit;
        const content_terrain::TerrainTileRay westRay
        {
            .OriginTile = {tileSide, COLLISION_RAY_HEIGHT, zLocal},
            .DirectionTerrain = {0, -1, 0},
            .MaximumDistanceMetres = COLLISION_RAY_MAX_DISTANCE,
        };
        const content_terrain::TerrainTileRay eastRay
        {
            .OriginTile = {0, COLLISION_RAY_HEIGHT, zLocal},
            .DirectionTerrain = {0, -1, 0},
            .MaximumDistanceMetres = COLLISION_RAY_MAX_DISTANCE,
        };
        if (content_terrain::TryRaycastTerrainTile(westPage.GetTile(), westRay, RAY_CELL_BUDGET, westHit) !=
                content_terrain::TerrainTileStatus::Success ||
            content_terrain::TryRaycastTerrainTile(eastPage.GetTile(), eastRay, RAY_CELL_BUDGET, eastHit) !=
                content_terrain::TerrainTileStatus::Success ||
            westHit.DistanceMetres != eastHit.DistanceMetres)
        {
            report.AreCollisionSamplesFixed = false;
        }
        ++report.CollisionQueriesChecked;
    }
    // Re-read addresses after anchor-switching preparation to confirm the cooked revision was untouched.
    if ((westPage.GetRecord().Address.X == westAddress.X && eastPage.GetRecord().Address.X == eastAddress.X) == false)
    {
        report.AreAddressesFixed = false;
    }

    outReport = report;
    return true;
}
} // namespace ludus::graphics::terrain::testing
