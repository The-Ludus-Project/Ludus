#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/runtime/game_api/api.h>

namespace ludus::runtime::game_api
{
// The ABI 1 players advance one tick per running callback. Presentation clocks
// and retained script pauses belong to their respective player loops.
inline constexpr float64 GAME_TICKS_PER_SECOND = 60;
inline constexpr float64 GAME_DELTA_SECONDS = 1.0 / GAME_TICKS_PER_SECOND;
inline constexpr uint32 GAME_WINDOW_WIDTH = 800;
inline constexpr uint32 GAME_WINDOW_HEIGHT = 600;

class GameFrameSequence final
{
public:
    [[nodiscard]] LUDUS_INLINE FrameInput MakeInput(bool shouldAdvance) const noexcept
    {
        return
        {
            .FrameIndex = mCompletedUpdates,
            .DeltaSeconds = GAME_DELTA_SECONDS,
            .ElapsedSeconds = static_cast<float64>(mSimulationTicks) * GAME_DELTA_SECONDS,
            .Width = GAME_WINDOW_WIDTH,
            .Height = GAME_WINDOW_HEIGHT,
            .Paused = static_cast<uint8>(shouldAdvance == false),
        };
    }

    // An interrupted or failed Update commits neither time nor its render output.
    [[nodiscard]] Status
    Update(const GameApiTable& table, GameInstance& inoutInstance, const FrameInput& input) noexcept
    {
        RenderParams render = {};
        const Status status = table.Update(&inoutInstance, &input, &render);
        if (status == Status::Ok)
        {
            mRender = render;
            ++mCompletedUpdates;
            if (input.Paused == 0)
            {
                ++mSimulationTicks;
            }
        }
        return status;
    }

    [[nodiscard]] LUDUS_INLINE uint64 GetCompletedUpdates() const noexcept
    {
        return mCompletedUpdates;
    }
    [[nodiscard]] LUDUS_INLINE uint64 GetSimulationTicks() const noexcept
    {
        return mSimulationTicks;
    }
    [[nodiscard]] LUDUS_INLINE const RenderParams& GetRender() const noexcept
    {
        return mRender;
    }

private:
    uint64 mCompletedUpdates = 0;
    uint64 mSimulationTicks = 0;
    RenderParams mRender;
};
} // namespace ludus::runtime::game_api
