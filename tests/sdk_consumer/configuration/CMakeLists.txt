cmake_minimum_required(VERSION 3.29)
project(LudusConfigurationQualification LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Ludus CONFIG REQUIRED COMPONENTS FoundationConfigJson RuntimeConfiguration FoundationTime)

add_executable(configuration_startup startup.cpp)
target_link_libraries(configuration_startup PRIVATE Ludus::FoundationConfigJson Ludus::RuntimeConfiguration
    Ludus::FoundationMemory Ludus::FoundationParsingJson Ludus::FoundationTime)
ludus_apply_app_policy(configuration_startup)
if(MSVC)
    target_compile_options(configuration_startup PRIVATE /W4 /WX)
else()
    target_compile_options(configuration_startup PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
if(EMSCRIPTEN)
    target_link_options(configuration_startup PRIVATE -g0 -Werror -sMODULARIZE=1 -sEXPORTED_RUNTIME_METHODS=callMain
        -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sALLOW_MEMORY_GROWTH=1)
    set_target_properties(configuration_startup PROPERTIES SUFFIX ".js")
elseif(TARGET Ludus::GameHost)
    # Use the same gameplay counter as Editor Play, rebuilt against the installed SDK's identity.
    add_executable(configuration_host "${CMAKE_CURRENT_SOURCE_DIR}/../../../apps/game_host/main.cpp")
    target_link_libraries(configuration_host PRIVATE Ludus::GameHost)
    ludus_apply_app_policy(configuration_host)
    add_library(configuration_game MODULE
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../modules/runtime/game_host/tests/fixture_module.cpp")
    find_package(Threads REQUIRED)
    target_link_libraries(configuration_game PRIVATE Ludus::GameApi Threads::Threads)
    target_compile_definitions(configuration_game PRIVATE LUDUS_FIXTURE_VARIANT=A
        "LUDUS_FIXTURE_IDENTITY=\"${Ludus_SDK_IDENTITY}\"")
    set_target_properties(configuration_game PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
    ludus_apply_app_policy(configuration_game)
endif()
