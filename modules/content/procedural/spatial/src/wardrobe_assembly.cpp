#include <ludus/content/procedural/spatial/wardrobe_assembly.h>

#include "internal/byte_codec.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/procedural/core/generation_executor.h>

namespace ludus::content::procedural
{
namespace
{
constexpr uint32 WARDROBE_SCOPE_ID = 1;
constexpr uint32 WARDROBE_GEOMETRY_STAGE_ID = 1;
constexpr uint32 WARDROBE_BINDING_STAGE_ID = 2;

void SortSlotSelections(foundation::Array<usize>& inoutOrder, const foundation::Array<OutfitSlotSelection>& slots)
{
    for (usize i = 1; i < inoutOrder.GetSize(); ++i)
    {
        const usize key = inoutOrder[i];
        usize j = i;
        while (j > 0 && slots[inoutOrder[j - 1]].SlotId > slots[key].SlotId)
        {
            inoutOrder[j] = inoutOrder[j - 1];
            --j;
        }
        inoutOrder[j] = key;
    }
}

[[nodiscard]] const SocketDescriptor* FindSocket(const WardrobeCatalog& catalog, uint32 socketId) noexcept
{
    for (usize i = 0; i < catalog.Sockets.GetSize(); ++i)
    {
        if (catalog.Sockets[i].SocketId == socketId)
        {
            return &catalog.Sockets[i];
        }
    }
    return nullptr;
}

[[nodiscard]] const WardrobePart* FindPart(const WardrobeCatalog& catalog, uint32 partId) noexcept
{
    for (usize i = 0; i < catalog.Parts.GetSize(); ++i)
    {
        if (catalog.Parts[i].PartId == partId)
        {
            return &catalog.Parts[i];
        }
    }
    return nullptr;
}

[[nodiscard]] const WardrobeMaterial* FindMaterial(const WardrobeCatalog& catalog, uint32 materialId) noexcept
{
    for (usize i = 0; i < catalog.Materials.GetSize(); ++i)
    {
        if (catalog.Materials[i].MaterialId == materialId)
        {
            return &catalog.Materials[i];
        }
    }
    return nullptr;
}

[[nodiscard]] const WardrobeTexture* FindTexture(const WardrobeCatalog& catalog, uint32 textureId) noexcept
{
    for (usize i = 0; i < catalog.Textures.GetSize(); ++i)
    {
        if (catalog.Textures[i].TextureId == textureId)
        {
            return &catalog.Textures[i];
        }
    }
    return nullptr;
}

[[nodiscard]] const OutfitChoice* FindOutfit(const WardrobeCatalog& catalog, uint32 choiceId) noexcept
{
    for (usize i = 0; i < catalog.Outfits.GetSize(); ++i)
    {
        if (catalog.Outfits[i].ChoiceId == choiceId)
        {
            return &catalog.Outfits[i];
        }
    }
    return nullptr;
}

[[nodiscard]] bool ContainsUInt32(const foundation::Array<uint32>& values, uint32 candidate) noexcept
{
    for (usize i = 0; i < values.GetSize(); ++i)
    {
        if (values[i] == candidate)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsPartSharedAcrossOutfits(const WardrobeCatalog& catalog, uint32 partId) noexcept
{
    uint32 outfitHits = 0;
    for (usize i = 0; i < catalog.Outfits.GetSize(); ++i)
    {
        const OutfitChoice& outfit = catalog.Outfits[i];
        for (usize j = 0; j < outfit.Slots.GetSize(); ++j)
        {
            if (outfit.Slots[j].PartId == partId)
            {
                ++outfitHits;
                if (outfitHits >= 2)
                {
                    return true;
                }
                break;
            }
        }
    }
    return false;
}

void PopulateCompatibleMaterials(const WardrobeCatalog& catalog,
                                 const WardrobePart& part,
                                 WardrobeDiagnostic& inoutDiagnostic) noexcept
{
    inoutDiagnostic.CompatibleMaterialCount = 0;
    for (usize i = 0; i < catalog.Materials.GetSize(); ++i)
    {
        const WardrobeMaterial& material = catalog.Materials[i];
        if ((material.CompatibilityMask & part.MaterialCompatibilityMask) == 0)
        {
            continue;
        }
        // Keep suggestions sorted by ascending MaterialId so diagnostics are order-independent.
        if (inoutDiagnostic.CompatibleMaterialCount >= MAX_WARDROBE_REPAIR_OPTIONS)
        {
            break;
        }
        uint32 insertAt = inoutDiagnostic.CompatibleMaterialCount;
        while (insertAt > 0 && inoutDiagnostic.CompatibleMaterials[insertAt - 1] > material.MaterialId)
        {
            if (insertAt < MAX_WARDROBE_REPAIR_OPTIONS)
            {
                inoutDiagnostic.CompatibleMaterials[insertAt] = inoutDiagnostic.CompatibleMaterials[insertAt - 1];
            }
            --insertAt;
        }
        inoutDiagnostic.CompatibleMaterials[insertAt] = material.MaterialId;
        ++inoutDiagnostic.CompatibleMaterialCount;
    }
}

void FormatMissingMaterialMessage(WardrobeDiagnostic& inoutDiagnostic, std::string_view reason) noexcept
{
    inoutDiagnostic.Message = {};
    detail::AppendText(inoutDiagnostic.Message, reason);
    detail::AppendText(inoutDiagnostic.Message, " (slot ");
    detail::AppendUInt(inoutDiagnostic.Message, inoutDiagnostic.SlotId);
    detail::AppendText(inoutDiagnostic.Message, ", part ");
    detail::AppendUInt(inoutDiagnostic.Message, inoutDiagnostic.PartId);
    detail::AppendText(inoutDiagnostic.Message, ", material ");
    detail::AppendUInt(inoutDiagnostic.Message, inoutDiagnostic.MaterialId);
    detail::AppendText(inoutDiagnostic.Message, ").");
    if (inoutDiagnostic.CompatibleMaterialCount > 0)
    {
        detail::AppendText(inoutDiagnostic.Message, " Compatible material: ");
        detail::AppendUInt(inoutDiagnostic.Message, inoutDiagnostic.CompatibleMaterials[0]);
        detail::AppendText(inoutDiagnostic.Message, ".");
    }
}

[[nodiscard]] bool ValidateCatalogLimitsAndUniqueness(const WardrobeCatalog& catalog,
                                                      WardrobeDiagnostic& outDiagnostic) noexcept
{
    if (catalog.Sockets.GetSize() > MAX_ASSEMBLY_SOCKETS || catalog.Parts.GetSize() > MAX_WARDROBE_PARTS ||
        catalog.Materials.GetSize() > MAX_WARDROBE_MATERIALS || catalog.Textures.GetSize() > MAX_WARDROBE_TEXTURES ||
        catalog.Outfits.GetSize() > MAX_WARDROBE_OUTFITS)
    {
        outDiagnostic.Kind = WardrobeIssueKind::LimitExceeded;
        detail::SetMessage(outDiagnostic.Message, "Wardrobe catalog exceeds policy limits.");
        return false;
    }
    for (usize i = 0; i < catalog.Textures.GetSize(); ++i)
    {
        if (catalog.Textures[i].TextureId == 0)
        {
            outDiagnostic.Kind = WardrobeIssueKind::DuplicateId;
            detail::SetMessage(outDiagnostic.Message, "Texture ID must be nonzero.");
            return false;
        }
        for (usize j = i + 1; j < catalog.Textures.GetSize(); ++j)
        {
            if (catalog.Textures[i].TextureId == catalog.Textures[j].TextureId)
            {
                outDiagnostic.Kind = WardrobeIssueKind::DuplicateId;
                detail::SetMessage(outDiagnostic.Message, "Duplicate texture ID in wardrobe catalog.");
                return false;
            }
        }
    }
    for (usize i = 0; i < catalog.Materials.GetSize(); ++i)
    {
        const WardrobeMaterial& material = catalog.Materials[i];
        if (material.MaterialId == 0 || material.TextureCount > MAX_WARDROBE_MATERIAL_TEXTURES)
        {
            outDiagnostic.Kind = WardrobeIssueKind::LimitExceeded;
            outDiagnostic.MaterialId = material.MaterialId;
            detail::SetMessage(outDiagnostic.Message, "Invalid material ID or texture count.");
            return false;
        }
        for (usize j = i + 1; j < catalog.Materials.GetSize(); ++j)
        {
            if (material.MaterialId == catalog.Materials[j].MaterialId)
            {
                outDiagnostic.Kind = WardrobeIssueKind::DuplicateId;
                outDiagnostic.MaterialId = material.MaterialId;
                detail::SetMessage(outDiagnostic.Message, "Duplicate material ID in wardrobe catalog.");
                return false;
            }
        }
    }
    for (usize i = 0; i < catalog.Parts.GetSize(); ++i)
    {
        const WardrobePart& part = catalog.Parts[i];
        if (part.PartId == 0 || part.SlotId == 0 || part.SocketId == 0 || part.MeshId == 0)
        {
            outDiagnostic.Kind = WardrobeIssueKind::DuplicateId;
            outDiagnostic.PartId = part.PartId;
            detail::SetMessage(outDiagnostic.Message, "Part, slot, socket and mesh IDs must be nonzero.");
            return false;
        }
        for (usize j = i + 1; j < catalog.Parts.GetSize(); ++j)
        {
            if (part.PartId == catalog.Parts[j].PartId)
            {
                outDiagnostic.Kind = WardrobeIssueKind::DuplicateId;
                outDiagnostic.PartId = part.PartId;
                detail::SetMessage(outDiagnostic.Message, "Duplicate part ID in wardrobe catalog.");
                return false;
            }
        }
    }
    for (usize i = 0; i < catalog.Outfits.GetSize(); ++i)
    {
        const OutfitChoice& outfit = catalog.Outfits[i];
        if (outfit.ChoiceId == 0 || outfit.Slots.GetSize() > MAX_WARDROBE_SLOTS)
        {
            outDiagnostic.Kind = WardrobeIssueKind::LimitExceeded;
            outDiagnostic.ChoiceId = outfit.ChoiceId;
            detail::SetMessage(outDiagnostic.Message, "Invalid outfit choice ID or slot count.");
            return false;
        }
        for (usize j = i + 1; j < catalog.Outfits.GetSize(); ++j)
        {
            if (outfit.ChoiceId == catalog.Outfits[j].ChoiceId)
            {
                outDiagnostic.Kind = WardrobeIssueKind::DuplicateId;
                outDiagnostic.ChoiceId = outfit.ChoiceId;
                detail::SetMessage(outDiagnostic.Message, "Duplicate outfit choice ID in wardrobe catalog.");
                return false;
            }
        }
    }
    return true;
}

class WardrobeGeometryKernel final : public GenerationStageKernel
{
public:
    bool DidExecute = false;

    [[nodiscard]] GenerationStatus TryExecute(const GenerationStage& stage,
                                              GenerationInputProducts inputs,
                                              GenerationByteWriter& outProduct) noexcept override
    {
        if (inputs.GetSize() != 0)
        {
            return GenerationStatus::InvalidInput;
        }
        DidExecute = true;
        outProduct.Clear();
        const foundation::BorrowedView<const uint8> parameters(stage.Parameters.GetData(), stage.Parameters.GetSize());
        for (usize i = 0; i < parameters.GetSize(); ++i)
        {
            outProduct.WriteUInt8(parameters[i]);
        }
        return outProduct.HasFailed() ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
    }

    [[nodiscard]] bool IsValidProduct(const GenerationStage& stage,
                                      GenerationInputProducts inputs,
                                      foundation::BorrowedView<const uint8> product) noexcept override
    {
        if (inputs.GetSize() != 0 || product.GetSize() != stage.Parameters.GetSize())
        {
            return false;
        }
        for (usize i = 0; i < product.GetSize(); ++i)
        {
            if (product[i] != stage.Parameters[i])
            {
                return false;
            }
        }
        return true;
    }
};

class WardrobeBindingKernel final : public GenerationStageKernel
{
public:
    bool DidExecute = false;

    [[nodiscard]] GenerationStatus TryExecute(const GenerationStage& stage,
                                              GenerationInputProducts inputs,
                                              GenerationByteWriter& outProduct) noexcept override
    {
        if (inputs.GetSize() != 1)
        {
            return GenerationStatus::InvalidInput;
        }
        DidExecute = true;
        outProduct.Clear();
        outProduct.WriteDigest(ComputeGenerationDigest(inputs[0]));
        const foundation::BorrowedView<const uint8> parameters(stage.Parameters.GetData(), stage.Parameters.GetSize());
        for (usize i = 0; i < parameters.GetSize(); ++i)
        {
            outProduct.WriteUInt8(parameters[i]);
        }
        return outProduct.HasFailed() ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
    }

    [[nodiscard]] bool IsValidProduct(const GenerationStage& stage,
                                      GenerationInputProducts inputs,
                                      foundation::BorrowedView<const uint8> product) noexcept override
    {
        if (inputs.GetSize() != 1 || product.GetSize() != GENERATION_DIGEST_BYTES + stage.Parameters.GetSize())
        {
            return false;
        }
        GenerationByteReader reader(product);
        const GenerationDigest expectedDigest = ComputeGenerationDigest(inputs[0]);
        const GenerationDigest recordedDigest = reader.ReadDigest();
        if (reader.HasFailed() || recordedDigest != expectedDigest)
        {
            return false;
        }
        for (usize i = 0; i < stage.Parameters.GetSize(); ++i)
        {
            if (product[GENERATION_DIGEST_BYTES + i] != stage.Parameters[i])
            {
                return false;
            }
        }
        return true;
    }
};

[[nodiscard]] GenerationStatus CopyWriterBytes(const GenerationByteWriter& writer,
                                               foundation::Array<uint8>& outBytes) noexcept
{
    const foundation::BorrowedView<const uint8> view = writer.GetBytes();
    outBytes.Clear();
    if (outBytes.TryEnsureCapacity(view.GetSize()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize i = 0; i < view.GetSize(); ++i)
    {
        if (outBytes.TryAdd(view[i]) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    return GenerationStatus::Success;
}

[[nodiscard]] bool ValidateAndBuildWardrobe(const WardrobeCatalog& catalog,
                                            uint32 requestedChoiceId,
                                            foundation::BorrowedView<const WardrobeOverride> overrides,
                                            ResolvedWardrobe& outResolved,
                                            GenerationByteWriter& outGeometryParameters,
                                            GenerationByteWriter& outBindingParameters,
                                            WardrobeDiagnostic& outDiagnostic,
                                            GenerationStatus& outStatus) noexcept
{
    outDiagnostic = {};
    outStatus = GenerationStatus::InvalidInput;
    if (ValidateCatalogLimitsAndUniqueness(catalog, outDiagnostic) == false)
    {
        return false;
    }
    if (overrides.IsValid() == false)
    {
        outDiagnostic.Kind = WardrobeIssueKind::LimitExceeded;
        outDiagnostic.ChoiceId = requestedChoiceId;
        detail::SetMessage(outDiagnostic.Message, "Wardrobe overrides view is invalid.");
        return false;
    }
    if (overrides.GetSize() > MAX_WARDROBE_SLOTS)
    {
        outDiagnostic.Kind = WardrobeIssueKind::LimitExceeded;
        outDiagnostic.ChoiceId = requestedChoiceId;
        detail::SetMessage(outDiagnostic.Message, "Wardrobe overrides exceed MAX_WARDROBE_SLOTS.");
        return false;
    }
    for (usize i = 0; i < overrides.GetSize(); ++i)
    {
        for (usize j = i + 1; j < overrides.GetSize(); ++j)
        {
            if (overrides[i].SlotId == overrides[j].SlotId)
            {
                outDiagnostic.Kind = WardrobeIssueKind::DuplicateId;
                outDiagnostic.ChoiceId = requestedChoiceId;
                outDiagnostic.SlotId = overrides[i].SlotId;
                detail::SetMessage(outDiagnostic.Message, "Duplicate slot override supplied.");
                return false;
            }
        }
    }

    const OutfitChoice* outfitOrNull = FindOutfit(catalog, requestedChoiceId);
    bool isFallback = false;
    if (outfitOrNull == nullptr)
    {
        if (catalog.FallbackChoiceId != 0)
        {
            outfitOrNull = FindOutfit(catalog, catalog.FallbackChoiceId);
            isFallback = outfitOrNull != nullptr;
        }
        if (outfitOrNull == nullptr)
        {
            outDiagnostic.Kind = WardrobeIssueKind::MissingChoice;
            outDiagnostic.ChoiceId = requestedChoiceId;
            detail::SetMessage(outDiagnostic.Message, "Outfit choice not found and no valid fallback is authored.");
            return false;
        }
    }
    const OutfitChoice& outfit = *outfitOrNull;
    if ((outfit.RequiredRigMask & catalog.RigCompatibilityMask) == 0)
    {
        outDiagnostic.Kind = WardrobeIssueKind::IncompatibleRig;
        outDiagnostic.ChoiceId = outfit.ChoiceId;
        detail::SetMessage(outDiagnostic.Message, "Outfit choice is incompatible with this character rig family.");
        return false;
    }
    if (outfit.Slots.IsEmpty())
    {
        outDiagnostic.Kind = WardrobeIssueKind::InvalidSlot;
        outDiagnostic.ChoiceId = outfit.ChoiceId;
        detail::SetMessage(outDiagnostic.Message, "Outfit choice selects no internal slots.");
        return false;
    }

    foundation::Array<usize> slotOrder;
    if (slotOrder.TryEnsureCapacity(outfit.Slots.GetSize()) == false)
    {
        outStatus = GenerationStatus::OutOfMemory;
        return false;
    }
    for (usize i = 0; i < outfit.Slots.GetSize(); ++i)
    {
        if (slotOrder.TryAdd(i) == false)
        {
            outStatus = GenerationStatus::OutOfMemory;
            return false;
        }
    }
    SortSlotSelections(slotOrder, outfit.Slots);

    foundation::Array<PartSocketAttachment> attachments;
    if (attachments.TryEnsureCapacity(slotOrder.GetSize()) == false)
    {
        outStatus = GenerationStatus::OutOfMemory;
        return false;
    }

    ResolvedWardrobe resolved;
    resolved.ChoiceId = outfit.ChoiceId;
    resolved.RequestedChoiceId = requestedChoiceId;
    resolved.HasUsedFallback = isFallback;
    if (resolved.Bindings.TryEnsureCapacity(slotOrder.GetSize()) == false)
    {
        outStatus = GenerationStatus::OutOfMemory;
        return false;
    }

    outGeometryParameters.Clear();
    outGeometryParameters.WriteUInt32(WARDROBE_ASSEMBLY_VERSION);
    outGeometryParameters.WriteUInt32(outfit.ChoiceId);
    outGeometryParameters.WriteUInt32(static_cast<uint32>(slotOrder.GetSize()));

    outBindingParameters.Clear();
    outBindingParameters.WriteUInt32(WARDROBE_ASSEMBLY_VERSION);
    outBindingParameters.WriteUInt32(outfit.ChoiceId);
    outBindingParameters.WriteUInt32(static_cast<uint32>(slotOrder.GetSize()));

    foundation::Array<uint32> uniqueMeshes;
    foundation::Array<uint32> uniqueTextures;
    WardrobeCostSummary cost;
    cost.ChoiceId = outfit.ChoiceId;

    for (usize i = 0; i < slotOrder.GetSize(); ++i)
    {
        const OutfitSlotSelection& selection = outfit.Slots[slotOrder[i]];
        if (selection.SlotId == 0)
        {
            outDiagnostic.Kind = WardrobeIssueKind::InvalidSlot;
            outDiagnostic.ChoiceId = outfit.ChoiceId;
            detail::SetMessage(outDiagnostic.Message, "Outfit contains a zero slot ID.");
            return false;
        }
        if (i > 0 && outfit.Slots[slotOrder[i - 1]].SlotId == selection.SlotId)
        {
            outDiagnostic.Kind = WardrobeIssueKind::DuplicateId;
            outDiagnostic.ChoiceId = outfit.ChoiceId;
            outDiagnostic.SlotId = selection.SlotId;
            detail::SetMessage(outDiagnostic.Message, "Outfit selects the same internal slot more than once.");
            return false;
        }
        const WardrobePart* partOrNull = FindPart(catalog, selection.PartId);
        if (partOrNull == nullptr)
        {
            outDiagnostic.Kind = WardrobeIssueKind::MissingPart;
            outDiagnostic.ChoiceId = outfit.ChoiceId;
            outDiagnostic.SlotId = selection.SlotId;
            outDiagnostic.PartId = selection.PartId;
            detail::SetMessage(outDiagnostic.Message, "Selected wardrobe part is missing from catalog.");
            return false;
        }
        const WardrobePart& part = *partOrNull;
        if (part.SlotId != selection.SlotId)
        {
            outDiagnostic.Kind = WardrobeIssueKind::PartSocketMismatch;
            outDiagnostic.ChoiceId = outfit.ChoiceId;
            outDiagnostic.SlotId = selection.SlotId;
            outDiagnostic.PartId = part.PartId;
            outDiagnostic.SocketId = part.SocketId;
            detail::SetMessage(outDiagnostic.Message, "Part belongs to a different internal slot.");
            return false;
        }
        if ((part.RigCompatibilityMask & catalog.RigCompatibilityMask) == 0)
        {
            outDiagnostic.Kind = WardrobeIssueKind::IncompatibleRig;
            outDiagnostic.ChoiceId = outfit.ChoiceId;
            outDiagnostic.SlotId = selection.SlotId;
            outDiagnostic.PartId = part.PartId;
            outDiagnostic.SocketId = part.SocketId;
            detail::SetMessage(outDiagnostic.Message, "Selected part is incompatible with the target rig.");
            return false;
        }

        PartSocketAttachment attachment;
        attachment.PartId = part.PartId;
        attachment.SocketId = part.SocketId;
        attachment.TypeId = part.SocketTypeId;
        attachment.LocalOffset = part.LocalOffset;
        attachment.ClearanceRadiusMetres = part.ClearanceRadiusMetres;
        attachment.CompatibilityMask = part.RigCompatibilityMask;
        if (attachments.TryAdd(attachment) == false)
        {
            outStatus = GenerationStatus::OutOfMemory;
            return false;
        }

        const SocketDescriptor* socketOrNull = FindSocket(catalog, part.SocketId);
        if (socketOrNull == nullptr)
        {
            outDiagnostic.Kind = WardrobeIssueKind::MissingSocket;
            outDiagnostic.ChoiceId = outfit.ChoiceId;
            outDiagnostic.SlotId = selection.SlotId;
            outDiagnostic.PartId = part.PartId;
            outDiagnostic.SocketId = part.SocketId;
            detail::SetMessage(outDiagnostic.Message, "Part references a missing rig socket.");
            return false;
        }

        outGeometryParameters.WriteUInt32(selection.SlotId);
        outGeometryParameters.WriteUInt32(part.PartId);
        outGeometryParameters.WriteUInt32(part.SocketId);
        outGeometryParameters.WriteUInt32(socketOrNull->TypeId);
        WriteSocketFrame(outGeometryParameters, socketOrNull->LocalFrame);
        outGeometryParameters.WriteUInt32(part.MeshId);
        outGeometryParameters.WriteUInt32(part.VertexCount);
        outGeometryParameters.WriteUInt64(part.GeometryBytes);
        WriteSocketFrame(outGeometryParameters, part.LocalOffset);

        uint32 materialId = 0;
        MaterialSourceKind materialSource = MaterialSourceKind::InheritedShared;
        bool hasExplicitOverride = false;
        for (usize j = 0; j < overrides.GetSize(); ++j)
        {
            if (overrides[j].SlotId == selection.SlotId)
            {
                if (overrides[j].MaterialId != 0)
                {
                    materialId = overrides[j].MaterialId;
                    materialSource = MaterialSourceKind::ExplicitOverride;
                    hasExplicitOverride = true;
                }
                break;
            }
        }
        if (hasExplicitOverride == false)
        {
            if (selection.OverrideMaterialId != 0)
            {
                materialId = selection.OverrideMaterialId;
                materialSource = MaterialSourceKind::ExplicitOverride;
            }
            else if (outfit.SharedMaterialId != 0)
            {
                materialId = outfit.SharedMaterialId;
                materialSource = MaterialSourceKind::InheritedShared;
            }
            else
            {
                materialId = part.DefaultMaterialId;
                materialSource = MaterialSourceKind::PartDefault;
            }
        }

        const WardrobeMaterial* materialOrNull = FindMaterial(catalog, materialId);
        if (materialOrNull == nullptr)
        {
            outDiagnostic.Kind = WardrobeIssueKind::MissingMaterial;
            outDiagnostic.ChoiceId = outfit.ChoiceId;
            outDiagnostic.SlotId = selection.SlotId;
            outDiagnostic.PartId = part.PartId;
            outDiagnostic.SocketId = part.SocketId;
            outDiagnostic.MaterialId = materialId;
            PopulateCompatibleMaterials(catalog, part, outDiagnostic);
            FormatMissingMaterialMessage(outDiagnostic, "Missing material binding");
            return false;
        }
        if ((materialOrNull->CompatibilityMask & part.MaterialCompatibilityMask) == 0)
        {
            outDiagnostic.Kind = WardrobeIssueKind::IncompatibleMaterial;
            outDiagnostic.ChoiceId = outfit.ChoiceId;
            outDiagnostic.SlotId = selection.SlotId;
            outDiagnostic.PartId = part.PartId;
            outDiagnostic.SocketId = part.SocketId;
            outDiagnostic.MaterialId = materialId;
            PopulateCompatibleMaterials(catalog, part, outDiagnostic);
            FormatMissingMaterialMessage(outDiagnostic, "Incompatible material binding");
            return false;
        }

        cost.TotalVertexCount += part.VertexCount;
        if (ContainsUInt32(uniqueMeshes, part.MeshId) == false)
        {
            if (uniqueMeshes.TryAdd(part.MeshId) == false)
            {
                outStatus = GenerationStatus::OutOfMemory;
                return false;
            }
            ++cost.UniqueMeshCount;
            cost.UniqueVertexCount += part.VertexCount;
            cost.UniqueGeometryBytes += part.GeometryBytes;
        }

        for (uint32 textureIndex = 0; textureIndex < materialOrNull->TextureCount; ++textureIndex)
        {
            const uint32 textureId = materialOrNull->TextureIds[textureIndex];
            if (textureId == 0 || ContainsUInt32(uniqueTextures, textureId))
            {
                continue;
            }
            const WardrobeTexture* textureOrNull = FindTexture(catalog, textureId);
            if (textureOrNull == nullptr)
            {
                outDiagnostic.Kind = WardrobeIssueKind::MissingMaterial;
                outDiagnostic.ChoiceId = outfit.ChoiceId;
                outDiagnostic.SlotId = selection.SlotId;
                outDiagnostic.PartId = part.PartId;
                outDiagnostic.SocketId = part.SocketId;
                outDiagnostic.MaterialId = materialId;
                PopulateCompatibleMaterials(catalog, part, outDiagnostic);
                FormatMissingMaterialMessage(outDiagnostic, "Material references missing texture");
                return false;
            }
            if (uniqueTextures.TryAdd(textureId) == false)
            {
                outStatus = GenerationStatus::OutOfMemory;
                return false;
            }
            ++cost.UniqueTextureCount;
            cost.UniqueTextureBytes += textureOrNull->ByteSize;
        }

        ResolvedSlotBinding binding;
        binding.SlotId = selection.SlotId;
        binding.PartId = part.PartId;
        binding.SocketId = part.SocketId;
        binding.MeshId = part.MeshId;
        binding.MaterialId = materialId;
        binding.MaterialSource = materialSource;
        binding.IsSharedPart = IsPartSharedAcrossOutfits(catalog, part.PartId);
        binding.VertexCount = part.VertexCount;
        binding.GeometryBytes = part.GeometryBytes;
        if (resolved.Bindings.TryAdd(binding) == false)
        {
            outStatus = GenerationStatus::OutOfMemory;
            return false;
        }

        outBindingParameters.WriteUInt32(binding.SlotId);
        outBindingParameters.WriteUInt32(binding.PartId);
        outBindingParameters.WriteUInt32(binding.MaterialId);
        outBindingParameters.WriteUInt8(static_cast<uint8>(binding.MaterialSource));
        outBindingParameters.WriteUInt8(binding.IsSharedPart ? 1U : 0U);
    }

    SocketDiagnostic socketDiagnostic;
    if (TryValidateSocketAttachments({catalog.Sockets.GetData(), catalog.Sockets.GetSize()},
                                     {attachments.GetData(), attachments.GetSize()},
                                     true,
                                     socketDiagnostic) == false)
    {
        outDiagnostic.Kind = socketDiagnostic.Issue == SocketIssue::MissingSocket ? WardrobeIssueKind::MissingSocket
                                                                                  : WardrobeIssueKind::SocketClearance;
        outDiagnostic.ChoiceId = outfit.ChoiceId;
        outDiagnostic.PartId = socketDiagnostic.PartId;
        outDiagnostic.SocketId = socketDiagnostic.SocketId;
        detail::SetMessage(outDiagnostic.Message,
                           socketDiagnostic.Issue == SocketIssue::MissingSocket
                               ? "Part references a missing rig socket."
                               : "Part attachment or clearance validation failed.");
        outStatus = socketDiagnostic.Issue == SocketIssue::ClearanceOverlap ? GenerationStatus::ConstraintFailed
                                                                            : GenerationStatus::InvalidInput;
        return false;
    }

    cost.TotalUniqueBytes = cost.UniqueGeometryBytes + cost.UniqueTextureBytes;
    resolved.Cost = cost;
    if (outGeometryParameters.HasFailed() || outBindingParameters.HasFailed())
    {
        outStatus = GenerationStatus::OutOfMemory;
        return false;
    }
    outResolved = static_cast<ResolvedWardrobe&&>(resolved);
    outStatus = GenerationStatus::Success;
    return true;
}
} // namespace

GenerationStatus TryResolveWardrobeChoice(const WardrobeCatalog& catalog,
                                          uint32 choiceId,
                                          foundation::BorrowedView<const WardrobeOverride> overrides,
                                          GenerationCacheStore& inoutCache,
                                          ResolvedWardrobe& outResolved,
                                          WardrobeDiagnostic& outDiagnostic,
                                          WardrobeCookStats* statsOrNull) noexcept
{
    ResolvedWardrobe resolved;
    GenerationByteWriter geometryParameters;
    GenerationByteWriter bindingParameters;
    GenerationStatus status = GenerationStatus::InvalidInput;
    if (ValidateAndBuildWardrobe(catalog,
                                 choiceId,
                                 overrides,
                                 resolved,
                                 geometryParameters,
                                 bindingParameters,
                                 outDiagnostic,
                                 status) == false)
    {
        return status;
    }

    WardrobeGeometryKernel geometryKernel;
    WardrobeBindingKernel bindingKernel;

    GenerationStage geometryStage;
    geometryStage.Scope = WARDROBE_SCOPE_ID;
    geometryStage.Stage = WARDROBE_GEOMETRY_STAGE_ID;
    geometryStage.Operator = WARDROBE_GEOMETRY_OPERATOR;
    geometryStage.OperatorVersion = WARDROBE_ASSEMBLY_VERSION;
    geometryStage.Schema = WARDROBE_GEOMETRY_SCHEMA;
    geometryStage.KernelOrNull = &geometryKernel;
    status = CopyWriterBytes(geometryParameters, geometryStage.Parameters);
    if (status != GenerationStatus::Success)
    {
        return status;
    }

    GenerationStage bindingStage;
    bindingStage.Scope = WARDROBE_SCOPE_ID;
    bindingStage.Stage = WARDROBE_BINDING_STAGE_ID;
    bindingStage.Operator = WARDROBE_BINDING_OPERATOR;
    bindingStage.OperatorVersion = WARDROBE_ASSEMBLY_VERSION;
    bindingStage.Schema = WARDROBE_BINDING_SCHEMA;
    bindingStage.KernelOrNull = &bindingKernel;
    if (bindingStage.Inputs.TryAdd(0) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    status = CopyWriterBytes(bindingParameters, bindingStage.Parameters);
    if (status != GenerationStatus::Success)
    {
        return status;
    }

    foundation::Array<GenerationStage> stages;
    if (stages.TryEnsureCapacity(2) == false || stages.TryAdd(static_cast<GenerationStage&&>(geometryStage)) == false ||
        stages.TryAdd(static_cast<GenerationStage&&>(bindingStage)) == false)
    {
        return GenerationStatus::OutOfMemory;
    }

    GenerationCoordinator coordinator(inoutCache);
    GenerationCandidate candidate;
    GenerationTrace trace(stages.GetSize());
    const foundation::BorrowedView<const GenerationStage> plan(stages.GetData(), stages.GetSize());
    status = coordinator.TryBeginCandidate(plan, candidate);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    status = coordinator.TryRequestScope(plan, WARDROBE_SCOPE_ID, trace, candidate);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    status = coordinator.TryPublish(candidate);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const GenerationManifest& manifest = coordinator.GetAccepted();
    if (manifest.Products.GetSize() != 2)
    {
        return GenerationStatus::InvalidInput;
    }
    resolved.GeometryDigest = manifest.Products[0].Output;
    resolved.BindingDigest = manifest.Products[1].Output;
    resolved.ManifestDigest = manifest.Digest;
    if (statsOrNull != nullptr)
    {
        statsOrNull->DidExecuteGeometry = geometryKernel.DidExecute;
        statsOrNull->DidExecuteBindings = bindingKernel.DidExecute;
    }
    outResolved = static_cast<ResolvedWardrobe&&>(resolved);
    outDiagnostic = {};
    return GenerationStatus::Success;
}

GenerationStatus TryEvaluateAllOutfitCosts(const WardrobeCatalog& catalog,
                                           foundation::Array<WardrobeCostSummary>& outCosts,
                                           uint32& outWorstChoiceId,
                                           WardrobeDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    foundation::Array<WardrobeCostSummary> summaries;
    if (summaries.TryEnsureCapacity(catalog.Outfits.GetSize()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    constexpr usize LOCAL_CACHE_MAX_ENTRIES = 128;
    constexpr usize LOCAL_CACHE_MAX_BYTES = usize{1} << 20U;
    MemoryGenerationCacheStore localCache({LOCAL_CACHE_MAX_ENTRIES, LOCAL_CACHE_MAX_BYTES});
    uint32 worstChoiceId = 0;
    uint64 worstBytes = 0;
    for (usize i = 0; i < catalog.Outfits.GetSize(); ++i)
    {
        ResolvedWardrobe resolved;
        const GenerationStatus status = TryResolveWardrobeChoice(catalog,
                                                                 catalog.Outfits[i].ChoiceId,
                                                                 {},
                                                                 localCache,
                                                                 resolved,
                                                                 outDiagnostic,
                                                                 nullptr);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        if (summaries.TryAdd(resolved.Cost) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        if (worstChoiceId == 0 || resolved.Cost.TotalUniqueBytes > worstBytes ||
            (resolved.Cost.TotalUniqueBytes == worstBytes && resolved.Cost.ChoiceId < worstChoiceId))
        {
            worstChoiceId = resolved.Cost.ChoiceId;
            worstBytes = resolved.Cost.TotalUniqueBytes;
        }
    }
    // Sort in ascending ChoiceId order for deterministic output.
    for (usize i = 1; i < summaries.GetSize(); ++i)
    {
        const WardrobeCostSummary key = summaries[i];
        usize j = i;
        while (j > 0 && summaries[j - 1].ChoiceId > key.ChoiceId)
        {
            summaries[j] = summaries[j - 1];
            --j;
        }
        summaries[j] = key;
    }
    outCosts = static_cast<foundation::Array<WardrobeCostSummary>&&>(summaries);
    outWorstChoiceId = worstChoiceId;
    return GenerationStatus::Success;
}

GenerationStatus TryWriteWardrobeBinary(const ResolvedWardrobe& resolved, GenerationByteWriter& outWriter) noexcept
{
    outWriter.Clear();
    outWriter.WriteUInt32(WARDROBE_BINARY_MAGIC);
    outWriter.WriteUInt32(WARDROBE_BINARY_VERSION);
    outWriter.WriteUInt32(resolved.ChoiceId);
    outWriter.WriteUInt32(resolved.RequestedChoiceId);
    outWriter.WriteUInt8(resolved.HasUsedFallback ? 1U : 0U);
    outWriter.WriteUInt32(resolved.Cost.UniqueMeshCount);
    outWriter.WriteUInt32(resolved.Cost.UniqueTextureCount);
    outWriter.WriteUInt64(resolved.Cost.TotalVertexCount);
    outWriter.WriteUInt64(resolved.Cost.UniqueVertexCount);
    outWriter.WriteUInt64(resolved.Cost.UniqueGeometryBytes);
    outWriter.WriteUInt64(resolved.Cost.UniqueTextureBytes);
    outWriter.WriteUInt64(resolved.Cost.TotalUniqueBytes);
    outWriter.WriteDigest(resolved.GeometryDigest);
    outWriter.WriteDigest(resolved.BindingDigest);
    outWriter.WriteDigest(resolved.ManifestDigest);
    outWriter.WriteUInt32(static_cast<uint32>(resolved.Bindings.GetSize()));
    for (usize i = 0; i < resolved.Bindings.GetSize(); ++i)
    {
        const ResolvedSlotBinding& binding = resolved.Bindings[i];
        outWriter.WriteUInt32(binding.SlotId);
        outWriter.WriteUInt32(binding.PartId);
        outWriter.WriteUInt32(binding.SocketId);
        outWriter.WriteUInt32(binding.MeshId);
        outWriter.WriteUInt32(binding.MaterialId);
        outWriter.WriteUInt8(static_cast<uint8>(binding.MaterialSource));
        outWriter.WriteUInt8(binding.IsSharedPart ? 1U : 0U);
        outWriter.WriteUInt32(binding.VertexCount);
        outWriter.WriteUInt64(binding.GeometryBytes);
    }
    if (outWriter.HasFailed())
    {
        return GenerationStatus::OutOfMemory;
    }
    // Trailing integrity digest covers magic through the final binding field so any tampered byte is rejected.
    const GenerationDigest payloadDigest = outWriter.ComputeDigest();
    outWriter.WriteDigest(payloadDigest);
    return outWriter.HasFailed() ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
}

GenerationStatus TryReadWardrobeBinary(foundation::BorrowedView<const uint8> bytes,
                                       ResolvedWardrobe& outResolved) noexcept
{
    if (bytes.IsValid() == false || bytes.GetSize() < GENERATION_DIGEST_BYTES)
    {
        return GenerationStatus::InvalidInput;
    }
    const usize payloadSize = bytes.GetSize() - GENERATION_DIGEST_BYTES;
    const GenerationDigest computedDigest =
        ComputeGenerationDigest(foundation::BorrowedView<const uint8>(bytes.GetDataOrNull(), payloadSize));
    GenerationByteReader reader(bytes);
    const uint32 magic = reader.ReadUInt32();
    const uint32 version = reader.ReadUInt32();
    if (reader.HasFailed() || magic != WARDROBE_BINARY_MAGIC || version != WARDROBE_BINARY_VERSION)
    {
        return GenerationStatus::InvalidInput;
    }
    ResolvedWardrobe resolved;
    resolved.ChoiceId = reader.ReadUInt32();
    resolved.RequestedChoiceId = reader.ReadUInt32();
    const uint8 usedFallbackByte = reader.ReadUInt8();
    resolved.HasUsedFallback = usedFallbackByte != 0;
    resolved.Cost.ChoiceId = resolved.ChoiceId;
    resolved.Cost.UniqueMeshCount = reader.ReadUInt32();
    resolved.Cost.UniqueTextureCount = reader.ReadUInt32();
    resolved.Cost.TotalVertexCount = reader.ReadUInt64();
    resolved.Cost.UniqueVertexCount = reader.ReadUInt64();
    resolved.Cost.UniqueGeometryBytes = reader.ReadUInt64();
    resolved.Cost.UniqueTextureBytes = reader.ReadUInt64();
    resolved.Cost.TotalUniqueBytes = reader.ReadUInt64();
    resolved.GeometryDigest = reader.ReadDigest();
    resolved.BindingDigest = reader.ReadDigest();
    resolved.ManifestDigest = reader.ReadDigest();
    const uint32 bindingCount = reader.ReadUInt32();
    if (reader.HasFailed() || bindingCount > MAX_WARDROBE_SLOTS)
    {
        return GenerationStatus::InvalidInput;
    }
    if (resolved.Bindings.TryEnsureCapacity(bindingCount) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (uint32 i = 0; i < bindingCount; ++i)
    {
        ResolvedSlotBinding binding;
        binding.SlotId = reader.ReadUInt32();
        binding.PartId = reader.ReadUInt32();
        binding.SocketId = reader.ReadUInt32();
        binding.MeshId = reader.ReadUInt32();
        binding.MaterialId = reader.ReadUInt32();
        const uint8 sourceByte = reader.ReadUInt8();
        const uint8 sharedByte = reader.ReadUInt8();
        if (sourceByte > static_cast<uint8>(MaterialSourceKind::ExplicitOverride))
        {
            return GenerationStatus::InvalidInput;
        }
        binding.MaterialSource = static_cast<MaterialSourceKind>(sourceByte);
        binding.IsSharedPart = sharedByte != 0;
        binding.VertexCount = reader.ReadUInt32();
        binding.GeometryBytes = reader.ReadUInt64();
        if (reader.HasFailed() || resolved.Bindings.TryAdd(binding) == false)
        {
            return GenerationStatus::InvalidInput;
        }
    }
    const GenerationDigest storedPayloadDigest = reader.ReadDigest();
    if (reader.HasFailed() || reader.IsAtEnd() == false || storedPayloadDigest != computedDigest)
    {
        return GenerationStatus::InvalidInput;
    }
    outResolved = static_cast<ResolvedWardrobe&&>(resolved);
    return GenerationStatus::Success;
}
} // namespace ludus::content::procedural
