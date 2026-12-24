// Generated from renderer_mesh_lights.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Heitz, Dupuy, Hill and Neubelt, "Real-Time Polygonal-Light Shading
// with Linearly Transformed Cosines", TOG 35(4), Article 41 (2016), section 3,
// https://doi.org/10.1145/2897824.2925895. The CPU check is raster_mesh_lights.cpp.
// Integrate real convex emitter polygons without point proxies or finite-range cutoffs. The
// host merges coplanar constant-emission triangles into these records; both integrals are
// additive over that partition. Visibility is a per-caster factor from cached cube shadow
// faces (ComputeMeshLightShadowVisibility), applied to the whole unshadowed integral.
//
// Each record streams its corners once, holding no corner array: a Sutherland-Hodgman
// clip to the receiver horizon feeds the spherical edge sum of the Lambert term (the
// sum ComputeProjectedSolidAngleIntegral evaluates) and, after the LTC's M^-1, a second
// horizon clip feeding the specular edge sum. This is the receiver clip, transform and
// transformed clip of the CPU check, so a record may carry any corner count up to
// MAX_MESH_LIGHT_POLYGON_CORNERS at the cost of one edge term per corner.
//
// A record far from the receiver relative to its bounding sphere is instead integrated as a
// point at the sphere's centre (TryEvaluateRasterMeshLightFar in raster_mesh_lights.h, which
// credits Cohen and Wallace's differential-area form factor). In view of Bistro most evaluated
// records are such distant lamps; the point changed under 1% of pixels by one 8-bit step.
// Running spherical edge sum of a closed loop of directions.
// One open Sutherland-Hodgman stage: the first and latest input corners.
// Projected solid angle in [0, PI] of the closed loop; fewer than three clipped corners enclose nothing.
// Emit the clipped part of the edge start -> end into a sum: its horizon crossing, then end when not below.
// A corner of the receiver-clipped polygon: add it to the Lambert sum and stream it, transformed, into the
// specular stage's own horizon clip.
// The receiver-horizon stage for the edge start -> end of the record.
// Receiver terms shared by every record a shaded sample evaluates.
// One record's two integrals before its emission scales them; the record's radiance is
// Emission * (Diffuse + Specular), in that order.
// Whether the record whose header starts at word first can light the receiver: enough corners, the receiver off
// its plane and in front of a one-sided emitter, and, with a positive cull threshold, a Lambert bound at or above it.
// The polygon's solid angle is at most area / d^2 for its nearest distance d, which is at least both the distance to
// its plane and the distance to its bounding sphere; the first corner's w holds that area.
// The far-field evaluation of the record whose header starts at word first, which CanMeshLightRecordReach accepted:
// the point form factor at its bounding sphere's centre, with the specular LTC density in that direction. False when
// the record is too near, or too large for the receiver's specular lobe; EvaluateMeshLightRecord then integrates it.
// Integrate the record whose header starts at word first; CanMeshLightRecordReach must hold.
// The receiver's tangent frame, albedos and specular LTC, built once per sample that a record can reach.
// Cube shadow faces of the mesh-light shadow casters (raster_mesh_light_shadows.h). Each face stores, as 16 bits in
// red and green, the linear depth (forward - near) / (far - near) of the nearest occluder seen from its caster, so a
// code spans the same distance everywhere in the face and the near plane can sit just in front of the emitters. The
// face bases repeat FACE_BASES in raster_mesh_light_shadows.cpp, which tests them against math::TryLookAt.
// Thanks to William T. Reeves, David H. Salesin and Robert L. Cook, "Rendering Antialiased Shadows with Depth Maps",
// SIGGRAPH 1987, pp. 283-291, https://doi.org/10.1145/37401.37435, for filtering a receiver's depth comparison over
// nearby map samples, and to Randima Fernando, "Percentage-Closer Soft Shadows", ACM SIGGRAPH 2005 Sketches, p. 35,
// https://doi.org/10.1145/1187112.1187153, for widening that filter by the penumbra a light of the caster's radius
// casts from the depth of the blockers found around the receiver.
//
// The light is a disk of the caster's disk radius (MESH_LIGHT_SHADOW_DISK_WORDS): across a one-sided caster's emitter
// normal, else facing the receiver. The segment from the receiver to the light point at radius * u (u in the unit
// disk) reaches height z above the disk's plane where the caster sees the direction
// receiver + radius * u * (height / z - 1), receiver and height being the receiver's offset from the caster and its
// height above the plane. Every tap is such a direction, looked up on whichever cube face holds it, so the search and
// the filter cross face seams and widen with the light instead of stopping at the four-texel face gutter. An occluder
// behind the plane, such as the emitter itself, hides nothing. Thanks to Gael Guennebaud, Loic Barthe and Mathias
// Paulin, "Real-time Soft Shadow Mapping by Backprojection", Eurographics Symposium on Rendering 2006, pp. 227-234,
// https://doi.org/10.2312/EGWR/EGSR06/227-234, for backprojecting shadow-map samples from the receiver onto the light:
// here it only decides whether a found occluder can hide part of the light, not how much. Where the found occluders lie
// at two clearly different heights, each light point is tested at both, and an occluder counts only in its own height
// band, so a blocker near the light keeps its wide penumbra beside a sharp one near the receiver. Each light point's
// visibility is weighted by its diffuse form factor at the receiver, as the exact integral weights it.
//
// The taps are a golden-angle disk (Vogel, GOLDEN_ANGLE_RADIANS) rotated per pixel by Jorge Jimenez's interleaved
// gradient noise, "Next Generation Post Processing in Call of Duty: Advanced Warfare", SIGGRAPH 2014 Advances in
// Real-Time Rendering course, https://www.iryoku.com/next-generation-post-processing-in-call-of-duty-advanced-warfare,
// which turns the steps a fixed pattern leaves across a wide penumbra into a fine dither.
// Search the receiver direction, then wide rings for blockers near the light and compact rings for
// narrow projections near the receiver direction. Filter the disk once per discovered height layer.
// Largest lateral width over the receiver's distance, about the tangent of a tap's angle from the receiver's direction
// (63 degrees): an occluder nearer the light's plane than about half its radius is searched and filtered as if it lay
// farther, so its penumbra is too narrow.
// The found occluders form two height layers when the lower one's lateral width exceeds the higher one's by this
// factor and by a texel: a light point's segment crosses them in directions the other layer's width would misplace.
// A light whose widest penumbra at the receiver spans at most this many shadow texels searches only the receiver's own
// direction: its rings would read the same few texels.
// Interleaved gradient noise: frac(SCALE * frac(dot(pixel, WEIGHTS))), Jimenez 2014.
// One caster's lookup: its face slots and projection, and the receiver's tangent plane relative to the caster.
// Two interleaved gradient noise values in [0, 1) of a pixel position: of the pixel and of its transpose. The second
// is not a shifted copy of the first, as the noise of a translated pixel would be.
// The cube face whose frustum holds a nonzero direction from the caster, and the direction's component along it.
// The atlas origin of a face of the view's caster, negative when the caster does not render it.
// A 2D direction turned by the angle whose cosine and sine are `turn`.
// The occluder the caster sees in a nonzero direction, on whichever face holds it: whether it lies in front of the
// receiver's tangent plane along that texel's ray, and its offset from the caster, the texel's ray to its stored
// depth. Comparing with the plane rather than with the receiver point keeps a flat receiver from shadowing itself
// where its depth changes across the filter. The plane is taken as near the caster as the receiver's uncertainty
// allows, which widens the comparison by the depth that displacement spans along the ray. A face the caster does not
// render, behind its one-sided emitters, holds no occluder.
// Load the common cube projection for analytic and mesh emitters.
// Compare at the receiver's projected location using the stored caster's depth gradient. The caster plane follows
// geometric depth even when the receiver has smooth or normal-mapped shading normals.
// Bilinear percentage-closer filtering gathers the four surrounding comparisons. At a cube seam they stay in the
// selected face's rendered gutter. Attenuation and the spot cone are evaluated separately by the lighting pass.
// Fraction of the caster's light disk that no occluder hides from the receiver, each light point weighted by its
// diffuse form factor there; one without a caster or shadow table. positionUncertaintyWorld is how far positionWorld
// may lie from the surface, zero for an exact position, and noise in [0, 1)^2 turns the receiver's taps and offsets
// their search widths (ComputeMeshLightShadowNoise).
// Entry `entry` of a culling grid list (deferred_layout.h): the header word of one listed record.
// Sum every record's integral. With a culling grid (gridWord nonzero), a sample reads only its cell's list, which
// omits records whose bounded Lambert term stays below the grid's cull radiance there (raster_mesh_light_grid.cpp),
// and skips listed records whose bound at the sample is below it too. Every shaded surface lies inside the grid, so a
// position reconstructed outside it reads the nearest boundary cell. Evaluating every record there instead made a
// few floor pixels walk the whole record list and stall the pass. positionUncertaintyWorld is how far positionWorld may
// lie from the surface along the view ray; the shadow comparison allows for it. positionPixel, the sample's pixel
// position, turns its shadow taps. With shouldSeparateDiffuse, the diffuse integrals go to outDiffuse and the result
// holds only the specular ones, for a skin resolve that spreads the diffuse lighting; otherwise outDiffuse is zero.
#include "renderer_shadow_depth.slang"
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "linearly_transformed_cosine.slang"
typealias LudusRendererMeshLightsArray142 = float3[3];
MeshLightLobes LudusRendererMeshLightsZero0()
{
    MeshLightLobes value;
    value.Diffuse = float3(0.0f);
    value.Specular = float3(0.0f);
    value.Emission = float3(0.0f);
    return value;
}
MeshLightEdgeSum LudusRendererMeshLightsZero1()
{
    MeshLightEdgeSum value;
    value.FirstTangent = float3(0.0f);
    value.PreviousTangent = float3(0.0f);
    value.Count = 0u;
    value.Integral = 0.0f;
    return value;
}
MeshLightHorizonClip LudusRendererMeshLightsZero2()
{
    MeshLightHorizonClip value;
    value.FirstTangent = float3(0.0f);
    value.PreviousTangent = float3(0.0f);
    value.Count = 0u;
    return value;
}
MeshLightStream LudusRendererMeshLightsZero3()
{
    MeshLightStream value;
    value.Diffuse = LudusRendererMeshLightsZero1();
    value.TransformedClip = LudusRendererMeshLightsZero2();
    value.Specular = LudusRendererMeshLightsZero1();
    return value;
}
LudusRendererMeshLightsArray142 LudusRendererMeshLightsZero4()
{
    LudusRendererMeshLightsArray142 value;
    for (uint i = 0u; i < 3u; ++i)
    {
        value[i] = float3(0.0f);
    }
    return value;
}
LinearlyTransformedCosine LudusRendererMeshLightsZero5()
{
    LinearlyTransformedCosine value;
    value.InverseTransform = LudusRendererMeshLightsZero4();
    value.Transform = LudusRendererMeshLightsZero4();
    value.InverseDeterminant = 0.0f;
    return value;
}
MeshLightReceiver LudusRendererMeshLightsZero6()
{
    MeshLightReceiver value;
    value.PositionWorld = float3(0.0f);
    value.NormalWorld = float3(0.0f);
    value.TangentWorld = float3(0.0f);
    value.BitangentWorld = float3(0.0f);
    value.DiffuseAlbedo = float3(0.0f);
    value.SpecularAlbedo = float3(0.0f);
    value.Distribution = LudusRendererMeshLightsZero5();
    value.SpecularAlpha = 0.0f;
    value.HasSpecular = false;
    return value;
}
#line 46 "renderer_mesh_lights.lusl"
static const uint RENDERER_MESH_LIGHTS_COLUMN_COUNT = 3u;
#line 96 "renderer_mesh_lights.lusl"
static const uint MESH_LIGHT_TRIANGLE_CORNER_COUNT = 3u;
static const float MESH_LIGHT_DIELECTRIC_F0 = 0.04f;
static const float MESH_LIGHT_FRAME_AXIS_THRESHOLD = 0.9f;
#line 101 "renderer_mesh_lights.lusl"
struct MeshLightEdgeSum
{
    float3 FirstTangent;
    float3 PreviousTangent;
    uint Count;
    float Integral;
};
#line 109 "renderer_mesh_lights.lusl"
struct MeshLightHorizonClip
{
    float3 FirstTangent;
    float3 PreviousTangent;
    uint Count;
};
struct MeshLightStream
{
    MeshLightEdgeSum Diffuse;
    MeshLightHorizonClip TransformedClip;
    MeshLightEdgeSum Specular;
};
#line 122 "renderer_mesh_lights.lusl"
void AddMeshLightEdgeVertex(inout MeshLightEdgeSum inoutSum, float3 positionTangent)
{
    float3 directionTangent = NormalizeProjectedDirection(positionTangent);
    if (inoutSum.Count > 0u)
    {
        inoutSum.Integral += ComputeRasterProjectedSolidAngleEdge(inoutSum.PreviousTangent, directionTangent);
    }
    else
    {
        inoutSum.FirstTangent = directionTangent;
    }
    inoutSum.PreviousTangent = directionTangent;
    inoutSum.Count++;
}
#line 137 "renderer_mesh_lights.lusl"
float CloseMeshLightEdgeSum(MeshLightEdgeSum sum)
{
    if (sum.Count < MESH_LIGHT_TRIANGLE_CORNER_COUNT)
    {
        return 0.0f;
    }
    float integral = sum.Integral + ComputeRasterProjectedSolidAngleEdge(sum.PreviousTangent, sum.FirstTangent);
    return min(abs(integral) * 0.5f, PI);
}
#line 147 "renderer_mesh_lights.lusl"
void ClipMeshLightEdge(float3 startTangent, float3 endTangent, inout MeshLightEdgeSum inoutSum)
{
    if (((startTangent.z > 0.0f) && (endTangent.z < 0.0f)) || ((startTangent.z < 0.0f) && (endTangent.z > 0.0f)))
    {
        float t = startTangent.z / (startTangent.z - endTangent.z);
        AddMeshLightEdgeVertex(inoutSum, float3(lerp(startTangent.xy, endTangent.xy, t), 0.0f));
    }
    if (endTangent.z >= 0.0f)
    {
        AddMeshLightEdgeVertex(inoutSum, endTangent);
    }
}
#line 161 "renderer_mesh_lights.lusl"
void AddMeshLightClippedCorner(inout MeshLightStream inoutStream, float3 positionTangent, LinearlyTransformedCosine distribution, bool hasSpecular)
{
#line 166 "renderer_mesh_lights.lusl"
    AddMeshLightEdgeVertex(inoutStream.Diffuse, positionTangent);
    if (hasSpecular == false)
    {
        return;
    }
    float3 transformedTangent = MultiplyColumns(distribution.InverseTransform, positionTangent);
    if (inoutStream.TransformedClip.Count > 0u)
    {
        ClipMeshLightEdge(inoutStream.TransformedClip.PreviousTangent, transformedTangent, inoutStream.Specular);
    }
    else
    {
        inoutStream.TransformedClip.FirstTangent = transformedTangent;
    }
    inoutStream.TransformedClip.PreviousTangent = transformedTangent;
    inoutStream.TransformedClip.Count++;
}
#line 184 "renderer_mesh_lights.lusl"
void ClipMeshLightReceiverEdge(inout MeshLightStream inoutStream, float3 startTangent, float3 endTangent, LinearlyTransformedCosine distribution, bool hasSpecular)
{
#line 190 "renderer_mesh_lights.lusl"
    if (((startTangent.z > 0.0f) && (endTangent.z < 0.0f)) || ((startTangent.z < 0.0f) && (endTangent.z > 0.0f)))
    {
        float t = startTangent.z / (startTangent.z - endTangent.z);
        AddMeshLightClippedCorner(inoutStream, float3(lerp(startTangent.xy, endTangent.xy, t), 0.0f), distribution, hasSpecular);
    }
#line 198 "renderer_mesh_lights.lusl"
    if (endTangent.z >= 0.0f)
    {
        AddMeshLightClippedCorner(inoutStream, endTangent, distribution, hasSpecular);
    }
}
#line 204 "renderer_mesh_lights.lusl"
struct MeshLightReceiver
{
    float3 PositionWorld;
    float3 NormalWorld;
    float3 TangentWorld;
    float3 BitangentWorld;
    float3 DiffuseAlbedo;
    float3 SpecularAlbedo;
    LinearlyTransformedCosine Distribution;
#line 214 "renderer_mesh_lights.lusl"
    float SpecularAlpha;
    bool HasSpecular;
};
#line 219 "renderer_mesh_lights.lusl"
struct MeshLightLobes
{
    float3 Diffuse;
    float3 Specular;
    float3 Emission;
};
#line 229 "renderer_mesh_lights.lusl"
bool CanMeshLightRecordReach(uint first, float3 positionWorld, float cullThreshold)
{
    float4 plane = meshLightWords[first];
    float4 emission = meshLightWords[first + 1u];
    float4 origin = meshLightWords[first + MESH_LIGHT_POLYGON_HEADER_WORDS];
    float facing = dot(plane.xyz, positionWorld - origin.xyz);
    float3 magnitudeWorld = max(abs(positionWorld), abs(origin.xyz));
    float planeTolerance = 0.00001f + (0.000002f * max(magnitudeWorld.x, max(magnitudeWorld.y, magnitudeWorld.z)));
#line 239 "renderer_mesh_lights.lusl"
    if (((min(uint(emission.w), MAX_MESH_LIGHT_POLYGON_CORNERS) < MESH_LIGHT_TRIANGLE_CORNER_COUNT) || (abs(facing) <= planeTolerance)) || ((plane.w == 0.0f) && (facing < 0.0f)))
    {
#line 242 "renderer_mesh_lights.lusl"
        return false;
    }
    if (cullThreshold <= 0.0f)
    {
        return true;
    }
    float4 bound = meshLightWords[first + MESH_LIGHT_POLYGON_BOUND_WORD];
    float nearest = max(abs(facing), length(positionWorld - bound.xyz) - bound.w);
    return (max(emission.r, max(emission.g, emission.b)) * origin.w) >= (((cullThreshold * PI) * nearest) * nearest);
}
#line 255 "renderer_mesh_lights.lusl"
bool TryEvaluateMeshLightFar(MeshLightReceiver receiver, uint first, out MeshLightLobes outLobes)
{
    outLobes = LudusRendererMeshLightsZero0();
    float4 bound = meshLightWords[first + MESH_LIGHT_POLYGON_BOUND_WORD];
    float3 toLightWorld = bound.xyz - receiver.PositionWorld;
    float distance = length(toLightWorld);
    if ((distance <= (8.0f * bound.w)) || ((receiver.HasSpecular == true) && (bound.w >= ((0.25f * receiver.SpecularAlpha) * distance))))
    {
#line 265 "renderer_mesh_lights.lusl"
        return false;
    }
    float4 plane = meshLightWords[first];
    float4 emission = meshLightWords[first + 1u];
    float area = meshLightWords[first + MESH_LIGHT_POLYGON_HEADER_WORDS].w;
    float3 directionWorld = toLightWorld / distance;
    float emitterCosine = -dot(plane.xyz, directionWorld);
    float solidAngle = (area * ((plane.w != 0.0f) ? abs(emitterCosine) : max(emitterCosine, 0.0f))) / (distance * distance);
    float3 directionTangent = float3(dot(directionWorld, receiver.TangentWorld), dot(directionWorld, receiver.BitangentWorld), dot(directionWorld, receiver.NormalWorld));
#line 276 "renderer_mesh_lights.lusl"
    if (directionTangent.z <= 0.0f)
    {
        return true;
    }
    outLobes.Diffuse = receiver.DiffuseAlbedo * ((directionTangent.z * solidAngle) / PI);
    if (receiver.HasSpecular == true)
    {
        outLobes.Specular = receiver.SpecularAlbedo * (EvaluateLinearlyTransformedCosine(receiver.Distribution, directionTangent) * solidAngle);
    }
#line 286 "renderer_mesh_lights.lusl"
    outLobes.Emission = emission.rgb;
    return true;
}
#line 290 "renderer_mesh_lights.lusl"
MeshLightLobes EvaluateMeshLightRecord(MeshLightReceiver receiver, uint first)
{
    MeshLightLobes lobes = LudusRendererMeshLightsZero0();
    float4 emission = meshLightWords[first + 1u];
    uint cornerCount = min(uint(emission.w), MAX_MESH_LIGHT_POLYGON_CORNERS);
    uint cornerWord = first + MESH_LIGHT_POLYGON_HEADER_WORDS;
    MeshLightStream stream = LudusRendererMeshLightsZero3();
    float3 deltaWorld = meshLightWords[cornerWord].xyz - receiver.PositionWorld;
    float3 firstTangent = float3(dot(deltaWorld, receiver.TangentWorld), dot(deltaWorld, receiver.BitangentWorld), dot(deltaWorld, receiver.NormalWorld));
#line 301 "renderer_mesh_lights.lusl"
    float3 previousTangent = firstTangent;
    for (uint corner = 1u; corner < cornerCount; corner++)
    {
        deltaWorld = meshLightWords[cornerWord + corner].xyz - receiver.PositionWorld;
        float3 positionTangent = float3(dot(deltaWorld, receiver.TangentWorld), dot(deltaWorld, receiver.BitangentWorld), dot(deltaWorld, receiver.NormalWorld));
#line 308 "renderer_mesh_lights.lusl"
        ClipMeshLightReceiverEdge(stream, previousTangent, positionTangent, receiver.Distribution, receiver.HasSpecular);
#line 313 "renderer_mesh_lights.lusl"
        previousTangent = positionTangent;
    }
    ClipMeshLightReceiverEdge(stream, previousTangent, firstTangent, receiver.Distribution, receiver.HasSpecular);
    lobes.Diffuse = receiver.DiffuseAlbedo * (CloseMeshLightEdgeSum(stream.Diffuse) / PI);
    if (receiver.HasSpecular == true)
    {
        if (stream.TransformedClip.Count > 0u)
        {
            ClipMeshLightEdge(stream.TransformedClip.PreviousTangent, stream.TransformedClip.FirstTangent, stream.Specular);
        }
#line 325 "renderer_mesh_lights.lusl"
        lobes.Specular = receiver.SpecularAlbedo * (CloseMeshLightEdgeSum(stream.Specular) / PI);
    }
    lobes.Emission = emission.rgb;
    return lobes;
}
#line 331 "renderer_mesh_lights.lusl"
MeshLightReceiver MakeMeshLightReceiver(SurfaceSample surface, float3 positionWorld, float nv)
{
    MeshLightReceiver receiver = LudusRendererMeshLightsZero6();
    receiver.PositionWorld = positionWorld;
    receiver.NormalWorld = surface.NormalWorld;
    float3 helperWorld = (abs(surface.NormalWorld.z) < MESH_LIGHT_FRAME_AXIS_THRESHOLD) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
#line 338 "renderer_mesh_lights.lusl"
    receiver.TangentWorld = NormalizeOrZero(cross(helperWorld, surface.NormalWorld));
    receiver.BitangentWorld = cross(surface.NormalWorld, receiver.TangentWorld);
    float3 viewTangent = float3(dot(surface.ViewDirectionWorld, receiver.TangentWorld), dot(surface.ViewDirectionWorld, receiver.BitangentWorld), nv);
#line 343 "renderer_mesh_lights.lusl"
    float3 f0 = lerp(float3(MESH_LIGHT_DIELECTRIC_F0), surface.BaseColor.rgb, surface.Metallic);
    float3 fresnel = f0 + ((1.0f - f0) * ComputeFifth(1.0f - nv));
    receiver.DiffuseAlbedo = (surface.BaseColor.rgb * (1.0f - surface.Metallic)) * (1.0f - fresnel);
    SpecularLtc specular = LookupSpecularLtc(surface.Roughness, viewTangent, f0);
    receiver.HasSpecular = TryMakeLinearlyTransformedCosine(specular.InverseTransform, receiver.Distribution);
    receiver.SpecularAlbedo = ComputeSpecularLtcAlbedo(specular, f0);
    receiver.SpecularAlpha = surface.Roughness * surface.Roughness;
    return receiver;
}
#line 380 "renderer_mesh_lights.lusl"
float3 GetMeshLightShadowForward(uint face)
{
    if (face == 0u)
    {
#line 383 "renderer_mesh_lights.lusl"
        return float3(1.0f, 0.0f, 0.0f);
    }
#line 384 "renderer_mesh_lights.lusl"
    if (face == 1u)
    {
#line 385 "renderer_mesh_lights.lusl"
        return float3((-1.0f), 0.0f, 0.0f);
    }
#line 386 "renderer_mesh_lights.lusl"
    if (face == 2u)
    {
#line 387 "renderer_mesh_lights.lusl"
        return float3(0.0f, 1.0f, 0.0f);
    }
#line 388 "renderer_mesh_lights.lusl"
    if (face == 3u)
    {
#line 389 "renderer_mesh_lights.lusl"
        return float3(0.0f, (-1.0f), 0.0f);
    }
#line 390 "renderer_mesh_lights.lusl"
    if (face == 4u)
    {
#line 391 "renderer_mesh_lights.lusl"
        return float3(0.0f, 0.0f, 1.0f);
    }
#line 392 "renderer_mesh_lights.lusl"
    return float3(0.0f, 0.0f, (-1.0f));
}
float3 GetMeshLightShadowRight(uint face)
{
    if (face == 0u)
    {
#line 397 "renderer_mesh_lights.lusl"
        return float3(0.0f, 0.0f, 1.0f);
    }
#line 398 "renderer_mesh_lights.lusl"
    if (face == 1u)
    {
#line 399 "renderer_mesh_lights.lusl"
        return float3(0.0f, 0.0f, (-1.0f));
    }
#line 400 "renderer_mesh_lights.lusl"
    if (face == 2u)
    {
#line 401 "renderer_mesh_lights.lusl"
        return float3((-1.0f), 0.0f, 0.0f);
    }
#line 402 "renderer_mesh_lights.lusl"
    if (face == 3u)
    {
#line 403 "renderer_mesh_lights.lusl"
        return float3((-1.0f), 0.0f, 0.0f);
    }
#line 404 "renderer_mesh_lights.lusl"
    if (face == 4u)
    {
#line 405 "renderer_mesh_lights.lusl"
        return float3((-1.0f), 0.0f, 0.0f);
    }
#line 406 "renderer_mesh_lights.lusl"
    return float3(1.0f, 0.0f, 0.0f);
}
float3 GetMeshLightShadowUp(uint face)
{
    if (face == 0u)
    {
#line 411 "renderer_mesh_lights.lusl"
        return float3(0.0f, 1.0f, 0.0f);
    }
#line 412 "renderer_mesh_lights.lusl"
    if (face == 1u)
    {
#line 413 "renderer_mesh_lights.lusl"
        return float3(0.0f, 1.0f, 0.0f);
    }
#line 414 "renderer_mesh_lights.lusl"
    if (face == 2u)
    {
#line 415 "renderer_mesh_lights.lusl"
        return float3(0.0f, 0.0f, (-1.0f));
    }
#line 416 "renderer_mesh_lights.lusl"
    if (face == 3u)
    {
#line 417 "renderer_mesh_lights.lusl"
        return float3(0.0f, 0.0f, 1.0f);
    }
#line 418 "renderer_mesh_lights.lusl"
    if (face == 4u)
    {
#line 419 "renderer_mesh_lights.lusl"
        return float3(0.0f, 1.0f, 0.0f);
    }
#line 420 "renderer_mesh_lights.lusl"
    return float3(0.0f, 1.0f, 0.0f);
}
#line 424 "renderer_mesh_lights.lusl"
static const uint MESH_LIGHT_SHADOW_WIDE_RING_COUNT = 4u;
static const uint MESH_LIGHT_SHADOW_COMPACT_RING_COUNT = 2u;
static const uint MESH_LIGHT_SHADOW_SEARCH_RING_TAP_COUNT = 3u;
static const uint MESH_LIGHT_SHADOW_FILTER_TAP_COUNT = 12u;
#line 431 "renderer_mesh_lights.lusl"
static const float MESH_LIGHT_SHADOW_MAXIMUM_SPREAD = 2.0f;
#line 434 "renderer_mesh_lights.lusl"
static const float MESH_LIGHT_SHADOW_LAYER_SPREAD_RATIO = 1.5f;
#line 437 "renderer_mesh_lights.lusl"
static const float MESH_LIGHT_SHADOW_NARROW_TEXELS = 2.0f;
#line 439 "renderer_mesh_lights.lusl"
static const float2 MESH_LIGHT_SHADOW_NOISE_WEIGHTS = float2(0.06711056f, 0.00583715f);
static const float MESH_LIGHT_SHADOW_NOISE_SCALE = 52.9829189f;
#line 442 "renderer_mesh_lights.lusl"
struct MeshLightShadowView
{
#line 445 "renderer_mesh_lights.lusl"
    float4 OriginsX;
    float4 OriginsY;
    float4 OriginsZ;
    float Texels;
    float Tangent;
    float NearMeters;
    float FarMeters;
    float InverseRange;
#line 455 "renderer_mesh_lights.lusl"
    float RebuiltErrorScale;
    float3 NormalWorld;
#line 459 "renderer_mesh_lights.lusl"
    float PlaneReach;
};
#line 463 "renderer_mesh_lights.lusl"
float2 ComputeMeshLightShadowNoise(float2 positionPixel)
{
    float2 pixel = floor(positionPixel);
    return frac(MESH_LIGHT_SHADOW_NOISE_SCALE * frac(float2(dot(pixel, MESH_LIGHT_SHADOW_NOISE_WEIGHTS), dot(pixel.yx, MESH_LIGHT_SHADOW_NOISE_WEIGHTS))));
}
#line 470 "renderer_mesh_lights.lusl"
uint GetMeshLightShadowFace(float3 directionWorld, out float outForward)
{
    float3 magnitude = abs(directionWorld);
    uint axis = ((magnitude.x >= magnitude.y) && (magnitude.x >= magnitude.z)) ? 0u : ((magnitude.y >= magnitude.z) ? 1u : 2u);
    float component = (axis == 0u) ? directionWorld.x : ((axis == 1u) ? directionWorld.y : directionWorld.z);
    outForward = abs(component);
    return (2u * axis) + ((component < 0.0f) ? 1u : 0u);
}
#line 479 "renderer_mesh_lights.lusl"
float2 GetMeshLightShadowOrigin(MeshLightShadowView view, uint face)
{
    float4 origins = (face < 2u) ? view.OriginsX : ((face < 4u) ? view.OriginsY : view.OriginsZ);
    return ((face % 2u) == 0u) ? origins.xy : origins.zw;
}
#line 485 "renderer_mesh_lights.lusl"
float2 TurnMeshLightShadowTap(float2 direction, float2 turn)
{
    return float2((direction.x * turn.x) - (direction.y * turn.y), (direction.x * turn.y) + (direction.y * turn.x));
}
#line 495 "renderer_mesh_lights.lusl"
bool ReadMeshLightShadowDirection(MeshLightShadowView view, float3 directionWorld, out float3 outOccluderWorld)
{
    outOccluderWorld = float3(0.0f);
    float forward;
    uint face = GetMeshLightShadowFace(directionWorld, forward);
    float2 origin = GetMeshLightShadowOrigin(view, face);
    if (origin.x < 0.0f)
    {
        return false;
    }
    float3 forwardWorld = GetMeshLightShadowForward(face);
    float3 rightWorld = GetMeshLightShadowRight(face);
    float3 upWorld = GetMeshLightShadowUp(face);
    float2 ndc = float2(dot(directionWorld, rightWorld), dot(directionWorld, upWorld)) / (forward * view.Tangent);
    float2 texel = origin + (float2((ndc.x * 0.5f) + 0.5f, 0.5f - (ndc.y * 0.5f)) * view.Texels);
    float2 position = clamp(floor(texel), origin, (origin + view.Texels) - 1.0f);
    float stored = DecodeShadowDepth(meshLightShadowAtlas.Load(int3(int2(position), 0)).rg);
    float2 uv = ((position + 0.5f) - origin) / view.Texels;
    float2 texelNdc = float2((uv.x * 2.0f) - 1.0f, 1.0f - (uv.y * 2.0f));
    float3 texelDirectionWorld = forwardWorld + (((rightWorld * texelNdc.x) + (upWorld * texelNdc.y)) * view.Tangent);
    float along = -dot(view.NormalWorld, texelDirectionWorld);
#line 517 "renderer_mesh_lights.lusl"
    float planeForward = (along > 0.0f) ? (view.PlaneReach / along) : view.FarMeters;
#line 520 "renderer_mesh_lights.lusl"
    planeForward = clamp(planeForward, view.NearMeters, view.FarMeters);
    float plane = (((planeForward - view.NearMeters) * view.InverseRange) - (3.0f / SHADOW_DEPTH_CODE_MAXIMUM)) - ((view.RebuiltErrorScale * planeForward) * planeForward);
#line 524 "renderer_mesh_lights.lusl"
    outOccluderWorld = texelDirectionWorld * (view.NearMeters + (stored / view.InverseRange));
    return stored < plane;
}
#line 528 "renderer_mesh_lights.lusl"
MeshLightShadowView ReadMeshLightShadowView(uint casterWord, float4 placement, float4 shape, float3 normalWorld)
{
    MeshLightShadowView view;
    uint FACE_ORIGIN_WORD = 2u;
    view.OriginsX = meshLightWords[casterWord + FACE_ORIGIN_WORD];
    view.OriginsY = meshLightWords[(casterWord + FACE_ORIGIN_WORD) + 1u];
    view.OriginsZ = meshLightWords[(casterWord + FACE_ORIGIN_WORD) + 2u];
    view.FarMeters = placement.w;
    view.NearMeters = shape.y * placement.w;
    view.Texels = shape.z;
    view.Tangent = shape.w;
    view.InverseRange = 1.0f / (view.FarMeters - view.NearMeters);
    view.RebuiltErrorScale = (2.384185791015625e-7f * view.InverseRange) / view.NearMeters;
    view.NormalWorld = normalWorld;
    view.PlaneReach = 0.0f;
    return view;
}
#line 548 "renderer_mesh_lights.lusl"
float ComparePunctualShadowTap(MeshLightShadowView view, float2 samplePixel, float2 receiverPixel, float receiverDepth, float uncertaintyDepth, float2 uncertaintyPixel)
{
#line 555 "renderer_mesh_lights.lusl"
    float4 code = meshLightShadowAtlas.Load(int3(int2(samplePixel), 0));
    float storedDepth = DecodeShadowDepth(code.rg);
    float2 slope = DecodeShadowSlope(code.ba);
    float2 offsetPixel = receiverPixel - (samplePixel + 0.5f);
    float2 slopeRounding = ComputeShadowSlopeRoundingError(slope);
    float2 slopeBound = abs(slope) + slopeRounding;
    float projectedDepth = storedDepth + dot(slope, offsetPixel);
#line 564 "renderer_mesh_lights.lusl"
    float storedForward = view.NearMeters + (storedDepth / view.InverseRange);
    float variation = dot(abs(offsetPixel), slopeBound);
    float curvature = (variation * (slopeBound.x + slopeBound.y)) / (storedForward * view.InverseRange);
    float tolerance = ((uncertaintyDepth + dot(uncertaintyPixel, slopeBound)) + dot(abs(offsetPixel), slopeRounding)) + curvature;
#line 569 "renderer_mesh_lights.lusl"
    return (receiverDepth <= (projectedDepth + tolerance)) ? 1.0f : 0.0f;
}
#line 574 "renderer_mesh_lights.lusl"
float ComputePunctualShadowVisibility(uint casterWord, float3 positionWorld, float3 positionUncertaintyWorld, out bool outHasCoverage)
{
#line 579 "renderer_mesh_lights.lusl"
    float4 placement = meshLightWords[casterWord];
    float4 shape = meshLightWords[casterWord + 1u];
    MeshLightShadowView view = ReadMeshLightShadowView(casterWord, placement, shape, float3(0.0f));
    float3 offsetWorld = positionWorld - placement.xyz;
    float forward;
    uint face = GetMeshLightShadowFace(offsetWorld, forward);
    float2 originPixel = GetMeshLightShadowOrigin(view, face);
    outHasCoverage = ((forward > view.NearMeters) && (length(offsetWorld) < view.FarMeters)) && (originPixel.x >= 0.0f);
    if (outHasCoverage == false)
    {
        return 1.0f;
    }
#line 592 "renderer_mesh_lights.lusl"
    float3 rightWorld = GetMeshLightShadowRight(face);
    float3 downWorld = -GetMeshLightShadowUp(face);
#line 596 "renderer_mesh_lights.lusl"
    float faceTexels = (uint(shape.x) == (face + 1u)) ? (2.0f * view.Texels) : view.Texels;
    float projectionScale = ((faceTexels * 0.5f) - float(MESH_LIGHT_SHADOW_GUTTER_TEXELS)) / forward;
    float2 lateral = float2(dot(offsetWorld, rightWorld), dot(offsetWorld, downWorld));
    float2 receiverPixel = (originPixel + (faceTexels * 0.5f)) + (lateral * projectionScale);
    float2 firstPixel = floor(receiverPixel - 0.5f);
    float2 fraction = receiverPixel - (firstPixel + 0.5f);
#line 603 "renderer_mesh_lights.lusl"
    float receiverDepth = (forward - view.NearMeters) * view.InverseRange;
    float uncertaintyForward = dot(GetMeshLightShadowForward(face), positionUncertaintyWorld);
    float2 uncertaintyLateral = float2(dot(rightWorld, positionUncertaintyWorld), dot(downWorld, positionUncertaintyWorld));
#line 607 "renderer_mesh_lights.lusl"
    float2 uncertaintyPixel = abs(uncertaintyLateral - (lateral * (uncertaintyForward / forward))) * projectionScale;
#line 609 "renderer_mesh_lights.lusl"
    float uncertaintyDepth = ((abs(uncertaintyForward) * view.InverseRange) + (3.0f / SHADOW_DEPTH_CODE_MAXIMUM)) + ((view.RebuiltErrorScale * forward) * forward);
#line 612 "renderer_mesh_lights.lusl"
    uint PUNCTUAL_SHADOW_TAP_COUNT = 4u;
    float visibility = 0.0f;
    for (uint tap = 0u; tap < PUNCTUAL_SHADOW_TAP_COUNT; tap++)
    {
        float2 corner = float2(uint2(tap & 1u, tap >> 1u));
        float2 weights = lerp(1.0f - fraction, fraction, corner);
        visibility += (weights.x * weights.y) * ComparePunctualShadowTap(view, firstPixel + corner, receiverPixel, receiverDepth, uncertaintyDepth, uncertaintyPixel);
    }
#line 626 "renderer_mesh_lights.lusl"
    return visibility;
}
#line 633 "renderer_mesh_lights.lusl"
float ComputeMeshLightShadowVisibility(uint tableWord, uint casterKey, float3 positionWorld, float3 positionUncertaintyWorld, float3 normalWorld, float2 noise)
{
#line 640 "renderer_mesh_lights.lusl"
    if ((tableWord == 0u) || (casterKey == 0u))
    {
        return 1.0f;
    }
    uint casterWord = (tableWord + MESH_LIGHT_SHADOW_HEADER_WORDS) + ((casterKey - 1u) * MESH_LIGHT_SHADOW_CASTER_WORDS);
    float4 placement = meshLightWords[casterWord];
    float4 shape = meshLightWords[casterWord + 1u];
    MeshLightShadowView view = ReadMeshLightShadowView(casterWord, placement, shape, normalWorld);
#line 649 "renderer_mesh_lights.lusl"
    float texelSpread = (2.0f * view.Tangent) / view.Texels;
    float texelMeters = texelSpread * length(positionWorld - placement.xyz);
    float3 deltaWorld = (positionWorld + (normalWorld * (1.5f * texelMeters))) - placement.xyz;
#line 653 "renderer_mesh_lights.lusl"
    float planeHeight = -dot(normalWorld, deltaWorld);
#line 657 "renderer_mesh_lights.lusl"
    view.PlaneReach = max(planeHeight - abs(dot(normalWorld, positionUncertaintyWorld)), 0.0f);
    float forward;
    uint face = GetMeshLightShadowFace(deltaWorld, forward);
#line 662 "renderer_mesh_lights.lusl"
    if ((((GetMeshLightShadowOrigin(view, face).x < 0.0f) || (planeHeight <= 0.0f)) || (forward <= view.NearMeters)) || (forward >= view.FarMeters))
    {
#line 665 "renderer_mesh_lights.lusl"
        return 1.0f;
    }
    float distance = length(deltaWorld);
#line 670 "renderer_mesh_lights.lusl"
    float4 header = meshLightWords[tableWord];
    float4 disk = float4(0.0f, 0.0f, 0.0f, shape.x);
    if (header.w > 0.0f)
    {
        disk = meshLightWords[((tableWord + MESH_LIGHT_SHADOW_HEADER_WORDS) + (uint(header.x) * MESH_LIGHT_SHADOW_CASTER_WORDS)) + ((casterKey - 1u) * MESH_LIGHT_SHADOW_DISK_WORDS)];
    }
#line 678 "renderer_mesh_lights.lusl"
    float3 lightNormalWorld = (dot(disk.xyz, disk.xyz) > 0.0f) ? disk.xyz : (deltaWorld / distance);
    float lightRadius = disk.w;
#line 682 "renderer_mesh_lights.lusl"
    float height = dot(deltaWorld, lightNormalWorld);
    if (height <= 0.0f)
    {
        return 1.0f;
    }
    float3 helperWorld = (abs(lightNormalWorld.z) < MESH_LIGHT_FRAME_AXIS_THRESHOLD) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
    float3 tangentWorld = normalize(cross(helperWorld, lightNormalWorld));
    float3 bitangentWorld = cross(lightNormalWorld, tangentWorld);
    float rotation = (2.0f * PI) * noise.x;
    float2 rotationDirection = float2(cos(rotation), sin(rotation));
    float2 goldenTurn = float2(cos(GOLDEN_ANGLE_RADIANS), sin(GOLDEN_ANGLE_RADIANS));
#line 695 "renderer_mesh_lights.lusl"
    float widestLateral = MESH_LIGHT_SHADOW_MAXIMUM_SPREAD * distance;
    float searchLateral = min(lightRadius * ((height / view.NearMeters) - 1.0f), widestLateral);
#line 698 "renderer_mesh_lights.lusl"
    float ringOctaves = min(log2(max(searchLateral / (texelSpread * distance), 1.0f)) / float(MESH_LIGHT_SHADOW_WIDE_RING_COUNT), 1.0f);
#line 700 "renderer_mesh_lights.lusl"
    float inverseHeightSum = 0.0f;
    float blockerCount = 0.0f;
    float nearestInverseHeight = 0.0f;
    float farthestInverseHeight = 1.0f / view.NearMeters;
    float3 occluderWorld;
#line 706 "renderer_mesh_lights.lusl"
    if (ReadMeshLightShadowDirection(view, deltaWorld, occluderWorld) == true)
    {
        float inverseHeight = 1.0f / clamp(dot(occluderWorld, lightNormalWorld), view.NearMeters, height);
        inverseHeightSum = inverseHeight;
        blockerCount = 1.0f;
        nearestInverseHeight = inverseHeight;
        farthestInverseHeight = inverseHeight;
    }
    float2 spokeTurn = float2(cos((2.0f * PI) / float(MESH_LIGHT_SHADOW_SEARCH_RING_TAP_COUNT)), sin((2.0f * PI) / float(MESH_LIGHT_SHADOW_SEARCH_RING_TAP_COUNT)));
#line 716 "renderer_mesh_lights.lusl"
    float2 ringDirection = rotationDirection;
    uint ringCount = (searchLateral > (MESH_LIGHT_SHADOW_NARROW_TEXELS * texelMeters)) ? 6u : 0u;
#line 720 "renderer_mesh_lights.lusl"
    for (uint ring = 0u; ring < ringCount; ring++)
    {
        bool isWideRing = ring < MESH_LIGHT_SHADOW_WIDE_RING_COUNT;
#line 725 "renderer_mesh_lights.lusl"
        float lateral = (isWideRing == true) ? (searchLateral * exp2((-(float(ring) + noise.y)) * ringOctaves)) : (lightRadius * exp2((float(MESH_LIGHT_SHADOW_WIDE_RING_COUNT) - float(ring)) - 1.0f));
#line 728 "renderer_mesh_lights.lusl"
        float2 spokeDirection = ringDirection;
        ringDirection = TurnMeshLightShadowTap(ringDirection, goldenTurn);
        if ((isWideRing == false) && ((lateral < texelMeters) || (lateral >= searchLateral)))
        {
            continue;
        }
        for (uint spoke = 0u; spoke < MESH_LIGHT_SHADOW_SEARCH_RING_TAP_COUNT; spoke++)
        {
            float3 directionWorld = deltaWorld + (((tangentWorld * spokeDirection.x) + (bitangentWorld * spokeDirection.y)) * lateral);
#line 738 "renderer_mesh_lights.lusl"
            spokeDirection = TurnMeshLightShadowTap(spokeDirection, spokeTurn);
            if (ReadMeshLightShadowDirection(view, directionWorld, occluderWorld) == false)
            {
                continue;
            }
#line 746 "renderer_mesh_lights.lusl"
            float occluderHeight = dot(occluderWorld, lightNormalWorld);
            if ((occluderHeight <= 0.0f) || (occluderHeight >= height))
            {
                continue;
            }
            float3 lightPointWorld = deltaWorld + ((occluderWorld - deltaWorld) * (height / (height - occluderHeight)));
            if (dot(lightPointWorld, lightPointWorld) > (lightRadius * lightRadius))
            {
                continue;
            }
            float inverseHeight = 1.0f / max(occluderHeight, view.NearMeters);
            inverseHeightSum += inverseHeight;
            blockerCount += 1.0f;
            nearestInverseHeight = max(nearestInverseHeight, inverseHeight);
            farthestInverseHeight = min(farthestInverseHeight, inverseHeight);
        }
    }
    if (blockerCount == 0.0f)
    {
        return 1.0f;
    }
#line 768 "renderer_mesh_lights.lusl"
    float meanLateral = clamp(lightRadius * (((height * inverseHeightSum) / blockerCount) - 1.0f), texelMeters, widestLateral);
    float nearLateral = clamp(lightRadius * ((height * nearestInverseHeight) - 1.0f), texelMeters, widestLateral);
    float farLateral = clamp(lightRadius * ((height * farthestInverseHeight) - 1.0f), texelMeters, widestLateral);
    bool isLayered = (nearLateral > (MESH_LIGHT_SHADOW_LAYER_SPREAD_RATIO * farLateral)) && ((nearLateral - farLateral) > texelMeters);
#line 774 "renderer_mesh_lights.lusl"
    float splitHeight = 2.0f / (nearestInverseHeight + farthestInverseHeight);
    float lit = 0.0f;
    float weightSum = 0.0f;
    float2 tapDirection = rotationDirection;
    for (uint tap = 0u; tap < MESH_LIGHT_SHADOW_FILTER_TAP_COUNT; tap++)
    {
        float2 offset = tapDirection * sqrt((float(tap) + 0.5f) / float(MESH_LIGHT_SHADOW_FILTER_TAP_COUNT));
        tapDirection = TurnMeshLightShadowTap(tapDirection, goldenTurn);
        float3 lateralWorld = (tangentWorld * offset.x) + (bitangentWorld * offset.y);
#line 785 "renderer_mesh_lights.lusl"
        float3 towardLightWorld = (lateralWorld * lightRadius) - deltaWorld;
        float lengthSquared = dot(towardLightWorld, towardLightWorld);
        float weight = (max(dot(normalWorld, towardLightWorld), 0.0f) * max(-dot(lightNormalWorld, towardLightWorld), 0.0f)) / (lengthSquared * lengthSquared);
#line 789 "renderer_mesh_lights.lusl"
        if (weight <= 0.0f)
        {
            continue;
        }
        weightSum += weight;
        bool isBlocked = false;
        if (isLayered == false)
        {
            if (ReadMeshLightShadowDirection(view, deltaWorld + (lateralWorld * meanLateral), occluderWorld) == true)
            {
                isBlocked = dot(occluderWorld, lightNormalWorld) > 0.0f;
            }
        }
        else
        {
            if (ReadMeshLightShadowDirection(view, deltaWorld + (lateralWorld * nearLateral), occluderWorld) == true)
            {
                float occluderHeight = dot(occluderWorld, lightNormalWorld);
                isBlocked = (occluderHeight > 0.0f) && (occluderHeight < splitHeight);
            }
            if ((isBlocked == false) && (ReadMeshLightShadowDirection(view, deltaWorld + (lateralWorld * farLateral), occluderWorld) == true))
            {
#line 812 "renderer_mesh_lights.lusl"
                isBlocked = dot(occluderWorld, lightNormalWorld) >= splitHeight;
            }
        }
        lit += (isBlocked == true) ? 0.0f : weight;
    }
    return (weightSum > 0.0f) ? (lit / weightSum) : 1.0f;
}
#line 820 "renderer_mesh_lights.lusl"
uint GetMeshLightGridEntry(uint entryWord, uint entry)
{
    float4 packed = meshLightWords[entryWord + (entry / MESH_LIGHT_GRID_ENTRIES_PER_WORD)];
    uint lane = entry % MESH_LIGHT_GRID_ENTRIES_PER_WORD;
    return uint((lane == 0u) ? packed.x : ((lane == 1u) ? packed.y : ((lane == 2u) ? packed.z : packed.w)));
}
#line 834 "renderer_mesh_lights.lusl"
float3 EvaluateRasterMeshLightLobes(SurfaceSample surface, float3 positionWorld, float3 positionUncertaintyWorld, float2 positionPixel, uint polygonCount, uint gridWord, bool shouldSeparateDiffuse, out float3 outDiffuse)
{
#line 843 "renderer_mesh_lights.lusl"
    outDiffuse = float3(0.0f);
    float nv = max(dot(surface.NormalWorld, surface.ViewDirectionWorld), 0.0f);
    if ((nv <= 0.0f) || (polygonCount == 0u))
    {
        return float3(0.0f);
    }
    uint firstEntry = 0u;
    uint entryCount = polygonCount;
    uint entryWord = 0u;
    float cullThreshold = 0.0f;
    uint shadowTableWord = 0u;
    if (gridWord != 0u)
    {
        float4 origin = meshLightWords[gridWord];
        float4 cells = meshLightWords[gridWord + 1u];
#line 860 "renderer_mesh_lights.lusl"
        uint3 lastCell = uint3(cells.xyz) - 1u;
        uint3 cell = min(uint3(clamp(floor((positionWorld - origin.xyz) / origin.w), float3(0.0f), cells.xyz - 1.0f)), lastCell);
#line 863 "renderer_mesh_lights.lusl"
        uint index = cell.x + (uint(cells.x) * (cell.y + (uint(cells.y) * cell.z)));
        float4 pair = meshLightWords[(gridWord + MESH_LIGHT_GRID_HEADER_WORDS) + (index / MESH_LIGHT_GRID_CELLS_PER_WORD)];
        bool isSecond = (index % MESH_LIGHT_GRID_CELLS_PER_WORD) != 0u;
        firstEntry = uint((isSecond == true) ? pair.z : pair.x);
        entryCount = uint((isSecond == true) ? pair.w : pair.y);
        entryWord = uint(cells.w);
        float4 cull = meshLightWords[gridWord + MESH_LIGHT_GRID_CULL_WORD];
        cullThreshold = cull.x;
        shadowTableWord = uint(cull.y);
        if (entryCount == 0u)
        {
            return float3(0.0f);
        }
    }
#line 878 "renderer_mesh_lights.lusl"
    MeshLightReceiver receiver = LudusRendererMeshLightsZero6();
    bool hasReceiver = false;
    float3 result = float3(0.0f);
    float3 diffuseSum = float3(0.0f);
    uint first = 0u;
#line 884 "renderer_mesh_lights.lusl"
    uint visibleCaster = 4294967295u;
    float visibility = 1.0f;
    float2 shadowNoise = ComputeMeshLightShadowNoise(positionPixel);
    for (uint entry = 0u; entry < entryCount; entry++)
    {
        uint record = first;
        if (entryWord != 0u)
        {
            record = GetMeshLightGridEntry(entryWord, firstEntry + entry);
        }
        else
        {
            first += MESH_LIGHT_POLYGON_HEADER_WORDS + min(uint(meshLightWords[first + 1u].w), MAX_MESH_LIGHT_POLYGON_CORNERS);
        }
#line 899 "renderer_mesh_lights.lusl"
        if (CanMeshLightRecordReach(record, positionWorld, cullThreshold) == false)
        {
            continue;
        }
        if (hasReceiver == false)
        {
            receiver = MakeMeshLightReceiver(surface, positionWorld, nv);
            hasReceiver = true;
        }
        MeshLightLobes lobes;
        if (TryEvaluateMeshLightFar(receiver, record, lobes) == false)
        {
            lobes = EvaluateMeshLightRecord(receiver, record);
        }
        float3 contribution = lobes.Emission * (lobes.Diffuse + lobes.Specular);
        if (any(contribution > float3(0.0f)) == false)
        {
            continue;
        }
        uint casterKey = uint(meshLightWords[(record + MESH_LIGHT_POLYGON_HEADER_WORDS) + MESH_LIGHT_SHADOW_CASTER_CORNER].w);
#line 920 "renderer_mesh_lights.lusl"
        if (casterKey != visibleCaster)
        {
            visibility = ComputeMeshLightShadowVisibility(shadowTableWord, casterKey, positionWorld, positionUncertaintyWorld, surface.NormalWorld, shadowNoise);
#line 928 "renderer_mesh_lights.lusl"
            visibleCaster = casterKey;
        }
        if (shouldSeparateDiffuse == true)
        {
            result += (lobes.Emission * lobes.Specular) * visibility;
            diffuseSum += (lobes.Emission * lobes.Diffuse) * visibility;
        }
        else
        {
            result += contribution * visibility;
        }
    }
    outDiffuse = max(diffuseSum, float3(0.0f));
    return max(result, float3(0.0f));
}
float3 EvaluateRasterMeshLights(SurfaceSample surface, float3 positionWorld, float3 positionUncertaintyWorld, float2 positionPixel, uint polygonCount, uint gridWord)
{
#line 950 "renderer_mesh_lights.lusl"
    float3 diffuse;
    return EvaluateRasterMeshLightLobes(surface, positionWorld, positionUncertaintyWorld, positionPixel, polygonCount, gridWord, false, diffuse);
}
// clang-format on
