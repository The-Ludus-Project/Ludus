#include "animation_edit.h"

#include <ludus/foundation/parsing/json.hpp>

namespace ludus::character_demo
{
namespace
{
using namespace foundation::parsing;
constexpr usize MAX_EDIT_BYTES = 4096;
constexpr uint64 EDIT_SCHEMA = 1;

bool ReadOffset(JsonValue value, float32& outOffset) noexcept
{
    float64 number = 0;
    if (value.Number(number) == false || number < -static_cast<float64>(MAX_OFFSET_METRES) ||
        number > static_cast<float64>(MAX_OFFSET_METRES))
    {
        return false;
    }
    outOffset = static_cast<float32>(number);
    return true;
}
} // namespace

content::Status ReadAnimationEdit(std::string_view root, AnimationEdit& outEdit, content::Digest& outDigest) noexcept
{
    content::Bytes bytes;
    const content::Status read = content::ReadFile(root, EDIT_PATH, MAX_EDIT_BYTES, bytes);
    if (read != content::Status::Ok)
    {
        return read;
    }
    JsonDocument document;
    ParseError error;
    if (document.Read(bytes.String(), error) != ParseStatus::Ok)
    {
        return content::Status::Invalid;
    }
    const JsonValue value = document.Root();
    uint64 schema = 0;
    AnimationEdit candidate;
    if (value.Fields({"a5", "walk", "carry", "turn", "align", "peak", "halfWindow", "bend", "x", "y", "z", "pin"}) ==
            false ||
        value.Get("a5").Integer(schema) == false || schema != EDIT_SCHEMA ||
        value.Get("walk").Boolean(candidate.IsWalking) == false ||
        value.Get("carry").Number(candidate.CarryWeight) == false ||
        value.Get("turn").Boolean(candidate.ShouldTurn) == false ||
        value.Get("align").Boolean(candidate.ShouldAlign) == false ||
        value.Get("peak").Number(candidate.PeakSeconds) == false ||
        value.Get("halfWindow").Number(candidate.HalfWindowSeconds) == false ||
        value.Get("bend").Number(candidate.BendRadians) == false ||
        ReadOffset(value.Get("x"), candidate.OffsetWorld.X) == false ||
        ReadOffset(value.Get("y"), candidate.OffsetWorld.Y) == false ||
        ReadOffset(value.Get("z"), candidate.OffsetWorld.Z) == false ||
        value.Get("pin").Boolean(candidate.ShouldPin) == false || IsValidAnimationEdit(candidate) == false)
    {
        return content::Status::Invalid;
    }
    outEdit = candidate;
    outDigest = content::Hash(bytes.Data());
    return content::Status::Ok;
}

content::Status SaveAnimationEdit(std::string_view root,
                                  const AnimationEdit& edit,
                                  const content::Digest* expectedOrNull,
                                  content::Digest& outDigest) noexcept
{
    if (IsValidAnimationEdit(edit) == false)
    {
        return content::Status::Invalid;
    }
    foundation::StaticArray<uint8, MAX_EDIT_BYTES> storage{};
    JsonWriter writer({storage.GetData(), storage.GetSize()});
    writer.Raw(R"({"a5":)");
    writer.Integer(EDIT_SCHEMA);
    writer.Raw(R"(,"walk":)");
    writer.Boolean(edit.IsWalking);
    writer.Raw(R"(,"carry":)");
    writer.Number(edit.CarryWeight);
    writer.Raw(R"(,"turn":)");
    writer.Boolean(edit.ShouldTurn);
    writer.Raw(R"(,"align":)");
    writer.Boolean(edit.ShouldAlign);
    writer.Raw(R"(,"peak":)");
    writer.Number(edit.PeakSeconds);
    writer.Raw(R"(,"halfWindow":)");
    writer.Number(edit.HalfWindowSeconds);
    writer.Raw(R"(,"bend":)");
    writer.Number(edit.BendRadians);
    writer.Raw(R"(,"x":)");
    writer.Number(static_cast<float64>(edit.OffsetWorld.X));
    writer.Raw(R"(,"y":)");
    writer.Number(static_cast<float64>(edit.OffsetWorld.Y));
    writer.Raw(R"(,"z":)");
    writer.Number(static_cast<float64>(edit.OffsetWorld.Z));
    writer.Raw(R"(,"pin":)");
    writer.Boolean(edit.ShouldPin);
    writer.Raw("}");
    std::span<const uint8> bytes;
    if (writer.Finish(bytes) != ParseStatus::Ok)
    {
        return content::Status::Invalid;
    }
    const content::Status status = content::SaveFile(root, EDIT_PATH, bytes, expectedOrNull);
    if (status == content::Status::Ok)
    {
        outDigest = content::Hash(bytes);
    }
    return status;
}
} // namespace ludus::character_demo
