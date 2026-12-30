#include "reference_path_replay.h"

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer::testing
{
using namespace ludus::foundation;

math::Vector3 TraceReferenceRadiance(const internal::ReferenceJob& job, uint32 pixel, uint32 sample)
{
    internal::ReferencePath path;
    path.Pixel = pixel;
    path.Sample = sample;
    ReferenceCaptureInfo diagnostics;
    REQUIRE(internal::GenerateReferencePrimary(job, path, path.Ray) == rhi::RasterStatus::Ready);
    while (path.IsActive == true)
    {
        rhi::RayResult hit;
        REQUIRE(internal::TraceReferenceOracle(job.Scene, path.Ray, hit) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus prepared = internal::PrepareReferenceVertex(job, diagnostics, path, hit);
        INFO("CPU pixel " << pixel << ", sample " << sample << ", depth " << path.Depth << ", reason "
                          << static_cast<uint32>(diagnostics.Failure));
        REQUIRE(prepared == rhi::RasterStatus::Ready);
        for (uint32 shadow = 0; shadow < path.ShadowCount; ++shadow)
        {
            rhi::RayResult visibility;
            REQUIRE(internal::TraceReferenceOracle(job.Scene, path.Shadows[shadow], visibility) ==
                    rhi::RasterStatus::Ready);
            if (visibility.Hit == 0)
            {
                math::Vector3& radiance = path.DirectDepth == 0 ? path.Direct : path.Indirect;
                radiance = radiance + path.PendingDirects[shadow];
            }
        }
        if (path.HasNext == false)
        {
            break;
        }
        path.Ray = path.Next;
    }
    REQUIRE(diagnostics.InvalidContributions == 0);
    return path.Emission + path.Direct + path.Indirect;
}
} // namespace ludus::graphics::renderer::testing
