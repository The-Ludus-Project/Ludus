#pragma once

// One fixture case. Result: x WaveQuery of MakeEdgeHit, y SceneQuery of the leg, z queries.FailureReason, w
// queries.HasFailed. Queries: x visibility and y surface queries charged, z case index plus one, w EdgeHit.FaceCount.
// Point: xyz EdgeHit.PositionWorld bits after the call. Receiver: xyz the receiver's PositionWorld bits, w IsValid.
struct EdgeVisibilityCaseRecord
{
    uint4 Result;
    uint4 Queries;
    uint4 Point;
    uint4 Receiver;
};
