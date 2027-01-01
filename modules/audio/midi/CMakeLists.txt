add_library(ludus_midi STATIC src/reader.cpp src/timeline.cpp src/bank.cpp src/render.cpp
    src/recipe.cpp src/import.cpp)
add_library(Ludus::Midi ALIAS ludus_midi)
set_target_properties(ludus_midi PROPERTIES EXPORT_NAME Midi)
target_sources(ludus_midi PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/audio/midi/score.h include/ludus/audio/midi/render.h
    include/ludus/audio/midi/import.h)
target_link_libraries(ludus_midi PUBLIC Ludus::FoundationContainers Ludus::Audio Ludus::AudioImport Ludus::Content
    PRIVATE Ludus::Miniaudio Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_midi)
install(TARGETS ludus_midi EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

add_executable(ludus-midi src/main.cpp src/import_command.cpp)
target_link_libraries(ludus-midi PRIVATE Ludus::Midi Ludus::FoundationLogging)
ludus_apply_project_defaults(ludus-midi)
install(TARGETS ludus-midi RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/${LUDUS_ENGINE_PACKAGE_NAME}/licenses" RENAME starter-v1-LICENSE.txt)

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_midi_tests tests/score_tests.cpp tests/render_tests.cpp tests/import_tests.cpp)
    target_include_directories(ludus_midi_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/audio"
        "${PROJECT_SOURCE_DIR}/modules/audio/tests" "${PROJECT_SOURCE_DIR}/modules/audio/import/tests")
    target_link_libraries(ludus_midi_tests PRIVATE Ludus::Midi Ludus::AudioContent Ludus::FoundationThreading
        Ludus::FoundationTime ludus_test_files Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_midi_tests)
    ludus_enable_test_exceptions(ludus_midi_tests)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_dependencies(ludus_midi_tests ludus-midi)
    add_test(NAME ludus_midi_render COMMAND "${Python3_EXECUTABLE}" -O
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/audio/render_midi.py" "$<TARGET_FILE:ludus-midi>")
    add_test(NAME ludus_midi_tests COMMAND ludus_midi_tests)
    set_tests_properties(ludus_midi_tests ludus_midi_render PROPERTIES LABELS "unit;audio;midi" TIMEOUT 60)
endif()

option(LUDUS_BUILD_MIDI_FUZZER "Instrument the desktop SMF reader with Clang libFuzzer" OFF)
if(LUDUS_BUILD_MIDI_FUZZER)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR NOT LUDUS_ENABLE_ASAN OR NOT LUDUS_ENABLE_UBSAN)
        message(FATAL_ERROR "Configure the MIDI fuzzer with the Clang ASan/UBSan preset")
    endif()
    target_compile_options(ludus_midi PRIVATE -fsanitize=fuzzer-no-link)
    add_executable(ludus_midi_fuzzer tests/fuzzer.cpp)
    target_link_libraries(ludus_midi_fuzzer PRIVATE Ludus::Midi)
    ludus_apply_project_defaults(ludus_midi_fuzzer)
    target_compile_options(ludus_midi_fuzzer PRIVATE -fsanitize=fuzzer)
    target_link_options(ludus_midi_fuzzer PRIVATE -fsanitize=fuzzer)
endif()
