cmake_minimum_required(VERSION 3.29)
project(LudusMetalCaptureConsumer LANGUAGES CXX)

# G2 standalone fixture: an installed-SDK application captures its own Metal frames to
# .gputrace documents. Guide: docs/architecture/graphics-debugging.md, "Metal on macOS".
if(NOT APPLE)
    message(FATAL_ERROR "The Metal capture fixture requires macOS")
endif()

find_package(Ludus CONFIG REQUIRED)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)

add_executable(ludus_metal_capture_consumer main.cpp)
target_link_libraries(ludus_metal_capture_consumer PRIVATE
    Ludus::Content Ludus::GraphicsRhi Ludus::FoundationThreading Ludus::FoundationTime)
target_compile_features(ludus_metal_capture_consumer PRIVATE cxx_std_23)
set_target_properties(ludus_metal_capture_consumer PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_metal_capture_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
set(LUDUS_CAPTURE_FIXTURE_SHADER "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/diagnostic.lusl"
    CACHE FILEPATH "Authored diagnostic.lusl for the detached capture fixture")
get_filename_component(shader_name "${LUDUS_CAPTURE_FIXTURE_SHADER}" NAME)
if(NOT shader_name STREQUAL "diagnostic.lusl")
    message(FATAL_ERROR "Set LUDUS_CAPTURE_FIXTURE_SHADER to a file named diagnostic.lusl")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${LUDUS_CAPTURE_FIXTURE_SHADER}")
file(SHA256 "${LUDUS_CAPTURE_FIXTURE_SHADER}" authored_digest)
target_compile_definitions(ludus_metal_capture_consumer PRIVATE "LUDUS_CAPTURE_AUTHORED_SHA256=\"${authored_digest}\"")
ludus_compile_shader(TARGET ludus_metal_capture_consumer NAME diagnostic
    SOURCE "${LUDUS_CAPTURE_FIXTURE_SHADER}"
    VERTEX VertexMain FRAGMENT FragmentMain)

enable_testing()
add_test(NAME ludus_installed_metal_capture COMMAND
    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/verify.py"
    "$<TARGET_FILE:ludus_metal_capture_consumer>" "${CMAKE_CURRENT_BINARY_DIR}/artifacts"
    "${LUDUS_CAPTURE_FIXTURE_SHADER}" "${CMAKE_CURRENT_BINARY_DIR}/ludus-shaders/ludus_metal_capture_consumer/diagnostic"
    "${Ludus_DIR}/../../../share/Ludus/LudusSdkManifest.json")
# The first trace a process writes takes seconds; the fixture writes two in one run.
set_tests_properties(ludus_installed_metal_capture PROPERTIES TIMEOUT 240)
