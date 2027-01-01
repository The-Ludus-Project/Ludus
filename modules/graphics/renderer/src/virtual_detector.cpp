#include "internal/virtual_detector.h"
#include "internal/render_graph_ray_scene.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include <bit>
#include <cmath>

// The CPU reference and the scene words of the virtual detector. Each sample's field is the geometric-optics term of
// the straight path plus the field that each edge of an analytic screen diffracts once, by Kouyoumjian and Pathak's
// uniform coefficient (wave_edge_diffraction.cpp cites the papers and states the absorbing boundary condition). The
// opaque strip that blocks the straight path and the edges that diffract share their pairs of angles
// (UtdEdgeField::AngleDifference), so the total is continuous where the straight path is about to be blocked.
namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
using Status = rhi::RasterStatus;
/// Largest deviation from one of an axis' squared length, and from zero of the axes' dot product: binary32 rounding of
/// a normalized frame with room for one transformation.
constexpr float32 FRAME_TOLERANCE = 1e-5F;
constexpr uint32 IDENTITY_HIGH_SHIFT = 32;
/// Distance in metres at which a segment towards a directional light ends (SCENE_ANALYTIC_UNBOUNDED_DISTANCE).
constexpr float64 UNBOUNDED_DISTANCE_WORLD = 1e12;
math::Vector3d ToDouble(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
math::Vector3d Normalize(math::Vector3d value) noexcept
{
    return value * (1 / std::sqrt(math::Dot(value, value)));
}
bool IsCoordinateValid(math::Vector3 value) noexcept
{
    return math::IsFinite(value) == true && math::Abs(value.X) <= MAX_VIRTUAL_DETECTOR_COORDINATE &&
           math::Abs(value.Y) <= MAX_VIRTUAL_DETECTOR_COORDINATE &&
           math::Abs(value.Z) <= MAX_VIRTUAL_DETECTOR_COORDINATE;
}
bool IsUnit(math::Vector3 axis) noexcept
{
    return math::IsFinite(axis) == true && math::Abs(math::Dot(axis, axis) - 1) <= FRAME_TOLERANCE;
}
bool IsWindowLengthValid(float32 lengthWorld) noexcept
{
    return lengthWorld > 0 && lengthWorld <= MAX_VIRTUAL_DETECTOR_COORDINATE;
}
float64 MeasureCoordinateScale(math::Vector3d positionWorld) noexcept
{
    return math::Max(math::Abs(positionWorld.X), math::Max(math::Abs(positionWorld.Y), math::Abs(positionWorld.Z)));
}
float64 MeasurePower(WaveField field) noexcept
{
    return field.Real * field.Real + field.Imaginary * field.Imaginary;
}
float32 PackWord(uint32 value) noexcept
{
    return std::bit_cast<float32>(value);
}
using internal::DetectorSample;
using internal::DetectorScene;
/// A path between two points, or with IsUnbounded from BeginWorld along the unit DirectionWorld.
struct DetectorSegment final
{
    math::Vector3d BeginWorld{};
    math::Vector3d EndWorld{};
    math::Vector3d DirectionWorld{};
    float64 DistanceWorld = 0;
    float64 MarginWorld = 0;
};
DetectorSegment MakeSegment(math::Vector3d beginWorld, math::Vector3d endWorld, float64 marginWorld) noexcept
{
    const math::Vector3d deltaWorld = endWorld - beginWorld;
    const float64 distanceWorld = std::sqrt(math::Dot(deltaWorld, deltaWorld));
    return
    {
        .BeginWorld = beginWorld,
        .EndWorld = endWorld,
        .DirectionWorld = distanceWorld > 0 ? deltaWorld * (1 / distanceWorld) : math::Vector3d{0, 0, 1},
        .DistanceWorld = distanceWorld,
        .MarginWorld = marginWorld,
    };
}
/// Position of a point source, or the propagation direction of a plane wave, normalized in binary64.
math::Vector3d GetSourceVector(const VirtualDetectorSource& source) noexcept
{
    const math::Vector3d valueWorld = ToDouble(source.PositionOrDirectionWorld);
    return source.IsPlaneWave == true ? Normalize(valueWorld) : valueWorld;
}
/// The path from a point back to the source.
DetectorSegment
MakeSourceSegment(const VirtualDetectorSource& source, math::Vector3d beginWorld, float64 marginWorld) noexcept
{
    const math::Vector3d sourceWorld = GetSourceVector(source);
    return MakeSegment(beginWorld,
                       source.IsPlaneWave == true ? beginWorld - sourceWorld * UNBOUNDED_DISTANCE_WORLD : sourceWorld,
                       marginWorld);
}
/// Whether a screen crosses the segment, other than at the endpoint that `owned` holds.
bool IsScreened(const DetectorScene& scene, const DetectorSegment& segment, const AnalyticEdge& owned) noexcept
{
    const AnalyticScreenSegment tested =
    {
        .OriginWorld = segment.BeginWorld,
        .DirectionWorld = segment.DirectionWorld,
        .MinDistanceWorld = segment.MarginWorld,
        .MaxDistanceWorld = segment.DistanceWorld - segment.MarginWorld,
    };
    return IsAnalyticScreenSegmentBlocked(scene.Surfaces, tested, &owned);
}
/// Whether a sphere or a plane crosses the segment.
bool IsBlockedByShape(const DetectorScene& scene, const DetectorSegment& segment) noexcept
{
    const float64 endWorld = segment.DistanceWorld - segment.MarginWorld;
    for (usize index = 0; index < scene.Surfaces.GetSize() && endWorld > segment.MarginWorld; ++index)
    {
        AnalyticSurfaceHit unusedHit;
        if (IsAnalyticScreen(scene.Surfaces[index]) == false && TryTraceAnalyticSurfaces({&scene.Surfaces[index], 1},
                                                                                         segment.BeginWorld,
                                                                                         segment.DirectionWorld,
                                                                                         segment.MarginWorld,
                                                                                         endWorld,
                                                                                         unusedHit) == true)
        {
            return true;
        }
    }
    return false;
}
/// Whether geometry without a diffraction model blocks the segment.
Status TestGeometry(const DetectorScene& scene, const DetectorSegment& segment, bool& outIsBlocked) noexcept
{
    if (IsBlockedByShape(scene, segment) == true)
    {
        outIsBlocked = true;
        return Status::Ready;
    }
    bool isClear = false;
    const Status status = internal::IsWaveSegmentClear(*scene.MeshesOrNull,
                                                       segment.BeginWorld,
                                                       segment.EndWorld,
                                                       segment.MarginWorld,
                                                       segment.MarginWorld,
                                                       {},
                                                       isClear);
    outIsBlocked = isClear == false;
    if (status == Status::Ready && isClear == true && scene.Fields.IsEmpty() == false)
    {
        const BoundedFieldStatus visibility = TestBoundedFieldVisibility(scene.Fields,
                                                                         {segment.BeginWorld,
                                                                          segment.DirectionWorld,
                                                                          segment.MarginWorld,
                                                                          segment.DistanceWorld - segment.MarginWorld});
        if (visibility != BoundedFieldStatus::Miss && visibility != BoundedFieldStatus::Hit)
        {
            return Status::InvalidDescription;
        }
        outIsBlocked = visibility == BoundedFieldStatus::Hit;
    }
    return status;
}
DetectorSample MakeUnresolved(VirtualDetectorStatus status) noexcept
{
    DetectorSample sample;
    sample.Status = status;
    return sample;
}
/// Add the field that one edge of a screen diffracts once. Returns Measured, or why the sample has no field.
VirtualDetectorStatus AddEdgeField(const DetectorScene& scene,
                                   const AnalyticEdge& edge,
                                   math::Vector3d receiverWorld,
                                   DetectorSample& inoutSample,
                                   bool isSelected,
                                   bool& outIsStraightPathClear,
                                   DetectorPaths* pathsOrNull) noexcept
{
    const VirtualDetectorSource& source = scene.Source;
    const math::Vector3d sourceWorld = GetSourceVector(source);
    const float64 wavelengthWorld = static_cast<float64>(scene.Detector.WavelengthWorld);
    const internal::UtdEdge utdEdge =
        scene.SegmentOrNull == nullptr ? internal::MakeScreenEdge(edge) : *scene.SegmentOrNull;
    const internal::UtdEdgeField field =
        source.IsPlaneWave == true
            ? internal::EvaluateUtdPlaneWaveEdgeField(utdEdge, {sourceWorld}, receiverWorld, wavelengthWorld)
            : internal::EvaluateUtdEdgeField(utdEdge, sourceWorld, receiverWorld, wavelengthWorld);
    if (field.IsDiffracting == false)
    {
        return VirtualDetectorStatus::EdgePlane;
    }
    outIsStraightPathClear = math::Abs(field.AngleDifference) <= math::kPi;
    if (isSelected == false)
    {
        inoutSample.HasOmittedEdges = true;
        return VirtualDetectorStatus::Measured;
    }
    if (source.IsPlaneWave == false && field.DistanceWavenumber < LUDUS_DETECTOR_MINIMUM_DISTANCE_WAVENUMBER)
    {
        return VirtualDetectorStatus::NearEdge;
    }
    const float64 scaleWorld =
        math::Max(math::Max(MeasureCoordinateScale(receiverWorld), MeasureCoordinateScale(field.PointWorld)),
                  source.IsPlaneWave == true ? 0 : MeasureCoordinateScale(sourceWorld));
    const float64 marginWorld = LUDUS_DETECTOR_SEGMENT_MARGIN * scaleWorld;
    const DetectorSegment sourceLeg = MakeSourceSegment(source, field.PointWorld, marginWorld);
    const DetectorSegment receiverLeg = MakeSegment(field.PointWorld, receiverWorld, marginWorld);
    DetectorEdgePath candidate;
    DetectorEdgePath& path = pathsOrNull == nullptr ? candidate : pathsOrNull->Edges[pathsOrNull->EdgeCount++];
    path.SourceId = edge.SourceId;
    path.PointWorld = field.PointWorld;
    path.Field = field.Field;
    if (IsScreened(scene, sourceLeg, edge) == true)
    {
        path.Incident = DetectorLeg::Screen;
        return VirtualDetectorStatus::MultipleDiffraction;
    }
    if (IsScreened(scene, receiverLeg, edge) == true)
    {
        path.Outgoing = DetectorLeg::Screen;
        return VirtualDetectorStatus::MultipleDiffraction;
    }
    bool isBlocked = false;
    Status status = TestGeometry(scene, sourceLeg, isBlocked);
    if (status == Status::Ready)
    {
        path.Incident = isBlocked == true ? DetectorLeg::Geometry : DetectorLeg::Clear;
        if (isBlocked == false)
        {
            status = TestGeometry(scene, receiverLeg, isBlocked);
            if (status == Status::Ready)
            {
                path.Outgoing = isBlocked == true ? DetectorLeg::Geometry : DetectorLeg::Clear;
            }
        }
    }
    if (status != Status::Ready)
    {
        return VirtualDetectorStatus::QueryFailure;
    }
    if (isBlocked == true)
    {
        inoutSample.HasBlockedPath = true;
        return scene.Detector.Geometry == VirtualDetectorGeometry::BlockOnly
                   ? VirtualDetectorStatus::Measured
                   : VirtualDetectorStatus::UnmodelledGeometry;
    }
    inoutSample.DiffractedField.Real += field.Field.Real;
    inoutSample.DiffractedField.Imaginary += field.Field.Imaginary;
    return VirtualDetectorStatus::Measured;
}
/// scene_detector.slang MeasureSceneDetectorPoint in binary64, without its bound on binary32 phases.
DetectorSample
MeasurePoint(const DetectorScene& scene, math::Vector3d receiverWorld, DetectorPaths* pathsOrNull) noexcept
{
    const VirtualDetectorSource& source = scene.Source;
    const bool isBlockOnly = scene.Detector.Geometry == VirtualDetectorGeometry::BlockOnly;
    const float64 scaleWorld =
        math::Max(MeasureCoordinateScale(receiverWorld),
                  source.IsPlaneWave == true ? 0 : MeasureCoordinateScale(GetSourceVector(source)));
    DetectorSample result;
    result.IsDirectVisible = true;
    if (scene.SegmentOrNull != nullptr)
    {
        // The sole triangle remains in the visibility hierarchy. Neither leg includes its starting point.
        const VirtualDetectorStatus status =
            AddEdgeField(scene, {}, receiverWorld, result, true, result.IsDirectVisible, pathsOrNull);
        if (status != VirtualDetectorStatus::Measured)
        {
            return MakeUnresolved(status);
        }
    }
    uint32 edgeMask = scene.EdgeMask;
    for (uint32 index = 0; index < scene.Surfaces.GetSize(); ++index)
    {
        const uint32 edgeCount = GetAnalyticEdgeCount(scene.Surfaces[index]);
        // Whether the straight path passes the opaque side of the edge below the strip that an edge ends.
        bool isPastLowerEdge = true;
        for (uint32 edgeIndex = 0; edgeIndex < edgeCount; ++edgeIndex)
        {
            AnalyticEdge edge;
            if (TryGetAnalyticEdge(scene.Surfaces, index, edgeIndex, edge) == false)
            {
                return MakeUnresolved(VirtualDetectorStatus::EdgePlane);
            }
            bool isClear = false;
            const VirtualDetectorStatus status =
                AddEdgeField(scene, edge, receiverWorld, result, (edgeMask & 1U) != 0, isClear, pathsOrNull);
            edgeMask >>= 1U;
            if (status != VirtualDetectorStatus::Measured)
            {
                return MakeUnresolved(status);
            }
            // An opaque strip blocks the straight path when both of its edges have the path on their opaque side. An
            // opening's upper end begins a strip, which a lower end ends; the outer strips have one edge.
            const bool isStripBegin = edge.BoundaryId % content::scene_format::PLANAR_MASK_OPENING_ENDS != 0;
            const bool isStripComplete = isStripBegin == false || edgeIndex + 1 == edgeCount;
            const bool isStripBlocking = isClear == false && (isStripBegin == true || isPastLowerEdge == true);
            if (isStripComplete == true && isStripBlocking == true)
            {
                result.IsDirectVisible = false;
            }
            isPastLowerEdge = isStripBegin == true && isClear == false;
        }
    }
    if (result.IsDirectVisible == true)
    {
        bool isBlocked = false;
        const Status status =
            TestGeometry(scene,
                         MakeSourceSegment(source, receiverWorld, LUDUS_DETECTOR_SEGMENT_MARGIN * scaleWorld),
                         isBlocked);
        if (status != Status::Ready)
        {
            return MakeUnresolved(VirtualDetectorStatus::QueryFailure);
        }
        if (pathsOrNull != nullptr)
        {
            pathsOrNull->Direct = isBlocked == true ? DetectorLeg::Geometry : DetectorLeg::Clear;
        }
        if (isBlocked == true)
        {
            if (isBlockOnly == false)
            {
                return MakeUnresolved(VirtualDetectorStatus::UnmodelledGeometry);
            }
            result.HasBlockedPath = true;
            result.IsDirectVisible = false;
        }
    }
    else if (pathsOrNull != nullptr)
    {
        pathsOrNull->Direct = DetectorLeg::Screen;
    }
    result.Field = result.DiffractedField;
    result.Field.Real += result.IsDirectVisible == true ? 1 : 0;
    return result;
}
} // namespace
DetectorSample internal::MeasureDetectorPoint(const DetectorScene& scene, math::Vector3d receiverWorld) noexcept
{
    return MeasurePoint(scene, receiverWorld, nullptr);
}
namespace
{
VirtualDetectorCell MeasureCell(const DetectorScene& scene, uint32 cellIndex, DetectorPaths* pathsOrNull) noexcept
{
    VirtualDetectorCell cell;
    cell.PositionWorld = GetVirtualDetectorSamplePosition(scene.Detector, cellIndex, 0);
    cell.Status = scene.Source.Status;
    if (cell.Status != VirtualDetectorStatus::Measured)
    {
        return cell;
    }
    const uint32 samples = GetVirtualDetectorCellSamples(scene.Detector);
    DetectorSample center;
    float64 power = 0;
    float64 sensitivity = 0;
    bool hasBlockedPath = false;
    for (uint32 index = 0; index < samples; ++index)
    {
        const DetectorSample sample = MeasurePoint(scene,
                                                   GetVirtualDetectorSamplePosition(scene.Detector, cellIndex, index),
                                                   index == 0 ? pathsOrNull : nullptr);
        if (sample.Status != VirtualDetectorStatus::Measured)
        {
            cell.Status = sample.Status;
            return cell;
        }
        hasBlockedPath = hasBlockedPath == true || sample.HasBlockedPath == true;
        if (index == 0)
        {
            center = sample;
        }
        else
        {
            const float64 weight = GetVirtualDetectorSensitivity(scene.Detector, cellIndex, index);
            power += weight * MeasurePower(sample.Field);
            sensitivity += weight;
        }
    }
    cell.Field = center.Field;
    cell.DiffractedField = center.DiffractedField;
    cell.RelativePower = samples > 1 ? power / sensitivity : MeasurePower(center.Field);
    cell.IsDirectVisible = center.IsDirectVisible;
    cell.HasBlockedPath = hasBlockedPath;
    cell.HasOmittedEdges = center.HasOmittedEdges;
    return cell;
}
uint32 ReadWord(BorrowedView<const uint8> bytes, usize word) noexcept
{
    constexpr uint32 BITS_PER_BYTE = 8;
    uint32 value = 0;
    for (usize byte = 0; byte < sizeof(uint32); ++byte)
    {
        value |= static_cast<uint32>(bytes[word * sizeof(uint32) + byte])
                 << (static_cast<uint32>(byte) * BITS_PER_BYTE);
    }
    return value;
}
float64 ReadFloat(BorrowedView<const uint8> bytes, usize word) noexcept
{
    return static_cast<float64>(std::bit_cast<float32>(ReadWord(bytes, word)));
}
} // namespace
VirtualDetectorError ValidateVirtualDetector(const VirtualDetector& detector) noexcept
{
    if (detector.SourceId == 0)
    {
        return VirtualDetectorError::Identity;
    }
    if (IsCoordinateValid(detector.CenterWorld) == false || IsUnit(detector.AxisXWorld) == false ||
        IsUnit(detector.AxisYWorld) == false ||
        math::Abs(math::Dot(detector.AxisXWorld, detector.AxisYWorld)) > FRAME_TOLERANCE)
    {
        return VirtualDetectorError::Frame;
    }
    if (IsWindowLengthValid(detector.WidthWorld) == false || IsWindowLengthValid(detector.HeightWorld) == false)
    {
        return VirtualDetectorError::Window;
    }
    const uint64 cells = uint64{detector.Columns} * detector.Rows;
    if (cells == 0 || cells > MAX_VIRTUAL_DETECTOR_CELLS)
    {
        return VirtualDetectorError::Cells;
    }
    if (detector.FootprintSamples == 0 || detector.FootprintSamples > MAX_VIRTUAL_DETECTOR_FOOTPRINT_SAMPLES ||
        (detector.Geometry != VirtualDetectorGeometry::Reject &&
         detector.Geometry != VirtualDetectorGeometry::BlockOnly))
    {
        return VirtualDetectorError::Footprint;
    }
    if (cells * GetVirtualDetectorCellSamples(detector) > MAX_VIRTUAL_DETECTOR_SAMPLES)
    {
        return VirtualDetectorError::Samples;
    }
    if (math::IsFinite(detector.WavelengthWorld) == false || detector.WavelengthWorld <= 0)
    {
        return VirtualDetectorError::Wavelength;
    }
    if (detector.Response != VirtualDetectorResponse::UniformV1 &&
        detector.Response != VirtualDetectorResponse::LinearXV1)
    {
        return VirtualDetectorError::Response;
    }
    return VirtualDetectorError::None;
}
uint32 GetVirtualDetectorCellSamples(const VirtualDetector& detector) noexcept
{
    return detector.FootprintSamples > 1 ? 1 + detector.FootprintSamples * detector.FootprintSamples : 1;
}
namespace
{
float64 GetSampleColumn(const VirtualDetector& detector, uint32 cellSample) noexcept
{
    return cellSample == 0 ? 0.5
                           : (static_cast<float64>((cellSample - 1) % detector.FootprintSamples) + 0.5) /
                                 static_cast<float64>(detector.FootprintSamples);
}
} // namespace
float64 GetVirtualDetectorSensitivity(const VirtualDetector& detector,
                                      // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): cell, sample.
                                      uint32 cellIndex,
                                      uint32 cellSample) noexcept
{
    if (detector.Response == VirtualDetectorResponse::UniformV1)
    {
        return 1;
    }
    const float64 column = static_cast<float64>(cellIndex % detector.Columns);
    return 2 * (column + GetSampleColumn(detector, cellSample)) / static_cast<float64>(detector.Columns);
}
float64 GetVirtualDetectorCellArea(const VirtualDetector& detector) noexcept
{
    return GetVirtualDetectorCellFootprint(detector, 0).AreaWorld;
}
VirtualDetectorPower IntegrateVirtualDetectorPower(const VirtualDetector& detector,
                                                   BorrowedView<const VirtualDetectorCell> cells,
                                                   BorrowedView<const uint8> mask) noexcept
{
    if (ValidateVirtualDetector(detector) != VirtualDetectorError::None || cells.IsValid() == false ||
        cells.GetSize() != usize{detector.Columns} * detector.Rows || mask.IsValid() == false ||
        (mask.GetSize() != 0 && mask.GetSize() != cells.GetSize()))
    {
        return {};
    }
    VirtualDetectorPower result;
    const float64 area = GetVirtualDetectorCellArea(detector);
    for (uint32 index = 0; index < cells.GetSize(); ++index)
    {
        if (cells[index].Status != VirtualDetectorStatus::Measured || (mask.GetSize() != 0 && mask[index] != 0))
        {
            continue;
        }
        const float64 weight = area * GetVirtualDetectorSensitivity(detector, index, 0);
        result.EffectiveArea += weight;
        result.IntegratedRelativePower += weight * cells[index].RelativePower;
        ++result.MeasuredCells;
    }
    if (result.MeasuredCells > 0)
    {
        result.MeanRelativePower = result.IntegratedRelativePower / result.EffectiveArea;
    }
    return result;
}
math::Vector3d GetVirtualDetectorSamplePosition(const VirtualDetector& detector,
                                                // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): cell, sample.
                                                uint32 cellIndex,
                                                uint32 cellSample) noexcept
{
    const float64 withinX = GetSampleColumn(detector, cellSample);
    float64 withinY = 0.5;
    if (cellSample > 0)
    {
        const uint32 index = cellSample - 1;
        const float64 samples = static_cast<float64>(detector.FootprintSamples);
        const uint32 sampleRow = index / detector.FootprintSamples;
        withinY = (static_cast<float64>(sampleRow) + 0.5) / samples;
    }
    const float64 column = static_cast<float64>(cellIndex % detector.Columns);
    const uint32 rowIndex = cellIndex / detector.Columns;
    const float64 row = static_cast<float64>(rowIndex);
    const float64 offsetXWorld =
        ((column + withinX) / static_cast<float64>(detector.Columns) - 0.5) * static_cast<float64>(detector.WidthWorld);
    const float64 offsetYWorld =
        ((row + withinY) / static_cast<float64>(detector.Rows) - 0.5) * static_cast<float64>(detector.HeightWorld);
    return ToDouble(detector.CenterWorld) + ToDouble(detector.AxisXWorld) * offsetXWorld +
           ToDouble(detector.AxisYWorld) * offsetYWorld;
}
VirtualDetectorFootprint GetVirtualDetectorCellFootprint(const VirtualDetector& detector, uint32 cellIndex) noexcept
{
    const float64 widthWorld = static_cast<float64>(detector.WidthWorld) / static_cast<float64>(detector.Columns);
    const float64 heightWorld = static_cast<float64>(detector.HeightWorld) / static_cast<float64>(detector.Rows);
    return
    {
        .CenterWorld = GetVirtualDetectorSamplePosition(detector, cellIndex, 0),
        .HalfAxisXWorld = ToDouble(detector.AxisXWorld) * (0.5 * widthWorld),
        .HalfAxisYWorld = ToDouble(detector.AxisYWorld) * (0.5 * heightWorld),
        .AreaWorld = widthWorld * heightWorld,
    };
}
VirtualDetectorWindowPosition GetVirtualDetectorWindowPosition(const VirtualDetector& detector,
                                                               math::Vector3d positionWorld) noexcept
{
    const math::Vector3d offsetWorld = positionWorld - ToDouble(detector.CenterWorld);
    return {math::Dot(offsetWorld, ToDouble(detector.AxisXWorld)) / static_cast<float64>(detector.WidthWorld) + 0.5,
            math::Dot(offsetWorld, ToDouble(detector.AxisYWorld)) / static_cast<float64>(detector.HeightWorld) + 0.5};
}
bool TryFindVirtualDetectorCell(const VirtualDetector& detector,
                                VirtualDetectorWindowPosition window,
                                uint32& outCellIndex) noexcept
{
    if ((window.X >= 0 && window.X < 1 && window.Y >= 0 && window.Y < 1) == false)
    {
        return false;
    }
    // A coordinate just below one can round up to the count.
    const uint32 column =
        math::Min(static_cast<uint32>(window.X * static_cast<float64>(detector.Columns)), detector.Columns - 1);
    const uint32 row =
        math::Min(static_cast<uint32>(window.Y * static_cast<float64>(detector.Rows)), detector.Rows - 1);
    outCellIndex = row * detector.Columns + column;
    return true;
}
bool TryIntersectVirtualDetectorPlane(const VirtualDetector& detector,
                                      math::Vector3d originWorld,
                                      math::Vector3d directionWorld,
                                      VirtualDetectorPlaneHit& outHit) noexcept
{
    const math::Vector3d normalWorld = math::Cross(ToDouble(detector.AxisXWorld), ToDouble(detector.AxisYWorld));
    const float64 facing = math::Dot(directionWorld, normalWorld);
    const float64 distanceWorld = math::Dot(ToDouble(detector.CenterWorld) - originWorld, normalWorld) / facing;
    if (facing == 0 || (distanceWorld >= 0) == false)
    {
        return false;
    }
    outHit.DistanceWorld = distanceWorld;
    outHit.Window = GetVirtualDetectorWindowPosition(detector, originWorld + directionWorld * distanceWorld);
    return true;
}
VirtualDetectorError ValidateDetectorMeasurement(const SceneShaderInputs& inputs, float32 graphWavelengthWorld) noexcept
{
    if (inputs.DetectorOrNull == nullptr || inputs.Lights.IsValid() == false)
    {
        return VirtualDetectorError::Identity;
    }
    const VirtualDetectorError error = ValidateVirtualDetector(*inputs.DetectorOrNull);
    if (error != VirtualDetectorError::None)
    {
        return error;
    }
    const float32 wavelengthWorld = inputs.DetectorOrNull->WavelengthWorld;
    if (graphWavelengthWorld != 0 && graphWavelengthWorld != wavelengthWorld)
    {
        return VirtualDetectorError::WavelengthConflict;
    }
    SceneShaderInputs lighting;
    lighting.Lights = inputs.Lights;
    const VirtualDetectorSource source = ResolveVirtualDetectorSource(lighting);
    if (source.Status == VirtualDetectorStatus::Measured)
    {
        for (const DirectLight& light : inputs.Lights)
        {
            if (light.SourceId == source.LightId && light.WavelengthWorld != 0 &&
                light.WavelengthWorld != wavelengthWorld)
            {
                return VirtualDetectorError::WavelengthConflict;
            }
        }
    }
    return VirtualDetectorError::None;
}
VirtualDetectorSource ResolveVirtualDetectorSource(const SceneShaderInputs& inputs) noexcept
{
    VirtualDetectorSource source;
    const DirectLight* selectedOrNull = nullptr;
    for (const DirectLight& light : inputs.Lights)
    {
        if ((light.Intensity > 0) == false || (light.Color.X <= 0 && light.Color.Y <= 0 && light.Color.Z <= 0) == true)
        {
            continue;
        }
        if (selectedOrNull != nullptr)
        {
            source.Status = VirtualDetectorStatus::SourceCount;
            return source;
        }
        selectedOrNull = &light;
    }
    if (selectedOrNull == nullptr)
    {
        return source;
    }
    const DirectLight& light = *selectedOrNull;
    if (light.Kind != LightKind::Point && light.Kind != LightKind::Directional)
    {
        source.Status = VirtualDetectorStatus::SourceKind;
        return source;
    }
    if (light.AngularRadiusRadians != 0 || light.CoherenceWidthMeters != 0)
    {
        source.Status = VirtualDetectorStatus::SourceExtent;
        return source;
    }
    source.IsPlaneWave = light.Kind == LightKind::Directional;
    source.PositionOrDirectionWorld = light.Position;
    if (source.IsPlaneWave == true &&
        math::TryNormalize(light.Direction, source.PositionOrDirectionWorld) != math::MathStatus::Success)
    {
        source = {};
        source.Status = VirtualDetectorStatus::SourceKind;
        return source;
    }
    source.LightId = light.SourceId;
    // The remaining limits belong to this estimator. The light stays resolved for a graph with an estimator of its own.
    if (inputs.Voxels.IsEmpty() == false)
    {
        source.Status = VirtualDetectorStatus::VoxelGeometry;
        return source;
    }
    if (inputs.Fields.IsEmpty() == false)
    {
        source.Status = VirtualDetectorStatus::FieldGeometry;
        return source;
    }
    usize edges = 0;
    for (const AnalyticSurface& surface : inputs.AnalyticSurfaces)
    {
        if (surface.Kind == AnalyticSurfaceKind::PlanarMask && surface.Mask.SegmentCount != 0)
        {
            // The built-in estimator models unbounded lines only. Custom graphs can still query visibility.
            source.Status = VirtualDetectorStatus::UnmodelledGeometry;
            return source;
        }
        edges += GetAnalyticEdgeCount(surface);
    }
    if (edges > MAX_VIRTUAL_DETECTOR_EDGES)
    {
        source.Status = VirtualDetectorStatus::EdgeCapacity;
        return source;
    }
    source.Status = VirtualDetectorStatus::Measured;
    return source;
}
Status MeasureVirtualDetector(const RenderGraphSceneDescription& scene,
                              usize byteBudget,
                              BorrowedView<VirtualDetectorCell> outCells) noexcept
{
    return MeasureVirtualDetectorPaths(scene, byteBudget, outCells, {});
}
namespace
{
Status MeasureCells(const RenderGraphSceneDescription& scene,
                    usize byteBudget,
                    BorrowedView<VirtualDetectorCell> outCells,
                    BorrowedView<DetectorPaths> outPaths,
                    uint32 edgeMask) noexcept
{
    if (outPaths.IsValid() == false || (outPaths.IsEmpty() == false && outPaths.GetSize() != outCells.GetSize()) ||
        scene.Inputs.DetectorOrNull == nullptr ||
        ValidateDetectorMeasurement(scene.Inputs) != VirtualDetectorError::None || outCells.IsValid() == false ||
        outCells.GetSize() != usize{scene.Inputs.DetectorOrNull->Columns} * scene.Inputs.DetectorOrNull->Rows)
    {
        return Status::InvalidDescription;
    }
    // The detector has no camera, so this freezes the scene and builds its hierarchy without preparing a view.
    core::UniquePtr<internal::ReferenceJob> job;
    Status status = internal::FreezeMaterialGraphRayScene(scene, {}, byteBudget, job);
    if (status == Status::Ready)
    {
        status = internal::BuildReferenceBvh(job->Scene);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    const DetectorScene frozen =
    {
        .MeshesOrNull = &job->Scene,
        .Surfaces = scene.Inputs.AnalyticSurfaces,
        .Detector = *scene.Inputs.DetectorOrNull,
        .Source = ResolveVirtualDetectorSource(scene.Inputs),
        .EdgeMask = edgeMask,
        .Fields = {},
    };
    for (usize index = 0; index < outCells.GetSize(); ++index)
    {
        DetectorPaths* pathsOrNull = outPaths.IsEmpty() == true ? nullptr : &outPaths[index];
        if (pathsOrNull != nullptr)
        {
            *pathsOrNull = {};
        }
        outCells[index] = MeasureCell(frozen, static_cast<uint32>(index), pathsOrNull);
    }
    return Status::Ready;
}
} // namespace
Status MeasureVirtualDetectorPaths(const RenderGraphSceneDescription& scene,
                                   usize byteBudget,
                                   BorrowedView<VirtualDetectorCell> outCells,
                                   BorrowedView<DetectorPaths> outPaths) noexcept
{
    return MeasureCells(scene, byteBudget, outCells, outPaths, ~uint32{0});
}
Status MeasureSelectedDetectorEdges(const RenderGraphSceneDescription& scene,
                                    usize byteBudget,
                                    uint32 edgeMask,
                                    BorrowedView<VirtualDetectorCell> outCells) noexcept
{
    return MeasureCells(scene, byteBudget, outCells, {}, edgeMask);
}
bool TryDecodeVirtualDetectorRecord(BorrowedView<const uint8> bytes, VirtualDetectorRecord& outRecord) noexcept
{
    if (bytes.IsValid() == false || bytes.GetSize() != LUDUS_DETECTOR_CELL_BYTES)
    {
        return false;
    }
    // Float offsets of the record's three uint4 words (virtual_detector_layout.h).
    constexpr usize LANES = 4;
    constexpr usize POWER_LANE = 2;
    constexpr usize HEADER_LANE = 3;
    constexpr usize POSITION = LANES;
    constexpr usize DIFFRACTED = 2 * LANES;
    const uint32 header = ReadWord(bytes, HEADER_LANE);
    const uint32 status = (header >> LUDUS_DETECTOR_HEADER_STATUS_SHIFT) & LUDUS_DETECTOR_HEADER_STATUS_MASK;
    if (header == 0)
    {
        outRecord = {};
        return true;
    }
    if ((header & LUDUS_DETECTOR_HEADER_REVISION_MASK) != LUDUS_DETECTOR_RECORD_REVISION ||
        status >= LUDUS_DETECTOR_STATUS_COUNT)
    {
        return false;
    }
    VirtualDetectorRecord record;
    record.Response = (header & LUDUS_DETECTOR_HEADER_LINEAR_X_V1) != 0 ? VirtualDetectorResponse::LinearXV1
                                                                        : VirtualDetectorResponse::UniformV1;
    record.Cell.Status = static_cast<VirtualDetectorStatus>(status);
    record.Cell.Field = {ReadFloat(bytes, 0), ReadFloat(bytes, 1)};
    record.Cell.RelativePower = ReadFloat(bytes, POWER_LANE);
    record.Cell.PositionWorld = {ReadFloat(bytes, POSITION),
                                 ReadFloat(bytes, POSITION + 1),
                                 ReadFloat(bytes, POSITION + 2)};
    record.Cell.DiffractedField = {ReadFloat(bytes, DIFFRACTED), ReadFloat(bytes, DIFFRACTED + 1)};
    record.Cell.IsDirectVisible = (header & LUDUS_DETECTOR_HEADER_DIRECT) != 0;
    record.Cell.HasOmittedEdges = (header & LUDUS_DETECTOR_HEADER_OMITTED) != 0;
    record.Cell.HasBlockedPath = (header & LUDUS_DETECTOR_HEADER_BLOCKED) != 0;
    const uint32 extent = ReadWord(bytes, POSITION + HEADER_LANE);
    record.Columns = extent & LUDUS_DETECTOR_EXTENT_MASK;
    record.Rows = extent >> LUDUS_DETECTOR_EXTENT_ROWS_SHIFT;
    record.SourceGeneration = uint64{ReadWord(bytes, DIFFRACTED + 2)} |
                              (uint64{ReadWord(bytes, DIFFRACTED + HEADER_LANE)} << IDENTITY_HIGH_SHIFT);
    outRecord = record;
    return true;
}
const char* DescribeVirtualDetectorStatus(VirtualDetectorStatus status) noexcept
{
    switch (status)
    {
        case VirtualDetectorStatus::Unwritten:
            return "No pass wrote this cell. Render a graph that measures the detector.";
        case VirtualDetectorStatus::Measured:
            return "Measured.";
        case VirtualDetectorStatus::SourceCount:
            return "The detector measures one coherent source. Keep exactly one light with a positive intensity.";
        case VirtualDetectorStatus::SourceKind:
            return "The light is not a point or directional light. Change its kind.";
        case VirtualDetectorStatus::SourceExtent:
            return "The light is partially coherent. Set its angular radius and coherence width to zero.";
        case VirtualDetectorStatus::EdgeCapacity:
            return "The scene's half-planes and planar masks have more than four edges. Remove or disable one.";
        case VirtualDetectorStatus::VoxelGeometry:
            return "The detector does not test voxel grids. Remove them from the measured scene.";
        case VirtualDetectorStatus::FieldGeometry:
            return "The detector does not test distance fields. Remove them from the measured scene.";
        case VirtualDetectorStatus::UnmodelledGeometry:
            return "A mesh, sphere or plane without a diffraction model blocks a path. Move it out of the paths, or "
                   "let "
                   "unmodelled geometry block them.";
        case VirtualDetectorStatus::MultipleDiffraction:
            return "Another half-plane or planar mask blocks an edge's path, so the field needs two edges in a row. "
                   "Move them apart or measure one at a time.";
        case VirtualDetectorStatus::EdgePlane:
            return "The light or this sample lies in the plane of a half-plane or planar mask. Move it off that plane.";
        case VirtualDetectorStatus::NearEdge:
            return "The point light or this sample is too few wavelengths from an edge. Move it away or shorten the "
                   "wavelength.";
        case VirtualDetectorStatus::PhasePrecision:
            return "GPU precision cannot resolve this phase. Use the CPU reference, a longer wavelength or a smaller "
                   "angle from the shadow boundary.";
        case VirtualDetectorStatus::QueryFailure:
            return "A visibility query failed. Read the graph's failure report.";
    }
    return "Unknown detector status. Rebuild the graph with this SDK.";
}
const char* DescribeVirtualDetectorError(VirtualDetectorError error) noexcept
{
    switch (error)
    {
        case VirtualDetectorError::None:
            return "The detector is valid.";
        case VirtualDetectorError::Identity:
            return "The detector has no source identity.";
        case VirtualDetectorError::Frame:
            return "The detector's axes must be perpendicular unit vectors and its centre within 1,000 km of the "
                   "origin.";
        case VirtualDetectorError::Window:
            return "The detector's width and height must be positive and at most 1,000 km.";
        case VirtualDetectorError::Cells:
            return "The detector needs at least one cell and at most 16,384. Lower its columns or rows.";
        case VirtualDetectorError::Footprint:
            return "The detector's footprint takes one to four samples per axis.";
        case VirtualDetectorError::Samples:
            return "The detector needs more than 65,536 samples. Lower its columns, rows or footprint samples.";
        case VirtualDetectorError::WavelengthConflict:
            return "Match the Light, Virtual Detector and graph wavelengths in metres before measuring.";
        case VirtualDetectorError::Response:
            return "Choose the uniform v1 or linear X v1 detector response.";
        case VirtualDetectorError::Wavelength:
            return "The detector's wavelength must be positive.";
    }
    return "Unknown detector error.";
}
} // namespace ludus::graphics::renderer
namespace ludus::graphics::renderer::internal
{
VirtualDetectorWords PackVirtualDetector(const VirtualDetector& detector, const VirtualDetectorSource& source) noexcept
{
    const math::Vector3 center = detector.CenterWorld;
    const math::Vector3 axisX = detector.AxisXWorld;
    const math::Vector3 axisY = detector.AxisYWorld;
    const math::Vector3 light = source.PositionOrDirectionWorld;
    uint32 options = 0;
    options |= detector.Geometry == VirtualDetectorGeometry::BlockOnly ? LUDUS_DETECTOR_OPTION_BLOCK_ONLY : 0U;
    options |= detector.Response == VirtualDetectorResponse::LinearXV1 ? LUDUS_DETECTOR_OPTION_LINEAR_X_V1 : 0U;
    options |= source.IsPlaneWave == true ? LUDUS_DETECTOR_OPTION_PLANE_WAVE : 0U;
    if (source.Status != VirtualDetectorStatus::Measured)
    {
        options |= static_cast<uint32>(source.Status) << LUDUS_DETECTOR_OPTION_STATUS_SHIFT;
    }
    VirtualDetectorWords words{};
    words[0] = {center.X, center.Y, center.Z, detector.WavelengthWorld};
    words[LUDUS_DETECTOR_AXIS_X_WORD] = {axisX.X, axisX.Y, axisX.Z, detector.WidthWorld};
    words[LUDUS_DETECTOR_AXIS_Y_WORD] = {axisY.X, axisY.Y, axisY.Z, detector.HeightWorld};
    words[LUDUS_DETECTOR_GRID_WORD] = {PackWord(detector.Columns),
                                       PackWord(detector.Rows),
                                       PackWord(detector.FootprintSamples),
                                       PackWord(options)};
    words[LUDUS_DETECTOR_IDENTITY_WORD] = {PackWord(static_cast<uint32>(detector.SourceId)),
                                           PackWord(static_cast<uint32>(detector.SourceId >> IDENTITY_HIGH_SHIFT)),
                                           PackWord(static_cast<uint32>(source.LightId)),
                                           PackWord(static_cast<uint32>(source.LightId >> IDENTITY_HIGH_SHIFT))};
    words[LUDUS_DETECTOR_SOURCE_WORD] = {light.X, light.Y, light.Z, 0};
    return words;
}
UtdEdge MakeScreenEdge(const AnalyticEdge& edge) noexcept
{
    UtdEdge result;
    result.BeginWorld = edge.PointWorld;
    result.EndWorld = edge.PointWorld + edge.TangentWorld;
    result.FaceDirectionsWorld[0] = edge.OpaqueSideWorld;
    result.FaceCount = 1;
    result.IsUnbounded = true;
    return result;
}
} // namespace ludus::graphics::renderer::internal
