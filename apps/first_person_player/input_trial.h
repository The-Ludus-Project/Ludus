#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/input/relative_pointer_motion.h>
#include <ludus/platform/frame_pacing.h>

#include <string_view>

namespace ludus::first_person
{
struct TrialInput final
{
    input::RelativePointerMotion Look;
    foundation::float32 Forward = 0;
    foundation::float32 Right = 0;
};

// A single launch, on the player thread. History doubles as the delay line.
// Record before camera/walking integration, finish only on a successful Present return.
class InputTrial final
{
public:
    [[nodiscard]] bool Configure(std::string_view mode,
                                 std::string_view delayTicks,
                                 std::string_view location,
                                 std::string_view directory) noexcept;
    [[nodiscard]] LUDUS_INLINE bool IsEnabled() const noexcept
    {
        return mOutput.IsOpen();
    }
    [[nodiscard]] LUDUS_INLINE bool IsLower() const noexcept
    {
        return mIsLower;
    }
    [[nodiscard]] LUDUS_INLINE bool IsScripted() const noexcept
    {
        return mMode == "script" || mMode == "walk" || usesController() == true;
    }
    [[nodiscard]] bool Pace() noexcept;
    [[nodiscard]] TrialInput Sample(TrialInput input, foundation::uint64 tick) noexcept;
    [[nodiscard]] bool RecordPose(foundation::math::Vector3d eyeWorld,
                                  foundation::float32 yaw,
                                  foundation::float32 pitch,
                                  foundation::math::Vector3 velocityWorld) noexcept;
    [[nodiscard]] bool FinishFrame(foundation::uint64 returned) noexcept;
    [[nodiscard]] bool Publish(foundation::uint32 width, foundation::uint32 height) noexcept;

private:
    [[nodiscard]] LUDUS_INLINE bool usesController() const noexcept
    {
        return mMode == "agent-aim" || mMode == "agent-route";
    }

    struct SampleRow final
    {
        TrialInput Input{};
        foundation::uint64 Target = 0;
        foundation::uint64 Wake = 0;
        foundation::uint64 Intended = 0;
        foundation::uint64 Received = 0;
        foundation::uint64 Tick = 0;
        foundation::uint64 Consumed = 0;
        foundation::uint64 Pose = 0;
        foundation::uint64 Returned = 0;
        foundation::math::Vector3d EyeWorld{};
        foundation::math::Vector3 VelocityWorld{};
        foundation::float32 Yaw = 0;
        foundation::float32 Pitch = 0;
    };

    platform::FramePacer mPacer;
    foundation::filesystem::WriteDirectory mOutput;
    foundation::Array<SampleRow> mRows;
    std::string_view mMode;
    foundation::usize mDelay = 0;
    foundation::usize mCount = 0;
    foundation::usize mNextEvent = 0;
    foundation::usize mMarkerFrame = 0;
    foundation::uint64 mStart = 0;
    bool mIsLower = false;
};
} // namespace ludus::first_person
