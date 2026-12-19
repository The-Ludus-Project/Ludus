cmake_minimum_required(VERSION 3.29)
project(raster_baseline LANGUAGES CXX)

find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer)
find_package(Qt6 REQUIRED COMPONENTS Core Gui)
add_executable(raster_capture capture.cpp)
target_compile_features(raster_capture PRIVATE cxx_std_23)
set_target_properties(raster_capture PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(raster_capture PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_link_libraries(raster_capture PRIVATE Ludus::GraphicsRenderer Qt6::Core Qt6::Gui)
option(RASTER_CAPTURE_PIXEL_GRID "Build the windowed Metal fixture staged by pixel_grid.py" OFF)
if(APPLE AND RASTER_CAPTURE_PIXEL_GRID)
    enable_language(OBJCXX)
    target_compile_definitions(raster_capture PRIVATE RASTER_CAPTURE_PIXEL_GRID=1)
    target_sources(raster_capture PRIVATE pixel_grid.mm)
    set_target_properties(raster_capture PROPERTIES
        MACOSX_BUNDLE ON INSTALL_RPATH "@executable_path/.;@executable_path/../Frameworks"
        OBJCXX_STANDARD 23 OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF)
    target_link_libraries(raster_capture PRIVATE Ludus::Platform "-framework AppKit")
    ludus_compile_renderer_shaders(TARGET raster_capture SHADERS renderer_composite renderer_flat)
    # pixel_grid.py stages the two project graphs beside this standalone consumer.
    foreach(mode IN ITEMS bypass palette)
        ludus_compile_render_graph(TARGET raster_capture NAME ${mode}
            MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/${mode}/main.lushader.json" RUNTIME_PACKAGE)
        install(FILES "${${mode}_RUNTIME_PACKAGE}" "${${mode}_RUNTIME_PACKAGE}.resources.json"
            DESTINATION raster_capture.app/Contents/Resources)
    endforeach()
    install(TARGETS raster_capture BUNDLE DESTINATION .)
    ludus_install_denoiser_runtime(TARGET raster_capture DESTINATION raster_capture.app/Contents/MacOS)
else()
    ludus_compile_renderer_shaders(TARGET raster_capture SHADERS renderer_composite)
    install(TARGETS raster_capture RUNTIME DESTINATION .)
    ludus_install_denoiser_runtime(TARGET raster_capture DESTINATION .)
endif()
