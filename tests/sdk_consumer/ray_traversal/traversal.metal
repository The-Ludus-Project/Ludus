#include <metal_stdlib>
#include <metal_raytracing>

using namespace metal;
using namespace raytracing;

struct Probe
{
    float4 OriginWorldMinimumDistance;
    float4 DirectionWorldMaximumDistance;
    float Time;
    uint IsVisibility;
    uint Mask;
    uint Padding;
};
struct Hit
{
    float Distance;
    float U;
    float V;
    uint Kind;
    uint Primitive;
    uint Instance;
    uint AnalyticSurface;
    uint Candidates;
    packed_float3 NormalWorld;
    uint Padding;
};
struct Sphere
{
    packed_float3 CenterGeometry;
    float Radius;
};
constant uint SPHERE_COUNT = 2;

ray MakeRay(Probe probe)
{
    return ray(probe.OriginWorldMinimumDistance.xyz, probe.DirectionWorldMaximumDistance.xyz,
               probe.OriginWorldMinimumDistance.w, probe.DirectionWorldMaximumDistance.w);
}

bool IntersectSphere(const device Sphere& sphere,
                     float3 originGeometry,
                     float3 directionGeometry,
                     float minimumDistance,
                     float maximumDistance,
                     thread float& outDistance)
{
    const float3 offsetGeometry = originGeometry - float3(sphere.CenterGeometry);
    const float a = dot(directionGeometry, directionGeometry);
    const float b = dot(offsetGeometry, directionGeometry);
    const float c = dot(offsetGeometry, offsetGeometry) - sphere.Radius * sphere.Radius;
    const float discriminant = b * b - a * c;
    if (discriminant < 0)
    {
        return false;
    }
    const float root = sqrt(discriminant);
    const float nearDistance = (-b - root) / a;
    const float farDistance = (-b + root) / a;
    const float distance = nearDistance >= minimumDistance ? nearDistance : farDistance;
    if (distance < minimumDistance || distance > maximumDistance)
    {
        return false;
    }
    outDistance = distance;
    return true;
}

kernel void TraceProcedural(instance_acceleration_structure scene [[buffer(0)]],
                            const device Probe* probes [[buffer(1)]],
                            device Hit* hits [[buffer(2)]],
                            const device Sphere* spheres [[buffer(3)]],
                            uint index [[thread_position_in_grid]])
{
    const Probe probe = probes[index];
    intersection_params parameters;
    parameters.accept_any_intersection(probe.IsVisibility != 0);
    parameters.force_opacity(forced_opacity::non_opaque);
    // Metal's triangle tests exclude the interval endpoints. Expose those
    // triangles as candidates, then enforce the application interval below.
    ray expanded = MakeRay(probe);
    if (expanded.min_distance > 0)
    {
        expanded.min_distance = as_type<float>(as_type<uint>(expanded.min_distance) - 1U);
    }
    expanded.max_distance = as_type<float>(as_type<uint>(expanded.max_distance) + 1U);
    intersection_query<instancing, triangle_data> query(expanded, scene, probe.Mask, parameters);
    float distance = probe.DirectionWorldMaximumDistance.w;
    uint sphereIndex = 0;
    uint candidates = 0;
    while (query.next())
    {
        if (query.get_candidate_intersection_type() == intersection_type::bounding_box)
        {
            ++candidates;
            const float3 originGeometry = query.get_candidate_ray_origin();
            const float3 directionGeometry = query.get_candidate_ray_direction();
            float closestDistance = distance;
            uint closestSphere = 0;
            bool hasHit = false;
            for (uint sphere = 0; sphere < SPHERE_COUNT; ++sphere)
            {
                float candidateDistance = 0;
                if (IntersectSphere(spheres[sphere], originGeometry, directionGeometry,
                                    probe.OriginWorldMinimumDistance.w, closestDistance, candidateDistance))
                {
                    closestDistance = candidateDistance;
                    closestSphere = sphere;
                    hasHit = true;
                }
            }
            if (hasHit)
            {
                query.commit_bounding_box_intersection(closestDistance);
                distance = closestDistance;
                sphereIndex = closestSphere;
            }
        }
        else
        {
            const float candidateDistance = query.get_candidate_triangle_distance();
            if (candidateDistance >= probe.OriginWorldMinimumDistance.w && candidateDistance <= distance)
            {
                query.commit_triangle_intersection();
                distance = candidateDistance;
            }
        }
    }

    Hit hit{};
    hit.Candidates = candidates;
    const intersection_type type = query.get_committed_intersection_type();
    if (type != intersection_type::none)
    {
        hit.Distance = query.get_committed_distance();
        hit.Primitive = query.get_committed_primitive_id();
        hit.Instance = query.get_committed_instance_id();
        hit.Kind = type == intersection_type::triangle ? 1 : 2;
        hit.AnalyticSurface = type == intersection_type::bounding_box ? sphereIndex : 0;
    }
    hits[index] = hit;
}

kernel void TraceMotion(acceleration_structure<instancing, primitive_motion> scene [[buffer(0)]],
                        const device Probe* probes [[buffer(1)]],
                        device Hit* hits [[buffer(2)]],
                        uint index [[thread_position_in_grid]])
{
    const Probe probe = probes[index];
    intersector<instancing, triangle_data, primitive_motion> traversal;
    traversal.assume_geometry_type(geometry_type::triangle);
    traversal.accept_any_intersection(probe.IsVisibility != 0);
    const intersection_result<instancing, triangle_data, primitive_motion> result =
        traversal.intersect(MakeRay(probe), scene, probe.Mask, probe.Time);
    Hit hit{};
    if (result.type == intersection_type::triangle)
    {
        hit.Distance = result.distance;
        hit.U = result.triangle_barycentric_coord.x;
        hit.V = result.triangle_barycentric_coord.y;
        hit.Kind = 1;
        hit.Primitive = result.primitive_id;
        hit.Instance = result.instance_id;
    }
    hits[index] = hit;
}

// Open-ended finite cylinders. Both bounding routes use the same exact-hit
// kernel, so only traversal's candidate rejection can change their work.
// See Wald et al., Hardware Ray Transforms, HPG 2020.
struct Cylinder
{
    float4 CenterWorldAndHalfLength;
    float4 WorldToGeometryX;
    float4 WorldToGeometryY;
    float4 WorldToGeometryZ;
};
float3 TransformCylinderDirection(const device Cylinder& cylinder, float3 directionWorld)
{
    return float3(dot(cylinder.WorldToGeometryX.xyz, directionWorld),
                  dot(cylinder.WorldToGeometryY.xyz, directionWorld),
                  dot(cylinder.WorldToGeometryZ.xyz, directionWorld));
}
bool TraceCylinder(const device Cylinder& cylinder,
                   ray rayWorld,
                   thread float& inoutDistance,
                   thread float3& outNormalWorld)
{
    const float3 originGeometry =
        TransformCylinderDirection(cylinder, rayWorld.origin - cylinder.CenterWorldAndHalfLength.xyz);
    const float3 directionGeometry = TransformCylinderDirection(cylinder, rayWorld.direction);
    const float a = dot(directionGeometry.yz, directionGeometry.yz);
    const float b = dot(originGeometry.yz, directionGeometry.yz);
    const float c = dot(originGeometry.yz, originGeometry.yz) - 1;
    const float discriminant = b * b - a * c;
    if (a == 0 || discriminant < 0)
    {
        return false;
    }
    const float root = sqrt(discriminant);
    const float2 distances = (-b + float2(-root, root)) / a;
    for (uint side = 0; side < 2; ++side)
    {
        const float distance = distances[side];
        const float3 pointGeometry = originGeometry + distance * directionGeometry;
        if (distance >= rayWorld.min_distance && distance <= inoutDistance &&
            abs(pointGeometry.x) <= cylinder.CenterWorldAndHalfLength.w)
        {
            inoutDistance = distance;
            outNormalWorld = normalize(cylinder.WorldToGeometryY.xyz * pointGeometry.y +
                                       cylinder.WorldToGeometryZ.xyz * pointGeometry.z);
            return true;
        }
    }
    return false;
}
kernel void TraceCylinders(instance_acceleration_structure scene [[buffer(0)]],
                           const device Probe* probes [[buffer(1)]],
                           device Hit* hits [[buffer(2)]],
                           const device Cylinder* cylinders [[buffer(3)]],
                           uint index [[thread_position_in_grid]])
{
    const Probe probe = probes[index];
    const ray rayWorld = MakeRay(probe);
    intersection_params parameters;
    parameters.assume_geometry_type(geometry_type::bounding_box);
    intersection_query<instancing> query(rayWorld, scene, probe.Mask, parameters);
    Hit hit{};
    float bestDistance = rayWorld.max_distance;
    float3 normalWorld = 0;
    while (query.next())
    {
        ++hit.Candidates;
        if (TraceCylinder(cylinders[query.get_candidate_instance_id()], rayWorld, bestDistance, normalWorld))
        {
            query.commit_bounding_box_intersection(bestDistance);
        }
    }
    if (query.get_committed_intersection_type() == intersection_type::bounding_box)
    {
        hit.Kind = 2;
        hit.Distance = query.get_committed_distance();
        hit.Instance = query.get_committed_instance_id();
        hit.Primitive = query.get_committed_primitive_id();
        hit.NormalWorld = normalWorld;
    }
    hits[index] = hit;
}
