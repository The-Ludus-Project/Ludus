#pragma once

// One fixture case: x status, y failure reason or SCENE_QUERY_NO_FAILURE, z surface queries, w visibility queries;
// the SceneHitRecord words of the case's interaction; Extra x flags, y v1 triangle, z v1 source low word.
struct SceneQueryCaseRecord
{
    uint4 Diagnostics;
    uint4 Header;
    uint4 Identity;
    uint4 Payload;
    uint4 Extra;
};
