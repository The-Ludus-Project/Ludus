// Generated from point_search.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// The including kernel defines uint4 ReadPointSearchNodeWord(uint index).
// Keeping resource ownership in the kernel avoids target-specific pointer types.
// Balanced point-tree query, matching point_search.cpp. Keeps original point IDs;
// the caller can gather any embedding width without storing latent features here.
typealias LudusPointSearchArray135 = PointNeighbor[64];
PointNeighbor LudusPointSearchZero0()
{
    PointNeighbor value;
    value.PointIndex = 0u;
    value.DistanceSquared = 0.0f;
    return value;
}
LudusPointSearchArray135 LudusPointSearchZero1()
{
    LudusPointSearchArray135 value;
    for (uint i = 0u; i < 64u; ++i)
    {
        value[i] = LudusPointSearchZero0();
    }
    return value;
}
PointNeighbor LudusPointSearchInit2(uint luslParameter0, float luslParameter1)
{
    PointNeighbor value;
    value.PointIndex = luslParameter0;
    value.DistanceSquared = luslParameter1;
    return value;
}
#line 9 "point_search.lusl"
static const uint POINT_SEARCH_NEIGHBOR_CAPACITY = 64u;
static const uint STACK_CAPACITY = 32u;
#line 16 "point_search.lusl"
struct PointNeighbor
{
    uint PointIndex;
    float DistanceSquared;
};
bool IsPointNearer(PointNeighbor left, PointNeighbor right)
{
    return (left.DistanceSquared < right.DistanceSquared) || ((left.DistanceSquared == right.DistanceSquared) && (left.PointIndex < right.PointIndex));
}
#line 26 "point_search.lusl"
bool FindPointNeighbors(uint nodeCount, uint root, float3 positionWorld, uint neighborCount, out PointNeighbor outNeighbors[64])
{
#line 32 "point_search.lusl"
    outNeighbors = LudusPointSearchZero1();
    uint nodeStack[32];
    float distanceStack[32];
    uint stackSize = 1u;
    uint found = 0u;
    uint visited = 0u;
    nodeStack[0u] = root;
    distanceStack[0u] = 0.0f;
    while (stackSize > 0u)
    {
        stackSize--;
        uint index = nodeStack[stackSize];
        float minimumDistanceSquared = distanceStack[stackSize];
        if ((found == neighborCount) && (minimumDistanceSquared > outNeighbors[found - 1u].DistanceSquared))
        {
#line 46 "point_search.lusl"
            continue;
        }
#line 47 "point_search.lusl"
        if ((index >= nodeCount) || (visited >= nodeCount))
        {
#line 48 "point_search.lusl"
            return false;
        }
#line 49 "point_search.lusl"
        visited++;
        uint4 point = ReadPointSearchNodeWord(index * 2u);
        uint4 children = ReadPointSearchNodeWord((index * 2u) + 1u);
        if (children.z > 2u)
        {
#line 53 "point_search.lusl"
            return false;
        }
#line 54 "point_search.lusl"
        float3 nodePositionWorld = asfloat(point.xyz);
        if (((point.w >= nodeCount) || (all((asuint(nodePositionWorld) & uint3(2139095040u)) != uint3(2139095040u)) == false)) || (any(abs(nodePositionWorld) > float3(1000000.0f)) == true))
        {
            return false;
        }
#line 58 "point_search.lusl"
        float3 offsetWorld = positionWorld - nodePositionWorld;
        PointNeighbor neighbor = LudusPointSearchInit2(point.w, dot(offsetWorld, offsetWorld));
        uint insertion = found;
        if (insertion < neighborCount)
        {
#line 62 "point_search.lusl"
            found++;
        }
        else
        {
#line 63 "point_search.lusl"
            if (IsPointNearer(neighbor, outNeighbors[insertion - 1u]) == true)
            {
#line 64 "point_search.lusl"
                insertion--;
            }
            else
            {
#line 66 "point_search.lusl"
                insertion = neighborCount;
            }
        }
#line 67 "point_search.lusl"
        if (insertion < neighborCount)
        {
            while ((insertion > 0u) && (IsPointNearer(neighbor, outNeighbors[insertion - 1u]) == true))
            {
                outNeighbors[insertion] = outNeighbors[insertion - 1u];
                insertion--;
            }
            outNeighbors[insertion] = neighbor;
        }
        float delta = positionWorld[children.z] - nodePositionWorld[children.z];
        uint nearNode = (delta < 0.0f) ? children.x : children.y;
        uint farNode = (delta < 0.0f) ? children.y : children.x;
        if (farNode != 4294967295u)
        {
            if (stackSize >= 32u)
            {
#line 82 "point_search.lusl"
                return false;
            }
#line 83 "point_search.lusl"
            nodeStack[stackSize] = farNode;
            distanceStack[stackSize] = delta * delta;
            stackSize++;
        }
        if (nearNode != 4294967295u)
        {
            if (stackSize >= 32u)
            {
#line 90 "point_search.lusl"
                return false;
            }
#line 91 "point_search.lusl"
            nodeStack[stackSize] = nearNode;
            distanceStack[stackSize] = 0.0f;
            stackSize++;
        }
    }
    return found == neighborCount;
}
// clang-format on
