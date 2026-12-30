# Ludus::ContentVoxel: voxel source parsing, MagicaVoxel .vox import, the deterministic LUVOX
# cook and validating decoder, the CPU cell-by-cell ray oracle (voxel worlds V1) and the
# chunk mesh product (V4).
# Foundation and format headers only, so it builds for native and browser targets.
# See docs/modules/content/voxel.md.
add_library(ludus_content_voxel STATIC
    src/voxel_grid.cpp
    src/voxel_source.cpp
    src/magica_voxel.cpp
    src/voxel_cook.cpp
    src/voxel_raycast.cpp
    src/voxel_mesh.cpp
    src/voxel_edit.cpp
    src/voxel_surface.cpp
    src/voxel_material_mesh_cache.cpp
)
add_library(Ludus::ContentVoxel ALIAS ludus_content_voxel)
set_target_properties(ludus_content_voxel PROPERTIES EXPORT_NAME ContentVoxel)
target_sources(ludus_content_voxel PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/content/voxel/voxel_grid.h
        include/ludus/content/voxel/voxel_source.h
        include/ludus/content/voxel/magica_voxel.h
        include/ludus/content/voxel/voxel_cook.h
        include/ludus/content/voxel/voxel_raycast.h
        include/ludus/content/voxel/voxel_mesh.h
        include/ludus/content/voxel/voxel_edit.h
        include/ludus/content/voxel/voxel_surface.h
        include/ludus/content/voxel/voxel_material_mesh_cache.h)
target_link_libraries(ludus_content_voxel
    PUBLIC Ludus::VoxelFormat Ludus::FoundationBase Ludus::FoundationContainers Ludus::FoundationMath
    PRIVATE Ludus::FoundationParsingJson)
ludus_apply_project_defaults(ludus_content_voxel)
# Source rounding and ray traversal are the only floating-point steps; keep them uncontracted so every host
# cooks identical bytes and reports identical hits.
target_compile_options(ludus_content_voxel PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>
    $<$<CXX_COMPILER_ID:MSVC>:/fp:precise>)
install(TARGETS ludus_content_voxel EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

# One in-tree copy of the golden corpus: the native tests, tools/web-voxel-probe and the installed SDK
# consumer check the same digest.
if(LUDUS_BUILD_TESTS OR (EMSCRIPTEN AND LUDUS_BUILD_WEB_PROBES))
    add_library(ludus_voxel_golden_corpus OBJECT "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/voxel_golden_corpus.cpp")
    target_include_directories(ludus_voxel_golden_corpus PUBLIC "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    target_link_libraries(ludus_voxel_golden_corpus PUBLIC Ludus::ContentVoxel Ludus::FoundationHash)
    ludus_apply_project_defaults(ludus_voxel_golden_corpus)
endif()

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_content_voxel_tests
        tests/voxel_source_tests.cpp
        tests/magica_voxel_tests.cpp
        tests/voxel_cook_tests.cpp
        tests/voxel_raycast_tests.cpp
        tests/voxel_mesh_tests.cpp
        tests/voxel_edit_tests.cpp
        tests/voxel_material_mesh_cache_tests.cpp
        tests/voxel_golden_tests.cpp
    )
    target_include_directories(ludus_content_voxel_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/support")
    target_link_libraries(ludus_content_voxel_tests
        PRIVATE ludus_voxel_golden_corpus Ludus::ContentVoxel Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_content_voxel_tests)
    ludus_enable_test_exceptions(ludus_content_voxel_tests)
    add_test(NAME ludus_content_voxel_tests COMMAND ludus_content_voxel_tests)
    set_tests_properties(ludus_content_voxel_tests PROPERTIES LABELS "unit;content;voxel" TIMEOUT 120)
endif()
