# Ludus::SequenceContent: the `.luseq.json` sequence source document, its
# canonical writer, the deterministic LUSEQ cooker and the validating decoder
# (docs/architecture/sequencer-cinematics.md). In-tree only, like
# ContentIdentity, whose version-1 entity-key rule it reuses; not installed
# until an SDK consumer needs it.
add_library(ludus_sequence_content STATIC src/camera_take_import.cpp src/camera_take_path.cpp
    src/camera_take_source.cpp src/sequence_document.cpp src/sequence_source.cpp src/sequence_cook.cpp
    src/physical_camera_record.cpp src/sequence_ease.cpp src/sequence_edit.cpp src/sequence_travel.cpp)
add_library(Ludus::SequenceContent ALIAS ludus_sequence_content)
target_sources(ludus_sequence_content PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/sequence_content/camera_take.h
        include/ludus/content/sequence_content/sequence_content.h
        include/ludus/content/sequence_content/sequence_edit.h)
target_link_libraries(ludus_sequence_content
    PUBLIC Ludus::Content Ludus::ContentIdentity Ludus::FoundationContainers Ludus::FoundationIdentity
        Ludus::FoundationParsing Ludus::GameplaySequencer
    PRIVATE Ludus::FoundationGeometry Ludus::FoundationParsingJson Ludus::PhysicalCameraSource Ludus::SequenceFormat)
ludus_apply_project_defaults(ludus_sequence_content)

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_sequence_content_tests tests/camera_take_tests.cpp tests/sequence_content_tests.cpp
        tests/sequence_edit_tests.cpp)
    target_link_libraries(ludus_sequence_content_tests PRIVATE Ludus::SequenceContent Ludus::SequenceFormat
        Ludus::FoundationFilesystem Catch2::Catch2WithMain)
    target_compile_definitions(ludus_sequence_content_tests PRIVATE
        "LUDUS_CAMERA_TAKE_FIXTURE_DIR=\"${PROJECT_SOURCE_DIR}/tests/fixtures/camera_take\"")
    ludus_apply_project_defaults(ludus_sequence_content_tests)
    ludus_enable_test_exceptions(ludus_sequence_content_tests)
    add_test(NAME ludus_sequence_content_tests COMMAND ludus_sequence_content_tests)
    set_tests_properties(ludus_sequence_content_tests PROPERTIES LABELS "unit;content;sequencer" TIMEOUT 60)

    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    set(ludus_camera_take_fixture "${PROJECT_SOURCE_DIR}/tests/fixtures/camera_take/handheld-dolly.camera-take.json")
    add_custom_target(ludus_generate_camera_take
        COMMAND Python3::Interpreter "${PROJECT_SOURCE_DIR}/scripts/python/make_camera_take.py"
            "${ludus_camera_take_fixture}"
        VERBATIM)
    add_test(NAME ludus_camera_take_fixture_current
        COMMAND Python3::Interpreter "${PROJECT_SOURCE_DIR}/scripts/python/make_camera_take.py"
            "${ludus_camera_take_fixture}" --check)
    set_tests_properties(ludus_camera_take_fixture_current PROPERTIES
        LABELS "unit;content;sequencer;generated-source" TIMEOUT 30)
endif()
