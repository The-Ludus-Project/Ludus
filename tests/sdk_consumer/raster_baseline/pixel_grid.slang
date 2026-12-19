// Apply the project palette to the final flat color, anchored to the 320 x 240 fragment grid.
// SV_Position in a fragment names pixel centers. The four thresholds are 1/8, 5/8, 7/8, 3/8.
float4 PSMain(RasterVarying value)
{
    if (EnablePixelPalette == false)
    {
        return value.Color;
    }
    const uint2 phase = uint2(value.PositionClip.xy) & 1;
    const uint rank = 2 * (phase.x ^ phase.y) + phase.y;
    const float tileArea = 4.0;
    const float intervals = 3.0;
    const float threshold = (float(rank) + 0.5) / tileArea;
    const float3 scaled = saturate(value.Color.rgb) * intervals;
    const float3 codes = floor(scaled) + step(threshold, frac(scaled));
    return float4(codes / intervals, value.Color.a);
}
