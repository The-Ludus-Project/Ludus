#include "internal/reference_data.h"

#include <ludus/foundation/math/orthonormal_basis.hpp>

namespace ludus::graphics::renderer::internal
{
namespace
{
[[nodiscard]] math::Vector3 GetStrandFacingWorld(math::Vector3 viewWorld, const ReferenceStrandHit& hit) noexcept
{
    const math::Vector3 transverseWorld = viewWorld - hit.TangentWorld * math::Dot(viewWorld, hit.TangentWorld);
    math::Vector3 facingWorld;
    if (math::TryNormalize(transverseWorld, facingWorld) != math::MathStatus::Success)
    {
        return math::MakeOrthonormalBasis(hit.TangentWorld).Tangent;
    }
    return facingWorld;
}

[[nodiscard]] bool IsValidStrandContribution(math::Vector3 value) noexcept
{
    return math::IsFinite(value) == true && value.X >= 0 && value.Y >= 0 && value.Z >= 0;
}

[[nodiscard]] rhi::RasterStatus
FailStrandPath(ReferenceCaptureInfo& inoutInfo, const ReferencePath& path, ReferenceFailure failure) noexcept
{
    ++inoutInfo.InvalidContributions;
    inoutInfo.Failure = failure;
    inoutInfo.FailureDepth = path.Depth;
    inoutInfo.FailurePixel = path.Pixel;
    inoutInfo.FailureSample = path.Sample;
    return rhi::RasterStatus::Failed;
}
} // namespace

rhi::RasterStatus
TraceReferenceStrandPath(const ReferenceJob& job, ReferenceCaptureInfo& inoutInfo, ReferencePath& inoutPath) noexcept
{
    ReferencePath& path = inoutPath;
    uint32 firstStrand = 0;
    bool hasDistinctStrands = false;
    uint32 excluded = LUDUS_REFERENCE_STRAND_NO_PRIMITIVE;
    for (; path.Depth <= job.Description.MaxDepth; ++path.Depth)
    {
        ++inoutInfo.ClosestQueries;
        const math::Vector3 originWorld = ReferenceOrigin(path.Ray);
        const math::Vector3 directionWorld = ReferenceDirection(path.Ray);
        const ReferenceStrandRay ray{{originWorld, directionWorld}, path.Ray.MinDistance, path.Ray.MaxDistance};
        ReferenceStrandHit hit;
        const ReferenceStrandIntersection status = TraceReferenceStrandScene(job.StrandScene, ray, hit, excluded);
        if (status == ReferenceStrandIntersection::Miss)
        {
            const math::Vector3 environment = job.EnvironmentOrNull == nullptr
                                                  ? job.Description.Environment
                                                  : EvaluateEnvironment(*job.EnvironmentOrNull, directionWorld);
            const math::Vector3 axisWorld = job.StrandBacklightDirectionWorld;
            const float32 cosine =
                axisWorld == math::Vector3{} ? 1 : math::Max(0.0F, math::Dot(axisWorld, directionWorld));
            const math::Vector3 radiance = math::Hadamard(path.Throughput, environment) * (cosine * cosine);
            if (IsValidStrandContribution(radiance) == false)
            {
                return FailStrandPath(inoutInfo, path, ReferenceFailure::InvalidRadiance);
            }
            if (path.Depth == 0)
            {
                path.Emission = radiance;
            }
            else if (path.Depth == 1 || (job.ShouldGroupByStrand == true && hasDistinctStrands == false))
            {
                path.Direct = radiance;
            }
            else
            {
                path.Indirect = radiance;
            }
            return rhi::RasterStatus::Ready;
        }
        if (status == ReferenceStrandIntersection::Unresolved)
        {
            return FailStrandPath(inoutInfo, path, ReferenceFailure::TraversalCapacityExceeded);
        }
        if (hit.IsCap == true || path.Depth == job.Description.MaxDepth)
        {
            return rhi::RasterStatus::Ready;
        }
        if (path.Depth == 0)
        {
            firstStrand = hit.Strand;
        }
        hasDistinctStrands = hasDistinctStrands == true || hit.Strand != firstStrand;
        const math::Vector3 viewWorld = -directionWorld;
        const math::Vector3 facingWorld = GetStrandFacingWorld(viewWorld, hit);
        const math::Vector3 bitangentWorld = math::Cross(hit.TangentWorld, facingWorld);
        const math::Vector3 viewTangent{math::Dot(viewWorld, hit.TangentWorld), math::Dot(viewWorld, facingWorld), 0};
        const uint16 dimension = static_cast<uint16>(LUDUS_REFERENCE_STRAND_FIRST_RANDOM_DIMENSION +
                                                     path.Depth * LUDUS_REFERENCE_STRAND_RANDOM_DIMENSIONS);
        const math::Vector4 draws{
            ReferenceRandom(job, path, dimension),
            ReferenceRandom(job, path, dimension + 1),
            ReferenceRandom(job, path, dimension + 2),
            ReferenceRandom(job, path, dimension + LUDUS_REFERENCE_STRAND_RANDOM_DIMENSIONS - 1),
        };
        const ReferenceFiberSample scatter =
            SampleReferenceFiber(job.StrandMaterial, hit.SignedOffset, viewTangent, draws);
        if (scatter.Pdf == 0)
        {
            return rhi::RasterStatus::Ready;
        }
        path.Throughput = math::Hadamard(path.Throughput, scatter.Weight);
        if (IsValidStrandContribution(path.Throughput) == false)
        {
            return FailStrandPath(inoutInfo, path, ReferenceFailure::InvalidThroughput);
        }
        const math::Vector3 nextWorld = hit.TangentWorld * scatter.DirectionTangent.X +
                                        facingWorld * scatter.DirectionTangent.Y +
                                        bitangentWorld * scatter.DirectionTangent.Z;
        const math::Vector3 positionWorld = originWorld + directionWorld * hit.DistanceWorld;
        path.Ray = ReferenceRay(positionWorld, ReferenceNormalize(nextWorld), job.Description.SecondaryDistance);
        // The single near-field event already estimates the current primitive's
        // internal paths. A later hit on another primitive remains eligible.
        excluded = hit.Primitive;
    }
    return rhi::RasterStatus::Ready;
}
} // namespace ludus::graphics::renderer::internal
