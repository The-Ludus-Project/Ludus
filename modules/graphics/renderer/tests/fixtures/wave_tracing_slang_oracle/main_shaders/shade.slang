#include "hit_record.slang"
// Scene optical renderer: truncated spectral surface paths with coherent, scalar light connections.
// Thanks to Steinberg and Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", CGF45(2),
// e70322 (2026), Sections3, 4.2 and 5.2, https://doi.org/10.1111/cgf.70322 . Diffraction depends on the wavelength
// (Section 3, "Dispersion and color"), so with WT_SPECTRUM 1 each path draws one wavelength over 380-780 nm: its
// authored RGB emission, reflection and transmission factors are uplifted to spectra at that wavelength, its
// connections and glass relays diffract at it, glass refracts at its declared index for it (dispersion), and the
// renderer's CIE 1931 camera (spectral_sensor.slang) reads the spectral radiance. WT_SPECTRUM 0 keeps one scalar
// wavelength scaling RGB transport. WT_OPTICAL_CONNECTION selects the Gaussian angular-spectrum connection
// (wave_connection.cpp), the UTD edge connection (wave_edge_diffraction.cpp) or the Fraunhofer edge connection
// (wave_fraunhofer_diffraction.cpp). All geometry, lights, textures and supported typed reflection materials come from
// the current World. Rough surface vertices sample light endpoints only by NEE; emitter/environment hits after them are
// omitted, so the scalar optical visibility and classical continuation visibility cannot receive inconsistent MIS.
// Glass reflection and refraction are delta events that no light sample reaches: emission found after them keeps full
// weight, and its connection is relayed coherently back through the glass events (wave_relay.slang) to the vertex
// whose rough scattering ended coherence, or to the camera. Directional lights and the environment connect from a
// virtual source plane beyond the scene, one spatially coherent Gaussian beam per direction with its waist at the
// receiver (wave-optics-rendering.md, "Distant and environment emission"); the environment seen through glass relays
// that beam back as an emitter's connection is relayed. A light that declares a spatial coherence width
// (GetDistantCoherenceWidth) is a Gaussian Schell-model field: each connection tilts its direction by one draw of the
// field's incoherent ensemble of plane waves (SampleDistantCoherenceDirection in wave_connection.slang).
// WT_BIDIRECTIONAL 1 adds the light-vertex strategy of the reference capture's ReferenceOpticalPathSampling::
// Bidirectional (reference_path.cpp owns its sources: Veach's thesis, Chapters 9-10, pbrt-v3 section 16.3, and
// Steinberg and Pharr's Section 6.1): at every rough vertex a light ray from a point on the selected light lands on a
// rough surface, which connects to the vertex by binary visibility. A directional light or the environment starts its
// light ray on a disk across the sampled direction that covers the scene's bounding sphere. Its light segment keeps the
// optical connection that next-event estimation at that surface evaluates, so both strategies estimate the declared
// integral, and the power heuristic combines them (wave-optics-rendering.md, "Bidirectional optical connections" and
// "Distant and environment emission").
// WT_BIDIRECTIONAL 2 adds the deeper strategies of ReferenceOpticalPathSampling::BidirectionalLightSubpaths
// (reference_path.cpp owns their declared integral, weights and attribution): at every rough vertex the light subpath
// continues from rough vertex to rough vertex, through glass between them, and connects each to the vertex; an emissive
// triangle's light ray may reach its first rough vertex through glass, whose relayed connection the light segment keeps
// (wave-optics-rendering.md, "Deeper light subpaths").
// WT_WAVE_SAMPLING 1 redraws next-event estimation's point on a mesh light by Steinberg and Pharr's wave-aware
// rejection (Section 5.2.1; SampleWaveLightPoint in reference_path.cpp owns the attribution): before next-event
// estimation, the connection from the light triangle's centroid records its single-edge UTD terms, whose interfering
// sum is the acceptance rule (wave-optics-rendering.md, "Wave-aware light sampling").
// WT_POLARIZATION 1 makes the transport polarimetric (Steinberg and Pharr's Section 3; wave_polarization.cpp owns the
// attribution): each path carries its camera measurement's Stokes covector, which surface and glass events scatter
// through their Fresnel Mueller matrices and which measures every light's emission. WT_CAMERA_POLARIZER puts an ideal
// analyzer in front of the camera, and WT_LIGHT_POLARIZER an ideal polarizer in front of every light; each is linear,
// or elliptical or circular by its _ELLIPTICITY_DEGREES setting (positive right-handed, +-45 circular)
// (polarimetric-wave-tracing.md, "Polarimetric wave tracing"). A rough conductor that names a measured index spectrum
// reflects with that metal's complex index at a spectral path's wavelength (ScatterStandardBsdfSpectralPolarization;
// "Spectral conductor indices"); RGB paths and RGB-authored conductors keep the channel-mean index. WT_PLATE 1 puts a
// uniaxial birefringent plate between the scene and the analyzer (Steinberg, "Analytic Spectral Integration of
// Birefringence-Induced Iridescence", EGSR 2019; wave_polarization.cpp owns the attribution and
// polarimetric-wave-tracing.md, "Birefringent plate", the model). WT_POLARIZATION 0 is the scalar transport, which
// ignores both polarizers and the plate.
static const float WAVE_METRES_PER_NANOMETRE = 0.000000001;
static const float WAVE_MAXIMUM_TRACE_DISTANCE_WORLD = 2000000;
static const uint WAVE_VERTEX_LIMIT = 8;
static const uint WAVE_RANDOM_VERTEX_STRIDE = 8;
static const uint WAVE_LIGHT_SHAPE_FIRST = 1;
static const uint WAVE_CONTINUATION_FIRST = 4;
static const uint WAVE_MATERIAL_RANDOM_SCOPE = 0x57415645;
/// WT_SPECTRUM: 0 evaluates WT_WAVELENGTH_NANOMETERS alone, 1 samples the visible spectrum.
static const uint WAVE_SPECTRUM_VISIBLE = 1;
/// Each path's wavelength draw follows every vertex's light and continuation dimensions.
static const uint WAVE_WAVELENGTH_DIMENSION =
    SHADE_RANDOM_DIMENSION_FIRST + WAVE_VERTEX_LIMIT * WAVE_RANDOM_VERTEX_STRIDE;
/// WT_BIDIRECTIONAL 1: each vertex's light subpath draws after the wavelength, one stride per vertex: the light
/// selection, three shape dimensions, two direction dimensions (a distant light's disk point) and the side of a
/// two-sided emitter.
static const uint WAVE_BIDIRECTIONAL = 1;
static const uint WAVE_LIGHT_VERTEX_DIMENSION_FIRST = WAVE_WAVELENGTH_DIMENSION + 1;
static const uint WAVE_LIGHT_VERTEX_SHAPE_FIRST = 1;
static const uint WAVE_LIGHT_VERTEX_DIRECTION_FIRST = 4;
static const uint WAVE_LIGHT_VERTEX_SIDE = 6;
/// Ordered connection stages share one optical solver invocation site.
static const uint WAVE_CAMERA_CONNECTION_STAGES = 2;
static const uint WAVE_BIDIRECTIONAL_CONNECTION_STAGES = 3;
static const uint WAVE_LIGHT_VERTEX_CONNECTION_STAGE = 1;
/// A distant light or environment with a declared coherence width (GetDistantCoherenceWidth) tilts the direction of its
/// optical connection by two dimensions after every light-vertex dimension, one stride per vertex: next-event
/// estimation, the light vertex's light segment and the environment relayed through glass. Lights without a width draw
/// none (wave-optics-rendering.md, "Distant and environment emission").
static const uint WAVE_COHERENCE_DIMENSION_FIRST =
    WAVE_LIGHT_VERTEX_DIMENSION_FIRST + WAVE_VERTEX_LIMIT * WAVE_RANDOM_VERTEX_STRIDE;
static const uint WAVE_COHERENCE_VERTEX_STRIDE = 6;
static const uint WAVE_COHERENCE_NEXT_EVENT = 0;
static const uint WAVE_COHERENCE_LIGHT_VERTEX = 2;
static const uint WAVE_COHERENCE_RELAY = 4;
/// WT_WAVE_SAMPLING 1: each vertex's wave-aware light point draws one block after every coherence dimension.
static const uint WAVE_SAMPLING = 1;
static const uint WAVE_SAMPLING_DIMENSION_FIRST =
    WAVE_COHERENCE_DIMENSION_FIRST + WAVE_VERTEX_LIMIT * WAVE_COHERENCE_VERTEX_STRIDE;
/// WT_BIDIRECTIONAL 2: each light subpath vertex draws three continuation dimensions after every wave-aware block,
/// addressed by the camera vertex and the light subpath's vertex.
static const uint WAVE_LIGHT_SUBPATHS = 2;
static const uint WAVE_LIGHT_SUBPATH_DIMENSION_FIRST =
    WAVE_SAMPLING_DIMENSION_FIRST + WAVE_VERTEX_LIMIT * WAVE_SAMPLING_DIMENSIONS;
static const uint WAVE_LIGHT_SUBPATH_VERTEX_DIMENSIONS = 3;
/// The BSDF evaluations at a light-subpath vertex and its receiver, in ConnectWaveLightSubpathVertex's single site.
static const uint WAVE_SUBPATH_RECEIVER_FORWARD = 0;
static const uint WAVE_SUBPATH_RECEIVER_REVERSE = 1;
static const uint WAVE_SUBPATH_VERTEX_FORWARD = 2;
static const uint WAVE_SUBPATH_VERTEX_REVERSE = 3;
static const uint WAVE_SUBPATH_CONTINUATION = 4;
static const uint WAVE_SUBPATH_EVALUATIONS = 5;
/// WT_BIDIRECTIONAL 2 admits at most four WT_PATH_VERTICES: then the scene interface's 24 surface and 16 visibility
/// queries cover every light subpath, connection and landing test.
static const uint WAVE_LIGHT_SUBPATH_PATH_VERTICES = 4;
/// Flags of a light segment's glass event, three bits per event.
static const uint WAVE_LIGHT_GLASS_SOLID = 1;
static const uint WAVE_LIGHT_GLASS_INSIDE = 2;
static const uint WAVE_LIGHT_GLASS_REFLECTED = 4;
static const uint WAVE_LIGHT_GLASS_FLAG_BITS = 3;
/// Shadow queries of a rough vertex with WT_BIDIRECTIONAL 1: next-event estimation, the light vertex's connection and
/// its optical light segment. The last vertex draws no light vertex.
static const uint WAVE_BIDIRECTIONAL_VISIBILITY_QUERIES_PER_VERTEX = 3;
static const uint WAVE_LIGHT_VERTEX_QUERIES = 2;
static const float WAVE_SPHERE_SOLID_ANGLE_FACTOR = 4;
static const float WAVE_FRAME_POLE_COSINE = 0.999;
/// Depth of a distant light's disk beyond the scene sphere's centre, in sphere radii (reference_path.cpp
/// LIGHT_DISK_DEPTH_RADII): one radius clear of the sphere.
static const float WAVE_LIGHT_DISK_DEPTH_RADII = 2;
/// WT_POLARIZATION 1: polarimetric transport; WT_CAMERA_POLARIZER and WT_LIGHT_POLARIZER 1: an ideal polarizer.
static const uint WAVE_POLARIZATION = 1;
static const uint WAVE_POLARIZER = 1;
/// WT_PLATE 1: a uniaxial birefringent plate in front of the camera.
static const uint WAVE_PLATE = 1;
static const float WAVE_METRES_PER_MICROMETRE = 0.000001;
static const float WAVE_RADIANS_PER_DEGREE = PI / 180;
/// Smallest cosine that recovers a continuation's BSDF value from its weight and density.
static const float WAVE_MINIMUM_CONTINUATION_COSINE = 1e-6;

/// The path's sampled vacuum wavelength in nanometres, or zero for monochromatic RGB transport.
float SampleWaveWavelengthNanometers(RayLaunch launch)
{
    return WT_SPECTRUM == WAVE_SPECTRUM_VISIBLE
               ? SampleWavelengthNanometers(SampleUniformFloat01(launch, WAVE_WAVELENGTH_DIMENSION), 0)
               : 0;
}
/// Vacuum wavelength of the path's optical connections in metres: WT_WAVELENGTH_NANOMETERS belongs to 550 nm light,
/// and a spectral path scales it by its sampled wavelength (equivalent to scaling the scene).
float GetOpticalWavelengthWorld(float wavelengthNanometers)
{
    float declaredWorld = WT_WAVELENGTH_NANOMETERS * WAVE_METRES_PER_NANOMETRE;
    return wavelengthNanometers > 0
               ? declaredWorld * (wavelengthNanometers / LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS)
               : declaredWorld;
}
/// Spectral value of an authored linear RGB factor at a spectral path's wavelength, in every channel; RGB paths keep
/// it.
float3 ProjectWaveSpectrum(float wavelengthNanometers, float3 linearRgb)
{
    return wavelengthNanometers > 0 ? float3(EvaluateUpliftedSpectrum(linearRgb, wavelengthNanometers)) : linearRgb;
}
/// Linear RGB of a path's radiance: the camera's sensor reads a spectral path's spectral radiance.
float3 ResolveWaveSpectrum(float wavelengthNanometers, float3 radiance)
{
    return wavelengthNanometers > 0 ? ConvertSpectralRadiance(radiance.x, wavelengthNanometers) : radiance;
}

CoatingRandomContext MakeWaveMaterialRandom(RayLaunch launch, uint depth)
{
    CoatingRandomContext result;
    result.Key = launch.Seed;
    result.Address = MakeRandomAddress(
        uint2(launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x, WAVE_MATERIAL_RANDOM_SCOPE),
        launch.SampleIndex,
        depth);
    return result;
}
/// The camera ray's measurement for light of optical wavelength wavelengthWorld travelling along viewWorld.
/// WT_CAMERA_POLARIZER_DEGREES turns the analyzer from the image's right toward its up direction (the clip x and y
/// axes). The analyzer is a quarter-wave retarder whose fast axis is that axis, then a linear polarizer turned by
/// WT_CAMERA_POLARIZER_ELLIPTICITY_DEGREES from it: 0 is a linear analyzer, 45 a right-circular and -45 a
/// left-circular one (right-handed light turns clockwise on the image). With WT_PLATE 1 a uniaxial birefringent plate
/// between the scene and the analyzer retards the light first (ApplyWaveBirefringentPlate;
/// polarimetric-wave-tracing.md, "Birefringent plate"): its normal is the camera's view axis, its optic axis is turned
/// by WT_PLATE_AXIS_DEGREES from the image's right toward its up direction and tilted by WT_PLATE_AXIS_TILT_DEGREES
/// toward the view axis, and WT_PLATE_THICKNESS_MICROMETERS shares the scale of WT_WAVELENGTH_NANOMETERS.
WavePolarization MakeWaveCameraPolarization(RayLaunch launch, float3 viewWorld, float wavelengthWorld)
{
    float4x4 columnsClipToEye = transpose(launch.CameraClipToEye);
    float3 rightWorld = NormalizeOrZero(columnsClipToEye[0].xyz);
    float3 upWorld = NormalizeOrZero(columnsClipToEye[1].xyz);
    float angle = WT_CAMERA_POLARIZER_DEGREES * WAVE_RADIANS_PER_DEGREE;
    float3 axisWorld = rightWorld * cos(angle) + upWorld * sin(angle);
    WavePolarization result = MakeWaveSensorPolarization(viewWorld, axisWorld, false);
    if (WT_CAMERA_POLARIZER == WAVE_POLARIZER)
        result =
            MakeWaveEllipticalSensorPolarization(viewWorld,
                                                 axisWorld,
                                                 WT_CAMERA_POLARIZER_ELLIPTICITY_DEGREES * WAVE_RADIANS_PER_DEGREE);
    if (WT_POLARIZATION == WAVE_POLARIZATION && WT_PLATE == WAVE_PLATE)
    {
        float2 centrePixel = float2(launch.ExtentPixel) * 0.5 - float2(launch.PositionPixel);
        float3 normalWorld = MakeCameraRay(launch, centrePixel).DirectionWorld;
        float azimuth = WT_PLATE_AXIS_DEGREES * WAVE_RADIANS_PER_DEGREE;
        float tilt = WT_PLATE_AXIS_TILT_DEGREES * WAVE_RADIANS_PER_DEGREE;
        float3 opticAxisWorld =
            (rightWorld * cos(azimuth) + upWorld * sin(azimuth)) * cos(tilt) + normalWorld * sin(tilt);
        ApplyWaveBirefringentPlate(result,
                                   normalWorld,
                                   NormalizeOrZero(opticAxisWorld),
                                   float2(WT_PLATE_ORDINARY_INDEX, WT_PLATE_EXTRAORDINARY_INDEX),
                                   2 * PI * WT_PLATE_THICKNESS_MICROMETERS * WAVE_METRES_PER_MICROMETRE /
                                       wavelengthWorld);
    }
    return result;
}
/// The measured fraction of a light's emission arriving along the state's propagation: one for the scalar transport;
/// with WT_LIGHT_POLARIZER 1, emission that passed a polarizer whose axis is WT_LIGHT_POLARIZER_DEGREES from world +X
/// toward +Y and whose ellipticity angle about the emitted direction is WT_LIGHT_POLARIZER_ELLIPTICITY_DEGREES.
float MeasureWaveEmission(WavePolarization polarization)
{
    if (WT_POLARIZATION != WAVE_POLARIZATION)
        return 1;
    if (WT_LIGHT_POLARIZER == WAVE_POLARIZER)
    {
        float angle = WT_LIGHT_POLARIZER_DEGREES * WAVE_RADIANS_PER_DEGREE;
        return MeasureWaveEllipticalPolarizer(polarization,
                                              float3(cos(angle), sin(angle), 0),
                                              WT_LIGHT_POLARIZER_ELLIPTICITY_DEGREES * WAVE_RADIANS_PER_DEGREE);
    }
    return MeasureWaveUnpolarized(polarization);
}
void FailWaveConnection(inout RayQueryContext queries, WaveQuery status)
{
    FailSceneQuery(queries,
                   status == WaveQuery::Capacity
                       ? LUDUS_SCENE_FAILURE_WAVE_CAPACITY
                       : ((status == WaveQuery::PropagationCapacity || status == WaveQuery::EscapeCapacity)
                              ? LUDUS_SCENE_FAILURE_WAVE_PROPAGATION_CAPACITY
                              : (status == WaveQuery::Unsupported ? LUDUS_SCENE_FAILURE_WAVE_OPERATOR_SETTINGS
                                                                  : LUDUS_SCENE_FAILURE_WAVE_CONNECTION)));
}
/// The connection of WT_OPTICAL_CONNECTION's operator along `chain`. It calls the out-of-line operators directly with a
/// constant operator: the shared EvaluateWaveChain dispatch, which takes the operator as an argument, adds about
/// 0.17 MB of SPIR-V for each call site to the merged ray kernel (measured by cooking a spirv profile).
WaveQuery EvaluateTemplateWaveChain(SceneContext scene,
                                    WaveConnectionChain chain,
                                    float wavelengthWorld,
                                    bool isRecordingTerms,
                                    inout WaveSamplingTerms inoutTerms,
                                    inout float2 inoutField)
{
    WaveConnectionOperator connection = WaveConnectionOperator(WT_OPTICAL_CONNECTION);
    // WT_WAVE_SAMPLING 1 records a light segment's single-edge UTD terms through the edge walk of every operator but
    // the angular-spectrum lattice, which keeps its own solver and adds the edge walk only for the terms. Test the
    // setting first: without it, the flag must be a constant, or the kernels keep the walk's recording paths (the
    // lattice's edge walk, the Fraunhofer walk's UTD region).
    bool isRecording = WT_WAVE_SAMPLING == WAVE_SAMPLING && isRecordingTerms == true;
    if (connection == WaveConnectionOperator::UtdEdgeDiffraction ||
        (connection == WaveConnectionOperator::AngularSpectrum && isRecording == true))
        return EvaluateWaveEdgeChain(scene,
                                     chain,
                                     wavelengthWorld,
                                     WaveConnectionOperator::UtdEdgeDiffraction,
                                     isRecording,
                                     inoutTerms,
                                     inoutField);
    if (connection == WaveConnectionOperator::FraunhoferEdgeDiffraction)
        return EvaluateWaveEdgeChain(scene,
                                     chain,
                                     wavelengthWorld,
                                     WaveConnectionOperator::FraunhoferEdgeDiffraction,
                                     isRecording,
                                     inoutTerms,
                                     inoutField);
    // Multiple-edge UTD with WT_BIDIRECTIONAL 1 fits because the manifest links one ray kernel per program
    // (scene_interface.kernel_linking PerProgram): merged, it exceeded the runtime package's 2 MiB artifact limit.
    if (connection == WaveConnectionOperator::UtdMultipleEdgeDiffraction)
        return EvaluateWaveEdgeChain(scene,
                                     chain,
                                     wavelengthWorld,
                                     WaveConnectionOperator::UtdMultipleEdgeDiffraction,
                                     isRecording,
                                     inoutTerms,
                                     inoutField);
    return EvaluateWaveChainConnection(scene, chain, wavelengthWorld, inoutField);
}
/// One plane wave of a distant source's Gaussian Schell-model ensemble for its declared coherence width, tilted by the
/// two dimensions at coherenceDimension (SampleReferenceCoherenceDirection in reference_path.cpp). The angular spread
/// belongs to WT_WAVELENGTH_NANOMETERS, the declared 550 nm optical wavelength, at every path wavelength.
float3 SampleWaveCoherenceDirection(RayLaunch launch,
                                    float3 towardLightWorld,
                                    float coherenceWidthWorld,
                                    uint coherenceDimension)
{
    if (coherenceWidthWorld <= 0)
        return towardLightWorld;
    return SampleDistantCoherenceDirection(
        towardLightWorld,
        ComputeDistantCoherenceDeviation(coherenceWidthWorld, GetOpticalWavelengthWorld(0)),
        float2(SampleUniformFloat01(launch, coherenceDimension), SampleUniformFloat01(launch, coherenceDimension + 1)));
}
/// Prepare and charge the optical connection of light at receiver. A distant source's declared coherence width
/// tilts its direction by the addressed draw. Failure latches queries and leaves outChain cleared.
bool TryPrepareOpticalVisibility(SceneContext scene,
                                 RayLaunch launch,
                                 SurfaceHit receiver,
                                 IncidentLightSample light,
                                 float coherenceWidthWorld,
                                 uint coherenceDimension,
                                 float wavelengthWorld,
                                 inout RayQueryContext queries,
                                 out WaveConnectionChain outChain)
{
    outChain = (WaveConnectionChain)0;
    if (queries.VisibilityQueries >= queries.MaximumVisibilityQueries)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
        return false;
    }
    queries.VisibilityQueries += 1;
    Ray shadow = SpawnSurfaceRay(receiver, light.DirectionWorld, 0);
    bool isChained = true;
    if (light.HasFiniteEndpoint == false)
        isChained = TryMakeDistantWaveConnection(
            scene,
            shadow.OriginWorld,
            SampleWaveCoherenceDirection(launch, light.DirectionWorld, coherenceWidthWorld, coherenceDimension),
            wavelengthWorld,
            outChain);
    else
    {
        float3 sourceWorld = light.PositionWorld;
        if (light.TriangleIndex != SCENE_INVALID_INDEX)
            sourceWorld = OffsetPositionWorld(sourceWorld, light.TriangleIndex, -light.DirectionWorld);
        float3 deltaWorld = shadow.OriginWorld - sourceWorld;
        float distanceWorld = length(deltaWorld);
        outChain =
            MakeStraightWaveConnection(sourceWorld, shadow.OriginWorld, deltaWorld / distanceWorld, distanceWorld);
    }
    if (isChained == false)
    {
        outChain = (WaveConnectionChain)0;
        FailWaveConnection(queries, WaveQuery::Invalid);
    }
    return isChained;
}
/// Prepare and charge the emitter or environment connection through relay. The environment retains its addressed
/// coherence-width draw. Failure latches queries and leaves outChain cleared.
bool TryPrepareRelayedVisibility(SceneContext scene,
                                 RayLaunch launch,
                                 uint coherenceDimension,
                                 WaveRelay relay,
                                 float3 sourceWorld,
                                 bool isDistant,
                                 float wavelengthWorld,
                                 inout RayQueryContext queries,
                                 out WaveConnectionChain outChain)
{
    outChain = (WaveConnectionChain)0;
    if (queries.VisibilityQueries >= queries.MaximumVisibilityQueries)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
        return false;
    }
    queries.VisibilityQueries += 1;
    bool isAdmitted =
        relay.HasConflict == false && relay.SegmentCount >= 2 && relay.SegmentCount <= LUDUS_WAVE_CONNECTION_LEGS;
    if (isAdmitted == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_WAVE_INTERFACE);
        return false;
    }
    bool isChained;
    if (isDistant == true)
        isChained = TryMakeDistantWaveRelayChain(
            scene,
            relay,
            SampleWaveCoherenceDirection(launch,
                                         sourceWorld,
                                         GetDistantCoherenceWidth(scene, GetEnvironmentLightIndex(scene)),
                                         coherenceDimension),
            wavelengthWorld,
            outChain);
    else
        isChained = TryMakeWaveRelayChain(relay, sourceWorld, outChain);
    if (isChained == false)
    {
        outChain = (WaveConnectionChain)0;
        FailWaveConnection(queries, WaveQuery::Invalid);
    }
    return isChained;
}
/// The start y0 of a light subpath: a point on a mesh light, the position of a finite analytic light, or a point on a
/// distant light's disk.
struct WaveLightEndpoint
{
    float3 PositionWorld;
    float3 NormalWorld;    ///< Emitting-side normal of a mesh light; unused for an analytic or distant light.
    float3 DirectionWorld; ///< A distant light's light-ray direction, away from the light.
    float DiskArea;        ///< Area of a distant light's disk.
    uint TriangleIndex;    ///< SCENE_INVALID_INDEX for an analytic or distant light.
    bool IsTwoSided;
    bool IsDistant;
    bool HasEndpoint;
};
WaveLightEndpoint MakeWaveLightEndpoint(SceneContext scene, IncidentLightSample light)
{
    WaveLightEndpoint result = (WaveLightEndpoint)0;
    result.TriangleIndex = SCENE_INVALID_INDEX;
    if (light.HasSample == false || light.HasFiniteEndpoint == false)
        return result;
    result.PositionWorld = light.PositionWorld;
    result.TriangleIndex = light.TriangleIndex;
    if (light.TriangleIndex != SCENE_INVALID_INDEX)
    {
        SurfaceHit endpoint = GetSurfaceHit(scene, light.TriangleIndex, light.Barycentric);
        // The material record alone: sidedness needs no texture lookups, which keeps the kernel small.
        MaterialSample material = GetMaterial(scene, endpoint.MaterialIndex);
        if (endpoint.IsValid == false || material.IsValid == false)
            return result;
        result.NormalWorld = endpoint.GeometricNormalWorld;
        result.IsTwoSided = material.IsEmissionTwoSided;
    }
    result.HasEndpoint = true;
    return result;
}
/// A distant light's endpoint for its incident direction towardLightWorld (TryPlaceDistantLightEndpoint in
/// reference_path.cpp): on the disk of the radius of the sphere bounding the hierarchy's root, across that direction
/// and WAVE_LIGHT_DISK_DEPTH_RADII radii beyond the sphere's centre; with isProjected receiverWorld's projection onto
/// the disk, otherwise the uniform disk point of diskSample. No endpoint without hierarchy or for a degenerate sphere.
WaveLightEndpoint MakeWaveDistantEndpoint(SceneContext scene,
                                          float3 towardLightWorld,
                                          float2 diskSample,
                                          bool isProjected,
                                          float3 receiverWorld)
{
    WaveLightEndpoint result = (WaveLightEndpoint)0;
    result.TriangleIndex = SCENE_INVALID_INDEX;
    if (GetGeometryHierarchyNodeCount(scene) == 0)
        return result;
    GeometryHierarchyNode root = GetGeometryHierarchyNode(scene, 0);
    float3 centreWorld = (root.MinimumWorld + root.MaximumWorld) * 0.5;
    float radius = length(root.MaximumWorld - centreWorld);
    if (root.IsValid == false || all(isfinite(centreWorld)) == false || isfinite(radius) == false || radius <= 0)
        return result;
    float3 diskCentreWorld = centreWorld + towardLightWorld * (WAVE_LIGHT_DISK_DEPTH_RADII * radius);
    float3 tangentWorld = NormalizeOrZero(
        cross(abs(towardLightWorld.z) < WAVE_FRAME_POLE_COSINE ? float3(0, 0, 1) : float3(0, 1, 0), towardLightWorld));
    float diskRadius = radius * sqrt(diskSample.x);
    float angle = 2 * PI * diskSample.y;
    result.PositionWorld =
        isProjected == true ? receiverWorld + towardLightWorld * dot(diskCentreWorld - receiverWorld, towardLightWorld)
                            : diskCentreWorld + tangentWorld * (diskRadius * cos(angle)) +
                                  cross(towardLightWorld, tangentWorld) * (diskRadius * sin(angle));
    result.DirectionWorld = -towardLightWorld;
    result.DiskArea = PI * radius * radius;
    result.IsDistant = true;
    result.HasEndpoint = all(isfinite(result.PositionWorld));
    return result;
}
/// Density per steradian of the light ray's direction: cosine-weighted about a mesh light's emitting side (either side
/// with probability one half when two-sided), uniform over the sphere for an analytic light.
float EvaluateWaveLightDirectionPdf(WaveLightEndpoint endpoint, float3 directionWorld)
{
    if (endpoint.TriangleIndex == SCENE_INVALID_INDEX)
        return 1 / (WAVE_SPHERE_SOLID_ANGLE_FACTOR * PI);
    float cosine = dot(endpoint.NormalWorld, directionWorld);
    if (endpoint.IsTwoSided == true)
        return abs(cosine) / (2 * PI);
    return cosine > 0 ? cosine / PI : 0;
}
/// Area densities at the light segment's rough vertex y1: the camera's BSDF draw from x (bsdfPdf per steradian) in x,
/// the light ray from y0 in y. A distant light's direction has one density under both strategies, so only its disk's
/// area density remains.
float2 EvaluateWaveLightVertexDensities(WaveLightEndpoint endpoint,
                                        float3 vertexWorld,
                                        float3 vertexNormalWorld,
                                        float3 cameraVertexWorld,
                                        float bsdfPdf)
{
    float3 lightDeltaWorld = vertexWorld - endpoint.PositionWorld;
    float3 cameraDeltaWorld = vertexWorld - cameraVertexWorld;
    float lightDistanceSquared = dot(lightDeltaWorld, lightDeltaWorld);
    float cameraDistanceSquared = dot(cameraDeltaWorld, cameraDeltaWorld);
    if ((endpoint.IsDistant == false && (lightDistanceSquared <= 0 || isfinite(lightDistanceSquared) == false)) ||
        cameraDistanceSquared <= 0 || isfinite(cameraDistanceSquared) == false)
        return float2(0);
    float3 lightDirectionWorld =
        endpoint.IsDistant == true ? endpoint.DirectionWorld : lightDeltaWorld / sqrt(lightDistanceSquared);
    float3 cameraDirectionWorld = cameraDeltaWorld / sqrt(cameraDistanceSquared);
    float lightDensity = endpoint.IsDistant == true
                             ? abs(dot(vertexNormalWorld, lightDirectionWorld)) / endpoint.DiskArea
                             : EvaluateWaveLightDirectionPdf(endpoint, lightDirectionWorld) *
                                   abs(dot(vertexNormalWorld, lightDirectionWorld)) / lightDistanceSquared;
    return float2(max(bsdfPdf, 0) * abs(dot(vertexNormalWorld, cameraDirectionWorld)) / cameraDistanceSquared,
                  lightDensity);
}
/// Power heuristic of the density `pdf` against `other`.
float ComputeWavePowerWeight(float pdf, float other)
{
    if (pdf <= 0)
        return 0;
    if (other <= 0)
        return 1;
    float maximum = max(pdf, other);
    float a = pdf / maximum;
    float b = other / maximum;
    return a * a / (a * a + b * b);
}
/// The light ray from `endpoint` along directionWorld.
Ray MakeWaveLightRay(WaveLightEndpoint endpoint, float3 directionWorld)
{
    Ray ray;
    ray.OriginWorld = endpoint.TriangleIndex == SCENE_INVALID_INDEX
                          ? endpoint.PositionWorld
                          : OffsetPositionWorld(endpoint.PositionWorld, endpoint.TriangleIndex, directionWorld);
    ray.MinDistanceWorld = 0;
    ray.DirectionWorld = directionWorld;
    ray.MaxDistanceWorld = WAVE_MAXIMUM_TRACE_DISTANCE_WORLD;
    return ray;
}
/// Trace the light ray from `endpoint` along directionWorld to its first surface.
SceneQuery TraceWaveLightRay(SceneContext scene,
                             WaveLightEndpoint endpoint,
                             float3 directionWorld,
                             inout RayQueryContext queries,
                             out SurfaceHit outHit)
{
    return TraceClosest(scene, queries, MakeWaveLightRay(endpoint, directionWorld), outHit);
}
/// Next-event weight at the rough vertex `receiver` against the light-vertex strategy of the rough vertex at
/// previousWorld, which reaches this path only when the light ray towards the receiver lands on its triangle. A distant
/// light's light ray starts at the receiver's projection onto its disk.
float ComputeWaveNextEventWeight(SceneContext scene,
                                 SurfaceHit receiver,
                                 float3 receiverNormalWorld,
                                 IncidentLightSample light,
                                 float3 previousWorld,
                                 float previousPdf,
                                 inout RayQueryContext queries)
{
    WaveLightEndpoint endpoint = MakeWaveLightEndpoint(scene, light);
    if (light.HasSample == true && light.HasFiniteEndpoint == false)
        endpoint = MakeWaveDistantEndpoint(scene, light.DirectionWorld, float2(0), true, receiver.PositionWorld);
    if (endpoint.HasEndpoint == false)
        return 1;
    float2 densities = EvaluateWaveLightVertexDensities(endpoint,
                                                        receiver.PositionWorld,
                                                        receiverNormalWorld,
                                                        previousWorld,
                                                        previousPdf);
    if (densities.y <= 0)
        return 1;
    SurfaceHit landing;
    SceneQuery query =
        TraceWaveLightRay(scene,
                          endpoint,
                          endpoint.IsDistant == true ? endpoint.DirectionWorld
                                                     : NormalizeOrZero(receiver.PositionWorld - endpoint.PositionWorld),
                          queries,
                          landing);
    return query == SceneQuery::Surface && landing.TriangleIndex == receiver.TriangleIndex
               ? ComputeWavePowerWeight(densities.x, densities.y)
               : 1;
}
/// WT_BIDIRECTIONAL 2: the camera subpath's multiple-importance state between its rough vertices
/// (ReferenceSubpathWeights in reference_data.h). Sum is the sum G of the squared density ratios of the light
/// strategies that split the path before the last rough vertex; the densities are area densities of a direct link, and
/// BSDF density times the rough end's cosine of a link through glass.
struct WaveSubpathWeights
{
    float3 LastRoughWorld;
    float Sum;
    float LastForwardDensity; ///< The camera's density of the last rough vertex.
    float LastLeaveCosine;    ///< Geometric cosine at the last rough vertex of the direction that left it.
    float LinkPdf;            ///< BSDF density per steradian of that direction.
    bool HasLastRough;
    bool IsLinkDirect; ///< No glass since the last rough vertex.
    bool HasEarlierDirectLink;
};
/// Whether a light strategy splits the path at the current rough vertex, so that wave-aware light points would break
/// the weights (HasCompetingLightSubpaths in reference_path.cpp).
bool HasWaveCompetingLightSubpaths(WaveSubpathWeights weights)
{
    return weights.HasEarlierDirectLink == true || (weights.HasLastRough == true && weights.IsLinkDirect == true);
}
float ComputeWaveSquaredRatio(float numerator, float denominator)
{
    if (numerator > 0 == false || denominator > 0 == false)
        return 0;
    float ratio = numerator / denominator;
    return ratio * ratio;
}
/// The density of a link of BSDF density `pdf` that ends at endWorld with geometric cosine `cosine` there: per unit
/// area for a direct link from startWorld, per steradian times the cosine for a link through glass.
float ComputeWaveLinkDensity(float pdf, float cosine, bool isDirect, float3 startWorld, float3 endWorld)
{
    float density = pdf * cosine;
    if (isDirect == true)
    {
        float3 deltaWorld = endWorld - startWorld;
        float distanceSquared = dot(deltaWorld, deltaWorld);
        density = distanceSquared > 0 ? density / distanceSquared : 0;
    }
    return isfinite(density) == true ? density : 0;
}
/// The camera's density of the rough vertex at vertexWorld given the last rough vertex.
float ComputeWaveCameraForwardDensity(WaveSubpathWeights weights, float3 vertexWorld, float cosine)
{
    if (weights.HasLastRough == false)
        return 0;
    return ComputeWaveLinkDensity(weights.LinkPdf, cosine, weights.IsLinkDirect, weights.LastRoughWorld, vertexWorld);
}
/// The camera's sum G at the rough vertex at vertexWorld, from reversePdf, the BSDF density there of the direction
/// towards the previous rough vertex when the light arrives from the light side.
float ComputeWaveCameraSubpathSumFromPdf(WaveSubpathWeights weights, float reversePdf, float3 vertexWorld)
{
    if (weights.HasLastRough == false)
        return 0;
    float sum = weights.IsLinkDirect == true ? 1 : 0;
    if (weights.Sum > 0)
    {
        float reverseDensity = ComputeWaveLinkDensity(reversePdf,
                                                      weights.LastLeaveCosine,
                                                      weights.IsLinkDirect,
                                                      vertexWorld,
                                                      weights.LastRoughWorld);
        sum += ComputeWaveSquaredRatio(reverseDensity, weights.LastForwardDensity) * weights.Sum;
    }
    return sum;
}
/// The camera's sum G at the rough vertex at vertexWorld when the light side's direction there is lightSideWorld.
float ComputeWaveCameraSubpathSum(WaveSubpathWeights weights,
                                  MaterialSample material,
                                  float3 viewWorld,
                                  float3 lightSideWorld,
                                  float3 vertexWorld,
                                  CoatingRandomContext random)
{
    float reversePdf = 0.0;
    if (weights.HasLastRough == true && weights.Sum > 0)
    {
        float3 value = float3(0.0);
        EvaluateStandardBsdf(material, lightSideWorld, viewWorld, random, value, reversePdf);
    }
    return ComputeWaveCameraSubpathSumFromPdf(weights, reversePdf, vertexWorld);
}
/// Next-event weight at the rough vertex `receiver` against every light strategy that splits the same path, which
/// reaches it only when the light ray from the endpoint lands on its triangle (ComputeSubpathNextEventWeight in
/// reference_path.cpp).
float ComputeWaveSubpathNextEventWeight(SceneContext scene,
                                        SurfaceHit receiver,
                                        float3 receiverNormalWorld,
                                        IncidentLightSample light,
                                        WaveSubpathWeights weights,
                                        float cameraSum,
                                        float cameraForwardDensity,
                                        inout RayQueryContext inoutQueries)
{
    if (cameraSum <= 0)
        return 1;
    WaveLightEndpoint endpoint = MakeWaveLightEndpoint(scene, light);
    if (light.HasSample == true && light.HasFiniteEndpoint == false)
        endpoint = MakeWaveDistantEndpoint(scene, light.DirectionWorld, float2(0), true, receiver.PositionWorld);
    if (endpoint.HasEndpoint == false)
        return 1;
    // cameraSum > 0 needs a rough vertex before the receiver.
    float lightDensity = EvaluateWaveLightVertexDensities(endpoint,
                                                          receiver.PositionWorld,
                                                          receiverNormalWorld,
                                                          weights.LastRoughWorld,
                                                          weights.LinkPdf)
                             .y;
    if (lightDensity <= 0)
        return 1;
    if (cameraForwardDensity <= 0)
        return 0;
    SurfaceHit landing = (SurfaceHit)0;
    SceneQuery query =
        TraceWaveLightRay(scene,
                          endpoint,
                          endpoint.IsDistant == true ? endpoint.DirectionWorld
                                                     : NormalizeOrZero(receiver.PositionWorld - endpoint.PositionWorld),
                          inoutQueries,
                          landing);
    return query == SceneQuery::Surface && landing.TriangleIndex == receiver.TriangleIndex
               ? 1 / (1 + ComputeWaveSquaredRatio(lightDensity, cameraForwardDensity) * cameraSum)
               : 1;
}
/// Weight of emission found through glass after the last rough vertex against the light strategies whose light segment
/// reaches that vertex through the same glass (ComputeRelayedEmissionWeight in reference_path.cpp). `hit` is the
/// emitter, which the camera reached along -viewWorld.
float ComputeWaveRelayedEmissionWeight(SceneContext scene, WaveSubpathWeights weights, SurfaceHit hit, float3 viewWorld)
{
    uint lightIndex = GetSurfaceLightIndex(scene, hit);
    if (weights.HasLastRough == false || weights.Sum <= 0 || lightIndex == SCENE_INVALID_INDEX)
        return 1;
    LightInfo info = GetLightInfo(scene, lightIndex);
    float area = info.IsValid == true && info.Kind == SceneLightKind::Mesh ? GetEmitter(scene, info.EmitterIndex).z : 0;
    if (area <= 0)
        return 1;
    MaterialSample material = GetMaterial(scene, hit.MaterialIndex);
    WaveLightEndpoint endpoint = (WaveLightEndpoint)0;
    endpoint.TriangleIndex = hit.TriangleIndex;
    endpoint.NormalWorld =
        dot(hit.GeometricNormalWorld, viewWorld) < 0 ? -hit.GeometricNormalWorld : hit.GeometricNormalWorld;
    endpoint.IsTwoSided = material.IsEmissionTwoSided;
    float emitterDensity = EvaluateLightSelectionPmf(scene, lightIndex) / area;
    float cameraEndpointDensity = weights.LinkPdf * abs(dot(hit.GeometricNormalWorld, viewWorld));
    float lightVertexDensity = EvaluateWaveLightDirectionPdf(endpoint, viewWorld) * weights.LastLeaveCosine;
    if (weights.LastForwardDensity <= 0 || cameraEndpointDensity <= 0)
        return 0;
    return 1 / (1 + ComputeWaveSquaredRatio(emitterDensity, cameraEndpointDensity) *
                        ComputeWaveSquaredRatio(lightVertexDensity, weights.LastForwardDensity) * weights.Sum);
}
/// A rough vertex u_m of a WT_BIDIRECTIONAL 2 light subpath and the subpath's multiple-importance state before it
/// (ReferenceLightSubpathVertex in reference_path.cpp).
struct WaveLightSubpathVertex
{
    SurfaceHit Hit;
    MaterialSample Material;     ///< With its shading normal on the arrival side.
    float3 GeometricNormalWorld; ///< On the arrival side.
    float3 ArrivalWorld;         ///< Towards the light side, along which the light subpath arrived.
    float3 Throughput;           ///< Estimate of the light arriving along ArrivalWorld.
    float3 LastWorld;            ///< The rough light vertex before it, or the endpoint for u_1.
    float ReverseDensity;        ///< The light subpath's density of this vertex.
    float LastLeaveCosine;
    float LastReverseDensity;
    float LastSum;
    bool IsFirst;
    bool IsRelayed;
    bool IsLinkDirect;
};
/// The light subpath's ratio sum at `vertex` for the camera's BSDF density cameraPdf there (ComputeLightSubpathSum in
/// reference_path.cpp).
float ComputeWaveLightSubpathSum(WaveLightSubpathVertex vertex, float cameraPdf)
{
    if (vertex.IsFirst == true)
        return vertex.IsRelayed == true
                   ? ComputeWaveSquaredRatio(cameraPdf * vertex.LastLeaveCosine, vertex.LastReverseDensity)
                   : 1;
    float forward = ComputeWaveLinkDensity(cameraPdf,
                                           vertex.LastLeaveCosine,
                                           vertex.IsLinkDirect,
                                           vertex.Hit.PositionWorld,
                                           vertex.LastWorld);
    return (vertex.IsLinkDirect == true ? 1 : 0) +
           ComputeWaveSquaredRatio(forward, vertex.LastReverseDensity) * vertex.LastSum;
}
/// The weighted contribution of the rough light vertex `vertex` connected to the rough camera vertex `receiver` by
/// binary visibility, before path throughput and the light segment's optical power (ConnectLightSubpathVertex in
/// reference_path.cpp).
float3 ConnectWaveLightSubpathVertex(SceneContext scene,
                                     RayLaunch launch,
                                     SurfaceHit receiver,
                                     MaterialSample material,
                                     float3 viewWorld,
                                     float3 geometricNormalWorld,
                                     uint depth,
                                     float wavelengthNanometers,
                                     WaveSubpathWeights weights,
                                     float cameraForwardDensity,
                                     WaveLightSubpathVertex vertex,
                                     CoatingRandomContext vertexRandom,
                                     float3 continuationWorld,
                                     inout RayQueryContext inoutQueries,
                                     out float3 outContinuationValue,
                                     out float outContinuationPdf)
{
    float3 connectionDeltaWorld = vertex.Hit.PositionWorld - receiver.PositionWorld;
    float distanceSquared = dot(connectionDeltaWorld, connectionDeltaWorld);
    float connectionDistance = sqrt(distanceSquared);
    bool isConnectable = connectionDistance > 0 && isfinite(connectionDistance) == true;
    float3 connectionWorld = isConnectable == true ? connectionDeltaWorld / connectionDistance : vertex.ArrivalWorld;
    float3 vertexViewWorld = -connectionWorld;
    CoatingRandomContext receiverRandom = MakeWaveMaterialRandom(launch, depth);
    // One evaluation site for the vertex's BSDF values, in a loop that is not unrolled: every inlined
    // EvaluateStandardBsdf adds its whole material model to the kernel, which must stay within the 2 MiB artifact
    // limit. The random contexts are stateless, so the order of the evaluations does not change their values.
    float3 values[WAVE_SUBPATH_EVALUATIONS];
    float pdfs[WAVE_SUBPATH_EVALUATIONS];
    for (uint evaluation = 0; evaluation < WAVE_SUBPATH_EVALUATIONS; ++evaluation)
    {
        bool isReceiver = evaluation == WAVE_SUBPATH_RECEIVER_FORWARD || evaluation == WAVE_SUBPATH_RECEIVER_REVERSE;
        MaterialSample evaluated = vertex.Material;
        CoatingRandomContext random = vertexRandom;
        float3 outgoingWorld = vertexViewWorld;
        float3 incomingWorld = vertex.ArrivalWorld;
        if (isReceiver == true)
        {
            evaluated = material;
            random = receiverRandom;
            outgoingWorld = viewWorld;
            incomingWorld = connectionWorld;
        }
        else if (evaluation == WAVE_SUBPATH_CONTINUATION)
            outgoingWorld = continuationWorld;
        if (evaluation == WAVE_SUBPATH_RECEIVER_REVERSE || evaluation == WAVE_SUBPATH_VERTEX_REVERSE)
        {
            float3 swappedWorld = outgoingWorld;
            outgoingWorld = incomingWorld;
            incomingWorld = swappedWorld;
        }
        float3 value = float3(0.0);
        float pdf = 0.0;
        EvaluateStandardBsdf(evaluated, outgoingWorld, incomingWorld, random, value, pdf);
        values[evaluation] = value;
        pdfs[evaluation] = pdf;
    }
    outContinuationValue = values[WAVE_SUBPATH_CONTINUATION];
    outContinuationPdf = pdfs[WAVE_SUBPATH_CONTINUATION];
    if (isConnectable == false)
        return float3(0);
    float receiverCosine = dot(material.ShadingNormalWorld, connectionWorld);
    float receiverGeometricCosine = dot(geometricNormalWorld, connectionWorld);
    float vertexGeometricCosine = dot(vertex.GeometricNormalWorld, vertexViewWorld);
    float vertexCosine = dot(vertex.Material.ShadingNormalWorld, vertex.ArrivalWorld);
    float arrivalGeometricCosine = dot(vertex.GeometricNormalWorld, vertex.ArrivalWorld);
    if (receiverCosine <= 0 || receiverGeometricCosine <= 0 || vertexGeometricCosine <= 0 || vertexCosine <= 0 ||
        arrivalGeometricCosine <= 0)
        return float3(0);
    float3 receiverValue = values[WAVE_SUBPATH_RECEIVER_FORWARD];
    float receiverPdf = pdfs[WAVE_SUBPATH_RECEIVER_FORWARD];
    float3 vertexValue = values[WAVE_SUBPATH_VERTEX_FORWARD];
    float vertexPdf = pdfs[WAVE_SUBPATH_VERTEX_FORWARD];
    float vertexReversePdf = pdfs[WAVE_SUBPATH_VERTEX_REVERSE];
    float cameraSum =
        ComputeWaveCameraSubpathSumFromPdf(weights, pdfs[WAVE_SUBPATH_RECEIVER_REVERSE], receiver.PositionWorld);
    // A strategy that the receiver's own density cannot sample takes no weight.
    if (vertex.ReverseDensity <= 0 || (cameraSum > 0 && cameraForwardDensity <= 0))
        return float3(0);
    float vertexForward = receiverPdf * vertexGeometricCosine / distanceSquared;
    float receiverReverse = vertexReversePdf * receiverGeometricCosine / distanceSquared;
    float lightSum =
        ComputeWaveSquaredRatio(vertexForward, vertex.ReverseDensity) * ComputeWaveLightSubpathSum(vertex, vertexPdf);
    float cameraTerm = cameraSum > 0 ? ComputeWaveSquaredRatio(receiverReverse, cameraForwardDensity) * cameraSum : 0;
    float scale = receiverCosine * vertexGeometricCosine / distanceSquared * vertexCosine / arrivalGeometricCosine /
                  (1 + lightSum + cameraTerm);
    float3 contribution = ProjectWaveSpectrum(wavelengthNanometers, receiverValue) *
                          ProjectWaveSpectrum(wavelengthNanometers, vertexValue) * vertex.Throughput * scale;
    if (any(contribution > float3(0.0)) == false)
        return float3(0);
    // Binary visibility of the connection between the two rough vertices.
    IncidentLightSample connection = (IncidentLightSample)0;
    connection.TriangleIndex = vertex.Hit.TriangleIndex;
    connection.Barycentric = vertex.Hit.Barycentric;
    connection.DirectionWorld = connectionWorld;
    connection.PositionWorld = vertex.Hit.PositionWorld;
    connection.DistanceWorld = connectionDistance;
    connection.HasFiniteEndpoint = true;
    connection.HasSample = true;
    return TestVisibility(scene, inoutQueries, receiver, connection) == SceneQuery::Miss ? contribution : float3(0);
}
/// WT_BIDIRECTIONAL 2 at the rough camera vertex `receiver` (ConnectLightSubpath in reference_path.cpp): the light
/// subpath from `endpoint` along lightDirectionWorld scatters from rough vertex to rough vertex, through glass between
/// them, until the path has WT_PATH_VERTICES surface vertices, and connects each rough vertex to the receiver. An
/// emissive triangle's light ray may reach the first rough vertex u_1 through glass, whose events the light segment's
/// connection then relays. Returns the weighted sum of the connections before path throughput and optical power, with
/// the light segment's charged, prepared optical chain.
float3 TraceWaveLightSubpath(SceneContext scene,
                             RayLaunch launch,
                             SurfaceHit receiver,
                             MaterialSample material,
                             float3 viewWorld,
                             float3 geometricNormalWorld,
                             uint depth,
                             float wavelengthNanometers,
                             float wavelengthWorld,
                             SceneLightSample sample,
                             WaveLightEndpoint endpoint,
                             float3 lightDirectionWorld,
                             WaveSubpathWeights weights,
                             float cameraForwardDensity,
                             inout RayQueryContext inoutQueries,
                             out WaveConnectionChain outChain,
                             out bool outShouldEvaluateConnection)
{
    outChain = (WaveConnectionChain)0;
    outShouldEvaluateConnection = false;
    bool isEmissiveTriangle = endpoint.TriangleIndex != SCENE_INVALID_INDEX;
    uint vertexBudget = WT_PATH_VERTICES - (depth + 1);
    // The light segment's glass events in the light's order: position and index, and WAVE_LIGHT_GLASS_* flags.
    float4 glassEvents[LUDUS_WAVE_CONNECTION_LEGS - 1];
    uint glassFlags = 0;
    uint glassCount = 0;
    // The camera's throughput of the light segment's glass events.
    float3 glassThroughput = float3(1);
    float3 directionWorld = lightDirectionWorld;
    // The light subpath's BSDF density per steradian of the direction that left its last vertex.
    float linkPdf = endpoint.IsDistant == true ? 0 : EvaluateWaveLightDirectionPdf(endpoint, directionWorld);
    WaveLightSubpathVertex vertex = (WaveLightSubpathVertex)0;
    vertex.LastSum = 1;
    vertex.IsLinkDirect = true;
    vertex.LastWorld = endpoint.PositionWorld;
    vertex.LastLeaveCosine = isEmissiveTriangle == true ? abs(dot(endpoint.NormalWorld, directionWorld)) : 0;
    SurfaceHit previous = (SurfaceHit)0;
    SurfaceHit first = (SurfaceHit)0;
    float3 firstArrivalWorld = float3(0);
    IncidentLightSample firstLight = (IncidentLightSample)0;
    uint roughCount = 0;
    float3 sum = float3(0);
    for (uint index = 0; index < vertexBudget; ++index)
    {
        // The camera finds a relayed light segment only by an emission hit, and the camera traces no continuation from
        // its last vertex: such paths end one surface vertex before next-event estimation's, so a relayed light
        // subpath does too, or it would add paths outside the camera's integral.
        if (glassCount != 0 && index + 1 >= vertexBudget)
            break;
        // One closest-hit site for every vertex: each inlined traversal adds its loop to the kernel.
        Ray ray = (Ray)0;
        if (index == 0)
            ray = MakeWaveLightRay(endpoint, directionWorld);
        else
            ray = SpawnSurfaceRay(previous, directionWorld, WAVE_MAXIMUM_TRACE_DISTANCE_WORLD);
        SurfaceHit hit = (SurfaceHit)0;
        SceneQuery query = TraceClosest(scene, inoutQueries, ray, hit);
        if (query != SceneQuery::Surface)
            break;
        float3 arrivalWorld = -directionWorld;
        MaterialSample vertexMaterial = EvaluateMaterial(scene, hit);
        if (vertexMaterial.IsValid == false)
        {
            FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_SCENE_DATA);
            return float3(0);
        }
        bool isDielectric = IsDielectricMaterial(vertexMaterial);
        // A smooth conductor is a mirror, as on the camera subpath: like glass, it relays and is never a rough vertex.
        bool isSmoothConductor = IsSmoothConductorMaterial(vertexMaterial);
        if (isDielectric == false && dot(vertexMaterial.ShadingNormalWorld, arrivalWorld) < 0)
            vertexMaterial.ShadingNormalWorld = -vertexMaterial.ShadingNormalWorld;
        float3 vertexGeometricNormalWorld =
            dot(hit.GeometricNormalWorld, arrivalWorld) < 0 ? -hit.GeometricNormalWorld : hit.GeometricNormalWorld;
        float arrivalCosine = dot(vertexGeometricNormalWorld, arrivalWorld);
        if (arrivalCosine <= 0)
            break;
        CoatingRandomContext random = MakeWaveMaterialRandom(launch, depth + 1 + index);
        uint dimension = WAVE_LIGHT_SUBPATH_DIMENSION_FIRST +
                         (depth * WAVE_VERTEX_LIMIT + index) * WAVE_LIGHT_SUBPATH_VERTEX_DIMENSIONS;
        StandardBsdfTransportSample scattering = (StandardBsdfTransportSample)0;
        if (isSmoothConductor == true)
            scattering = SampleSmoothConductorTransport(vertexMaterial, arrivalWorld);
        else
            scattering = SampleStandardBsdfTransport(vertexMaterial,
                                                     arrivalWorld,
                                                     float3(SampleUniformFloat01(launch, dimension),
                                                            SampleUniformFloat01(launch, dimension + 1),
                                                            SampleUniformFloat01(launch, dimension + 2)),
                                                     random,
                                                     wavelengthNanometers);
        bool isSampleOnSide =
            scattering.HasSample == true &&
            (dot(vertexGeometricNormalWorld, scattering.DirectionWorld) > 0) != scattering.IsTransmission;
        if (isDielectric == true || isSmoothConductor == true)
        {
            // Glass on the light segment relays only an emissive triangle's light; later glass joins rough vertices.
            if (isSampleOnSide == false || (roughCount == 0 && isEmissiveTriangle == false))
                break;
            // The camera's weight of the event: a mirror's reflectance is reciprocal, and glass's light-side weight
            // inverts the camera's.
            float3 cameraWeight = float3(0);
            if (isSmoothConductor == true)
                cameraWeight = ProjectWaveSpectrum(wavelengthNanometers, scattering.Weight);
            else
                cameraWeight = ProjectWaveSpectrum(wavelengthNanometers, 1 / scattering.Weight);
            if (roughCount == 0)
            {
                // WAVE_LIGHT_SUBPATH_PATH_VERTICES keeps the events within a relay's capacity.
                if (glassCount >= LUDUS_WAVE_CONNECTION_LEGS - 1)
                    break;
                glassThroughput *= cameraWeight;
                // A mirror is a reflecting event with air on both legs, as the camera's relay records it.
                glassEvents[glassCount] =
                    float4(hit.PositionWorld,
                           isSmoothConductor == true ? 1.0 : GetDielectricIndex(vertexMaterial, wavelengthNanometers));
                uint flags = (vertexMaterial.Model == MaterialModel::Dielectric ? WAVE_LIGHT_GLASS_SOLID : 0) |
                             (dot(vertexMaterial.ShadingNormalWorld, arrivalWorld) < 0 ? WAVE_LIGHT_GLASS_INSIDE : 0) |
                             (scattering.IsTransmission == false ? WAVE_LIGHT_GLASS_REFLECTED : 0);
                glassFlags |= flags << (WAVE_LIGHT_GLASS_FLAG_BITS * glassCount);
                glassCount += 1;
            }
            else
            {
                vertex.Throughput *= cameraWeight;
                vertex.IsLinkDirect = false;
            }
            if (all(isfinite(glassThroughput)) == false || all(isfinite(vertex.Throughput)) == false)
            {
                FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
                return float3(0);
            }
            directionWorld = scattering.DirectionWorld;
            previous = hit;
            continue;
        }
        // The rough light vertex u_m.
        roughCount += 1;
        vertex.Hit = hit;
        vertex.Material = vertexMaterial;
        vertex.GeometricNormalWorld = vertexGeometricNormalWorld;
        vertex.ArrivalWorld = arrivalWorld;
        if (roughCount == 1)
        {
            vertex.IsFirst = true;
            vertex.IsRelayed = glassCount != 0;
            first = hit;
            firstArrivalWorld = arrivalWorld;
            if (vertex.IsRelayed == false)
            {
                // The light segment without glass: next-event estimation's proposal at u_1 for the same endpoint.
                vertex.ReverseDensity = EvaluateWaveLightVertexDensities(endpoint,
                                                                         hit.PositionWorld,
                                                                         vertexGeometricNormalWorld,
                                                                         receiver.PositionWorld,
                                                                         0)
                                            .y;
                firstLight = SampleIncidentLight(scene,
                                                 sample.Selection.LightIndex,
                                                 hit,
                                                 launch,
                                                 WAVE_LIGHT_VERTEX_DIMENSION_FIRST + depth * WAVE_RANDOM_VERTEX_STRIDE +
                                                     WAVE_LIGHT_VERTEX_SHAPE_FIRST,
                                                 inoutQueries);
                float probability = sample.Selection.SelectionPmf * firstLight.ConditionalProbability;
                if (firstLight.HasSample == false || probability <= 0 || vertex.ReverseDensity <= 0 ||
                    any(firstLight.IncidentCoefficient > float3(0.0)) == false)
                    break;
                vertex.Throughput = ProjectWaveSpectrum(wavelengthNanometers, firstLight.IncidentCoefficient) *
                                    (arrivalCosine / (probability * vertex.ReverseDensity));
            }
            else
            {
                // Through glass: the emitter's radiance over the light subpath's densities of y0 and its direction.
                LightInfo info = GetLightInfo(scene, sample.Selection.LightIndex);
                float area = info.IsValid == true && info.Kind == SceneLightKind::Mesh
                                 ? GetEmitter(scene, info.EmitterIndex).z
                                 : 0;
                float emitterDensity = area > 0 ? sample.Selection.SelectionPmf / area : 0;
                vertex.ReverseDensity = linkPdf * arrivalCosine;
                vertex.LastReverseDensity = emitterDensity;
                if (emitterDensity <= 0 || vertex.ReverseDensity <= 0)
                    break;
                float3 emission =
                    EvaluateEmission(scene,
                                     GetSurfaceHit(scene, endpoint.TriangleIndex, sample.Incident.Barycentric),
                                     lightDirectionWorld);
                vertex.Throughput = ProjectWaveSpectrum(wavelengthNanometers, emission) * glassThroughput *
                                    (vertex.LastLeaveCosine / (emitterDensity * linkPdf));
            }
        }
        else
        {
            vertex.IsFirst = false;
            vertex.ReverseDensity = ComputeWaveLinkDensity(linkPdf,
                                                           arrivalCosine,
                                                           vertex.IsLinkDirect,
                                                           vertex.LastWorld,
                                                           hit.PositionWorld);
        }
        if (all(isfinite(vertex.Throughput)) == false)
        {
            FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
            return float3(0);
        }
        if (any(vertex.Throughput > float3(0.0)) == false)
            break;
        // The connection also evaluates the camera's BSDF value at u_m of the continuation's direction.
        float3 cameraValue = float3(0.0);
        float cameraPdf = 0.0;
        sum += ConnectWaveLightSubpathVertex(scene,
                                             launch,
                                             receiver,
                                             material,
                                             viewWorld,
                                             geometricNormalWorld,
                                             depth,
                                             wavelengthNanometers,
                                             weights,
                                             cameraForwardDensity,
                                             vertex,
                                             random,
                                             scattering.DirectionWorld,
                                             inoutQueries,
                                             cameraValue,
                                             cameraPdf);
        // Continue from u_m in the light's direction convention: the light arrived along arrivalWorld.
        if (index + 1 >= vertexBudget || isSampleOnSide == false || scattering.IsSpecular == true)
            break;
        float shadingArrival = dot(vertexMaterial.ShadingNormalWorld, arrivalWorld);
        float leaveCosine = abs(dot(vertexGeometricNormalWorld, scattering.DirectionWorld));
        float3 factor = float3(0);
        if (IsCoatedModel(vertexMaterial.Model) == true)
        {
            // The layered sample's weight in the light's convention, turned into the camera's by reciprocity.
            float shadingLeave = dot(vertexMaterial.ShadingNormalWorld, scattering.DirectionWorld);
            if (shadingLeave > 0)
                factor = ProjectWaveSpectrum(wavelengthNanometers, scattering.Weight) *
                         (shadingArrival * leaveCosine / (shadingLeave * arrivalCosine));
        }
        else if (scattering.Pdf > 0)
            factor = ProjectWaveSpectrum(wavelengthNanometers, cameraValue) *
                     (shadingArrival * leaveCosine / (arrivalCosine * scattering.Pdf));
        float3 nextThroughput = vertex.Throughput * factor;
        if (all(isfinite(nextThroughput)) == false)
        {
            FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
            return float3(0);
        }
        if (any(nextThroughput > float3(0.0)) == false || scattering.Pdf > 0 == false)
            break;
        vertex.LastSum = ComputeWaveLightSubpathSum(vertex, cameraPdf);
        vertex.LastReverseDensity = vertex.ReverseDensity;
        vertex.LastWorld = hit.PositionWorld;
        vertex.LastLeaveCosine = leaveCosine;
        vertex.IsLinkDirect = true;
        vertex.Throughput = nextThroughput;
        linkPdf = scattering.Pdf;
        directionWorld = scattering.DirectionWorld;
        previous = hit;
    }
    if (any(sum > float3(0.0)) == false)
        return float3(0);
    // The light segment's optical connection, shared by every vertex of the subpath.
    if (glassCount == 0)
        outShouldEvaluateConnection = TryPrepareOpticalVisibility(
            scene,
            launch,
            first,
            firstLight,
            GetDistantCoherenceWidth(scene, sample.Selection.LightIndex),
            WAVE_COHERENCE_DIMENSION_FIRST + depth * WAVE_COHERENCE_VERTEX_STRIDE + WAVE_COHERENCE_LIGHT_VERTEX,
            wavelengthWorld,
            inoutQueries,
            outChain);
    else
    {
        // Replay the light segment's glass events in the camera's order, as the camera's relay records them.
        WaveRelay relay = BeginWaveRelay(SpawnSurfaceRay(first, firstArrivalWorld, 0).OriginWorld);
        for (uint glassEvent = glassCount; glassEvent > 0; --glassEvent)
        {
            float4 glass = glassEvents[glassEvent - 1];
            uint flags = glassFlags >> (WAVE_LIGHT_GLASS_FLAG_BITS * (glassEvent - 1));
            bool isLightInside = (flags & WAVE_LIGHT_GLASS_INSIDE) != 0;
            bool isReflected = (flags & WAVE_LIGHT_GLASS_REFLECTED) != 0;
            AppendWaveRelayEvent(relay,
                                 (flags & WAVE_LIGHT_GLASS_SOLID) != 0,
                                 glass.w,
                                 isReflected == true ? isLightInside : isLightInside == false,
                                 isReflected,
                                 glass.xyz);
        }
        outShouldEvaluateConnection = TryPrepareRelayedVisibility(
            scene,
            launch,
            WAVE_COHERENCE_DIMENSION_FIRST + depth * WAVE_COHERENCE_VERTEX_STRIDE + WAVE_COHERENCE_LIGHT_VERTEX,
            relay,
            OffsetPositionWorld(endpoint.PositionWorld, endpoint.TriangleIndex, lightDirectionWorld),
            false,
            wavelengthWorld,
            inoutQueries,
            outChain);
    }
    return sum;
}
/// The light-vertex strategy at the rough vertex `receiver` (material with its viewer-side shading normal): a light
/// subpath y0 -> y1 connects its rough vertex y1 to the receiver by binary visibility, with next-event estimation's
/// light connection at y1. A directional light or the environment starts y0 on its disk across the direction that
/// SampleLight drew, which next-event estimation at y1 draws from the same dimensions. Returns the spectral
/// contribution before path throughput and optical power, with its charged, prepared optical chain.
/// Keep light-vertex preparation out of the Metal kernel body to reduce peak pipeline compiler memory. Separate
/// query input and output keep Slang from inlining this call and carry all query charges back to the caller.
[noinline] float3 PrepareWaveLightVertex(SceneContext scene,
                                         RayLaunch launch,
                                         SurfaceHit receiver,
                                         MaterialSample material,
                                         float3 viewWorld,
                                         float3 geometricNormalWorld,
                                         uint depth,
                                         float wavelengthNanometers,
                                         float wavelengthWorld,
                                         WavePolarization polarization,
                                         WaveSubpathWeights weights,
                                         float cameraForwardDensity,
                                         RayQueryContext queries,
                                         out RayQueryContext outQueries,
                                         out WaveConnectionChain outChain,
                                         out bool outShouldEvaluateConnection)
{
    outQueries = queries;
    outChain = (WaveConnectionChain)0;
    outShouldEvaluateConnection = false;
    uint dimension = WAVE_LIGHT_VERTEX_DIMENSION_FIRST + depth * WAVE_RANDOM_VERTEX_STRIDE;
    SceneLightSample sample = SampleLight(scene,
                                          receiver,
                                          launch,
                                          dimension,
                                          dimension + WAVE_LIGHT_VERTEX_SHAPE_FIRST,
                                          LightSelectionPolicy::Uniform,
                                          outQueries);
    if (sample.Selection.HasSample == false)
        return float3(0);
    WaveLightEndpoint endpoint = MakeWaveLightEndpoint(scene, sample.Incident);
    // Cosine-weighted about the emitting side of a mesh light, uniform over the sphere for an analytic light; a distant
    // light's disk point.
    float first = SampleUniformFloat01(launch, dimension + WAVE_LIGHT_VERTEX_DIRECTION_FIRST);
    float second = SampleUniformFloat01(launch, dimension + WAVE_LIGHT_VERTEX_DIRECTION_FIRST + 1);
    if (sample.Incident.HasSample == true && sample.Incident.HasFiniteEndpoint == false &&
        any(sample.Incident.IncidentCoefficient > 0) == true)
        endpoint =
            MakeWaveDistantEndpoint(scene, sample.Incident.DirectionWorld, float2(first, second), false, float3(0));
    if (endpoint.HasEndpoint == false)
        return float3(0);
    float3 axisWorld = float3(0, 0, 1);
    float axial = 1 - 2 * first;
    if (endpoint.TriangleIndex != SCENE_INVALID_INDEX)
    {
        bool isBackSide =
            endpoint.IsTwoSided == true && SampleUniformFloat01(launch, dimension + WAVE_LIGHT_VERTEX_SIDE) < 0.5;
        axisWorld = isBackSide == true ? -endpoint.NormalWorld : endpoint.NormalWorld;
        axial = sqrt(max(0, 1 - first));
    }
    float radial = sqrt(max(0, 1 - axial * axial));
    float angle = 2 * PI * second;
    float3 tangentWorld = NormalizeOrZero(
        cross(abs(axisWorld.z) < WAVE_FRAME_POLE_COSINE ? float3(0, 0, 1) : float3(0, 1, 0), axisWorld));
    float3 bitangentWorld = cross(axisWorld, tangentWorld);
    float3 lightDirectionWorld = endpoint.IsDistant == true
                                     ? endpoint.DirectionWorld
                                     : NormalizeOrZero(tangentWorld * (radial * cos(angle)) +
                                                       bitangentWorld * (radial * sin(angle)) + axisWorld * axial);
    // WT_BIDIRECTIONAL 2 continues the light subpath past its first rough vertex inside this out-of-line call.
    if (WT_BIDIRECTIONAL == WAVE_LIGHT_SUBPATHS)
        return TraceWaveLightSubpath(scene,
                                     launch,
                                     receiver,
                                     material,
                                     viewWorld,
                                     geometricNormalWorld,
                                     depth,
                                     wavelengthNanometers,
                                     wavelengthWorld,
                                     sample,
                                     endpoint,
                                     lightDirectionWorld,
                                     weights,
                                     cameraForwardDensity,
                                     outQueries,
                                     outChain,
                                     outShouldEvaluateConnection);
    SurfaceHit vertex;
    if (TraceWaveLightRay(scene, endpoint, lightDirectionWorld, outQueries, vertex) != SceneQuery::Surface)
        return float3(0);
    float3 connectionDeltaWorld = vertex.PositionWorld - receiver.PositionWorld;
    float connectionDistance = length(connectionDeltaWorld);
    if (connectionDistance <= 0 || isfinite(connectionDistance) == false)
        return float3(0);
    float3 connectionWorld = connectionDeltaWorld / connectionDistance;
    float receiverCosine = dot(material.ShadingNormalWorld, connectionWorld);
    if (receiverCosine <= 0 || dot(geometricNormalWorld, connectionWorld) <= 0)
        return float3(0);
    // The light vertex y1, viewed from the receiver, with the normals that a camera path arriving there would use.
    float3 vertexViewWorld = -connectionWorld;
    MaterialSample vertexMaterial = EvaluateMaterial(scene, vertex);
    if (vertexMaterial.IsValid == false)
    {
        FailSceneQuery(outQueries, LUDUS_SCENE_FAILURE_SCENE_DATA);
        return float3(0);
    }
    // Coherent relays through glass and smooth conductors stay with the camera strategies.
    if (IsDielectricMaterial(vertexMaterial) == true || IsSmoothConductorMaterial(vertexMaterial) == true)
        return float3(0);
    if (dot(vertexMaterial.ShadingNormalWorld, vertexViewWorld) < 0)
        vertexMaterial.ShadingNormalWorld = -vertexMaterial.ShadingNormalWorld;
    float3 vertexGeometricNormalWorld = dot(vertex.GeometricNormalWorld, vertexViewWorld) < 0
                                            ? -vertex.GeometricNormalWorld
                                            : vertex.GeometricNormalWorld;
    // Next-event estimation's proposal at y1 for the same light and shape dimensions, hence the same endpoint or, for a
    // distant light, the same direction.
    IncidentLightSample light = SampleIncidentLight(scene,
                                                    sample.Selection.LightIndex,
                                                    vertex,
                                                    launch,
                                                    dimension + WAVE_LIGHT_VERTEX_SHAPE_FIRST,
                                                    outQueries);
    float probability = sample.Selection.SelectionPmf * light.ConditionalProbability;
    float vertexCosine = dot(vertexMaterial.ShadingNormalWorld, light.DirectionWorld);
    if (light.HasSample == false || probability <= 0 || vertexCosine <= 0 ||
        dot(vertexGeometricNormalWorld, light.DirectionWorld) <= 0 || any(light.IncidentCoefficient > 0) == false)
        return float3(0);
    float3 receiverValue;
    float receiverPdf;
    EvaluateStandardBsdf(material,
                         viewWorld,
                         connectionWorld,
                         MakeWaveMaterialRandom(launch, depth),
                         receiverValue,
                         receiverPdf);
    float3 vertexValue;
    float vertexPdf;
    EvaluateStandardBsdf(vertexMaterial,
                         vertexViewWorld,
                         light.DirectionWorld,
                         MakeWaveMaterialRandom(launch, depth + 1),
                         vertexValue,
                         vertexPdf);
    float2 densities = EvaluateWaveLightVertexDensities(endpoint,
                                                        vertex.PositionWorld,
                                                        vertexGeometricNormalWorld,
                                                        receiver.PositionWorld,
                                                        receiverPdf);
    if (densities.y <= 0)
        return float3(0);
    // Next-event estimate at y1 times the receiver's area-measure factor x -> y1, over the light ray's density at y1.
    float scale = receiverCosine * abs(dot(vertexGeometricNormalWorld, connectionWorld)) /
                  (connectionDistance * connectionDistance) * vertexCosine / probability / densities.y *
                  ComputeWavePowerWeight(densities.y, densities.x);
    if (WT_POLARIZATION == WAVE_POLARIZATION)
    {
        // The light reaches y1 along light.DirectionWorld's reverse and the receiver along connectionWorld's.
        ScatterStandardBsdfSpectralPolarization(polarization,
                                                material,
                                                viewWorld,
                                                connectionWorld,
                                                receiverValue,
                                                wavelengthNanometers);
        ScatterStandardBsdfSpectralPolarization(polarization,
                                                vertexMaterial,
                                                vertexViewWorld,
                                                light.DirectionWorld,
                                                vertexValue,
                                                wavelengthNanometers);
        scale *= MeasureWaveEmission(polarization);
    }
    float3 contribution = ProjectWaveSpectrum(wavelengthNanometers, receiverValue) *
                          ProjectWaveSpectrum(wavelengthNanometers, vertexValue) *
                          ProjectWaveSpectrum(wavelengthNanometers, light.IncidentCoefficient) * scale;
    if (any(contribution > 0) == false)
        return float3(0);
    // Binary visibility of the connection between the two rough vertices.
    IncidentLightSample connection = (IncidentLightSample)0;
    connection.TriangleIndex = vertex.TriangleIndex;
    connection.Barycentric = vertex.Barycentric;
    connection.DirectionWorld = connectionWorld;
    connection.PositionWorld = vertex.PositionWorld;
    connection.DistanceWorld = connectionDistance;
    connection.HasFiniteEndpoint = true;
    connection.HasSample = true;
    if (TestVisibility(scene, outQueries, receiver, connection) != SceneQuery::Miss)
        return float3(0);
    outShouldEvaluateConnection = TryPrepareOpticalVisibility(
        scene,
        launch,
        vertex,
        light,
        GetDistantCoherenceWidth(scene, sample.Selection.LightIndex),
        WAVE_COHERENCE_DIMENSION_FIRST + depth * WAVE_COHERENCE_VERTEX_STRIDE + WAVE_COHERENCE_LIGHT_VERTEX,
        wavelengthWorld,
        outQueries,
        outChain);
    return contribution;
}
enum WaveSurfaceOutput : uint
{
    Optical,
    Geometric,
    Transmission,
};
float3 TraceOpticalSurfacePath(RWStructuredBuffer<uint4> inputWords,
                               SceneContext scene,
                               RayLaunch launch,
                               inout RayQueryContext queries,
                               WaveSurfaceOutput output,
                               float wavelengthNanometers)
{
    if (RequireSceneBsdf(scene, SceneBsdfRequirement::Transport, queries) == false)
        return float3(0);
    SurfaceHit hit;
    const SceneQuery recordStatus = LoadPrimaryHitSurface(inputWords, scene, launch, queries, hit);
    if (recordStatus == SceneQuery::Failure)
        return float3(0);
    Ray ray = hit.IncomingRay;
    float wavelengthWorld = GetOpticalWavelengthWorld(wavelengthNanometers);
    if (recordStatus == SceneQuery::Miss)
        return output == WaveSurfaceOutput::Transmission
                   ? float3(0)
                   : ResolveWaveSpectrum(
                         wavelengthNanometers,
                         ProjectWaveSpectrum(wavelengthNanometers, EvaluateEnvironment(scene, ray.DirectionWorld)) *
                             MeasureWaveEmission(
                                 MakeWaveCameraPolarization(launch, -ray.DirectionWorld, wavelengthWorld)));
    if (WT_PATH_VERTICES == 0 || WT_PATH_VERTICES > WAVE_VERTEX_LIMIT)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_SURFACE_BUDGET);
        return float3(0);
    }
    // Every strategy must be able to run, so that the weights of the others stay exact. Only the optical output
    // traces light vertices: the Geometric output estimates its integral by camera subpaths, which also keeps the
    // light-vertex code out of the ShadeGeometric kernel.
    bool isBidirectional = WT_BIDIRECTIONAL != 0 && output == WaveSurfaceOutput::Optical;
    // WT_BIDIRECTIONAL 2: light subpaths of several rough vertices, for scalar transport.
    bool isLightSubpaths = WT_BIDIRECTIONAL == WAVE_LIGHT_SUBPATHS && output == WaveSurfaceOutput::Optical;
    if (isLightSubpaths == true && WT_POLARIZATION == WAVE_POLARIZATION)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_WAVE_OPERATOR_SETTINGS);
        return float3(0);
    }
    if (isLightSubpaths == true && WT_PATH_VERTICES > WAVE_LIGHT_SUBPATH_PATH_VERTICES)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
        return float3(0);
    }
    // Only the optical output redraws its light point; the others keep the classical proposal.
    bool isWaveSampling = WT_WAVE_SAMPLING == WAVE_SAMPLING && output == WaveSurfaceOutput::Optical;
    if (isBidirectional == true && isLightSubpaths == false &&
        WAVE_BIDIRECTIONAL_VISIBILITY_QUERIES_PER_VERTEX * WT_PATH_VERTICES - WAVE_LIGHT_VERTEX_QUERIES >
            queries.MaximumVisibilityQueries)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
        return float3(0);
    }
    WavePolarization polarization = MakeWaveCameraPolarization(launch, -ray.DirectionWorld, wavelengthWorld);
    float3 radiance =
        output == WaveSurfaceOutput::Transmission
            ? float3(0)
            : ProjectWaveSpectrum(wavelengthNanometers, EvaluateEmission(scene, hit, -ray.DirectionWorld)) *
                  MeasureWaveEmission(polarization);
    float3 throughput = float3(1);
    WaveRelay relay = BeginWaveRelay(ray.OriginWorld);
    // The rough vertex before this one and its BSDF density for the direction that reached this one, for the
    // light-vertex weights; none after the camera or a glass event.
    bool hasRoughPrevious = false;
    float3 previousWorld = float3(0);
    float previousPdf = 0;
    // WT_BIDIRECTIONAL 2: the camera subpath's multiple-importance state.
    WaveSubpathWeights weights = (WaveSubpathWeights)0;
    uint connectionStageCount =
        isBidirectional == true ? WAVE_BIDIRECTIONAL_CONNECTION_STAGES : WAVE_CAMERA_CONNECTION_STAGES;
    // WT_WAVE_SAMPLING 1 records the wave-aware model's terms in a stage before next-event estimation.
    uint modelStageCount = isWaveSampling == true ? 1 : 0;
    for (uint depth = 0; depth < WT_PATH_VERTICES; ++depth)
    {
        float3 viewWorld = -ray.DirectionWorld;
        MaterialSample material = EvaluateMaterial(scene, hit);
        if (material.IsValid == false)
        {
            FailSceneQuery(queries, LUDUS_SCENE_FAILURE_SCENE_DATA);
            return float3(0);
        }
        float3 shadingNormalWorld = dot(material.ShadingNormalWorld, viewWorld) < 0 ? -material.ShadingNormalWorld
                                                                                    : material.ShadingNormalWorld;
        bool isDielectric = IsDielectricMaterial(material);
        if (isDielectric == false)
            material.ShadingNormalWorld = shadingNormalWorld;
        // A smooth conductor is a mirror here, as in optical reference captures: optical connections cannot reach a
        // light through its near-delta GGX lobe. Glass and mirrors skip light samples and relay coherently.
        bool isSmoothConductor = IsSmoothConductorMaterial(material);
        bool isSpecular = isDielectric == true || isSmoothConductor == true;
        float3 geometricNormalWorld =
            dot(hit.GeometricNormalWorld, viewWorld) < 0 ? -hit.GeometricNormalWorld : hit.GeometricNormalWorld;
        uint dimension = SHADE_RANDOM_DIMENSION_FIRST + depth * WAVE_RANDOM_VERTEX_STRIDE;
        bool shouldEndPath = false;
        // The model stage's light sample, which next-event estimation then uses, and its wave-aware model. The model
        // samples only where no light-vertex strategy competes with next-event estimation, so its weights stay exact.
        SceneLightSample waveLight = (SceneLightSample)0;
        WaveSamplingModel waveModel = MakeClassicalWaveSamplingModel();
        bool shouldSampleWaveLight =
            isWaveSampling == true && isSpecular == false &&
            (isBidirectional == false || (isLightSubpaths == true && HasWaveCompetingLightSubpaths(weights) == false) ||
             (isLightSubpaths == false && hasRoughPrevious == false));
        // The camera's density of this rough vertex given the rough vertex before it.
        float cameraForwardDensity =
            isLightSubpaths == true && isSpecular == false
                ? ComputeWaveCameraForwardDensity(weights, hit.PositionWorld, abs(dot(geometricNormalWorld, viewWorld)))
                : 0;
        // Keep one solver call site: separate branches can duplicate the complete solver and its live workspace
        // in native kernels. Preserve next-event, light-vertex and continuation order, including sample addresses
        // and query charging. Do not unroll these stages back into separate solver calls.
        [loop] for (uint stage = 0; stage < modelStageCount + connectionStageCount; ++stage)
        {
            // Test isWaveSampling first, so that the stage folds away without WT_WAVE_SAMPLING 1.
            bool isModelStage = isWaveSampling == true && stage == 0;
            uint phase = isModelStage == true ? 0 : stage - modelStageCount;
            bool shouldAccumulate = false;
            bool shouldEvaluateConnection = false;
            WaveConnectionChain chain = (WaveConnectionChain)0;
            IncidentLightSample light = (IncidentLightSample)0;
            float3 contribution = float3(0);
            float probability = 1;
            float cosine = 0;
            float transmission = 0;
            if (isModelStage == true)
            {
                waveLight = SampleLight(scene,
                                        hit,
                                        launch,
                                        dimension,
                                        dimension + WAVE_LIGHT_SHAPE_FIRST,
                                        LightSelectionPolicy::Uniform,
                                        queries);
                if (shouldSampleWaveLight == true && waveLight.Selection.HasSample == true)
                    shouldEvaluateConnection = TryMakeWaveSamplingConnection(scene, hit, waveLight.Incident, chain);
            }
            else if (phase == 0)
            {
                SceneLightSample sample = waveLight;
                if (isWaveSampling == false)
                    sample = SampleLight(scene,
                                         hit,
                                         launch,
                                         dimension,
                                         dimension + WAVE_LIGHT_SHAPE_FIRST,
                                         LightSelectionPolicy::Uniform,
                                         queries);
                float densityRatio = 1;
                if (isWaveSampling == true && IsWaveSamplingRejecting(waveModel) == true)
                {
                    // Redraw the point within the selected triangle (wave_sampling.slang); its density is the
                    // classical one times the ratio.
                    float draws[WAVE_SAMPLING_DIMENSIONS];
                    uint first = WAVE_SAMPLING_DIMENSION_FIRST + depth * WAVE_SAMPLING_DIMENSIONS;
                    for (uint index = 0; index < WAVE_SAMPLING_DIMENSIONS; ++index)
                        draws[index] = SampleUniformFloat01(launch, first + index);
                    float2 barycentric = SampleWaveSamplingBarycentric(waveModel, sample.Incident.Barycentric, draws);
                    densityRatio = EvaluateWaveSamplingDensityRatio(waveModel, barycentric);
                    sample.Incident = EvaluateMeshIncidentLight(scene,
                                                                sample.Selection.LightIndex,
                                                                sample.Incident.TriangleIndex,
                                                                barycentric,
                                                                hit.PositionWorld);
                }
                if (sample.Selection.HasSample == true)
                {
                    light = sample.Incident;
                    probability = sample.Selection.SelectionPmf * light.ConditionalProbability * densityRatio;
                    cosine = dot(shadingNormalWorld, light.DirectionWorld);
                    if (isSpecular == false && light.HasSample == true && probability > 0 && cosine > 0 &&
                        dot(geometricNormalWorld, light.DirectionWorld) > 0 &&
                        any(light.IncidentCoefficient > 0) == true)
                    {
                        float3 value;
                        float pdf;
                        EvaluateStandardBsdf(material,
                                             viewWorld,
                                             light.DirectionWorld,
                                             MakeWaveMaterialRandom(launch, depth),
                                             value,
                                             pdf);
                        contribution = throughput * ProjectWaveSpectrum(wavelengthNanometers, value) *
                                       ProjectWaveSpectrum(wavelengthNanometers, light.IncidentCoefficient);
                        if (WT_POLARIZATION == WAVE_POLARIZATION)
                        {
                            WavePolarization lit = polarization;
                            ScatterStandardBsdfSpectralPolarization(lit,
                                                                    material,
                                                                    viewWorld,
                                                                    light.DirectionWorld,
                                                                    value,
                                                                    wavelengthNanometers);
                            contribution *= MeasureWaveEmission(lit);
                        }
                        shouldAccumulate = true;
                        if (output == WaveSurfaceOutput::Geometric)
                            transmission = TestVisibility(scene, queries, hit, light) == SceneQuery::Miss ? 1 : 0;
                        else
                            shouldEvaluateConnection = TryPrepareOpticalVisibility(
                                scene,
                                launch,
                                hit,
                                light,
                                GetDistantCoherenceWidth(scene, sample.Selection.LightIndex),
                                WAVE_COHERENCE_DIMENSION_FIRST + depth * WAVE_COHERENCE_VERTEX_STRIDE +
                                    WAVE_COHERENCE_NEXT_EVENT,
                                wavelengthWorld,
                                queries,
                                chain);
                    }
                }
            }
            else
            {
                if (output == WaveSurfaceOutput::Transmission || depth + 1 == WT_PATH_VERTICES)
                {
                    shouldEndPath = true;
                    break;
                }
                if (isBidirectional == true && phase == WAVE_LIGHT_VERTEX_CONNECTION_STAGE)
                {
                    if (isSpecular == false)
                    {
                        RayQueryContext lightVertexQueries;
                        contribution = PrepareWaveLightVertex(scene,
                                                              launch,
                                                              hit,
                                                              material,
                                                              viewWorld,
                                                              geometricNormalWorld,
                                                              depth,
                                                              wavelengthNanometers,
                                                              wavelengthWorld,
                                                              polarization,
                                                              weights,
                                                              cameraForwardDensity,
                                                              queries,
                                                              lightVertexQueries,
                                                              chain,
                                                              shouldEvaluateConnection);
                        queries = lightVertexQueries;
                        shouldAccumulate = true;
                    }
                }
                else
                {
                    float3 samples = float3(SampleUniformFloat01(launch, dimension + WAVE_CONTINUATION_FIRST),
                                            SampleUniformFloat01(launch, dimension + WAVE_CONTINUATION_FIRST + 1),
                                            SampleUniformFloat01(launch, dimension + WAVE_CONTINUATION_FIRST + 2));
                    StandardBsdfTransportSample continuation = (StandardBsdfTransportSample)0;
                    if (isSmoothConductor == true)
                        continuation = SampleSmoothConductorTransport(material, viewWorld);
                    else
                        continuation = SampleStandardBsdfTransport(material,
                                                                   viewWorld,
                                                                   samples,
                                                                   MakeWaveMaterialRandom(launch, depth),
                                                                   wavelengthNanometers);
                    bool isContinuationAbove = dot(geometricNormalWorld, continuation.DirectionWorld) > 0;
                    if (continuation.HasSample == false || isContinuationAbove == continuation.IsTransmission)
                    {
                        shouldEndPath = true;
                        break;
                    }
                    throughput *= ProjectWaveSpectrum(wavelengthNanometers, continuation.Weight);
                    if (WT_POLARIZATION == WAVE_POLARIZATION)
                    {
                        if (isSmoothConductor == true)
                            ScatterSmoothConductorPolarization(polarization,
                                                               material,
                                                               viewWorld,
                                                               continuation.DirectionWorld,
                                                               wavelengthNanometers);
                        else if (continuation.IsSpecular == true)
                            ScatterDielectricPolarization(polarization,
                                                          material,
                                                          viewWorld,
                                                          continuation.DirectionWorld,
                                                          wavelengthNanometers);
                        else
                            // The value f = Weight pdf / |cos|: the proposal's density is exact for the uncoated
                            // models, and coated events depolarize whatever the value.
                            ScatterStandardBsdfSpectralPolarization(
                                polarization,
                                material,
                                viewWorld,
                                continuation.DirectionWorld,
                                continuation.Weight * (continuation.Pdf / max(abs(dot(material.ShadingNormalWorld,
                                                                                      continuation.DirectionWorld)),
                                                                              WAVE_MINIMUM_CONTINUATION_COSINE)),
                                wavelengthNanometers);
                    }
                    if (isLightSubpaths == true && continuation.IsSpecular == true)
                        weights.IsLinkDirect = false;
                    else if (isLightSubpaths == true)
                    {
                        float subpathSum = ComputeWaveCameraSubpathSum(weights,
                                                                       material,
                                                                       viewWorld,
                                                                       continuation.DirectionWorld,
                                                                       hit.PositionWorld,
                                                                       MakeWaveMaterialRandom(launch, depth));
                        weights.HasEarlierDirectLink = HasWaveCompetingLightSubpaths(weights);
                        weights.Sum = subpathSum;
                        weights.LastRoughWorld = hit.PositionWorld;
                        weights.LastForwardDensity = cameraForwardDensity;
                        weights.LastLeaveCosine = abs(dot(geometricNormalWorld, continuation.DirectionWorld));
                        weights.LinkPdf = continuation.Pdf;
                        weights.HasLastRough = true;
                        weights.IsLinkDirect = true;
                    }
                    hasRoughPrevious = continuation.IsSpecular == false;
                    previousWorld = hit.PositionWorld;
                    previousPdf = continuation.Pdf;
                    ray = SpawnSurfaceRay(hit, continuation.DirectionWorld, WAVE_MAXIMUM_TRACE_DISTANCE_WORLD);
                    // A smooth conductor is a reflecting surface event, like a thin pane's reflection: both legs lie
                    // outside.
                    if (continuation.IsSpecular == true)
                        AppendWaveRelayEvent(
                            relay,
                            material.Model == MaterialModel::Dielectric,
                            isSmoothConductor == true ? 1.0 : GetDielectricIndex(material, wavelengthNanometers),
                            dot(material.ShadingNormalWorld, viewWorld) < 0,
                            continuation.IsTransmission == false,
                            hit.PositionWorld);
                    else
                        relay = BeginWaveRelay(ray.OriginWorld);
                    SceneQuery query = TraceClosest(scene, queries, ray, hit);
                    bool isEnvironment = query == SceneQuery::Miss;
                    if (continuation.IsSpecular == true && (isEnvironment == true || query == SceneQuery::Surface))
                    {
                        float3 emission;
                        float3 sourceWorld;
                        if (isEnvironment == true)
                        {
                            emission = EvaluateEnvironment(scene, ray.DirectionWorld);
                            sourceWorld = ray.DirectionWorld;
                        }
                        else
                        {
                            emission = EvaluateEmission(scene, hit, -ray.DirectionWorld);
                            sourceWorld =
                                OffsetPositionWorld(hit.PositionWorld, hit.TriangleIndex, -ray.DirectionWorld);
                        }
                        emission = ProjectWaveSpectrum(wavelengthNanometers, emission);
                        if (any(emission > 0) == true)
                        {
                            shouldAccumulate = true;
                            contribution = throughput * emission * MeasureWaveEmission(polarization);
                            if (isLightSubpaths == true && isEnvironment == false)
                                contribution *=
                                    ComputeWaveRelayedEmissionWeight(scene, weights, hit, -ray.DirectionWorld);
                            if (output == WaveSurfaceOutput::Geometric)
                                transmission = 1;
                            else
                                shouldEvaluateConnection = TryPrepareRelayedVisibility(
                                    scene,
                                    launch,
                                    WAVE_COHERENCE_DIMENSION_FIRST + depth * WAVE_COHERENCE_VERTEX_STRIDE +
                                        WAVE_COHERENCE_RELAY,
                                    relay,
                                    sourceWorld,
                                    isEnvironment,
                                    wavelengthWorld,
                                    queries,
                                    chain);
                        }
                    }
                    shouldEndPath = query != SceneQuery::Surface;
                }
            }
            if (shouldEvaluateConnection == true)
            {
                float2 field = float2(0);
                WaveSamplingTerms terms = BeginWaveSamplingTerms();
                WaveQuery status = EvaluateTemplateWaveChain(scene, chain, wavelengthWorld, isModelStage, terms, field);
                // The model stage keeps the classical proposal when its terms fail; next-event estimation then
                // reports its own connection.
                if (isModelStage == true)
                {
                    if (status == WaveQuery::Ready)
                        waveModel = MakeWaveTriangleSamplingModel(scene,
                                                                  waveLight.Incident.TriangleIndex,
                                                                  terms,
                                                                  wavelengthWorld);
                }
                else if (status != WaveQuery::Ready)
                    FailWaveConnection(queries, status);
                else
                    transmission = dot(field, field);
            }
            if (shouldAccumulate == true)
            {
                if (phase == 0)
                {
                    if (output == WaveSurfaceOutput::Transmission)
                        return float3(transmission);
                    float weight = 1;
                    if (isLightSubpaths == true)
                        weight = ComputeWaveSubpathNextEventWeight(
                            scene,
                            hit,
                            geometricNormalWorld,
                            light,
                            weights,
                            ComputeWaveCameraSubpathSum(weights,
                                                        material,
                                                        viewWorld,
                                                        light.DirectionWorld,
                                                        hit.PositionWorld,
                                                        MakeWaveMaterialRandom(launch, depth)),
                            cameraForwardDensity,
                            queries);
                    else if (isBidirectional == true && hasRoughPrevious == true)
                        weight = ComputeWaveNextEventWeight(scene,
                                                            hit,
                                                            geometricNormalWorld,
                                                            light,
                                                            previousWorld,
                                                            previousPdf,
                                                            queries);
                    radiance += contribution * (cosine * transmission * weight / probability);
                }
                else if (isBidirectional == true && phase == WAVE_LIGHT_VERTEX_CONNECTION_STAGE)
                    radiance += throughput * (contribution * transmission);
                else
                    radiance += contribution * transmission;
            }
        }
        if (shouldEndPath == true)
            break;
    }
    radiance = ResolveWaveSpectrum(wavelengthNanometers, radiance);
    if (all(isfinite(radiance)) == false || any(radiance < 0) == true)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
        return float3(0);
    }
    return radiance;
}
float3 ShadeWave(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, ShadeWaveResources resources)
{
    return TraceOpticalSurfacePath(resources.Hits.Words,
                                   scene,
                                   launch,
                                   queries,
                                   WaveSurfaceOutput::Optical,
                                   SampleWaveWavelengthNanometers(launch));
}
float3
ShadeGeometric(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, ShadeGeometricResources resources)
{
    return TraceOpticalSurfacePath(resources.Hits.Words,
                                   scene,
                                   launch,
                                   queries,
                                   WaveSurfaceOutput::Geometric,
                                   SampleWaveWavelengthNanometers(launch));
}
float3 MeasureTransmission(SceneContext scene,
                           RayLaunch launch,
                           inout RayQueryContext queries,
                           MeasureTransmissionResources resources)
{
    return TraceOpticalSurfacePath(resources.Hits.Words,
                                   scene,
                                   launch,
                                   queries,
                                   WaveSurfaceOutput::Transmission,
                                   SampleWaveWavelengthNanometers(launch));
}

/// RGB control using the same camera, geometry, light sampling and surface evaluation as the single-wavelength path.
float3 ShadeGeometricRgb(SceneContext scene,
                         RayLaunch launch,
                         inout RayQueryContext queries,
                         ShadeGeometricRgbResources resources)
{
    return TraceOpticalSurfacePath(resources.Hits.Words, scene, launch, queries, WaveSurfaceOutput::Geometric, 0);
}
/// Uses the authored comparison wavelength for coherent connections and resolves their power into the RGB image.
float3 ShadeSingleWavelengthWave(SceneContext scene,
                                 RayLaunch launch,
                                 inout RayQueryContext queries,
                                 ShadeSingleWavelengthWaveResources resources)
{
    return TraceOpticalSurfacePath(resources.Hits.Words, scene, launch, queries, WaveSurfaceOutput::Optical, 0);
}
