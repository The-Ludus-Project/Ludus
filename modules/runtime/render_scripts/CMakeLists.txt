# The Luau host of render scripts. The Editor's worker and the first-person player link it. It is not installed.
add_library(ludus_render_scripts STATIC src/host.cpp src/luau.cpp)
add_library(Ludus::RenderScripts ALIAS ludus_render_scripts)
target_sources(ludus_render_scripts PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/runtime/render_scripts/host.hpp)
target_include_directories(ludus_render_scripts PRIVATE src "${PROJECT_SOURCE_DIR}/modules/runtime/scripting/src")
target_link_libraries(ludus_render_scripts PUBLIC Ludus::FoundationContainers PRIVATE
    Ludus::FoundationMath ludus_runtime_scripting Luau.VM)
ludus_apply_project_defaults(ludus_render_scripts)

if(NOT LUDUS_BUILD_RENDER_SCRIPTS AND NOT (LUDUS_BUILD_BEHAVIOR_ACCEPTANCE AND LUDUS_BUILD_TESTS))
    return()
endif()
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
add_executable(ludus_render_script_tests tests/host_tests.cpp)
target_link_libraries(ludus_render_script_tests PRIVATE Ludus::RenderScripts Ludus::RenderVariables Ludus::FoundationTime
    Ludus::FoundationLogging)
ludus_apply_project_defaults(ludus_render_script_tests)
# Not Catch2, but the compile policy gives every *_tests target the test exception setting.
ludus_enable_test_exceptions(ludus_render_script_tests)
add_test(NAME ludus_render_script_tests
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/run.py" "$<TARGET_FILE:ludus_render_script_tests>")
set_tests_properties(ludus_render_script_tests PROPERTIES TIMEOUT 90 LABELS "unit;scripting;render-graph")
