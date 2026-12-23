# Run the native RV1/RV2 render variable tests in Wasm under Node. Browser presets have no Catch2, so catch2/ in this
# directory supplies the few macros these tests use; the test sources and generated fixture header are shared.
set(test_directory "${PROJECT_SOURCE_DIR}/modules/runtime/render_variables/tests")
add_executable(ludus_web_render_variables_probe main.cpp
    "${test_directory}/storage_tests.cpp" "${test_directory}/schedule_tests.cpp")
target_include_directories(ludus_web_render_variables_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_web_render_variables_probe PRIVATE Ludus::RenderVariables ludus_render_variables_fixture
    Ludus::FoundationThreading Ludus::FoundationTime)
ludus_apply_project_defaults(ludus_web_render_variables_probe)
# The tests keep a schedule and a 4,096-record trace on the stack; the default 64 KiB is too small.
target_link_options(ludus_web_render_variables_probe PRIVATE
    -fno-exceptions -sENVIRONMENT=node -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1
    -sSTACK_SIZE=1048576 -sSTACK_OVERFLOW_CHECK=2)
set_target_properties(ludus_web_render_variables_probe PROPERTIES OUTPUT_NAME index SUFFIX ".js")
add_test(NAME ludus_web_render_variables_tests
    COMMAND "${CMAKE_CROSSCOMPILING_EMULATOR}" "$<TARGET_FILE:ludus_web_render_variables_probe>")
set_tests_properties(ludus_web_render_variables_tests PROPERTIES LABELS "web;runtime" TIMEOUT 120)
