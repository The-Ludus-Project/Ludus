#include "internal/planar_expression.hpp"

namespace ludus::foundation::geometry::internal
{
namespace
{
constexpr float64 FRAME_DOT_TOLERANCE = 1e-12;
} // namespace

GeometryStatus ReportPlanar(GeometryDiagnostic* diagnosticOrNull,
                            GeometryStatus code,
                            const char* property,
                            usize node,
                            float64 requested,
                            float64 limit) noexcept
{
    if (diagnosticOrNull != nullptr)
    {
        *diagnosticOrNull =
        {
            .Code = code,
            .SourceElement = node,
            .Property = property,
            .RangeStart = requested,
            .RangeEnd = limit,
        };
    }
    return code;
}

GeometryStatus ValidatePlanarTable(const PlanarConstruction& input, GeometryDiagnostic* diagnosticOrNull) noexcept
{
    const PlanarFrame& frame = input.Frame;
    if (math::IsFinite(frame.OriginWorld) == false || math::IsFinite(frame.UWorld) == false ||
        math::IsFinite(frame.VWorld) == false)
    {
        return ReportPlanar(diagnosticOrNull, GeometryStatus::NonFiniteInput, "Frame", input.Root);
    }
    if (math::Abs(Dot(frame.UWorld, frame.UWorld) - 1) > FRAME_DOT_TOLERANCE ||
        math::Abs(Dot(frame.VWorld, frame.VWorld) - 1) > FRAME_DOT_TOLERANCE ||
        math::Abs(Dot(frame.UWorld, frame.VWorld)) > FRAME_DOT_TOLERANCE)
    {
        return ReportPlanar(diagnosticOrNull, GeometryStatus::DegenerateFrame, "Frame", input.Root);
    }
    if (input.Nodes.IsValid() == false || input.Root >= input.Nodes.GetSize())
    {
        return ReportPlanar(diagnosticOrNull, GeometryStatus::InvalidTopology, "Root", input.Root);
    }
    if (input.Nodes.GetSize() > MAX_PLANAR_NODES)
    {
        return ReportPlanar(diagnosticOrNull,
                            GeometryStatus::BudgetExceeded,
                            "Nodes",
                            input.Root,
                            static_cast<float64>(input.Nodes.GetSize()),
                            static_cast<float64>(MAX_PLANAR_NODES));
    }
    for (usize i = 0; i < input.Nodes.GetSize(); ++i)
    {
        const PlanarNode& node = input.Nodes[i];
        if (node.Id == 0)
        {
            return ReportPlanar(diagnosticOrNull, GeometryStatus::InvalidTopology, "Id", i);
        }
        for (usize j = 0; j < i; ++j)
        {
            if (node.Id == input.Nodes[j].Id)
            {
                return ReportPlanar(diagnosticOrNull, GeometryStatus::InvalidTopology, "Id", i);
            }
        }
    }
    return GeometryStatus::Success;
}

bool IsAllowedInRole(PlanarRole role, PlanarOperation operation) noexcept
{
    switch (role)
    {
        case PlanarRole::Screen:
            return operation == PlanarOperation::Difference;
        case PlanarRole::Support:
            return operation == PlanarOperation::Plane;
        case PlanarRole::Cut:
            return operation == PlanarOperation::Strip || operation == PlanarOperation::Union ||
                   operation == PlanarOperation::LinearArray;
        case PlanarRole::General:
            return true;
    }
    return false;
}

bool ComputePlanarMembership(const PlanarNode& node, usize occupiedChildren, bool isFirstOccupied) noexcept
{
    if (node.IsEnabled == false)
    {
        return occupiedChildren != 0;
    }
    switch (node.Operation)
    {
        case PlanarOperation::Difference:
            return occupiedChildren == 1 && isFirstOccupied == true;
        case PlanarOperation::Intersection:
            return occupiedChildren == 2;
        case PlanarOperation::Union:
        case PlanarOperation::LinearArray:
            return occupiedChildren != 0;
        case PlanarOperation::Plane:
            return true;
        case PlanarOperation::HalfPlane:
            return node.Side == PlanarSide::Negative;
        case PlanarOperation::Strip:
        case PlanarOperation::Rectangle:
        case PlanarOperation::Disk:
            return false;
    }
    return false;
}
} // namespace ludus::foundation::geometry::internal
