#pragma once

// Structural JSON reading and canonical writing shared by the biome definition, palette and classification recipe
// sources. Every reader reports the first failure with its JSON path and a next step.

#include "biome_text.h"

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <initializer_list>
#include <span>
#include <string_view>

namespace ludus::content::procedural::biome_json
{
namespace math = foundation::math;
namespace parsing = foundation::parsing;
using parsing::JsonValue;
using PathBuffer = BiomePropertyPath;

/// Members of the largest source object: a schema-2 definition root.
inline constexpr usize MAX_SOURCE_OBJECT_MEMBERS = 16;
/// Elements of a position or corner: [x, z] in World metres.
inline constexpr usize CORNER_ELEMENTS = 2;
/// Initial canonical writer buffer; doubled until the document fits.
inline constexpr usize INITIAL_WRITE_BYTES = usize{64} * 1024;
/// Largest canonical document the writer produces.
inline constexpr usize MAX_WRITE_BYTES = usize{64} * 1024 * 1024;
/// Largest integer a revision or weight member holds.
inline constexpr uint64 MAX_UINT32_VALUE = 0xffffffffU;

/// Records the first structural failure with its JSON path.
class SourceFailure final
{
public:
    explicit SourceFailure(BiomeSourceReport& inoutReport) noexcept : mReport(inoutReport) {}

    // NOLINTBEGIN(bugprone-easily-swappable-parameters): message and repair are distinct named sentences.
    [[nodiscard]] BiomeStatus Fail(BiomeDiagnosticCode code,
                                   const PathBuffer& path,
                                   std::string_view message,
                                   std::string_view repair,
                                   BiomeStatus status = BiomeStatus::InvalidSource) noexcept
    // NOLINTEND(bugprone-easily-swappable-parameters)
    {
        BiomeDiagnostic& failure = mReport.Failure;
        failure = {};
        failure.Code = code;
        failure.Property = path;
        BiomeMessageBuffer text{};
        AppendBiomeText(text, message);
        SetBiomeMessage(failure.Message, text);
        BiomeMessageBuffer next{};
        AppendBiomeText(next, repair);
        SetBiomeMessage(failure.Repair.Description, next);
        return status;
    }

    [[nodiscard]] BiomeStatus Malformed(const PathBuffer& path, std::string_view message) noexcept
    {
        BiomeMessageBuffer repair{};
        AppendBiomeText(repair, "Correct '");
        AppendBiomeText(repair, path.GetView());
        AppendBiomeText(repair, "' to match the documented biome source schema.");
        return Fail(BiomeDiagnosticCode::MalformedSource, path, message, repair.GetView());
    }

    [[nodiscard]] BiomeStatus Capacity(const PathBuffer& path, usize limit) noexcept
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "More than ");
        AppendBiomeUnsigned(message, limit);
        AppendBiomeText(message, " entries.");
        BiomeMessageBuffer repair{};
        AppendBiomeText(repair, "Remove entries from '");
        AppendBiomeText(repair, path.GetView());
        AppendBiomeText(repair, "' or split the definition.");
        return Fail(BiomeDiagnosticCode::InvalidValue,
                    path,
                    message.GetView(),
                    repair.GetView(),
                    BiomeStatus::CapacityExceeded);
    }

private:
    BiomeSourceReport& mReport;
};

[[nodiscard]] inline PathBuffer MakePath(const PathBuffer& parent, std::string_view member) noexcept
{
    PathBuffer path = parent;
    if (path.IsEmpty() == false)
    {
        AppendBiomeText(path, ".");
    }
    AppendBiomeText(path, member);
    return path;
}

[[nodiscard]] inline PathBuffer MakePath(const PathBuffer& parent, usize index) noexcept
{
    PathBuffer path = parent;
    BiomeMessageBuffer digits{};
    AppendBiomeUnsigned(digits, index);
    AppendBiomeText(path, "[");
    AppendBiomeText(path, digits.GetView());
    AppendBiomeText(path, "]");
    return path;
}

/// Fails on a member outside the allowed list; required members are checked by their readers.
[[nodiscard]] inline BiomeStatus CheckMembers(JsonValue value,
                                              std::initializer_list<std::string_view> allowed,
                                              const PathBuffer& path,
                                              SourceFailure& inoutFailure) noexcept
{
    if (value.Object() == false)
    {
        return inoutFailure.Malformed(path, "Expected an object.");
    }
    for (usize i = 0; i < value.MemberCount(); ++i)
    {
        std::string_view key;
        JsonValue member;
        if (value.MemberAt(i, key, member) == false)
        {
            return inoutFailure.Malformed(path, "Unreadable member.");
        }
        bool isAllowed = false;
        for (const std::string_view name : allowed)
        {
            isAllowed = isAllowed == true || name == key;
        }
        if (isAllowed == false)
        {
            BiomeMessageBuffer message{};
            AppendBiomeText(message, "Unknown member '");
            AppendBiomeText(message, key);
            AppendBiomeText(message, "'.");
            BiomeMessageBuffer repair{};
            AppendBiomeText(repair, "Remove '");
            AppendBiomeText(repair, key);
            AppendBiomeText(repair, "' or correct its spelling.");
            return inoutFailure.Fail(BiomeDiagnosticCode::MalformedSource,
                                     MakePath(path, key),
                                     message.GetView(),
                                     repair.GetView());
        }
    }
    return BiomeStatus::Success;
}

[[nodiscard]] inline BiomeStatus ReadText(JsonValue value,
                                          const PathBuffer& path,
                                          bool isRequired,
                                          SourceFailure& inoutFailure,
                                          std::string_view& outText) noexcept
{
    if (value.Valid() == false)
    {
        if (isRequired == true)
        {
            return inoutFailure.Malformed(path, "Missing required text.");
        }
        outText = {};
        return BiomeStatus::Success;
    }
    if (value.String(outText) == false)
    {
        return inoutFailure.Malformed(path, "Expected text.");
    }
    return BiomeStatus::Success;
}

template <usize CAPACITY>
[[nodiscard]] BiomeStatus ReadBoundedText(JsonValue value,
                                          const PathBuffer& path,
                                          bool isRequired,
                                          SourceFailure& inoutFailure,
                                          foundation::StaticString<CAPACITY>& outText) noexcept
{
    std::string_view text;
    const BiomeStatus status = ReadText(value, path, isRequired, inoutFailure, text);
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    if (outText.TryAssign(text) != foundation::StringStatus::Ok)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "Text is longer than ");
        AppendBiomeUnsigned(message, CAPACITY);
        AppendBiomeText(message, " bytes.");
        return inoutFailure.Fail(BiomeDiagnosticCode::InvalidIdentifier, path, message.GetView(), "Shorten the text.");
    }
    return BiomeStatus::Success;
}

[[nodiscard]] inline BiomeStatus ReadNumber(JsonValue value,
                                            const PathBuffer& path,
                                            float64 fallback,
                                            SourceFailure& inoutFailure,
                                            float64& outNumber) noexcept
{
    if (value.Valid() == false)
    {
        outNumber = fallback;
        return BiomeStatus::Success;
    }
    if (value.Number(outNumber) == false || math::IsFinite(outNumber) == false)
    {
        return inoutFailure.Malformed(path, "Expected a finite number.");
    }
    return BiomeStatus::Success;
}

[[nodiscard]] inline BiomeStatus ReadUnsigned(JsonValue value,
                                              const PathBuffer& path,
                                              uint64 fallback,
                                              SourceFailure& inoutFailure,
                                              uint32& outNumber) noexcept
{
    uint64 number = fallback;
    if (value.Valid() == true && value.Integer(number) == false)
    {
        return inoutFailure.Malformed(path, "Expected a nonnegative integer.");
    }
    if (number > MAX_UINT32_VALUE)
    {
        return inoutFailure.Malformed(path, "Integer exceeds 4294967295.");
    }
    outNumber = static_cast<uint32>(number);
    return BiomeStatus::Success;
}

template <typename ParseType, typename ValueType>
[[nodiscard]] BiomeStatus ReadName(JsonValue value,
                                   const PathBuffer& path,
                                   std::string_view expected,
                                   const ParseType& parse,
                                   SourceFailure& inoutFailure,
                                   ValueType& outValue) noexcept
{
    std::string_view name;
    const BiomeStatus status = ReadText(value, path, true, inoutFailure, name);
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    if (parse(name, outValue) == false)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "Unknown value '");
        AppendBiomeText(message, name);
        AppendBiomeText(message, "'.");
        BiomeMessageBuffer repair{};
        AppendBiomeText(repair, "Use one of: ");
        AppendBiomeText(repair, expected);
        AppendBiomeText(repair, ".");
        return inoutFailure.Fail(BiomeDiagnosticCode::MalformedSource, path, message.GetView(), repair.GetView());
    }
    return BiomeStatus::Success;
}

[[nodiscard]] inline BiomeStatus ReadSchema(JsonValue root,
                                            uint32 newest,
                                            uint32 oldest,
                                            SourceFailure& inoutFailure,
                                            BiomeSourceReport& inoutReport) noexcept
{
    const PathBuffer schemaPath = MakePath({}, "schema");
    if (root.Object() == false)
    {
        return inoutFailure.Malformed({}, "The document root must be an object.");
    }
    uint64 schema = 0;
    if (root.Get("schema").Integer(schema) == false)
    {
        return inoutFailure.Fail(BiomeDiagnosticCode::MalformedSource,
                                 schemaPath,
                                 "Missing integer 'schema'.",
                                 "Add \"schema\" with the version the document was written for.");
    }
    inoutReport.SourceSchemaVersion = schema > MAX_UINT32_VALUE ? 0 : static_cast<uint32>(schema);
    if (schema > newest || schema < oldest)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "Schema ");
        AppendBiomeUnsigned(message, schema);
        AppendBiomeText(message, " is not supported; this Ludus reads schemas ");
        AppendBiomeUnsigned(message, oldest);
        AppendBiomeText(message, " to ");
        AppendBiomeUnsigned(message, newest);
        AppendBiomeText(message, ".");
        return inoutFailure.Fail(BiomeDiagnosticCode::UnsupportedSchema,
                                 schemaPath,
                                 message.GetView(),
                                 schema > newest ? "Open the file with the newer Ludus that wrote it."
                                                 : "Re-export the file from a supported tool.");
    }
    return BiomeStatus::Success;
}

[[nodiscard]] inline BiomeStatus ReadDocument(std::string_view text,
                                              usize maximumBytes,
                                              parsing::JsonDocument& inoutDocument,
                                              SourceFailure& inoutFailure) noexcept
{
    if (text.size() > maximumBytes)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "The source exceeds ");
        AppendBiomeUnsigned(message, maximumBytes);
        AppendBiomeText(message, " bytes.");
        return inoutFailure.Fail(BiomeDiagnosticCode::MalformedSource,
                                 {},
                                 message.GetView(),
                                 "Split the content into smaller files.",
                                 BiomeStatus::CapacityExceeded);
    }
    parsing::JsonLimits limits{};
    limits.MaxInputBytes = maximumBytes;
    limits.MaxObjectMembers = MAX_SOURCE_OBJECT_MEMBERS;
    parsing::ParseError error{};
    if (inoutDocument.Read(text, error, limits) != parsing::ParseStatus::Ok)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "The text is not valid JSON near byte ");
        AppendBiomeUnsigned(message, error.Offset == parsing::UNKNOWN_BYTE_OFFSET ? 0 : error.Offset);
        AppendBiomeText(message, ".");
        return inoutFailure.Fail(BiomeDiagnosticCode::MalformedSource,
                                 {},
                                 message.GetView(),
                                 "Fix the JSON syntax at that position.");
    }
    return BiomeStatus::Success;
}

/// Reads a required [x, z] pair in World metres.
[[nodiscard]] inline BiomeStatus
ReadCorner(JsonValue value, const PathBuffer& path, SourceFailure& inoutFailure, float64& outX, float64& outZ) noexcept
{
    if (value.Array() == false || value.Count() != CORNER_ELEMENTS ||
        ReadNumber(value.At(0), path, 0, inoutFailure, outX) != BiomeStatus::Success ||
        ReadNumber(value.At(1), path, 0, inoutFailure, outZ) != BiomeStatus::Success)
    {
        return inoutFailure.Malformed(path, "Expected [x, z] with two finite numbers in World metres.");
    }
    return BiomeStatus::Success;
}

/// Reads an optional array of at most capacity elements; readElement appends one.
template <typename ReadType>
[[nodiscard]] BiomeStatus ReadSet(JsonValue array,
                                  const PathBuffer& path,
                                  usize capacity,
                                  SourceFailure& inoutFailure,
                                  const ReadType& readElement) noexcept
{
    if (array.Valid() == false)
    {
        return BiomeStatus::Success;
    }
    if (array.Array() == false)
    {
        return inoutFailure.Malformed(path, "Expected an array.");
    }
    if (array.Count() > capacity)
    {
        return inoutFailure.Capacity(path, capacity);
    }
    for (usize i = 0; i < array.Count(); ++i)
    {
        const BiomeStatus status = readElement(array.At(i), MakePath(path, i));
        if (status != BiomeStatus::Success)
        {
            return status;
        }
    }
    return BiomeStatus::Success;
}

/// Canonical JSON writer with two-space indentation over a growing buffer.
class CanonicalWriter final
{
public:
    explicit CanonicalWriter(std::span<uint8> storage) noexcept : mWriter(storage) {}

    void Raw(std::string_view text) noexcept
    {
        mWriter.Raw(text);
    }
    void Indent(usize depth) noexcept
    {
        mWriter.Raw("\n");
        for (usize i = 0; i < depth; ++i)
        {
            mWriter.Raw("  ");
        }
    }
    void Key(usize depth, std::string_view key, bool isFirst) noexcept
    {
        if (isFirst == false)
        {
            mWriter.Raw(",");
        }
        Indent(depth);
        mWriter.String(key);
        mWriter.Raw(": ");
    }
    void Text(std::string_view text) noexcept
    {
        mWriter.String(text);
    }
    void Number(float64 value) noexcept
    {
        mWriter.Number(value == 0.0 ? 0.0 : value);
    }
    void Integer(uint64 value) noexcept
    {
        mWriter.Integer(value);
    }
    [[nodiscard]] parsing::ParseStatus Finish(std::span<const uint8>& outBytes) noexcept
    {
        return mWriter.Finish(outBytes);
    }

private:
    parsing::JsonWriter mWriter;
};

template <typename WriteType>
[[nodiscard]] BiomeStatus TryWriteCanonical(const WriteType& write, foundation::Array<uint8>& outBytes) noexcept
{
    foundation::Array<uint8> storage;
    for (usize capacity = INITIAL_WRITE_BYTES; capacity <= MAX_WRITE_BYTES; capacity *= 2)
    {
        if (storage.TryResize(capacity) == false)
        {
            return BiomeStatus::AllocationFailed;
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
                return BiomeStatus::AllocationFailed;
            }
            outBytes.Swap(bytes);
            return BiomeStatus::Success;
        }
        if (status != parsing::ParseStatus::LimitExceeded)
        {
            return BiomeStatus::InvalidArgument;
        }
    }
    return BiomeStatus::CapacityExceeded;
}
} // namespace ludus::content::procedural::biome_json
