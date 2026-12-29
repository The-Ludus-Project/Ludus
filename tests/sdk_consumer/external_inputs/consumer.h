#pragma once
#include "renderer_composite.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/external_input.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/render_script_staging/world_record.hpp>
#include <ludus/runtime/world_data/authored_world_source.hpp>
#include <ludus/runtime/world_data_publication/publisher.hpp>

#include <bit>
#include <initializer_list>
#include <new>
#include <string_view>

namespace external_inputs
{
using namespace ludus::foundation;
using namespace ludus::runtime::render_script_staging;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
namespace composite = ludus::shaders::renderer_composite;

using RasterStatus = rhi::RasterStatus;
using Error = renderer::RenderGraphExternalInputError;

constexpr logging::LogCategory LOG_INPUTS{"ExternalInputs"};
constexpr uint64 TIMEOUT = 120 * time::NANOSECONDS_PER_SECOND;
constexpr uint32 WIDTH = 8;
constexpr uint32 HEIGHT = 2;
constexpr usize PIXEL_COUNT = static_cast<usize>(WIDTH) * HEIGHT;
constexpr usize CAPACITY = 4;
constexpr usize VECTOR_WIDTH = 3;
constexpr usize ROW_WORDS = 4;
constexpr usize EDGE_FIELDS = 3;
constexpr usize EDGE_WORDS = ROW_WORDS * EDGE_FIELDS;
constexpr usize EDGE_BYTES = EDGE_WORDS * sizeof(uint32);
using PixelSums = StaticArray<math::Vector4, PIXEL_COUNT * renderer::RENDER_GRAPH_ACCUMULATION_WORDS>;
inline bool Expect(bool isMet, std::string_view what) noexcept
{
    if (isMet == false)
    {
        LUDUS_LOG_ERROR(LOG_INPUTS, "Failed: {}", what);
    }
    return isMet;
}
template <typename Poll>
bool WaitUntilReady(std::string_view operation, RasterStatus status, Poll poll) noexcept
{
    const uint64 start = time::NowTicks();
    while ((status == RasterStatus::Pending || status == RasterStatus::NotReady) && time::NowTicks() - start < TIMEOUT)
    {
        threading::YieldThread();
        status = poll();
    }
    if (status != RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_INPUTS, "{} returned status {}", operation, static_cast<uint32>(status));
    }
    return status == RasterStatus::Ready;
}

namespace data = ludus::runtime::world_data;
/// Find the generated layout of one record type for the running backend. Strides differ between this example's types.
inline const WorldRecordLayout*
FindLayoutOrNull(BorrowedView<const WorldRecordLayout> layouts, usize stride, format::ShaderTarget target) noexcept
{
    for (const WorldRecordLayout& layout : layouts)
    {
        if (layout.Stride == stride && layout.Key.Target == target)
        {
            return &layout;
        }
    }
    return nullptr;
}
/// One graph with its own activation, with optional borrowed physical inputs.
struct Consumer final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    renderer::RenderGraphActivation Activation{};
    uint32 ImagePass = 0; ///< Pass that shades the image.

    const renderer::SceneShaderInputs* SceneOrNull = nullptr;
    renderer::ViewDescription View{};
    uint64 ContentRevision = 1;

    [[nodiscard]] bool Load(std::string_view path) noexcept
    {
        return stage(path, true);
    }
    /// Offer another graph while the current one keeps drawing.
    [[nodiscard]] bool Reload(std::string_view path) noexcept
    {
        return stage(path, false);
    }
    [[nodiscard]] RasterStatus Update(uint64 revision) noexcept
    {
        renderer::ViewDescription camera = View;
        camera.OrthographicCamera = true;
        renderer::SceneShaderInputs scene;
        renderer::RenderGraphReport report;
        // One content revision lets the graph keep its prepared scene when only the records change.

        const BorrowedView<const renderer::RenderGraphItem> noItems{};
        return Activation.Update({},
                                 noItems,
                                 {&camera, 1},
                                 revision,
                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                 report,
                                 SceneOrNull == nullptr ? &scene : SceneOrNull,
                                 ContentRevision);
    }
    /// Offer the scene, draw one sample and wait for the submission.
    [[nodiscard]] bool Draw(uint64 revision) noexcept
    {
        rhi::SubmissionToken completion;
        return WaitUntilReady("preparing a frame", Update(revision), [&] { return Activation.Poll(); }) == true &&
               waitForCandidate(true) == true &&
               Expect(Activation.GetActiveOrNull() != nullptr, "an active graph") == true &&
               Expect(Activation.GetActiveOrNull()->Render(Surface, WIDTH, HEIGHT, completion) == RasterStatus::Ready,
                      "rendering") == true &&
               WaitUntilReady("waiting for a submission", RasterStatus::Pending, [&] {
                   return rhi::GetStatus(Device, completion);
               });
    }
    template <typename T, usize N>
    [[nodiscard]] bool Read(rhi::BufferHandle buffer, StaticArray<T, N>& outValues) noexcept
    {
        rhi::ReadbackTicket ticket;
        const RasterStatus requested = rhi::RequestBufferReadback(Device, buffer, 0, sizeof(outValues), ticket);
        if (WaitUntilReady("readback", requested, [&] { return rhi::GetStatus(Device, ticket); }) == false)
        {
            return false;
        }
        const RasterStatus copied =
            rhi::CopyReadback(Device, ticket, reinterpret_cast<uint8*>(outValues.GetData()), sizeof(outValues));
        return Expect(rhi::Release(Device, ticket) == RasterStatus::Ready && copied == RasterStatus::Ready, "readback");
    }
    /// Compare the first sample of every pixel column with a linear color. Rebinding restarts accumulation, so more
    /// than one sample would mix two publications.
    template <typename GetColor>
    [[nodiscard]] bool CheckPixels(GetColor getColor) noexcept
    {
        rhi::BufferHandle buffer;
        PixelSums sums{};
        if (Expect(Activation.GetActiveOrNull()->GetAccumulation(ImagePass, buffer) == RasterStatus::Ready,
                   "accumulation") == false ||
            Read(buffer, sums) == false)
        {
            return false;
        }
        for (usize pixel = 0; pixel < PIXEL_COUNT; ++pixel)
        {
            const math::Vector4 sum = sums[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
            const math::Vector3 expected = getColor(pixel % WIDTH);
            if (math::Vector3{sum.X, sum.Y, sum.Z} != expected || std::bit_cast<uint32>(sum.W) != 1)
            {
                LUDUS_LOG_ERROR(LOG_INPUTS,
                                "Pixel {} is ({}, {}, {}) after {} samples, expected ({}, {}, {}) after one",
                                pixel,
                                sum.X,
                                sum.Y,
                                sum.Z,
                                std::bit_cast<uint32>(sum.W),
                                expected.X,
                                expected.Y,
                                expected.Z);
                return false;
            }
        }
        return true;
    }

private:
    /// Poll until the staged graph asks for a frame, or until it draws or fails once it has one. While another graph
    /// draws, Poll reports that graph's status, so only the report describes the candidate.
    [[nodiscard]] bool waitForCandidate(bool hasFrame) noexcept
    {
        const uint64 start = time::NowTicks();
        while (time::NowTicks() - start < TIMEOUT)
        {
            static_cast<void>(Activation.Poll());
            const renderer::RenderGraphActivationReport report = Activation.GetReport();
            if (report.Candidate == renderer::RenderGraphCandidateState::Failed ||
                report.Candidate == renderer::RenderGraphCandidateState::None ||
                (hasFrame == false && report.IsCandidateSetupReady == true))
            {
                return true;
            }
            threading::YieldThread();
        }
        return Expect(false, "waiting for the staged graph");
    }
    [[nodiscard]] bool stage(std::string_view path, bool isFirst) noexcept
    {
        const usize separator = path.find_last_of('/');
        filesystem::Directory directory;
        filesystem::File file;
        Array<uint8> bytes;
        renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
        if (package.Get() == nullptr || separator == std::string_view::npos ||
            directory.Open(path.substr(0, separator)).Succeeded() == false ||
            directory.OpenRead(path.substr(separator + 1), file).Succeeded() == false ||
            file.Size() > format::MAX_PACKAGE_BYTES || bytes.TryResize(static_cast<usize>(file.Size())) == false)
        {
            return Expect(false, path);
        }
        const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
        if (Expect(read.Outcome.Succeeded() == true && read.BytesRead == bytes.GetSize(), "reading a package") == false)
        {
            return false;
        }
        const renderer::RenderGraphPackageStatus decoded = package->Decode(bytes);
        if (decoded != renderer::RenderGraphPackageStatus::Ready)
        {
            LUDUS_LOG_ERROR(LOG_INPUTS, "Decoding {} returned status {}", path, static_cast<uint32>(decoded));
            return false;
        }
        if (isFirst == true && Expect(Activation.Initialize(Device,
                                                            package->GetInterfaceIdentity(),
                                                            composite::Vertex(),
                                                            composite::Fragment()) == RasterStatus::Ready &&
                                          Activation.Resize(WIDTH, HEIGHT) == RasterStatus::Ready,
                                      "initializing an activation") == false)
        {
            return false;
        }
        const RasterStatus staged = Activation.Stage(Move(package));
        return Expect(staged == RasterStatus::Pending || staged == RasterStatus::Ready, "staging the graph") == true &&
               waitForCandidate(false) == true &&
               Expect(Activation.GetReport().Candidate != renderer::RenderGraphCandidateState::Failed,
                      "preparing the graph") == true;
    }
};

[[nodiscard]] bool RunKnife(rhi::DeviceHandle device,
                            rhi::SurfaceHandle surface,
                            format::ShaderTarget target,
                            std::string_view path) noexcept;
} // namespace external_inputs
