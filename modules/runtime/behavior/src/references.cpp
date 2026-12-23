// See docs/architecture/behavior-s4.md#named-references for the package table and the World-load contract.
#include <ludus/runtime/behavior/references.h>

#include <ludus/foundation/base/byte_order.hpp>

#include <cstring>
#include <type_traits>

#include "internal/command_validation.h"
#include "internal/package_layout.h"

namespace ludus::runtime::behavior
{
namespace
{
/// Bounded little-endian reader over the reference table. Every read after a failure fails.
class TableReader final
{
public:
    explicit TableReader(std::span<const uint8> bytes) noexcept : mBytes(bytes) {}

    template <typename Integer>
    [[nodiscard]] Integer Read() noexcept
    {
        Integer value = 0;
        if (mHasFailed == true || TryReadLittleEndian({mBytes.data(), mBytes.size()}, value) == false)
        {
            mHasFailed = true;
            return 0;
        }
        mBytes = mBytes.subspan(sizeof(Integer));
        return value;
    }
    [[nodiscard]] std::string_view ReadText(uint32 size) noexcept
    {
        if (mHasFailed == true || size == 0 || size > mBytes.size())
        {
            mHasFailed = true;
            return {};
        }
        const std::string_view text(reinterpret_cast<const char*>(mBytes.data()), size);
        mBytes = mBytes.subspan(size);
        return text;
    }
    [[nodiscard]] bool HasFailed() const noexcept
    {
        return mHasFailed;
    }
    [[nodiscard]] bool IsAtEnd() const noexcept
    {
        return mHasFailed == false && mBytes.empty() == true;
    }

private:
    std::span<const uint8> mBytes;
    bool mHasFailed = false;
};

/// Appends to a null-terminated diagnostic message and truncates at its end.
class MessageWriter final
{
public:
    explicit MessageWriter(Diagnostic& inoutDiagnostic) noexcept : mMessage(inoutDiagnostic.Message) {}

    void Append(std::string_view text) noexcept
    {
        const usize available = sizeof(Diagnostic::Message) - 1 - mSize;
        const usize count = text.size() < available ? text.size() : available;
        if (count != 0)
        {
            std::memcpy(mMessage + mSize, text.data(), count);
        }
        mSize += count;
        mMessage[mSize] = '\0';
    }
    void Append(uint32 number) noexcept
    {
        constexpr uint32 RADIX = 10;
        constexpr usize MAX_DIGITS = 10;
        StaticArray<char, MAX_DIGITS> digits;
        usize first = MAX_DIGITS;
        do
        {
            digits[--first] = static_cast<char>('0' + number % RADIX);
            number /= RADIX;
        } while (number != 0);
        Append(std::string_view(digits.GetData() + first, MAX_DIGITS - first));
    }

private:
    char* mMessage;
    usize mSize = 0;
};

[[nodiscard]] Status ReportUnresolved(const WorldEntityReference& reference, Diagnostic& outDiagnostic) noexcept
{
    outDiagnostic = { .Code = Status::UnresolvedReference };
    MessageWriter message(outDiagnostic);
    message.Append(reference.Source);
    if (reference.Line != 0)
    {
        message.Append(":");
        message.Append(reference.Line);
    }
    if (reference.Column != 0)
    {
        message.Append(":");
        message.Append(reference.Column);
    }
    message.Append(": World has no entity \"");
    message.Append(reference.Id);
    message.Append("\". Add it or correct the name.");
    return outDiagnostic.Code;
}

/// Reads the header of a package that the contract describes; outTable covers the bytes after its programs.
[[nodiscard]] bool
TryFindTable(const Contract& contract, std::span<const uint8> package, std::span<const uint8>& outTable) noexcept
{
    uint32 version = 0;
    uint32 total = 0;
    uint32 tableBytes = 0;
    StaticArray<uint8, detail::DIGEST_BYTES> digest;
    if (package.size() < detail::PACKAGE_HEADER_BYTES || package.size() > detail::MAX_PACKAGE_BYTES ||
        std::memcmp(package.data(), detail::PACKAGE_MAGIC, sizeof(detail::PACKAGE_MAGIC)) != 0 ||
        detail::TryReadDigest(contract.Digest, digest.GetData()) == false ||
        std::memcmp(package.data() + detail::PACKAGE_CONTRACT_OFFSET, digest.GetData(), detail::DIGEST_BYTES) != 0)
    {
        return false;
    }
    TableReader sizes(package.subspan(detail::PACKAGE_VERSION_OFFSET));
    version = sizes.Read<uint32>();
    total = sizes.Read<uint32>();
    tableBytes = TableReader(package.subspan(detail::PACKAGE_REFERENCE_BYTES_OFFSET)).Read<uint32>();
    if (version != detail::PACKAGE_VERSION || total != package.size() ||
        tableBytes > package.size() - detail::PACKAGE_HEADER_BYTES)
    {
        return false;
    }
    outTable = package.last(tableBytes);
    return true;
}
/// Generated contracts fix the table index of each configuration default, so the table must hold those entries.
[[nodiscard]] bool AreDefaultsInTable(const Contract& contract, uint32 assetCount, uint32 worldEntityCount) noexcept
{
    for (const FieldSpec& field : contract.Config)
    {
        if ((field.Type == Kind::Asset && field.Default > assetCount) ||
            (field.Type == Kind::WorldEntity && field.Default > worldEntityCount))
        {
            return false;
        }
    }
    return true;
}
} // namespace

Status ReferenceBindings::Bind(const Contract& contract,
                               std::span<const uint8> trustedPackage,
                               WorldEntityResolver resolver,
                               Diagnostic& outDiagnostic) noexcept
{
    static_assert(KEY_BYTES == detail::DIGEST_BYTES);
    Clear();
    outDiagnostic = {};
    if (detail::IsContractValid(contract) == false)
    {
        outDiagnostic.Code = Status::InvalidContract;
        return outDiagnostic.Code;
    }
    outDiagnostic.Code = Status::InvalidPackage;
    std::span<const uint8> table;
    if (TryFindTable(contract, trustedPackage, table) == false ||
        (table.empty() == true && AreDefaultsInTable(contract, 0, 0) == false))
    {
        return outDiagnostic.Code;
    }
    if (table.empty() == false)
    {
        TableReader reader(table);
        const uint32 assetCount = reader.Read<uint32>();
        const uint32 worldEntityCount = reader.Read<uint32>();
        if (reader.HasFailed() == true || assetCount > MAX_ASSET_REFERENCES ||
            worldEntityCount > MAX_WORLD_ENTITY_REFERENCES)
        {
            return outDiagnostic.Code;
        }
        for (uint32 index = 0; index < assetCount; ++index)
        {
            const uint32 idBytes = reader.Read<uint32>();
            const uint32 kindBytes = reader.Read<uint32>();
            mAssets[index].Id = reader.ReadText(idBytes);
            mAssets[index].ResourceKind = reader.ReadText(kindBytes);
        }
        for (uint32 index = 0; index < worldEntityCount; ++index)
        {
            WorldEntityReference& reference = mWorldEntityReferences[index];
            reference.Asset = reader.Read<uint64>();
            reference.Line = reader.Read<uint32>();
            reference.Column = reader.Read<uint32>();
            const uint32 idBytes = reader.Read<uint32>();
            const uint32 sourceBytes = reader.Read<uint32>();
            reference.Id = reader.ReadText(idBytes);
            reference.Source = reader.ReadText(sourceBytes);
        }
        // Check the whole table before the first World callback.
        if (reader.IsAtEnd() == false || AreDefaultsInTable(contract, assetCount, worldEntityCount) == false)
        {
            return outDiagnostic.Code;
        }
        for (uint32 index = 0; index < worldEntityCount; ++index)
        {
            EntityRef entity;
            if (resolver.FindEntity == nullptr ||
                resolver.FindEntity(resolver.UserOrNull, mWorldEntityReferences[index].Id, entity) == false ||
                entity.Generation == 0)
            {
                return ReportUnresolved(mWorldEntityReferences[index], outDiagnostic);
            }
            mWorldEntities[index] = entity;
        }
        mAssetCount = assetCount;
        mWorldEntityCount = worldEntityCount;
    }
    std::memcpy(mPackageKey.GetData(), trustedPackage.data() + detail::PACKAGE_KEY_OFFSET, KEY_BYTES);
    mIsBound = true;
    outDiagnostic.Code = Status::Completed;
    return outDiagnostic.Code;
}

void ReferenceBindings::Clear() noexcept
{
    mAssetCount = 0;
    mWorldEntityCount = 0;
    mIsBound = false;
}

uint32 ReferenceBindings::GetAssetCount() const noexcept
{
    return mAssetCount;
}

uint32 ReferenceBindings::GetWorldEntityCount() const noexcept
{
    return mWorldEntityCount;
}

const AssetReference* ReferenceBindings::GetAssetOrNull(AssetRef reference) const noexcept
{
    return reference.Index == 0 || reference.Index > mAssetCount ? nullptr : &mAssets[reference.Index - 1];
}

AssetRef ReferenceBindings::FindAsset(std::string_view id) const noexcept
{
    for (uint32 index = 0; index < mAssetCount; ++index)
    {
        if (mAssets[index].Id == id)
        {
            return { .Index = index + 1 };
        }
    }
    return {};
}

EntityRef ReferenceBindings::GetWorldEntity(uint32 oneBasedIndex) const noexcept
{
    return oneBasedIndex == 0 || oneBasedIndex > mWorldEntityCount ? EntityRef{} : mWorldEntities[oneBasedIndex - 1];
}

EntityRef ReferenceBindings::FindWorldEntity(std::string_view id) const noexcept
{
    for (uint32 index = 0; index < mWorldEntityCount; ++index)
    {
        if (mWorldEntityReferences[index].Id == id)
        {
            return mWorldEntities[index];
        }
    }
    return {};
}

const WorldEntityReference* ReferenceBindings::FindWorldEntityReferenceOrNull(EntityRef entity) const noexcept
{
    for (uint32 index = 0; index < mWorldEntityCount; ++index)
    {
        if (detail::AreEntitiesEqual(mWorldEntities[index], entity) == true)
        {
            return &mWorldEntityReferences[index];
        }
    }
    return nullptr;
}

bool ReferenceBindings::isBoundTo(const uint8* key) const noexcept
{
    return mIsBound == true && std::memcmp(mPackageKey.GetData(), key, KEY_BYTES) == 0;
}

static_assert(std::is_trivially_destructible_v<AssetRef>);
static_assert(std::is_trivially_destructible_v<ReferenceBindings>);
} // namespace ludus::runtime::behavior
