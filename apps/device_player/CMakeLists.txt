# Play on Device: the player of a prepared package (scripts/python/ludus_tools/device_package.py) on
# an iPad or an Android device.
# See docs/architecture/playable-world-workflow.md, "Play on Device".
if(WIN32 OR EMSCRIPTEN)
    return()
endif()

# Package admission and the touch camera. No GPU work and no shaders, so every Unix desktop build tests them.
add_library(ludus_device_package STATIC device_package.cpp package_files.cpp device_camera.cpp)
target_include_directories(ludus_device_package PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_device_package
    PUBLIC Ludus::FoundationContainers Ludus::FoundationFilesystem Ludus::FoundationMath Ludus::FoundationParsingJson
        Ludus::FoundationStrings Ludus::GraphicsRenderer Ludus::Input Ludus::Resources
    PRIVATE Ludus::Content Ludus::FoundationHash Ludus::RenderGraphFormat Ludus::SceneFormat)
ludus_apply_project_defaults(ludus_device_package)

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_device_package_tests tests/device_package_tests.cpp tests/device_camera_tests.cpp)
    target_link_libraries(ludus_device_package_tests PRIVATE ludus_device_package ludus_test_files Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_device_package_tests)
    ludus_enable_test_exceptions(ludus_device_package_tests)
    add_test(NAME ludus_device_package_tests COMMAND ludus_device_package_tests)
    set_tests_properties(ludus_device_package_tests PROPERTIES LABELS "unit;mobile" TIMEOUT 60)
endif()

# The player draws with Metal on Apple platforms and with Vulkan on Android and Linux. Desktop builds with shader tools
# make the reference images; the iPad and Android apps link the same library.
if(NOT LUDUS_MOBILE_DEVICE_PLAYER AND NOT LUDUS_BUILD_SHADER_WORKER
        AND NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LUDUS_SLANG_COMPILER AND LUDUS_SPIRV_VALIDATOR))
    return()
endif()
add_library(ludus_device_renderer STATIC device_renderer.cpp device_player.cpp device_frame.cpp)
target_link_libraries(ludus_device_renderer
    PUBLIC ludus_cooked_scene ludus_device_package Ludus::GraphicsRenderer Ludus::GraphicsRhi Ludus::Platform
    PRIVATE Ludus::FoundationLogging Ludus::FoundationThreading Ludus::FoundationTime Ludus::RenderGraphFormat)
ludus_apply_project_defaults(ludus_device_renderer)
ludus_compile_renderer_shaders(TARGET ludus_device_renderer SHADERS renderer_flat renderer_composite)
# Engine Raster names the World interface this player supplies (IsDeviceGraphInterface).
get_property(device_graph GLOBAL PROPERTY LUDUS_DEFAULT_RENDER_GRAPH_DIR)
ludus_compile_render_graph(TARGET ludus_device_renderer NAME player_raster MANIFEST "${device_graph}/main.lushader.json")

if(LUDUS_MOBILE_DEVICE_PLAYER)
    if(ANDROID)
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/AndroidPlayer.cmake")
    else()
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/IosPlayer.cmake")
    endif()
    return()
endif()

add_executable(ludus_device_frame_capture device_frame_capture.cpp)
target_link_libraries(ludus_device_frame_capture PRIVATE ludus_device_renderer Ludus::FoundationLogging
    Ludus::FoundationThreading Ludus::FoundationTime)
ludus_apply_project_defaults(ludus_device_frame_capture)
