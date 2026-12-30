# Generation P5 in Wasm: the native region tests under Node, and a page that plans one unit per animation frame.
# Both run in the Node lane; the page also opens in a browser.
include("${PROJECT_SOURCE_DIR}/apps/world_demo/model.cmake")
ludus_add_region_world()
# The fixture keeps its authored arrays and two World descriptions on the stack; the default 64 KiB is too small.
set(options -fno-exceptions -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1 -sSTACK_SIZE=1048576
    -sSTACK_OVERFLOW_CHECK=2)

# Without exceptions this is not a Catch2 suite, so the target name must not end in _tests (ludus_compile_policy).
add_executable(ludus_web_region_probe "${PROJECT_SOURCE_DIR}/apps/world_demo/tests/region_tests.cpp")
target_link_libraries(ludus_web_region_probe PRIVATE ludus_web_catch2 ludus_region_crossing)
ludus_apply_project_defaults(ludus_web_region_probe)
target_link_options(ludus_web_region_probe PRIVATE ${options} -sENVIRONMENT=node)
set_target_properties(ludus_web_region_probe PROPERTIES OUTPUT_NAME tests SUFFIX ".js")
add_test(NAME ludus_web_region_tests
    COMMAND "${CMAKE_CROSSCOMPILING_EMULATOR}" "$<TARGET_FILE:ludus_web_region_probe>")

add_executable(ludus_web_region_page main.cpp)
target_link_libraries(ludus_web_region_page PRIVATE ludus_region_crossing Ludus::FoundationLogging Ludus::FoundationTime)
ludus_apply_project_defaults(ludus_web_region_page)
target_link_options(ludus_web_region_page PRIVATE ${options} -sENVIRONMENT=web,node)
set_target_properties(ludus_web_region_page PROPERTIES OUTPUT_NAME index SUFFIX ".js")
configure_file(index.html index.html COPYONLY)
add_test(NAME ludus_web_region_frames
    COMMAND "${CMAKE_CROSSCOMPILING_EMULATOR}" "$<TARGET_FILE:ludus_web_region_page>")
set_tests_properties(ludus_web_region_tests ludus_web_region_frames PROPERTIES LABELS "web;procedural" TIMEOUT 120)
