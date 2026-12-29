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
    # Trusted, repository-owned inputs only. No graphics adapter or installed runtime compiler.
    if(LUDUS_SLANG_COMPILER AND NOT CMAKE_CROSSCOMPILING AND CMAKE_HOST_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
        add_test(NAME ludus_cpu_shader_probe COMMAND "${Python3_EXECUTABLE}" -O
            "${PROJECT_SOURCE_DIR}/tools/shader-probe/test_cpu_shader.py"
            --luslc "$<TARGET_FILE:luslc>" --slangc "${LUDUS_SLANG_COMPILER}")
        set_tests_properties(ludus_cpu_shader_probe PROPERTIES LABELS "probe;shader;tooling" TIMEOUT 180)
    endif()
    if(CMAKE_HOST_WIN32 AND LUDUS_SLANG_COMPILER AND LUDUS_DXC_DIRECTORY AND NOT CMAKE_CROSSCOMPILING)
        add_test(NAME ludus_shader_target_dxil COMMAND "${Python3_EXECUTABLE}" -m unittest -v
            test_shader_target.MappedTargetCompileAcceptance.test_dxil_maps_the_return_to_the_build_instructions
            test_shader_target.LuslTargetCompileAcceptance.test_dxil_maps_lowered_source
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/scripts/python")
        set_tests_properties(ludus_shader_target_dxil PROPERTIES LABELS "unit;shader;tooling;dxil" TIMEOUT 120
            ENVIRONMENT "LUDUS_LUSLC=$<TARGET_FILE:luslc>;LUDUS_RG1_SLANG=${LUDUS_SLANG_COMPILER};LUDUS_DXC_DIRECTORY=${LUDUS_DXC_DIRECTORY}")
    endif()
    # The shared Slang adapter resolves project styles with this luslc. Cases that format need the pinned
    # clang-format and skip without it.
    add_test(NAME ludus_slang_format_tests COMMAND "${Python3_EXECUTABLE}" -m unittest test_slang_format -v
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/scripts/python")
    set_tests_properties(ludus_slang_format_tests PROPERTIES LABELS "unit;shader;tooling" TIMEOUT 120
        ENVIRONMENT "LUDUS_LUSLC=$<TARGET_FILE:luslc>")
    add_test(NAME luslc_package_migration_tests COMMAND "${Python3_EXECUTABLE}" -m unittest test_shader_migration -v
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/scripts/python")
    set_tests_properties(luslc_package_migration_tests PROPERTIES LABELS "unit;shader;tooling" TIMEOUT 60
        ENVIRONMENT "LUDUS_LUSLC=$<TARGET_FILE:luslc>")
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
