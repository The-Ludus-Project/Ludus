#include "internal/application.h"
#include "internal/gameplay_audio.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/platform/base/window.h>

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace
{
using namespace ludus::world_demo;
namespace platform = ludus::platform;
namespace audio = ludus::audio;
namespace timing = ludus::foundation::time;
namespace threading = ludus::foundation::threading;
constexpr uint32 WIDTH = 192;
constexpr uint32 HEIGHT = 128;

class TestWindow final : public platform::Window
{
public:
    LUDUS_INLINE TestWindow() noexcept : WindowBase({ .Name = {}, .Width = WIDTH, .Height = HEIGHT }) {}
    LUDUS_INLINE bool HandleEvent(const Event&) noexcept override
    {
        return true;
    }
    // Keep the window visible so simulation advances even when there is no drawable.
    LUDUS_INLINE void SetDrawable(bool hasDrawable) noexcept
    {
        mNativeWindowInfo.Width = hasDrawable == true ? WIDTH : 0;
        mNativeWindowInfo.Height = hasDrawable == true ? HEIGHT : 0;
    }
};

struct Player final
{
    Application App;
    LUDUS_INLINE ~Player() noexcept
    {
        App.Shutdown();
    }
};

void RunPlayer(audio::Mode mode)
{
    // Move the player within the guard's reach. The first tick commits a hit.
    std::string level(ExampleLevel());
    const std::string start = "\"x\": -6,";
    const usize position = level.find(start);
    REQUIRE(position != std::string::npos);
    level.replace(position, start.size(), "\"x\": 1.5,");
    audio::AudioSystem mixer;
    GameplayAudio audioOwner(mixer);
    const bool hasAudio = audioOwner.Prepare("impact", mode);
    REQUIRE(hasAudio == (mode == audio::Mode::Offline));
    Player player;
    Application& app = player.App;
    if (hasAudio == true)
    {
        app.SetGameplayAudio(audioOwner);
    }
    TestWindow* windowOrNull = new TestWindow;
    TestWindow& window = *windowOrNull;
    REQUIRE(app.Start(ludus::graphics::rhi::BackendSelection::Auto,
                      level.data(),
                      level.size(),
                      false,
                      UniquePtr<TestWindow>{windowOrNull}) == true);
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(15)) == timing::TimeStatus::Ok);
    uint64 callbacks = 0;
    const auto advance = [&]() {
        REQUIRE(deadline.IsExpired(timing::Now()) == false);
        const AppState state = app.Frame();
        REQUIRE(state != AppState::Failed);
        REQUIRE(state != AppState::Stopped);
        ++callbacks;
        if (hasAudio == true)
        {
            REQUIRE(audioOwner.GetStatistics().Services == callbacks);
        }
    };
    while (app.GetState() != AppState::Playing)
    {
        advance();
        threading::SleepFor(timing::Milliseconds(1));
    }
    const GameWorld& world = app.GetSession().World();
    REQUIRE(world.GetTick() == 0);
    const uint64 presented = app.GetPresentedFrames();
    window.SetDrawable(false);
    threading::SleepFor(timing::Milliseconds(70));
    advance();
    CHECK(app.GetPresentedFrames() == presented);
    CHECK(world.GetTick() == ludus::gameplay::world::MAXIMUM_CATCH_UP_TICKS);
    REQUIRE(world.GetOutbox().empty() == true);
    const Health* healthOrNull = world.HealthValues().Find(world.FindAuthored("player-start"));
    REQUIRE(healthOrNull != nullptr);
    CHECK(healthOrNull->Current == 2);
    const uint64 expected = hasAudio == true ? 1 : 0;
    CHECK(audioOwner.GetStatistics().Admitted == expected);
    window.SetDrawable(true);
    while (app.GetPresentedFrames() == presented)
    {
        advance();
        threading::SleepFor(timing::Milliseconds(1));
    }
    CHECK(audioOwner.GetStatistics().Admitted == expected);
}
} // namespace

TEST_CASE("A skipped World frame still plays a committed hit exactly once", "[world-demo][audio][gpu]")
{
    RunPlayer(audio::Mode::Offline);
}

TEST_CASE("World continues simulating and presenting with no audio output", "[world-demo][audio][gpu]")
{
    RunPlayer(audio::Mode::Disabled);
}
