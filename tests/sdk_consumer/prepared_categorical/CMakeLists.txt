cmake_minimum_required(VERSION 3.29)
project(LudusPreparedCategoricalConsumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Ludus CONFIG REQUIRED COMPONENTS FoundationMath FoundationThreading FoundationTime GraphicsRhi)
find_package(Catch2 3 CONFIG REQUIRED)

# Use the renderer's retained Slang oracle with FoundationMath helpers from the installed SDK.
# The authored ReSTIR DI template uses the LUSL scene interface.
set(fixture "${CMAKE_CURRENT_SOURCE_DIR}/../../../modules/graphics/renderer/tests")
set(restir_oracle_shaders "${fixture}/fixtures/restir_di_slang_oracle/main_shaders")
ludus_get_renderer_shader_roots(renderer_shaders shader_includes)

add_executable(ludus_sdk_prepared_categorical "${fixture}/restir_selection_tests.cpp")
target_link_libraries(ludus_sdk_prepared_categorical PRIVATE
    Ludus::FoundationMath Ludus::FoundationThreading Ludus::FoundationTime Ludus::GraphicsRhi Catch2::Catch2WithMain)
target_compile_options(ludus_sdk_prepared_categorical PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_compile_definitions(ludus_sdk_prepared_categorical PRIVATE
    LUDUS_REQUIRE_CATEGORICAL_GPU=1 LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=120)
ludus_compile_shader(TARGET ludus_sdk_prepared_categorical NAME restir_selection
    SOURCE "${fixture}/restir_selection.slang" COMPUTE ComputeMain
    INCLUDES ${shader_includes} "${restir_oracle_shaders}"
    DEPENDS "${restir_oracle_shaders}/initial_emitter_sampling.slang"
            "${renderer_shaders}/prepared_categorical.slang"
            "${renderer_shaders}/prepared_categorical_layout.h")
enable_testing()
add_test(NAME ludus_sdk_prepared_categorical COMMAND ludus_sdk_prepared_categorical)
set_tests_properties(ludus_sdk_prepared_categorical PROPERTIES LABELS "rhi;gpu;build-contract" TIMEOUT 180)
