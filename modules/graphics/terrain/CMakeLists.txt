# Ludus::GraphicsTerrain: terrain slice T2 static adapter (docs/modules/graphics/terrain.md). Prepares
# cooked Ludus::ContentTerrain pages into anchor-relative render patches with one shared 16-bit index
# pattern, and draws them through the portable raster profile with depth and a four-channel ordinary
# texture palette. The renderer_terrain_static recipe owns the shader; this target binds it by the
# recipe's generated slot table, and callers compile the recipe for their backend.
add_library(ludus_graphics_terrain STATIC
    src/terrain_patch_mesh.cpp
    src/terrain_lod_mesh.cpp
    src/terrain_lod_selection.cpp
    src/terrain_static_draws.cpp
    src/terrain_static_renderer.cpp)
add_library(Ludus::GraphicsTerrain ALIAS ludus_graphics_terrain)
set_target_properties(ludus_graphics_terrain PROPERTIES EXPORT_NAME GraphicsTerrain)
target_sources(ludus_graphics_terrain PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/graphics/terrain/terrain_patch_mesh.h
        include/ludus/graphics/terrain/terrain_lod.h
        include/ludus/graphics/terrain/terrain_static_renderer.h
)
target_link_libraries(ludus_graphics_terrain
    PUBLIC Ludus::ContentTerrain Ludus::GraphicsRhi Ludus::FoundationContainers Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_graphics_terrain)
# The adapter binds the recipe by its generated slot table; lowering needs only luslc.
ludus_generate_renderer_shader_slots(TARGET ludus_graphics_terrain SHADERS renderer_terrain_static)
install(TARGETS ludus_graphics_terrain EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    # The Lagazuoi DEM crop, the cook helpers and the T2 scenes with their oracles, shared by the CPU and GPU
    # suites; the installed-SDK browser consumer compiles the same sources (tests/sdk_consumer/terrain_static).
    add_library(ludus_graphics_terrain_test_fixtures OBJECT
        tests/terrain_test_fixtures.cpp tests/lagazuoi_600m.cpp tests/terrain_static_scenes.cpp
        tests/terrain_motion_precision.cpp)
    target_include_directories(ludus_graphics_terrain_test_fixtures PUBLIC tests)
    target_link_libraries(ludus_graphics_terrain_test_fixtures PUBLIC Ludus::GraphicsTerrain)
    ludus_apply_project_defaults(ludus_graphics_terrain_test_fixtures)
    add_executable(ludus_graphics_terrain_tests tests/terrain_patch_mesh_tests.cpp tests/terrain_lod_tests.cpp)
    target_link_libraries(ludus_graphics_terrain_tests
        PRIVATE ludus_graphics_terrain_test_fixtures Ludus::GraphicsTerrain Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_graphics_terrain_tests)
    ludus_enable_test_exceptions(ludus_graphics_terrain_tests)
    add_test(NAME ludus_graphics_terrain_tests COMMAND ludus_graphics_terrain_tests)
    set_tests_properties(ludus_graphics_terrain_tests PROPERTIES LABELS "unit;terrain;graphics" TIMEOUT 120)

    # T2 acceptance on a real device: required formats, indexed depth-tested draws and the palette, read back
    # and compared with a CPU ray-cast oracle over the same decoded pages.
    if(LUDUS_SLANG_COMPILER AND NOT EMSCRIPTEN AND (NOT WIN32 OR LUDUS_DXC_DIRECTORY))
        # world_budget_baseline.cpp holds the hidden open-world OW1 baseline cases that
        # scripts/world-budget-baseline runs (docs/architecture/world-budgets.md).
        add_executable(ludus_graphics_terrain_gpu_tests tests/terrain_static_renderer_tests.cpp
            tests/foliage_stream_tests.cpp tests/world_budget_baseline.cpp
            "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/foliage_player.cpp")
        target_link_libraries(ludus_graphics_terrain_gpu_tests
            PRIVATE ludus_graphics_terrain_test_fixtures Ludus::GraphicsTerrain Ludus::GameplayTerrain Ludus::FoundationThreading Ludus::FoundationTime
                Ludus::WorldBudget Ludus::FoliageCook Ludus::FoundationFilesystem Ludus::FoundationMemory
                Ludus::FoundationStrings ludus_test_files Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_graphics_terrain_gpu_tests)
        ludus_enable_test_exceptions(ludus_graphics_terrain_gpu_tests)
        target_link_libraries(ludus_graphics_terrain_gpu_tests PRIVATE Ludus::GraphicsRenderer Ludus::GameplayPlayableWorld)
        target_include_directories(ludus_graphics_terrain_gpu_tests PRIVATE ../rhi/src "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
        ludus_compile_renderer_shaders(TARGET ludus_graphics_terrain_gpu_tests SHADERS renderer_terrain_static renderer_flat)
        if(WIN32)
            ludus_attach_d3d12_agility(ludus_graphics_terrain_gpu_tests "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
                "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
            # Software runs draw on the pinned WARP, so their evidence names one driver version (EngineD3D12Agility.cmake).
            ludus_attach_d3d12_warp(ludus_graphics_terrain_gpu_tests)
        endif()
        add_test(NAME ludus_graphics_terrain_gpu_tests COMMAND ludus_graphics_terrain_gpu_tests)
        set_tests_properties(ludus_graphics_terrain_gpu_tests PROPERTIES LABELS "terrain;graphics;gpu" TIMEOUT 120)
        if(WIN32)
            # Catch2 succeeds when only some cases skip. Windows qualification needs every case to draw, so a missing
            # capability fails here instead of leaving the adapter unqualified.
            set_tests_properties(ludus_graphics_terrain_gpu_tests PROPERTIES
                FAIL_REGULAR_EXPRESSION "capability-unavailable")
        endif()
    endif()
endif()
