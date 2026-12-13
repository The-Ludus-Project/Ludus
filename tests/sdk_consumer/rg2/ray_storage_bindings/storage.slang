static const float SECOND_FIELD_BASE = 8;
static const float SECOND_LANE_BASE = 4;

float3 WriteProbe(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, uint index)
{
    ScenePayload payload = (ScenePayload)0;
    TraceAndShade(scene, inoutQueries, launch.CameraRay, payload);
    float value = float(index + 1);
    ProbeRecord record;
    record.First = float2(value, value + SECOND_LANE_BASE);
    record.Second = record.First + SECOND_FIELD_BASE;
    Written[index] = record;
    return payload.Radiance;
}

float3 GenerateRay(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries)
{
    uint index = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    if (launch.SampleIndex == 0)
    {
        return WriteProbe(scene, launch, inoutQueries, index);
    }
    ProbeRecord neighbor = Written[index ^ 1];
    ProbeRecord reference = Reference[index];
    return float3(neighbor.Second.y, neighbor.First.y, neighbor.Second.x) + reference.First.x;
}

// Thanks to Xiao et al., “Divergence-Aware Testing of Graphics Shader Compiler Back-Ends”
// (PLDI 2025, §§4.2–4.3), https://daoyuan14.github.io/papers/PLDI25_ShaDiv.pdf.
// Use fixed pixel parity and keep a value live across the branch in place of random mutations.
float3 GenerateMixedRay(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries)
{
    uint index = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    if (launch.SampleIndex == 0)
    {
        return WriteProbe(scene, launch, inoutQueries, index);
    }
    ProbeRecord neighbor = Written[index ^ 1];
    ProbeRecord reference = Reference[index];
    float carried = neighbor.Second.x + neighbor.First.y + reference.First.x;
    float2 selected = neighbor.First;
    if ((index & 1) == 0)
    {
        selected = neighbor.Second + carried;
    }
    return float3(selected, carried);
}
