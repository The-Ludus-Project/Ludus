#include "internal/pack_json.h"

#include <ludus/content/procedural/biome/biome_definition.h>

namespace ludus::content::environment_pack
{
namespace
{
/// Members of the largest source object: a pack manifest root.
constexpr usize MAX_SOURCE_MEMBERS = 16;
constexpr unsigned char FIRST_PRINTABLE = ' ';
constexpr unsigned char DELETE_CHARACTER = 0x7f;
} // namespace

PackBindingPath MakeMemberPath(std::string_view path, std::string_view member) noexcept
{
    PackBindingPath result{};
    AssignParts(result, {path, path.empty() == true ? "" : ".", member});
    return result;
}

PackBindingPath MakeElementPath(std::string_view path, usize index) noexcept
{
    PackBindingPath result{};
    AssignParts(result, {path, "[", index, "]"});
    return result;
}

bool SourceReader::ReadRoot(std::string_view text, uint32 schema, parsing::JsonValue& outRoot) noexcept
{
    parsing::JsonLimits limits{};
    limits.MaxInputBytes = MAX_ENVIRONMENT_SOURCE_BYTES;
    limits.MaxStringBytes = MAX_ENVIRONMENT_SOURCE_BYTES;
    limits.MaxObjectMembers = MAX_SOURCE_MEMBERS;
    parsing::ParseError error{};
    if (mDocument.Read(text, error, limits) != parsing::ParseStatus::Ok)
    {
        const bool hasOffset = error.Offset != parsing::UNKNOWN_BYTE_OFFSET;
        const usize offset = hasOffset == true ? error.Offset : 0;
        Malformed({},
                  {"The file is not valid JSON near byte ", offset, "."},
                  {"Fix the JSON syntax at that position."});
        return false;
    }
    outRoot = mDocument.Root();
    uint64 declared = 0;
    if (outRoot.Object() == false || outRoot.Get("schema").Integer(declared) == false)
    {
        Malformed({"schema"}, {"Missing integer 'schema'."}, {"Add \"schema\": 1 to the root object."});
        return false;
    }
    if (declared != schema)
    {
        mFindings.Reject(PackFindingCode::UnsupportedSchema,
                         {"schema"},
                         {"Schema ", declared, " is not supported; this Ludus reads schema ", schema, "."},
                         {"Use the Ludus version that wrote the file, or a pack release for this version."});
        return false;
    }
    return true;
}

bool SourceReader::CheckMembers(parsing::JsonValue object,
                                std::string_view path,
                                std::initializer_list<std::string_view> allowed) noexcept
{
    if (object.Object() == false)
    {
        Malformed({path}, {"Expected an object."}, {"Write this entry as a JSON object."});
        return false;
    }
    for (usize i = 0; i < object.MemberCount(); ++i)
    {
        std::string_view key;
        parsing::JsonValue value;
        bool isAllowed = false;
        if (object.MemberAt(i, key, value) == true)
        {
            for (const std::string_view name : allowed)
            {
                isAllowed = isAllowed == true || name == key;
            }
        }
        if (isAllowed == false)
        {
            Malformed({MakeMemberPath(path, key)},
                      {"Unknown member '", key, "'."},
                      {"Remove '", key, "' or correct its spelling."});
            return false;
        }
    }
    return true;
}

bool SourceReader::ReadText(parsing::JsonValue object,
                            std::string_view path,
                            const char* member,
                            bool isRequired,
                            std::string_view& outText) noexcept
{
    const parsing::JsonValue value = object.Get(member);
    outText = {};
    if (value.Valid() == false && isRequired == false)
    {
        return true;
    }
    if (value.String(outText) == false || outText.empty() == true)
    {
        Malformed({MakeMemberPath(path, member)},
                  {"Expected nonempty text."},
                  {"Set '", member, "' to text", isRequired == true ? "." : " or remove it."});
        return false;
    }
    return true;
}

bool SourceReader::ReadMessage(parsing::JsonValue object,
                               std::string_view path,
                               const char* member,
                               bool isRequired,
                               content::MessageText& outText) noexcept
{
    std::string_view text;
    if (ReadText(object, path, member, isRequired, text) == false)
    {
        return false;
    }
    bool isPrintable = true;
    for (const char character : text)
    {
        const unsigned char byte = static_cast<unsigned char>(character);
        isPrintable = isPrintable == true && byte >= FIRST_PRINTABLE && byte != DELETE_CHARACTER;
    }
    if (isPrintable == false || outText.Set(text) == false)
    {
        Malformed({MakeMemberPath(path, member)},
                  {"The text is longer than ", content::MAX_MESSAGE_BYTES, " bytes or holds control characters."},
                  {"Shorten '", member, "' to one line."});
        return false;
    }
    return true;
}

bool SourceReader::ReadIdentifier(parsing::JsonValue object,
                                  std::string_view path,
                                  const char* member,
                                  PackIdentifier& outId) noexcept
{
    std::string_view text;
    if (ReadText(object, path, member, true, text) == false)
    {
        return false;
    }
    if (procedural::IsBiomeIdentifier(text) == false || outId.TryAssign(text) != foundation::StringStatus::Ok)
    {
        Malformed({MakeMemberPath(path, member)},
                  {"'", text, "' is not an identifier."},
                  {"Use a lowercase letter followed by at most 63 letters, digits, '_', '.' or '-'."});
        return false;
    }
    return true;
}

bool SourceReader::ReadPath(parsing::JsonValue object,
                            std::string_view path,
                            const char* member,
                            bool isRequired,
                            std::string_view suffix,
                            content::ResourcePath& outPath) noexcept
{
    std::string_view text;
    if (ReadText(object, path, member, isRequired, text) == false)
    {
        return false;
    }
    if (text.empty() == true)
    {
        outPath = {};
        return true;
    }
    if (content::ValidPath(text) == false || text.ends_with(suffix) == false || outPath.Set(text) == false)
    {
        Malformed(
            {MakeMemberPath(path, member)},
            {"'", text, "' is not a contained relative path", suffix.empty() == true ? "." : " ending in ", suffix},
            {"Use '/' separators below the directory of this file, without '.' or '..' components."});
        return false;
    }
    return true;
}

bool SourceReader::ReadResource(parsing::JsonValue object,
                                std::string_view path,
                                const char* member,
                                content::ResourceId& outId) noexcept
{
    std::string_view text;
    if (ReadText(object, path, member, true, text) == false)
    {
        return false;
    }
    if (content::ValidId(text) == false || outId.Set(text) == false)
    {
        Malformed({MakeMemberPath(path, member)},
                  {"'", text, "' is not a resource ID."},
                  {"Copy the ID from the asset catalog, for example mesh/<uuid>."});
        return false;
    }
    return true;
}

bool SourceReader::ReadVersion(parsing::JsonValue object,
                               std::string_view path,
                               const char* member,
                               PackVersion& outVersion) noexcept
{
    std::string_view text;
    if (ReadText(object, path, member, true, text) == false)
    {
        return false;
    }
    if (TryParsePackVersion(text, outVersion) == false)
    {
        Malformed({MakeMemberPath(path, member)},
                  {"'", text, "' is not a version."},
                  {"Write major.minor.patch, for example 1.0.0."});
        return false;
    }
    return true;
}

bool SourceReader::ReadArray(parsing::JsonValue object,
                             std::string_view path,
                             const char* member,
                             bool isRequired,
                             usize maximum,
                             parsing::JsonValue& outArray) noexcept
{
    outArray = object.Get(member);
    if (outArray.Valid() == false && isRequired == false)
    {
        return true;
    }
    if (outArray.Array() == false)
    {
        Malformed({MakeMemberPath(path, member)}, {"Expected an array."}, {"Set '", member, "' to a JSON array."});
        return false;
    }
    if (outArray.Count() > maximum || (isRequired == true && outArray.Count() == 0))
    {
        Malformed({MakeMemberPath(path, member)},
                  {"The array holds ",
                   outArray.Count(),
                   " entries; the limit is ",
                   maximum,
                   isRequired == true ? " and at least one is required." : "."},
                  {isRequired == true && outArray.Count() == 0 ? "Add an entry to '" : "Remove entries from '",
                   member,
                   "'."});
        return false;
    }
    return true;
}

void CanonicalWriter::Key(std::string_view name) noexcept
{
    separate();
    mWriter.String(name);
    mWriter.Raw(": ");
    mIsAfterKey = true;
}

void CanonicalWriter::Text(std::string_view text) noexcept
{
    separate();
    mWriter.String(text);
}

void CanonicalWriter::Integer(uint64 value) noexcept
{
    separate();
    mWriter.Integer(value);
}

void CanonicalWriter::Number(float64 value) noexcept
{
    separate();
    // One spelling for both zeros keeps equal documents byte-identical.
    mWriter.Number(value == 0.0 ? 0.0 : value);
}

void CanonicalWriter::Boolean(bool isTrue) noexcept
{
    separate();
    mWriter.Boolean(isTrue);
}

void CanonicalWriter::begin(std::string_view token) noexcept
{
    separate();
    mWriter.Raw(token);
    ++mDepth;
    mIsFirst = true;
}

void CanonicalWriter::end(std::string_view token) noexcept
{
    --mDepth;
    if (mIsFirst == false)
    {
        indent();
    }
    mWriter.Raw(token);
    mIsFirst = false;
}

void CanonicalWriter::separate() noexcept
{
    if (mIsAfterKey == true)
    {
        mIsAfterKey = false;
        return;
    }
    if (mIsFirst == false)
    {
        mWriter.Raw(",");
    }
    if (mDepth > 0)
    {
        indent();
    }
    mIsFirst = false;
}

void CanonicalWriter::indent() noexcept
{
    mWriter.Raw("\n");
    for (usize i = 0; i < mDepth; ++i)
    {
        mWriter.Raw("  ");
    }
}
} // namespace ludus::content::environment_pack
