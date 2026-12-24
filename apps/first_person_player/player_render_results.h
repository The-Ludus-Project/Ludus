#pragma once

#include "player_render_logic.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/result_readback.hpp>

namespace ludus::first_person
{
class PlayerRenderer;

/// Connects one World's render logic to its graph (RS6): applies the values that scripts write, and reads the
/// results they asked for. A World without logic ignores every call. Declare it after its PlayerRenderer.
class PlayerRenderResults final
{
public:
    /// Take logic that PlayerRenderLogic::Prepare accepted, before Activate.
    void Attach(foundation::UniquePtr<PlayerRenderLogic> logic) noexcept;
    /// Start the World's logic from its own values.
    /// @param previousOrNull The outgoing World, whose compatible Project values continue.
    /// @return False, with a logged repair, when the World must not be entered.
    [[nodiscard]] bool Activate(const RenderLogicIdentity& identity,
                                const PlayerRenderResults* previousOrNull,
                                RenderLogicTrace trace) noexcept;
    /// Borrow a receiver for development reports until the next call.
    void SetText(RenderLogicText* textOrNull) noexcept;
    /// Collect the results of the presented render, then run the operations before the next one and give their
    /// values to the graph. Call between frames, once the graph is ready.
    /// @param changes RENDER_LOGIC_* bits since the last call.
    /// @return True when the renderer must Update before it presents.
    [[nodiscard]] bool
    BeginRender(PlayerRenderer& inoutRenderer, foundation::uint32 changes, const RenderLogicTiming& timing) noexcept;
    /// Order the reads that are due after a successful Present.
    void OnPresented(const PlayerRenderer& renderer) noexcept;

private:
    void order(const PlayerRenderer& renderer) noexcept;
    [[nodiscard]] graphics::renderer::ReadbackStatus request(const PlayerRenderer& renderer,
                                                             foundation::uint32 position) noexcept;
    void collect(const PlayerRenderer& renderer) noexcept;
    [[nodiscard]] bool applyInputs(PlayerRenderer& inoutRenderer) noexcept;
    void reportReadFailure(foundation::uint32 position, std::string_view repair) noexcept;

    foundation::UniquePtr<PlayerRenderLogic> mLogicOrNull;
    foundation::Array<graphics::renderer::ReadbackSchedule> mSchedules;
    graphics::renderer::ResultReadback mReadback;
    foundation::FixedArray<graphics::renderer::RenderGraphPassInputs, content::render_graph_format::MAX_PASSES> mInputs;
    /// Nanoseconds to wait for the results of one render.
    foundation::uint64 mResultWait = 0;
    foundation::uint32 mGeneration = 1;
    foundation::uint32 mRequestSerial = 0;
    /// Bit i is the operation at plan position i.
    foundation::uint64 mDue = 0;
    foundation::uint64 mWaiting = 0;
    foundation::uint64 mOrdered = 0;
    foundation::uint64 mReportedReads = 0;
    bool mIsReadbackReady = false;
    bool mHasReportedInputs = false;
};
} // namespace ludus::first_person
