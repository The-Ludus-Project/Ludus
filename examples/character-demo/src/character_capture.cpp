#include "character_runs.h"
#include "character_script.h"
#include "skinning_profile.h"

#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#include <cstring>

namespace ludus::character_demo
{
namespace
{
using foundation::Array;
using foundation::StaticArray;
using foundation::uint8;
using rhi::RasterStatus;
constexpr foundation::logging::LogCategory CAPTURE_LOG{"CharacterCapture"};
constexpr uint32 CAPTURE_WIDTH = 960;
constexpr uint32 CAPTURE_HEIGHT = 720;
constexpr usize RGBA_CHANNELS = 4;
constexpr usize RGB_CHANNELS = 3;
/// Rows per readback; a band stays below the device's default transfer slice of 256 KiB.
constexpr uint32 BAND_ROWS = 48;
static_assert(CAPTURE_HEIGHT % BAND_ROWS == 0);
constexpr uint64 TIMEOUT_NANOSECONDS = 60 * foundation::time::NANOSECONDS_PER_SECOND;
/// CTest's skip code.
constexpr int UNAVAILABLE_EXIT_CODE = 77;
/// Binary portable pixmap header for the fixed capture extent.
constexpr std::string_view IMAGE_HEADER = "P6\n960 720\n255\n";

/// One moment of CHARACTER_SCRIPT worth looking at.
struct CaptureMoment final
{
    uint64 Tick = 0;
    std::string_view LitName;
    std::string_view MotionName;
    SceneCamera Camera;
};
constexpr SceneCamera SIDE_CAMERA{ .Distance = 3.2F, .YawRadians = 1.35F };
constexpr SceneCamera FRONT_CAMERA{ .Distance = 2.8F, .YawRadians = 0.55F };
constexpr SceneCamera FAR_CAMERA{ .Distance = 45 };
constexpr SceneCamera LEVEL_CAMERA{ .Distance = 2.8F, .YawRadians = 3.4F };
constexpr SceneCamera FORCED_CAMERA{ .Distance = 2.8F, .YawRadians = 3.4F, .ShouldForceDistantLevel = true };
constexpr usize MOMENT_COUNT = 8;
constexpr StaticArray<CaptureMoment, MOMENT_COUNT> MOMENTS{{
    {40, "01-idle.ppm", "01-idle-motion.ppm", FRONT_CAMERA},
    {150, "02-walk.ppm", "02-walk-motion.ppm", SIDE_CAMERA},
    {300, "03-run.ppm", "03-run-motion.ppm", { .Distance = 3.4F, .YawRadians = 2.3F }},
    {610, "04-walk-aim.ppm", "04-walk-aim-motion.ppm", { .Distance = 3.2F, .YawRadians = 2.1F }},
    {700, "05-aim-recoil.ppm", "05-aim-recoil-motion.ppm", { .Distance = 2.8F, .YawRadians = 2.4F }},
    // Adjacent ticks across a forced switch: the motion image must keep its history when the level changes.
    {880, "06-full-level.ppm", "06-full-level-motion.ppm", LEVEL_CAMERA},
    {881, "07-distant-level.ppm", "07-distant-level-motion.ppm", FORCED_CAMERA},
    {890, "08-far-away.ppm", "08-far-away-motion.ppm", FAR_CAMERA},
}};

/// Device, scene and readback target of a capture.
class CaptureSession final
{
public:
    CaptureSession() noexcept = default;
    ~CaptureSession() noexcept
    {
        mScene.Reset();
        if (mHasDevice == true)
        {
            (void)rhi::Destroy(mDevice, mTarget);
            (void)rhi::DestroyDevice(mDevice);
        }
    }
    CaptureSession(const CaptureSession&) = delete;
    CaptureSession& operator=(const CaptureSession&) = delete;

    /// @return Zero, or the process exit code of the failure.
    [[nodiscard]] int Open(const content::procedural::HumanRig& rig, const RunOptions& options) noexcept;
    [[nodiscard]] int Profile(const foundation::filesystem::WriteDirectory& directory,
                              const CharacterMotion& motion) noexcept;
    /// Submit frames until the scene presents the motion's current tick.
    [[nodiscard]] bool TryPresent(const CharacterMotion& motion, const SceneCamera& camera) noexcept;
    /// Draw the presented view again and publish it as an image.
    [[nodiscard]] bool TryWrite(const foundation::filesystem::WriteDirectory& directory,
                                std::string_view name,
                                SceneOutput output) noexcept;
    [[nodiscard]] const CharacterScene& GetScene() const noexcept
    {
        return mScene;
    }

private:
    template <typename Poll>
    [[nodiscard]] bool waitFor(RasterStatus status, const Poll& poll) noexcept;
    [[nodiscard]] bool submit(CharacterScene& inoutScene, SceneOutput output, bool shouldMeasure = false) noexcept;
    [[nodiscard]] bool measure(CharacterScene& inoutScene,
                               const CharacterMotion& motion,
                               bool hasShadow,
                               SkinningSample& outSample) noexcept;
    [[nodiscard]] bool checkControl(CharacterScene& inoutControl, const CharacterMotion& motion) noexcept;
    [[nodiscard]] bool readTarget(Array<uint8>& outPixels) noexcept;

    rhi::DeviceHandle mDevice;
    rhi::SurfaceHandle mSurface;
    rhi::TextureHandle mTarget;
    CharacterScene mScene;
    bool mHasDevice = false;
    bool mHasFormation = false;
    bool mShouldCompareCompute = false;
};

template <typename Poll>
bool CaptureSession::waitFor(RasterStatus status, const Poll& poll) noexcept
{
    const uint64 start = foundation::time::NowTicks();
    while (status == RasterStatus::Pending && foundation::time::NowTicks() - start < TIMEOUT_NANOSECONDS)
    {
        foundation::threading::YieldThread();
        if (rhi::PollLifetime(mDevice) != RasterStatus::Ready)
        {
            return false;
        }
        status = poll();
    }
    return status == RasterStatus::Ready;
}

int CaptureSession::Open(const content::procedural::HumanRig& rig, const RunOptions& options) noexcept
{
    rhi::DeviceDescription description;
    const bool shouldProfile = options.ShouldProfileSkinning;
    mHasFormation = options.HasFormation;
    mShouldCompareCompute = shouldProfile == true && options.ShouldComputeSkinning == true;
    if (mHasFormation == true)
    {
        constexpr uint32 DESCRIPTOR_LIMIT = 65536;
        constexpr uint32 RECORD_LIMIT = 4096;
        description.Storage.ResourcesPerKind = RECORD_LIMIT;
        description.Storage.BindingDescriptors = DESCRIPTOR_LIMIT;
    }
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = shouldProfile;
    const rhi::DeviceStatus started = rhi::CreateDevice({ .Name = "Character capture", .Version = 1 },
                                                        { .Width = CAPTURE_WIDTH, .Height = CAPTURE_HEIGHT },
                                                        description,
                                                        mDevice,
                                                        mSurface);
    if (started != rhi::DeviceStatus::Ready)
    {
        const bool isUnavailable = rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable;
        LUDUS_LOG_ERROR(CAPTURE_LOG, "[capability-unavailable:portable-raster] No adapter can draw the capture.");
        return isUnavailable == true ? UNAVAILABLE_EXIT_CODE : 1;
    }
    mHasDevice = true;
    rhi::MeasurementAdapter adapter;
    if (rhi::GetMeasurementAdapter(mDevice, adapter) == RasterStatus::Ready)
    {
        LUDUS_LOG_INFO(CAPTURE_LOG,
                       "Capturing on {} adapter '{}'.",
                       adapter.SoftwareKnown == true && adapter.Software == true ? "software" : "native",
                       adapter.Name);
    }
    if (shouldProfile == true)
    {
        const RasterStatus frame = rhi::ArmGpuTiming(mDevice);
        const RasterStatus passes = rhi::ArmGpuPassTimings(mDevice, true);
        if (frame == RasterStatus::Unsupported || passes == RasterStatus::Unsupported)
        {
            LUDUS_LOG_ERROR(
                CAPTURE_LOG,
                "[capability-unavailable:timestamp-queries] Use an adapter with frame and pass timestamps.");
            return UNAVAILABLE_EXIT_CODE;
        }
        if (frame != RasterStatus::Ready || passes != RasterStatus::Ready)
        {
            return 1;
        }
    }
    const rhi::TextureDescription target
    {
        .Width = CAPTURE_WIDTH,
        .Height = CAPTURE_HEIGHT,
        .Attachment = true,
    };
    const bool isReady =
        waitFor(rhi::CreateTexture(mDevice, target, {}, mTarget), [&] { return rhi::GetStatus(mDevice, mTarget); });
    return isReady == true && mScene.TryInitialize(mDevice,
                                                   rig,
                                                   CAPTURE_WIDTH,
                                                   CAPTURE_HEIGHT,
                                                   shouldProfile == false && options.ShouldComputeSkinning == true,
                                                   mHasFormation) == true
               ? 0
               : 1;
}

bool CaptureSession::submit(CharacterScene& inoutScene, SceneOutput output, bool shouldMeasure) noexcept
{
    if (rhi::BeginFrame(mDevice, mSurface) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    bool isDrawn = false;
    if (shouldMeasure == true)
    {
        constexpr std::string_view NAME = "A5 skinning";
        rhi::GpuScopeDescription description;
        if (rhi::MakeGpuScope(PROFILE_SCOPE, {NAME.data(), NAME.size()}, description) == true)
        {
            const rhi::GpuScope scope(mDevice, description);
            isDrawn = inoutScene.TryDraw(mSurface, mTarget, output);
        }
    }
    else
    {
        isDrawn = inoutScene.TryDraw(mSurface, mTarget, output);
    }
    rhi::SubmissionToken token;
    const RasterStatus ended = rhi::EndFrame(mDevice, token);
    return isDrawn == true && waitFor(ended, [&] { return rhi::GetStatus(mDevice, token); }) == true &&
           waitFor(rhi::GetStatus(mDevice, token), [&] { return rhi::GetStatus(mDevice, token); }) == true &&
           inoutScene.TryFinishFrame() == true;
}

bool CaptureSession::TryPresent(const CharacterMotion& motion, const SceneCamera& camera) noexcept
{
    const uint64 start = foundation::time::NowTicks();
    while (mScene.GetPresentedTick() != motion.GetReport().Tick)
    {
        if (foundation::time::NowTicks() - start > TIMEOUT_NANOSECONDS ||
            rhi::PollLifetime(mDevice) != RasterStatus::Ready || mScene.TryPrepare(motion, camera) == false)
        {
            return false;
        }
        if (mScene.GetPresentedTick() != motion.GetReport().Tick && submit(mScene, SceneOutput::Lit) == false)
        {
            return false;
        }
    }
    return true;
}

bool CaptureSession::readTarget(Array<uint8>& outPixels) noexcept
{
    constexpr usize ROW_BYTES = usize{CAPTURE_WIDTH} * RGBA_CHANNELS;
    constexpr usize BAND_BYTES = ROW_BYTES * BAND_ROWS;
    for (uint32 row = 0; row < CAPTURE_HEIGHT; row += BAND_ROWS)
    {
        rhi::ReadbackTicket ticket;
        const RasterStatus requested =
            rhi::RequestTextureReadback(mDevice, mTarget, {0, 0, row, CAPTURE_WIDTH, BAND_ROWS}, ROW_BYTES, ticket);
        const bool isRead = waitFor(requested, [&] { return rhi::GetStatus(mDevice, ticket); }) == true &&
                            rhi::CopyReadback(mDevice, ticket, outPixels.GetData() + row * ROW_BYTES, BAND_BYTES) ==
                                RasterStatus::Ready;
        (void)rhi::Release(mDevice, ticket);
        if (isRead == false)
        {
            return false;
        }
    }
    return true;
}

bool CaptureSession::measure(CharacterScene& inoutScene,
                             const CharacterMotion& motion,
                             bool hasShadow,
                             SkinningSample& outSample) noexcept
{
    if (inoutScene.TryPrepareReplay(motion, hasShadow, mShouldCompareCompute) == false ||
        rhi::ArmGpuTiming(mDevice) != RasterStatus::Ready ||
        rhi::ArmGpuPassTimings(mDevice, true) != RasterStatus::Ready ||
        submit(inoutScene, SceneOutput::Lit, true) == false)
    {
        return false;
    }
    rhi::GpuTiming frame;
    rhi::GpuPassTimings passes;
    const auto poll = [&] {
        if (rhi::GetGpuTiming(mDevice, frame) != RasterStatus::Ready ||
            rhi::GetGpuPassTimings(mDevice, passes) != RasterStatus::Ready)
        {
            return RasterStatus::Failed;
        }
        return frame.State == rhi::GpuTimingState::Pending || passes.State == rhi::GpuTimingState::Pending
                   ? RasterStatus::Pending
                   : RasterStatus::Ready;
    };
    return waitFor(poll(), poll) == true &&
           TryReadSample(frame,
                         passes,
                         hasShadow,
                         mShouldCompareCompute == true && &inoutScene != &mScene ? (mHasFormation == true ? 1 : 2) : 0,
                         outSample) == true;
}

bool CaptureSession::checkControl(CharacterScene& inoutControl, const CharacterMotion& motion) noexcept
{
    constexpr usize PIXELS = usize{CAPTURE_WIDTH} * CAPTURE_HEIGHT;
    Array<uint8> raster;
    Array<uint8> baked;
    const auto capture = [&](CharacterScene& inoutScene, Array<uint8>& outImage) {
        // First publish the shadowed pose. Read the subsequent lit presentation outside the timed interval.
        return outImage.TryResize(PIXELS * RGBA_CHANNELS) == true &&
               inoutScene.TryPrepareReplay(motion, true) == true && submit(inoutScene, SceneOutput::Lit) == true &&
               inoutScene.TryPrepareReplay(motion, false) == true && submit(inoutScene, SceneOutput::Lit) == true &&
               readTarget(outImage) == true;
    };
    if (capture(mScene, raster) == false || capture(inoutControl, baked) == false)
    {
        return false;
    }
    // Allow isolated rasterization differences at triangle edges and shadow boundaries.
    constexpr int CHANNEL_TOLERANCE = 2;
    constexpr usize MAX_DIFFERING_PIXELS = PIXELS / 1000;
    usize differing = 0;
    for (usize pixel = 0; pixel < PIXELS; ++pixel)
    {
        for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
        {
            const usize offset = pixel * RGBA_CHANNELS + channel;
            const int difference = raster[offset] - baked[offset];
            if (difference > CHANNEL_TOLERANCE || difference < -CHANNEL_TOLERANCE)
            {
                ++differing;
                break;
            }
        }
    }
    if (differing > MAX_DIFFERING_PIXELS)
    {
        LUDUS_LOG_ERROR(CAPTURE_LOG,
                        "A5 control differs at {} pixels (limit {}). Check the neutral rig and shaders.",
                        differing,
                        MAX_DIFFERING_PIXELS);
        return false;
    }
    return true;
}

int CaptureSession::Profile(const foundation::filesystem::WriteDirectory& directory,
                            const CharacterMotion& motion) noexcept
{
    rhi::MeasurementAdapter adapter;
    if (rhi::GetMeasurementAdapter(mDevice, adapter) != RasterStatus::Ready)
    {
        return 1;
    }
    CharacterScene control;
    const bool isReady = control.TryInitialize(mDevice,
                                               motion.GetRig(),
                                               CAPTURE_WIDTH,
                                               CAPTURE_HEIGHT,
                                               mShouldCompareCompute,
                                               mHasFormation,
                                               mShouldCompareCompute == true ? nullptr : &motion) == true &&
                         checkControl(control, motion) == true;
    if (isReady == false)
    {
        control.Reset();
        return 1;
    }
    SkinningProfile profile;
    profile.HasFormation = mHasFormation;
    profile.HasCompute = mShouldCompareCompute;
    profile.OutputBytes = graphics::renderer::GetRigidVertexBytes() *
                          (motion.GetRig().Levels[0].Positions.GetSize() +
                           (mHasFormation == true ? 0 : motion.GetRig().Levels[1].Positions.GetSize()));
    for (usize i = 0; i < PROFILE_WARMUP_PAIRS + PROFILE_PAIRS; ++i)
    {
        for (usize turn = 0; turn < 2; ++turn)
        {
            // Reverse both orders to avoid consistently giving one path a cold cache or hotter device.
            const bool hasShadow = (i + turn) % 2 != 0;
            const bool isRasterFirst = (i / 2 + turn) % 2 == 0;
            SkinningPair pair;
            if (measure(isRasterFirst == true ? mScene : control,
                        motion,
                        hasShadow,
                        isRasterFirst == true ? pair.Raster : pair.Control) == false ||
                measure(isRasterFirst == true ? control : mScene,
                        motion,
                        hasShadow,
                        isRasterFirst == true ? pair.Control : pair.Raster) == false)
            {
                control.Reset();
                LUDUS_LOG_ERROR(CAPTURE_LOG,
                                "Incomplete GPU timing at pair {}. Check frame and pass timestamp support.",
                                i);
                return 1;
            }
            if (i >= PROFILE_WARMUP_PAIRS)
            {
                (hasShadow == true ? profile.Multiple : profile.Single)[i - PROFILE_WARMUP_PAIRS] = pair;
            }
        }
    }
    control.Reset();
    if (TryPublishProfile(directory, adapter, motion.GetRig().Levels[0].Positions.GetSize(), profile) == false)
    {
        LUDUS_LOG_ERROR(CAPTURE_LOG, "Cannot write skinning.json. Pass an existing writable directory.");
        return 1;
    }
    return 0;
}

bool CaptureSession::TryWrite(const foundation::filesystem::WriteDirectory& directory,
                              std::string_view name,
                              SceneOutput output) noexcept
{
    constexpr usize PIXELS = usize{CAPTURE_WIDTH} * CAPTURE_HEIGHT;
    Array<uint8> pixels;
    Array<uint8> image;
    if (pixels.TryResize(PIXELS * RGBA_CHANNELS) == false ||
        image.TryResize(IMAGE_HEADER.size() + PIXELS * RGB_CHANNELS) == false || submit(mScene, output) == false)
    {
        return false;
    }
    if (readTarget(pixels) == false)
    {
        LUDUS_LOG_ERROR(CAPTURE_LOG, "Reading {} back from the adapter failed.", name);
        return false;
    }
    std::memcpy(image.GetData(), IMAGE_HEADER.data(), IMAGE_HEADER.size());
    uint8* output8 = image.GetData() + IMAGE_HEADER.size();
    for (usize pixel = 0; pixel < PIXELS; ++pixel)
    {
        std::memcpy(output8 + pixel * RGB_CHANNELS, pixels.GetData() + pixel * RGBA_CHANNELS, RGB_CHANNELS);
    }
    const foundation::filesystem::PublicationResult published =
        directory.Publish(name, {image.GetData(), image.GetSize()});
    if (published.Published == false)
    {
        LUDUS_LOG_ERROR(CAPTURE_LOG, "Cannot write {}. Pass an existing writable output directory.", name);
    }
    return published.Published;
}
} // namespace

int RunCapture(CharacterMotion& inoutMotion, const RunOptions& options) noexcept
{
    foundation::filesystem::WriteDirectory directory;
    if (directory.Open(options.CaptureDirectory).Succeeded() == false)
    {
        LUDUS_LOG_ERROR(CAPTURE_LOG,
                        "Cannot open {}. Pass an existing writable output directory.",
                        options.CaptureDirectory);
        return 1;
    }
    CaptureSession session;
    const int opened = session.Open(inoutMotion.GetRig(), options);
    if (opened != 0)
    {
        return opened;
    }
    if (options.ShouldProfileSkinning == true)
    {
        while (inoutMotion.GetReport().Tick < PROFILE_TICK)
        {
            if (inoutMotion.TryTick(GetScriptedInput(inoutMotion.GetReport().Tick)) == false)
            {
                return 1;
            }
        }
        return session.Profile(directory, inoutMotion);
    }
    for (const CaptureMoment& moment : MOMENTS)
    {
        while (inoutMotion.GetReport().Tick < moment.Tick)
        {
            // Only the final pair is presented. The first rebuilds motion history after a gap.
            // An adjacent capture keeps the preceding frame, even across a mesh level switch.
            const uint64 tick = inoutMotion.GetReport().Tick;
            const bool shouldPresent = moment.Tick - tick <= 2;
            if (inoutMotion.TryTick(GetScriptedInput(tick), shouldPresent) == false ||
                (shouldPresent == true && session.TryPresent(inoutMotion, moment.Camera) == false))
            {
                return 1;
            }
        }
        if (session.TryWrite(directory, moment.LitName, SceneOutput::Lit) == false ||
            session.TryWrite(directory, moment.MotionName, SceneOutput::Motion) == false)
        {
            return 1;
        }
        // Release builds compile the log statement out.
        [[maybe_unused]] const CharacterReport& report = inoutMotion.GetReport();
        const bool isShadowed = session.GetScene().GetShadowFallbacks() == 0;
        LUDUS_LOG_INFO(CAPTURE_LOG,
                       "{}: tick {}, state {} at {}, {} m/s, recoil {}, support hand {} m, level {}, shadows {}, "
                       "paired capture, last skipped tick {}.",
                       moment.LitName,
                       report.Tick,
                       static_cast<uint32>(report.State),
                       report.StateWeight,
                       report.Speed,
                       report.Recoil,
                       report.SupportHandError,
                       session.GetScene().GetPresentedLevel(),
                       isShadowed == true ? "applied" : "missing",
                       report.LastSkippedTick);
        if (isShadowed == false)
        {
            return 1;
        }
    }
    return 0;
}
} // namespace ludus::character_demo
