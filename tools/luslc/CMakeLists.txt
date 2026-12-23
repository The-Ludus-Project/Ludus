# luslc: command-line checking, lowering and formatting of LUSL sources over Ludus::ShaderLanguage
# (docs/modules/tooling/shader-language.md#luslc).
add_executable(luslc main.cpp language_server.cpp signature_text.cpp)
target_link_libraries(luslc PRIVATE Ludus::ShaderLanguage Ludus::FoundationFilesystem Ludus::FoundationStrings
    Ludus::FoundationParsingJson)
ludus_apply_project_defaults(luslc)
install(TARGETS luslc RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
if(LUDUS_BUILD_TESTS)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_test(NAME luslc_tests COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_luslc.py"
        --luslc "$<TARGET_FILE:luslc>" --repository "${PROJECT_SOURCE_DIR}")
    set_tests_properties(luslc_tests PROPERTIES LABELS "unit;shader;tooling" TIMEOUT 60)
endif()

# Slang consumers keep the original include paths. Recompile the owned libraries
# explicitly so building a shader never edits the checkout or an installed SDK.
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(shared_shader_generator "${PROJECT_SOURCE_DIR}/cmake/shaders/generate_shared_shaders.py")
add_custom_target(ludus_generate_shared_shaders
    COMMAND "${Python3_EXECUTABLE}" "${shared_shader_generator}" --luslc "$<TARGET_FILE:luslc>"
    DEPENDS luslc
    COMMENT "Publishing shared LUSL libraries for Slang projects"
    VERBATIM)
if(LUDUS_BUILD_TESTS)
    add_test(NAME ludus_shared_shader_modules COMMAND "${Python3_EXECUTABLE}"
        "${shared_shader_generator}" --check --luslc "$<TARGET_FILE:luslc>")
    set_tests_properties(ludus_shared_shader_modules PROPERTIES LABELS "unit;shader;tooling;generated-source" TIMEOUT 120)
endif()
