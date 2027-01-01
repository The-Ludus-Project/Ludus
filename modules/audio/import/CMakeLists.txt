# Shared by the editor and headless host tools. Games link AudioContent and never this target.
add_library(ludus_audio_import STATIC src/message.cpp src/source_replacement.cpp)
add_library(Ludus::AudioImport ALIAS ludus_audio_import)
set_target_properties(ludus_audio_import PROPERTIES EXPORT_NAME AudioImport)
target_sources(ludus_audio_import PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/audio/source_import/message.h include/ludus/audio/source_import/source_replacement.h)
target_link_libraries(ludus_audio_import PUBLIC Ludus::FoundationContainers Ludus::FoundationStrings Ludus::Content
    Ludus::AudioContent PRIVATE Ludus::FoundationFilesystem)
ludus_apply_project_defaults(ludus_audio_import)
install(TARGETS ludus_audio_import EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_audio_import_tests tests/source_replacement_tests.cpp)
    target_include_directories(ludus_audio_import_tests PRIVATE "${PROJECT_SOURCE_DIR}/modules/audio/tests")
    target_link_libraries(ludus_audio_import_tests PRIVATE Ludus::AudioImport ludus_test_files Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_audio_import_tests)
    ludus_enable_test_exceptions(ludus_audio_import_tests)
    add_test(NAME ludus_audio_import_tests COMMAND ludus_audio_import_tests)
    set_tests_properties(ludus_audio_import_tests PROPERTIES LABELS "unit;audio;content" TIMEOUT 30)
endif()
