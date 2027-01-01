add_executable(ludus_audio_content_demo "${PROJECT_SOURCE_DIR}/examples/audio-content/main.cpp"
    "${PROJECT_SOURCE_DIR}/examples/audio-content/resource_adapter.cpp")
target_link_libraries(ludus_audio_content_demo PRIVATE Ludus::AudioContent Ludus::Resources Ludus::FoundationLogging Ludus::FoundationMath ludus_audio_point_source_fixture)
ludus_apply_project_defaults(ludus_audio_content_demo)
if(LUDUS_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(_content_fixture "${CMAKE_CURRENT_BINARY_DIR}/content")
    add_test(NAME ludus_audio_content_fixture COMMAND Python3::Interpreter
        "${PROJECT_SOURCE_DIR}/examples/audio-content/generate_fixtures.py" "${_content_fixture}")
    set_tests_properties(ludus_audio_content_fixture PROPERTIES FIXTURES_SETUP audio_content LABELS "audio;content")
    add_test(NAME ludus_audio_content_demo COMMAND ludus_audio_content_demo --offline "${_content_fixture}")
    set_tests_properties(ludus_audio_content_demo PROPERTIES FIXTURES_REQUIRED audio_content LABELS "audio;content")
    add_test(NAME ludus_audio_content_package COMMAND Python3::Interpreter
        "${PROJECT_SOURCE_DIR}/tests/audio_content_package_tests.py" "$<TARGET_FILE:ludus_content_validate>"
        "$<TARGET_FILE:ludus_audio_transition_timing>")
    set_tests_properties(ludus_audio_content_package PROPERTIES LABELS "audio;content;packaging")
    add_test(NAME ludus_audio_point_source_package COMMAND Python3::Interpreter
        "${PROJECT_SOURCE_DIR}/examples/audio-content/verify_point_source_package.py"
        "$<TARGET_FILE:ludus_audio_content_demo>" "$<TARGET_FILE:ludus_content_validate>")
    set_tests_properties(ludus_audio_point_source_package PROPERTIES LABELS "audio;content;packaging")
endif()

if(LUDUS_BUILD_TESTS AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(_music_sample "${PROJECT_SOURCE_DIR}/examples/audio-content")
    set(_music_content "${CMAKE_CURRENT_BINARY_DIR}/transition-content")
    add_executable(ludus_audio_transition_timing "${_music_sample}/transition_timing.cpp")
    target_link_libraries(ludus_audio_transition_timing PRIVATE Ludus::AudioContent Ludus::FoundationMath)
    ludus_apply_project_defaults(ludus_audio_transition_timing)
    add_test(NAME ludus_audio_transition_fixture COMMAND Python3::Interpreter
        "${_music_sample}/generate_transition_fixture.py" "${_music_content}")
    set_tests_properties(ludus_audio_transition_fixture PROPERTIES FIXTURES_SETUP music_transition LABELS "audio;content")
    add_test(NAME ludus_audio_transition_timing COMMAND Python3::Interpreter
        "${_music_sample}/verify_transition_capture.py" "$<TARGET_FILE:ludus_audio_transition_timing>"
        "${_music_content}" "${CMAKE_CURRENT_BINARY_DIR}/transition-replacement.wav")
    set_tests_properties(ludus_audio_transition_timing PROPERTIES FIXTURES_REQUIRED music_transition LABELS "audio;content;concurrency")

    set(_layering_content "${CMAKE_CURRENT_BINARY_DIR}/layering-content")
    set(_layering_evidence "${CMAKE_CURRENT_BINARY_DIR}/layering-evidence")
    add_executable(ludus_audio_shared_clock_layering "${_music_sample}/shared_clock_layering.cpp")
    target_link_libraries(ludus_audio_shared_clock_layering PRIVATE Ludus::AudioContent Ludus::FoundationMath)
    ludus_apply_project_defaults(ludus_audio_shared_clock_layering)
    add_test(NAME ludus_audio_layering_fixture COMMAND Python3::Interpreter
        "${_music_sample}/generate_layering_fixture.py" "${_layering_content}")
    set_tests_properties(ludus_audio_layering_fixture PROPERTIES FIXTURES_SETUP music_layering LABELS "audio;content")
    add_test(NAME ludus_audio_shared_clock_layering COMMAND Python3::Interpreter
        "${_music_sample}/verify_layering_capture.py" "$<TARGET_FILE:ludus_audio_shared_clock_layering>"
        "${_layering_content}" "${_layering_evidence}")
    set_tests_properties(ludus_audio_shared_clock_layering PROPERTIES FIXTURES_REQUIRED music_layering LABELS "audio;content;concurrency")

    # Publish original MIDI cues, interrupt and repair the import, then package and play the result.
    set(_midi_consumer "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/audio")
    add_executable(ludus_midi_publish "${_midi_consumer}/midi_publish.cpp")
    target_link_libraries(ludus_midi_publish PRIVATE Ludus::Midi Ludus::AudioContent Ludus::FoundationThreading
        Ludus::FoundationTime Ludus::FoundationMath)
    ludus_apply_project_defaults(ludus_midi_publish)
    add_test(NAME ludus_midi_import COMMAND Python3::Interpreter -O "${_midi_consumer}/import_midi.py"
        "$<TARGET_FILE:ludus-midi>" "$<TARGET_FILE:ludus_midi_publish>"
        "$<TARGET_FILE:ludus_content_validate>" "$<TARGET_FILE:ludus_audio_content_demo>")
    set_tests_properties(ludus_midi_import PROPERTIES LABELS "audio;content;midi;packaging" TIMEOUT 120)

    # Optional TVCG 29(8) phrase-identity check (intentionally outside the main C6 validation gate).
    option(LUDUS_BUILD_AUDIO_PHRASE_IDENTITY "Build the optional C6 phrase-identity check" OFF)
    if(LUDUS_BUILD_AUDIO_PHRASE_IDENTITY)
        add_executable(ludus_audio_phrase_identity "${_music_sample}/phrase_identity.cpp")
        target_link_libraries(ludus_audio_phrase_identity PRIVATE Ludus::AudioContent Ludus::FoundationMath)
        ludus_apply_project_defaults(ludus_audio_phrase_identity)
        add_test(NAME ludus_audio_phrase_identity COMMAND Python3::Interpreter
            "${_music_sample}/verify_phrase_identity.py" "$<TARGET_FILE:ludus_audio_phrase_identity>"
            "${CMAKE_CURRENT_BINARY_DIR}/phrase-identity-content"
            "${CMAKE_CURRENT_BINARY_DIR}/phrase-identity-evidence")
        set_tests_properties(ludus_audio_phrase_identity PROPERTIES LABELS "audio;content;optional")
    endif()
endif()
