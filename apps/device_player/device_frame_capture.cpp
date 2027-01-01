// Draws a prepared package on this computer with the device player's own code and saves the image. The device saves the
// same file, so the two can be compared (docs/architecture/playable-world-workflow.md, "Play on Device").
//
//   ludus_device_frame_capture <package directory> <existing output directory> <drawable width> <drawable height>
//   ludus_device_frame_capture --check <package directory> <expected identity>
//
//   ludus_device_frame_capture --exercise <package directory>
//
// --check admits the package as its target's device does, compiled shaders included, without a GPU.
// --exercise navigates by touch, rotates, suspends, recreates the device and resets the view. The captured view must
// then draw exactly its first image again.
#include "device_frame.h"
#include "device_player.h"

#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <new>
#include <string_view>

namespace
{
using namespace ludus;
using namespace ludus::device_player;
using foundation::uint32;
using foundation::uint64;
namespace logging = foundation::logging;
namespace time = foundation::time;

LUDUS_DEFINE_LOG_CATEGORY(LOG_DEVICE_CAPTURE, "DeviceCapture");

constexpr std::string_view CHECK_OPTION = "--check";
constexpr int CHECK_ARGUMENTS = 4;
constexpr std::string_view EXERCISE_OPTION = "--exercise";
constexpr int EXERCISE_ARGUMENTS = 3;
/// A portrait drawable, in pixels. Rotation swaps the two.
constexpr uint32 EXERCISE_WIDTH = 820;
constexpr uint32 EXERCISE_HEIGHT = 1180;
constexpr foundation::float32 EXERCISE_DRAG_PIXELS = 120;
constexpr uint64 EXERCISE_CONTACT = 1;
/// The oldest systems the targets support (device_package.py, TARGETS).
constexpr uint32 CHECKED_IPADOS_MAJOR = 17;
constexpr uint32 CHECKED_ANDROID_MAJOR = 10;

enum Argument : foundation::uint8
{
    ARGUMENT_PACKAGE = 1,
    ARGUMENT_OUTPUT,
    ARGUMENT_WIDTH,
    ARGUMENT_HEIGHT,
    ARGUMENT_COUNT,
};
constexpr uint32 DECIMAL_BASE = 10;
constexpr uint32 MAX_EXTENT = 16384;
constexpr uint64 TIMEOUT_NANOSECONDS = 180 * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Milliseconds(1);

[[nodiscard]] bool TryReadExtent(std::string_view text, uint32& outValue) noexcept
{
    uint32 value = 0;
    for (const char character : text)
    {
        if (character < '0' || character > '9' || value > MAX_EXTENT)
        {
            return false;
        }
        value = value * DECIMAL_BASE + static_cast<uint32>(character - '0');
    }
    outValue = value;
    return value > 0 && value <= MAX_EXTENT;
}

[[nodiscard]] foundation::core::UniquePtr<DevicePackage> LoadPackage(std::string_view directory,
                                                                     const PackageHost& host) noexcept
{
    DevicePackage* packageOrNull = new (std::nothrow) DevicePackage;
    foundation::core::UniquePtr<DevicePackage> package{packageOrNull};
    PackageProblem problem;
    if (package.Get() == nullptr || package->Load(directory, host, problem) == false)
    {
        LUDUS_LOG_ERROR(LOG_DEVICE_CAPTURE,
                        "The package was rejected ({}): {}",
                        DescribePackageStatus(problem.Status),
                        problem.Message.GetView());
        return {};
    }
    return package;
}

/// Admit the package as a device of its own target does.
[[nodiscard]] bool CheckPackage(std::string_view directory, std::string_view identity) noexcept
{
    PackageHost host
    {
        .Target = PackageTarget::IpadosMetal,
        .OsMajor = CHECKED_IPADOS_MAJOR,
        .Shaders = ShaderSource::DevicePrograms,
        .ExpectedIdentity = identity,
    };
    DevicePackage* firstOrNull = new (std::nothrow) DevicePackage;
    const foundation::core::UniquePtr<DevicePackage> first{firstOrNull};
    PackageProblem problem;
    if (first.Get() != nullptr && first->Load(directory, host, problem) == true)
    {
        return true;
    }
    if (problem.Status == PackageStatus::UnsupportedTarget)
    {
        host.Target = PackageTarget::AndroidVulkan;
        host.OsMajor = CHECKED_ANDROID_MAJOR;
    }
    return LoadPackage(directory, host).Get() != nullptr;
}

/// Advance until the image of the current view and size is complete.
[[nodiscard]] bool DrawCurrentView(DevicePlayer& inoutPlayer, uint32 width, uint32 height) noexcept
{
    const uint64 start = time::NowTicks();
    while (time::NowTicks() - start < TIMEOUT_NANOSECONDS)
    {
        const DeviceRenderer::Step step = inoutPlayer.Advance(width, height);
        if (step == DeviceRenderer::Step::Failed)
        {
            return false;
        }
        if (step == DeviceRenderer::Step::Idle && inoutPlayer.GetState() == PlayerState::Running)
        {
            return true;
        }
        foundation::threading::SleepFor(POLL_INTERVAL);
    }
    return false;
}

[[nodiscard]] bool AreFramesEqual(const DeviceFrame& left, const DeviceFrame& right) noexcept
{
    if (left.Width != right.Width || left.Height != right.Height || left.Pixels.GetSize() != right.Pixels.GetSize())
    {
        return false;
    }
    for (foundation::usize i = 0; i < left.Pixels.GetSize(); ++i)
    {
        if (left.Pixels[i] != right.Pixels[i])
        {
            return false;
        }
    }
    return true;
}

void DragFinger(DevicePlayer& inoutPlayer, uint64 generation) noexcept
{
    input::TouchRecord record;
    record.Source = input::RecordSource::Native;
    record.Kind = input::ContactKind::Finger;
    record.NativeContactKey = EXERCISE_CONTACT;
    record.SurfaceGeneration = generation;
    record.PositionPixel = {static_cast<foundation::float32>(EXERCISE_WIDTH) / 2,
                            static_cast<foundation::float32>(EXERCISE_HEIGHT) / 2};
    record.Phase = input::TouchPhase::Began;
    inoutPlayer.Ingest(record);
    static_cast<void>(inoutPlayer.Advance(EXERCISE_WIDTH, EXERCISE_HEIGHT));
    record.PositionPixel.X += EXERCISE_DRAG_PIXELS;
    record.Phase = input::TouchPhase::Moved;
    inoutPlayer.Ingest(record);
    static_cast<void>(inoutPlayer.Advance(EXERCISE_WIDTH, EXERCISE_HEIGHT));
    record.Phase = input::TouchPhase::Ended;
    inoutPlayer.Ingest(record);
}

[[nodiscard]] bool RejectStep(std::string_view step, const DevicePlayer& player) noexcept
{
    LUDUS_LOG_ERROR(LOG_DEVICE_CAPTURE, "The exercise stopped: {} {}", step, player.GetProblem());
    return false;
}

[[nodiscard]] bool Exercise(std::string_view directory) noexcept
{
    DevicePlayer player;
    foundation::core::UniquePtr<DevicePackage> package =
        LoadPackage(directory, { .Shaders = ShaderSource::RuntimeSource, .ExpectedIdentity = {} });
    if (package.Get() == nullptr)
    {
        return false;
    }
    player.Adopt(foundation::Move(package));
    platform::NativeWindowInfo window;
    window.Width = EXERCISE_WIDTH;
    window.Height = EXERCISE_HEIGHT;
    DeviceFrame captured;
    if (player.Open(window) == false || DrawCurrentView(player, EXERCISE_WIDTH, EXERCISE_HEIGHT) == false ||
        player.ReadFrame(captured) == false)
    {
        return RejectStep("the captured view was not drawn.", player);
    }
    uint64 generation = 1;
    player.SetInputGeneration(generation);
    DragFinger(player, generation);
    DeviceFrame moved;
    if (DrawCurrentView(player, EXERCISE_WIDTH, EXERCISE_HEIGHT) == false || player.IsAtCapturedView() == true ||
        player.ReadFrame(moved) == false || AreFramesEqual(captured, moved) == true)
    {
        return RejectStep("a drag did not move the view.", player);
    }
    DeviceFrame rotated;
    if (DrawCurrentView(player, EXERCISE_HEIGHT, EXERCISE_WIDTH) == false || player.IsAtCapturedView() == true ||
        player.ReadFrame(rotated) == false || rotated.Width <= moved.Width)
    {
        return RejectStep("rotation did not redraw the moved view at the new size.", player);
    }
    player.Suspend();
    // Input stays off until the next generation, like touches delivered while the app is in the background.
    DragFinger(player, generation);
    ++generation;
    player.SetInputGeneration(generation);
    DeviceFrame resumed;
    if (DrawCurrentView(player, EXERCISE_WIDTH, EXERCISE_HEIGHT) == false || player.ReadFrame(resumed) == false ||
        AreFramesEqual(moved, resumed) == false)
    {
        return RejectStep("the view changed while the app was in the background.", player);
    }
    DeviceFrame recreated;
    if (player.Open(window) == false || DrawCurrentView(player, EXERCISE_WIDTH, EXERCISE_HEIGHT) == false ||
        player.ReadFrame(recreated) == false || AreFramesEqual(moved, recreated) == false)
    {
        return RejectStep("a new device did not restore the moved view.", player);
    }
    player.ResetView();
    DeviceFrame reset;
    if (DrawCurrentView(player, EXERCISE_WIDTH, EXERCISE_HEIGHT) == false || player.IsAtCapturedView() == false ||
        player.ReadFrame(reset) == false || AreFramesEqual(captured, reset) == false)
    {
        return RejectStep("Reset View did not return to the captured image.", player);
    }
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the argument order of the command line.
[[nodiscard]] bool Capture(std::string_view directory, std::string_view output, uint32 width, uint32 height) noexcept
{
    DevicePlayer player;
    foundation::core::UniquePtr<DevicePackage> package =
        LoadPackage(directory, { .Shaders = ShaderSource::RuntimeSource, .ExpectedIdentity = {} });
    if (package.Get() == nullptr)
    {
        return false;
    }
    player.Adopt(foundation::Move(package));
    platform::NativeWindowInfo window;
    window.Width = width;
    window.Height = height;
    if (player.Open(window) == true)
    {
        const uint64 start = time::NowTicks();
        while (player.GetState() == PlayerState::Preparing && time::NowTicks() - start < TIMEOUT_NANOSECONDS)
        {
            if (player.Advance(width, height) != DeviceRenderer::Step::Failed)
            {
                foundation::threading::SleepFor(POLL_INTERVAL);
            }
        }
    }
    DeviceFrame frame;
    if (player.GetState() != PlayerState::Running || player.ReadFrame(frame) == false)
    {
        LUDUS_LOG_ERROR(LOG_DEVICE_CAPTURE,
                        "No image was drawn. {}",
                        player.GetProblem().empty() == true ? "The graph did not finish in time."
                                                            : player.GetProblem());
        return false;
    }
    if (WriteDeviceFrame(output, *player.GetPackageOrNull(), frame) == false)
    {
        LUDUS_LOG_ERROR(LOG_DEVICE_CAPTURE, "Could not write the image. Pass an existing, writable directory.");
        return false;
    }
    return true;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    logging::LogConfig config;
    config.EnableConsole = true;
    config.EnableFile = false;
    logging::LogSystem::Initialize(config);
    uint32 width = 0;
    uint32 height = 0;
    bool isOk = false;
    if (argumentCount == CHECK_ARGUMENTS && arguments[ARGUMENT_PACKAGE] == CHECK_OPTION)
    {
        isOk = CheckPackage(arguments[CHECK_ARGUMENTS - 2], arguments[CHECK_ARGUMENTS - 1]);
    }
    else if (argumentCount == EXERCISE_ARGUMENTS && arguments[ARGUMENT_PACKAGE] == EXERCISE_OPTION)
    {
        isOk = Exercise(arguments[EXERCISE_ARGUMENTS - 1]);
    }
    else if (argumentCount != ARGUMENT_COUNT || TryReadExtent(arguments[ARGUMENT_WIDTH], width) == false ||
             TryReadExtent(arguments[ARGUMENT_HEIGHT], height) == false)
    {
        LUDUS_LOG_ERROR(LOG_DEVICE_CAPTURE,
                        "Usage: ludus_device_frame_capture <package directory> <output directory> <width> <height>");
    }
    else
    {
        isOk = Capture(arguments[ARGUMENT_PACKAGE], arguments[ARGUMENT_OUTPUT], width, height);
    }
    logging::LogSystem::Shutdown();
    return isOk == true ? 0 : 1;
}
