cmake_minimum_required(VERSION 3.29)
project(static_groom LANGUAGES CXX)

find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer SceneCook FoundationParsingJson
    FoundationThreading FoundationTime)
add_executable(groom_capture capture.cpp)
target_compile_features(groom_capture PRIVATE cxx_std_23)
set_target_properties(groom_capture PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(groom_capture PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_link_libraries(groom_capture PRIVATE Ludus::GraphicsRenderer Ludus::SceneCook
    Ludus::FoundationParsingJson Ludus::FoundationThreading Ludus::FoundationTime)
ludus_compile_renderer_shaders(TARGET groom_capture SHADERS
    renderer_flat renderer_reference_strand renderer_reference_reduce)
