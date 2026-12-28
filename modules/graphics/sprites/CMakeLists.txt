# Atlas-backed sprites: LUSPR pages as overlay textures and frames as painter-ordered overlay
# quads (docs/architecture/renderer-systems.md#atlas-backed-sprites).
add_library(ludus_graphics_sprites STATIC src/sprites.cpp src/sprite_atlas_textures.cpp)
add_library(Ludus::GraphicsSprites ALIAS ludus_graphics_sprites)
set_target_properties(ludus_graphics_sprites PROPERTIES EXPORT_NAME GraphicsSprites)
target_sources(ludus_graphics_sprites PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/graphics/sprites/sprite_atlas_textures.hpp include/ludus/graphics/sprites/sprites.hpp)
target_link_libraries(ludus_graphics_sprites
    PUBLIC Ludus::SpriteAtlas Ludus::GraphicsRenderer Ludus::FoundationContainers PRIVATE Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_graphics_sprites)
install(TARGETS ludus_graphics_sprites EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_graphics_sprites_tests tests/sprites_tests.cpp)
    target_link_libraries(ludus_graphics_sprites_tests
        PRIVATE Ludus::GraphicsSprites Ludus::SpriteAtlasWriter Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_graphics_sprites_tests)
    ludus_enable_test_exceptions(ludus_graphics_sprites_tests)
    add_test(NAME ludus_graphics_sprites_tests COMMAND ludus_graphics_sprites_tests)
    set_tests_properties(ludus_graphics_sprites_tests PROPERTIES LABELS "unit;renderer" TIMEOUT 60)
endif()
