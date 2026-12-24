// Generated from ray_bvh_nodes.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Reader for the renderer's packed binned-SAH BVH (PackGpuScene, gpu_preview_services.h), shared by
// the ray walk in ray_bvh_traversal.slang and the line walk in ray_line_visibility.slang, so the node
// layout, the leaf order and the traversal stack bound have one owner.
//
// The including kernel supplies SceneValue(uint) over the packed scene words and the Parameters
// fields Offsets (x: nodes, y: leaf order) and Counts (y: node count).
#include "renderer_gpu_preview_layout.h"
#include "renderer_reference_layout.h"
#line 24 "ray_bvh_nodes.lusl"
static const uint BVH_NODE_WORDS = 3u;
#line 28 "ray_bvh_nodes.lusl"
static const uint BVH_MAXIMUM_PENDING = 62u;
#line 31 "ray_bvh_nodes.lusl"
struct BvhNode
{
    float3 MinimumWorld;
    float3 MaximumWorld;
#line 36 "ray_bvh_nodes.lusl"
    uint Left;
#line 38 "ray_bvh_nodes.lusl"
    uint Right;
#line 40 "ray_bvh_nodes.lusl"
    uint First;
#line 42 "ray_bvh_nodes.lusl"
    uint Count;
#line 44 "ray_bvh_nodes.lusl"
    uint SplitAxis;
};
#line 48 "ray_bvh_nodes.lusl"
BvhNode LoadBvhNode(uint index)
{
    uint word = Offsets.x + (index * BVH_NODE_WORDS);
    float4 lower = SceneValue(word);
    float4 upper = SceneValue(word + 1u);
    uint3 range = asuint(SceneValue(word + 2u).xyz);
    BvhNode node;
    node.MinimumWorld = lower.xyz;
    node.MaximumWorld = upper.xyz;
    node.Left = asuint(lower.w);
    node.Right = asuint(upper.w);
    node.First = range.x;
    node.Count = range.y;
    node.SplitAxis = range.z;
    return node;
}
#line 67 "ray_bvh_nodes.lusl"
uint GetBvhLeafTriangle(uint slot)
{
    return asuint(SceneValue(Offsets.y + slot).z);
}
// clang-format on
