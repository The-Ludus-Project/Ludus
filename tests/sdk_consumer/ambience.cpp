// Installed-SDK evidence for WB10 ambience zones: the installed Ludus::ProceduralAmbience makes a zone along a stream,
// Ludus::ContentAmbience writes it and reads it back, and Ludus::GameplayAmbience hears it on a walk to the stream and
// back. See docs/architecture/world-building.md#spatial-ambience-zones-wb10-implemented.
#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/content/procedural/ambience/ambience_generation.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/ambience/ambience_route.h>

#include <string_view>

/// @return Whether the installed ambience modules generate, encode and mix a zone.
bool ExerciseInstalledAmbience() noexcept
{
    namespace ambience = ludus::content::ambience;
    namespace mix = ludus::gameplay::ambience;
    namespace procedural = ludus::content::procedural;
    using namespace ludus::foundation;
    constexpr uint32 SIDE_SAMPLES = 9;
    constexpr usize SAMPLE_COUNT = usize{SIDE_SAMPLES} * SIDE_SAMPLES;
    constexpr float64 SPACING_METRES = 5;
    constexpr float64 FAR_METRES = 40;
    // The stream runs along the first column.
    Array<uint8> wet;
    if (wet.TryResize(SAMPLE_COUNT, 0) == false)
    {
        return false;
    }
    for (usize row = 0; row < SIDE_SAMPLES; ++row)
    {
        wet[row * SIDE_SAMPLES] = 1;
    }
    ambience::AmbienceGeneration settings;
    procedural::AmbienceGenerationInputs inputs;
    inputs.Lattice =
    {
        .SpacingXMetres = SPACING_METRES,
        .SpacingZMetres = SPACING_METRES,
        .Columns = SIDE_SAMPLES,
        .Rows = SIDE_SAMPLES,
    };
    inputs.WetSamples = wet.AsView();
    inputs.SettingsOrNull = &settings;
    ambience::AmbienceZones zones;
    procedural::AmbienceGenerationReport report;
    if (procedural::TryGenerateAmbienceZones(inputs, {}, zones, report) !=
            procedural::AmbienceGenerationStatus::Success ||
        zones.Zones.GetSize() != 1 || zones.Zones[0].Cue.Set("music/stream") == false)
    {
        return false;
    }
    Array<uint8> bytes;
    ambience::AmbienceZones decoded;
    ambience::AmbienceDiagnostic diagnostic;
    if (ambience::TryWriteAmbienceZones(zones, ambience::AmbienceDocumentKind::Prepared, bytes) !=
            ambience::AmbienceStatus::Success ||
        ambience::TryParseAmbienceZones(
            std::string_view(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()),
            decoded,
            diagnostic) != ambience::AmbienceStatus::Success)
    {
        return false;
    }
    constexpr StaticArray<math::Vector3d, 2> ROUTE_WORLD{{{FAR_METRES, 0, FAR_METRES / 2}, {0, 0, FAR_METRES / 2}}};
    mix::AmbienceRouteTrace trace;
    return mix::TryTraceAmbienceRoute(decoded, {ROUTE_WORLD.GetData(), ROUTE_WORLD.GetSize()}, {}, trace) ==
               mix::AmbienceRouteStatus::Success &&
           trace.MaximumVoices == 1 && trace.Forward.Samples.GetFirst().DominantCue == mix::AMBIENCE_NO_CUE &&
           trace.Forward.Samples.GetLast().DominantCue == 0 && trace.Forward.Transitions.GetSize() == 1 &&
           trace.Reverse.Transitions.GetSize() == 1;
}
