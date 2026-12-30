#include "internal/kit_source.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::environment_pack
{
namespace
{
using parsing::JsonValue;
namespace math = foundation::math;

constexpr usize VECTOR_ELEMENTS = 3;
constexpr float64 FULL_TURN_DEGREES = 360.0;
constexpr std::string_view SOLID_COLLISION = "solid";
constexpr std::string_view NO_COLLISION = "none";

[[nodiscard]] std::string_view GetElementId(const auto& element) noexcept
{
    return element.Id.GetView();
}

/// Read an optional identifier; a missing member yields an empty one.
[[nodiscard]] bool ReadOptionalIdentifier(SourceReader& inoutReader,
                                          JsonValue object,
                                          std::string_view path,
                                          const char* member,
                                          PackIdentifier& outId) noexcept
{
    return object.Get(member).Valid() == false || inoutReader.ReadIdentifier(object, path, member, outId) == true;
}

[[nodiscard]] bool ReadConnectors(SourceReader& inoutReader, JsonValue root, ConstructionKit& inoutKit) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        KitConnector connector{};
        return inoutReader.CheckMembers(element, path, {"id", "width_metres", "clear_height_metres"}) == true &&
               inoutReader.ReadIdentifier(element, path, "id", connector.Id) == true &&
               ReadNumber(inoutReader,
                          element,
                          path,
                          "width_metres",
                          true,
                          KIT_JOINT_TOLERANCE_METRES,
                          MAX_KIT_PIECE_METRES,
                          connector.WidthMetres) == true &&
               ReadNumber(inoutReader,
                          element,
                          path,
                          "clear_height_metres",
                          true,
                          KIT_JOINT_TOLERANCE_METRES,
                          MAX_KIT_PIECE_METRES,
                          connector.ClearHeightMetres) == true &&
               TryAppend(inoutKit.Connectors, connector, findings) == true;
    };
    return ReadElements(inoutReader, root, {}, "connectors", false, MAX_KIT_CONNECTORS, read) == true &&
           AreUnique(inoutKit.Connectors, "connectors", GetElementId<KitConnector>, findings) == true;
}

[[nodiscard]] bool ReadSurfaces(SourceReader& inoutReader, JsonValue root, ConstructionKit& inoutKit) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        KitSurface surface{};
        return inoutReader.CheckMembers(element, path, {"id", "material"}) == true &&
               inoutReader.ReadIdentifier(element, path, "id", surface.Id) == true &&
               inoutReader.ReadResource(element, path, "material", surface.Material) == true &&
               TryAppend(inoutKit.Surfaces, surface, findings) == true;
    };
    return ReadElements(inoutReader, root, {}, "surfaces", false, MAX_KIT_SURFACES, read) == true &&
           AreUnique(inoutKit.Surfaces, "surfaces", GetElementId<KitSurface>, findings) == true;
}

[[nodiscard]] bool
ReadBounds(SourceReader& inoutReader, JsonValue object, std::string_view path, KitPiece& inoutPiece) noexcept
{
    const JsonValue bounds = object.Get("bounds");
    const PackBindingPath boundsPath = MakeMemberPath(path, "bounds");
    if (inoutReader.CheckMembers(bounds, boundsPath.GetView(), {"minimum", "maximum"}) == false ||
        ReadVector(inoutReader,
                   bounds,
                   boundsPath.GetView(),
                   "minimum",
                   MAX_KIT_PIECE_METRES,
                   inoutPiece.MinimumPiece) == false ||
        ReadVector(inoutReader,
                   bounds,
                   boundsPath.GetView(),
                   "maximum",
                   MAX_KIT_PIECE_METRES,
                   inoutPiece.MaximumPiece) == false)
    {
        return false;
    }
    const math::Vector3d& low = inoutPiece.MinimumPiece;
    const math::Vector3d& high = inoutPiece.MaximumPiece;
    if (low.X > high.X || low.Y > high.Y || low.Z > high.Z)
    {
        inoutReader.GetFindings().Reject(PackFindingCode::InvalidValue,
                                         {boundsPath},
                                         {"The minimum corner exceeds the maximum corner."},
                                         {"Write the lowest and the highest coordinate of every part."});
        return false;
    }
    return true;
}

[[nodiscard]] bool
ReadGrade(SourceReader& inoutReader, JsonValue object, std::string_view path, KitPiece& inoutPiece) noexcept
{
    const JsonValue grade = object.Get("grade_percent");
    if (grade.Valid() == false)
    {
        return true;
    }
    const PackBindingPath gradePath = MakeMemberPath(path, "grade_percent");
    return inoutReader.CheckMembers(grade, gradePath.GetView(), {"minimum", "maximum"}) == true &&
           ReadNumber(inoutReader,
                      grade,
                      gradePath.GetView(),
                      "minimum",
                      true,
                      -MAX_KIT_GRADE_PERCENT,
                      0,
                      inoutPiece.MinimumGradePercent) == true &&
           ReadNumber(inoutReader,
                      grade,
                      gradePath.GetView(),
                      "maximum",
                      true,
                      0,
                      MAX_KIT_GRADE_PERCENT,
                      inoutPiece.MaximumGradePercent) == true;
}

[[nodiscard]] bool
ReadStyles(SourceReader& inoutReader, JsonValue object, std::string_view path, KitPiece& inoutPiece) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view stylePath) noexcept {
        std::string_view text;
        PackIdentifier style{};
        if (element.String(text) == false || procedural::IsBiomeIdentifier(text) == false ||
            style.TryAssign(text) != foundation::StringStatus::Ok)
        {
            inoutReader.Malformed({stylePath},
                                  {"Expected a style tag."},
                                  {"Use a lowercase word such as stone or valley."});
            return false;
        }
        return TryAppend(inoutPiece.Styles, style, findings);
    };
    const PackBindingPath listPath = MakeMemberPath(path, "styles");
    return ReadElements(inoutReader, object, path, "styles", false, MAX_KIT_PIECE_STYLES, read) == true &&
           AreUnique(
               inoutPiece.Styles,
               listPath.GetView(),
               [](const PackIdentifier& style) noexcept { return style.GetView(); },
               findings) == true;
}

[[nodiscard]] bool
ReadSockets(SourceReader& inoutReader, JsonValue object, std::string_view path, KitPiece& inoutPiece) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view socketPath) noexcept {
        KitSocket socket{};
        return inoutReader.CheckMembers(element, socketPath, {"id", "connector", "position", "facing_degrees"}) ==
                   true &&
               inoutReader.ReadIdentifier(element, socketPath, "id", socket.Id) == true &&
               inoutReader.ReadIdentifier(element, socketPath, "connector", socket.Connector) == true &&
               ReadVector(inoutReader, element, socketPath, "position", MAX_KIT_PIECE_METRES, socket.PositionPiece) ==
                   true &&
               ReadDegrees(inoutReader, element, socketPath, "facing_degrees", true, socket.FacingDegrees) == true &&
               TryAppend(inoutPiece.Sockets, socket, findings) == true;
    };
    const PackBindingPath listPath = MakeMemberPath(path, "sockets");
    return ReadElements(inoutReader, object, path, "sockets", false, MAX_KIT_PIECE_SOCKETS, read) == true &&
           AreUnique(inoutPiece.Sockets, listPath.GetView(), GetElementId<KitSocket>, findings) == true;
}

[[nodiscard]] bool
ReadParts(SourceReader& inoutReader, JsonValue object, std::string_view path, KitPiece& inoutPiece) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view partPath) noexcept {
        KitPart part{};
        std::string_view collision;
        if (inoutReader.CheckMembers(element, partPath, {"mesh", "surface", "collision"}) == false ||
            inoutReader.ReadResource(element, partPath, "mesh", part.Mesh) == false ||
            inoutReader.ReadIdentifier(element, partPath, "surface", part.Surface) == false ||
            inoutReader.ReadText(element, partPath, "collision", true, collision) == false)
        {
            return false;
        }
        part.IsSolid = collision == SOLID_COLLISION;
        if (part.IsSolid == false && collision != NO_COLLISION)
        {
            inoutReader.Malformed({MakeMemberPath(partPath, "collision")},
                                  {"Unknown collision '", collision, "'."},
                                  {"Use solid to collide with the mesh's triangles, or none."});
            return false;
        }
        return TryAppend(inoutPiece.Parts, part, findings);
    };
    return ReadElements(inoutReader, object, path, "parts", true, MAX_KIT_PIECE_PARTS, read);
}

/// A variant names its original and a condition other than intact; an original is intact.
[[nodiscard]] bool
ReadVariant(SourceReader& inoutReader, JsonValue object, std::string_view path, KitPiece& inoutPiece) noexcept
{
    bool isPresent = false;
    if (ReadCondition(inoutReader, object, path, inoutPiece.Condition, isPresent) == false ||
        ReadOptionalIdentifier(inoutReader, object, path, "variant_of", inoutPiece.VariantOf) == false)
    {
        return false;
    }
    if (inoutPiece.VariantOf.IsEmpty() == false && inoutPiece.Condition == KitCondition::Intact)
    {
        inoutReader.GetFindings().Reject(PackFindingCode::InvalidValue,
                                         {MakeMemberPath(path, "condition")},
                                         {"A variant needs a condition other than intact."},
                                         {"Set 'condition' to worn or abandoned, or remove 'variant_of'."});
        return false;
    }
    return true;
}

[[nodiscard]] bool
ReadPiece(SourceReader& inoutReader, JsonValue element, std::string_view path, KitPiece& outPiece) noexcept
{
    if (inoutReader.CheckMembers(element,
                                 path,
                                 {"id",
                                  "name",
                                  "role",
                                  "bounds",
                                  "grade_percent",
                                  "styles",
                                  "condition",
                                  "variant_of",
                                  "access",
                                  "sockets",
                                  "parts"}) == false ||
        inoutReader.ReadIdentifier(element, path, "id", outPiece.Id) == false ||
        inoutReader.ReadMessage(element, path, "name", true, outPiece.Name) == false ||
        inoutReader.ReadIdentifier(element, path, "role", outPiece.Role) == false ||
        ReadBounds(inoutReader, element, path, outPiece) == false ||
        ReadGrade(inoutReader, element, path, outPiece) == false ||
        ReadStyles(inoutReader, element, path, outPiece) == false ||
        ReadVariant(inoutReader, element, path, outPiece) == false ||
        ReadSockets(inoutReader, element, path, outPiece) == false ||
        ReadParts(inoutReader, element, path, outPiece) == false)
    {
        return false;
    }
    outPiece.HasAccess = element.Get("access").Valid();
    return outPiece.HasAccess == false ||
           ReadVector(inoutReader, element, path, "access", MAX_KIT_PIECE_METRES, outPiece.AccessPiece) == true;
}

[[nodiscard]] bool ReadPieces(SourceReader& inoutReader, JsonValue root, ConstructionKit& inoutKit) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        KitPiece piece{};
        return ReadPiece(inoutReader, element, path, piece) == true &&
               TryAppend(inoutKit.Pieces, std::move(piece), findings) == true;
    };
    return ReadElements(inoutReader, root, {}, "pieces", false, MAX_KIT_PIECES, read) == true &&
           AreUnique(inoutKit.Pieces, "pieces", GetElementId<KitPiece>, findings) == true;
}

void WritePiece(const KitPiece& piece, CanonicalWriter& inoutWriter) noexcept
{
    inoutWriter.BeginObject();
    inoutWriter.Member("id", piece.Id.GetView());
    inoutWriter.Member("name", piece.Name.View());
    inoutWriter.Member("role", piece.Role.GetView());
    inoutWriter.Key("bounds");
    inoutWriter.BeginObject();
    WriteVector(inoutWriter, "minimum", piece.MinimumPiece);
    WriteVector(inoutWriter, "maximum", piece.MaximumPiece);
    inoutWriter.EndObject();
    if (piece.MinimumGradePercent != 0 || piece.MaximumGradePercent != 0)
    {
        inoutWriter.Key("grade_percent");
        inoutWriter.BeginObject();
        WriteNumber(inoutWriter, "minimum", piece.MinimumGradePercent);
        WriteNumber(inoutWriter, "maximum", piece.MaximumGradePercent);
        inoutWriter.EndObject();
    }
    if (piece.Styles.IsEmpty() == false)
    {
        inoutWriter.Key("styles");
        inoutWriter.BeginArray();
        for (const PackIdentifier& style : piece.Styles)
        {
            inoutWriter.Text(style.GetView());
        }
        inoutWriter.EndArray();
    }
    if (piece.Condition != KitCondition::Intact)
    {
        inoutWriter.Member("condition", GetKitConditionName(piece.Condition));
    }
    if (piece.VariantOf.IsEmpty() == false)
    {
        inoutWriter.Member("variant_of", piece.VariantOf.GetView());
    }
    if (piece.HasAccess == true)
    {
        WriteVector(inoutWriter, "access", piece.AccessPiece);
    }
    if (piece.Sockets.IsEmpty() == false)
    {
        inoutWriter.Key("sockets");
        inoutWriter.BeginArray();
        for (const KitSocket& socket : piece.Sockets)
        {
            inoutWriter.BeginObject();
            inoutWriter.Member("id", socket.Id.GetView());
            inoutWriter.Member("connector", socket.Connector.GetView());
            WriteVector(inoutWriter, "position", socket.PositionPiece);
            WriteNumber(inoutWriter, "facing_degrees", socket.FacingDegrees);
            inoutWriter.EndObject();
        }
        inoutWriter.EndArray();
    }
    inoutWriter.Key("parts");
    inoutWriter.BeginArray();
    for (const KitPart& part : piece.Parts)
    {
        inoutWriter.BeginObject();
        inoutWriter.Member("mesh", part.Mesh.View());
        inoutWriter.Member("surface", part.Surface.GetView());
        inoutWriter.Member("collision", part.IsSolid == true ? SOLID_COLLISION : NO_COLLISION);
        inoutWriter.EndObject();
    }
    inoutWriter.EndArray();
    inoutWriter.EndObject();
}

/// Element indexes ordered by element ID, so a document does not depend on source order. Pieces own arrays, which a
/// sorted copy would duplicate.
template <typename ElementType>
[[nodiscard]] bool TryOrderById(const foundation::Array<ElementType>& items,
                                foundation::Array<usize>& outOrder) noexcept
{
    for (usize i = 0; i < items.GetSize(); ++i)
    {
        if (outOrder.TryAdd(i) == false)
        {
            return false;
        }
    }
    foundation::Sort(outOrder.GetData(), outOrder.GetSize(), [&](usize left, usize right) noexcept {
        return items[left].Id.GetView() < items[right].Id.GetView();
    });
    return true;
}
} // namespace

DecimalText FormatDecimal(float64 value) noexcept
{
    constexpr float64 HUNDREDTHS = 100.0;
    constexpr uint64 HUNDREDTHS_PER_UNIT = 100;
    constexpr uint64 HUNDREDTHS_PER_TENTH = 10;
    const uint64 scaled = static_cast<uint64>(math::Floor(math::Abs(value) * HUNDREDTHS + 0.5));
    const uint64 fraction = scaled % HUNDREDTHS_PER_UNIT;
    DecimalText text{};
    // Kit values are at most MAX_KIT_ASSEMBLY_METRES, so every part fits the capacity.
    const auto append = [&](const TextPart& part) noexcept {
        const foundation::StringStatus status = text.TryAppend(part.GetText());
        static_cast<void>(status);
    };
    if (value < 0 && scaled > 0)
    {
        append("-");
    }
    append(scaled / HUNDREDTHS_PER_UNIT);
    if (fraction > 0)
    {
        append(".");
        append(fraction / HUNDREDTHS_PER_TENTH);
    }
    if (fraction % HUNDREDTHS_PER_TENTH > 0)
    {
        append(fraction % HUNDREDTHS_PER_TENTH);
    }
    return text;
}

float64 WrapDegrees(float64 degrees) noexcept
{
    const float64 wrapped = degrees - math::Floor(degrees / FULL_TURN_DEGREES) * FULL_TURN_DEGREES;
    return wrapped >= FULL_TURN_DEGREES ? 0.0 : wrapped;
}

bool ReadNumber(SourceReader& inoutReader,
                JsonValue object,
                std::string_view path,
                const char* member,
                bool isRequired,
                float64 minimum,
                float64 maximum,
                float64& outValue) noexcept
{
    const JsonValue value = object.Get(member);
    if (value.Valid() == false && isRequired == false)
    {
        return true;
    }
    float64 number = 0;
    if (value.Number(number) == false || math::IsFinite(number) == false || number < minimum || number > maximum)
    {
        inoutReader.GetFindings().Reject(
            PackFindingCode::InvalidValue,
            {MakeMemberPath(path, member)},
            {"Expected a number from ", FormatDecimal(minimum), " to ", FormatDecimal(maximum), "."},
            {"Set '", member, "' to a value in that range."});
        return false;
    }
    outValue = number;
    return true;
}

bool ReadVector(SourceReader& inoutReader,
                JsonValue object,
                std::string_view path,
                const char* member,
                float64 limit,
                math::Vector3d& outVector) noexcept
{
    const JsonValue array = object.Get(member);
    math::Vector3d vector{};
    float64* const elements[VECTOR_ELEMENTS] = {&vector.X, &vector.Y, &vector.Z};
    bool isValid = array.Array() == true && array.Count() == VECTOR_ELEMENTS;
    if (isValid == true)
    {
        parsing::JsonArrayReader reader(array);
        for (float64* element : elements)
        {
            isValid = isValid == true && reader.ReadNext().Number(*element) == true &&
                      math::IsFinite(*element) == true && math::Abs(*element) <= limit;
        }
    }
    if (isValid == false)
    {
        inoutReader.GetFindings().Reject(PackFindingCode::InvalidValue,
                                         {MakeMemberPath(path, member)},
                                         {"Expected three numbers of at most ", FormatDecimal(limit), " metres."},
                                         {"Write [x, y, z] in metres with +Y up."});
        return false;
    }
    outVector = vector;
    return true;
}

bool ReadDegrees(SourceReader& inoutReader,
                 JsonValue object,
                 std::string_view path,
                 const char* member,
                 bool isRequired,
                 float64& outDegrees) noexcept
{
    float64 degrees = 0;
    if (ReadNumber(inoutReader, object, path, member, isRequired, -FULL_TURN_DEGREES, FULL_TURN_DEGREES, degrees) ==
        false)
    {
        return false;
    }
    outDegrees = WrapDegrees(degrees);
    return true;
}

bool ReadCondition(SourceReader& inoutReader,
                   JsonValue object,
                   std::string_view path,
                   KitCondition& outCondition,
                   bool& outIsPresent) noexcept
{
    std::string_view name;
    outIsPresent = object.Get("condition").Valid();
    if (outIsPresent == false)
    {
        return true;
    }
    if (inoutReader.ReadText(object, path, "condition", true, name) == false)
    {
        return false;
    }
    for (const KitCondition condition : {KitCondition::Intact, KitCondition::Worn, KitCondition::Abandoned})
    {
        if (GetKitConditionName(condition) == name)
        {
            outCondition = condition;
            return true;
        }
    }
    inoutReader.Malformed({MakeMemberPath(path, "condition")},
                          {"Unknown condition '", name, "'."},
                          {"Use intact, worn or abandoned."});
    return false;
}

void WriteVector(CanonicalWriter& inoutWriter, std::string_view name, const math::Vector3d& vector) noexcept
{
    inoutWriter.Key(name);
    inoutWriter.BeginArray();
    inoutWriter.Number(vector.X);
    inoutWriter.Number(vector.Y);
    inoutWriter.Number(vector.Z);
    inoutWriter.EndArray();
}

void WriteNumber(CanonicalWriter& inoutWriter, std::string_view name, float64 value) noexcept
{
    inoutWriter.Key(name);
    inoutWriter.Number(value);
}

std::string_view GetKitConditionName(KitCondition condition) noexcept
{
    switch (condition)
    {
        case KitCondition::Intact:
            return "intact";
        case KitCondition::Worn:
            return "worn";
        case KitCondition::Abandoned:
            return "abandoned";
    }
    return "unknown";
}

PackStatus TryReadConstructionKit(std::string_view text, ConstructionKit& outKit, PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    SourceReader reader(findings);
    ConstructionKit kit{};
    JsonValue root;
    if (reader.ReadRoot(text, CONSTRUCTION_KIT_SCHEMA_VERSION, root) == true &&
        reader.CheckMembers(root, {}, {"schema", "id", "connectors", "surfaces", "pieces"}) == true)
    {
        static_cast<void>(reader.ReadIdentifier(root, {}, "id", kit.Id));
        static_cast<void>(ReadConnectors(reader, root, kit));
        static_cast<void>(ReadSurfaces(reader, root, kit));
        static_cast<void>(ReadPieces(reader, root, kit));
    }
    const PackStatus status = findings.GetStatus();
    if (status == PackStatus::Success)
    {
        outKit = std::move(kit);
    }
    return status;
}

PackStatus TryWriteConstructionKit(const ConstructionKit& kit, foundation::Array<uint8>& outBytes) noexcept
{
    foundation::Array<usize> connectors;
    foundation::Array<usize> surfaces;
    foundation::Array<usize> pieces;
    if (TryOrderById(kit.Connectors, connectors) == false || TryOrderById(kit.Surfaces, surfaces) == false ||
        TryOrderById(kit.Pieces, pieces) == false)
    {
        return PackStatus::AllocationFailed;
    }
    const auto write = [&](CanonicalWriter& inoutWriter) noexcept {
        inoutWriter.BeginObject();
        inoutWriter.Key("schema");
        inoutWriter.Integer(CONSTRUCTION_KIT_SCHEMA_VERSION);
        inoutWriter.Member("id", kit.Id.GetView());
        inoutWriter.Key("connectors");
        inoutWriter.BeginArray();
        for (const usize index : connectors)
        {
            const KitConnector& connector = kit.Connectors[index];
            inoutWriter.BeginObject();
            inoutWriter.Member("id", connector.Id.GetView());
            WriteNumber(inoutWriter, "width_metres", connector.WidthMetres);
            WriteNumber(inoutWriter, "clear_height_metres", connector.ClearHeightMetres);
            inoutWriter.EndObject();
        }
        inoutWriter.EndArray();
        inoutWriter.Key("surfaces");
        inoutWriter.BeginArray();
        for (const usize index : surfaces)
        {
            inoutWriter.BeginObject();
            inoutWriter.Member("id", kit.Surfaces[index].Id.GetView());
            inoutWriter.Member("material", kit.Surfaces[index].Material.View());
            inoutWriter.EndObject();
        }
        inoutWriter.EndArray();
        inoutWriter.Key("pieces");
        inoutWriter.BeginArray();
        for (const usize index : pieces)
        {
            WritePiece(kit.Pieces[index], inoutWriter);
        }
        inoutWriter.EndArray();
        inoutWriter.EndObject();
    };
    return TryWriteCanonical(write, outBytes);
}
} // namespace ludus::content::environment_pack
