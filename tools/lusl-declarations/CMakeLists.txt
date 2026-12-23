# Independently check the SDK import signatures against the compiled Slang interface.
add_executable(lusl-declarations main.cpp)
target_link_libraries(lusl-declarations PRIVATE Ludus::ShaderCompiler Ludus::FoundationFilesystem
    Ludus::FoundationStrings)
ludus_apply_project_defaults(lusl-declarations)
# The Slang library loads its SPIR-V optimizer beside itself; name its directory as the worker does.
set_target_properties(lusl-declarations PROPERTIES BUILD_RPATH "${LUDUS_SLANG_ROOT}/lib")
if(APPLE)
    target_compile_options(lusl-declarations PRIVATE -mmacosx-version-min=15.0)
    target_link_options(lusl-declarations PRIVATE -mmacosx-version-min=15.0)
endif()
if(LUDUS_BUILD_TESTS)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_test(NAME lusl_declarations_tests COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/check_public_imports.py" --tool "$<TARGET_FILE:lusl-declarations>")
    set_tests_properties(lusl_declarations_tests PROPERTIES LABELS "unit;shader;tooling;generated-source" TIMEOUT 120)
endif()
