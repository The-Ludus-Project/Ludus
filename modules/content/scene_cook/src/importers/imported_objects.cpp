#include "imported_objects.h"

#include "front_end_support.h"
#include "name_index.h"

#include <ludus/content/content.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/parsing/parsing.hpp>

#include <span>

namespace ludus::content::scene_cook::importers
{
namespace
{
using foundation::StringStatus;
using foundation::core::uint64;
namespace format = content::scene_format;

constexpr std::string_view HEXADECIMAL_DIGITS = "0123456789abcdef";
constexpr usize HEXADECIMAL_DIGITS_PER_BYTE = 2;
constexpr uint32 HIGH_DIGIT_SHIFT = 4;
constexpr uint32 LOW_DIGIT_MASK = 0xf;
/// Room a bounded key leaves for `/#<number>`, whose number is at most a uint32.
constexpr usize MAX_ORDINAL_SUFFIX_BYTES = 12;

[[nodiscard]] bool AppendText(String& inoutText, std::string_view text) noexcept
{
    return inoutText.TryAppend(text) == StringStatus::Ok;
}

[[nodiscard]] std::string_view GetRepresentativeName(const SceneIr& scene, const CookPlan& plan, usize slot) noexcept
{
    const uint32 representative = plan.Materials[slot].Representative;
    return representative == IR_NONE ? std::string_view{} : scene.Materials[representative].Name.GetView();
}

/// Append `#<number>` to key.
[[nodiscard]] bool AppendOrdinal(uint64 number, String& inoutKey) noexcept
{
    MessageBuilder text;
    (void)text.Append("#").AppendUnsigned(number);
    return AppendText(inoutKey, text.GetView());
}

/// Keys of the objects that merge each slot's placements: `material:<name>`, with `#2`, `#3` and so on for
/// further slots of the same name, and `material:#<index>` for an unnamed material.
[[nodiscard]] Status MakeMaterialKeys(const SceneIr& scene, const CookPlan& plan, Array<String>& outKeys) noexcept
{
    NameIndex used;
    for (usize slot = 0; slot < plan.Materials.GetSize(); ++slot)
    {
        String base;
        const std::string_view name = GetRepresentativeName(scene, plan, slot);
        const uint32 representative = plan.Materials[slot].Representative;
        const bool isNamed = name.empty() == false
                                 ? AppendText(base, "material:") == true && AppendEscapedKeyText(name, base) == true
                                 : AppendText(base, "material:") == true &&
                                       AppendOrdinal(representative == IR_NONE ? 0 : uint64{representative} + 1, base);
        if (isNamed == false || BoundSourceKey("material", base) == false)
        {
            return Status::OutOfMemory;
        }
        String key;
        for (uint64 ordinal = 1; key.IsEmpty() == true || used.Find(key.GetView()) != NameIndex::NOT_FOUND; ++ordinal)
        {
            if (key.TryAssign(base.GetView()) != StringStatus::Ok ||
                (ordinal > 1 && AppendOrdinal(ordinal, key) == false))
            {
                return Status::OutOfMemory;
            }
        }
        if (used.TryAdd(key.GetView(), static_cast<uint32>(slot)) == false ||
            outKeys.TryAdd(static_cast<String&&>(key)) == false)
        {
            return Status::OutOfMemory;
        }
    }
    return Status::Ok;
}
} // namespace

bool AppendEscapedKeyText(std::string_view text, String& inoutKey) noexcept
{
    usize start = 0;
    for (usize i = 0; i < text.size(); ++i)
    {
        const char value = text[i];
        const std::string_view escaped = value == '~'   ? std::string_view("~0")
                                         : value == '/' ? std::string_view("~1")
                                         : value == '#' ? std::string_view("~2")
                                                        : std::string_view{};
        if (escaped.empty() == true)
        {
            continue;
        }
        if (AppendText(inoutKey, text.substr(start, i - start)) == false || AppendText(inoutKey, escaped) == false)
        {
            return false;
        }
        start = i + 1;
    }
    return AppendText(inoutKey, text.substr(start));
}

bool BoundSourceKey(std::string_view kind, String& inoutKey) noexcept
{
    if (inoutKey.GetSize() + MAX_ORDINAL_SUFFIX_BYTES <= MAX_SOURCE_KEY_BYTES)
    {
        return true;
    }
    const std::string_view text = inoutKey.GetView();
    const Digest digest = Hash(std::span<const uint8>(reinterpret_cast<const uint8*>(text.data()), text.size()));
    foundation::StaticArray<char, sizeof(digest.Data) * HEXADECIMAL_DIGITS_PER_BYTE> digits{};
    for (usize i = 0; i < sizeof(digest.Data); ++i)
    {
        digits[i * HEXADECIMAL_DIGITS_PER_BYTE] = HEXADECIMAL_DIGITS[digest.Data[i] >> HIGH_DIGIT_SHIFT];
        digits[i * HEXADECIMAL_DIGITS_PER_BYTE + 1] = HEXADECIMAL_DIGITS[digest.Data[i] & LOW_DIGIT_MASK];
    }
    String bounded;
    if (AppendText(bounded, kind) == false || AppendText(bounded, "-sha256:") == false ||
        AppendText(bounded, std::string_view(digits.GetData(), digits.GetSize())) == false)
    {
        return false;
    }
    inoutKey = static_cast<String&&>(bounded);
    return true;
}

std::string_view GetUniqueSourceName(const SceneIr& scene, const CookPlan& plan, usize slot) noexcept
{
    const std::string_view name = GetRepresentativeName(scene, plan, slot);
    foundation::parsing::ParseError utf8;
    if (name.empty() == true || name.size() > format::MAX_MATERIAL_NAME_BYTES ||
        foundation::parsing::ValidateUtf8(name, utf8) != foundation::parsing::ParseStatus::Ok)
    {
        return {};
    }
    for (usize other = 0; other < plan.Materials.GetSize(); ++other)
    {
        if (other != slot && GetRepresentativeName(scene, plan, other) == name)
        {
            return {};
        }
    }
    return name;
}

Status MakeImportedObjects(const SceneIr& scene, const CookPlan& plan, Array<ImportedObject>& outObjects) noexcept
{
    Array<String> materialKeys;
    const Status keyed = MakeMaterialKeys(scene, plan, materialKeys);
    if (keyed != Status::Ok)
    {
        return keyed;
    }
    Array<ImportedObject> objects;
    uint32 previousNode = IR_NONE;
    uint64 partOfNode = 0;
    for (const PlannedObject& planned : plan.Objects)
    {
        ImportedObject* objectOrNull = objects.TryAddInPlace();
        if (objectOrNull == nullptr)
        {
            return Status::OutOfMemory;
        }
        const PlannedMaterial& material = plan.Materials[planned.Slot];
        const std::string_view materialName = GetUniqueSourceName(scene, plan, planned.Slot);
        objectOrNull->MaterialIdentity = material.Representative == IR_NONE ? 0 : material.Representative + 1;
        objectOrNull->EmitterIdentity = material.IsEmissive == true ? uint64{planned.Slot} + 1 : 0;
        bool isOk = objectOrNull->MaterialName.TryAssign(materialName) == StringStatus::Ok &&
                    objectOrNull->MaterialKey.TryAssign(materialKeys[planned.Slot].GetView()) == StringStatus::Ok;
        if (planned.SourceNode == IR_NONE)
        {
            isOk = isOk == true && objectOrNull->Name.TryAssign(materialName) == StringStatus::Ok &&
                   objectOrNull->Key.TryAssign(materialKeys[planned.Slot].GetView()) == StringStatus::Ok;
        }
        else
        {
            const IrSourceNode& node = scene.SourceNodes[planned.SourceNode];
            partOfNode = planned.SourceNode == previousNode ? partOfNode + 1 : 1;
            previousNode = planned.SourceNode;
            objectOrNull->Components = node.Components;
            objectOrNull->UnreadComponents = node.UnreadComponents;
            isOk = isOk == true && objectOrNull->Name.TryAssign(node.Name.GetView()) == StringStatus::Ok &&
                   objectOrNull->Key.TryAssign(node.Key.GetView()) == StringStatus::Ok;
            isOk = isOk == true && objectOrNull->PathKey.TryAssign(node.PathKey.GetView()) == StringStatus::Ok;
            // A node's first material keeps the bare key; `/#2` cannot be a child's path, whose names escape `#`.
            if (partOfNode > 1)
            {
                MessageBuilder suffix;
                (void)suffix.Append(" (").AppendUnsigned(partOfNode).Append(")");
                isOk = isOk == true && AppendText(objectOrNull->Key, "/") == true &&
                       AppendOrdinal(partOfNode, objectOrNull->Key) == true &&
                       (node.PathKey.IsEmpty() == true || (AppendText(objectOrNull->PathKey, "/") == true &&
                                                           AppendOrdinal(partOfNode, objectOrNull->PathKey) == true)) &&
                       (node.Name.IsEmpty() == true || AppendText(objectOrNull->Name, suffix.GetView()) == true);
            }
        }
        if (isOk == false)
        {
            return Status::OutOfMemory;
        }
    }
    outObjects = static_cast<Array<ImportedObject>&&>(objects);
    return Status::Ok;
}
} // namespace ludus::content::scene_cook::importers
