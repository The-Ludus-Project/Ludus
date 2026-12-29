// Installed-SDK evidence for cooked terrain pages and EG0 shared environment fields: the installed
// Ludus::ContentTerrain, Ludus::TerrainFormat and Ludus::ProceduralEnvironment cook the Editor corpus
// for both noise layouts and the drainage fields into pinned revisions, read them back page by page,
// and build/sample a shared terrain field set through the EG0 contract.
#include "terrain_readback_corpus.h"
#include "terrain_stream_route.h"

#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/static_array.hpp>

bool ExerciseInstalledTerrainPhysics() noexcept;

bool ExerciseInstalledTerrainReadback() noexcept
{
    ludus::gameplay::terrain::testing::ReturnTrace trace;
    if (ExerciseInstalledTerrainPhysics() == false ||
        ludus::gameplay::terrain::testing::TryRunTerrainRoute(trace) == false ||
        ludus::content::terrain::testing::RunTerrainReadbackCorpus() == false)
    {
        return false;
    }

    namespace procedural = ludus::content::procedural;
    constexpr ludus::foundation::core::uint32 GRID_AXIS_SAMPLES = 3;
    constexpr ludus::foundation::core::usize GRID_SAMPLE_COUNT = 9;
    constexpr ludus::foundation::core::float32 GRID_SPACING_METRES = 2.0F;
    constexpr ludus::foundation::core::float64 SAMPLE_COORDINATE_METRES = 2.0;
    const ludus::foundation::StaticArray<ludus::foundation::core::float32, GRID_SAMPLE_COUNT> elevations = {
        2.0F,
        1.0F,
        0.0F,
        2.0F,
        1.0F,
        0.0F,
        2.0F,
        1.0F,
        0.0F,
    };
    const procedural::EnvironmentTerrainSource source
    {
        .SourceRevision = 1,
        .Grid =
        {
            .Columns = GRID_AXIS_SAMPLES,
            .Rows = GRID_AXIS_SAMPLES,
            .SpacingXMetres = GRID_SPACING_METRES,
            .SpacingZMetres = GRID_SPACING_METRES,
        },
        .ElevationMetres = elevations,
        .ShouldComputeDrainage = true,
    };
    procedural::EnvironmentFieldParameters parameters = procedural::EnvironmentFieldParameters::MakeDefault();
    parameters.LocalRelief.RadiusMetres = GRID_SPACING_METRES;
    procedural::EnvironmentFieldSet fieldSet;
    if (procedural::TryBuildEnvironmentFieldSet(
            {
                .TerrainOrNull = &source,
                .ClimateNormalsOrNull = nullptr,
                .Parameters = parameters,
            },
            fieldSet) != procedural::EnvironmentFieldStatus::Success)
    {
        return false;
    }
    procedural::EnvironmentAspectSample aspect;
    if (fieldSet.TrySampleAspect(SAMPLE_COORDINATE_METRES, SAMPLE_COORDINATE_METRES, aspect) !=
            procedural::EnvironmentFieldStatus::Success ||
        aspect.IsDefined == false)
    {
        return false;
    }
    procedural::EnvironmentScalarSample optionalClimate;
    return fieldSet.TrySampleScalar(procedural::EnvironmentFieldChannel::ClimateHumidityNormal,
                                    SAMPLE_COORDINATE_METRES,
                                    SAMPLE_COORDINATE_METRES,
                                    optionalClimate) == procedural::EnvironmentFieldStatus::Success &&
           optionalClimate.IsNeutralFallback == true;
}
