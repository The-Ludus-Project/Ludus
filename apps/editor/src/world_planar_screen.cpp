#include "internal/world_planar_screen.h"

#include "internal/world_planar_construction.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/foundation/geometry/status.hpp>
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
constexpr int32 SCREEN_VERSION = 1;
constexpr qsizetype SCREEN_FIELDS = 4;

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

bool EvaluateScreen(const QJsonObject& screen, content::scene_format::PlanarMask& outMask, QString& outError)
{
    WorldPlanarConstruction authored;
    if (ReadWorldPlanarConstruction(screen, authored, outError) == false)
    {
        return false;
    }
    const geometry::PlanarConstruction construction =
    {
        .Nodes = {authored.Nodes.GetData(), authored.Nodes.GetSize()},
        .Root = authored.Root,
        .MaxInstances = WORLD_PLANAR_SCREEN_INSTANCES,
        .MaxBytes = WORLD_PLANAR_SCREEN_BYTES,
        .IsStrictSlitScreen = authored.IsStrictSlitScreen,
    };
    geometry::GeometryDiagnostic diagnostic;
    if (graphics::renderer::TryBuildPlanarMask(construction, outMask, &diagnostic) != geometry::GeometryStatus::Success)
    {
        outError = DescribeRejection(diagnostic);
        return false;
    }
    return true;
}
} // namespace

bool ReadWorldPlanarConstruction(const QJsonObject& screen, WorldPlanarConstruction& outConstruction, QString& outError)
{
    const QJsonArray table = screen.value("nodes"_L1).toArray();
    const QJsonValue strict = screen.value("strictSlits"_L1);
    if (screen.size() != SCREEN_FIELDS || screen.value("version"_L1).toInt() != SCREEN_VERSION ||
        strict.isBool() == false || table.isEmpty() == true ||
        static_cast<usize>(table.size()) > geometry::MAX_PLANAR_NODES)
    {
        outError = QStringLiteral("Use construction version 1 with root, boolean strictSlits and 1 to %1 nodes.")
                       .arg(geometry::MAX_PLANAR_NODES);
        return false;
    }
    Array<Node> nodes;
    if (nodes.TryResize(static_cast<usize>(table.size())) == false)
    {
        outError = QStringLiteral("Cannot allocate the screen table. Reduce the node count and retry.");
        return false;
    }
    NodeIndices indices;
    for (usize index = 0; index < nodes.GetSize(); ++index)
    {
        if (ReadNode(table.at(static_cast<qsizetype>(index)).toObject(), indices, nodes[index]) == false)
        {
            outError = QStringLiteral("Invalid screen node %1. Use a unique positive id, earlier operand IDs and "
                                      "only the fields of the chosen operation. Check width, count and pitch.")
                           .arg(index + 1);
            return false;
        }
        indices.insert(static_cast<int32>(nodes[index].Id), index);
    }
    const int32 root = screen.value("root"_L1).toInt();
    if (indices.contains(root) == false)
    {
        outError = QStringLiteral("Set the screen root to an existing node id.");
        return false;
    }
    outConstruction.Nodes = foundation::Move(nodes);
    outConstruction.Root = indices.value(root);
    outConstruction.IsStrictSlitScreen = strict.toBool();
    return true;
}

bool ReadWorldPlanarScreen(const QJsonValue& value,
                           const WorldPlanarScreens& accepted,
                           content::scene_format::PlanarMask& outMask,
                           QString& outError,
                           WorldPlanarScreens* outCandidateOrNull)
{
    const QJsonObject screen = value.toObject();
    const QByteArray key = QJsonDocument(screen).toJson(QJsonDocument::Compact);
    const WorldPlanarScreens::const_iterator found = accepted.constFind(key);
    if (found != accepted.constEnd())
    {
        outMask = found.value();
    }
    else if (EvaluateScreen(screen, outMask, outError) == false)
    {
        return false;
    }
    if (outCandidateOrNull != nullptr)
    {
        outCandidateOrNull->insert(key, outMask);
    }
    return true;
}
} // namespace ludus::editor
