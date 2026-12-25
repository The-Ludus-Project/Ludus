# Ludus::WorldCellFormat: header-only LUWCM World cell manifest contract shared
# by the cell cooker, the encoder and the validating runtime reader (owned by
# neither tools nor runtime). World partition, OW2.
add_library(ludus_world_cell_format INTERFACE)
add_library(Ludus::WorldCellFormat ALIAS ludus_world_cell_format)
set_target_properties(ludus_world_cell_format PROPERTIES EXPORT_NAME WorldCellFormat)
target_sources(ludus_world_cell_format INTERFACE FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/world_cell_format/luwcm.h include/ludus/content/world_cell_format/limits.h)
target_link_libraries(ludus_world_cell_format INTERFACE Ludus::FoundationBase)
install(TARGETS ludus_world_cell_format EXPORT LudusTargets
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_world_cell_format_tests tests/world_cell_format_tests.cpp)
    target_link_libraries(ludus_world_cell_format_tests PRIVATE Ludus::WorldCellFormat Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_world_cell_format_tests)
    ludus_enable_test_exceptions(ludus_world_cell_format_tests)
    add_test(NAME ludus_world_cell_format_tests COMMAND ludus_world_cell_format_tests)
    set_tests_properties(ludus_world_cell_format_tests PROPERTIES LABELS "unit;content;world" TIMEOUT 30)
endif()
