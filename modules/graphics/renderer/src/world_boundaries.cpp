#include <ludus/graphics/renderer/world_boundaries.hpp>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <ludus/content/identity_records/world_query.h>
#include <ludus/content/scene_format/planar_mask.h>
#include <ludus/graphics/renderer/planar_screen.hpp>

#include "internal/world_contours.hpp"

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace format = content::scene_format;
namespace world_data = runtime::world_data;

namespace
{
using content::Digest;
using geometry::GeometryStatus;
using geometry::PlanarSide;
using runtime::render_script_staging::HostType;
using runtime::render_script_staging::HostValue;
using world_data::WorldDataStatus;
using world_data::WorldElementField;
using world_data::WorldElementFieldKind;

constexpr usize VECTOR_LANES = 3;
constexpr usize SURFACE_LANES = 2;
constexpr usize BOUNDARY_LANES = 3 * VECTOR_LANES + 1 + SURFACE_LANES + 1;
constexpr uint32 WORD_BITS = 32;
[[nodiscard]] constexpr BorrowedView<const char> MakeView(std::string_view text) noexcept
{
    return {text.data(), text.size()};
}

constexpr usize BOUNDARY_FIELD_COUNT = 6;
constexpr StaticArray<WorldElementField, BOUNDARY_FIELD_COUNT> BOUNDARY_FIELDS{{
    {
        .Input = {MakeView(BOUNDARY_ORIGIN_FIELD), HostType::Float32, VECTOR_LANES, "m", "Local"},
        .Kind = WorldElementFieldKind::Point,
    },
    {
        .Input = {MakeView(BOUNDARY_DIRECTION_FIELD), HostType::Float32, VECTOR_LANES, {}, "Local"},
        .Kind = WorldElementFieldKind::Direction,
    },
    {
        .Input = {MakeView(BOUNDARY_COVERED_DIRECTION_FIELD), HostType::Float32, VECTOR_LANES, {}, "Local"},
        .Kind = WorldElementFieldKind::Direction,
    },
    { .Input = {MakeView(BOUNDARY_DOMAIN_FIELD), HostType::UInt32, 1} },
    { .Input = {MakeView(BOUNDARY_SURFACE_FIELD), HostType::UInt32, SURFACE_LANES} },
    { .Input = {MakeView(BOUNDARY_INDEX_FIELD), HostType::UInt32, 1} },
}};

using contour::DigestKind;
using contour::WordHasher;

[[nodiscard]] bool IsDigestLess(const Digest& left, const Digest& right) noexcept
{
    for (usize i = 0; i < sizeof(left.Data); ++i)
    {
        if (left.Data[i] != right.Data[i])
        {
            return left.Data[i] < right.Data[i];
        }
    }
    return false;
}

[[nodiscard]] Digest ComputeRevision(const WorldScreen& screen) noexcept
{
    WordHasher hasher(DigestKind::Revision);
    hasher.Add(static_cast<uint64>(screen.Kind));
    hasher.Add(screen.SourceId);
    if (screen.Kind == WorldScreenKind::HalfPlane)
    {
        hasher.Add(uint64{screen.IsCoveredSideFlipped == true ? 1U : 0U});
    }
    else if (screen.Kind == WorldScreenKind::PlanarMask)
    {
        hasher.Add(uint64{screen.Mask.OpeningCount});
        hasher.Add(uint64{screen.Mask.Flags});
        for (const PlanarMaskOpening& opening : screen.Mask.Openings)
        {
            hasher.Add(static_cast<float64>(opening.BeginLocal));
            hasher.Add(static_cast<float64>(opening.EndLocal));
        }
    }
    else if (screen.Kind == WorldScreenKind::Construction || screen.Kind == WorldScreenKind::Contours)
    {
        hasher.Add(uint64{screen.Root});
        hasher.Add(uint64{screen.IsStrictSlitScreen == true ? 1U : 0U});
        hasher.Add(uint64{screen.MaxInstances});
        hasher.Add(uint64{screen.MaxBytes});
        hasher.Add(uint64{screen.IntervalSourceIds.GetSize()});
        for (const uint64 id : screen.IntervalSourceIds)
        {
            hasher.Add(id);
        }
        for (const geometry::PlanarNode& node : screen.Nodes)
        {
            hasher.Add(node.Id);
            hasher.Add(static_cast<uint64>(node.Operation));
            hasher.Add(uint64{node.First});
            hasher.Add(uint64{node.Second});
            hasher.Add(node.CentreU);
            hasher.Add(node.Width);
            hasher.Add(static_cast<uint64>(node.Side));
            hasher.Add(uint64{node.Count});
            hasher.Add(node.Pitch);
            hasher.Add(uint64{node.IsCentred == true ? 1U : 0U});
            hasher.Add(node.RotationRadians);
            hasher.Add(uint64{node.IsEnabled == true ? 1U : 0U});
            hasher.Add(node.CentreV);
            hasher.Add(node.Height);
        }
    }
    return hasher.Finish();
}

[[nodiscard]] bool IsArray(const WorldScreen& screen, uint64 id) noexcept
{
    for (const geometry::PlanarNode& node : screen.Nodes)
    {
        if (node.Id == id)
        {
            return node.Operation == geometry::PlanarOperation::LinearArray;
        }
    }
    return false;
}

/// Append one generating side with its enclosing copies. Copies fix the offset of a leaf, so two sides with equal keys
/// always lie on the same line.
[[nodiscard]] bool TryAddSource(const WorldScreen& screen,
                                const geometry::PlanarRegion& region,
                                const geometry::PlanarSource& source,
                                EvaluatedWorldScreen& inoutEvaluation) noexcept
{
    const geometry::PlanarInstance& leaf = region.Instances[source.Instance];
    WorldBoundarySource added;
    added.OperandId = leaf.Id;
    added.Side = source.Side;
    added.FirstCopy = inoutEvaluation.Copies.GetSize();
    WordHasher hasher(DigestKind::OperandSide);
    hasher.Add(leaf.Id);
    hasher.Add(static_cast<uint64>(source.Side));
    for (usize index = source.Instance; index != 0;)
    {
        const geometry::PlanarInstance& instance = region.Instances[index];
        const uint64 parentId = region.Instances[instance.Parent].Id;
        if (IsArray(screen, parentId) == true)
        {
            hasher.Add(parentId);
            hasher.Add(uint64{instance.Copy});
            if (inoutEvaluation.Copies.TryAdd({ .ArrayId = parentId, .Copy = instance.Copy }) == false)
            {
                return false;
            }
        }
        index = instance.Parent;
    }
    added.Key = hasher.Finish();
    added.CopyCount = inoutEvaluation.Copies.GetSize() - added.FirstCopy;
    return inoutEvaluation.Sources.TryAdd(added);
}

/// Combine the generating sides from FirstSource on. A single side keeps its own key.
[[nodiscard]] bool TryCombineKeys(EvaluatedWorldScreen& inoutEvaluation, WorldBoundary& inoutBoundary) noexcept
{
    Array<Digest> keys;
    for (usize i = inoutBoundary.FirstSource; i < inoutEvaluation.Sources.GetSize(); ++i)
    {
        if (keys.TryAdd(inoutEvaluation.Sources[i].Key) == false)
        {
            return false;
        }
    }
    Sort(keys.GetData(), keys.GetSize(), IsDigestLess);
    // An operand that the expression uses twice generates the same side twice.
    WordHasher hasher(DigestKind::Combined);
    usize uniqueCount = 0;
    for (usize i = 0; i < keys.GetSize(); ++i)
    {
        if (i == 0 || (keys[i] == keys[i - 1]) == false)
        {
            hasher.Add(keys[i]);
            ++uniqueCount;
        }
    }
    inoutBoundary.Key = uniqueCount == 1 ? keys[0] : hasher.Finish();
    inoutBoundary.SourceCount = keys.GetSize();
    return true;
}

/// Append the lines of one mask with their provenance.
/// @param inoutLine Next boundary of the region, in the order of the masks.
[[nodiscard]] bool TryAddBoundaries(const WorldScreen& screen,
                                    const geometry::PlanarRegion& region,
                                    const PlanarMask& mask,
                                    uint64 sourceId,
                                    usize& inoutLine,
                                    EvaluatedWorldScreen& inoutEvaluation) noexcept
{
    const format::PlanarMaskBoundaries packed = format::GetPlanarMaskBoundaries(mask);
    LUDUS_ASSERT(inoutLine + packed.Count <= region.Boundaries.GetSize());
    for (uint32 index = 0; index < packed.Count; ++index)
    {
        const geometry::PlanarBoundary& line = region.Boundaries[inoutLine];
        ++inoutLine;
        WorldBoundary boundary;
        boundary.SourceId = sourceId;
        boundary.BoundaryId = index + (packed.IsOpenBelow == true ? 1U : 0U);
        boundary.BoundaryLocal = packed.ValuesLocal[index];
        boundary.IsOpaqueAbove = line.OccupiedSide == PlanarSide::Positive;
        boundary.FirstSource = inoutEvaluation.Sources.GetSize();
        bool hasMemory = true;
        for (usize i = 0; hasMemory == true && i < line.SourceCount; ++i)
        {
            hasMemory = TryAddSource(screen, region, region.Sources[line.FirstSource + i], inoutEvaluation);
        }
        if (hasMemory == false || TryCombineKeys(inoutEvaluation, boundary) == false ||
            inoutEvaluation.Boundaries.TryAdd(boundary) == false)
        {
            return false;
        }
    }
    return true;
}

/// Give every opaque interval a mask of its own.
[[nodiscard]] GeometryStatus SplitIntervals(const WorldScreen& screen,
                                            const geometry::PlanarRegion& region,
                                            EvaluatedWorldScreen& outEvaluation,
                                            geometry::GeometryDiagnostic& outDiagnostic) noexcept
{
    const usize count = region.Intervals.GetSize();
    if (count > screen.IntervalSourceIds.GetSize() || count > MAX_ANALYTIC_SURFACES)
    {
        const usize limit = math::Min(screen.IntervalSourceIds.GetSize(), usize{MAX_ANALYTIC_SURFACES});
        outDiagnostic =
        {
            .Code = GeometryStatus::CapacityExceeded,
            .SourceElement = screen.Root,
            .Property = "Intervals",
            .RangeStart = static_cast<float64>(count),
            .RangeEnd = static_cast<float64>(limit),
        };
        return outDiagnostic.Code;
    }
    for (const geometry::PlanarInterval& interval : region.Intervals)
    {
        const PlanarMask mask = MakePlanarIntervalMask(interval);
        if (format::FindPlanarMaskProblem(mask).Error != PlanarMaskError::None)
        {
            outDiagnostic =
            {
                .Code = GeometryStatus::OutOfRange,
                .SourceElement = screen.Root,
                .Property = "Coordinate",
                .RangeStart = interval.Lower.U,
                .RangeEnd = interval.Upper.U,
            };
            return outDiagnostic.Code;
        }
        if (outEvaluation.IntervalMasks.TryAdd(mask) == false)
        {
            return GeometryStatus::OutOfMemory;
        }
    }
    return GeometryStatus::Success;
}

[[nodiscard]] GeometryStatus EvaluateConstruction(const WorldScreen& screen,
                                                  EvaluatedWorldScreen& outEvaluation,
                                                  geometry::GeometryDiagnostic& outDiagnostic) noexcept
{
    geometry::PlanarRegion region;
    geometry::PlanarConstruction construction =
    {
        .Nodes = {screen.Nodes.GetData(), screen.Nodes.GetSize()},
        .Root = screen.Root,
        .MaxInstances = screen.MaxInstances,
        .MaxBytes = screen.MaxBytes,
        .IsStrictSlitScreen = screen.IsStrictSlitScreen,
    };
    GeometryStatus status = TryEvaluatePlanarScreen(construction, outEvaluation.Mask, region, &outDiagnostic);
    if (status == GeometryStatus::CapacityExceeded && screen.IntervalSourceIds.IsEmpty() == false)
    {
        // One mask cannot hold the openings. Any other exceeded budget fails here again.
        outDiagnostic = {};
        construction.ShouldCheckFloat32 = true;
        status = geometry::TryEvaluatePlanarRegion(construction, region, &outDiagnostic);
        if (status == GeometryStatus::Success)
        {
            status = SplitIntervals(screen, region, outEvaluation, outDiagnostic);
        }
    }
    if (status != GeometryStatus::Success)
    {
        return status;
    }
    if (region.Boundaries.IsEmpty() == true)
    {
        outEvaluation.Coverage =
            region.Intervals.IsEmpty() == true ? WorldScreenCoverage::Empty : WorldScreenCoverage::Full;
        return GeometryStatus::Success;
    }
    usize line = 0;
    bool hasMemory = true;
    if (outEvaluation.IntervalMasks.IsEmpty() == true)
    {
        hasMemory = TryAddBoundaries(screen, region, outEvaluation.Mask, screen.SourceId, line, outEvaluation);
    }
    for (usize i = 0; hasMemory == true && i < outEvaluation.IntervalMasks.GetSize(); ++i)
    {
        const PlanarMask mask = outEvaluation.IntervalMasks[i];
        hasMemory = TryAddBoundaries(screen, region, mask, screen.IntervalSourceIds[i], line, outEvaluation);
    }
    if (hasMemory == false)
    {
        return GeometryStatus::OutOfMemory;
    }
    LUDUS_ASSERT(line == region.Boundaries.GetSize());
    outEvaluation.Coverage = WorldScreenCoverage::Partial;
    return GeometryStatus::Success;
}

[[nodiscard]] GeometryStatus
EvaluateMask(const PlanarMask& mask, uint64 sourceId, EvaluatedWorldScreen& outEvaluation) noexcept
{
    const format::PlanarMaskBoundaries packed = format::GetPlanarMaskBoundaries(mask);
    for (uint32 index = 0; index < packed.Count; ++index)
    {
        WorldBoundary boundary;
        boundary.SourceId = sourceId;
        boundary.BoundaryId = index + (packed.IsOpenBelow == true ? 1U : 0U);
        boundary.BoundaryLocal = packed.ValuesLocal[index];
        boundary.IsOpaqueAbove = boundary.BoundaryId % format::PLANAR_MASK_OPENING_ENDS != 0;
        WordHasher hasher(DigestKind::MaskEdge);
        hasher.Add(uint64{boundary.BoundaryId});
        boundary.Key = hasher.Finish();
        if (outEvaluation.Boundaries.TryAdd(boundary) == false)
        {
            return GeometryStatus::OutOfMemory;
        }
    }
    outEvaluation.Mask = mask;
    outEvaluation.Coverage = WorldScreenCoverage::Partial;
    return packed.Count == 0 ? GeometryStatus::InvalidArgument : GeometryStatus::Success;
}

[[nodiscard]] WorldDataStatus ConvertStatus(GeometryStatus status) noexcept
{
    switch (status)
    {
        case GeometryStatus::Success:
            return WorldDataStatus::Ready;
        case GeometryStatus::UnsupportedRepresentation:
            return WorldDataStatus::Unsupported;
        case GeometryStatus::BudgetExceeded:
        case GeometryStatus::CapacityExceeded:
            return WorldDataStatus::Limit;
        case GeometryStatus::OutOfMemory:
            return WorldDataStatus::OutOfMemory;
        default:
            return WorldDataStatus::InvalidValue;
    }
}

/// Write every lane in BOUNDARY_FIELDS order.
[[nodiscard]] bool TryWriteBoundary(const WorldBoundary& boundary,
                                    const math::Affine3& screenToEntity,
                                    bool isCoveredSideFlipped,
                                    world_data::WorldElementWriter& inoutWriter) noexcept
{
    StaticArray<HostValue, BOUNDARY_LANES> lanes{};
    usize next = 0;
    const auto addVector = [&lanes, &next](math::Vector3 value) noexcept {
        lanes[next++] = { .Type = HostType::Float32, .Number = static_cast<float64>(value.X) };
        lanes[next++] = { .Type = HostType::Float32, .Number = static_cast<float64>(value.Y) };
        lanes[next++] = { .Type = HostType::Float32, .Number = static_cast<float64>(value.Z) };
    };
    const auto addWord = [&lanes, &next](uint32 word) noexcept {
        lanes[next++] = { .Type = HostType::UInt32, .Number = static_cast<float64>(word) };
    };
    const bool isCoveredAbove = boundary.IsOpaqueAbove != isCoveredSideFlipped;
    addVector(math::TransformPoint(screenToEntity, {boundary.BoundaryLocal, 0, 0}));
    addVector(math::TransformVector(screenToEntity, {0, 1, 0}));
    addVector(math::TransformVector(screenToEntity, {isCoveredAbove == true ? 1.0F : -1.0F, 0, 0}));
    addWord(static_cast<uint32>(WorldBoundaryDomain::InfiniteLine));
    addWord(static_cast<uint32>(boundary.SourceId));
    addWord(static_cast<uint32>(boundary.SourceId >> WORD_BITS));
    addWord(boundary.BoundaryId);
    return inoutWriter.TryAdd(boundary.Key, {lanes.GetData(), lanes.GetSize()});
}

/// Whether several distinct sides share a boundary.
[[nodiscard]] bool IsCombined(const EvaluatedWorldScreen& evaluation, const WorldBoundary& boundary) noexcept
{
    return boundary.SourceCount != 0 && (evaluation.Sources[boundary.FirstSource].Key == boundary.Key) == false;
}
} // namespace

GeometryStatus TryEvaluateWorldScreen(const WorldScreen& screen,
                                      EvaluatedWorldScreen& outEvaluation,
                                      geometry::GeometryDiagnostic* diagnosticOrNull) noexcept
{
    EvaluatedWorldScreen evaluation;
    GeometryStatus status = GeometryStatus::UnsupportedRepresentation;
    const char* property = "Kind";
    switch (screen.Kind)
    {
        case WorldScreenKind::Unsupported:
            break;
        case WorldScreenKind::Absent:
            status = GeometryStatus::Success;
            break;
        case WorldScreenKind::Plane:
            evaluation.Coverage = WorldScreenCoverage::Full;
            status = GeometryStatus::Success;
            break;
        case WorldScreenKind::HalfPlane: {
            WorldBoundary edge;
            edge.Key = WordHasher(DigestKind::HalfPlaneEdge).Finish();
            // A half-plane's only opening is x < 0, and this is its upper end.
            edge.SourceId = screen.SourceId;
            edge.BoundaryId = 1;
            edge.IsOpaqueAbove = true;
            status = evaluation.Boundaries.TryAdd(edge) == true ? GeometryStatus::Success : GeometryStatus::OutOfMemory;
            property = "Memory";
            evaluation.Coverage = WorldScreenCoverage::Partial;
            break;
        }
        case WorldScreenKind::PlanarMask:
            status = EvaluateMask(screen.Mask, screen.SourceId, evaluation);
            property = "Openings";
            break;
        case WorldScreenKind::Contours:
        case WorldScreenKind::Construction: {
            geometry::GeometryDiagnostic diagnostic;
            status = screen.Kind == WorldScreenKind::Contours ? contour::Evaluate(screen, evaluation, diagnostic)
                                                              : EvaluateConstruction(screen, evaluation, diagnostic);
            if (status != GeometryStatus::Success && diagnostic.Code == status)
            {
                if (diagnosticOrNull != nullptr)
                {
                    *diagnosticOrNull = diagnostic;
                }
                return status;
            }
            property = "Memory";
            break;
        }
    }
    if (status != GeometryStatus::Success)
    {
        if (diagnosticOrNull != nullptr)
        {
            *diagnosticOrNull = { .Code = status, .Property = property };
        }
        return status;
    }
    outEvaluation = Move(evaluation);
    return GeometryStatus::Success;
}

bool TryMakeWorldScreenSurface(const WorldScreen& screen,
                               const EvaluatedWorldScreen& evaluation,
                               const math::Affine3& entityToWorld,
                               AnalyticSurface& outSurface,
                               usize index) noexcept
{
    if (index >= evaluation.GetSurfaceCount())
    {
        return false;
    }
    AnalyticSurface surface;
    surface.SourceId = screen.SourceId;
    surface.ShapeToWorld = math::Compose(entityToWorld, screen.ScreenToEntity);
    if (evaluation.Coverage == WorldScreenCoverage::Full)
    {
        surface.Kind = AnalyticSurfaceKind::Plane;
    }
    else if (screen.Kind == WorldScreenKind::HalfPlane)
    {
        surface.Kind = AnalyticSurfaceKind::HalfPlane;
        if (screen.IsCoveredSideFlipped == true)
        {
            surface.ShapeToWorld.Columns[0] = surface.ShapeToWorld.Columns[0] * -1.0F;
        }
    }
    else
    {
        surface.Kind = AnalyticSurfaceKind::PlanarMask;
        surface.Mask = evaluation.Mask;
        if (evaluation.IntervalMasks.IsEmpty() == false)
        {
            surface.SourceId = screen.IntervalSourceIds[index];
            surface.Mask = evaluation.IntervalMasks[index];
        }
    }
    if (IsAnalyticSurfaceValid(surface) == false)
    {
        return false;
    }
    outSurface = surface;
    return true;
}

WorldBoundaryProvider::WorldBoundaryProvider(WorldScreenSource& inoutSource,
                                             BorrowedView<const std::string_view> components,
                                             WorldBoundaryDomain domain) noexcept
    : mSource(inoutSource), mIsFinite(domain == WorldBoundaryDomain::FiniteSegment)
{
    const usize count = components.GetSize() < world_data::MAX_ELEMENT_COMPONENTS ? components.GetSize()
                                                                                  : world_data::MAX_ELEMENT_COMPONENTS;
    if (mIsFinite == true)
    {
        mOperations = contour::MakeOperations({components.GetDataOrNull(), count});
        return;
    }
    mOperations[0] =
    {
        .Id = ENUMERATE_BOUNDARIES_OPERATION,
        .InputDomain = EVALUATED_GEOMETRY_DOMAIN,
        .ElementType = BOUNDARY_ELEMENT,
        .Fields = BOUNDARY_FIELDS,
        .Components = {components.GetDataOrNull(), count},
        .MaxElements = MAX_WORLD_SCREEN_BOUNDARIES,
        .CanProveCoverage = true,
    };
}

BorrowedView<const world_data::WorldElementOperation> WorldBoundaryProvider::GetOperations() const noexcept
{
    return {mOperations.GetData(), mIsFinite == true ? mOperations.GetSize() : 1};
}

usize WorldBoundaryProvider::findEntry(std::string_view entity) const noexcept
{
    usize index = 0;
    while (index < mEntries.GetSize() && mEntries[index].Entity.View() != entity)
    {
        ++index;
    }
    return index;
}

WorldDataStatus WorldBoundaryProvider::Inspect(usize operation,
                                               std::string_view entity,
                                               world_data::WorldElementInspection& outInspection) noexcept
{
    if (operation >= GetOperations().GetSize())
    {
        return WorldDataStatus::Unsupported;
    }
    WorldScreen screen;
    WorldDataStatus status = mSource.ReadScreen(entity, screen);
    if (status != WorldDataStatus::Ready)
    {
        Forget(entity);
        return status;
    }
    if (screen.Kind != WorldScreenKind::Absent && screen.Kind != WorldScreenKind::Plane &&
        (screen.Kind == WorldScreenKind::Contours) != mIsFinite)
    {
        Forget(entity);
        return WorldDataStatus::Unsupported;
    }
    const Digest revision = ComputeRevision(screen);
    usize index = findEntry(entity);
    if (index == mEntries.GetSize() || (mEntries[index].Revision == revision) == false)
    {
        Entry entry;
        status = ConvertStatus(TryEvaluateWorldScreen(screen, entry.Evaluation));
        ++mGeneration;
        if (status == WorldDataStatus::Ready && entry.Entity.Set(entity) == false)
        {
            status = WorldDataStatus::Limit;
        }
        if (status != WorldDataStatus::Ready)
        {
            Forget(entity);
            return status;
        }
        entry.Revision = revision;
        entry.Generation = mGeneration;
        entry.SourceId = screen.SourceId;
        entry.IsCoveredSideFlipped = screen.Kind == WorldScreenKind::HalfPlane && screen.IsCoveredSideFlipped == true;
        if (index != mEntries.GetSize())
        {
            mEntries[index] = Move(entry);
        }
        else if (mEntries.TryAdd(Move(entry)) == false)
        {
            return WorldDataStatus::OutOfMemory;
        }
    }
    Entry& current = mEntries[index];
    current.ScreenToEntity = screen.ScreenToEntity;
    WordHasher hasher(DigestKind::Placement);
    hasher.Add(revision);
    for (const math::Vector3 column : screen.ScreenToEntity.Columns)
    {
        hasher.Add(column);
    }
    hasher.Add(screen.ScreenToEntity.Translation);
    current.PlacementRevision = hasher.Finish();
    outInspection.Revision = current.PlacementRevision;
    outInspection.MaxElements = current.Evaluation.Boundaries.GetSize();
    for (const WorldContourElement& element : current.Evaluation.Elements)
    {
        if (element.Kind == static_cast<WorldContourKind>(operation))
        {
            ++outInspection.MaxElements;
        }
    }
    return WorldDataStatus::Ready;
}

WorldDataStatus WorldBoundaryProvider::Extract(usize operation,
                                               std::string_view entity,
                                               world_data::WorldElementWriter& inoutWriter) noexcept
{
    if (operation >= GetOperations().GetSize())
    {
        return WorldDataStatus::Unsupported;
    }
    const usize index = findEntry(entity);
    if (index == mEntries.GetSize())
    {
        return WorldDataStatus::Unresolved;
    }
    const Entry& entry = mEntries[index];
    if (mIsFinite == true)
    {
        contour::WriteElements(entry.Evaluation,
                               static_cast<WorldContourKind>(operation),
                               entry.ScreenToEntity,
                               inoutWriter);
        return WorldDataStatus::Ready;
    }
    for (const WorldBoundary& boundary : entry.Evaluation.Boundaries)
    {
        bool isAccepted = TryWriteBoundary(boundary, entry.ScreenToEntity, entry.IsCoveredSideFlipped, inoutWriter);
        const usize mergedCount = IsCombined(entry.Evaluation, boundary) == true ? boundary.SourceCount : 0;
        for (usize i = 0; isAccepted == true && i < mergedCount; ++i)
        {
            isAccepted = inoutWriter.TryAddMerged(entry.Evaluation.Sources[boundary.FirstSource + i].Key);
        }
        if (isAccepted == false)
        {
            // The writer keeps the reason of its refusal.
            return WorldDataStatus::Ready;
        }
    }
    return WorldDataStatus::Ready;
}

const EvaluatedWorldScreen* WorldBoundaryProvider::GetEvaluationOrNull(std::string_view entity) const noexcept
{
    const usize index = findEntry(entity);
    return index == mEntries.GetSize() ? nullptr : &mEntries[index].Evaluation;
}

WorldBoundaryLookup WorldBoundaryProvider::FindBoundary(const world_data::WorldElementId& id,
                                                        WorldBoundaryOwner& outOwner) const noexcept
{
    const usize index = findEntry(id.Entity);
    if (index == mEntries.GetSize())
    {
        return WorldBoundaryLookup::Lost;
    }
    const Entry& entry = mEntries[index];
    for (const WorldContourElement& element : entry.Evaluation.Elements)
    {
        if (element.Key == id.Key)
        {
            outOwner =
            {
                .Entity = entry.Entity,
                .Key = element.Key,
                .Generation = entry.Generation,
                .SourceId = entry.SourceId,
                .BoundaryId = static_cast<uint32>(element.Index),
                .Kind = element.Kind,
                .Boundary = element.Index,
            };
            return WorldBoundaryLookup::Found;
        }
    }
    for (usize i = 0; i < entry.Evaluation.Boundaries.GetSize(); ++i)
    {
        const WorldBoundary& boundary = entry.Evaluation.Boundaries[i];
        if (boundary.Key == id.Key)
        {
            outOwner =
            {
                .Entity = entry.Entity,
                .Key = boundary.Key,
                .Generation = entry.Generation,
                .SourceId = boundary.SourceId,
                .BoundaryId = boundary.BoundaryId,
                .Boundary = i,
            };
            return WorldBoundaryLookup::Found;
        }
        for (usize source = 0; source < boundary.SourceCount; ++source)
        {
            if (entry.Evaluation.Sources[boundary.FirstSource + source].Key == id.Key)
            {
                return WorldBoundaryLookup::Ambiguous;
            }
        }
    }
    return WorldBoundaryLookup::Lost;
}

WorldBoundaryLookup WorldBoundaryProvider::CheckOwner(const WorldBoundaryOwner& owner) const noexcept
{
    const usize index = findEntry(owner.Entity.View());
    return index != mEntries.GetSize() && mEntries[index].Generation == owner.Generation ? WorldBoundaryLookup::Found
                                                                                         : WorldBoundaryLookup::Stale;
}

WorldDataStatus WorldBoundaryProvider::ResolveRows(const world_data::WorldDataRecords& records,
                                                   Array<WorldBoundaryOwner>& outOwners) const noexcept
{
    if (records.IsExpanded == false || records.Elements.IsValid() == false || records.Members.IsValid() == false)
    {
        return WorldDataStatus::InvalidPlan;
    }
    Array<WorldBoundaryOwner> owners;
    if (owners.TryResize(records.Elements.GetSize()) == false)
    {
        return WorldDataStatus::OutOfMemory;
    }
    for (usize row = 0; row < owners.GetSize(); ++row)
    {
        const world_data::WorldElementRow& element = records.Elements[row];
        if (element.Member >= records.Members.GetSize())
        {
            return WorldDataStatus::InvalidPlan;
        }
        const world_data::WorldElementId id
        {
            .Entity = records.Members[element.Member].Key.View(),
            .Key = element.Key,
        };
        if (FindBoundary(id, owners[row]) != WorldBoundaryLookup::Found)
        {
            return WorldDataStatus::Unresolved;
        }
    }
    outOwners.Swap(owners);
    return WorldDataStatus::Ready;
}

void WorldBoundaryProvider::Forget(std::string_view entity) noexcept
{
    const usize index = findEntry(entity);
    if (index != mEntries.GetSize())
    {
        mEntries.RemoveAtSwap(index);
    }
}

void WorldBoundaryProvider::Reset() noexcept
{
    mEntries.Clear();
}

uint64 WorldBoundaryProvider::GetEvaluationCount() const noexcept
{
    return mGeneration;
}
} // namespace ludus::graphics::renderer
