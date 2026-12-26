#pragma once

// Per-column UTD single-slit evaluation record on SINGLE_SLIT_SENSOR_ROW.
// Legs: x direct S-R, y left incident S-QL, z left sensor QL-R, w right incident S-QR.
// Status: x right sensor QR-R, y LoadVisibilitySurface status, z left MakeEdgeHit status, w right MakeEdgeHit status.
// Failure: x anyFailed (1/0), y firstFailureReason, z directQueriesCharged, w edgeQueriesCharged.
// Flags: x leftIsDiffracting, y rightIsDiffracting, z columnIndex + 1, w 0.
// LeftField: xy complex field (real, imaginary), zw diffraction point world xz (actually xy used + point in Points).
// RightField: xy complex field (real, imaginary), zw totalField (real, imaginary).
// PowerAndReceiver: x totalPower, y hit.PositionWorld.x, z hit.PositionWorld.y, w hit.PositionWorld.z.
// LeftPoint: xyz left edge Q world, w 1 when valid else 0.
// RightPoint: xyz right edge Q world, w 1 when valid else 0.
struct SingleSlitUtdRecord
{
    uint4 Legs;
    uint4 Status;
    uint4 Failure;
    uint4 Flags;
    float4 LeftField;
    float4 RightField;
    float4 PowerAndReceiver;
    float4 LeftPoint;
    float4 RightPoint;
};

// Numerical offset invariance record for one (offsetVariant, column) pair.
// Result: x directQuery, y leftSensorQuery, z rightSensorQuery, w anyFailed.
// FieldAndPower: xy totalField (real, imaginary), z totalPower, w appliedOffsetWorld.
// PhaseAndPoint: x relativePhaseRadians, y leftPoint.x, z rightPoint.x, w directOriginOffsetWorld.
struct SingleSlitOffsetRecord
{
    uint4 Result;
    float4 FieldAndPower;
    float4 PhaseAndPoint;
};

// Explicit query failure semantics record (one per failure subcase).
// Result: x queryStatus, y failureReason, z hasFailed (1/0), w visibilityQueriesCharged.
// Meta: x caseIndex + 1, y loadStatus, z leftMakeStatus, w 0.
struct SingleSlitFailureRecord
{
    uint4 Result;
    uint4 Meta;
};
