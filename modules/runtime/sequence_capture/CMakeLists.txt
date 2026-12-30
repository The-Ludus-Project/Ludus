# Ludus::RuntimeSequenceCapture: sequence capture preflight, the one-frame-in-flight
# image runner with its committed-frame manifest, and the raster producer over RasterViewport
# (docs/architecture/sequencer-cinematics.md). Native only; no Qt or editor dependency.
add_library(ludus_runtime_sequence_capture STATIC src/plan.cpp src/runner.cpp src/raster.cpp
    "$<TARGET_OBJECTS:ludus_png_encoder>")
target_include_directories(ludus_runtime_sequence_capture PRIVATE "${PROJECT_SOURCE_DIR}/modules/content/png/src")
add_library(Ludus::RuntimeSequenceCapture ALIAS ludus_runtime_sequence_capture)
set_target_properties(ludus_runtime_sequence_capture PROPERTIES EXPORT_NAME RuntimeSequenceCapture)
target_sources(ludus_runtime_sequence_capture PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/runtime/sequence_capture/plan.hpp
    include/ludus/runtime/sequence_capture/runner.hpp
    include/ludus/runtime/sequence_capture/raster.hpp)
target_link_libraries(ludus_runtime_sequence_capture
    PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::Content Ludus::GameplayCamera
        Ludus::GameplaySequencer Ludus::GraphicsRenderer Ludus::GraphicsRhi
    PRIVATE Ludus::RenderGraphFormat Ludus::FoundationMath Ludus::FoundationParsingJson)
ludus_apply_project_defaults(ludus_runtime_sequence_capture)
install(TARGETS ludus_runtime_sequence_capture EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_runtime_sequence_capture_tests tests/plan_tests.cpp tests/runner_tests.cpp)
    target_include_directories(ludus_runtime_sequence_capture_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${PROJECT_SOURCE_DIR}/modules/content/png/src")
    target_link_libraries(ludus_runtime_sequence_capture_tests PRIVATE Ludus::RuntimeSequenceCapture
        Ludus::SequenceContent Ludus::RenderGraphFormat Ludus::FoundationParsingJson ludus_test_files Catch2::Catch2WithMain)
    target_compile_definitions(ludus_runtime_sequence_capture_tests PRIVATE
        LUDUS_SEQUENCE_CAPTURE_FIXTURES="${PROJECT_SOURCE_DIR}/tools/sequence-capture/fixtures")
    ludus_apply_project_defaults(ludus_runtime_sequence_capture_tests)
    ludus_enable_test_exceptions(ludus_runtime_sequence_capture_tests)
    add_test(NAME ludus_runtime_sequence_capture_tests COMMAND ludus_runtime_sequence_capture_tests)
    set_tests_properties(ludus_runtime_sequence_capture_tests PROPERTIES LABELS "unit;sequencer" TIMEOUT 60)
endif()
