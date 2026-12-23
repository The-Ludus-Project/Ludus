# luslc: command-line checking, lowering and formatting of LUSL sources over Ludus::ShaderLanguage
# (docs/modules/tooling/shader-language.md#luslc).
# The LUSL language service: `luslc lsp` serves it on standard input and output, and the Editor calls it in
# process. An OBJECT library compiles it once for both.
add_library(ludus_lusl_language_service OBJECT binding_completion.cpp language_service.cpp signature_text.cpp)
target_include_directories(ludus_lusl_language_service PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_lusl_language_service PUBLIC Ludus::ShaderLanguage Ludus::FoundationFilesystem
    Ludus::FoundationStrings Ludus::FoundationParsingJson)
ludus_apply_project_defaults(ludus_lusl_language_service)
if(EMSCRIPTEN)
    # The browser runs no tools; only an Editor build compiles the service.
    set_target_properties(ludus_lusl_language_service PROPERTIES EXCLUDE_FROM_ALL ON)
    return()
endif()
add_executable(luslc main.cpp language_server.cpp migration.cpp output_file.cpp)
target_link_libraries(luslc PRIVATE ludus_lusl_language_service)
ludus_apply_project_defaults(luslc)
install(TARGETS luslc RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
if(LUDUS_BUILD_TESTS)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_test(NAME luslc_tests COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_luslc.py"
        --luslc "$<TARGET_FILE:luslc>" --repository "${PROJECT_SOURCE_DIR}")
    set_tests_properties(luslc_tests PROPERTIES LABELS "unit;shader;tooling" TIMEOUT 60)
    add_test(NAME luslc_package_migration_tests COMMAND "${Python3_EXECUTABLE}" -m unittest test_shader_migration -v
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/scripts/python")
    set_tests_properties(luslc_package_migration_tests PROPERTIES LABELS "unit;shader;tooling" TIMEOUT 60
        ENVIRONMENT "LUDUS_LUSLC=$<TARGET_FILE:luslc>")
endif()
