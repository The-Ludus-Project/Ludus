add_library(ludus_render_variables STATIC src/schedule.cpp)
add_library(Ludus::RenderVariables ALIAS ludus_render_variables)
set_target_properties(ludus_render_variables PROPERTIES EXPORT_NAME RenderVariables)
target_sources(ludus_render_variables PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/runtime/render_variables/storage.hpp include/ludus/runtime/render_variables/schedule.hpp)
target_link_libraries(ludus_render_variables PUBLIC Ludus::FoundationContainers Ludus::FoundationIdentity Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_render_variables)
install(TARGETS ludus_render_variables EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

# The compiled fixture header, shared by the native tests and tools/web-render-variables-probe.
if((LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING) OR (EMSCRIPTEN AND LUDUS_BUILD_WEB_PROBES))
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/variables.hpp")
    set(tooling "${PROJECT_SOURCE_DIR}/scripts/python")
    add_custom_command(OUTPUT "${header}"
        COMMAND "${Python3_EXECUTABLE}" -B "${tooling}/test_render_variables.py" --generate "${header}"
        DEPENDS "${tooling}/test_render_variables.py" "${tooling}/test_render_graph_bindings.py"
            "${tooling}/ludus_tools/render_graph_scripts.py" "${tooling}/ludus_tools/render_variables.py"
            "${tooling}/ludus_tools/render_variable_header.py" "${PROJECT_SOURCE_DIR}/tests/fixtures/world_graph_bindings.json"
        VERBATIM)
    add_custom_target(ludus_render_variables_fixture_header DEPENDS "${header}")
    add_library(ludus_render_variables_fixture INTERFACE)
    target_include_directories(ludus_render_variables_fixture INTERFACE "${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(ludus_render_variables_fixture ludus_render_variables_fixture_header)
endif()

if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_render_variables_tests tests/storage_tests.cpp tests/schedule_tests.cpp)
    target_link_libraries(ludus_render_variables_tests PRIVATE Ludus::RenderVariables ludus_render_variables_fixture
        Ludus::FoundationThreading Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_render_variables_tests)
    ludus_enable_test_exceptions(ludus_render_variables_tests)
    add_test(NAME ludus_render_variables_tests COMMAND ludus_render_variables_tests)
    set_tests_properties(ludus_render_variables_tests PROPERTIES TIMEOUT 60 LABELS "unit;runtime")
endif()
