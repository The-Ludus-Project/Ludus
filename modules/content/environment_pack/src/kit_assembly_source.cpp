#include "internal/kit_source.h"

namespace ludus::content::environment_pack
{
namespace
{
using parsing::JsonValue;

/// Read {"placement": ..., "socket": ...}.
[[nodiscard]] bool ReadSocketReference(SourceReader& inoutReader,
                                       JsonValue object,
                                       std::string_view path,
                                       const char* member,
                                       PackIdentifier& outPlacement,
                                       PackIdentifier& outSocket) noexcept
{
    const JsonValue reference = object.Get(member);
    const PackBindingPath referencePath = MakeMemberPath(path, member);
    return inoutReader.CheckMembers(reference, referencePath.GetView(), {"placement", "socket"}) == true &&
           inoutReader.ReadIdentifier(reference, referencePath.GetView(), "placement", outPlacement) == true &&
           inoutReader.ReadIdentifier(reference, referencePath.GetView(), "socket", outSocket) == true;
}

/// An attached placement states `socket` and `to`; any other states `position` and may state `yaw_degrees`.
[[nodiscard]] bool
ReadPose(SourceReader& inoutReader, JsonValue element, std::string_view path, KitPlacement& inoutPlacement) noexcept
{
    const bool hasPosition = element.Get("position").Valid() || element.Get("yaw_degrees").Valid();
    inoutPlacement.IsAttached = element.Get("to").Valid() || element.Get("socket").Valid();
    if (hasPosition == inoutPlacement.IsAttached)
    {
        inoutReader.Malformed({path},
                              {"A placement needs either 'position' or both 'socket' and 'to'."},
                              {"Attach the piece to an earlier placement, or give its position; not both."});
        return false;
    }
    if (inoutPlacement.IsAttached == true)
    {
        return inoutReader.ReadIdentifier(element, path, "socket", inoutPlacement.Socket) == true &&
               ReadSocketReference(inoutReader,
                                   element,
                                   path,
                                   "to",
                                   inoutPlacement.Target,
                                   inoutPlacement.TargetSocket) == true;
    }
    return ReadVector(inoutReader, element, path, "position", MAX_KIT_ASSEMBLY_METRES, inoutPlacement.PositionWorld) ==
               true &&
           ReadDegrees(inoutReader, element, path, "yaw_degrees", false, inoutPlacement.YawDegrees) == true;
}

[[nodiscard]] bool ReadPlacements(SourceReader& inoutReader, JsonValue root, KitAssembly& inoutAssembly) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        KitPlacement placement{};
        return inoutReader.CheckMembers(
                   element,
                   path,
                   {"id", "piece", "position", "yaw_degrees", "socket", "to", "grade_percent", "condition"}) == true &&
               inoutReader.ReadIdentifier(element, path, "id", placement.Id) == true &&
               inoutReader.ReadIdentifier(element, path, "piece", placement.Piece) == true &&
               ReadPose(inoutReader, element, path, placement) == true &&
               ReadNumber(inoutReader,
                          element,
                          path,
                          "grade_percent",
                          false,
                          -MAX_KIT_GRADE_PERCENT,
                          MAX_KIT_GRADE_PERCENT,
                          placement.GradePercent) == true &&
               ReadCondition(inoutReader, element, path, placement.Condition, placement.HasCondition) == true &&
               TryAppend(inoutAssembly.Placements, placement, findings) == true;
    };
    return ReadElements(inoutReader, root, {}, "placements", true, MAX_KIT_PLACEMENTS, read) == true &&
           AreUnique(
               inoutAssembly.Placements,
               "placements",
               [](const KitPlacement& placement) noexcept { return placement.Id.GetView(); },
               findings) == true;
}

[[nodiscard]] bool ReadJoints(SourceReader& inoutReader, JsonValue root, KitAssembly& inoutAssembly) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        KitJoint joint{};
        return inoutReader.CheckMembers(element, path, {"from", "to"}) == true &&
               ReadSocketReference(inoutReader, element, path, "from", joint.First, joint.FirstSocket) == true &&
               ReadSocketReference(inoutReader, element, path, "to", joint.Second, joint.SecondSocket) == true &&
               TryAppend(inoutAssembly.Joints, joint, findings) == true;
    };
    return ReadElements(inoutReader, root, {}, "joints", false, MAX_KIT_PLACEMENTS, read);
}

[[nodiscard]] bool ReadRoute(SourceReader& inoutReader, JsonValue root, KitAssembly& inoutAssembly) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        std::string_view text;
        PackIdentifier placement{};
        if (element.String(text) == false || procedural::IsBiomeIdentifier(text) == false ||
            placement.TryAssign(text) != foundation::StringStatus::Ok)
        {
            inoutReader.Malformed({path}, {"Expected a placement ID."}, {"Name a placement of this assembly."});
            return false;
        }
        return TryAppend(inoutAssembly.Route, placement, findings);
    };
    return ReadElements(inoutReader, root, {}, "route", false, MAX_KIT_PLACEMENTS, read);
}

void WriteSocketReference(CanonicalWriter& inoutWriter,
                          std::string_view name,
                          const PackIdentifier& placement,
                          const PackIdentifier& socket) noexcept
{
    inoutWriter.Key(name);
    inoutWriter.BeginObject();
    inoutWriter.Member("placement", placement.GetView());
    inoutWriter.Member("socket", socket.GetView());
    inoutWriter.EndObject();
}

void WritePlacement(const KitPlacement& placement, CanonicalWriter& inoutWriter) noexcept
{
    inoutWriter.BeginObject();
    inoutWriter.Member("id", placement.Id.GetView());
    inoutWriter.Member("piece", placement.Piece.GetView());
    if (placement.IsAttached == true)
    {
        inoutWriter.Member("socket", placement.Socket.GetView());
        WriteSocketReference(inoutWriter, "to", placement.Target, placement.TargetSocket);
    }
    else
    {
        WriteVector(inoutWriter, "position", placement.PositionWorld);
        WriteNumber(inoutWriter, "yaw_degrees", placement.YawDegrees);
    }
    if (placement.GradePercent != 0)
    {
        WriteNumber(inoutWriter, "grade_percent", placement.GradePercent);
    }
    if (placement.HasCondition == true)
    {
        inoutWriter.Member("condition", GetKitConditionName(placement.Condition));
    }
    inoutWriter.EndObject();
}
} // namespace

PackStatus TryReadKitAssembly(std::string_view text, KitAssembly& outAssembly, PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    SourceReader reader(findings);
    KitAssembly assembly{};
    JsonValue root;
    if (reader.ReadRoot(text, KIT_ASSEMBLY_SCHEMA_VERSION, root) == true &&
        reader.CheckMembers(root, {}, {"schema", "id", "name", "condition", "placements", "joints", "route"}) == true)
    {
        bool isPresent = false;
        static_cast<void>(reader.ReadIdentifier(root, {}, "id", assembly.Id));
        static_cast<void>(reader.ReadMessage(root, {}, "name", true, assembly.Name));
        static_cast<void>(ReadCondition(reader, root, {}, assembly.Condition, isPresent));
        static_cast<void>(ReadPlacements(reader, root, assembly));
        static_cast<void>(ReadJoints(reader, root, assembly));
        static_cast<void>(ReadRoute(reader, root, assembly));
    }
    const PackStatus status = findings.GetStatus();
    if (status == PackStatus::Success)
    {
        outAssembly = std::move(assembly);
    }
    return status;
}

PackStatus TryWriteKitAssembly(const KitAssembly& assembly, foundation::Array<uint8>& outBytes) noexcept
{
    const auto write = [&](CanonicalWriter& inoutWriter) noexcept {
        inoutWriter.BeginObject();
        inoutWriter.Key("schema");
        inoutWriter.Integer(KIT_ASSEMBLY_SCHEMA_VERSION);
        inoutWriter.Member("id", assembly.Id.GetView());
        inoutWriter.Member("name", assembly.Name.View());
        inoutWriter.Member("condition", GetKitConditionName(assembly.Condition));
        inoutWriter.Key("placements");
        inoutWriter.BeginArray();
        for (const KitPlacement& placement : assembly.Placements)
        {
            WritePlacement(placement, inoutWriter);
        }
        inoutWriter.EndArray();
        inoutWriter.Key("joints");
        inoutWriter.BeginArray();
        for (const KitJoint& joint : assembly.Joints)
        {
            inoutWriter.BeginObject();
            WriteSocketReference(inoutWriter, "from", joint.First, joint.FirstSocket);
            WriteSocketReference(inoutWriter, "to", joint.Second, joint.SecondSocket);
            inoutWriter.EndObject();
        }
        inoutWriter.EndArray();
        inoutWriter.Key("route");
        inoutWriter.BeginArray();
        for (const PackIdentifier& placement : assembly.Route)
        {
            inoutWriter.Text(placement.GetView());
        }
        inoutWriter.EndArray();
        inoutWriter.EndObject();
    };
    return TryWriteCanonical(write, outBytes);
}
} // namespace ludus::content::environment_pack
