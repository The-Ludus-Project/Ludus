#include "internal/kit_merge.h"

#include <ludus/foundation/math/scalar.hpp>

#include <utility>

namespace ludus::content::environment_pack
{
namespace
{
class KitMerger final
{
public:
    KitMerger(foundation::Array<PackContents>& inoutPacks, FindingCollector& inoutFindings) noexcept
        : mPacks(inoutPacks), mFindings(inoutFindings)
    {
    }

    [[nodiscard]] bool Merge(KitSources projectKits, MergedKit& outKit) noexcept
    {
        const foundation::StringStatus idStatus = mMerged.Kit.Id.TryAssign("environment");
        static_cast<void>(idStatus);
        for (usize pack = 0; pack < mPacks.GetSize(); ++pack)
        {
            if (add(pack, mPacks[pack].Kits) == false)
            {
                return false;
            }
        }
        if (add(PROJECT_OWNER, projectKits) == false || checkCounts() == false || mFindings.IsOk() == false)
        {
            return false;
        }
        for (usize i = 0; i < mMerged.Kit.Pieces.GetSize(); ++i)
        {
            setProvider(mMerged.PieceProviders[i]);
            CheckKitPiece(mMerged.Kit, mMerged.Kit.Pieces[i], mFindings);
        }
        if (mFindings.IsOk() == true)
        {
            placeAssemblies();
        }
        mFindings.SetPack({});
        if (mFindings.IsOk() == false)
        {
            return false;
        }
        outKit = std::move(mMerged);
        return true;
    }

private:
    void setProvider(usize provider) noexcept
    {
        mFindings.SetPack(provider == PROJECT_OWNER ? PackIdentifier{} : mPacks[provider].GetManifest().Id);
    }

    [[nodiscard]] std::string_view getProviderName(usize provider) const noexcept
    {
        return provider == PROJECT_OWNER ? std::string_view("the project")
                                         : mPacks[provider].GetManifest().Id.GetView();
    }

    [[nodiscard]] bool add(usize provider, KitSources& inoutSources) noexcept
    {
        for (ConstructionKit& kit : inoutSources.Kits)
        {
            for (KitConnector& connector : kit.Connectors)
            {
                if (addConnector(provider, connector) == false)
                {
                    return false;
                }
            }
            if (addAll(provider, "surfaces", "surface", kit.Surfaces, mMerged.Kit.Surfaces, mMerged.SurfaceProviders) ==
                    false ||
                addAll(provider, "pieces", "piece", kit.Pieces, mMerged.Kit.Pieces, mMerged.PieceProviders) == false)
            {
                return false;
            }
        }
        return addAll(provider,
                      "assemblies",
                      "assembly",
                      inoutSources.Assemblies,
                      mMerged.Assemblies,
                      mMerged.AssemblyProviders);
    }

    /// Append an element with its provider.
    template <typename ElementType>
    [[nodiscard]] bool append(usize provider,
                              ElementType& inoutElement,
                              foundation::Array<ElementType>& inoutItems,
                              foundation::Array<usize>& inoutProviders) noexcept
    {
        if (inoutItems.TryAdd(std::move(inoutElement)) == false || inoutProviders.TryAdd(provider) == false)
        {
            mFindings.FailAllocation();
            return false;
        }
        return true;
    }

    [[nodiscard]] bool addConnector(usize provider, KitConnector& inoutConnector) noexcept
    {
        const usize index = FindById(mMerged.Kit.Connectors, inoutConnector.Id.GetView());
        if (index == mMerged.Kit.Connectors.GetSize())
        {
            return append(provider, inoutConnector, mMerged.Kit.Connectors, mMerged.ConnectorProviders);
        }
        const KitConnector& existing = mMerged.Kit.Connectors[index];
        if (foundation::math::Abs(existing.WidthMetres - inoutConnector.WidthMetres) > KIT_JOINT_TOLERANCE_METRES ||
            foundation::math::Abs(existing.ClearHeightMetres - inoutConnector.ClearHeightMetres) >
                KIT_JOINT_TOLERANCE_METRES)
        {
            setProvider(provider);
            mFindings.Reject(PackFindingCode::IncompatibleConnector,
                             {"connectors[", inoutConnector.Id, "]"},
                             {"The connector is ",
                              FormatDecimal(inoutConnector.WidthMetres),
                              " x ",
                              FormatDecimal(inoutConnector.ClearHeightMetres),
                              " m here and ",
                              FormatDecimal(existing.WidthMetres),
                              " x ",
                              FormatDecimal(existing.ClearHeightMetres),
                              " m in ",
                              getProviderName(mMerged.ConnectorProviders[index]),
                              "."},
                             {"Use the same dimensions, or give this connector another ID."});
        }
        return true;
    }

    template <typename ElementType>
    [[nodiscard]] bool addAll(usize provider,
                              std::string_view list,
                              std::string_view kind,
                              // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): moved from, then moved to.
                              foundation::Array<ElementType>& inoutSource,
                              foundation::Array<ElementType>& inoutItems,
                              foundation::Array<usize>& inoutProviders) noexcept
    {
        for (ElementType& element : inoutSource)
        {
            const usize index = FindById(inoutItems, element.Id.GetView());
            if (index == inoutItems.GetSize())
            {
                if (append(provider, element, inoutItems, inoutProviders) == false)
                {
                    return false;
                }
            }
            else if (provider != PROJECT_OWNER || inoutProviders[index] == PROJECT_OWNER)
            {
                setProvider(provider);
                mFindings.Reject(PackFindingCode::DuplicateIdentifier,
                                 {list, "[", element.Id, "]"},
                                 {getProviderName(provider),
                                  " and ",
                                  getProviderName(inoutProviders[index]),
                                  " both provide the ",
                                  kind,
                                  " '",
                                  element.Id,
                                  "'."},
                                 {"Rename or remove one of the two, or select one of the packs."});
            }
            else
            {
                replace(index, element, inoutItems, inoutProviders);
            }
        }
        return true;
    }

    /// Put a project definition in the place of a pack's.
    template <typename ElementType>
    void replace(usize index,
                 ElementType& inoutElement,
                 foundation::Array<ElementType>& inoutItems,
                 foundation::Array<usize>& inoutProviders) noexcept
    {
        if constexpr (std::is_same_v<ElementType, KitPiece>)
        {
            setProvider(PROJECT_OWNER);
            CheckSameSockets(inoutItems[index], inoutElement, "replacement", mFindings);
        }
        inoutItems[index] = std::move(inoutElement);
        inoutProviders[index] = PROJECT_OWNER;
    }

    /// The generated files must stay within the limits their readers accept.
    [[nodiscard]] bool checkCounts() noexcept
    {
        struct Count final
        {
            std::string_view Name;
            usize Size;
            usize Maximum;
        };
        mFindings.SetPack({});
        for (const Count& count : {Count{"connectors", mMerged.Kit.Connectors.GetSize(), MAX_KIT_CONNECTORS},
                                   Count{"surfaces", mMerged.Kit.Surfaces.GetSize(), MAX_KIT_SURFACES},
                                   Count{"pieces", mMerged.Kit.Pieces.GetSize(), MAX_KIT_PIECES},
                                   Count{"assemblies", mMerged.Assemblies.GetSize(), MAX_PACK_ASSEMBLIES}})
        {
            if (count.Size > count.Maximum)
            {
                mFindings.Reject(
                    PackFindingCode::InvalidValue,
                    {count.Name},
                    {"The selected kits have ", count.Size, " ", count.Name, "; the limit is ", count.Maximum, "."},
                    {"Select fewer kit packs."});
                return false;
            }
        }
        return true;
    }

    /// Place every assembly, so a connector that does not fit is reported before anything is installed.
    void placeAssemblies() noexcept
    {
        for (usize i = 0; i < mMerged.Assemblies.GetSize(); ++i)
        {
            const KitAssembly& assembly = mMerged.Assemblies[i];
            PackFindings findings{};
            KitLayout layout{};
            PackBindingPath source{};
            AssignParts(source, {"assemblies[", assembly.Id, "]"});
            setProvider(mMerged.AssemblyProviders[i]);
            if (PlaceKitAssembly(mMerged.Kit, assembly, layout, findings) == PackStatus::AllocationFailed)
            {
                mFindings.FailAllocation();
            }
            mFindings.Append(findings, source.GetView());
        }
    }

    foundation::Array<PackContents>& mPacks;
    FindingCollector& mFindings;
    MergedKit mMerged{};
};
} // namespace

bool MergeKits(foundation::Array<PackContents>& inoutPacks,
               KitSources projectKits,
               MergedKit& outKit,
               FindingCollector& inoutFindings) noexcept
{
    KitMerger merger(inoutPacks, inoutFindings);
    return merger.Merge(std::move(projectKits), outKit);
}
} // namespace ludus::content::environment_pack
