#include "internal/world_strip.h"
#include "internal/world_planar_screen.h"

#include <ludus/foundation/geometry/planar_contour.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QJsonArray>
#include <QSet>
#include <QStringList>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace
{
constexpr float64 DEFAULT_WIDTH_METRES = 0.05;
constexpr float64 DEFAULT_PITCH_METRES = 0.2;
constexpr int32 PLANE_ID = 1;
constexpr int32 STRIP_ID = 2;
constexpr int32 DIFFERENCE_ID = 3;

qsizetype FindNode(const QJsonArray& nodes, int32 id)
{
    for (qsizetype index = 0; index < nodes.size(); ++index)
    {
        if (nodes.at(index).toObject().value("id"_L1).toInt() == id)
        {
            return index;
        }
    }
    return -1;
}

int32 AllocateId(const QJsonArray& nodes)
{
    int32 id = 1;
    while (FindNode(nodes, id) >= 0)
    {
        ++id;
    }
    return id;
}

void Redirect(QJsonArray& inoutNodes, int32& inoutRoot, int32 oldId, int32 newId)
{
    if (inoutRoot == oldId)
    {
        inoutRoot = newId;
    }
    for (qsizetype index = 0; index < inoutNodes.size(); ++index)
    {
        QJsonObject node = inoutNodes.at(index).toObject();
        for (const QLatin1StringView key : {"first"_L1, "second"_L1})
        {
            if (node.value(key).toInt() == oldId)
            {
                node.insert(key, newId);
                inoutNodes.replace(index, node);
            }
        }
    }
}

// Reorder two consecutive modifiers along their common input path. Repoint consumers of the old
// outer operation, leaving the saved node identities and other operand references intact.
bool SwapModifiers(QJsonArray& inoutNodes, int32& inoutRoot, qsizetype lower, QString& outError)
{
    QJsonObject inner = inoutNodes.at(lower).toObject();
    QJsonObject outer = inoutNodes.at(lower + 1).toObject();
    const int32 innerId = inner.value("id"_L1).toInt();
    const int32 outerId = outer.value("id"_L1).toInt();
    const QLatin1StringView input = outer.value("second"_L1).toInt() == innerId ? "second"_L1 : "first"_L1;
    if (outer.value(input).toInt() == innerId)
    {
        for (qsizetype index = lower + 2; index < inoutNodes.size(); ++index)
        {
            const QJsonObject consumer = inoutNodes.at(index).toObject();
            if (consumer.value("first"_L1).toInt() == innerId || consumer.value("second"_L1).toInt() == innerId)
            {
                outError = QStringLiteral("Modifier #%1 has another consumer. Duplicate its operand before moving it.")
                               .arg(innerId);
                return false;
            }
        }
        Redirect(inoutNodes, inoutRoot, outerId, innerId);
        const QLatin1StringView operand =
            inner.value("operation"_L1) == "difference"_L1 && outer.value("operation"_L1) == "linearArray"_L1
                ? "second"_L1
                : "first"_L1;
        outer.insert(input, inner.value(operand));
        inner.insert(operand, outerId);
    }
    inoutNodes.replace(lower, outer);
    inoutNodes.replace(lower + 1, inner);
    return true;
}

QString
DescribeSource(const geometry::PlanarRegion& region, const geometry::PlanarSource& source, const QSet<int32>& arrays)
{
    usize index = source.Instance;
    QString path =
        QStringLiteral("#%1 %2")
            .arg(region.Instances[index].Id)
            .arg(source.Side == geometry::PlanarSide::Positive ? QStringLiteral("lower") : QStringLiteral("upper"));
    while (index != 0)
    {
        const geometry::PlanarInstance& child = region.Instances[index];
        index = child.Parent;
        const uint64 parent = region.Instances[index].Id;
        path.prepend(arrays.contains(static_cast<int32>(parent)) == true
                         ? QStringLiteral("#%1 copy %2 → ").arg(parent).arg(child.Copy + 1)
                         : QStringLiteral("#%1 → ").arg(parent));
    }
    return path;
}
} // namespace

QJsonObject MakeRectangleScreen(bool isPlate)
{
    constexpr float64 PLATE_WIDTH = 0.2;
    constexpr float64 PLATE_HEIGHT = 0.14;
    constexpr float64 CUT_WIDTH = 0.1;
    constexpr float64 CUT_HEIGHT = 0.06;
    const auto rectangle = [](int32 id, float64 width, float64 height) {
        return QJsonObject{{"id"_L1, id},
                           {"operation"_L1, "rectangle"_L1},
                           {"centreU"_L1, 0},
                           {"centreV"_L1, 0},
                           {"angleDegrees"_L1, 0},
                           {"width"_L1, width},
                           {"height"_L1, height}};
    };
    QJsonObject screen = MakeStripScreen(true);
    QJsonArray nodes = screen.value("nodes"_L1).toArray();
    if (isPlate == true)
    {
        nodes.replace(0, rectangle(PLANE_ID, PLATE_WIDTH, PLATE_HEIGHT));
    }
    nodes.replace(1, rectangle(STRIP_ID, CUT_WIDTH, CUT_HEIGHT));
    screen.insert("nodes"_L1, nodes);
    screen.insert("version"_L1, SCREEN_CONTOUR_VERSION);
    screen.insert("strictSlits"_L1, false);
    return screen;
}

QJsonObject MakeStripScreen(bool isCutter)
{
    QJsonArray nodes;
    if (isCutter == true)
    {
        nodes.append(QJsonObject{{"id"_L1, PLANE_ID}, {"operation"_L1, "plane"_L1}});
    }
    nodes.append(QJsonObject{{"id"_L1, STRIP_ID},
                             {"operation"_L1, "strip"_L1},
                             {"centreU"_L1, 0},
                             {"width"_L1, DEFAULT_WIDTH_METRES}});
    if (isCutter == true)
    {
        nodes.append(QJsonObject{{"id"_L1, DIFFERENCE_ID},
                                 {"operation"_L1, "difference"_L1},
                                 {"first"_L1, PLANE_ID},
                                 {"second"_L1, STRIP_ID},
                                 {"enabled"_L1, true}});
    }
    return {{"version"_L1, SCREEN_ARRAY_VERSION},
            {"angleDegrees"_L1, 0},
            {"strictSlits"_L1, isCutter},
            {"root"_L1, isCutter == true ? DIFFERENCE_ID : STRIP_ID},
            {"nodes"_L1, nodes}};
}

QJsonObject GetScreenNode(const QJsonObject& screen, int32 id)
{
    const QJsonArray nodes = screen.value("nodes"_L1).toArray();
    const qsizetype index = FindNode(nodes, id);
    return index >= 0 ? nodes.at(index).toObject() : QJsonObject{};
}

void ReplaceScreenNode(QJsonObject& inoutScreen, const QJsonObject& node)
{
    QJsonArray nodes = inoutScreen.value("nodes"_L1).toArray();
    const qsizetype index = FindNode(nodes, node.value("id"_L1).toInt());
    if (index >= 0)
    {
        nodes.replace(index, node);
        inoutScreen.insert("nodes"_L1, nodes);
    }
}

namespace
{
QString DescribeRectangleSide(geometry::PlanarRectangleSide side)
{
    using Side = geometry::PlanarRectangleSide;
    switch (side)
    {
        case Side::LowerU:
            return QStringLiteral("−U");
        case Side::UpperU:
            return QStringLiteral("+U");
        case Side::LowerV:
            return QStringLiteral("−V");
        case Side::UpperV:
            return QStringLiteral("+V");
    }
    return {};
}

ScreenGuides GetContourGuides(const QJsonObject& screen, int32 selected)
{
    ScreenGuides guides;
    guides.IsContour = true;
    const QJsonArray nodes = screen.value("nodes"_L1).toArray();
    for (const QJsonValue value : nodes)
    {
        const QJsonObject node = value.toObject();
        if (node.value("operation"_L1) == "rectangle"_L1)
        {
            guides.Strip = node.value("id"_L1).toInt();
            guides.Centre = node.value("centreU"_L1).toDouble();
            guides.CentreV = node.value("centreV"_L1).toDouble();
            guides.Width = node.value("width"_L1).toDouble();
            guides.Height = node.value("height"_L1).toDouble();
            guides.AngleDegrees = node.value("angleDegrees"_L1).toDouble();
            if (guides.Strip == selected)
            {
                break;
            }
        }
    }
    geometry::PlanarContours contours;
    QString error;
    if (InspectWorldContours(screen, contours, error) == false)
    {
        return guides;
    }
    const auto owners = [&](usize index) {
        const geometry::PlanarSegment& segment = contours.Segments[index];
        QStringList names;
        for (usize offset = 0; offset < segment.SourceCount; ++offset)
        {
            const geometry::PlanarContourSource& source = contours.Sources[segment.FirstSource + offset];
            const geometry::PlanarInstance& instance = contours.Instances[source.Instance];
            names.append(QStringLiteral("#%1 %2").arg(instance.Id).arg(DescribeRectangleSide(source.Side)));
        }
        return names.join("+"_L1);
    };
    for (usize index = 0; index < contours.Segments.GetSize(); ++index)
    {
        const geometry::PlanarSegment& segment = contours.Segments[index];
        const geometry::PlanarVertex& first = contours.Vertices[segment.BeginVertex];
        const geometry::PlanarVertex& last = contours.Vertices[segment.EndVertex];
        const QString previous = owners(first.IncomingSegment);
        const QString current = owners(index);
        ContourGuide guide;
        guide.SideLocal = QLineF(first.Position.X, first.Position.Y, last.Position.X, last.Position.Y);
        guide.Key =
            QStringLiteral("%1 %2 → %3 → %4")
                .arg(contours.Loops[segment.Loop].IsOpening == true ? QStringLiteral("Inner") : QStringLiteral("Outer"),
                     previous,
                     current,
                     owners(last.OutgoingSegment));
        if (first.IsCorner == true)
        {
            guide.CornerKey = QStringLiteral("Corner %1 → %2").arg(previous, current);
        }
        guide.Operand = static_cast<int32>(contours.Instances[contours.Sources[segment.FirstSource].Instance].Id);
        guides.Sides.append(guide);
    }
    return guides;
}
} // namespace

ScreenGuides GetScreenGuides(const QJsonObject& screen, int32 selected)
{
    if (screen.value("version"_L1).toInt() == SCREEN_CONTOUR_VERSION)
    {
        return GetContourGuides(screen, selected);
    }
    ScreenGuides guides;
    const QJsonArray nodes = screen.value("nodes"_L1).toArray();
    const QJsonObject active = GetScreenNode(screen, selected);
    const int32 wanted = active.value("operation"_L1) == "linearArray"_L1 ? active.value("first"_L1).toInt() : selected;
    QSet<int32> arrays;
    for (const QJsonValue value : nodes)
    {
        const QJsonObject node = value.toObject();
        const int32 id = node.value("id"_L1).toInt();
        if (node.value("operation"_L1) == "strip"_L1 && (guides.Strip == 0 || id == wanted))
        {
            guides.Strip = id;
            guides.Array = 0;
            guides.Centre = node.value("centreU"_L1).toDouble();
            guides.Width = node.value("width"_L1).toDouble();
        }
        if (node.value("operation"_L1) == "linearArray"_L1)
        {
            arrays.insert(id);
            if (node.value("first"_L1).toInt() == guides.Strip && (guides.Array == 0 || id == selected))
            {
                guides.Array = id;
            }
        }
    }
    const QJsonObject modifier = GetScreenNode(screen, guides.Array);
    if (modifier.value("first"_L1).toInt() != guides.Strip)
    {
        guides.Array = 0;
    }
    else if (modifier.value("enabled"_L1).toBool() == true)
    {
        // A disabled ancestor can leave even an enormous array out of the evaluated expression.
        guides.Count = math::Min(modifier.value("count"_L1).toInt(), static_cast<int32>(SCREEN_INSTANCES));
        guides.Pitch = modifier.value("pitch"_L1).toDouble();
        guides.IsCentred = modifier.value("centred"_L1).toBool();
    }
    geometry::PlanarRegion region;
    QString error;
    if (InspectWorldPlanarScreen(screen, region, error) == true)
    {
        for (const geometry::PlanarBoundary& line : region.Boundaries)
        {
            ScreenBoundary boundary;
            boundary.U = line.U;
            boundary.IsPositive = line.OccupiedSide == geometry::PlanarSide::Positive;
            QStringList owners;
            for (usize index = 0; index < line.SourceCount; ++index)
            {
                const geometry::PlanarSource& source = region.Sources[line.FirstSource + index];
                const int32 id = static_cast<int32>(region.Instances[source.Instance].Id);
                if (boundary.Strip == 0 && GetScreenNode(screen, id).value("operation"_L1) == "strip"_L1)
                {
                    boundary.Strip = id;
                }
                owners.append(DescribeSource(region, source, arrays));
            }
            boundary.Owners = owners.join(QStringLiteral(" + "));
            guides.Lines.append(boundary);
        }
    }
    return guides;
}

bool EditScreenNodes(QJsonObject& inoutScreen, int32& inoutId, StripAction action, QString& outError)
{
    QJsonArray nodes = inoutScreen.value("nodes"_L1).toArray();
    int32 root = inoutScreen.value("root"_L1).toInt();
    const qsizetype index = FindNode(nodes, inoutId);
    if (index < 0)
    {
        outError = QStringLiteral("Select a construction node first.");
        return false;
    }
    QJsonObject node = nodes.at(index).toObject();
    const bool isRectangle = node.value("operation"_L1) == "rectangle"_L1;
    const bool isStrip = node.value("operation"_L1) == "strip"_L1 || isRectangle == true;
    const bool isModifier = node.contains("enabled"_L1);
    if (action == StripAction::Toggle && isModifier == true)
    {
        node.insert("enabled"_L1, node.value("enabled"_L1).toBool() == false);
        nodes.replace(index, node);
    }
    else if (action == StripAction::AddArray && isStrip == true && isRectangle == false)
    {
        const int32 id = AllocateId(nodes);
        Redirect(nodes, root, inoutId, id);
        nodes.insert(index + 1,
                     QJsonObject{{"id"_L1, id},
                                 {"operation"_L1, "linearArray"_L1},
                                 {"first"_L1, inoutId},
                                 {"enabled"_L1, true},
                                 {"centred"_L1, true},
                                 {"count"_L1, 2},
                                 {"pitch"_L1, math::Max(DEFAULT_PITCH_METRES, node.value("width"_L1).toDouble() * 2)}});
        inoutId = id;
    }
    else if (action == StripAction::Duplicate && (isStrip == true || node.value("operation"_L1) == "linearArray"_L1))
    {
        const ScreenGuides guides = GetScreenGuides(inoutScreen, inoutId);
        const bool hasArray = guides.Array != 0;
        const int32 original = hasArray == true ? guides.Array : inoutId;
        const qsizetype end = FindNode(nodes, original);
        QJsonObject strip = GetScreenNode(inoutScreen, guides.Strip);
        if (strip.isEmpty() == true || (isStrip == false && original != inoutId))
        {
            outError = QStringLiteral("Select a strip or an array of one strip to duplicate.");
            return false;
        }
        // Keep all copies of the duplicate to the right of the current evaluated result.
        const float64 span = guides.Pitch * static_cast<float64>(guides.Count - 1);
        const float64 left = guides.Centre - (guides.IsCentred == true ? span * 0.5 : 0) - guides.Width * 0.5;
        const float64 right = guides.Lines.isEmpty() == true
                                  ? left + span + guides.Width
                                  : math::Max(left + span + guides.Width, guides.Lines.last().U);
        const int32 copy = AllocateId(nodes);
        strip.insert("id"_L1, copy);
        strip.insert("centreU"_L1,
                     guides.Centre + right - left + math::Max(DEFAULT_PITCH_METRES - guides.Width, guides.Width));
        if (isRectangle == true)
        {
            strip.insert("centreU"_L1, guides.Centre + guides.Width * 0.5);
        }
        nodes.insert(end + 1, strip);
        int32 operand = copy;
        qsizetype position = end + 2;
        if (hasArray == true)
        {
            QJsonObject repeat = GetScreenNode(inoutScreen, original);
            operand = AllocateId(nodes);
            repeat.insert("id"_L1, operand);
            repeat.insert("first"_L1, copy);
            nodes.insert(position, repeat);
            ++position;
        }
        const int32 combined = AllocateId(nodes);
        Redirect(nodes, root, original, combined);
        nodes.insert(position,
                     QJsonObject{{"id"_L1, combined},
                                 {"operation"_L1, "union"_L1},
                                 {"first"_L1, original},
                                 {"second"_L1, operand},
                                 {"enabled"_L1, true}});
        inoutId = isStrip == true ? copy : operand;
    }
    else if (action == StripAction::Remove && isModifier == true)
    {
        const int32 first = node.value("first"_L1).toInt();
        nodes.removeAt(index);
        Redirect(nodes, root, inoutId, first);
        inoutId = first;
        if (node.value("operation"_L1) == "difference"_L1)
        {
            inoutScreen.insert("strictSlits"_L1, false);
        }
    }
    else if (action == StripAction::Remove && isStrip == true)
    {
        // Remove references bottom up. A union of one remaining operand becomes that operand.
        QSet<int32> removed{inoutId};
        for (qsizetype row = index + 1; row < nodes.size(); ++row)
        {
            const QJsonObject parent = nodes.at(row).toObject();
            const int32 first = parent.value("first"_L1).toInt();
            const int32 second = parent.value("second"_L1).toInt();
            if (removed.contains(first) == false && removed.contains(second) == false)
            {
                continue;
            }
            const int32 id = parent.value("id"_L1).toInt();
            removed.insert(id);
            const int32 other = removed.contains(first) == true ? second : first;
            if (other != 0 && removed.contains(other) == false)
            {
                Redirect(nodes, root, id, other);
            }
        }
        for (qsizetype row = nodes.size(); row > 0; --row)
        {
            if (removed.contains(nodes.at(row - 1).toObject().value("id"_L1).toInt()) == true)
            {
                nodes.removeAt(row - 1);
            }
        }
        if (removed.contains(root) == true ||
            nodes.at(FindNode(nodes, root)).toObject().value("operation"_L1) == "plane"_L1)
        {
            inoutScreen = {};
            inoutId = 0;
            return true;
        }
        inoutId = root;
    }
    else if (action == StripAction::Earlier || action == StripAction::Later)
    {
        const qsizetype step = action == StripAction::Earlier ? -1 : 1;
        qsizetype other = index + step;
        while (other >= 0 && other < nodes.size() && isStrip == true &&
               nodes.at(other).toObject().value("operation"_L1) != node.value("operation"_L1))
        {
            other += step;
        }
        if (other < 0 || other >= nodes.size())
        {
            outError = QStringLiteral("No further node in this direction. Duplicate a strip first.");
            return false;
        }
        const QJsonObject adjacent = nodes.at(other).toObject();
        if (isModifier == true && adjacent.contains("enabled"_L1) == true)
        {
            if (SwapModifiers(nodes, root, math::Min(index, other), outError) == false)
            {
                return false;
            }
        }
        else if (isStrip == true)
        {
            // Swap strip definitions and their input positions, retaining the original stable IDs.
            const int32 otherId = adjacent.value("id"_L1).toInt();
            const int32 temporary = AllocateId(nodes);
            Redirect(nodes, root, inoutId, temporary);
            Redirect(nodes, root, otherId, inoutId);
            Redirect(nodes, root, temporary, otherId);
            nodes.replace(index, adjacent);
            nodes.replace(other, node);
        }
        else
        {
            outError =
                QStringLiteral("A modifier needs its input first. Select an adjacent modifier or another strip.");
            return false;
        }
    }
    else
    {
        outError = QStringLiteral("Select a strip to duplicate or repeat it, or a modifier to bypass it.");
        return false;
    }
    inoutScreen.insert("nodes"_L1, nodes);
    inoutScreen.insert("root"_L1, root);
    if (inoutScreen.value("version"_L1).toInt() == SCREEN_VERSION)
    {
        inoutScreen.insert("version"_L1, SCREEN_ARRAY_VERSION);
        inoutScreen.insert("angleDegrees"_L1, 0);
    }
    return true;
}
} // namespace ludus::editor
