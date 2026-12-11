#pragma once
#include "structured_wavelet_data.slang"

// Benchmark-only: evaluate the decoded, warped Haar lattice in panel coordinates. The integer
// payload is decoded on the host once at export. The shader stores the positive lattice in binary16.
float LoadStructuredWaveletChannel(uint channelIndex)
{
    static const uint HALF_WORD_BITS = 16;
    static const uint HALF_WORD_MASK = 0xffffu;
    static const uint CHANNELS_PER_WORD = 2;
    uint word = LoadStructuredWaveletWord(channelIndex / CHANNELS_PER_WORD);
    return f16tof32((word >> ((channelIndex % CHANNELS_PER_WORD) * HALF_WORD_BITS)) & HALF_WORD_MASK);
}

float3 EvaluateStructuredWavelet(uint tile, float2 positionPanel, float2 slopePanel)
{
    float2 centreSlopePanel = mul(STRUCTURED_AFFINE, positionPanel) + STRUCTURED_OFFSETS[tile];
    float2 localSlopePanel = (slopePanel - centreSlopePanel) / STRUCTURED_SLOPE_SPAN;
    if (any(abs(slopePanel) > STRUCTURED_SLOPE_LIMIT) == true || slopePanel.x < STRUCTURED_DARK_SLOPE ||
        any(abs(localSlopePanel) > 1) == true)
    {
        return float3(0);
    }
    uint2 tilePanel = uint2(tile % LUMINAIRE_TILES_PER_AXIS, tile / LUMINAIRE_TILES_PER_AXIS);
    float2 localPositionPanel =
        (positionPanel + 1) * (float(LUMINAIRE_TILES_PER_AXIS) / LUMINAIRE_PANEL_WIDTH) - float2(tilePanel);
    float4 coordinates = float4(localPositionPanel, (localSlopePanel + 1) * 0.5);
    float4 scaled = clamp(coordinates * float4(STRUCTURED_SHAPE) - 0.5, 0, float4(STRUCTURED_SHAPE - 1));
    uint4 lower = uint4(scaled);
    float4 fraction = scaled - float4(lower);
    float3 result = float3(0);
    static const uint CORNER_COUNT = 16;
    static const uint AXIS_X_SHIFT = 3;
    static const uint CHANNEL_COUNT = 3;
    [loop] for (uint corner = 0; corner < CORNER_COUNT; ++corner)
    {
        uint4 upper = (uint4(corner) >> uint4(AXIS_X_SHIFT, 2, 1, 0)) & 1;
        uint4 index = min(lower + upper, STRUCTURED_SHAPE - 1);
        float4 weight = lerp(1 - fraction, fraction, float4(upper));
        uint channelIndex =
            ((((tile * STRUCTURED_SHAPE.x + index.x) * STRUCTURED_SHAPE.y + index.y) * STRUCTURED_SHAPE.z + index.z) *
                 STRUCTURED_SHAPE.w +
             index.w) *
            CHANNEL_COUNT;
        result += float3(LoadStructuredWaveletChannel(channelIndex),
                         LoadStructuredWaveletChannel(channelIndex + 1),
                         LoadStructuredWaveletChannel(channelIndex + 2)) *
                  (weight.x * weight.y * weight.z * weight.w);
    }
    return result;
}

/// Draw the wavelet emitter's area marginal. The density used in the estimate is the difference
/// between the same stored CDF endpoints used to select the cell, divided by its normalized area.
float2 SampleStructuredWaveletArea(float2 inCellSample, float selectSample, out float outAreaDensity)
{
    uint low = 0;
    uint high = STRUCTURED_GUIDE_CDF_COUNT - 1;
    [loop] while (low < high)
    {
        uint middle = low + (high - low) / 2;
        if (selectSample < asfloat(STRUCTURED_GUIDE_CDF[middle]))
            high = middle;
        else
            low = middle + 1;
    }
    float previous = low == 0 ? 0 : asfloat(STRUCTURED_GUIDE_CDF[low - 1]);
    float cellWidth = LUMINAIRE_PANEL_WIDTH / float(STRUCTURED_GUIDE_SIZE);
    outAreaDensity = (asfloat(STRUCTURED_GUIDE_CDF[low]) - previous) / (cellWidth * cellWidth);
    uint2 cellPanel = uint2(low / STRUCTURED_GUIDE_SIZE, low % STRUCTURED_GUIDE_SIZE);
    return (float2(cellPanel) + inCellSample) / float(STRUCTURED_GUIDE_SIZE);
}

/// Independent structured reference on the GPU, with the same authored cutoff and displaced lobe as the CPU oracle.
float3 EvaluateStructuredAnalytic(Luminaire luminaire, LuminaireLightSample light)
{
    if (light.SlopePanel.x < STRUCTURED_DARK_SLOPE)
        return float3(0);
    LuminaireTile tile = GetLuminaireTile(luminaire, light.Tile);
    float density =
        EvaluateEmissionDensity(tile, ComputeStandardSeed(tile, light.PositionPanelTangent, light.SlopePanel));
    float2 hotPositionPanel = (light.PositionPanelTangent - STRUCTURED_HOT_POSITION) / STRUCTURED_HOT_POSITION_WIDTH;
    float2 hotSlopePanel = (light.SlopePanel - STRUCTURED_HOT_SLOPE) / STRUCTURED_HOT_SLOPE_WIDTH;
    float hot = STRUCTURED_HOT_INTENSITY *
                exp(-0.5 * (dot(hotPositionPanel, hotPositionPanel) + dot(hotSlopePanel, hotSlopePanel)));
    return luminaire.RadianceScale * tile.Strength * tile.Tint * density + hot * STRUCTURED_HOT_TINT;
}

LuminaireLightSample SampleStructuredLuminaire(Luminaire luminaire,
                                               LuminaireReceiver receiver,
                                               float2 areaSample,
                                               float guideSample,
                                               bool isGuided,
                                               bool isReference)
{
    static const float UNIFORM_AREA_DENSITY = 0.25;
    float areaDensity = UNIFORM_AREA_DENSITY;
    if (isGuided == true)
        areaSample = SampleStructuredWaveletArea(areaSample, guideSample, areaDensity);
    LuminaireLightSample light = SampleLuminaireArea(luminaire, receiver, areaSample);
    if (light.HasSample == false)
        return light;
    float3 radiance = isReference == true
                          ? EvaluateStructuredAnalytic(luminaire, light)
                          : EvaluateStructuredWavelet(light.Tile, light.PositionPanelTangent, light.SlopePanel);
    float3 offsetWorld = light.PositionWorld - receiver.PositionWorld;
    float inverseDistanceSquaredWorld = rcp(dot(offsetWorld, offsetWorld));
    float cosinePanel = dot(-light.DirectionWorld, luminaire.NormalWorld);
    light.RadianceOverDensity = radiance * (cosinePanel * GetLuminaireAreaWorld(luminaire) *
                                            inverseDistanceSquaredWorld * UNIFORM_AREA_DENSITY / areaDensity);
    return light;
}
