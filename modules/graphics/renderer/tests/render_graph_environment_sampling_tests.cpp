// Environment importance sampling (issue 3278): GPU records of the environment_sampling fixture, which draws the
// scene's environment through SampleLight and evaluates the matching density, against the CPU distribution. The CPU
// kernel test (cpu_ray_tests.cpp) runs the same package and checks.

#include "environment_sampling_cases.h"
#include "environment_sampling_checks.h"
#include "work_item_records.h"

#include <ludus/foundation/containers/array.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace testing = ludus::graphics::renderer::testing;

namespace
{
void CheckEnvironmentSampling(testing::SampledEnvironment kind)
{
    const testing::EnvironmentSamplingScene source(kind);
    const testing::WorkItemScene scene
    {
        .Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()},
        .Items = {source.Items.GetData(), source.Items.GetSize()},
        .InputsOrNull = &source.Inputs,
    };
    const Array<testing::EnvironmentSamplingRecord> records = testing::RunWorkItems<testing::EnvironmentSamplingRecord>(
        {LUDUS_RG3_ENVIRONMENT_SAMPLING_DIRECTORY, "rg2_environment_sampling.lurgrt"},
        false,
        scene,
        ENVIRONMENT_SAMPLING_CASE_COUNT);
    testing::CheckEnvironmentSamplingRecords(records, source);
}
} // namespace

TEST_CASE("SampleLight draws an HDR environment by the CPU distribution on the GPU",
          "[render-graph][gpu][environment-sampling][reference-compute]")
{
    CheckEnvironmentSampling(testing::SampledEnvironment::Map);
}

TEST_CASE("SampleLight keeps the uniform proposal for a constant environment on the GPU",
          "[render-graph][gpu][environment-sampling][reference-compute]")
{
    CheckEnvironmentSampling(testing::SampledEnvironment::Constant);
}

TEST_CASE("SampleLight keeps the uniform proposal for a black HDR environment on the GPU",
          "[render-graph][gpu][environment-sampling][reference-compute]")
{
    CheckEnvironmentSampling(testing::SampledEnvironment::BlackMap);
}
