cmake_minimum_required(VERSION 3.29)
project(LudusOpticalFftConsumer LANGUAGES CXX)

if(NOT APPLE)
    message(FATAL_ERROR "The optical FFT capture fixture requires native Metal")
endif()

find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer FoundationFilesystem FoundationThreading FoundationTime Content)
add_executable(ludus_sdk_wave_fft capture.cpp)
ludus_apply_app_policy(ludus_sdk_wave_fft)
target_link_libraries(ludus_sdk_wave_fft PRIVATE
    Ludus::GraphicsRenderer Ludus::FoundationFilesystem Ludus::FoundationThreading Ludus::FoundationTime Ludus::Content)
ludus_compile_renderer_shaders(TARGET ludus_sdk_wave_fft SHADERS renderer_composite)
include(graph.cmake)
ludus_compile_wave_fft_capture(ludus_sdk_wave_fft)

enable_testing()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/captures")
add_test(NAME ludus_sdk_metal_optical_fft COMMAND ludus_sdk_wave_fft "${CMAKE_CURRENT_BINARY_DIR}/captures")
set_tests_properties(ludus_sdk_metal_optical_fft PROPERTIES TIMEOUT 600)
