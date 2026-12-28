cmake_minimum_required(VERSION 3.29)
project(WorldDemoPackage LANGUAGES CXX)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    message(FATAL_ERROR "Build this standalone World demo package with the native macOS SDK.")
endif()
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Ludus CONFIG REQUIRED COMPONENTS Platform GraphicsRenderer GameplayWorld ProceduralEnvironment PhysicsFluid Audio Resources)

option(LUDUS_WARNINGS_AS_ERRORS "Treat app warnings as errors" ON)
function(ludus_apply_project_defaults target)
    ludus_apply_app_policy(${target})
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    set_property(TARGET ${target} PROPERTY COMPILE_WARNING_AS_ERROR "${LUDUS_WARNINGS_AS_ERRORS}")
endfunction()

option(LUDUS_WORLD_CRASH_CAPTURE "Package a private Crashpad handler and matching symbols" OFF)
if(LUDUS_WORLD_CRASH_CAPTURE)
    enable_language(C OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 23)
    set(CMAKE_OBJCXX_EXTENSIONS OFF)
endif()
set(LUDUS_BUILD_WORLD_DEMO ON)
add_subdirectory(../../../apps/world_demo player)
set_target_properties(ludus_world_demo PROPERTIES MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_GUI_IDENTIFIER org.ludus.world-demo
    BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "@executable_path/../Frameworks")
set(contents ludus_world_demo.app/Contents)
install(TARGETS ludus_world_demo BUNDLE DESTINATION .)
ludus_install_denoiser_runtime(TARGET ludus_world_demo DESTINATION "${contents}/Frameworks")
if(Ludus_ENABLE_OIDN)
    install(DIRECTORY "${Ludus_DENOISER_RUNTIME_DIRECTORY}/../share/Ludus/licenses/OpenImageDenoise"
        DESTINATION "${contents}/Resources/licenses")
endif()

include(../world_crash/WorldCrash.cmake)
if(NOT LUDUS_WORLD_CRASH_CAPTURE)
    return()
endif()
target_sources(ludus_world_demo PRIVATE crash_reporting.mm)
target_include_directories(ludus_world_demo PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../world_crash" "${CMAKE_CURRENT_BINARY_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../apps/editor/src")
target_compile_definitions(ludus_world_demo PRIVATE LUDUS_WORLD_CRASH_CAPTURE=1)
target_compile_options(ludus_world_demo PRIVATE -g -fno-omit-frame-pointer)
target_link_libraries(ludus_world_demo PRIVATE ludus_editor_crash_capture ludus_editor_crash_diagnostics
    Ludus::FoundationTime "-framework Foundation")
add_dependencies(ludus_world_demo ludus_crash_handler)

install(TARGETS ludus_crash_handler RUNTIME DESTINATION "${contents}/MacOS")
foreach(notice IN LISTS ludus_crash_notices)
    string(REPLACE "/" "-" notice_name "${notice}")
    install(FILES "${ludus_crashpad_source_SOURCE_DIR}/${notice}"
        DESTINATION "${contents}/Resources/crash-reporting-licenses" RENAME "${notice_name}.txt")
endforeach()
find_program(DSYMUTIL dsymutil REQUIRED)
install(CODE "execute_process(COMMAND \"${DSYMUTIL}\" \"$<TARGET_FILE:ludus_world_demo>\"
    -o \"\${CMAKE_INSTALL_PREFIX}/ludus_world_demo.app.dSYM\" COMMAND_ERROR_IS_FATAL ANY)")
