# The installed-consumer L6 scene and both production traversal modes run inside the same Wasm module.
add_executable(ludus_web_reference_parity_probe main.cpp)
target_include_directories(ludus_web_reference_parity_probe PRIVATE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
target_link_libraries(ludus_web_reference_parity_probe PRIVATE ludus_web_catch2 Ludus::GraphicsRenderer
    Ludus::Platform Ludus::FoundationContainers Ludus::FoundationMath Ludus::FoundationTime)
get_target_property(cold_timeout Ludus::GraphicsRenderer LUDUS_REFERENCE_TEST_COLD_TIMEOUT_SECONDS)
target_compile_definitions(ludus_web_reference_parity_probe PRIVATE LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=${cold_timeout})
ludus_apply_project_defaults(ludus_web_reference_parity_probe)
target_compile_options(ludus_web_reference_parity_probe PRIVATE -ffp-contract=off)
ludus_compile_renderer_shaders(TARGET ludus_web_reference_parity_probe SHADERS
    renderer_reference renderer_reference_reduce renderer_flat renderer_composite
    renderer_output renderer_shadow renderer_lit renderer_lit_shadow)
# Browser GPU callbacks need the main event loop between synchronous test assertions.
target_link_options(ludus_web_reference_parity_probe PRIVATE
    -fno-exceptions -sENVIRONMENT=web -sEXIT_RUNTIME=1 -sJSPI=1 -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1
    -sSTACK_SIZE=4194304 -sSTACK_OVERFLOW_CHECK=2)
set_target_properties(ludus_web_reference_parity_probe PROPERTIES OUTPUT_NAME index SUFFIX ".js")
configure_file(shell.html index.html COPYONLY)
