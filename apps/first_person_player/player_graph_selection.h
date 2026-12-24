#pragma once

#include "player_graph_bindings.h"
#include "player_world.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>

#include <string_view>

// Session owner of the cooked World graph bindings (WB5). Each World is admitted against its own table row when it
// is prepared, before its renderer draws: the starting World may take an explicit request, every later World starts
// with its authored default. A rejection names the World, the choice and the repair; it never substitutes another
// graph. See docs/architecture/playable-world-workflow.md, "Play a World with its bound render graph".
namespace ludus::first_person
{
/// The command-line request: the cooked package, an optional explicit choice and the expected binding revision.
struct PlayerGraphRequest final
{
    std::string_view Directory;     ///< The cooked LudusBoundGraphs generation; empty plays Engine Raster.
    std::string_view Graph;         ///< Explicit graph for the starting World; empty selects its default.
    std::string_view Configuration; ///< Explicit configuration; empty follows the selection rules.
    std::string_view Revision;      ///< Expected binding revision (SHA-256 or "legacy"); empty accepts the table's.
};

class PlayerGraphSelection final
{
public:
    /// Load and verify the table. True without a directory (Engine Raster); false with a logged repair otherwise.
    [[nodiscard]] bool Open(const PlayerGraphRequest& request) noexcept;
    /// Whether a cooked table selects each World's graph.
    [[nodiscard]] bool IsEnabled() const noexcept;
    /// Admit a prepared World's choice and give a cooked graph to its renderer before the renderer's first Resize.
    /// Its render logic is checked against this player's providers and attached, not started. Engine Raster keeps the
    /// built-in graph. False, with a logged repair, when the choice is unavailable.
    [[nodiscard]] bool Apply(PlayerWorld& inoutWorld, bool isStart) noexcept;
    /// Apply's checks for the starting World without a device: table membership, payload identity, Metal shaders,
    /// decoding, the CPU interface and the render logic providers. Logs the admitted choice or the repair.
    [[nodiscard]] bool Check(const PlayerWorld& world) noexcept;

private:
    /// What one World draws with. Both are null for Engine Raster.
    struct Prepared final
    {
        foundation::core::UniquePtr<graphics::renderer::RenderGraphPackage> PackageOrNull;
        foundation::core::UniquePtr<PlayerRenderLogic> LogicOrNull;
    };

    [[nodiscard]] bool prepare(const PlayerWorld& world, bool isStart, Prepared& outPrepared) const noexcept;
    [[nodiscard]] bool prepareLogic(const BoundGraphChoice& choice,
                                    std::string_view source,
                                    foundation::core::UniquePtr<PlayerRenderLogic>& outLogicOrNull) const noexcept;
    void logChoices(std::string_view source) const noexcept;

    PlayerGraphBindings mBindings;
    PlayerGraphRequest mRequest;
    bool mIsEnabled = false;
};
} // namespace ludus::first_person
