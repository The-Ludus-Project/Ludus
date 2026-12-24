# Run the edge fixtures' structured-record GPU tests (issue 3960) in a browser on WebGPU, against the CPU twin compiled
# to Wasm. The test source is the native one; tools/web-catch2 supplies its Catch2 macros. The cook needs the host
# shader tools and luslc, so the probe is off by default. See docs/development/tools/web-browser-tests.md.
set(renderer_tests "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/tests")
add_executable(ludus_web_edge_parity_probe "${renderer_tests}/render_graph_edge_record_tests.cpp"
    "${renderer_tests}/scene_query_oracle.cpp")
# As ludus_renderer_test_oracles: the CPU oracle uses the renderer's non-contracted arithmetic.
target_compile_options(ludus_web_edge_parity_probe PRIVATE -ffp-contract=off)
target_link_libraries(ludus_web_edge_parity_probe PRIVATE ludus_web_catch2 Ludus::GraphicsRenderer Ludus::Platform
    Ludus::FoundationFilesystem Ludus::FoundationContainers Ludus::FoundationMath Ludus::FoundationThreading
    Ludus::FoundationTime)
target_include_directories(ludus_web_edge_parity_probe PRIVATE "${renderer_tests}")
# SwiftShader compiles and runs the kernels on the CPU; all three cases took 104 s together on a laptop.
target_compile_definitions(ludus_web_edge_parity_probe PRIVATE LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS=300)
ludus_apply_project_defaults(ludus_web_edge_parity_probe)
ludus_compile_renderer_shaders(TARGET ludus_web_edge_parity_probe SHADERS renderer_composite)
set(RG2_TEST_PROFILES "[\"wgsl\"]")
ludus_add_edge_parity_fixture(ludus_web_edge_parity_probe edge_hit Records)
ludus_add_edge_parity_fixture(ludus_web_edge_parity_probe edge_visibility Records RecordsLoop)
# The tests open each package by its host path, so embed it at that path.
get_target_property(packages ludus_web_edge_parity_probe LUDUS_EDGE_PARITY_PACKAGES)
foreach(package IN LISTS packages)
    target_link_options(ludus_web_edge_parity_probe PRIVATE "SHELL:--embed-file \"${package}@${package}\"")
    set_property(TARGET ludus_web_edge_parity_probe APPEND PROPERTY LINK_DEPENDS "${package}")
endforeach()
# The tests block on GPU completion, which a browser reports only from its event loop: JSPI suspends the Wasm stack
# there. The native tests also assume more than a browser's default 64 KiB stack.
target_link_options(ludus_web_edge_parity_probe PRIVATE
    -fno-exceptions -sENVIRONMENT=web -sEXIT_RUNTIME=1 -sJSPI=1 -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1
    -sSTACK_SIZE=4194304 -sSTACK_OVERFLOW_CHECK=2)
set_target_properties(ludus_web_edge_parity_probe PROPERTIES OUTPUT_NAME index SUFFIX ".js")
configure_file(shell.html index.html COPYONLY)
