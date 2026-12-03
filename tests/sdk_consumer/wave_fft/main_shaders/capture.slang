#include "wave_fft_capture_layout.h"

float3 ShadeFftConnection(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries)
{
    float2 field;
    float wavelengthWorld = FFT_OUT_OF_PROFILE == 1 ? 1.0 : float(LUDUS_FFT_CAPTURE_WAVELENGTH_WORLD);
    WaveQuery status = EvaluateWaveConnection(scene,
                                              float3(0),
                                              float3(0, 0, 1),
                                              LUDUS_FFT_CAPTURE_DISTANCE_WORLD,
                                              wavelengthWorld,
                                              field);
    if (status != WaveQuery::Ready)
    {
        FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_WAVE_CONNECTION);
        return float3(0);
    }
    return float3((field + 1) * LUDUS_FFT_CAPTURE_COMPONENT_SCALE, dot(field, field));
}
