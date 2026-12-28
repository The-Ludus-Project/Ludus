# Ludus::SpriteAtlas validates and reads LUSPR cooked sprite atlases at runtime.
# Ludus::SpriteAtlasWriter trims, packs, extrudes and encodes them for cookers;
# runtime consumers never need to link the writer.
add_library(ludus_sprite_atlas STATIC src/sprite_atlas.cpp)
add_library(Ludus::SpriteAtlas ALIAS ludus_sprite_atlas)
set_target_properties(ludus_sprite_atlas PROPERTIES EXPORT_NAME SpriteAtlas)
target_sources(ludus_sprite_atlas PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/sprite_atlas/sprite_atlas.h)
target_link_libraries(ludus_sprite_atlas
    PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::FoundationStrings Ludus::SpriteFormat)
ludus_apply_project_defaults(ludus_sprite_atlas)

add_library(ludus_sprite_atlas_writer STATIC src/sprite_atlas_writer.cpp)
add_library(Ludus::SpriteAtlasWriter ALIAS ludus_sprite_atlas_writer)
set_target_properties(ludus_sprite_atlas_writer PROPERTIES EXPORT_NAME SpriteAtlasWriter)
target_sources(ludus_sprite_atlas_writer PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/sprite_atlas/sprite_atlas_writer.h)
target_link_libraries(ludus_sprite_atlas_writer PUBLIC Ludus::SpriteAtlas PRIVATE Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_sprite_atlas_writer)

install(TARGETS ludus_sprite_atlas ludus_sprite_atlas_writer EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_sprite_atlas_tests tests/sprite_atlas_tests.cpp)
    target_link_libraries(ludus_sprite_atlas_tests PRIVATE Ludus::SpriteAtlasWriter Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_sprite_atlas_tests)
    ludus_enable_test_exceptions(ludus_sprite_atlas_tests)
    add_test(NAME ludus_sprite_atlas_tests COMMAND ludus_sprite_atlas_tests)
    set_tests_properties(ludus_sprite_atlas_tests PROPERTIES LABELS "unit;content" TIMEOUT 60)
endif()
