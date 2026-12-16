# Private presentation subset used by the static mobile host and its host-side
# replay test. The SDK RHI remains on its existing desktop and browser backends.
add_library(ludus_mobile_surface_fixture STATIC surface_retirement.cpp)
target_include_directories(ludus_mobile_surface_fixture PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_mobile_surface_fixture PUBLIC Ludus::FoundationContainers)
ludus_apply_project_defaults(ludus_mobile_surface_fixture)

if(NOT LUDUS_MOBILE_HOST)
    return()
endif()

option(LUDUS_MOBILE_CLEAR_ONLY "Run the graphics fixture with clear frames only" OFF)
option(LUDUS_MOBILE_FIFO_TWO_IMAGES "Request two Android FIFO images when allowed" OFF)
target_compile_definitions(ludus_mobile_surface_fixture PRIVATE
    LUDUS_MOBILE_CLEAR_ONLY=$<BOOL:${LUDUS_MOBILE_CLEAR_ONLY}>
    LUDUS_MOBILE_FIFO_TWO_IMAGES=$<BOOL:${LUDUS_MOBILE_FIFO_TWO_IMAGES}>)

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    enable_language(OBJCXX)
    set_target_properties(ludus_mobile_surface_fixture PROPERTIES
        OBJCXX_STANDARD 23 OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF)
    target_sources(ludus_mobile_surface_fixture PRIVATE metal_fixture.mm)
    target_compile_options(ludus_mobile_surface_fixture PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc;-fno-objc-exceptions>")
    target_link_libraries(ludus_mobile_surface_fixture PRIVATE Ludus::FoundationTime "-framework Metal" "-framework QuartzCore")
elseif(ANDROID)
    find_program(LUDUS_MOBILE_GLSLC NAMES glslc REQUIRED NO_CMAKE_FIND_ROOT_PATH NO_DEFAULT_PATH
        PATHS "${CMAKE_ANDROID_NDK}/shader-tools/${ludus_ndk_host}")
    foreach(stage IN ITEMS fixture.vert fixture.frag play.vert play.frag)
        add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${stage}.inc"
            COMMAND "${LUDUS_MOBILE_GLSLC}" --target-env=vulkan1.1 -mfmt=c
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${stage}"
                -o "${CMAKE_CURRENT_BINARY_DIR}/${stage}.inc"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${stage}"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/play_layout.h"
            VERBATIM)
        target_sources(ludus_mobile_surface_fixture PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${stage}.inc")
    endforeach()
    target_sources(ludus_mobile_surface_fixture PRIVATE vulkan_device.cpp vulkan_fixture.cpp vulkan_targets.cpp)
    target_include_directories(ludus_mobile_surface_fixture PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_definitions(ludus_mobile_surface_fixture PUBLIC VK_USE_PLATFORM_ANDROID_KHR)
    target_link_libraries(ludus_mobile_surface_fixture PRIVATE Ludus::FoundationTime android vulkan)
    set_target_properties(ludus_mobile_surface_fixture PROPERTIES LUDUS_ALLOW_PARTIAL_INITIALIZERS ON)
endif()

option(LUDUS_MOBILE_DRIVER_CHECKS "Check packaged mobile shader bytes at startup" OFF)
if(LUDUS_MOBILE_DRIVER_CHECKS)
    include(qualification/DriverChecks.cmake)
endif()
