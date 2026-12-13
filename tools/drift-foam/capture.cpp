// Standalone benchmark input adapter for Ludus-Sandbox's River Mouth.
// Build against the game and installed SDK as in drift-game-integration.md.
#include <ludus/foundation/base/types.h>

#include <game/game_render.h>
#include <game/ripple_game.h>
#include <ocean/ocean_clock.h>
#include <ocean/ocean_settings.h>
#include <ocean/ocean_uniforms.h>

#include <cstdio>

int main()
{
    namespace game = ludus::sandbox::game;
    namespace ocean = ludus::sandbox::ocean;
    using ludus::foundation::uint32;

    constexpr uint32 WIDTH = 640;
    constexpr uint32 HEIGHT = 360;
    constexpr uint32 APPROACH_TICKS = 300;
    constexpr uint32 WAKE_TICKS = 120;
    constexpr game::Point START_WORLD{-3.0, -54.0};
    constexpr game::Point END_WORLD{3.0, -54.0};
    game::RippleGame simulation;
    ocean::OceanSettings settings;
    settings.WaveIntensity = 0;
    ocean::SceneClock clock;
    if (simulation.SetSeaState(0) == false || simulation.StartCampaign() == false)
    {
        return 1;
    }
    for (uint32 tick = 0; tick < APPROACH_TICKS + WAKE_TICKS; ++tick)
    {
        if (tick == APPROACH_TICKS && (simulation.BeginStroke(START_WORLD) != game::PlacementResult::Queued ||
                                       simulation.EndStroke(END_WORLD) != game::PlacementResult::Placed))
        {
            return 1;
        }
        simulation.Tick();
        ocean::Advance(clock, settings, game::kTickSeconds, true);
        if (tick >= APPROACH_TICKS)
        {
            const ocean::OceanUniforms frame = game::BuildUniforms(settings, clock, WIDTH, HEIGHT, simulation, true);
            if (simulation.Phase() != game::GamePhase::Playing || std::fwrite(&frame, sizeof(frame), 1, stdout) != 1)
            {
                return 1;
            }
        }
    }
    return std::fflush(stdout) == 0 ? 0 : 1;
}
