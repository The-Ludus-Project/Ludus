#include "internal/world_planar_screen.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/geometry/planar_contour.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/foundation/geometry/status.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/planar_screen.hpp>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using namespace Qt::StringLiterals;
using Operation = geometry::PlanarOperation;
using Node = geometry::PlanarNode;
using NodeIndices = QHash<int32, usize>;
namespace format = content::scene_format;
constexpr qsizetype SCREEN_FIELDS = 4;
constexpr usize SCREEN_BYTES = usize{4} * 1024 * 1024;

bool ReadNode(QJsonObject fields, const NodeIndices& indices, Node& outNode)
{
    const int32 id = fields.take("id"_L1).toInt();
    if (id <= 0 || indices.contains(id) == true)
    {
        return false;
    }
    outNode.Id = static_cast<uint64>(id);
    const QString operation = fields.take("operation"_L1).toString();
    if (operation == "plane"_L1)
    {
        return fields.isEmpty();
    }
    if (operation == "rectangle"_L1)
    {
        outNode.Operation = Operation::Rectangle;
        const QJsonValue u = fields.take("centreU"_L1);
        const QJsonValue v = fields.take("centreV"_L1);
        const QJsonValue angle = fields.take("angleDegrees"_L1);
        outNode.CentreU = u.toDouble();
        outNode.CentreV = v.toDouble();
        outNode.Width = fields.take("width"_L1).toDouble();
        outNode.Height = fields.take("height"_L1).toDouble();
        outNode.RotationRadians = math::DegreesToRadians(angle.toDouble());
        return fields.isEmpty() == true && u.isDouble() == true && v.isDouble() == true && angle.isDouble() == true &&
               outNode.Width > 0 && outNode.Height > 0;
    }
    if (operation == "strip"_L1 || operation == "halfPlane"_L1)
    {
        const QJsonValue centre = fields.take("centreU"_L1);
        if (centre.isDouble() == false)
        {
            return false;
        }
        outNode.CentreU = centre.toDouble();
        if (operation == "strip"_L1)
        {
            outNode.Operation = Operation::Strip;
            outNode.Width = fields.take("width"_L1).toDouble();
            return fields.isEmpty() == true && outNode.Width > 0;
        }
        const QString side = fields.take("side"_L1).toString();
        outNode.Operation = Operation::HalfPlane;
        outNode.Side = side == "negative"_L1 ? geometry::PlanarSide::Negative : geometry::PlanarSide::Positive;
        return fields.isEmpty() == true && (side == "negative"_L1 || side == "positive"_L1);
    }

    // Backward references also rule out cycles in disabled branches.
    const int32 first = fields.take("first"_L1).toInt();
    const QJsonValue enabled = fields.take("enabled"_L1);
    if (indices.contains(first) == false || enabled.isBool() == false)
    {
        return false;
    }
    outNode.First = indices.value(first);
    outNode.IsEnabled = enabled.toBool();
    if (operation == "linearArray"_L1)
    {
        const int32 count = fields.take("count"_L1).toInt();
        const QJsonValue centred = fields.take("centred"_L1);
        const QJsonValue pitch = fields.take("pitch"_L1);
        if (count < 1 || centred.isBool() == false || pitch.isDouble() == false)
        {
            return false;
        }
        outNode.Operation = Operation::LinearArray;
        outNode.Count = static_cast<usize>(count);
        outNode.IsCentred = centred.toBool();
        outNode.Pitch = pitch.toDouble();
        return fields.isEmpty() == true && outNode.Pitch >= 0 && (count == 1 || outNode.Pitch > 0);
    }
    const int32 second = fields.take("second"_L1).toInt();
    if (indices.contains(second) == false || fields.isEmpty() == false)
    {
        return false;
    }
    outNode.Second = indices.value(second);
    if (operation == "union"_L1)
    {
        outNode.Operation = Operation::Union;
    }
    else if (operation == "intersection"_L1)
    {
        outNode.Operation = Operation::Intersection;
    }
    else if (operation == "difference"_L1)
    {
        outNode.Operation = Operation::Difference;
    }
    else
    {
        return false;
    }
    return true;
}

QString DescribeRejection(const geometry::GeometryDiagnostic& diagnostic)
{
    const QString property = QString::fromLatin1(diagnostic.Property);
    if (diagnostic.Code == geometry::GeometryStatus::CapacityExceeded ||
        diagnostic.Code == geometry::GeometryStatus::BudgetExceeded)
    {
        return QStringLiteral("Screen %1 needs %2, limit %3. Reduce the array count or simplify the construction.")
            .arg(property)
            .arg(diagnostic.RangeStart)
            .arg(diagnostic.RangeEnd);
    }
    if (property == "SlitGap"_L1 || property == "StrictSlits"_L1)
    {
        return QStringLiteral("Strict slits require a plane minus separated strips. Increase pitch above width or "
                              "turn off strictSlits for general Boolean operations.");
    }
    if (property == "EmptyScreen"_L1 || property == "FullPlane"_L1)
    {
        return property == "EmptyScreen"_L1
                   ? QStringLiteral("No opaque screen remains. Remove the surface or reduce the cuts.")
                   : QStringLiteral("The screen has no openings. Use Plane or enable a cut.");
    }
    return QStringLiteral("Screen node %1, %2 (%3). Move the ends closer to zero or widen the gaps.")
        .arg(diagnostic.SourceElement + 1)
        .arg(property, QString::fromLatin1(geometry::GetStatusName(diagnostic.Code)));
}

bool ReadConstruction(const QJsonObject& screen,
                      Array<Node>& outNodes,
                      geometry::PlanarConstruction& outConstruction,
                      QString& outError)
{
    const QJsonArray table = screen.value("nodes"_L1).toArray();
    const QJsonValue strict = screen.value("strictSlits"_L1);
    const int32 version = screen.value("version"_L1).toInt();
    const bool isContour = version == SCREEN_CONTOUR_VERSION;
    const bool isArrayVersion = version == SCREEN_ARRAY_VERSION || isContour == true;
    if (isArrayVersion == true)
    {
        const QJsonValue angle = screen.value("angleDegrees"_L1);
        if (angle.isDouble() == false || math::IsFinite(static_cast<float32>(angle.toDouble())) == false)
        {
            outError = QStringLiteral("Set a finite common angleDegrees for the screen.");
            return false;
        }
    }
    if (screen.size() != SCREEN_FIELDS + (isArrayVersion == true ? 1 : 0) ||
        (version != SCREEN_VERSION && isArrayVersion == false) || strict.isBool() == false ||
        (isContour == true && strict.toBool() == true) || table.isEmpty() == true ||
        static_cast<usize>(table.size()) > geometry::MAX_PLANAR_NODES)
    {
        outError = QStringLiteral("Use version 1 or 2 for slits, or 3 with strictSlits off for rectangles. Supply root "
                                  "and 1 to %1 nodes.")
                       .arg(geometry::MAX_PLANAR_NODES);
        return false;
    }
    if (outNodes.TryResize(static_cast<usize>(table.size())) == false)
    {
        outError = QStringLiteral("Cannot allocate the screen table. Reduce the node count and retry.");
        return false;
    }
    NodeIndices indices;
    for (usize index = 0; index < outNodes.GetSize(); ++index)
    {
        const QJsonObject row = table.at(static_cast<qsizetype>(index)).toObject();
        const QString operation = row.value("operation"_L1).toString();
        const bool isRectangle = operation == "rectangle"_L1;
        if (isContour == true &&
            (operation == "strip"_L1 || operation == "halfPlane"_L1 || operation == "linearArray"_L1))
        {
            outError = QStringLiteral("Screen node #%1 requires a strip construction. Use a plane, rectangles and "
                                      "Boolean operations in version 3.")
                           .arg(row.value("id"_L1).toInt());
            return false;
        }
        if (isRectangle == true &&
            (isContour == false || row.value("width"_L1).toDouble() <= 0 || row.value("height"_L1).toDouble() <= 0))
        {
            outError =
                QStringLiteral(
                    "Rectangle #%1 needs construction version 3 and positive width and height. Move its sides apart.")
                    .arg(row.value("id"_L1).toInt());
            return false;
        }
        if (row.contains("rotation"_L1) == true || (isRectangle == false && row.contains("angleDegrees"_L1) == true) ||
            row.contains("rotationRadians"_L1) == true)
        {
            outError =
                QStringLiteral(
                    "Screen node %1 is not parallel. Remove its rotation and set the common screen angle instead.")
                    .arg(index + 1);
            return false;
        }
        if (row.value("operation"_L1) == "strip"_L1 &&
            (row.value("width"_L1).toDouble() <= 0 || math::IsFinite(row.value("width"_L1).toDouble()) == false))
        {
            outError = QStringLiteral(
                           "Strip #%1 needs a finite positive width. Move the edges apart or enter a width above zero.")
                           .arg(row.value("id"_L1).toInt());
            return false;
        }
        if (isArrayVersion == true && row.value("operation"_L1) == "linearArray"_L1 &&
            row.value("count"_L1).toDouble() > static_cast<float64>(SCREEN_INSTANCES))
        {
            outError = QStringLiteral("Array #%1 requests %2 copies. Reduce count below the %3-instance screen budget.")
                           .arg(row.value("id"_L1).toInt())
                           .arg(row.value("count"_L1).toDouble())
                           .arg(SCREEN_INSTANCES);
            return false;
        }
        if (ReadNode(row, indices, outNodes[index]) == false)
        {
            outError = QStringLiteral("Invalid screen node %1. Use a unique positive id, earlier operand IDs and "
                                      "only the fields of the chosen operation. Check width, count and pitch.")
                           .arg(index + 1);
            return false;
        }
        indices.insert(static_cast<int32>(outNodes[index].Id), index);
    }
    const int32 root = screen.value("root"_L1).toInt();
    if (indices.contains(root) == false)
    {
        outError = QStringLiteral("Set the screen root to an existing node id.");
        return false;
    }
    const Node& result = outNodes[indices.value(root)];
    // Bypassing the sole difference restores its plane, which has no strict slit events to check.
    const bool isBypassed = isArrayVersion == true && result.Operation == Operation::Difference &&
                            result.IsEnabled == false && outNodes[result.First].Operation == Operation::Plane;
    outConstruction =
    {
        .Nodes = {outNodes.GetData(), outNodes.GetSize()},
        .Root = indices.value(root),
        .MaxInstances = SCREEN_INSTANCES,
        .MaxBytes = SCREEN_BYTES,
        .IsStrictSlitScreen = strict.toBool() == true && isBypassed == false,
        .ShouldCheckFloat32 = true,
    };
    return true;
}

// A mask can represent one closed opaque interval, including either unbounded tail.
// Split only after evaluation and binary32 order checks. No synthetic endpoints are introduced.
bool PartitionScreen(const geometry::PlanarRegion& region, WorldScreenMasks& outMasks, QString& outError)
{
    if (region.Intervals.GetSize() > format::MAX_ANALYTIC_SURFACES)
    {
        outError = QStringLiteral("Screen needs %1 opaque intervals, limit %2. Reduce the copy count.")
                       .arg(region.Intervals.GetSize())
                       .arg(format::MAX_ANALYTIC_SURFACES);
        return false;
    }
    for (const geometry::PlanarInterval& interval : region.Intervals)
    {
        format::PlanarMask mask;
        if (interval.Lower.IsInfinite == false)
        {
            mask.Flags |= format::PLANAR_MASK_OPEN_BELOW;
            mask.Openings[mask.OpeningCount++].EndLocal = static_cast<float32>(interval.Lower.U);
        }
        if (interval.Upper.IsInfinite == false)
        {
            mask.Flags |= format::PLANAR_MASK_OPEN_ABOVE;
            mask.Openings[mask.OpeningCount++].BeginLocal = static_cast<float32>(interval.Upper.U);
        }
        if (format::FindPlanarMaskProblem(mask).Error != format::PlanarMaskError::None)
        {
            outError = QStringLiteral("Keep all screen ends within ±%1 m. Reduce centre spacing or count.")
                           .arg(static_cast<float64>(format::MAX_PLANAR_MASK_COORDINATE));
            return false;
        }
        outMasks.append(mask);
    }
    return true;
}

bool EvaluateScreen(const QJsonObject& screen, WorldScreenMasks& outMasks, QString& outError)
{
    Array<Node> nodes;
    geometry::PlanarConstruction construction;
    if (ReadConstruction(screen, nodes, construction, outError) == false)
    {
        return false;
    }
    geometry::GeometryDiagnostic diagnostic;
    format::PlanarMask mask;
    const bool isContour = screen.value("version"_L1).toInt() == SCREEN_CONTOUR_VERSION;
    const geometry::GeometryStatus status =
        isContour == true ? graphics::renderer::TryBuildContourMask(construction, mask, &diagnostic)
                          : graphics::renderer::TryBuildPlanarMask(construction, mask, &diagnostic);
    if (status == geometry::GeometryStatus::Success)
    {
        outMasks.append(mask);
        return true;
    }
    if (isContour == true)
    {
        if (QLatin1StringView(diagnostic.Property) == "FullPlane"_L1)
        {
            return true;
        }
        outError =
            QStringLiteral("Screen node %1, %2 (%3). Separate touching corners or overlap the cuts clearly. "
                           "Keep a nonempty plate, at most %4 finite sides and coordinates within ±%5 m.")
                .arg(diagnostic.SourceElement + 1)
                .arg(QString::fromLatin1(diagnostic.Property), QString::fromLatin1(geometry::GetStatusName(status)))
                .arg(format::MAX_PLANAR_SEGMENTS)
                .arg(static_cast<float64>(format::MAX_PLANAR_MASK_COORDINATE));
        return false;
    }
    if (screen.value("version"_L1).toInt() == SCREEN_ARRAY_VERSION &&
        QLatin1StringView(diagnostic.Property) == "FullPlane"_L1)
    {
        return true;
    }
    if (status == geometry::GeometryStatus::CapacityExceeded &&
        screen.value("version"_L1).toInt() == SCREEN_ARRAY_VERSION &&
        QLatin1StringView(diagnostic.Property) == "Openings"_L1)
    {
        geometry::PlanarRegion region;
        if (geometry::TryEvaluatePlanarRegion(construction, region, &diagnostic) == geometry::GeometryStatus::Success)
        {
            return PartitionScreen(region, outMasks, outError);
        }
    }
    outError = DescribeRejection(diagnostic);
    return false;
}
} // namespace

math::Affine3 GetScreenToEntity(const QJsonObject& screen) noexcept
{
    const float32 angle = math::DegreesToRadians(static_cast<float32>(screen.value("angleDegrees"_L1).toDouble()));
    const float32 cosine = math::Cos(angle);
    const float32 sine = math::Sin(angle);
    return {{{cosine, sine, 0}, {-sine, cosine, 0}, {0, 0, 1}}, {}};
}

bool InspectWorldContours(const QJsonObject& screen, geometry::PlanarContours& outContours, QString& outError)
{
    Array<Node> nodes;
    geometry::PlanarConstruction construction;
    return ReadConstruction(screen, nodes, construction, outError) == true &&
           geometry::TryEvaluatePlanarContours(construction, outContours) == geometry::GeometryStatus::Success;
}

bool InspectWorldPlanarScreen(const QJsonObject& screen, geometry::PlanarRegion& outRegion, QString& outError)
{
    Array<Node> nodes;
    geometry::PlanarConstruction construction;
    if (ReadConstruction(screen, nodes, construction, outError) == false)
    {
        return false;
    }
    geometry::GeometryDiagnostic diagnostic;
    if (geometry::TryEvaluatePlanarRegion(construction, outRegion, &diagnostic) != geometry::GeometryStatus::Success)
    {
        outError = DescribeRejection(diagnostic);
        return false;
    }
    return true;
}

bool ReadWorldPlanarScreen(const QJsonValue& value,
                           const WorldPlanarScreens& accepted,
                           WorldScreenMasks& outMasks,
                           QString& outError,
                           WorldPlanarScreens* outCandidateOrNull)
{
    const QJsonObject screen = value.toObject();
    const QByteArray key = QJsonDocument(screen).toJson(QJsonDocument::Compact);
    const WorldPlanarScreens::const_iterator found = accepted.constFind(key);
    WorldScreenMasks masks;
    if (found != accepted.constEnd())
    {
        masks = found.value();
    }
    else if (EvaluateScreen(screen, masks, outError) == false)
    {
        return false;
    }
    if (outCandidateOrNull != nullptr)
    {
        outCandidateOrNull->insert(key, masks);
    }
    outMasks = foundation::Move(masks);
    return true;
}
} // namespace ludus::editor
