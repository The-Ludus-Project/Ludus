#include "player_graph_selection.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <new>

namespace ludus::first_person
{
using namespace foundation;
namespace rr = graphics::renderer;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_PLAYER_GRAPHS, "FirstPersonPlayerGraphs");
// The macOS player draws Metal; another cooked profile is unavailable here.
constexpr std::string_view PLAYER_PROFILE = "metal";
constexpr std::string_view ENGINE_RASTER_NAME = "Engine Raster";
// Choices named in one rejection; the full list stays in the table.
constexpr usize MAX_LISTED_CHOICES = 16;
} // namespace

bool PlayerGraphSelection::Open(const PlayerGraphRequest& request) noexcept
{
    mRequest = request;
    mIsEnabled = request.Directory.empty() == false;
    if (mIsEnabled == false)
    {
        if (request.Graph.empty() == false || request.Configuration.empty() == false)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                            "[bound-graph:Unavailable] A graph request needs --bound-graphs. Cook the bound graphs "
                            "with ludus render-graph cook-bindings and pass the published generation.");
            return false;
        }
        return true;
    }
    const BoundGraphStatus status = mBindings.Load(request.Directory);
    if (status == BoundGraphStatus::Unreadable)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:Unreadable] Cannot read {} in {}. Cook the bound graphs again or Play again.",
                        BOUND_GRAPH_TABLE,
                        request.Directory);
        return false;
    }
    if (status != BoundGraphStatus::Ok)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:{}] The bound graph table in {} cannot be used. Cook the bound graphs again "
                        "with this SDK.",
                        DescribeBoundGraphStatus(status),
                        request.Directory);
        return false;
    }
    if (request.Revision.empty() == false && request.Revision != mBindings.GetBindingRevision())
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:Stale] The bound graphs were cooked for binding revision {}, but Play asked for "
                        "{}. Save ludus.rendering.json and Play again so the graphs are cooked from it.",
                        mBindings.GetBindingRevision(),
                        request.Revision);
        return false;
    }
    return true;
}

bool PlayerGraphSelection::IsEnabled() const noexcept
{
    return mIsEnabled;
}

void PlayerGraphSelection::logChoices(std::string_view source) const noexcept
{
    Array<BoundGraphChoice> choices;
    String list;
    if (mBindings.ListWorldChoices(source, choices) != BoundGraphStatus::Ok)
    {
        return;
    }
    for (usize i = 0; i < choices.GetSize() && i < MAX_LISTED_CHOICES; ++i)
    {
        const std::string_view parts[] = {i == 0 ? std::string_view{} : std::string_view{", "},
                                          choices[i].Graph,
                                          "#",
                                          choices[i].Configuration};
        if (list.TryAppendMany(parts) != StringStatus::Ok)
        {
            return;
        }
    }
    LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS, "World {} may use {}.", source, list.GetView());
}

bool PlayerGraphSelection::prepare(const PlayerWorld& world,
                                   bool isStart,
                                   core::UniquePtr<rr::RenderGraphPackage>& outPackageOrNull) const noexcept
{
    const std::string_view source = world.GetSource();
    if (source.empty() == true)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:OutOfScope] World {} was prepared without its project path, so its bound graph "
                        "cannot be found. Prepare the World again with this Editor.",
                        world.GetIdentity());
        return false;
    }
    const std::string_view graph = isStart == true ? mRequest.Graph : std::string_view{};
    const std::string_view configuration = isStart == true ? mRequest.Configuration : std::string_view{};
    BoundGraphChoice choice;
    const BoundGraphStatus selected =
        mBindings.SelectWorld(source, { .Graph = graph, .Configuration = configuration }, choice);
    if (selected == BoundGraphStatus::OutOfScope)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:OutOfScope] World {} is not included in the bound graphs. Cook them with this "
                        "World, or play an included World.",
                        source);
        return false;
    }
    if (selected != BoundGraphStatus::Ok)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:Denied] {}#{} is not allowed for World {}. Choose one of its graphs, or bind the "
                        "graph to this World and cook again.",
                        graph.empty() == true ? std::string_view{"(default)"} : graph,
                        configuration.empty() == true ? std::string_view{"(default)"} : configuration,
                        source);
        logChoices(source);
        return false;
    }
    if (choice.IsEngineRaster() == true)
    {
        LUDUS_LOG_INFO(LOG_PLAYER_GRAPHS,
                       "World graph {}#{} for {} ({}, binding {}).",
                       choice.Graph,
                       choice.Configuration,
                       source,
                       ENGINE_RASTER_NAME,
                       mBindings.GetBindingRevision());
        outPackageOrNull.Reset();
        return true;
    }
    if (mBindings.HasProfile(choice, PLAYER_PROFILE) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:Unavailable] {}#{} for World {} has no {} shaders, which this player draws. Add "
                        "\"{}\" to the graph's profiles and cook again, or choose another graph for this World.",
                        choice.Graph,
                        choice.Configuration,
                        source,
                        PLAYER_PROFILE,
                        PLAYER_PROFILE);
        logChoices(source);
        return false;
    }
    Array<uint8> bytes;
    const BoundGraphStatus read = mBindings.ReadRuntime(choice, bytes);
    if (read != BoundGraphStatus::Ok)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:{}] The cooked graph {} ({}#{}) for World {} is missing or differs from its "
                        "content identity. Cook the bound graphs again.",
                        read == BoundGraphStatus::Damaged ? std::string_view{"Damaged"}
                                                          : std::string_view{"Unreadable"},
                        choice.Artifact,
                        choice.Graph,
                        choice.Configuration,
                        source);
        return false;
    }
    core::UniquePtr<rr::RenderGraphPackage> package;
    package.Reset(new (std::nothrow) rr::RenderGraphPackage);
    if (package.Get() == nullptr ||
        package->Decode({bytes.GetData(), bytes.GetSize()}) != rr::RenderGraphPackageStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:Damaged] Cannot decode the cooked graph {}#{} for World {}. Cook the bound "
                        "graphs again with the SDK that built this player.",
                        choice.Graph,
                        choice.Configuration,
                        source);
        return false;
    }
    if (IsPlayerGraphInterface(*package) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:Unavailable] {}#{} for World {} declares per-draw values or scene inputs that "
                        "the first-person player does not supply; the player draws graphs with Engine Raster's "
                        "interface. Remove those inputs, or choose another graph for this World.",
                        choice.Graph,
                        choice.Configuration,
                        source);
        logChoices(source);
        return false;
    }
    LUDUS_LOG_INFO(LOG_PLAYER_GRAPHS,
                   "World graph {}#{} for {} (artifact {}, binding {}).",
                   choice.Graph,
                   choice.Configuration,
                   source,
                   choice.Artifact,
                   mBindings.GetBindingRevision());
    outPackageOrNull = Move(package);
    return true;
}

bool PlayerGraphSelection::Apply(PlayerWorld& inoutWorld, bool isStart) noexcept
{
    if (mIsEnabled == false)
    {
        return true;
    }
    core::UniquePtr<rr::RenderGraphPackage> package;
    if (prepare(inoutWorld, isStart, package) == false)
    {
        return false;
    }
    if (package.Get() != nullptr && inoutWorld.Renderer.UseCookedGraph(Move(package)) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_GRAPHS,
                        "[bound-graph:Unavailable] The renderer of World {} already draws. Restart Play.",
                        inoutWorld.GetSource());
        return false;
    }
    return true;
}

bool PlayerGraphSelection::Check(const PlayerWorld& world) noexcept
{
    if (mIsEnabled == false)
    {
        LUDUS_LOG_INFO(LOG_PLAYER_GRAPHS, "World graph {} for {}.", ENGINE_RASTER_NAME, world.GetSource());
        return true;
    }
    core::UniquePtr<rr::RenderGraphPackage> package;
    return prepare(world, true, package);
}
} // namespace ludus::first_person
