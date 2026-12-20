#include "l6_scene.h"
#include "ray_query.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_output.h"
#include "renderer_shadow.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/reference_path_trace.hpp>
#include <ludus/graphics/rhi/device.h>

#include <cstring>

/// Installed-SDK consumer verifying bounded RT1 CPU-oracle single-path replay, identity guards,
/// truncation reporting, filtering cost and depth-limit comparison using only public SDK headers.
int main()
{
    using namespace ludus::foundation;
    namespace rr = ludus::graphics::renderer;
    namespace rhi = ludus::graphics::rhi;
    using S = rhi::RasterStatus;

    rhi::DeviceDescription request;
    request.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, request, device, surface) != rhi::DeviceStatus::Ready)
    {
        return 1;
    }
    struct Shutdown final
    {
        ~Shutdown() noexcept
        {
            rhi::Shutdown();
        }
    } shutdown;

    rr::Renderer renderer;
    if (renderer.Initialize(device,
                            ludus::shaders::renderer_flat::Vertex(),
                            ludus::shaders::renderer_flat::Fragment()) != S::Ready ||
        renderer.InitializeViews(ludus::shaders::renderer_composite::Vertex(),
                                 ludus::shaders::renderer_composite::Fragment()) != S::Ready ||
        renderer.InitializeLighting(ludus::shaders::renderer_output::Vertex(),
                                    ludus::shaders::renderer_output::Fragment(),
                                    ludus::shaders::renderer_shadow::Fragment()) != S::Ready)
    {
        return 2;
    }
    const rr::ReferenceRenderingOptions options{rr::ReferenceTraversal::CpuOracle,
                                                usize{32} * 1024 * 1024,
                                                usize{64} * 1024 * 1024,
                                                512};
    if (renderer.EnableReferenceRendering(ludus::shaders::ray_query::Query(), options) != S::Ready)
    {
        return 3;
    }
    rr::MaterialProgram program;
    S status = renderer.PrewarmLitProgram(ludus::shaders::renderer_lit::Vertex(),
                                          ludus::shaders::renderer_lit::Fragment(),
                                          ludus::shaders::renderer_lit_shadow::Fragment(),
                                          program);
    const uint64 programStarted = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - programStarted < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.GetStatus(program);
    }
    if (status != S::Ready)
    {
        return 4;
    }
    rr::Snapshot snapshot;
    if (ludus::qa::BuildL6Snapshot(renderer, program, snapshot) != S::Ready)
    {
        return 5;
    }

    rr::ReferenceCaptureDescription description;
    description.OrthographicCamera = true;
    description.Width = 4;
    description.Height = 4;
    description.TargetSamples = 1;
    description.MaxDepth = 3;
    description.RouletteDepth = 5;
    description.CenterRays = true;
    description.Seed = 2355;
    description.Environment = {0.3F, 0.4F, 0.5F};

    rr::ReferenceCapture capture;
    if (renderer.BeginReferenceCapture(snapshot, description, capture) != S::Ready)
    {
        return 6;
    }
    status = S::Pending;
    const uint64 captureStarted = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - captureStarted < 30 * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.AdvanceReferenceCapture(capture);
    }
    if (status != S::Ready)
    {
        return 7;
    }

    rr::ReferenceCaptureInfo infoBefore;
    if (renderer.GetReferenceCaptureInfo(capture, infoBefore) != S::Ready)
    {
        return 8;
    }
    StaticArray<rr::ReferencePathSegment, 64> segments{};
    rr::ReferencePathTraceRequest traceRequest;
    traceRequest.PixelX = 2;
    traceRequest.PixelY = 2;
    traceRequest.Sample = 0;
    traceRequest.ExpectedRevision = infoBefore.Revision;
    traceRequest.ExpectedSeed = description.Seed;
    traceRequest.ShouldCheckSeed = true;
    traceRequest.Output = {segments.GetData(), segments.GetSize()};

    rr::ReferencePathTraceResult result{};
    if (renderer.TraceReferencePath(capture, traceRequest, result) != S::Ready)
    {
        return 9;
    }
    if (result.IsScopeSingleSample == false || result.RecordedSegments == 0 ||
        result.RecordStrideBytes != sizeof(rr::ReferencePathSegment) ||
        result.RetainedBytes != result.RecordedSegments * sizeof(rr::ReferencePathSegment))
    {
        return 10;
    }
    // Verify capture counters stayed untouched.
    rr::ReferenceCaptureInfo infoAfter;
    if (renderer.GetReferenceCaptureInfo(capture, infoAfter) != S::Ready ||
        infoAfter.CommittedSamples != infoBefore.CommittedSamples ||
        infoAfter.ClosestQueries != infoBefore.ClosestQueries ||
        infoAfter.VisibilityQueries != infoBefore.VisibilityQueries)
    {
        return 11;
    }
    // Verify canonical filter runs cleanly and reports exact extra bytes.
    StaticArray<usize, 64> matched{};
    rr::ReferencePathFilter filter;
    filter.HasSegmentKind = true;
    filter.SegmentKind = rr::ReferencePathSegmentKind::Primary;
    rr::ReferencePathFilterResult filterResult{};
    rr::FilterReferencePathSegments({segments.GetData(), result.RecordedSegments},
                                    result.IsTruncated,
                                    filter,
                                    {matched.GetData(), matched.GetSize()},
                                    filterResult);
    if (filterResult.MatchCount != 1 || filterResult.ExtraBytes != sizeof(usize))
    {
        return 12;
    }
    // Verify truncation and paired diff against a depth-1 capture.
    rr::ReferenceCaptureDescription shallowDescription = description;
    shallowDescription.MaxDepth = 1;
    rr::ReferenceCapture shallowCapture;
    if (renderer.BeginReferenceCapture(snapshot, shallowDescription, shallowCapture) != S::Ready)
    {
        return 13;
    }
    StaticArray<rr::ReferencePathSegment, 64> shallowSegments{};
    rr::ReferencePathTraceRequest shallowRequest{};
    shallowRequest.PixelX = 2;
    shallowRequest.PixelY = 2;
    shallowRequest.Sample = 0;
    shallowRequest.Output = {shallowSegments.GetData(), shallowSegments.GetSize()};
    rr::ReferencePathTraceResult shallowResult{};
    if (renderer.TraceReferencePath(shallowCapture, shallowRequest, shallowResult) != S::Ready)
    {
        return 14;
    }
    rr::ReferencePathPairDiff diff{};
    rr::CompareReferencePathRecords(shallowResult,
                                    {shallowSegments.GetData(), shallowResult.RecordedSegments},
                                    result,
                                    {segments.GetData(), result.RecordedSegments},
                                    diff);
    if (diff.HasSharedPrefix == false || std::strlen(rr::GetReferencePathDiffReasonName(diff.Reason)) == 0)
    {
        return 15;
    }
    // Verify zero-capacity truncation reports dropped segments without failing.
    rr::ReferencePathTraceRequest zeroRequest{};
    zeroRequest.PixelX = 2;
    zeroRequest.PixelY = 2;
    rr::ReferencePathTraceResult zeroResult{};
    if (renderer.TraceReferencePath(capture, zeroRequest, zeroResult) != S::Ready || zeroResult.IsTruncated == false ||
        zeroResult.RecordedSegments != 0 || zeroResult.DroppedSegments != zeroResult.TotalSegments)
    {
        return 16;
    }
    return 0;
}
