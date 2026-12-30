# Embed the runner in GameHost and the smoke executables. Neither its headers
# nor a separate runtime library are part of the installed SDK.
add_library(ludus_runtime_lifecycle OBJECT src/runner.cpp)
add_library(Ludus::RuntimeLifecycle ALIAS ludus_runtime_lifecycle)
target_include_directories(ludus_runtime_lifecycle PUBLIC src)
target_link_libraries(ludus_runtime_lifecycle PUBLIC Ludus::FoundationBase)
ludus_apply_project_defaults(ludus_runtime_lifecycle)

include(CheckDependencies.cmake)
cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}" CALL ludus_check_lifecycle_dependencies ludus_runtime_lifecycle)

if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN)
    add_executable(ludus_lifecycle_consumer tests/consumer.cpp)
    target_link_libraries(ludus_lifecycle_consumer PRIVATE Ludus::RuntimeLifecycle)
    ludus_apply_project_defaults(ludus_lifecycle_consumer)
    add_test(NAME ludus_lifecycle_consumer COMMAND ludus_lifecycle_consumer)
    add_test(NAME ludus_lifecycle_forbidden_dependency
        COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_SOURCE_DIR}/tests"
            -B "${CMAKE_CURRENT_BINARY_DIR}/forbidden")
    set_tests_properties(ludus_lifecycle_forbidden_dependency PROPERTIES
        PASS_REGULAR_EXPRESSION "ludus_runtime_lifecycle cannot depend on Ludus::GraphicsRhi")
    set_tests_properties(ludus_lifecycle_consumer ludus_lifecycle_forbidden_dependency
        PROPERTIES LABELS "unit;lifecycle")
endif()
