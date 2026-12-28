# ludus-sequence-capture: the SQ1 command-line runner over Ludus::RuntimeSequenceCapture. Renders
# a camera and object sequence of the built-in corridor World on a headless device; installed with the SDK.
add_executable(ludus_sequence_capture main.cpp)
set_target_properties(ludus_sequence_capture PROPERTIES OUTPUT_NAME ludus-sequence-capture)
target_link_libraries(ludus_sequence_capture PRIVATE Ludus::RuntimeSequenceCapture Ludus::SequenceContent
    Ludus::FoundationIdentity Ludus::FoundationLogging Ludus::FoundationMath Ludus::FoundationThreading
    Ludus::FoundationTime)
ludus_apply_project_defaults(ludus_sequence_capture)
ludus_compile_renderer_shaders(TARGET ludus_sequence_capture SHADERS
    renderer_flat renderer_composite renderer_output renderer_shadow)
install(TARGETS ludus_sequence_capture RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
if(LUDUS_BUILD_TESTS)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    # Renders two 96-frame sequences plus subset, control and refusal runs on the headless device, with
    # DISPLAY and WAYLAND_DISPLAY removed (lavapipe on Linux CI, Metal on macOS).
    add_test(NAME ludus_sequence_capture_acceptance
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/acceptance.py"
            "$<TARGET_FILE:ludus_sequence_capture>" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
            "${CMAKE_CURRENT_BINARY_DIR}/acceptance")
    set_tests_properties(ludus_sequence_capture_acceptance PROPERTIES LABELS "sequencer;renderer;gpu" TIMEOUT 600)
endif()
