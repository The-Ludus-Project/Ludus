cmake_minimum_required(VERSION 3.29)
project(LudusAudioConsumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(Ludus CONFIG REQUIRED COMPONENTS
    Audio AudioContent FoundationMath FoundationThreading FoundationTime Midi)
add_executable(ludus_audio_consumer ../audio.cpp)
target_link_libraries(ludus_audio_consumer PRIVATE Ludus::AudioContent)
target_compile_definitions(ludus_audio_consumer PRIVATE LUDUS_SDK_AUDIO_STANDALONE=1)
target_compile_options(ludus_audio_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
ludus_apply_app_policy(ludus_audio_consumer)

if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
    enable_testing()
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../../examples/audio-content" audio-content)
endif()

add_executable(ludus_midi_consumer midi.cpp)
target_link_libraries(ludus_midi_consumer PRIVATE Ludus::Midi)
target_compile_definitions(ludus_midi_consumer PRIVATE LUDUS_SDK_MIDI_STANDALONE=1)
ludus_apply_app_policy(ludus_midi_consumer)
add_test(NAME installed_midi COMMAND ludus_midi_consumer)

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
find_program(MIDI_TOOL ludus-midi REQUIRED NO_DEFAULT_PATH PATHS "${Ludus_DIR}/../../../bin")
add_test(NAME installed_midi_render COMMAND "${Python3_EXECUTABLE}" -O
    "${CMAKE_CURRENT_SOURCE_DIR}/render_midi.py" "${MIDI_TOOL}")

# The command and its library publish from any host. Killing it mid-write needs POSIX signals.
if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
    add_executable(ludus_midi_publish midi_publish.cpp)
    target_link_libraries(ludus_midi_publish PRIVATE Ludus::Midi Ludus::AudioContent Ludus::FoundationThreading
        Ludus::FoundationTime Ludus::FoundationMath)
    ludus_apply_app_policy(ludus_midi_publish)
    set(_package_arguments)
    if(LUDUS_AUDIO_CONTENT_VALIDATOR)
        set(_package_arguments "${LUDUS_AUDIO_CONTENT_VALIDATOR}" "$<TARGET_FILE:audio_content_sample>")
    endif()
    add_test(NAME installed_midi_import COMMAND "${Python3_EXECUTABLE}" -O
        "${CMAKE_CURRENT_SOURCE_DIR}/import_midi.py" "${MIDI_TOOL}" "$<TARGET_FILE:ludus_midi_publish>"
        ${_package_arguments})
endif()
