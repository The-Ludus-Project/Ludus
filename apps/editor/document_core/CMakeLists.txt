find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
# The installed tooling owns the version-2 native profile vocabulary.
set(native_profile_policy "${PROJECT_SOURCE_DIR}/scripts/python/ludus_tools/native.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_profile_policy}")
execute_process(COMMAND "${Python3_EXECUTABLE}" -c
    "import sys; sys.path.insert(0, sys.argv[1]); from ludus_tools.native import PRESET_FLAVOR; print(' '.join(PRESET_FLAVOR))"
    "${PROJECT_SOURCE_DIR}/scripts/python"
    RESULT_VARIABLE native_profile_status OUTPUT_VARIABLE native_project_profiles
    ERROR_VARIABLE native_profile_error OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT native_profile_status EQUAL 0 OR native_project_profiles STREQUAL "")
    message(FATAL_ERROR "Cannot read native project profiles: ${native_profile_error}")
endif()

# Private authoring policy shared by the Qt shells and the headless fixture.
add_library(ludus_editor_document_core STATIC ../src/project_descriptor_reader.cpp)
target_include_directories(ludus_editor_document_core PRIVATE ../src)
target_link_libraries(ludus_editor_document_core PUBLIC Ludus::FoundationParsingJson)
target_compile_definitions(ludus_editor_document_core PRIVATE
    "LUDUS_EDITOR_NATIVE_PROJECT_PROFILES=\"${native_project_profiles}\"")
ludus_apply_project_defaults(ludus_editor_document_core)

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_editor_document_core_tests ../tests/document_core_tests.cpp)
    target_include_directories(ludus_editor_document_core_tests PRIVATE ../src)
    target_link_libraries(ludus_editor_document_core_tests PRIVATE ludus_editor_document_core Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_editor_document_core_tests)
    ludus_enable_test_exceptions(ludus_editor_document_core_tests)
    add_test(NAME ludus_editor_document_core_tests COMMAND ludus_editor_document_core_tests)
    set_tests_properties(ludus_editor_document_core_tests PROPERTIES LABELS "unit;editor" TIMEOUT 30)
endif()

if(LUDUS_BUILD_TESTS OR (EMSCRIPTEN AND LUDUS_BUILD_WEB_PROBES))
    add_executable(ludus_editor_document_fixture ../tests/document_fixture.cpp)
    target_include_directories(ludus_editor_document_fixture PRIVATE ../src)
    target_link_libraries(ludus_editor_document_fixture PRIVATE ludus_editor_document_core)
    ludus_apply_project_defaults(ludus_editor_document_fixture)
    if(EMSCRIPTEN)
        target_link_options(ludus_editor_document_fixture PRIVATE -sENVIRONMENT=node -sEXIT_RUNTIME=1)
    endif()
    set(fixtures "${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures")
    foreach(manifest IN ITEMS cases.json cases_v2.json)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${fixtures}/${manifest}")
        file(READ "${fixtures}/${manifest}" cases)
        string(JSON count LENGTH "${cases}")
        math(EXPR last "${count} - 1")
        foreach(index RANGE 0 ${last})
            string(JSON name GET "${cases}" ${index} file)
            string(JSON valid GET "${cases}" ${index} valid)
            set(verdict Ok)
            # The v1-only Python corpus rejects this v2 Ludus descriptor. Both portable readers accept it.
            if(NOT valid AND NOT name STREQUAL "invalid_bad_version.json")
                string(JSON verdict GET "${cases}" ${index} code)
            endif()
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${fixtures}/${name}")
            file(READ "${fixtures}/${name}" descriptor)
            add_test(NAME "ludus_editor_descriptor_${name}"
                COMMAND ludus_editor_document_fixture "${descriptor}" "${verdict}")
            set_tests_properties("ludus_editor_descriptor_${name}" PROPERTIES LABELS "unit;editor" TIMEOUT 30)
        endforeach()
    endforeach()
endif()
