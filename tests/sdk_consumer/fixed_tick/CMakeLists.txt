cmake_minimum_required(VERSION 3.29)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(LudusSdkFixedTick LANGUAGES CXX)
    find_package(Ludus CONFIG REQUIRED COMPONENTS GameplayWorld)
    enable_testing()
endif()

add_executable(ludus_sdk_fixed_tick trace.cpp)
target_link_libraries(ludus_sdk_fixed_tick PRIVATE Ludus::GameplayWorld)
ludus_apply_app_policy(ludus_sdk_fixed_tick)
set_target_properties(ludus_sdk_fixed_tick PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ludus_sdk_fixed_tick PRIVATE
    "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall;-Wextra;-Wpedantic;-Werror>"
    "$<$<CXX_COMPILER_ID:MSVC>:/W4;/WX>")
add_test(NAME ludus_sdk_fixed_tick COMMAND ludus_sdk_fixed_tick)
set_tests_properties(ludus_sdk_fixed_tick PROPERTIES LABELS "sdk;world" TIMEOUT 30)
