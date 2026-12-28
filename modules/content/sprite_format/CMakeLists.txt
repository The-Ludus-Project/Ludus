# Ludus::SpriteFormat: header-only LUSPR cooked sprite atlas contract shared by the
# sprite cooker and the validating runtime reader (owned by neither tools nor runtime).
add_library(ludus_sprite_format INTERFACE)
add_library(Ludus::SpriteFormat ALIAS ludus_sprite_format)
set_target_properties(ludus_sprite_format PROPERTIES EXPORT_NAME SpriteFormat)
target_sources(ludus_sprite_format INTERFACE FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/sprite_format/limits.h include/ludus/content/sprite_format/luspr.h)
target_link_libraries(ludus_sprite_format INTERFACE Ludus::FoundationBase)
install(TARGETS ludus_sprite_format EXPORT LudusTargets
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_sprite_format_tests tests/sprite_format_tests.cpp)
    target_link_libraries(ludus_sprite_format_tests PRIVATE Ludus::SpriteFormat Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_sprite_format_tests)
    ludus_enable_test_exceptions(ludus_sprite_format_tests)
    add_test(NAME ludus_sprite_format_tests COMMAND ludus_sprite_format_tests)
    set_tests_properties(ludus_sprite_format_tests PROPERTIES LABELS "unit;content")
endif()
