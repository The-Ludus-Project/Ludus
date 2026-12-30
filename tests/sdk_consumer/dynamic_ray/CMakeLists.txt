cmake_minimum_required(VERSION 3.29)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(DynamicRayReplay LANGUAGES CXX)
    find_package(Ludus CONFIG REQUIRED)
    enable_testing()
    # Match the regular renderer budgets for a consumer built outside the engine tree.
    set(renderer_test_cold_gpu_timeout_seconds 120)
    set(renderer_test_case_timeout_seconds 300)
endif()

add_library(ludus_dynamic_ray_replay STATIC replay.cpp)
target_compile_definitions(ludus_dynamic_ray_replay PRIVATE
    "LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${renderer_test_cold_gpu_timeout_seconds}")
set_property(TARGET ludus_dynamic_ray_replay PROPERTY LUDUS_REPLAY_TIMEOUT "${renderer_test_case_timeout_seconds}")
target_include_directories(ludus_dynamic_ray_replay PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_dynamic_ray_replay PUBLIC Ludus::GraphicsRenderer Ludus::Resources
    Ludus::FoundationTime Ludus::FoundationThreading Ludus::FoundationLogging)
ludus_compile_ray_queries(TARGET ludus_dynamic_ray_replay NAME dynamic_query)
# A plain exception-free check, not a Catch2 suite: ludus_compile_policy reserves *_tests targets for suites that
# enable exceptions.
add_executable(ludus_dynamic_ray_check main.cpp)
target_link_libraries(ludus_dynamic_ray_check PRIVATE ludus_dynamic_ray_replay Ludus::FoundationFilesystem)
foreach(target IN ITEMS ludus_dynamic_ray_replay ludus_dynamic_ray_check)
    target_compile_features(${target} PUBLIC cxx_std_23)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(COMMAND ludus_apply_project_defaults)
        ludus_apply_project_defaults(${target})
    endif()
endforeach()
add_test(NAME ludus_dynamic_ray_scene COMMAND ludus_dynamic_ray_check)
set_tests_properties(ludus_dynamic_ray_scene PROPERTIES LABELS "renderer;gpu;ray" TIMEOUT "${renderer_test_case_timeout_seconds}" SKIP_RETURN_CODE 77)
