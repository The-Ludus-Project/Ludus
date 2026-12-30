#include <ludus/content/environment_pack/environment_install.h>

#include "internal/environment_plan.h"
#include "internal/kit_merge.h"
#include "internal/pack_audio.h"

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/containers/sort.hpp>

#include <utility>

namespace ludus::content::environment_pack
{
namespace
{
constexpr std::string_view MESH_KIND = "mesh";
constexpr std::string_view MATERIAL_KIND = "material";
constexpr std::string_view AUDIO_PREFIX = "audio/";
constexpr std::string_view RESOLVED_PALETTE_ID = "environment";

/// Bindings and generated files of one project over its selected packs.
class Resolver final
{
public:
    Resolver(std::string_view projectRoot, const EnvironmentProject& project, FindingCollector& inoutFindings) noexcept
        : mProjectRoot(projectRoot), mProject(project), mFindings(inoutFindings)
    {
    }

    [[nodiscard]] bool Resolve(const EnvironmentPackLibrary& library,
                               EnvironmentVersionPreference preference,
                               EnvironmentResolution& outResolution) noexcept
    {
        mPlan.Profile = mProject.Profile;
        if (loadPacks(library, preference) == false || readProject() == false)
        {
            return false;
        }
        // Each step reports every finding of its own; later steps need the earlier ones to be sound.
        if (mergeDefinitions() == false || mergePalettes() == false || bindClimates() == false ||
            bindAudio() == false || bindKits() == false)
        {
            return false;
        }
        return bindLods() == true && bindMaterials() == true && verifyClosures() == true &&
               findRestrictions() == true && writeOutput(outResolution) == true;
    }

private:
    [[nodiscard]] bool check(bool isAdded) noexcept
    {
        if (isAdded == false)
        {
            mFindings.FailAllocation();
        }
        return isAdded;
    }

    void setPack(usize owner) noexcept
    {
        mFindings.SetPack(owner == PROJECT_OWNER ? PackIdentifier{} : mPlan.Packs[owner].GetManifest().Id);
    }

    [[nodiscard]] std::string_view getOwnerName(usize owner) const noexcept
    {
        return owner == PROJECT_OWNER ? std::string_view("the project") : mPlan.Packs[owner].GetManifest().Id.GetView();
    }

    [[nodiscard]] bool loadPacks(const EnvironmentPackLibrary& library,
                                 EnvironmentVersionPreference preference) noexcept
    {
        foundation::Array<const EnvironmentPackEntry*> selection;
        if (SelectPacks(mProject, library, selection, preference, mFindings) == false)
        {
            return false;
        }
        bool isOk = true;
        for (const EnvironmentPackEntry* entry : selection)
        {
            PackContents contents{};
            if (LoadPackContents(*entry, contents, mFindings) == false)
            {
                isOk = false;
                continue;
            }
            if (check(mPlan.Packs.TryAdd(std::move(contents))) == false)
            {
                return false;
            }
        }
        return isOk == true && VerifyPins(mProject, mPlan.Packs, mFindings) == true;
    }

    [[nodiscard]] bool readProject() noexcept
    {
        content::Bytes bytes;
        mFindings.SetPack({});
        bool isOk = true;
        if (mProject.Palette.Length > 0)
        {
            isOk = ReadPalette(mProjectRoot, mProject.Palette.View(), bytes, mOverrides, mFindings);
        }
        mPlan.Seed = mProject.Seed;
        if (ApplyPresetSources(mProject, mPlan.Packs, mOverrides, mPlan.Recipe, mFindings) == false)
        {
            return false;
        }
        isOk = ReadProjectKits(mProjectRoot, mProject, mProjectKits, mFindings) == true && isOk == true;
        if (mOverrides.Bindings.IsEmpty() == false || mProject.Materials.IsEmpty() == false ||
            mProjectKits.Kits.IsEmpty() == false)
        {
            isOk = ReadInventory(mProjectRoot, bytes, mProjectInventory, mFindings) == true && isOk == true;
        }
        if (mProject.Audio.IsEmpty() == false)
        {
            isOk = ReadAudioCatalog(mProjectRoot, bytes, mProjectAudio, mFindings) == true && isOk == true;
        }
        return isOk;
    }

    [[nodiscard]] bool mergeDefinitions() noexcept
    {
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            for (const procedural::BiomeDefinition& definition : mPlan.Packs[pack].Definitions)
            {
                for (usize i = 0; i < mDefinitions.GetSize(); ++i)
                {
                    if (AreSameId(mDefinitions[i].Id, definition.Id) == true)
                    {
                        rejectDuplicate(pack, mDefinitionOwners[i], "definitions", definition.Id.GetView(), "biome");
                    }
                }
                if (check(mDefinitions.TryAdd(definition)) == false || check(mDefinitionOwners.TryAdd(pack)) == false)
                {
                    return false;
                }
            }
        }
        if (mDefinitions.GetSize() > procedural::MAX_BIOME_LIBRARY_DEFINITIONS)
        {
            mFindings.SetPack({});
            mFindings.Reject(PackFindingCode::InvalidValue,
                             {"packs"},
                             {"The selected packs define ",
                              mDefinitions.GetSize(),
                              " biomes; the limit is ",
                              procedural::MAX_BIOME_LIBRARY_DEFINITIONS,
                              "."},
                             {"Select fewer packs."});
        }
        if (mFindings.IsOk() == false)
        {
            return false;
        }
        procedural::BiomeDiagnostics diagnostics{};
        if (check(procedural::ValidateBiomeLibrary(mDefinitions.AsView(), diagnostics) ==
                  procedural::BiomeStatus::Success) == false)
        {
            return false;
        }
        for (const procedural::BiomeDiagnostic& diagnostic : diagnostics.Items)
        {
            rejectBiome("definitions[", diagnostic.Biome, "]", diagnostic);
        }
        return mergeRecipes() == true && mFindings.IsOk() == true;
    }

    [[nodiscard]] bool mergeRecipes() noexcept
    {
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            for (const procedural::BiomeClassificationRecipe& recipe : mPlan.Packs[pack].Recipes)
            {
                for (usize other = 0; other < pack; ++other)
                {
                    for (const procedural::BiomeClassificationRecipe& candidate : mPlan.Packs[other].Recipes)
                    {
                        if (AreSameId(candidate.Id, recipe.Id) == true)
                        {
                            rejectDuplicate(pack, other, "recipes", recipe.Id.GetView(), "recipe");
                        }
                    }
                }
                procedural::BiomeDiagnostics diagnostics{};
                if (check(procedural::ValidateBiomeClassificationRecipe(mDefinitions.AsView(), recipe, diagnostics) ==
                          procedural::BiomeStatus::Success) == false)
                {
                    return false;
                }
                PackBindingPath prefix{};
                AssignParts(prefix, {"recipes[", recipe.Id, "]"});
                setPack(pack);
                for (const procedural::BiomeDiagnostic& diagnostic : diagnostics.Items)
                {
                    mFindings.RejectBiome(prefix.GetView(), diagnostic);
                }
            }
        }
        return true;
    }

    void
    rejectDuplicate(usize pack, usize other, std::string_view list, std::string_view id, std::string_view what) noexcept
    {
        setPack(pack);
        mFindings.Reject(PackFindingCode::DuplicateIdentifier,
                         {list, "[", id, "]"},
                         {getOwnerName(pack), " and ", getOwnerName(other), " both provide the ", what, " '", id, "'."},
                         {"Select one of the two packs, or use a release that renames its ", what, "."});
    }

    /// Report a library or palette diagnostic against the pack that defines its biome.
    void rejectBiome(std::string_view before,
                     const PackIdentifier& biome,
                     std::string_view after,
                     const procedural::BiomeDiagnostic& diagnostic) noexcept
    {
        usize owner = PROJECT_OWNER;
        for (usize i = 0; i < mDefinitions.GetSize(); ++i)
        {
            owner = AreSameId(mDefinitions[i].Id, biome) == true ? mDefinitionOwners[i] : owner;
        }
        PackBindingPath prefix{};
        AssignParts(prefix, {before, biome, after});
        setPack(owner);
        mFindings.RejectBiome(prefix.GetView(), diagnostic);
    }

    /// The store that supplies a pack's asset: the pack itself or a pack it depends on directly.
    [[nodiscard]] usize findOwner(usize pack, std::string_view id) const noexcept
    {
        if (FindInventoryRecord(mPlan.Packs[pack].Inventory, id) != nullptr)
        {
            return pack;
        }
        for (const PackRequirement& dependency : mPlan.Packs[pack].GetManifest().Dependencies)
        {
            for (usize other = 0; other < mPlan.Packs.GetSize(); ++other)
            {
                if (AreSameId(mPlan.Packs[other].GetManifest().Id, dependency.Id) == true &&
                    FindInventoryRecord(mPlan.Packs[other].Inventory, id) != nullptr)
                {
                    return other;
                }
            }
        }
        return PROJECT_OWNER;
    }

    /// A portable override can reuse any selected pack's asset, even in a project with an empty catalog.
    /// Attribute it to the supplying pack so its closure, notices and restrictions follow the override.
    [[nodiscard]] usize findOverrideOwner(std::string_view id, bool isAudio = false) const noexcept
    {
        if (mProject.RecipeSource.IsEmpty() == false || mProject.PaletteSource.IsEmpty() == false)
        {
            for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
            {
                const PackContents& contents = mPlan.Packs[pack];
                const bool hasResource = isAudio == true ? contents.AudioCatalog.Find(id) != nullptr
                                                         : FindInventoryRecord(contents.Inventory, id) != nullptr;
                if (hasResource == true)
                {
                    return pack;
                }
            }
        }
        return PROJECT_OWNER;
    }

    void rejectMissingAsset(const PackBindingPath& binding, std::string_view id, bool isProject) noexcept
    {
        if (isProject == true)
        {
            mFindings.Reject(PackFindingCode::MissingReference,
                             {binding},
                             {id, " is not in the project's ", ASSET_CATALOG_FILE, "."},
                             {"Import the asset into the project, or bind one of its existing resources."});
            return;
        }
        mFindings.Reject(PackFindingCode::MissingReference,
                         {binding},
                         {id, " is not in this pack's catalog or in a pack it depends on."},
                         {"Add the asset to the pack, correct the ID, or declare its pack in 'dependencies'."});
    }

    [[nodiscard]] static PackBindingPath makePaletteName(const procedural::BiomePaletteBinding& binding) noexcept
    {
        PackBindingPath name{};
        AssignParts(name, {"palette[", binding.Biome, "/", binding.Slot, "]"});
        return name;
    }

    /// Add one palette binding, resolving the owner of each asset.
    [[nodiscard]] bool addPaletteBinding(usize provider, const procedural::BiomePaletteBinding& source) noexcept
    {
        EnvironmentBinding binding{};
        binding.Name = makePaletteName(source);
        binding.Provider = provider;
        setPack(provider);
        for (const procedural::BiomePaletteAsset& asset : source.Assets)
        {
            const std::string_view id = asset.Resource.View();
            const usize owner = provider == PROJECT_OWNER ? findOverrideOwner(id) : findOwner(provider, id);
            const bool isPresent = owner != PROJECT_OWNER ||
                                   (provider == PROJECT_OWNER && FindInventoryRecord(mProjectInventory, id) != nullptr);
            if (isPresent == false)
            {
                rejectMissingAsset(binding.Name, id, provider == PROJECT_OWNER);
                continue;
            }
            if (check(binding.Assets.TryAdd({ .Resource = asset.Resource, .Weight = asset.Weight, .Owner = owner })) ==
                    false ||
                check(addInventory(owner == PROJECT_OWNER ? mProjectInventory : mPlan.Packs[owner].Inventory, id)) ==
                    false)
            {
                return false;
            }
        }
        return check(mPalette.Bindings.TryAdd(source)) == true &&
               check(mPlan.Bindings.TryAdd(std::move(binding))) == true;
    }

    [[nodiscard]] bool addInventory(const foundation::Array<procedural::BiomeAssetRecord>& inventory,
                                    std::string_view id) noexcept
    {
        for (const procedural::BiomeAssetRecord& record : mBoundInventory)
        {
            if (record.Resource.View() == id)
            {
                return true;
            }
        }
        const procedural::BiomeAssetRecord* recordOrNull = FindInventoryRecord(inventory, id);
        return recordOrNull == nullptr || mBoundInventory.TryAdd(*recordOrNull) == true;
    }

    [[nodiscard]] bool isOverridden(const procedural::BiomePaletteBinding& binding) const noexcept
    {
        for (const procedural::BiomePaletteBinding& candidate : mOverrides.Bindings)
        {
            if (AreSameId(candidate.Biome, binding.Biome) == true && AreSameId(candidate.Slot, binding.Slot) == true)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool mergePalettes() noexcept
    {
        const foundation::StringStatus idStatus = mPalette.Id.TryAssign(RESOLVED_PALETTE_ID);
        static_cast<void>(idStatus);
        for (const procedural::BiomePaletteBinding& binding : mOverrides.Bindings)
        {
            if (addPaletteBinding(PROJECT_OWNER, binding) == false)
            {
                return false;
            }
        }
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            for (const procedural::BiomePaletteBinding& binding : mPlan.Packs[pack].Palette.Bindings)
            {
                if (isOverridden(binding) == true)
                {
                    continue;
                }
                const PackBindingPath name = makePaletteName(binding);
                const EnvironmentBinding* existingOrNull = findBinding(name.GetView());
                if (existingOrNull != nullptr)
                {
                    rejectDuplicateBinding(pack,
                                           *existingOrNull,
                                           "Bind the slot in the project's override palette to choose one.");
                    continue;
                }
                if (addPaletteBinding(pack, binding) == false)
                {
                    return false;
                }
            }
        }
        if (mFindings.IsOk() == false)
        {
            return false;
        }
        foundation::Sort(
            mBoundInventory.GetData(),
            mBoundInventory.GetSize(),
            [](const procedural::BiomeAssetRecord& left, const procedural::BiomeAssetRecord& right) noexcept {
                return left.Resource.View() < right.Resource.View();
            });
        procedural::BiomeDiagnostics diagnostics{};
        if (check(procedural::ValidateBiomePalette(mDefinitions.AsView(),
                                                   mPalette,
                                                   mBoundInventory.AsView(),
                                                   diagnostics) == procedural::BiomeStatus::Success) == false)
        {
            return false;
        }
        for (const procedural::BiomeDiagnostic& diagnostic : diagnostics.Items)
        {
            rejectPalette(diagnostic);
        }
        return mFindings.IsOk();
    }

    /// Name the slot, and the project or pack whose binding is wrong.
    void rejectPalette(const procedural::BiomeDiagnostic& diagnostic) noexcept
    {
        PackBindingPath name{};
        AssignParts(name, {"palette[", diagnostic.Biome, "/", diagnostic.Slot, "]"});
        const EnvironmentBinding* bindingOrNull = findBinding(name.GetView());
        procedural::BiomeDiagnostic finding = diagnostic;
        finding.Property.Clear();
        if (bindingOrNull != nullptr)
        {
            setPack(bindingOrNull->Provider);
            mFindings.RejectBiome(name.GetView(), finding);
            return;
        }
        // An unbound slot belongs to the pack that defines the biome.
        AssignParts(name, {"/", diagnostic.Slot, "]"});
        rejectBiome("palette[", diagnostic.Biome, name.GetView(), finding);
    }

    [[nodiscard]] const EnvironmentBinding* findBinding(std::string_view name) const noexcept
    {
        for (const EnvironmentBinding& binding : mPlan.Bindings)
        {
            if (binding.Name.GetView() == name)
            {
                return &binding;
            }
        }
        return nullptr;
    }

    void rejectDuplicateBinding(usize pack, const EnvironmentBinding& existing, std::string_view repair) noexcept
    {
        setPack(pack);
        mFindings.Reject(
            PackFindingCode::DuplicateIdentifier,
            {existing.Name},
            {getOwnerName(pack), " and ", getOwnerName(existing.Provider), " both bind ", existing.Name, "."},
            {repair});
    }

    /// Add a climate or audio binding unless the project already states it.
    [[nodiscard]] bool addNamedBinding(usize provider,
                                       std::string_view prefix,
                                       const PackIdentifier& id,
                                       const BoundAsset* assetOrNull,
                                       bool& outIsAdded) noexcept
    {
        EnvironmentBinding binding{};
        AssignParts(binding.Name, {prefix, id});
        binding.Provider = provider;
        outIsAdded = false;
        const EnvironmentBinding* existingOrNull = findBinding(binding.Name.GetView());
        if (existingOrNull != nullptr)
        {
            if (existingOrNull->Provider != PROJECT_OWNER)
            {
                rejectDuplicateBinding(provider,
                                       *existingOrNull,
                                       "State the binding in ludus.environment.json to choose one.");
            }
            return true;
        }
        if (assetOrNull != nullptr && check(binding.Assets.TryAdd(*assetOrNull)) == false)
        {
            return false;
        }
        outIsAdded = true;
        return check(mPlan.Bindings.TryAdd(std::move(binding)));
    }

    [[nodiscard]] bool addClimateFile(const PackIdentifier& id, foundation::Array<uint8>& inoutBytes) noexcept
    {
        EnvironmentOutputFile file{};
        content::MessageText path{};
        AssignParts(path, {"climates/", id, ".luwth"});
        file.Bytes.Swap(inoutBytes);
        return file.Path.Set(path.View()) == true && check(mFiles.TryAdd(std::move(file))) == true;
    }

    [[nodiscard]] bool bindClimates() noexcept
    {
        bool isAdded = false;
        mFindings.SetPack({});
        for (const PackClimate& climate : mProject.Climates)
        {
            foundation::Array<uint8> bytes;
            if (ReadClimate(mProjectRoot, climate, bytes, mFindings) == true &&
                (addNamedBinding(PROJECT_OWNER, CLIMATE_PREFIX, climate.Id, nullptr, isAdded) == false ||
                 addClimateFile(climate.Id, bytes) == false))
            {
                return false;
            }
        }
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            const EnvironmentPackManifest& manifest = mPlan.Packs[pack].GetManifest();
            for (usize i = 0; i < manifest.Climates.GetSize(); ++i)
            {
                const PackIdentifier& id = manifest.Climates[i].Id;
                if (addNamedBinding(pack, CLIMATE_PREFIX, id, nullptr, isAdded) == false ||
                    (isAdded == true && addClimateFile(id, mPlan.Packs[pack].Climates[i]) == false))
                {
                    return false;
                }
            }
        }
        return mFindings.IsOk();
    }

    [[nodiscard]] bool bindCue(usize provider, const PackAudio& cue) noexcept
    {
        const usize owner = provider == PROJECT_OWNER ? findOverrideOwner(cue.Resource.View(), true) : provider;
        const BoundAsset asset{ .Resource = cue.Resource, .Owner = owner };
        bool isAdded = false;
        if (addNamedBinding(provider, AUDIO_PREFIX, cue.Id, &asset, isAdded) == false)
        {
            return false;
        }
        if (isAdded == false)
        {
            return true;
        }
        setPack(owner);
        if (owner == PROJECT_OWNER)
        {
            foundation::Array<EnvironmentAudioResource> ignored;
            return ReadAudioClosure(mProjectRoot, {}, mProjectAudio, cue, ignored, mFindings);
        }
        const PackContents& contents = mPlan.Packs[owner];
        if (ReadAudioClosure(contents.GetEntry().Root.GetView(),
                             contents.GetManifest().Id,
                             contents.AudioCatalog,
                             cue,
                             mPlan.Audio,
                             mFindings) == false)
        {
            return false;
        }
        while (mPlan.AudioOwners.GetSize() < mPlan.Audio.GetSize())
        {
            if (check(mPlan.AudioOwners.TryAdd(owner)) == false)
            {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool bindAudio() noexcept
    {
        bool isOk = true;
        for (const PackAudio& cue : mProject.Audio)
        {
            isOk = bindCue(PROJECT_OWNER, cue) == true && isOk == true;
        }
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            for (const PackAudio& cue : mPlan.Packs[pack].GetManifest().Audio)
            {
                isOk = bindCue(pack, cue) == true && isOk == true;
            }
        }
        return isOk == true && mFindings.IsOk() == true;
    }

    /// The store that supplies an asset of the project's kit. A selected pack comes before the project, whose catalog
    /// also holds what an earlier installation copied, so installing twice resolves the same way.
    [[nodiscard]] usize findKitOwner(std::string_view id) const noexcept
    {
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            if (FindInventoryRecord(mPlan.Packs[pack].Inventory, id) != nullptr)
            {
                return pack;
            }
        }
        return PROJECT_OWNER;
    }

    /// Add one asset of a kit surface or piece to its binding.
    [[nodiscard]] bool
    addKitAsset(const content::ResourceId& id, std::string_view kind, EnvironmentBinding& inoutBinding) noexcept
    {
        const bool isProject = inoutBinding.Provider == PROJECT_OWNER;
        const usize owner = isProject == true ? findKitOwner(id.View()) : findOwner(inoutBinding.Provider, id.View());
        const foundation::Array<procedural::BiomeAssetRecord>& inventory =
            owner == PROJECT_OWNER ? mProjectInventory : mPlan.Packs[owner].Inventory;
        if (owner == PROJECT_OWNER && (isProject == false || FindInventoryRecord(inventory, id.View()) == nullptr))
        {
            rejectMissingAsset(inoutBinding.Name, id.View(), isProject);
            return true;
        }
        return checkKind(inventory, inoutBinding.Name, id.View(), kind) == false ||
               check(inoutBinding.Assets.TryAdd({ .Resource = id, .Owner = owner })) == true;
    }

    /// Merge the kits and bind the meshes of every piece and the material of every surface, so their LOD chains,
    /// closure, credits and restrictions follow the rules of every other binding.
    [[nodiscard]] bool bindKits() noexcept
    {
        if (MergeKits(mPlan.Packs, std::move(mProjectKits), mKit, mFindings) == false)
        {
            return false;
        }
        for (usize i = 0; i < mKit.Kit.Surfaces.GetSize(); ++i)
        {
            EnvironmentBinding binding{};
            AssignParts(binding.Name, {"surfaces[", mKit.Kit.Surfaces[i].Id, "]"});
            binding.Provider = mKit.SurfaceProviders[i];
            setPack(binding.Provider);
            if (addKitAsset(mKit.Kit.Surfaces[i].Material, MATERIAL_KIND, binding) == false ||
                check(mPlan.Bindings.TryAdd(std::move(binding))) == false)
            {
                return false;
            }
        }
        for (usize i = 0; i < mKit.Kit.Pieces.GetSize(); ++i)
        {
            EnvironmentBinding binding{};
            AssignParts(binding.Name, {"pieces[", mKit.Kit.Pieces[i].Id, "]"});
            binding.Provider = mKit.PieceProviders[i];
            setPack(binding.Provider);
            for (const KitPart& part : mKit.Kit.Pieces[i].Parts)
            {
                if (addKitAsset(part.Mesh, MESH_KIND, binding) == false)
                {
                    return false;
                }
            }
            if (check(mPlan.Bindings.TryAdd(std::move(binding))) == false)
            {
                return false;
            }
        }
        return mFindings.IsOk();
    }

    /// Whether a binding uses a resource. One ID names the same content in every store, so the project may bind a mesh
    /// that a pack installed and keep the pack's levels and material.
    [[nodiscard]] bool isBound(std::string_view resource) const noexcept
    {
        for (const EnvironmentBinding& binding : mPlan.Bindings)
        {
            for (const BoundAsset& asset : binding.Assets)
            {
                if (asset.Resource.View() == resource)
                {
                    return true;
                }
            }
        }
        return false;
    }

    /// Check that a resource a pack's `lods` or `materials` entry names exists with the expected kind, and name its
    /// owner.
    [[nodiscard]] bool findPackAsset(usize pack,
                                     const PackBindingPath& name,
                                     std::string_view id,
                                     std::string_view kind,
                                     usize& outOwner) noexcept
    {
        outOwner = findOwner(pack, id);
        if (outOwner == PROJECT_OWNER)
        {
            rejectMissingAsset(name, id, false);
            return false;
        }
        return checkKind(mPlan.Packs[outOwner].Inventory, name, id, kind);
    }

    [[nodiscard]] bool checkKind(const foundation::Array<procedural::BiomeAssetRecord>& inventory,
                                 const PackBindingPath& name,
                                 std::string_view id,
                                 std::string_view kind) noexcept
    {
        const procedural::BiomeAssetRecord* recordOrNull = FindInventoryRecord(inventory, id);
        if (recordOrNull == nullptr || recordOrNull->Kind.GetView() != kind)
        {
            mFindings.Reject(PackFindingCode::IncompatibleAsset,
                             {name},
                             {id, " is not a ", kind, "."},
                             {"Name a ", kind, " resource of the catalog."});
            return false;
        }
        return true;
    }

    /// Add the LOD chains of bound meshes, so their levels follow the same closure and licence checks as the mesh.
    [[nodiscard]] bool bindLods() noexcept
    {
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            for (const PackLodChain& chain : mPlan.Packs[pack].GetManifest().Lods)
            {
                usize owner = PROJECT_OWNER;
                EnvironmentBinding binding{};
                AssignParts(binding.Name, {"lods[", chain.Mesh, "]"});
                binding.Provider = pack;
                setPack(pack);
                bool isValid = findPackAsset(pack, binding.Name, chain.Mesh.View(), MESH_KIND, owner);
                for (const PackLodLevel& level : chain.Levels)
                {
                    BoundAsset asset{ .Resource = level.Mesh, .DistanceMetres = level.DistanceMetres };
                    isValid = findPackAsset(pack, binding.Name, level.Mesh.View(), MESH_KIND, asset.Owner) == true &&
                              isValid == true;
                    if (check(binding.Assets.TryAdd(asset)) == false)
                    {
                        return false;
                    }
                }
                if (isValid == true && isBound(chain.Mesh.View()) == true &&
                    addMeshBinding(std::move(binding), "Define the chain only in the pack that holds the mesh.") ==
                        false)
                {
                    return false;
                }
            }
        }
        return mFindings.IsOk();
    }

    /// Add the materials of bound meshes and LOD levels; a project entry replaces the packs' entry for its mesh.
    [[nodiscard]] bool bindMaterials() noexcept
    {
        mFindings.SetPack({});
        for (const PackMeshMaterial& entry : mProject.Materials)
        {
            EnvironmentBinding binding{};
            AssignParts(binding.Name, {"materials[", entry.Mesh, "]"});
            if (isBound(entry.Mesh.View()) == false)
            {
                mFindings.Reject(PackFindingCode::MissingReference,
                                 {binding.Name},
                                 {"No palette binding, kit or LOD chain uses ", entry.Mesh, "."},
                                 {"Name a bound mesh, or remove the entry."});
                continue;
            }
            const usize owner = findOverrideOwner(entry.Material.View());
            const foundation::Array<procedural::BiomeAssetRecord>& inventory =
                owner == PROJECT_OWNER ? mProjectInventory : mPlan.Packs[owner].Inventory;
            if (FindInventoryRecord(inventory, entry.Material.View()) == nullptr)
            {
                rejectMissingAsset(binding.Name, entry.Material.View(), true);
                continue;
            }
            if (checkKind(inventory, binding.Name, entry.Material.View(), MATERIAL_KIND) == true &&
                (check(binding.Assets.TryAdd({ .Resource = entry.Material, .Owner = owner })) == false ||
                 check(mPlan.Bindings.TryAdd(std::move(binding))) == false))
            {
                return false;
            }
        }
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            for (const PackMeshMaterial& entry : mPlan.Packs[pack].GetManifest().Materials)
            {
                usize owner = PROJECT_OWNER;
                BoundAsset material{ .Resource = entry.Material };
                EnvironmentBinding binding{};
                AssignParts(binding.Name, {"materials[", entry.Mesh, "]"});
                binding.Provider = pack;
                setPack(pack);
                if (findPackAsset(pack, binding.Name, entry.Mesh.View(), MESH_KIND, owner) == false ||
                    findPackAsset(pack, binding.Name, entry.Material.View(), MATERIAL_KIND, material.Owner) == false ||
                    isBound(entry.Mesh.View()) == false)
                {
                    continue;
                }
                if (check(binding.Assets.TryAdd(material)) == false ||
                    addMeshBinding(std::move(binding),
                                   "State the mesh in 'materials' of ludus.environment.json to choose one.") == false)
                {
                    return false;
                }
            }
        }
        return mFindings.IsOk();
    }

    /// Add a pack's LOD chain or mesh material unless the project states it; two packs may not state the same one.
    [[nodiscard]] bool addMeshBinding(EnvironmentBinding binding, std::string_view repair) noexcept
    {
        const EnvironmentBinding* existingOrNull = findBinding(binding.Name.GetView());
        if (existingOrNull == nullptr)
        {
            return check(mPlan.Bindings.TryAdd(std::move(binding)));
        }
        if (existingOrNull->Provider != PROJECT_OWNER)
        {
            rejectDuplicateBinding(binding.Provider, *existingOrNull, repair);
        }
        return true;
    }

    /// Asset-store resource IDs of one owner that the bindings use.
    [[nodiscard]] bool collectRoots(usize owner, foundation::Array<content::ResourceId>& outRoots) noexcept
    {
        for (const EnvironmentBinding& binding : mPlan.Bindings)
        {
            for (const BoundAsset& asset : binding.Assets)
            {
                if (asset.Owner == owner && isStoreBinding(binding) == true &&
                    check(outRoots.TryAdd(asset.Resource)) == false)
                {
                    return false;
                }
            }
        }
        return true;
    }

    /// Whether a binding names asset-store resources. Audio names content/catalog.json resources instead, which the
    /// audio closure verifies, and a climate names none.
    [[nodiscard]] static bool isStoreBinding(const EnvironmentBinding& binding) noexcept
    {
        return binding.Name.GetView().starts_with(AUDIO_PREFIX) == false;
    }

    /// Read a closure and report a failure against the binding whose asset causes it.
    [[nodiscard]] bool readClosure(std::string_view root,
                                   usize owner,
                                   const foundation::Array<content::ResourceId>& roots,
                                   foundation::Array<scene_cook::AssetClosureRecord>& outRecords) noexcept
    {
        scene_cook::AssetError error{};
        if (roots.IsEmpty() == true || scene_cook::ReadAssetClosure(root, roots.AsView(), outRecords, error) == true)
        {
            return true;
        }
        if (error.Code == scene_cook::AssetErrorCode::OutOfMemory)
        {
            mFindings.FailAllocation();
            return false;
        }
        for (const EnvironmentBinding& binding : mPlan.Bindings)
        {
            for (const BoundAsset& asset : binding.Assets)
            {
                scene_cook::AssetError cause{};
                foundation::Array<scene_cook::AssetClosureRecord> ignored;
                if (asset.Owner == owner && isStoreBinding(binding) == true &&
                    scene_cook::ReadAssetClosure(root, {&asset.Resource, 1}, ignored, cause) == false)
                {
                    rejectClosure(owner, binding.Name, cause);
                    return false;
                }
            }
        }
        // Every root belongs to a binding, so only a store that changed between the reads gets here.
        PackBindingPath path{};
        AssignParts(path, {ASSET_CATALOG_FILE});
        rejectClosure(owner, path, error);
        return false;
    }

    void rejectClosure(usize owner, const PackBindingPath& binding, const scene_cook::AssetError& error) noexcept
    {
        setPack(owner);
        mFindings.Reject(PackFindingCode::CorruptAsset,
                         {binding},
                         {error.Message},
                         {owner == PROJECT_OWNER ? "Restore the project's assets folder from version control."
                                                 : "Reinstall the pack, or restore its assets folder."});
    }

    [[nodiscard]] bool verifyClosures() noexcept
    {
        foundation::Array<content::ResourceId> projectRoots;
        foundation::Array<scene_cook::AssetClosureRecord> projectClosure;
        bool isOk = collectRoots(PROJECT_OWNER, projectRoots) == true &&
                    readClosure(mProjectRoot, PROJECT_OWNER, projectRoots, projectClosure) == true;
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            foundation::Array<content::ResourceId> roots;
            foundation::Array<scene_cook::AssetClosureRecord> records;
            isOk = collectRoots(pack, roots) == true &&
                   readClosure(mPlan.Packs[pack].GetEntry().Root.GetView(), pack, roots, records) == true &&
                   isOk == true;
            if (areRevisionsConsistent(pack, records) == false ||
                check(mPlan.Closures.TryAdd(std::move(records))) == false)
            {
                return false;
            }
        }
        return isOk;
    }

    /// One resource ID has one revision in a project catalog, so two packs may share an ID only with equal content.
    [[nodiscard]] bool areRevisionsConsistent(usize pack,
                                              const foundation::Array<scene_cook::AssetClosureRecord>& records) noexcept
    {
        for (usize other = 0; other < mPlan.Closures.GetSize(); ++other)
        {
            usize at = 0;
            const foundation::Array<scene_cook::AssetClosureRecord>& others = mPlan.Closures[other];
            for (const scene_cook::AssetClosureRecord& record : records)
            {
                while (at < others.GetSize() && others[at].Resource.View() < record.Resource.View())
                {
                    ++at;
                }
                if (at < others.GetSize() && others[at].Resource.View() == record.Resource.View() &&
                    (others[at].Key == record.Key) == false)
                {
                    setPack(pack);
                    mFindings.Reject(
                        PackFindingCode::DuplicateIdentifier,
                        {"assets[", record.Resource, "]"},
                        {getOwnerName(pack),
                         " and ",
                         getOwnerName(other),
                         " hold different revisions of ",
                         record.Resource,
                         "."},
                        {"Use pack releases that share one revision, or give the changed asset a new ID."});
                    return false;
                }
            }
        }
        return true;
    }

    /// Find the restricted credit that covers an asset of a binding or one of its dependencies.
    /// @param outCredit Index of the credit, or the pack's credit count when none is restricted.
    [[nodiscard]] bool findRestrictedCredit(usize pack, const EnvironmentBinding& binding, usize& outCredit) noexcept
    {
        const EnvironmentPackManifest& manifest = mPlan.Packs[pack].GetManifest();
        outCredit = manifest.Credits.GetSize();
        const auto test = [&](std::string_view asset) noexcept {
            const usize credit = FindCredit(manifest, asset);
            if (manifest.Credits[credit].Redistribution == PackRedistribution::Restricted)
            {
                outCredit = credit;
            }
        };
        if (binding.Assets.IsEmpty() == true && binding.Provider == pack)
        {
            test(binding.Name.GetView());
        }
        foundation::Array<content::ResourceId> roots;
        for (const BoundAsset& asset : binding.Assets)
        {
            if (asset.Owner == pack && isStoreBinding(binding) == true)
            {
                if (check(roots.TryAdd(asset.Resource)) == false)
                {
                    return false;
                }
            }
            else if (asset.Owner == pack)
            {
                // A sound definition and the recordings it plays may come from different sources.
                const PackContents& contents = mPlan.Packs[pack];
                foundation::Array<EnvironmentAudioResource> audio;
                setPack(pack);
                if (ReadAudioClosure(contents.GetEntry().Root.GetView(),
                                     manifest.Id,
                                     contents.AudioCatalog,
                                     { .Id = {}, .Resource = asset.Resource },
                                     audio,
                                     mFindings) == false)
                {
                    return false;
                }
                for (const EnvironmentAudioResource& resource : audio)
                {
                    test(resource.Resource.Id.View());
                }
            }
        }
        foundation::Array<scene_cook::AssetClosureRecord> records;
        if (readClosure(mPlan.Packs[pack].GetEntry().Root.GetView(), pack, roots, records) == false)
        {
            return false;
        }
        for (const scene_cook::AssetClosureRecord& record : records)
        {
            test(record.Resource.View());
        }
        return true;
    }

    [[nodiscard]] bool findRestrictions() noexcept
    {
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            const EnvironmentPackManifest& manifest = mPlan.Packs[pack].GetManifest();
            bool hasRestricted = false;
            for (const PackCredit& credit : manifest.Credits)
            {
                hasRestricted = hasRestricted == true || credit.Redistribution == PackRedistribution::Restricted;
            }
            if (hasRestricted == false)
            {
                continue;
            }
            for (const EnvironmentBinding& binding : mPlan.Bindings)
            {
                usize credit = 0;
                if (findRestrictedCredit(pack, binding, credit) == false)
                {
                    return false;
                }
                if (credit < manifest.Credits.GetSize() && addRestriction(pack, credit, binding.Name) == false)
                {
                    return false;
                }
            }
            for (usize i = 0; i < manifest.Credits.GetSize(); ++i)
            {
                PackBindingPath name{};
                AssignParts(name, {"credits[", manifest.Credits[i].Id, "]"});
                if (manifest.Credits[i].Covers.IsEmpty() == true &&
                    manifest.Credits[i].Redistribution == PackRedistribution::Restricted &&
                    addRestriction(pack, i, name) == false)
                {
                    return false;
                }
            }
        }
        return true;
    }

    [[nodiscard]] bool addRestriction(usize pack, usize credit, const PackBindingPath& binding) noexcept
    {
        const PackCredit& terms = mPlan.Packs[pack].GetManifest().Credits[credit];
        setPack(pack);
        mFindings.Warn(
            PackFindingCode::RedistributionRestricted,
            {binding},
            {"'", terms.Title, "' (", terms.License, ") may not be redistributed; packaging the game fails."},
            {"Override the binding with an asset you may ship before you package the game."});
        return check(mPlan.Restricted.TryAdd({ .Pack = pack, .Credit = credit, .Binding = binding }));
    }

    [[nodiscard]] bool addFile(TextParts path, foundation::Array<uint8>& inoutBytes) noexcept
    {
        EnvironmentOutputFile file{};
        foundation::String text;
        file.Bytes.Swap(inoutBytes);
        return check(TryJoin(text, path)) == true && file.Path.Set(text.GetView()) == true &&
               check(mFiles.TryAdd(std::move(file))) == true;
    }

    [[nodiscard]] bool writeBiomeFiles() noexcept
    {
        foundation::Array<uint8> bytes;
        for (const procedural::BiomeDefinition& definition : mDefinitions)
        {
            if (check(procedural::TryWriteBiomeDefinitionSource(definition, bytes) ==
                      procedural::BiomeStatus::Success) == false ||
                addFile({"biomes/", definition.Id, procedural::BIOME_DEFINITION_SUFFIX}, bytes) == false)
            {
                return false;
            }
        }
        for (const PackContents& pack : mPlan.Packs)
        {
            for (const procedural::BiomeClassificationRecipe& recipe : pack.Recipes)
            {
                if (check(procedural::TryWriteBiomeRecipeSource(recipe, bytes) == procedural::BiomeStatus::Success) ==
                        false ||
                    addFile({"recipes/", recipe.Id, procedural::BIOME_RECIPE_SUFFIX}, bytes) == false)
                {
                    return false;
                }
            }
        }
        return check(procedural::TryWriteBiomePaletteSource(mPalette, bytes) == procedural::BiomeStatus::Success) ==
                   true &&
               addFile({ENVIRONMENT_PALETTE_FILE}, bytes) == true;
    }

    /// Write the merged kit and its assemblies. A selection without a kit generates no kit file.
    [[nodiscard]] bool writeKitFiles() noexcept
    {
        if (mKit.Kit.Pieces.IsEmpty() == true)
        {
            return true;
        }
        foundation::Array<uint8> bytes;
        if (check(TryWriteConstructionKit(mKit.Kit, bytes) == PackStatus::Success) == false)
        {
            return false;
        }
        if (bytes.GetSize() > MAX_ENVIRONMENT_SOURCE_BYTES)
        {
            mFindings.SetPack({});
            mFindings.Reject(PackFindingCode::InvalidValue,
                             {"kits"},
                             {"The merged kit is larger than ", MAX_ENVIRONMENT_SOURCE_BYTES, " bytes."},
                             {"Select fewer kit packs."});
            return false;
        }
        if (addFile({ENVIRONMENT_KIT_FILE}, bytes) == false)
        {
            return false;
        }
        for (const KitAssembly& assembly : mKit.Assemblies)
        {
            if (check(TryWriteKitAssembly(assembly, bytes) == PackStatus::Success) == false ||
                addFile({ENVIRONMENT_ASSEMBLY_PREFIX, assembly.Id, KIT_ASSEMBLY_SUFFIX}, bytes) == false)
            {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool writeOutput(EnvironmentResolution& outResolution) noexcept
    {
        foundation::Sort(mPlan.Bindings.GetData(),
                         mPlan.Bindings.GetSize(),
                         [](const EnvironmentBinding& left, const EnvironmentBinding& right) noexcept {
                             return left.Name.GetView() < right.Name.GetView();
                         });
        const auto isFileBefore = [](const EnvironmentOutputFile& left, const EnvironmentOutputFile& right) noexcept {
            return left.Path.View() < right.Path.View();
        };
        if (writeBiomeFiles() == false || writeKitFiles() == false || check(AddCreditFiles(mPlan, mFiles)) == false)
        {
            return false;
        }
        foundation::Sort(mFiles.GetData(), mFiles.GetSize(), isFileBefore);
        foundation::Array<uint8> lock;
        if (check(WriteLock(mPlan, mFiles, lock) == PackStatus::Success) == false)
        {
            return false;
        }
        EnvironmentResolution resolution{};
        resolution.LockDigest = content::Hash({lock.GetData(), lock.GetSize()});
        if (addFile({ENVIRONMENT_LOCK_FILE}, lock) == false)
        {
            return false;
        }
        foundation::Sort(mFiles.GetData(), mFiles.GetSize(), isFileBefore);
        for (usize pack = 0; pack < mPlan.Packs.GetSize(); ++pack)
        {
            const PackContents& contents = mPlan.Packs[pack];
            ResolvedEnvironmentPack resolved;
            resolved.Id = contents.GetManifest().Id;
            resolved.Version = contents.GetManifest().Version;
            resolved.PackDigest = contents.PackDigest;
            resolved.Resources.Swap(mPlan.Closures[pack]);
            if (check(TryJoin(resolved.Root, {contents.GetEntry().Root.GetView()})) == false ||
                check(resolution.Packs.TryAdd(std::move(resolved))) == false)
            {
                return false;
            }
        }
        resolution.Files.Swap(mFiles);
        resolution.Audio.Swap(mPlan.Audio);
        outResolution = std::move(resolution);
        return true;
    }

    std::string_view mProjectRoot;
    const EnvironmentProject& mProject;
    FindingCollector& mFindings;
    EnvironmentPlan mPlan{};
    foundation::Array<procedural::BiomeDefinition> mDefinitions;
    foundation::Array<usize> mDefinitionOwners;
    procedural::BiomePalette mOverrides{};
    foundation::Array<procedural::BiomeAssetRecord> mProjectInventory;
    content::Catalog mProjectAudio;
    KitSources mProjectKits{};
    MergedKit mKit{};
    /// Effective palette and the catalog records of its assets.
    procedural::BiomePalette mPalette{};
    foundation::Array<procedural::BiomeAssetRecord> mBoundInventory;
    foundation::Array<EnvironmentOutputFile> mFiles;
};
} // namespace

PackStatus ResolveEnvironment(std::string_view projectRoot,
                              const EnvironmentProject& project,
                              const EnvironmentPackLibrary& library,
                              EnvironmentResolution& outResolution,
                              PackFindings& outFindings,
                              EnvironmentVersionPreference preference) noexcept
{
    FindingCollector findings(outFindings);
    if (projectRoot.empty() == true)
    {
        return PackStatus::InvalidArgument;
    }
    Resolver resolver(projectRoot, project, findings);
    const bool isResolved = resolver.Resolve(library, preference, outResolution);
    const PackStatus status = findings.GetStatus();
    // A failure without a finding can only be storage that a bounded text could not hold.
    return isResolved == false && status == PackStatus::Success ? PackStatus::AllocationFailed : status;
}
} // namespace ludus::content::environment_pack
