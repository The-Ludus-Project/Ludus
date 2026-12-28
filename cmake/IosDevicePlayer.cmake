# The iOS and iPadOS closure of the Play on Device player (apps/device_player): Foundation, Content, Resources,
# Platform, the Metal RHI and Renderer. It installs no SDK and builds no tests; the desktop build tests the player's
# portable library. See docs/architecture/playable-world-workflow.md, "Play on Device".
set(LUDUS_BUILD_TESTS OFF)
enable_language(C)
enable_language(OBJCXX)
set(CMAKE_OBJCXX_STANDARD 23)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_EXTENSIONS OFF)
# A cross build runs these host tools; it compiles neither of them.
foreach(tool LUDUS_SLANG_COMPILER LUDUS_SPIRV_CROSS LUDUS_LUSLC)
    if(NOT ${tool} OR NOT EXISTS "${${tool}}")
        message(FATAL_ERROR
            "The device player needs ${tool}. From the repository root, run `./scripts/shader-probe bootstrap`, "
            "`./scripts/bootstrap-spirv-cross` and `./scripts/bootstrap-luslc`, then configure again.")
    endif()
endforeach()
# Open Image Denoise ships no iOS library.
set(LUDUS_ENABLE_OIDN OFF CACHE BOOL "Open Image Denoise has no iOS release" FORCE)

foreach(module base memory hash identity strings containers filesystem threading math geometry time logging profiling)
    add_subdirectory(modules/foundation/${module})
endforeach()
add_subdirectory(third_party/yyjson)
add_subdirectory(modules/foundation/parsing)
add_subdirectory(modules/input)
add_subdirectory(modules/content)
add_subdirectory(modules/content/scene_format)
add_subdirectory(modules/content/render_graph_format)
add_subdirectory(modules/content/foliage_format)
add_subdirectory(modules/content/foliage_pages)
add_subdirectory(modules/runtime/resources)
add_subdirectory(modules/platform)
add_subdirectory(modules/graphics/rhi)
add_subdirectory(modules/graphics/renderer)
add_subdirectory(apps/mobile)
add_subdirectory(apps/cooked_scene)
add_subdirectory(apps/device_player)
