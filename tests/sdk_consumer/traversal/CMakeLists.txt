cmake_minimum_required(VERSION 3.29)
project(LudusTraversalConsumer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Ludus CONFIG REQUIRED COMPONENTS GameplayTraversal GameplayCamera)

enable_testing()
add_executable(ludus_sdk_traversal_replay replay.cpp)
target_link_libraries(ludus_sdk_traversal_replay PRIVATE Ludus::GameplayTraversal Ludus::GameplayCamera)
ludus_apply_app_policy(ludus_sdk_traversal_replay)
add_test(NAME ludus_sdk_traversal_replay COMMAND ludus_sdk_traversal_replay)
set_tests_properties(ludus_sdk_traversal_replay PROPERTIES TIMEOUT 30)
add_executable(ludus_sdk_traversal_jump_replay jump_replay.cpp)
target_link_libraries(ludus_sdk_traversal_jump_replay PRIVATE Ludus::GameplayTraversal)
ludus_apply_app_policy(ludus_sdk_traversal_jump_replay)
add_test(NAME ludus_sdk_traversal_jump_replay COMMAND ludus_sdk_traversal_jump_replay)
set_tests_properties(ludus_sdk_traversal_jump_replay PROPERTIES TIMEOUT 30)

# Package both replays and run them from a fresh extraction, away from the SDK prefix and build tree.
install(TARGETS ludus_sdk_traversal_replay ludus_sdk_traversal_jump_replay RUNTIME DESTINATION bin)
set(CPACK_PACKAGE_NAME LudusTraversalFixture)
set(CPACK_PACKAGE_FILE_NAME ludus-traversal-fixture)
set(CPACK_GENERATOR TGZ)
include(CPack)
add_test(NAME ludus_sdk_traversal_package
    COMMAND "${CMAKE_COMMAND}" -DCPACK_COMMAND=${CMAKE_CPACK_COMMAND}
        -DBUILD_DIRECTORY=${CMAKE_BINARY_DIR} -DCHECK_DIRECTORY=${CMAKE_BINARY_DIR}/package-check
        -DPACKAGE=ludus-traversal-fixture.tar.gz -DEXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}
        "-DPROGRAMS=ludus_sdk_traversal_replay;ludus_sdk_traversal_jump_replay"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/verify_package.cmake")
set_tests_properties(ludus_sdk_traversal_package PROPERTIES TIMEOUT 60)

if(APPLE AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    enable_language(OBJCXX)
    find_library(appkit AppKit REQUIRED)
    add_executable(ludus_sdk_traversal main.mm)
    set_target_properties(ludus_sdk_traversal PROPERTIES
        OBJCXX_STANDARD 23 OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF)
    target_link_libraries(ludus_sdk_traversal PRIVATE Ludus::GameplayTraversal Ludus::GameplayCamera "${appkit}")
    target_compile_options(ludus_sdk_traversal PRIVATE -fobjc-arc -Wall -Wextra -Wpedantic -Werror)
    ludus_apply_app_policy(ludus_sdk_traversal)
    add_test(NAME ludus_sdk_traversal_window COMMAND ludus_sdk_traversal --verify-window)
    set_tests_properties(ludus_sdk_traversal_window PROPERTIES TIMEOUT 30)
endif()
