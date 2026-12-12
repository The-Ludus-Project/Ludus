# Built-in World provider: the Qt-free GameApi module that plays an Editor-prepared World through GameHost
# (docs/decisions/0028-hosted-world-presentation.md). GameHost loads it like a project's gameplay module and
# draws its RenderFrame snapshots through Engine Raster. See docs/architecture/playable-world-workflow.md.

add_library(ludus_world_provider MODULE world_provider.cpp)
target_link_libraries(ludus_world_provider PRIVATE
    Ludus::GameApi
    Ludus::GameplayPlayableWorld
    Ludus::FoundationFilesystem
    Ludus::FoundationMath
    Ludus::FoundationParsingJson)
target_compile_definitions(ludus_world_provider PRIVATE
    LUDUS_WORLD_PROVIDER_IDENTITY="${LUDUS_GAME_COMPATIBILITY_IDENTITY}")
set_target_properties(ludus_world_provider PROPERTIES
    PREFIX ""
    OUTPUT_NAME "ludus_world_provider"
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(ludus_world_provider PRIVATE "LINKER:--exclude-libs,ALL")
endif()
if(WIN32)
    ludus_configure_win32_target(ludus_world_provider)
endif()
ludus_apply_project_defaults(ludus_world_provider)

# A native game module is a shared library, so every static library member it loads must be
# position-independent (see the root CMakeLists.txt). Decoding a prepared World loads members of these
# libraries, in addition to the ones the root already builds that way; the renderer contributes only its
# position-independent probe-grid object. Keep the provider off logging, profiling, threading, RHI and the
# rest of the renderer: their thread-local state cannot be linked into a shared library on Linux.
if(NOT EMSCRIPTEN)
    set_target_properties(ludus_content ludus_foundation_containers ludus_foundation_filesystem ludus_foundation_hash
        ludus_foundation_strings ludus_resources ludus_gameplay_camera ludus_gameplay_playable_world
        ludus_gameplay_weather ludus_gameplay_world PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
