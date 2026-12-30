# Standalone installed-SDK consumer for in-focus camera aperture diffraction (#3803).
# Cooks the Wave Tracing render graph separately using the installed SDK and runs
# CameraApertureGpuSession on Metal, verifying bypass, CPU/GPU parity at two resolutions,
# history reset on pupil edits and resize, and rejection of unsupported configurations.
cmake_minimum_required(VERSION 3.29)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(LudusWaveCameraApertureConsumer LANGUAGES CXX)
    find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer FoundationFilesystem FoundationLogging
        FoundationMath FoundationThreading FoundationTime)
    enable_testing()
endif()
if(APPLE)
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"metal\"]")
else()
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"spirv\"]")
endif()

add_executable(ludus_sdk_wave_camera_aperture main.cpp)
target_compile_features(ludus_sdk_wave_camera_aperture PRIVATE cxx_std_23)
set_target_properties(ludus_sdk_wave_camera_aperture PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_sdk_wave_camera_aperture PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_link_libraries(ludus_sdk_wave_camera_aperture PRIVATE Ludus::GraphicsRenderer Ludus::FoundationFilesystem
    Ludus::FoundationLogging Ludus::FoundationMath Ludus::FoundationThreading Ludus::FoundationTime)
ludus_compile_renderer_shaders(TARGET ludus_sdk_wave_camera_aperture SHADERS
    renderer_composite wave_camera_aperture_psf wave_camera_aperture_convolve wave_camera_aperture_ensemble)

set(wave_template "${CMAKE_CURRENT_SOURCE_DIR}/../../../modules/graphics/renderer/render_graphs/wave_tracing")
set(wave_staged "${CMAKE_CURRENT_BINARY_DIR}/wave_tracing")
file(COPY "${wave_template}/" DESTINATION "${wave_staged}" PATTERN "*.in" EXCLUDE)
configure_file("${wave_template}/main.lushader.json.in" "${wave_staged}/main.lushader.json" @ONLY)
ludus_compile_render_graph(TARGET ludus_sdk_wave_camera_aperture NAME sdk_wave_camera_aperture
    MANIFEST "${wave_staged}/main.lushader.json" RUNTIME_PACKAGE)
cmake_path(GET sdk_wave_camera_aperture_RUNTIME_PACKAGE PARENT_PATH wave_package_directory)
cmake_path(GET sdk_wave_camera_aperture_RUNTIME_PACKAGE FILENAME wave_package_file)

add_test(NAME ludus_sdk_wave_camera_aperture COMMAND ludus_sdk_wave_camera_aperture
    "${wave_package_directory}" "${wave_package_file}")
set_tests_properties(ludus_sdk_wave_camera_aperture PROPERTIES TIMEOUT 210 SKIP_RETURN_CODE 77)
