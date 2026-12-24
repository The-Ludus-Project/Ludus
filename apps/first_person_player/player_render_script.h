#pragma once

#include "player_render_logic_payload.h"

#include <ludus/foundation/base/pointer.hpp>

namespace ludus::first_person
{
/// Activation identity delivered to every script event. A World switch uses a new Generation, and a private
/// evaluation a nonzero Capture, so neither shares state with the live World.
struct RenderLogicIdentity final
{
    foundation::uint32 Generation = 1;
    foundation::uint32 Capture = 0;
};

/// Clock of one presentation. SimulationSeconds covers the fixed ticks since the
/// last presentation. It is zero while the World is paused or captured privately.
struct RenderLogicTiming final
{
    foundation::float64 PresentationSeconds = 0;
    foundation::float64 SimulationSeconds = 0;
    foundation::uint32 Epoch = 0;
};

/// Values one operation read from its completed render.
struct RenderLogicResult final
{
    static constexpr foundation::usize MAX_VALUES = 32;
    foundation::StaticArray<foundation::float64, MAX_VALUES> Values{};
    foundation::uint32 Count = 0;
    bool IsReady = false;
};

/// Receives development reports. A shipping payload never reaches it.
class RenderLogicText
{
public:
    /// @param operation Attachment ID.
    /// @param label Author's text, empty for a Luau report.
    /// @param ordinal Zero-based report within the evaluation.
    /// @param valueOrNull Reported number.
    virtual void Write(std::string_view operation,
                       std::string_view label,
                       foundation::uint32 ordinal,
                       const foundation::float64* valueOrNull) noexcept = 0;

protected:
    ~RenderLogicText() = default;
};

/// Identity of the Luau compiler paired with this player, empty for a player without the script provider.
[[nodiscard]] std::string_view GetBuiltScriptProfile() noexcept;

/// One Luau operation in its own interpreter. Owner thread only.
class PlayerRenderScript final
{
public:
    PlayerRenderScript() noexcept;
    ~PlayerRenderScript() noexcept;
    PlayerRenderScript(const PlayerRenderScript&) = delete;
    PlayerRenderScript& operator=(const PlayerRenderScript&) = delete;

    /// Load the bytecode of the operation at a plan position. The payload outlives the script.
    [[nodiscard]] RenderLogicStatus
    Load(const RenderLogicPayload& payload, foundation::uint32 position, const RenderLogicIdentity& identity) noexcept;
    /// Run one evaluation.
    /// @param resultOrNull Read values of a Completion operation that declares reads.
    /// @param inoutOutputs Current packed values of the operation's outputs. A value the script leaves out stays.
    /// @param outWritten Bit i is set when the script wrote packed output i.
    [[nodiscard]] runtime::render_callbacks::Status Evaluate(const runtime::render_callbacks::Request& request,
                                                             const RenderLogicTiming& timing,
                                                             const RenderLogicResult* resultOrNull,
                                                             foundation::BorrowedView<foundation::uint8> inoutOutputs,
                                                             foundation::uint64& outWritten,
                                                             RenderLogicText* textOrNull) noexcept;

private:
    struct State;
    foundation::UniquePtr<State> mState;
};
} // namespace ludus::first_person
