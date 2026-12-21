#pragma once

// One fixture case. Result: x WaveQuery, y FaceCount, z NodeVisits, w StackPeak. Identity: x InstanceIndex,
// y SeedTriangleIndex, z BeginCorner, w EndCorner. Faces: xy TriangleIndices, zw Generation. Point: xyz the requested
// point's bits, w EDGE_HIT_FLAG_* bits. Error: xyz PositionErrorWorld bits, w IsValid. Request: x seed triangle,
// y begin corner, z end corner, w stack capacity. Queries: x surface and y visibility queries charged, z sample index,
// w case index.
struct EdgeHitCaseRecord
{
    uint4 Result;
    uint4 Identity;
    uint4 Faces;
    uint4 Point;
    uint4 Error;
    uint4 Request;
    uint4 Queries;
};
