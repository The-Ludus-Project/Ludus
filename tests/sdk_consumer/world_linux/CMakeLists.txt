cmake_minimum_required(VERSION 3.29)
project(WorldLinuxPackage LANGUAGES CXX)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$"
   OR NOT CMAKE_BUILD_TYPE STREQUAL "Release" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "Configure with Linux x86-64 Clang and -DCMAKE_BUILD_TYPE=Release.")
endif()
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
find_package(Ludus CONFIG REQUIRED COMPONENTS Platform GraphicsRenderer GameplayWorld ProceduralEnvironment PhysicsFluid Audio Resources)
if(NOT Ludus_BUILD_FLAVOR STREQUAL "Release")
    message(FATAL_ERROR "Select a Linux Release SDK with -DLudus_DIR.")
endif()

option(LUDUS_WARNINGS_AS_ERRORS "Treat app warnings as errors" ON)
option(LUDUS_WORLD_CRASH_CAPTURE "Package a private Crashpad handler and matching symbols" OFF)
option(LUDUS_WORLD_DEFAULT_STACK_CONTROL "Qualification only: leave Crashpad's signal stack unchanged" OFF)
if(LUDUS_WORLD_DEFAULT_STACK_CONTROL AND NOT LUDUS_WORLD_CRASH_QUALIFICATION)
    message(FATAL_ERROR "Use the default stack control only with LUDUS_WORLD_CRASH_QUALIFICATION.")
endif()
get_filename_component(source_root "../../.." ABSOLUTE)
function(ludus_apply_project_defaults target)
    ludus_apply_app_policy(${target})
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic
        "-fmacro-prefix-map=${source_root}/="
        "-fdebug-prefix-map=${source_root}/=./")
    set_property(TARGET ${target} PROPERTY COMPILE_WARNING_AS_ERROR "${LUDUS_WARNINGS_AS_ERRORS}")
    if(LUDUS_WORLD_CRASH_CAPTURE)
        target_compile_options(${target} PRIVATE -gline-tables-only)
    endif()
endfunction()

set(LUDUS_BUILD_WORLD_DEMO ON)
add_subdirectory(../../../apps/world_demo player)
target_link_options(ludus_world_demo PRIVATE -fuse-ld=lld -Wl,--build-id=sha1 -Wl,--as-needed)
install(TARGETS ludus_world_demo RUNTIME DESTINATION bin)
get_filename_component(sdk_data "${Ludus_SDK_MANIFEST}" DIRECTORY)
install(DIRECTORY "${sdk_data}/licenses/" DESTINATION licenses)
install(FILES ../../../cmake/sdk/THIRD_PARTY_NOTICES.md DESTINATION . RENAME NOTICE.txt)
find_program(STRIP_TOOL NAMES llvm-strip strip REQUIRED)
install(CODE "execute_process(COMMAND \"${STRIP_TOOL}\" --strip-all \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/ludus_world_demo\" COMMAND_ERROR_IS_FATAL ANY)")
if(LUDUS_WORLD_CRASH_CAPTURE)
    enable_language(C ASM)
endif()
include(../world_crash/WorldCrash.cmake)
if(NOT LUDUS_WORLD_CRASH_CAPTURE)
    return()
endif()

# Use Crashpad's pthread entry wrapper even for threads created before main.
# Its allocator and destructor must agree on the increased stack size.
set_property(TARGET crashpad_compat PROPERTY SYSTEM TRUE)
if(NOT LUDUS_WORLD_DEFAULT_STACK_CONTROL)
    set_property(SOURCE "${ludus_crashpad_source_SOURCE_DIR}/external/crashpad/client/crashpad_client_linux.cc"
        TARGET_DIRECTORY crashpad_client APPEND PROPERTY COMPILE_OPTIONS
        "-DLUDUS_CRASHPAD_STACK_OVERRIDE=1" "-include${CMAKE_CURRENT_SOURCE_DIR}/signal_stack.h")
endif()
add_library(world_thread_stack OBJECT
    "${ludus_crashpad_source_SOURCE_DIR}/external/crashpad/client/pthread_create_linux.cc")
target_link_libraries(world_thread_stack PRIVATE crashpad::interface)
target_sources(ludus_world_demo PRIVATE crash_reporting.cpp)
target_link_libraries(ludus_world_demo PRIVATE world_thread_stack crashpad::client crashpad::interface
    ludus_editor_crash_diagnostics Ludus::FoundationTime)
target_include_directories(ludus_world_demo PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../world_crash"
    "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../../apps/editor/src")
target_compile_definitions(ludus_world_demo PRIVATE LUDUS_WORLD_CRASH_CAPTURE=1)
add_dependencies(ludus_world_demo ludus_crash_handler)
install(TARGETS ludus_crash_handler RUNTIME DESTINATION bin)
foreach(notice IN LISTS ludus_crash_notices)
    string(REPLACE "/" "-" notice_name "${notice}")
    install(FILES "${ludus_crashpad_source_SOURCE_DIR}/${notice}"
        DESTINATION licenses RENAME "${notice_name}.txt")
endforeach()
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
install(CODE "
    execute_process(COMMAND \"${STRIP_TOOL}\" --strip-all \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/ludus_crash_handler\" COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND \"${Python3_EXECUTABLE}\" \"${CMAKE_CURRENT_SOURCE_DIR}/retain.py\"
        \"$<TARGET_FILE:ludus_world_demo>\" \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}\"
        \"${CMAKE_CURRENT_BINARY_DIR}/symbols\" COMMAND_ERROR_IS_FATAL ANY)")
