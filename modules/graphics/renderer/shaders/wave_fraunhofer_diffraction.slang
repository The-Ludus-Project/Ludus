#pragma once
// GPU Fraunhofer edge connection operator; included by wave_edge_diffraction.slang. See
// wave_fraunhofer_diffraction.cpp for the declared field, attribution (Steinberg et al. 2024, "A Free-Space
// Diffraction BSDF", Eqs. 17, 22, 23, 26 and 27; Steinberg and Pharr 2026, Section 5.2.2) and departures. Edge
// enumeration, coverage classification, segmentation, visibility and coherent accumulation execute here on the
// GPU, mirroring the CPU oracle.
/// Taylor coefficients of (cos(x) - sin(x)/x) / 2x: -x/6 + x^3/60 - x^5/1680 + x^7/90720.
static const float WAVE_FRAUNHOFER_SERIES_FIRST = 1.0 / 6;
static const float WAVE_FRAUNHOFER_SERIES_SECOND = 1.0 / 60;
static const float WAVE_FRAUNHOFER_SERIES_THIRD = 1.0 / 1680;
static const float WAVE_FRAUNHOFER_SERIES_FOURTH = 1.0 / 90720;
/// Field an edge through the axis adds: half the ballistic step.
static const float WAVE_FRAUNHOFER_HALF = 0.5;
/// An edge is walked from its stationary point towards each end.
static const uint WAVE_FRAUNHOFER_WALK_DIRECTIONS = 2;

/// Which side of an edge segment the projected obstacle covers, if exactly one.
enum WaveEdgeSide : uint
{
    None = 0,
    ObstacleLeft = 1,
    ObstacleRight = 2,
};
/// (cos(x) - sinc(x)) / 2x for x = halfPhase.
float EvaluateFraunhoferLinearWeight(float halfPhase)
{
    if (abs(halfPhase) < LUDUS_WAVE_FRAUNHOFER_SERIES_LIMIT)
    {
        float square = halfPhase * halfPhase;
        return halfPhase *
               (-WAVE_FRAUNHOFER_SERIES_FIRST +
                square * (WAVE_FRAUNHOFER_SERIES_SECOND +
                          square * (-WAVE_FRAUNHOFER_SERIES_THIRD + square * WAVE_FRAUNHOFER_SERIES_FOURTH)));
    }
    return (cos(halfPhase) - sin(halfPhase) / halfPhase) / (2 * halfPhase);
}
/// Re(beta) and -Im(beta) of the beam kernel exp(-beta rho^2 / 2) at `depthWorld`; see EvaluateBeamKernel.
float2 EvaluateFraunhoferKernel(WaveEdgeConnection connection, float depthWorld)
{
    float wavenumber = 2 * PI / connection.WavelengthWorld;
    float correlationWorldSquared = (depthWorld - connection.WaistDepthWorld) / wavenumber;
    float denominator =
        connection.SigmaWorldSquared * connection.SigmaWorldSquared + correlationWorldSquared * correlationWorldSquared;
    return float2(connection.SigmaWorldSquared / denominator,
                  correlationWorldSquared / denominator + wavenumber / (connection.DistanceWorld - depthWorld));
}
/// A complex symmetric 2x2 matrix on the frame's transverse coordinates.
struct WaveComplexSymmetric
{
    float2 XX;
    float2 XY;
    float2 YY;
};
/// (x, y) value (x, y)^T.
float2 EvaluateWaveComplexQuadratic(WaveComplexSymmetric value, float2 position)
{
    return value.XX * (position.x * position.x) + value.XY * (2 * position.x * position.y) +
           value.YY * (position.y * position.y);
}
/// An astigmatic leg's kernel matrix beta at `depthWorld` (EvaluateAstigmaticKernel in the CPU oracle).
WaveComplexSymmetric EvaluateAstigmaticFraunhoferKernel(WaveEdgeConnection connection, float depthWorld)
{
    float3 source = connection.Astigmatism.SourceWorld;
    float3 receiver = connection.Astigmatism.ReceiverWorld;
    float distanceWorld = connection.DistanceWorld;
    float3 waist = source + receiver + float3(distanceWorld, 0, distanceWorld);
    float3 depth =
        source + float3(depthWorld, 0, depthWorld) - (connection.IsDistantSource == true ? waist : float3(0));
    float2 determinant = MultiplyWaveField(float2(waist.x, depth.x), float2(waist.z, depth.z)) -
                         MultiplyWaveField(float2(waist.y, depth.y), float2(waist.y, depth.y));
    float wavenumber = 2 * PI / connection.WavelengthWorld;
    float2 scale = DivideWaveField(float2(wavenumber, 0), determinant);
    float3 remaining = receiver + float3(distanceWorld - depthWorld, 0, distanceWorld - depthWorld);
    float3 receiverInverse = InvertWaveSymmetric(remaining) * wavenumber;
    WaveComplexSymmetric kernel;
    kernel.XX = MultiplyWaveField(float2(waist.z, depth.z), scale) - float2(0, receiverInverse.x);
    kernel.XY = -MultiplyWaveField(float2(waist.y, depth.y), scale) - float2(0, receiverInverse.y);
    kernel.YY = MultiplyWaveField(float2(waist.x, depth.x), scale) - float2(0, receiverInverse.z);
    return kernel;
}
/// An edge's projected line in the connection frame; mirrors EdgeLine in the CPU oracle.
struct FraunhoferLine
{
    float2 TangentFrustum;
    float OffsetWorld;
    float BeginAlongWorld;
    float EndAlongWorld;
    float BeginDepthWorld;
    float EndDepthWorld;
};
/// Envelope amplitude and phase of the kernel at `alongWorld` on the line.
float2 SampleFraunhoferKernel(WaveEdgeConnection connection, FraunhoferLine line, float alongWorld)
{
    float fraction = (alongWorld - line.BeginAlongWorld) / (line.EndAlongWorld - line.BeginAlongWorld);
    float depthWorld = line.BeginDepthWorld + (line.EndDepthWorld - line.BeginDepthWorld) * fraction;
    if (connection.Astigmatism.IsAstigmatic == true)
    {
        float2 normal = float2(-line.TangentFrustum.y, line.TangentFrustum.x);
        float2 exponent = EvaluateWaveComplexQuadratic(EvaluateAstigmaticFraunhoferKernel(connection, depthWorld),
                                                       normal * line.OffsetWorld + line.TangentFrustum * alongWorld);
        return float2(exp(-exponent.x * 0.5), -exponent.y * 0.5);
    }
    float2 kernel = EvaluateFraunhoferKernel(connection, depthWorld);
    float radiusSquaredWorld = line.OffsetWorld * line.OffsetWorld + alongWorld * alongWorld;
    return float2(exp(-kernel.x * radiusSquaredWorld * 0.5), kernel.y * radiusSquaredWorld * 0.5);
}
/// t^T value nu, with nu = (-t.y, t.x) the line's left normal.
float2 EvaluateWaveComplexCross(WaveComplexSymmetric value, float2 tangent)
{
    return (value.YY - value.XX) * (tangent.x * tangent.y) + value.XY * (tangent.x * tangent.x - tangent.y * tangent.y);
}
/// (log forward ratio - log backward ratio) of 1 +- i w between w = first and w = last: twice i times
/// atan(last) - atan(first) while the segment turns by less than a half turn.
float2 MeasureFraunhoferArc(float2 first, float2 last)
{
    float2 forward = DivideWaveField(float2(1 - last.y, last.x), float2(1 - first.y, first.x));
    float2 backward = DivideWaveField(float2(1 + last.y, -last.x), float2(1 + first.y, -first.x));
    return float2(log(ComputeComplexMagnitude32(ToWaveComplex(forward))) -
                      log(ComputeComplexMagnitude32(ToWaveComplex(backward))),
                  ComputeComplexPhase32(ToWaveComplex(forward)) - ComputeComplexPhase32(ToWaveComplex(backward)));
}
/// (1/2pi) times the boundary integral over [beginWorld, endWorld]; mirrors EvaluateSegment in the CPU oracle.
float2 EvaluateFraunhoferSegment(WaveEdgeConnection connection,
                                 FraunhoferLine line,
                                 WaveEdgeSide side,
                                 float beginWorld,
                                 float endWorld)
{
    float heightWorld = side == WaveEdgeSide::ObstacleLeft ? -line.OffsetWorld : line.OffsetWorld;
    if (heightWorld == 0)
    {
        if (beginWorld <= 0 && 0 < endWorld)
            return float2(connection.IsBallisticBlocked == true ? WAVE_FRAUNHOFER_HALF : -WAVE_FRAUNHOFER_HALF, 0);
        return float2(0);
    }
    float distanceWorld = abs(heightWorld);
    float heightSign = heightWorld < 0 ? -1.0 : 1.0;
    float angle = heightSign * (atan2(endWorld, distanceWorld) - atan2(beginWorld, distanceWorld));
    if (angle == 0)
        return float2(0);
    float2 first = SampleFraunhoferKernel(connection, line, beginWorld);
    float2 last = SampleFraunhoferKernel(connection, line, endWorld);
    float2 middle = SampleFraunhoferKernel(connection, line, (beginWorld + endWorld) * 0.5);
    float halfPhase = (last.y - first.y) * 0.5;
    float mean = (first.x + last.x) * 0.5;
    float change = last.x - first.x;
    float2 wave = float2(mean * EvaluateWaveSinc(halfPhase), -change * EvaluateFraunhoferLinearWeight(halfPhase));
    if (connection.Astigmatism.IsAstigmatic == true)
    {
        // The astigmatic angle weight (EvaluateSegment in the CPU oracle): sgn(h) (atan(w(end)) - atan(w(begin))),
        // w(u) = (a u + b) / (|h| sqrt(det beta)), from the continuous logarithms of 1 +- i w along the segment.
        float fraction =
            ((beginWorld + endWorld) * 0.5 - line.BeginAlongWorld) / (line.EndAlongWorld - line.BeginAlongWorld);
        WaveComplexSymmetric kernel = EvaluateAstigmaticFraunhoferKernel(
            connection,
            line.BeginDepthWorld + (line.EndDepthWorld - line.BeginDepthWorld) * fraction);
        float2 along = EvaluateWaveComplexQuadratic(kernel, line.TangentFrustum);
        float2 crossTerm = EvaluateWaveComplexCross(kernel, line.TangentFrustum);
        float2 determinant = MultiplyWaveField(kernel.XX, kernel.YY) - MultiplyWaveField(kernel.XY, kernel.XY);
        float2 scale = DivideWaveField(float2(1, 0), ComputeWaveFieldSquareRoot(determinant) * distanceWorld);
        // Split where w passes closest to zero, so that each part turns by under three quarters (EvaluateSegment).
        float splitWorld = min(endWorld, max(beginWorld, -DivideWaveField(crossTerm * line.OffsetWorld, along).x));
        float2 arc = MeasureFraunhoferArc(MultiplyWaveField(along * beginWorld + crossTerm * line.OffsetWorld, scale),
                                          MultiplyWaveField(along * splitWorld + crossTerm * line.OffsetWorld, scale)) +
                     MeasureFraunhoferArc(MultiplyWaveField(along * splitWorld + crossTerm * line.OffsetWorld, scale),
                                          MultiplyWaveField(along * endWorld + crossTerm * line.OffsetWorld, scale));
        float2 weight = float2(arc.y, -arc.x) * (0.5 * heightSign / (2 * PI));
        return MultiplyWaveField(weight, MultiplyWaveField(wave, MakeWavePhase(middle.y)));
    }
    return MultiplyWaveField(wave, MakeWavePhase(middle.y)) * (angle / (2 * PI));
}
/// Classify one segment from its own faces' coverage and the open side's projected coverage; mirrors the CPU
/// oracle's classifier.
WaveEdgeSide ClassifyFraunhoferSegment(SceneContext scene,
                                       WaveEdgeConnection connection,
                                       WaveInteractionRegion region,
                                       FraunhoferLine line,
                                       uint faceTriangles[WAVE_UTD_MAX_EDGE_FACES],
                                       uint faceBegins[WAVE_UTD_MAX_EDGE_FACES],
                                       uint faceEnds[WAVE_UTD_MAX_EDGE_FACES],
                                       WaveEdgeSide faceSides[WAVE_UTD_MAX_EDGE_FACES],
                                       uint faceCount,
                                       float beginWorld,
                                       float endWorld)
{
    float middleWorld = (beginWorld + endWorld) * 0.5;
    float edgeCoordinate = (middleWorld - line.BeginAlongWorld) / (line.EndAlongWorld - line.BeginAlongWorld);
    bool isLeftOwned = false;
    bool isRightOwned = false;
    for (uint face = 0; face < faceCount; ++face)
    {
        if (faceSides[face] == WaveEdgeSide::None)
            continue;
        float3 weights = float3(0);
        weights[faceBegins[face]] = 1 - edgeCoordinate;
        weights[faceEnds[face]] = edgeCoordinate;
        if (IsWaveTriangleCovered(scene, faceTriangles[face], weights.yz) == false)
            continue;
        if (faceSides[face] == WaveEdgeSide::ObstacleLeft)
            isLeftOwned = true;
        else
            isRightOwned = true;
    }
    if (isLeftOwned == isRightOwned)
        return WaveEdgeSide::None;
    float offsetWorld = max(LUDUS_WAVE_FRAUNHOFER_SIDE_OFFSET * (endWorld - beginWorld), connection.RoundoffWorld);
    float openSign = isLeftOwned == true ? -1.0 : 1.0;
    float2 normal = float2(-line.TangentFrustum.y, line.TangentFrustum.x);
    float2 samplePlaneWorld = normal * (line.OffsetWorld + openSign * offsetWorld) + line.TangentFrustum * middleWorld;
    if (IsWavePointBlocked(scene, region, samplePlaneWorld) == true)
        return WaveEdgeSide::None;
    return isLeftOwned == true ? WaveEdgeSide::ObstacleLeft : WaveEdgeSide::ObstacleRight;
}
/// Add the boundary-diffraction waves of the region's projected obstacle; mirrors AddFraunhoferRegionFields.
WaveQuery AddFraunhoferRegionFields(SceneContext scene,
                                    WaveEdgeConnection connection,
                                    WaveInteractionRegion region,
                                    inout float2 inoutField)
{
    float3 axisYWorld = cross(connection.DirectionWorld, connection.AxisXWorld);
    for (uint slot = 0; slot < region.TriangleCount; ++slot)
    {
        TriangleData triangle = GetTriangle(scene, region.Triangles[slot]);
        for (uint corner = 0; corner < WAVE_UTD_TRIANGLE_CORNERS; ++corner)
        {
            uint endCorner = (corner + 1) % WAVE_UTD_TRIANGLE_CORNERS;
            float3 beginWorld = GetUtdCorner(triangle, corner);
            float3 endWorld = GetUtdCorner(triangle, endCorner);
            if (all(asuint(beginWorld) == asuint(endWorld)) == true)
                continue;
            uint faceTriangles[WAVE_UTD_MAX_EDGE_FACES] = {region.Triangles[slot], WAVE_UTD_NO_TRIANGLE};
            uint faceBegins[WAVE_UTD_MAX_EDGE_FACES] = {corner, 0};
            uint faceEnds[WAVE_UTD_MAX_EDGE_FACES] = {endCorner, 0};
            WaveEdgeSide faceSides[WAVE_UTD_MAX_EDGE_FACES] = {WaveEdgeSide::None, WaveEdgeSide::None};
            uint faceCount = 1;
            bool isVisitedElsewhere = false;
            for (uint other = 0; other < region.TriangleCount; ++other)
            {
                if (other == slot)
                    continue;
                TriangleData candidate = GetTriangle(scene, region.Triangles[other]);
                uint candidateBegin = FindUtdCorner(candidate, beginWorld);
                uint candidateEnd = FindUtdCorner(candidate, endWorld);
                if (candidateBegin == WAVE_UTD_NO_CORNER || candidateEnd == WAVE_UTD_NO_CORNER)
                    continue;
                if (other < slot || faceCount == WAVE_UTD_MAX_EDGE_FACES)
                {
                    isVisitedElsewhere = true;
                    break;
                }
                faceTriangles[faceCount] = region.Triangles[other];
                faceBegins[faceCount] = candidateBegin;
                faceEnds[faceCount] = candidateEnd;
                ++faceCount;
            }
            if (isVisitedElsewhere == true)
                continue;
            if (faceCount == 1)
            {
                // The edge's other face may lie beyond the region's slab: without it the diagonal of a flat quad
                // that the slab cuts would bound an obstacle and diffract light through the quad.
                uint outsideTriangle;
                uint outsideBegin;
                uint outsideEnd;
                uint outsideCount;
                WaveQuery searched = FindWaveEdgeFacesOutsideRegion(scene,
                                                                    region,
                                                                    beginWorld,
                                                                    endWorld,
                                                                    outsideTriangle,
                                                                    outsideBegin,
                                                                    outsideEnd,
                                                                    outsideCount);
                if (searched != WaveQuery::Ready)
                    return searched;
                // Three or more faces make a non-manifold edge, which is not diffracted.
                if (outsideCount == WAVE_UTD_MAX_EDGE_FACES)
                    continue;
                if (outsideCount == 1)
                {
                    faceTriangles[faceCount] = outsideTriangle;
                    faceBegins[faceCount] = outsideBegin;
                    faceEnds[faceCount] = outsideEnd;
                    ++faceCount;
                }
            }
            float3 beginOffsetWorld = beginWorld - connection.SourceWorld;
            float3 endOffsetWorld = endWorld - connection.SourceWorld;
            float beginDepthWorld = dot(beginOffsetWorld, connection.DirectionWorld);
            float endDepthWorld = dot(endOffsetWorld, connection.DirectionWorld);
            if (beginDepthWorld <= 0 || beginDepthWorld >= connection.DistanceWorld || endDepthWorld <= 0 ||
                endDepthWorld >= connection.DistanceWorld)
                continue;
            float2 beginPlaneWorld =
                float2(dot(beginOffsetWorld, connection.AxisXWorld), dot(beginOffsetWorld, axisYWorld));
            float2 endPlaneWorld = float2(dot(endOffsetWorld, connection.AxisXWorld), dot(endOffsetWorld, axisYWorld));
            float2 deltaPlaneWorld = endPlaneWorld - beginPlaneWorld;
            float lengthWorld = length(deltaPlaneWorld);
            if (lengthWorld <= 0 || IsFiniteBits(lengthWorld) == false)
                continue;
            FraunhoferLine line;
            line.TangentFrustum = deltaPlaneWorld / lengthWorld;
            line.OffsetWorld = beginPlaneWorld.y * line.TangentFrustum.x - beginPlaneWorld.x * line.TangentFrustum.y;
            line.BeginAlongWorld = dot(beginPlaneWorld, line.TangentFrustum);
            line.EndAlongWorld = line.BeginAlongWorld + lengthWorld;
            line.BeginDepthWorld = beginDepthWorld;
            line.EndDepthWorld = endDepthWorld;
            float2 normal = float2(-line.TangentFrustum.y, line.TangentFrustum.x);
            for (uint face = 0; face < faceCount; ++face)
            {
                TriangleData owner = GetTriangle(scene, faceTriangles[face]);
                uint third = WAVE_UTD_CORNER_INDEX_SUM - faceBegins[face] - faceEnds[face];
                float3 thirdOffsetWorld = GetUtdCorner(owner, third) - connection.SourceWorld;
                float2 thirdPlaneWorld =
                    float2(dot(thirdOffsetWorld, connection.AxisXWorld), dot(thirdOffsetWorld, axisYWorld));
                float side = dot(thirdPlaneWorld - beginPlaneWorld, normal);
                faceSides[face] = side > 0 ? WaveEdgeSide::ObstacleLeft
                                           : (side < 0 ? WaveEdgeSide::ObstacleRight : WaveEdgeSide::None);
            }
            // Clip to the envelope cone's radius at the edge's deeper end, its largest over the edge.
            float envelopeRadiusWorld = connection.EnvelopeRadiusWorld +
                                        connection.EnvelopeSlope * max(line.BeginDepthWorld, line.EndDepthWorld);
            bool isAstigmatic = connection.Astigmatism.IsAstigmatic;
            float lowWorld = line.BeginAlongWorld;
            float highWorld = line.EndAlongWorld;
            if (isAstigmatic == true)
            {
                // The line in the envelope ellipse's whitened coordinates, where it is the unit circle.
                float2 major = float2(dot(connection.EnvelopeAxisXWorld, connection.AxisXWorld),
                                      dot(connection.EnvelopeAxisXWorld, axisYWorld));
                float2 whiten = float2(1, 1 / connection.EnvelopeMinorToMajor) / envelopeRadiusWorld;
                float2 origin =
                    float2(dot(normal, major), normal.y * major.x - normal.x * major.y) * (whiten * line.OffsetWorld);
                float2 change = float2(dot(line.TangentFrustum, major),
                                       line.TangentFrustum.y * major.x - line.TangentFrustum.x * major.y) *
                                whiten;
                float quadratic = dot(change, change);
                float linear = dot(origin, change);
                float discriminant = linear * linear - quadratic * (dot(origin, origin) - 1);
                if (discriminant <= 0 || quadratic <= 0)
                    continue;
                float root = sqrt(discriminant);
                lowWorld = max(lowWorld, (-linear - root) / quadratic);
                highWorld = min(highWorld, (-linear + root) / quadratic);
            }
            else
            {
                float chordSquaredWorld =
                    envelopeRadiusWorld * envelopeRadiusWorld - line.OffsetWorld * line.OffsetWorld;
                if (chordSquaredWorld <= 0)
                    continue;
                float chordWorld = sqrt(chordSquaredWorld);
                lowWorld = max(line.BeginAlongWorld, -chordWorld);
                highWorld = min(line.EndAlongWorld, chordWorld);
            }
            if (lowWorld >= highWorld)
                continue;
            float magnitude = 0;
            // Segments are shortest at the stationary point of the kernel's phase along the line (AccumulateEdge).
            float stationaryWorld = 0;
            if (isAstigmatic == true)
            {
                WaveComplexSymmetric firstKernel = EvaluateAstigmaticFraunhoferKernel(connection, line.BeginDepthWorld);
                WaveComplexSymmetric lastKernel = EvaluateAstigmaticFraunhoferKernel(connection, line.EndDepthWorld);
                // The largest absolute row sum bounds the spectral radius.
                magnitude = max(max(length(firstKernel.XX), length(firstKernel.YY)) + length(firstKernel.XY),
                                max(length(lastKernel.XX), length(lastKernel.YY)) + length(lastKernel.XY));
                WaveComplexSymmetric middleKernel =
                    EvaluateAstigmaticFraunhoferKernel(connection, (line.BeginDepthWorld + line.EndDepthWorld) * 0.5);
                float alongCurvature = EvaluateWaveComplexQuadratic(middleKernel, line.TangentFrustum).y;
                if (alongCurvature != 0)
                    stationaryWorld = -line.OffsetWorld *
                                      EvaluateWaveComplexCross(middleKernel, line.TangentFrustum).y / alongCurvature;
            }
            else
            {
                float2 firstKernel = EvaluateFraunhoferKernel(connection, line.BeginDepthWorld);
                float2 lastKernel = EvaluateFraunhoferKernel(connection, line.EndDepthWorld);
                magnitude = max(length(firstKernel), length(lastKernel));
            }
            float shortestWorld = LUDUS_WAVE_FRAUNHOFER_SEGMENT_SCALE / sqrt(magnitude);
            float startWorld = min(max(stationaryWorld, lowWorld), highWorld);
            float2 edgeField = float2(0);
            bool hasBoundary = false;
            for (uint direction = 0; direction < WAVE_FRAUNHOFER_WALK_DIRECTIONS; ++direction)
            {
                float walkSign = direction == 0 ? 1.0 : -1.0;
                float alongWorld = startWorld;
                uint segment = 0;
                while (walkSign > 0 ? alongWorld < highWorld : alongWorld > lowWorld)
                {
                    if (segment == LUDUS_WAVE_FRAUNHOFER_SIDE_SEGMENTS)
                        return WaveQuery::PropagationCapacity;
                    ++segment;
                    float stepWorld =
                        max(shortestWorld, LUDUS_WAVE_FRAUNHOFER_SEGMENT_GROWTH * abs(alongWorld - stationaryWorld));
                    float nextWorld =
                        walkSign > 0 ? min(highWorld, alongWorld + stepWorld) : max(lowWorld, alongWorld - stepWorld);
                    float spanBeginWorld = min(alongWorld, nextWorld);
                    float spanEndWorld = max(alongWorld, nextWorld);
                    alongWorld = nextWorld;
                    WaveEdgeSide side = ClassifyFraunhoferSegment(scene,
                                                                  connection,
                                                                  region,
                                                                  line,
                                                                  faceTriangles,
                                                                  faceBegins,
                                                                  faceEnds,
                                                                  faceSides,
                                                                  faceCount,
                                                                  spanBeginWorld,
                                                                  spanEndWorld);
                    if (side == WaveEdgeSide::None)
                        continue;
                    edgeField += EvaluateFraunhoferSegment(connection, line, side, spanBeginWorld, spanEndWorld);
                    hasBoundary = true;
                }
            }
            if (hasBoundary == false)
                continue;
            if (IsFiniteBits(edgeField.x) == false || IsFiniteBits(edgeField.y) == false)
                return WaveQuery::Invalid;
            float stationaryCoordinate = (startWorld - line.BeginAlongWorld) / lengthWorld;
            float3 pointWorld = beginWorld + (endWorld - beginWorld) * stationaryCoordinate;
            float pointDepthWorld = beginDepthWorld + (endDepthWorld - beginDepthWorld) * stationaryCoordinate;
            uint2 excluded = uint2(faceTriangles[0], faceTriangles[1]);
            // A distant source's incident ray runs parallel to the axis from its source plane.
            float3 incidentOriginWorld = GetWaveIncidentOriginWorld(connection, pointWorld);
            float incidentLengthWorld = length(pointWorld - incidentOriginWorld);
            float incidentFraction = min(1.0, region.Frustum.NearWorld / pointDepthWorld);
            // Past an interface event the source is virtual: the incident ray is tested within the leg only.
            float incidentNearWorld =
                connection.LegBeginWorld > 0
                    ? connection.EndpointEscapeWorld + connection.LegBeginWorld * incidentLengthWorld / pointDepthWorld
                    : connection.EndpointEscapeWorld;
            bool isIncidentClear;
            WaveQuery status = IsWaveSegmentClear(scene,
                                                  incidentOriginWorld,
                                                  pointWorld,
                                                  incidentNearWorld,
                                                  incidentLengthWorld * (1 - incidentFraction),
                                                  excluded,
                                                  isIncidentClear);
            if (status != WaveQuery::Ready)
                return status;
            if (isIncidentClear == false)
                continue;
            float diffractedLengthWorld = length(connection.ReceiverWorld - pointWorld);
            float diffractedFraction =
                max(0.0, (region.Frustum.FarWorld - pointDepthWorld) / (connection.DistanceWorld - pointDepthWorld));
            float beyondLegWorld = connection.DistanceWorld - connection.LegEndWorld;
            float diffractedMarginWorld =
                beyondLegWorld > 0 ? connection.EndpointEscapeWorld + beyondLegWorld * diffractedLengthWorld /
                                                                          (connection.DistanceWorld - pointDepthWorld)
                                   : connection.EndpointEscapeWorld;
            bool isDiffractedClear;
            status = IsWaveSegmentClear(scene,
                                        pointWorld,
                                        connection.ReceiverWorld,
                                        diffractedLengthWorld * diffractedFraction,
                                        diffractedMarginWorld,
                                        excluded,
                                        isDiffractedClear);
            if (status != WaveQuery::Ready)
                return status;
            if (isDiffractedClear == true)
                inoutField += edgeField;
        }
    }
    return WaveQuery::Ready;
}
#include "wave_relay.slang"
