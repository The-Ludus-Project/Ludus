#pragma once

// Strict JSON reading and canonical writing for environment pack sources and locks. Readers report the JSON path of the
// first failure in each object.

#include "pack_findings.h"

#include <ludus/content/content.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <initializer_list>
#include <span>
#include <string_view>

namespace ludus::content::environment_pack
{
namespace parsing = foundation::parsing;

/// Canonical lowercase hexadecimal digest shared by project pins and locks.
using DigestText = foundation::StaticString<2 * sizeof(content::Digest::Data)>;
[[nodiscard]] DigestText FormatDigest(const content::Digest& digest) noexcept;
[[nodiscard]] bool TryParseDigest(std::string_view text, content::Digest& outDigest) noexcept;

/// Reads members of one source document and reports each problem with its path.
class SourceReader final
{
public:
    explicit SourceReader(FindingCollector& inoutFindings) noexcept : mFindings(inoutFindings) {}

    /// Parse a document and check its root object and schema.
    [[nodiscard]] bool ReadRoot(std::string_view text, uint32 schema, parsing::JsonValue& outRoot) noexcept;
    /// Report members of an object that the schema does not define.
    [[nodiscard]] bool CheckMembers(parsing::JsonValue object,
                                    std::string_view path,
                                    std::initializer_list<std::string_view> allowed) noexcept;
    /// Read text; a missing optional member yields an empty view.
    [[nodiscard]] bool ReadText(parsing::JsonValue object,
                                std::string_view path,
                                const char* member,
                                bool isRequired,
                                std::string_view& outText) noexcept;
    /// Read bounded display text without control characters.
    [[nodiscard]] bool ReadMessage(parsing::JsonValue object,
                                   std::string_view path,
                                   const char* member,
                                   bool isRequired,
                                   content::MessageText& outText) noexcept;
    /// Read an identifier.
    [[nodiscard]] bool ReadIdentifier(parsing::JsonValue object,
                                      std::string_view path,
                                      const char* member,
                                      PackIdentifier& outId) noexcept;
    /// Read a contained relative path; suffix may be empty.
    [[nodiscard]] bool ReadPath(parsing::JsonValue object,
                                std::string_view path,
                                const char* member,
                                bool isRequired,
                                std::string_view suffix,
                                content::ResourcePath& outPath) noexcept;
    /// Read a resource ID, for example "mesh/<uuid>".
    [[nodiscard]] bool ReadResource(parsing::JsonValue object,
                                    std::string_view path,
                                    const char* member,
                                    content::ResourceId& outId) noexcept;
    /// Read a version.
    [[nodiscard]] bool
    ReadVersion(parsing::JsonValue object, std::string_view path, const char* member, PackVersion& outVersion) noexcept;
    /// Read an array member of at most maximum elements; a missing optional member yields an invalid value.
    [[nodiscard]] bool ReadArray(parsing::JsonValue object,
                                 std::string_view path,
                                 const char* member,
                                 bool isRequired,
                                 usize maximum,
                                 parsing::JsonValue& outArray) noexcept;
    /// Report a malformed property.
    void Malformed(TextParts path, TextParts message, TextParts repair) noexcept
    {
        mFindings.Reject(PackFindingCode::MalformedSource, path, message, repair);
    }
    /// The collector that receives this reader's findings.
    [[nodiscard]] FindingCollector& GetFindings() noexcept
    {
        return mFindings;
    }

private:
    FindingCollector& mFindings;
    parsing::JsonDocument mDocument;
};

/// Property path of a member, for example "credits[grass].license".
[[nodiscard]] PackBindingPath MakeMemberPath(std::string_view path, std::string_view member) noexcept;
/// Property path of an array element, for example "credits[3]".
[[nodiscard]] PackBindingPath MakeElementPath(std::string_view path, usize index) noexcept;

/// Canonical JSON writer with two-space indentation; commas and line breaks follow from the calls.
class CanonicalWriter final
{
public:
    explicit CanonicalWriter(std::span<uint8> storage) noexcept : mWriter(storage) {}

    /// Start an object, as a value or array element.
    void BeginObject() noexcept
    {
        begin("{");
    }
    void EndObject() noexcept
    {
        end("}");
    }
    /// Start an array, as a value or array element.
    void BeginArray() noexcept
    {
        begin("[");
    }
    void EndArray() noexcept
    {
        end("]");
    }
    /// Write a member name; its value follows.
    void Key(std::string_view name) noexcept;
    void Text(std::string_view text) noexcept;
    void Integer(uint64 value) noexcept;
    void Number(float64 value) noexcept;
    void Boolean(bool isTrue) noexcept;
    /// Key followed by text.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the name precedes its value, as in the document.
    void Member(std::string_view name, std::string_view text) noexcept
    {
        Key(name);
        Text(text);
    }
    [[nodiscard]] parsing::ParseStatus Finish(std::span<const uint8>& outBytes) noexcept
    {
        return mWriter.Finish(outBytes);
    }

private:
    void begin(std::string_view token) noexcept;
    void end(std::string_view token) noexcept;
    void separate() noexcept;
    void indent() noexcept;

    parsing::JsonWriter mWriter;
    usize mDepth = 0;
    bool mIsFirst = true;
    bool mIsAfterKey = false;
};

/// Initial canonical buffer; doubled until the document fits.
inline constexpr usize INITIAL_CANONICAL_BYTES = usize{64} * 1024;
/// Largest canonical document.
inline constexpr usize MAX_CANONICAL_BYTES = usize{64} * 1024 * 1024;

/// Write a document through a callable that takes CanonicalWriter&. outBytes is replaced on success only.
template <typename WriteType>
[[nodiscard]] PackStatus TryWriteCanonical(const WriteType& write, foundation::Array<uint8>& outBytes) noexcept
{
    foundation::Array<uint8> storage;
    for (usize capacity = INITIAL_CANONICAL_BYTES; capacity <= MAX_CANONICAL_BYTES; capacity *= 2)
    {
        if (storage.TryResize(capacity) == false)
        {
            return PackStatus::AllocationFailed;
        }
        CanonicalWriter writer(std::span<uint8>(storage.GetData(), storage.GetSize()));
        write(writer);
        std::span<const uint8> output;
        const parsing::ParseStatus status = writer.Finish(output);
        if (status == parsing::ParseStatus::Ok)
        {
            foundation::Array<uint8> bytes;
            if (bytes.TryAddRange({output.data(), output.size()}) == false)
            {
                return PackStatus::AllocationFailed;
            }
            outBytes.Swap(bytes);
            return PackStatus::Success;
        }
        if (status != parsing::ParseStatus::LimitExceeded)
        {
            return PackStatus::InvalidArgument;
        }
    }
    return PackStatus::AllocationFailed;
}
} // namespace ludus::content::environment_pack
