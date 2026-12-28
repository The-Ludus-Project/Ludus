// ludus-sequence-capture: render a camera-only sequence as independent raster images.
// See docs/architecture/sequencer-cinematics.md, "Run a sequence capture".
#include "corridor_world.h"

#include <ludus/content/content.h>
#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/sequence_capture/plan.hpp>
#include <ludus/runtime/sequence_capture/raster.hpp>
#include <ludus/runtime/sequence_capture/runner.hpp>

#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_output.h"
#include "renderer_shadow.h"

#include <bit>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace capture = ludus::runtime::sequence_capture;
namespace content = ludus::content;
namespace corridor = ludus::tools::sequence_capture;
namespace rhi = ludus::graphics::rhi;
namespace rr = ludus::graphics::renderer;
namespace sequence_content = ludus::content::sequence_content;
namespace sequencer = ludus::gameplay::sequencer;
using Status = rhi::RasterStatus;

constexpr logging::LogCategory SEQUENCE_CAPTURE_LOG{"SequenceCapture"};

/// Process exit codes, documented in the sequencer guide.
enum class ExitCode : uint8
{
    Complete = 0,
    Usage = 1,
    InvalidSequence = 2,
    DeviceUnavailable = 3,
    OutputUnavailable = 4,
    CaptureFailed = 5,
};

constexpr uint32 DEFAULT_WIDTH = 320;
constexpr uint32 DEFAULT_HEIGHT = 180;
constexpr uint32 DEFAULT_RATE = 24;
/// Bound on each renderer setup stage and on one frame's progress before the run is abandoned.
constexpr uint64 DEFAULT_TIMEOUT_SECONDS = 600;
constexpr usize UUID_TEXT_BYTES = 36;
/// Float32 values hashed per corridor box: center, half extents and color.
constexpr usize BOX_HASH_VALUES = 9;
constexpr usize HEX_DIGITS_PER_BYTE = 2;
constexpr uint8 NIBBLE_BITS = 4;
constexpr uint8 NIBBLE_MASK = 0x0F;
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";
constexpr usize CUBE_VERTEX_COUNT = 8;
constexpr usize CUBE_INDEX_COUNT = 36;
/// Unit cube corners: bit 0 selects +X, bit 1 +Y and bit 2 +Z.
constexpr StaticArray<math::Vector3, CUBE_VERTEX_COUNT> CUBE_POSITIONS{
    math::Vector3{-1, -1, -1},
    math::Vector3{1, -1, -1},
    math::Vector3{-1, 1, -1},
    math::Vector3{1, 1, -1},
    math::Vector3{-1, -1, 1},
    math::Vector3{1, -1, 1},
    math::Vector3{-1, 1, 1},
    math::Vector3{1, 1, 1},
};
/// Counter-clockwise outward triangles, two per face: -X, +X, -Y, +Y, -Z, +Z.
constexpr StaticArray<uint32, CUBE_INDEX_COUNT> CUBE_INDICES{
    0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5, 0, 1, 5, 0, 5, 4, 2, 6, 7, 2, 7, 3, 0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6,
};

using DigestText = StaticArray<char, sizeof(content::Digest::Data) * HEX_DIGITS_PER_BYTE>;

std::string_view FormatDigest(const content::Digest& digest, DigestText& outText) noexcept
{
    for (usize index = 0; index < sizeof(digest.Data); ++index)
    {
        outText[index * HEX_DIGITS_PER_BYTE] = HEX_DIGITS[digest.Data[index] >> NIBBLE_BITS];
        outText[index * HEX_DIGITS_PER_BYTE + 1] = HEX_DIGITS[digest.Data[index] & NIBBLE_MASK];
    }
    return {outText.GetData(), outText.GetSize()};
}

/// SHA-256 of every box's center, half extents and color as little-endian float32, in table order.
content::Digest HashCorridorWorld() noexcept
{
    content::Hasher hasher;
    for (const corridor::CorridorBox& box : corridor::CORRIDOR_BOXES)
    {
        const StaticArray<float32, BOX_HASH_VALUES> values{box.CenterWorld.X,
                                                           box.CenterWorld.Y,
                                                           box.CenterWorld.Z,
                                                           box.HalfExtent.X,
                                                           box.HalfExtent.Y,
                                                           box.HalfExtent.Z,
                                                           box.Color.X,
                                                           box.Color.Y,
                                                           box.Color.Z};
        for (const float32 value : values)
        {
            uint8 bytes[sizeof(float32)]{};
            (void)TryWriteLittleEndian(std::bit_cast<uint32>(value), bytes);
            (void)hasher.Add({bytes, sizeof(bytes)});
        }
    }
    return hasher.Finish();
}

/// Describe every corridor box as a root object that accepts transform and visibility overrides.
bool TryMakeCorridorTargets(
    StaticArray<sequencer::SequenceSceneTarget, corridor::CORRIDOR_BOX_COUNT>& outTargets) noexcept
{
    StaticArray<sequencer::SequenceSceneTarget, corridor::CORRIDOR_BOX_COUNT> targets{};
    for (usize index = 0; index < corridor::CORRIDOR_BOX_COUNT; ++index)
    {
        const std::string_view object = corridor::CORRIDOR_BOX_OBJECTS[index];
        sequencer::SequenceSceneTarget& target = targets[index];
        if (identity::TryParseUuid(object.data(),
                                   object.size(),
                                   identity::UuidPolicy::RequireVersion4,
                                   target.Object.Value) != identity::UuidStatus::Success)
        {
            return false;
        }
        target.CanWriteLocalTransform = true;
        target.CanWriteVisibility = true;
        target.BaseTransformLocal.Translation = corridor::CORRIDOR_BOXES[index].CenterWorld;
    }
    outTargets = targets;
    return true;
}

struct Options final
{
    std::string_view Sequence = "";
    std::string_view Output = "";
    std::string_view World = corridor::CORRIDOR_WORLD_NAME;
    capture::SequenceCaptureSettings Settings{};
    uint32 PreparationDelayPolls = 0;
    uint32 ReadbackDelayPolls = 0;
    uint64 TimeoutSeconds = DEFAULT_TIMEOUT_SECONDS;
    /// TimeoutSeconds in NowTicks units, checked when parsed so no wait multiplies it again.
    uint64 TimeoutNanoseconds = DEFAULT_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
};

bool TryParseNumber(std::string_view text, uint64& outValue) noexcept
{
    return ParseUint64(text.data(), text.size(), outValue) == NumberParseStatus::Success;
}

bool TryParseNumber(std::string_view text, uint32& outValue) noexcept
{
    uint64 value = 0;
    return TryParseNumber(text, value) == true && TryIntegerCast(value, outValue) == true;
}

/// `N` or `N/D` frames per second, both positive; `N` means N/1.
bool TryParseRate(std::string_view text, sequencer::SequenceFrameRate& outRate) noexcept
{
    const usize slash = text.find('/');
    sequencer::SequenceFrameRate rate{};
    const std::string_view numerator = text.substr(0, slash);
    const bool hasDenominator = slash != std::string_view::npos;
    if (TryParseNumber(numerator, rate.Numerator) == false ||
        (hasDenominator == true && TryParseNumber(text.substr(slash + 1), rate.Denominator) == false) ||
        rate.Numerator == 0 || rate.Denominator == 0)
    {
        return false;
    }
    outRate = rate;
    return true;
}

void LogUsage() noexcept
{
    LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                    "Usage: ludus-sequence-capture --sequence FILE.luseq.json --output EXISTING_EMPTY_DIRECTORY "
                    "[--world corridor] [--width N] [--height N] [--rate N[/D], both positive] [--first ORDINAL] "
                    "[--count N] [--preparation-delay-polls N] [--readback-delay-polls N] "
                    "[--timeout-seconds N, 1 to 18446744073]");
}

bool TryParseOptions(int argumentCount, char** arguments, Options& outOptions) noexcept
{
    Options options;
    options.Settings.Width = DEFAULT_WIDTH;
    options.Settings.Height = DEFAULT_HEIGHT;
    options.Settings.Rate = {DEFAULT_RATE, 1};
    options.Settings.Limits = sequence_content::GetSequenceContentLimits();
    for (int32 index = 1; index < argumentCount; index += 2)
    {
        const std::string_view name = arguments[index];
        if (index + 1 >= argumentCount)
        {
            LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG, "Option {} needs a value.", name);
            return false;
        }
        const std::string_view value = arguments[index + 1];
        bool isValid = true;
        if (name == "--sequence")
        {
            options.Sequence = value;
        }
        else if (name == "--output")
        {
            options.Output = value;
        }
        else if (name == "--world")
        {
            options.World = value;
        }
        else if (name == "--width")
        {
            isValid = TryParseNumber(value, options.Settings.Width);
        }
        else if (name == "--height")
        {
            isValid = TryParseNumber(value, options.Settings.Height);
        }
        else if (name == "--rate")
        {
            isValid = TryParseRate(value, options.Settings.Rate);
        }
        else if (name == "--first")
        {
            isValid = TryParseNumber(value, options.Settings.FirstOrdinal);
        }
        else if (name == "--count")
        {
            isValid = TryParseNumber(value, options.Settings.FrameCount);
        }
        else if (name == "--preparation-delay-polls")
        {
            isValid = TryParseNumber(value, options.PreparationDelayPolls);
        }
        else if (name == "--readback-delay-polls")
        {
            isValid = TryParseNumber(value, options.ReadbackDelayPolls);
        }
        else if (name == "--timeout-seconds")
        {
            // Seconds must convert to nanoseconds without overflow, about 584 years at most.
            isValid =
                TryParseNumber(value, options.TimeoutSeconds) == true && options.TimeoutSeconds > 0 &&
                TryMultiply(options.TimeoutSeconds, time::NANOSECONDS_PER_SECOND, options.TimeoutNanoseconds) == true;
        }
        else
        {
            LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG, "Unknown option {}.", name);
            return false;
        }
        if (isValid == false)
        {
            LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG, "Option {} has an invalid value: {}.", name, value);
            return false;
        }
    }
    if (options.Sequence.empty() == true || options.Output.empty() == true)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG, "Both --sequence and --output are required.");
        return false;
    }
    outOptions = options;
    return true;
}

/// Poll a setup step until it leaves Pending/NotReady or the timeout elapses.
template <typename PollType>
Status WaitFor(rhi::DeviceHandle device, uint64 timeoutNanoseconds, PollType poll) noexcept
{
    const uint64 started = time::NowTicks();
    while (time::NowTicks() - started < timeoutNanoseconds)
    {
        (void)rhi::PollLifetime(device);
        const Status status = poll();
        if (status != Status::Pending && status != Status::NotReady)
        {
            return status;
        }
        threading::YieldThread();
    }
    return Status::Pending;
}

std::string_view GetBackendName(rhi::Backend backend) noexcept
{
    switch (backend)
    {
        case rhi::Backend::Vulkan:
            return "vulkan";
        case rhi::Backend::Metal:
            return "metal";
        case rhi::Backend::Direct3D12:
            return "direct3d12";
        case rhi::Backend::WebGPU:
            return "webgpu";
        case rhi::Backend::WebGL2:
            return "webgl2";
    }
    return "unknown";
}

/// The native backend Auto selection uses on this platform, for messages before a device exists.
constexpr std::string_view NATIVE_BACKEND =
#if defined(LUDUS_PLATFORM_MACOS)
    "Metal";
#elif defined(LUDUS_PLATFORM_WINDOWS)
    "Direct3D 12";
#else
    "Vulkan";
#endif

/// Renderer programs, unit cube and scene items owned for one run.
struct CorridorScene final
{
    rr::Renderer Renderer;
    rr::Mesh Cube{};
    StaticArray<rr::SceneItem, corridor::CORRIDOR_BOX_COUNT> Items{};
    StaticArray<capture::RasterSequenceBinding, corridor::CORRIDOR_BOX_COUNT> Bindings{};
};

Status PrepareRenderer(rhi::DeviceHandle device, uint64 timeoutNanoseconds, CorridorScene& inoutScene) noexcept
{
    rr::Renderer& renderer = inoutScene.Renderer;
    Status status =
        renderer.Initialize(device, ludus::shaders::renderer_flat::Vertex(), ludus::shaders::renderer_flat::Fragment());
    if (status != Status::Ready && status != Status::Pending)
    {
        return status;
    }
    status = WaitFor(device, timeoutNanoseconds, [&] { return renderer.Poll(); });
    if (status != Status::Ready)
    {
        return status;
    }
    status = renderer.InitializeViews(ludus::shaders::renderer_composite::Vertex(),
                                      ludus::shaders::renderer_composite::Fragment());
    if (status != Status::Ready && status != Status::Pending)
    {
        return status;
    }
    status = WaitFor(device, timeoutNanoseconds, [&] { return renderer.PollViews(); });
    if (status != Status::Ready)
    {
        return status;
    }
    status = renderer.InitializeLighting(ludus::shaders::renderer_output::Vertex(),
                                         ludus::shaders::renderer_output::Fragment(),
                                         ludus::shaders::renderer_shadow::Fragment());
    if (status != Status::Ready && status != Status::Pending)
    {
        return status;
    }
    status = WaitFor(device, timeoutNanoseconds, [&] { return renderer.PollLighting(); });
    if (status != Status::Ready)
    {
        return status;
    }
    const rr::MeshDescription cube
    {
        .Positions = CUBE_POSITIONS.GetData(),
        .VertexCount = CUBE_VERTEX_COUNT,
        .Indices = CUBE_INDICES.GetData(),
        .IndexCount = CUBE_INDEX_COUNT,
    };
    status = renderer.CreateMesh(cube, inoutScene.Cube);
    if (status != Status::Ready && status != Status::Pending)
    {
        return status;
    }
    status = WaitFor(device, timeoutNanoseconds, [&] { return renderer.GetStatus(inoutScene.Cube); });
    if (status != Status::Ready)
    {
        return status;
    }
    for (usize index = 0; index < corridor::CORRIDOR_BOX_COUNT; ++index)
    {
        const corridor::CorridorBox& box = corridor::CORRIDOR_BOXES[index];
        rr::SceneItem& item = inoutScene.Items[index];
        item.Geometry = inoutScene.Cube;
        item.Transform = math::ToAffine3(
        {
            .Translation = box.CenterWorld,
            .Rotation = math::QuaternionIdentity(),
            .Scale = box.HalfExtent,
        });
        item.Material.Color = {box.Color.X, box.Color.Y, box.Color.Z, 1};
        item.SourceId = index + 1;
        inoutScene.Bindings[index] =
        {
            .ItemIndex = index,
            .TargetIndex = index,
            .ItemToTarget = math::ToAffine3({ .Scale = box.HalfExtent }),
        };
    }
    return Status::Ready;
}

ExitCode ReportPreflight(const capture::SequenceCaptureDiagnostic& diagnostic) noexcept
{
    const std::string_view status = capture::GetSequenceCaptureStatusName(diagnostic.Status);
    if (diagnostic.Status == capture::SequenceCaptureStatus::UnsupportedAnimation)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                        "Track {} writes a channel that its World object does not accept. Disable the track, or "
                        "bind it to an object with a writable transform or visibility.",
                        diagnostic.TrackId);
    }
    else if (diagnostic.HasOrdinal == true)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                        "Frame {} cannot be sampled ({}). Check the camera lens keys around that time.",
                        diagnostic.Ordinal,
                        status);
    }
    else if (diagnostic.Sequence.Status == sequencer::SequenceStatus::MissingBinding)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                        "Binding {} names no object of the corridor World. Rebind it to one of the World's objects, "
                        "or disable its tracks.",
                        diagnostic.Sequence.BindingId);
    }
    else if (diagnostic.Sequence.Status == sequencer::SequenceStatus::ConflictingWriter)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                        "Tracks {} and {} write the same channel of binding {}. Mute or delete one of them.",
                        diagnostic.Sequence.TrackId,
                        diagnostic.Sequence.OtherTrackId,
                        diagnostic.Sequence.BindingId);
    }
    else if (diagnostic.Sequence.Status == sequencer::SequenceStatus::InsufficientPrecision)
    {
        LUDUS_LOG_ERROR(
            SEQUENCE_CAPTURE_LOG,
            "Track {} moves its object to where float32 positions are {} units apart; the capture needs {}. "
            "Move the scene closer to the World origin.",
            diagnostic.Sequence.TrackId,
            diagnostic.Sequence.AchievableResolutionWorld,
            sequencer::DEFAULT_SEQUENCE_POSITION_RESOLUTION_WORLD);
    }
    else
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                        "The sequence was rejected ({}, sequencer status {}, binding {}, track {}). A World "
                        "mismatch means the sequence does not name the built-in corridor World and its digest.",
                        status,
                        static_cast<uint32>(diagnostic.Sequence.Status),
                        diagnostic.Sequence.BindingId,
                        diagnostic.Sequence.TrackId);
    }
    return ExitCode::InvalidSequence;
}

/// Run every requested frame; owns the device for the call.
ExitCode Capture(const Options& options,
                 const capture::SequenceCapturePlan& plan,
                 std::string_view sequenceIdentity,
                 std::string_view sequenceDigest) noexcept
{
    rhi::DeviceDescription request;
    request.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    const rhi::DeviceStatus created =
        rhi::CreateDevice({}, { .Width = plan.GetWidth(), .Height = plan.GetHeight() }, request, device, surface);
    if (created != rhi::DeviceStatus::Ready && created != rhi::DeviceStatus::Pending)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                        "No usable {} device (device status {}). Install a {} driver with portable raster "
                        "support, such as Mesa lavapipe for Vulkan, then rerun. No images were written.",
                        NATIVE_BACKEND,
                        static_cast<uint32>(created),
                        NATIVE_BACKEND);
        return ExitCode::DeviceUnavailable;
    }
    struct DeviceOwner final
    {
        rhi::DeviceHandle Device;
        ~DeviceOwner() noexcept
        {
            (void)rhi::DestroyDevice(Device);
        }
    } owner{device};
    rhi::DeviceInfo info;
    const uint64 started = time::NowTicks();
    while (rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Pending &&
           time::NowTicks() - started < options.TimeoutNanoseconds)
    {
        threading::YieldThread();
    }
    if (rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                        "The {} device did not start (startup error {}). Check the driver installation and "
                        "rerun. No images were written.",
                        NATIVE_BACKEND,
                        static_cast<uint32>(info.Startup.Error));
        return ExitCode::DeviceUnavailable;
    }
    const std::string_view backend = GetBackendName(info.Startup.SelectedBackend);
    const std::string_view adapter = info.Adapter.Name.GetView();
    LUDUS_LOG_INFO(SEQUENCE_CAPTURE_LOG, "Rendering on {} adapter {}.", backend, adapter);

    CorridorScene scene;
    const Status prepared = PrepareRenderer(device, options.TimeoutNanoseconds, scene);
    capture::RasterSequenceFrameRenderer frames;
    if (prepared == Status::Ready)
    {
        const Status initialized = frames.Initialize(scene.Renderer,
                                                     device,
                                                     surface,
                                                     {scene.Items.GetData(), scene.Items.GetSize()},
                                                     {scene.Bindings.GetData(), scene.Bindings.GetSize()},
                                                     {
                                                         .PreparationDelayPolls = options.PreparationDelayPolls,
                                                         .ReadbackDelayPolls = options.ReadbackDelayPolls,
                                                     });
        if (initialized != Status::Ready)
        {
            LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                            "The corridor scene was rejected (status {}).",
                            static_cast<uint32>(initialized));
        }
    }
    ExitCode result = ExitCode::CaptureFailed;
    if (prepared != Status::Ready)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                        "The {} renderer programs did not become ready (status {}). Rebuild the tool with its "
                        "shaders for this backend. No images were written.",
                        backend,
                        static_cast<uint32>(prepared));
        result = ExitCode::DeviceUnavailable;
    }
    else
    {
        capture::SequenceCaptureRunner runner;
        const capture::SequenceCaptureStatus begun = runner.Start(plan,
                                                                  {
                                                                      .Sequence = sequenceIdentity,
                                                                      .SequenceDigest = sequenceDigest,
                                                                      .World = corridor::CORRIDOR_WORLD_DOCUMENT,
                                                                      .Backend = backend,
                                                                      .Adapter = adapter,
                                                                      .RendererProfile = "raster-flat-unlit",
                                                                  },
                                                                  options.Output);
        if (begun != capture::SequenceCaptureStatus::Success)
        {
            LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                            "Cannot start a run in {} ({}). Choose an existing directory without a run.json; "
                            "a run never overwrites earlier images.",
                            options.Output,
                            capture::GetSequenceCaptureStatusName(begun));
            result = ExitCode::OutputUnavailable;
        }
        else
        {
            capture::SequenceCaptureStatus status = capture::SequenceCaptureStatus::Pending;
            uint64 ordinal = runner.GetNextOrdinal();
            uint64 progress = time::NowTicks();
            while (status == capture::SequenceCaptureStatus::Pending)
            {
                status = runner.Service(frames);
                if (runner.GetNextOrdinal() != ordinal)
                {
                    ordinal = runner.GetNextOrdinal();
                    progress = time::NowTicks();
                }
                else if (time::NowTicks() - progress > options.TimeoutNanoseconds)
                {
                    (void)runner.Cancel(frames);
                    LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                                    "Frame {} made no progress for {} s on {}; the run was cancelled with {} "
                                    "images committed. Check the device, or raise --timeout-seconds.",
                                    ordinal,
                                    options.TimeoutSeconds,
                                    adapter,
                                    static_cast<uint64>(runner.GetCommittedFrameCount()));
                    status = capture::SequenceCaptureStatus::Cancelled;
                }
                else if (status == capture::SequenceCaptureStatus::Pending)
                {
                    threading::YieldThread();
                }
            }
            if (status == capture::SequenceCaptureStatus::Success)
            {
                LUDUS_LOG_INFO(SEQUENCE_CAPTURE_LOG,
                               "Committed {} images to {}.",
                               static_cast<uint64>(runner.GetCommittedFrameCount()),
                               options.Output);
                result = ExitCode::Complete;
            }
            else if (status != capture::SequenceCaptureStatus::Cancelled)
            {
                const capture::SequenceCaptureFailure failure = runner.GetFailure();
                LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                                "Frame {} failed ({}) on {} {}; {} images stay committed in {}. Fix the cause "
                                "and start a new run in another directory.",
                                failure.Ordinal,
                                capture::GetSequenceCaptureStatusName(failure.Status),
                                backend,
                                adapter,
                                static_cast<uint64>(runner.GetCommittedFrameCount()),
                                options.Output);
                result = failure.Status == capture::SequenceCaptureStatus::OutputExists ||
                                 failure.Status == capture::SequenceCaptureStatus::OutputFailed
                             ? ExitCode::OutputUnavailable
                             : ExitCode::CaptureFailed;
            }
        }
    }
    // RasterViewport and the snapshot go before the Renderer, which goes before the device.
    frames.Reset();
    (void)scene.Renderer.Release(scene.Cube);
    scene.Renderer.Reset();
    return result;
}

ExitCode Run(const Options& options) noexcept
{
    if (options.World != corridor::CORRIDOR_WORLD_NAME)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                        "Unknown World {}. This tool renders the built-in `corridor` World; Worlds from "
                        "projects are not captured from the command line yet.",
                        options.World);
        return ExitCode::Usage;
    }
    const usize slash = options.Sequence.rfind('/');
    const std::string_view root = slash == std::string_view::npos ? "." : options.Sequence.substr(0, slash + 1);
    const std::string_view name =
        slash == std::string_view::npos ? options.Sequence : options.Sequence.substr(slash + 1);
    content::Bytes bytes;
    if (content::ReadFile(root, name, sequence_content::MAX_SOURCE_BYTES, bytes) != content::Status::Ok)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG, "Cannot read {}. Check the path and permissions.", options.Sequence);
        return ExitCode::Usage;
    }
    sequence_content::SequenceDocument document;
    sequence_content::SequenceContentError error;
    if (sequence_content::TryReadSequenceSource(bytes.String(), document, error) !=
        sequence_content::SequenceContentStatus::Success)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG,
                        "{} is not a valid sequence: {}: {}. Fix that member and rerun.",
                        options.Sequence,
                        error.Field.View(),
                        error.Reason.Length > 0 ? error.Reason.View()
                                                : sequence_content::GetSequenceContentStatusName(error.Status));
        return ExitCode::InvalidSequence;
    }
    sequence_content::SequenceDefinitionView definition;
    if (sequence_content::TryMakeSequenceDefinition(document, definition) !=
        sequence_content::SequenceContentStatus::Success)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG, "{} could not be prepared; check its key ranges.", options.Sequence);
        return ExitCode::InvalidSequence;
    }
    sequencer::SequenceSceneCatalog catalog;
    catalog.SceneRevision = 1;
    catalog.HasContentDigest = true;
    const content::Digest worldDigest = HashCorridorWorld();
    for (usize index = 0; index < sizeof(worldDigest.Data); ++index)
    {
        catalog.ContentDigest[index] = worldDigest.Data[index];
    }
    if (identity::TryParseUuid(corridor::CORRIDOR_WORLD_DOCUMENT.data(),
                               corridor::CORRIDOR_WORLD_DOCUMENT.size(),
                               identity::UuidPolicy::RequireVersion4,
                               catalog.WorldDocument.Value) != identity::UuidStatus::Success)
    {
        return ExitCode::Usage;
    }
    StaticArray<sequencer::SequenceSceneTarget, corridor::CORRIDOR_BOX_COUNT> targets{};
    if (TryMakeCorridorTargets(targets) == false)
    {
        LUDUS_LOG_ERROR(SEQUENCE_CAPTURE_LOG, "The built-in corridor World has an invalid object identity.");
        return ExitCode::Usage;
    }
    catalog.Targets = {targets.GetData(), targets.GetSize()};
    capture::SequenceCapturePlan plan;
    capture::SequenceCaptureDiagnostic diagnostic;
    if (capture::TryPrepareSequenceCapture(definition.GetDefinition(), catalog, options.Settings, plan, diagnostic) !=
        capture::SequenceCaptureStatus::Success)
    {
        return ReportPreflight(diagnostic);
    }
    StaticArray<char, UUID_TEXT_BYTES + 1> sequenceText{};
    if (identity::FormatUuid(document.Sequence.Value, sequenceText.GetData(), sequenceText.GetSize()) !=
        identity::UuidStatus::Success)
    {
        return ExitCode::InvalidSequence;
    }
    DigestText digestText{};
    return Capture(options,
                   plan,
                   {sequenceText.GetData(), UUID_TEXT_BYTES},
                   FormatDigest(content::Hash(bytes.Data()), digestText));
}
} // namespace

int main(int argumentCount, char** arguments)
{
    logging::LogConfig logConfig;
    logConfig.EnableConsole = true;
    logConfig.EnableFile = false;
    logConfig.Mode = logging::LogMode::Synchronous;
    (void)logging::LogSystem::Initialize(logConfig);
    Options options;
    ExitCode result = ExitCode::Usage;
    if (TryParseOptions(argumentCount, arguments, options) == true)
    {
        result = Run(options);
    }
    else
    {
        LogUsage();
    }
    (void)logging::LogSystem::Shutdown();
    return static_cast<int>(result);
}
