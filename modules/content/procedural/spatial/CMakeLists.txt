# Ludus::ProceduralSpatial: shared socket assembly, wardrobe/outfit binding
# resolution and chassis physical compatibility validation (Generation P3).
# Contracts: docs/architecture/procedural-content-generation.md.
add_library(ludus_procedural_spatial STATIC
    src/socket_assembly.cpp
    src/wardrobe_assembly.cpp
    src/chassis_assembly.cpp)
add_library(Ludus::ProceduralSpatial ALIAS ludus_procedural_spatial)
set_target_properties(ludus_procedural_spatial PROPERTIES EXPORT_NAME ProceduralSpatial)
target_sources(ludus_procedural_spatial PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/content/procedural/spatial/chassis_assembly.h
        include/ludus/content/procedural/spatial/socket_assembly.h
        include/ludus/content/procedural/spatial/wardrobe_assembly.h)
target_link_libraries(ludus_procedural_spatial
    PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::FoundationMath Ludus::ProceduralCore)
ludus_apply_project_defaults(ludus_procedural_spatial)

install(TARGETS ludus_procedural_spatial EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_procedural_spatial_tests tests/assembly_tests.cpp)
    target_link_libraries(ludus_procedural_spatial_tests
        PRIVATE Ludus::ProceduralSpatial Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_procedural_spatial_tests)
    ludus_enable_test_exceptions(ludus_procedural_spatial_tests)
    add_test(NAME ludus_procedural_spatial_tests COMMAND ludus_procedural_spatial_tests)
    set_tests_properties(ludus_procedural_spatial_tests PROPERTIES LABELS "unit;content;procedural" TIMEOUT 60)
endif()
