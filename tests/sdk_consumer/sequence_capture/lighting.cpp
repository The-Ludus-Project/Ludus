// Installed-only sequence consumer. A stationary diffuse receiver faces an authored directional
// light which switches on at the camera cut. Delay the second submission or fail it before Ready.
#include "renderer_composite.h"

#include <ludus/content/content.h>
#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/sequence_capture/raster.hpp>

namespace
{
using namespace ludus::foundation;
namespace content = ludus::content;
namespace format = content::render_graph_format;
namespace graph = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace capture = ludus::runtime::sequence_capture;
namespace sequence = ludus::gameplay::sequencer;
using Phase = graph::RenderGraphCapturePhase;
using Status = capture::SequenceCaptureStatus;
using Raster = rhi::RasterStatus;
constexpr uint32 SIZE = 16;
constexpr uint32 SAMPLES = 4;
constexpr uint64 SEED = 71;
constexpr usize VERTICES = 3;
constexpr usize BINDINGS = 3;
constexpr uint64 LIGHT = 3;
constexpr float32 RADIUS = 8;
constexpr uint32 DELAY_POLLS = 7;
LUDUS_DEFINE_LOG_CATEGORY(LOG_SEQUENCE, "SequenceLighting");
/// Include cold software Vulkan shader preparation for the first submitted image.
constexpr uint64 TIMEOUT = 300 * time::NANOSECONDS_PER_SECOND;
constexpr uint8 WHITE = 255;
constexpr float32 COLOR_TOLERANCE = 1.0e-5F;
// Lambertian under a normal-incidence white directional light with unit illuminance.
constexpr float32 REFLECTANCE = 0.5F;
constexpr float32 EXPECTED_RADIANCE = REFLECTANCE / math::kPiF;
constexpr math::Vector3 EXPECTED_COLOR{EXPECTED_RADIANCE, EXPECTED_RADIANCE, EXPECTED_RADIANCE};
constexpr StaticArray<math::Vector3, VERTICES> POSITIONS{{{-RADIUS, -RADIUS, 0}, {RADIUS, -RADIUS, 0}, {0, RADIUS, 0}}};
constexpr StaticArray<uint32, VERTICES> INDICES{{0, 1, 2}};
constexpr uint32 MATERIAL = 0;

uint8 Encode(float32 value) noexcept
{
    return static_cast<uint8>(math::EncodeSrgb(math::Clamp(value, 0.0F, 1.0F)) * WHITE + 0.5F);
}

class Receiver final : public capture::SequenceFrameRenderer
{
public:
    Receiver(rhi::DeviceHandle device, rhi::SurfaceHandle surface, const graph::RenderGraphPackage& package)
        : mDevice(device), mSurface(surface), mPlan(package.GetPlan()),
          mPrograms(package.GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                        ludus::shaders::renderer_composite::Fragment()))
    {
    }

    Status Begin(const capture::SequenceCaptureFrame& frame,
                 BorrowedView<const sequence::SequenceTargetOverride> overrides,
                 uint32 width,
                 uint32 height) noexcept override
    {
        mGraph.Release();
        if (overrides.GetSize() != 1 || overrides[0].HasVisibility == false || frame.Time.Tick != frame.Ordinal ||
            frame.CameraBindingId != frame.Ordinal + 1 || frame.SamplingRevision != SEED + frame.Ordinal ||
            capture::TryBuildSequenceView(frame.Camera, width, height, mView) != Raster::Ready)
        {
            return Status::InvalidSequence;
        }
        mRevision = frame.SamplingRevision;
        mHasLight = overrides[0].IsVisible;
        mDelay = frame.Ordinal == 1 ? Delay : 0;
        graph::RenderGraphCaptureSettings settings;
        settings.TargetSamples = frame.Samples;
        for (uint32 i = 0; i < mPlan.Resources.GetSize(); ++i)
        {
            if (mPlan.Resources[i].IsExported == 1 && mPlan.Resources[i].Kind == format::Aspect::Color)
            {
                settings.Output = i;
                break;
            }
        }
        const Raster started = mGraph.Start(mDevice, mSurface, mPlan, mPrograms, width, height, settings);
        return started == Raster::Ready || started == Raster::Pending ? Status::Success : Status::RenderFailed;
    }

    Status Poll(capture::SequenceFrameImage& outImage) noexcept override
    {
        const Phase phase = mGraph.Service();
        if (phase == Phase::AwaitingScene)
        {
            if (mDelay > 0)
            {
                --mDelay;
                return Status::Pending;
            }
            if (ShouldFail == true && mHasLight == true)
            {
                return Status::RenderFailed;
            }
            return submit();
        }
        if (phase == Phase::Failed || phase == Phase::Stopped || phase == Phase::Idle)
        {
            return Status::RenderFailed;
        }
        if (phase != Phase::Complete)
        {
            return Status::Pending;
        }
        const BorrowedView<const graph::RenderGraphCapturePixel> pixels = mGraph.GetPixels();
        if (pixels.GetSize() != SIZE * SIZE || mGraph.Encode(mLinear) != Raster::Ready ||
            mDisplay.TryResize(pixels.GetSize() * capture::SEQUENCE_CAPTURE_PIXEL_BYTES) == false)
        {
            return Status::ReadbackFailed;
        }
        usize index = 0;
        for (const graph::RenderGraphCapturePixel& pixel : pixels)
        {
            mDisplay[index++] = Encode(pixel.Mean.X);
            mDisplay[index++] = Encode(pixel.Mean.Y);
            mDisplay[index++] = Encode(pixel.Mean.Z);
            mDisplay[index++] = WHITE;
        }
        Color = pixels[(SIZE / 2) * SIZE + SIZE / 2].Mean;
        outImage =
        {
            .Pixels = {mDisplay.GetData(), mDisplay.GetSize()},
            .RowPitch = SIZE * capture::SEQUENCE_CAPTURE_PIXEL_BYTES,
            .Width = SIZE,
            .Height = SIZE,
            .Linear = {mLinear.GetData(), mLinear.GetSize()},
            .Warmup = mGraph.GetInfo().WarmupSamples,
        };
        return Status::Success;
    }

    void Abandon() noexcept override
    {
        mGraph.Release();
    }

    math::Vector3 Color;
    bool ShouldFail = false;
    uint32 Delay = 0;

private:
    Status submit() noexcept
    {
        graph::RenderGraphMesh mesh;
        mesh.Geometry.Positions = POSITIONS.GetData();
        mesh.Geometry.VertexCount = POSITIONS.GetSize();
        mesh.Geometry.Indices = INDICES.GetData();
        mesh.Geometry.IndexCount = INDICES.GetSize();
        mesh.MaterialBindings = {&MATERIAL, 1};
        graph::RenderGraphItem item;
        item.SourceId = 1;
        item.MeshToWorld = math::Affine3::Identity();
        graph::SceneShaderMaterial material;
        material.BaseColor = {REFLECTANCE, REFLECTANCE, REFLECTANCE};
        material.Scattering.Model = content::scene_format::MaterialModel::Diffuse;
        const graph::DirectLight light{ .SourceId = LIGHT };
        graph::SceneShaderInputs inputs;
        inputs.Materials = {&material, 1};
        if (mHasLight == true)
        {
            inputs.Lights = {&light, 1};
        }
        Array<graph::ViewDescription> views;
        if (views.TryResize(math::Max(mPlan.Description.CameraCount, 1U), mView) == false)
        {
            return Status::OutOfMemory;
        }
        const Raster submitted =
            mGraph.SubmitScene({&mesh, 1}, {&item, 1}, {views.GetData(), views.GetSize()}, mRevision, &inputs);
        return submitted == Raster::Ready || submitted == Raster::Pending ? Status::Pending : Status::RenderFailed;
    }

    rhi::DeviceHandle mDevice;
    rhi::SurfaceHandle mSurface;
    graph::RenderGraphPlan mPlan;
    graph::RenderGraphPrograms mPrograms;
    graph::ViewDescription mView;
    uint64 mRevision = 0;
    uint32 mDelay = 0;
    bool mHasLight = false;
    Array<uint8> mLinear;
    Array<uint8> mDisplay;
    graph::RenderGraphCapture mGraph;
};

bool Prepare(bool isLit, capture::SequenceCapturePlan& outPlan)
{
    StaticArray<sequence::SequenceBinding, BINDINGS> bindings{};
    bindings[0].BindingId = 1;
    bindings[0].Camera.Pose.Position = {0, 0, 2};
    bindings[1].BindingId = 2;
    bindings[1].Camera.Pose.Position = {0.5, 0, 2};
    bindings[2] = { .BindingId = LIGHT, .Kind = sequence::SequenceBindingKind::LegacyWorldObject, .LegacyKey = "sun" };
    const StaticArray<sequence::SequenceVisibilityKey, 2> keys{{{0, false}, {1, isLit}}};
    const sequence::SequenceTrack track
    {
        .TrackId = 1,
        .BindingId = LIGHT,
        .Channel = sequence::SequenceChannel::Visibility,
        .VisibilityKeys = keys.AsView(),
    };
    const StaticArray<sequence::SequenceCameraInterval, 2> cuts{{{0, 1, 1}, {1, 2, 2}}};
    const sequence::SequenceSceneTarget target{ .LegacyKey = "sun", .CanWriteVisibility = true };
    sequence::SequenceWorldDigest digest{};
    digest[0] = 1;
    capture::SequenceCaptureDiagnostic problem;
    return capture::TryPrepareSequenceCapture(
               {
                   .World = { .ContentDigest = digest, .HasContentDigest = true },
                   .PlaybackEndTick = 2,
                   .Bindings = bindings.AsView(),
                   .Tracks = {&track, 1},
                   .CameraSelection = cuts.AsView(),
               },
               { .ContentDigest = digest, .HasContentDigest = true, .SceneRevision = 1, .Targets = {&target, 1} },
               { .Rate = {1, 1}, .Width = SIZE, .Height = SIZE },
               outPlan,
               problem) == Status::Success;
}

bool Run(Receiver& inoutReceiver,
         const capture::SequenceCapturePlan& plan,
         const capture::SequenceCaptureRunDescription& description,
         std::string_view directory)
{
    capture::SequenceCaptureRunner runner;
    if (runner.Start(plan, description, directory) != Status::Success)
    {
        return false;
    }
    const uint64 start = time::NowTicks();
    Status status = Status::Pending;
    while (status == Status::Pending && time::NowTicks() - start < TIMEOUT)
    {
        status = runner.Service(inoutReceiver);
        if (status == Status::Pending)
        {
            threading::SleepFor(time::Milliseconds(1));
        }
    }
    if (status == Status::Pending)
    {
        (void)runner.Cancel(inoutReceiver);
        LUDUS_LOG_ERROR(LOG_SEQUENCE, "Timed out in {} at ordinal {}", directory, runner.GetNextOrdinal());
        return false;
    }
    LUDUS_LOG_INFO(LOG_SEQUENCE,
                   "{} finished with {} after {} frames, receiver RGB ({}, {}, {})",
                   directory,
                   capture::GetSequenceCaptureStatusName(status),
                   runner.GetCommittedFrameCount(),
                   inoutReceiver.Color.X,
                   inoutReceiver.Color.Y,
                   inoutReceiver.Color.Z);
    if (inoutReceiver.ShouldFail == true)
    {
        return status == Status::RenderFailed && runner.GetFailure().Ordinal == 1 &&
               runner.GetCommittedFrameCount() == 1;
    }
    return status == Status::Success && runner.GetCommittedFrameCount() == (description.Proof.GetSize() == 0 ? 2 : 1);
}

bool CheckCut(rhi::DeviceHandle device, rhi::SurfaceHandle surface)
{
    content::Bytes bytes;
    graph::RenderGraphPackage package;
    if (content::ReadFile(".", "graph.lurgrt", format::MAX_PACKAGE_BYTES, bytes) != content::Status::Ok ||
        package.Decode({bytes.Data().data(), bytes.Data().size()}) != graph::RenderGraphPackageStatus::Ready)
    {
        return false;
    }
    rhi::DeviceInfo information;
    capture::SequenceCapturePlan plan;
    capture::SequenceCapturePlan previous;
    if (rhi::GetDeviceInfo(device, information) != rhi::DeviceStatus::Ready || Prepare(true, plan) == false ||
        Prepare(false, previous) == false)
    {
        return false;
    }
    Receiver receiver(device, surface, package);
    const uint64 postCut = 1;
    capture::SequenceCaptureRunDescription description
    {
        .Sequence = "sun-cut",
        .SequenceDigest = LIT_DIGEST,
        .World = "matte-receiver",
        .Backend = information.Startup.SelectedBackend == rhi::Backend::Metal ? "metal" : "vulkan",
        .Adapter = {information.Adapter.Name.GetData(), information.Adapter.Name.GetSize()},
        .RendererProfile = "ComputeBvh",
        .Samples = SAMPLES,
        .Seed = SEED,
        .Proof = {&postCut, 1},
    };
    if (Run(receiver, plan, description, "isolated") == false ||
        math::Distance(receiver.Color, EXPECTED_COLOR) > COLOR_TOLERANCE)
    {
        return false;
    }
    const math::Vector3 reference = receiver.Color;
    description.SequenceDigest = UNLIT_DIGEST;
    if (Run(receiver, previous, description, "unlit") == false || math::Length(receiver.Color) > COLOR_TOLERANCE)
    {
        return false;
    }
    description.SequenceDigest = LIT_DIGEST;
    description.Proof = {};
    if (Run(receiver, plan, description, "full") == false ||
        math::Distance(reference, receiver.Color) > COLOR_TOLERANCE)
    {
        return false;
    }
    receiver.Delay = DELAY_POLLS;
    if (Run(receiver, plan, description, "delayed") == false ||
        math::Distance(reference, receiver.Color) > COLOR_TOLERANCE)
    {
        return false;
    }
    receiver.ShouldFail = true;
    return Run(receiver, plan, description, "failed");
}
} // namespace

int main()
{
    logging::LogConfig configuration;
    configuration.EnableFile = false;
    configuration.EnableDebugger = false;
    (void)logging::LogSystem::Initialize(configuration);
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const bool isReady =
        rhi::CreateDevice({}, { .Width = SIZE, .Height = SIZE }, description, device, surface, nullptr) ==
        rhi::DeviceStatus::Ready;
    const bool isVerified = isReady == true && CheckCut(device, surface) == true;
    if (isReady == true)
    {
        (void)rhi::DestroyDevice(device);
    }
    rhi::Shutdown();
    (void)logging::LogSystem::Shutdown();
    return isVerified == true ? 0 : 1;
}
