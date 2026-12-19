# Ludus::VoxelFormat: header-only LUVOX cooked voxel asset contract shared by
# Ludus::ContentVoxel's cooker and validating reader and every later runtime consumer
# (owned by neither tools nor runtime). Voxel worlds, V1 (docs/modules/content/voxel.md).
add_library(ludus_voxel_format INTERFACE)
add_library(Ludus::VoxelFormat ALIAS ludus_voxel_format)
set_target_properties(ludus_voxel_format PROPERTIES EXPORT_NAME VoxelFormat)
target_sources(ludus_voxel_format INTERFACE FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/voxel_format/luvox.h include/ludus/content/voxel_format/limits.h)
target_link_libraries(ludus_voxel_format INTERFACE Ludus::FoundationBase)
install(TARGETS ludus_voxel_format EXPORT LudusTargets
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_voxel_format_tests tests/voxel_format_tests.cpp)
    target_link_libraries(ludus_voxel_format_tests PRIVATE Ludus::VoxelFormat Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_voxel_format_tests)
    ludus_enable_test_exceptions(ludus_voxel_format_tests)
    add_test(NAME ludus_voxel_format_tests COMMAND ludus_voxel_format_tests)
    set_tests_properties(ludus_voxel_format_tests PROPERTIES LABELS "unit;content;voxel" TIMEOUT 30)
endif()
