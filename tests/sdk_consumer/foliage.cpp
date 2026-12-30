#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/foliage_pages/foliage_page_publication.h>
#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/gameplay/physics/interactive_tree.h>
#include <ludus/gameplay/world/tick_driver.h>
#include <ludus/graphics/renderer/foliage.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::gameplay::foliage;
namespace world = ludus::gameplay::world;
namespace collision = ludus::physics::collision;
namespace renderer = ludus::graphics::renderer;
namespace pages = ludus::content::foliage_pages;
using Status = world::Status;

struct Player final
{
    InteractiveTree& Tree;
    TreeAction Action = TreeAction::UpdateDemand;

    static Status Tick(void* contextOrNull, world::TickInput) noexcept
    {
        if (contextOrNull == nullptr)
        {
            return Status::InvalidConfiguration;
        }
        Player& player = *static_cast<Player*>(contextOrNull);
        return player.Tree.TryCommit(player.Tree.GetFrame().Version, true, player.Action);
    }
};

// Step through the same structural boundary after restoring into a fresh session. The caller's
// displayed stand remains owned until its replacement is ready.
bool PlayTree(const pages::FoliagePageSetView& view,
              renderer::FoliageExtraction extraction,
              SharedPtr<const renderer::FoliageStand>& inoutStand) noexcept
{
    world::EntityRegistry registry;
    collision::GeometryStore geometry;
    collision::CollisionWorld collisionWorld;
    if (registry.TryInitialize(1) != Status::Success || geometry.TryInitialize({1}) != collision::Status::Success ||
        collisionWorld.TryInitialize(geometry, {1}) != collision::Status::Success)
    {
        return false;
    }
    const TreeRecipe recipe
    {
        .Key = {view.GetHeader().DomainId, -1, 0, 1, 0},
        .SpeciesKey = extraction.SpeciesKey,
        .OriginWorld = extraction.OriginWorld,
        .SampleMetres = extraction.SampleMetres,
        .HeightMetres = 2,
        .RadiusMetres = 0.25F,
    };
    world::TickDriver driver;
    driver.SetMode(world::TickMode::Paused);
    TreeSave save{};
    TreeVersion displayed;
    {
        InteractiveTree tree(registry, geometry, collisionWorld);
        Player player{tree};
        if (tree.TryInstall(view, recipe) != Status::Success ||
            driver.Step({Player::Tick, &player}) != Status::Success || collisionWorld.GetColliderCount() != 1)
        {
            return false;
        }
        displayed = tree.GetFrame().Version;
        player.Action = TreeAction::Harvest;
        if (driver.Step({Player::Tick, &player}) != Status::Success || collisionWorld.GetColliderCount() != 0 ||
            registry.IsActive(tree.GetFrame().Harvest) == false || displayed == tree.GetFrame().Version ||
            tree.TrySave(save) == false)
        {
            return false;
        }
    }
    InteractiveTree restored(registry, geometry, collisionWorld);
    Player player{restored};
    if (restored.TryInstall(view, recipe, &save) != Status::Success ||
        driver.Step({Player::Tick, &player}) != Status::Success || collisionWorld.GetColliderCount() != 0 ||
        registry.IsActive(restored.GetFrame().Harvest) == false)
    {
        return false;
    }
    renderer::FoliageResidency residency;
    extraction.SuppressedKey = restored.GetFrame().SuppressedKey;
    if (renderer::ExtractFoliage(view, extraction, inoutStand, residency) !=
            ludus::graphics::rhi::RasterStatus::Ready ||
        residency.Placements != 0 || residency.Pages != 0)
    {
        return false;
    }
    player.Action = TreeAction::Reset;
    if (driver.Step({Player::Tick, &player}) != Status::Success || collisionWorld.GetColliderCount() != 1 ||
        registry.GetAvailable() != 1)
    {
        return false;
    }
    extraction.SuppressedKey = restored.GetFrame().SuppressedKey;
    return renderer::ExtractFoliage(view, extraction, inoutStand, residency) ==
               ludus::graphics::rhi::RasterStatus::Ready &&
           residency.Placements == 1 && residency.Pages == 1;
}
} // namespace

// Encode a one-page LUFOL page set with the installed encoder, then validate and
// decode it with the installed reader against the same terrain binding. Publish
// it, and check that a corrupt replacement keeps the published generation.
bool ExerciseInstalledFoliagePages() noexcept
{
    using namespace ludus::content::foliage_pages;
    using ludus::foundation::BorrowedView;
    using ludus::foundation::uint8;

    constexpr ludus::foundation::uint32 PAGE_SIZE = 4096;
    constexpr ludus::foundation::usize BUFFER_BYTES = 512;
    const FoliageLayer layers[] = {{ .Id = 1, .SlotsPerCell = 1, .CellSize = 1024 }};
    const FoliageSpecies species[] = {{ .Key = 7, .PlacementRevision = 1, .VariantCount = 1 }};
    const FoliagePlacement placements[] = {
        { .Layer = 1, .CellX = -1, .CellZ = 0, .OffsetX = 10, .OffsetZ = 20, .Scale = 4096 },
    };
    const FoliagePage pages[] = {
        {
            .PageX = -1,
            .PageZ = 0,
            .FirstPlacement = 0,
            .PlacementCount = 1,
            .Bounds = { .MinimumX = -1014, .MinimumZ = 20, .MaximumX = -1014, .MaximumZ = 20 },
        },
    };
    FoliagePageSetDescription description;
    description.Header.GeneratorVersion = 1;
    description.Header.PageSize = PAGE_SIZE;
    description.Header.DomainId = 1;
    description.Layers = BorrowedView<const FoliageLayer>(layers);
    description.Species = BorrowedView<const FoliageSpecies>(species);
    description.Pages = BorrowedView<const FoliagePage>(pages);
    description.Placements = BorrowedView<const FoliagePlacement>(placements);

    uint8 bytes[BUFFER_BYTES]{};
    ludus::foundation::usize written = 0;
    FoliagePageDiagnostic diagnostic;
    if (WriteFoliagePageSet(description, {}, BorrowedView<uint8>(bytes), written, diagnostic) != FoliagePageStatus::Ok)
    {
        return false;
    }
    FoliagePageSetView view;
    FoliagePlacement decoded;
    ludus::foundation::usize page = 1;
    const FoliagePageBinding binding = { .DomainId = 1, .TerrainRevision = 0 };
    if (ReadFoliagePageSet(BorrowedView<const uint8>(bytes, written), binding, {}, view, diagnostic) !=
            FoliagePageStatus::Ok ||
        view.TryFindPage(-1, 0, page) != FoliagePageStatus::Ok || page != 0 ||
        view.TryGetPlacement(0, decoded) != FoliagePageStatus::Ok || (decoded == placements[0]) == false)
    {
        return false;
    }

    ludus::foundation::Array<uint8> owned;
    ludus::foundation::Array<uint8> corrupt;
    if (owned.TryResize(written) == false || corrupt.TryResize(written) == false)
    {
        return false;
    }
    for (ludus::foundation::usize i = 0; i < written; ++i)
    {
        owned[i] = bytes[i];
        corrupt[i] = bytes[i];
    }
    corrupt[0] = 0;
    FoliagePageSetPublication publication;
    FoliagePageSetCandidate candidate;
    if (publication.TryStage(owned, binding, candidate, diagnostic) != FoliagePageStatus::Ok ||
        publication.TryPublish(candidate) != FoliagePublicationStatus::Ok)
    {
        return false;
    }
    namespace renderer = ludus::graphics::renderer;
    ludus::foundation::SharedPtr<const renderer::FoliageStand> stand;
    renderer::FoliageResidency residency;
    const renderer::FoliageExtraction extraction
    {
        .SpeciesKey = species[0].Key,
        .MaximumBytes = BUFFER_BYTES,
        .MaximumPages = 1,
    };
    if (renderer::ExtractFoliage(publication.GetAccepted(), extraction, stand, residency) !=
            ludus::graphics::rhi::RasterStatus::Ready ||
        residency.Placements != 1 || residency.Pages != 1 || stand.Get() == nullptr)
    {
        return false;
    }
    return PlayTree(publication.GetAccepted(), extraction, stand) == true &&
           publication.TryStage(corrupt, binding, candidate, diagnostic) == FoliagePageStatus::Malformed &&
           publication.TryPublish(candidate) == FoliagePublicationStatus::NotReady &&
           publication.GetAcceptedRevision() == 1 && publication.GetAcceptedBytes().GetSize() == written &&
           publication.GetAccepted().TryGetPlacement(0, decoded) == FoliagePageStatus::Ok && decoded == placements[0];
}
