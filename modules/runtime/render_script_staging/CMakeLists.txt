add_library(ludus_render_script_staging STATIC src/staging.cpp src/world_record.cpp)
add_library(Ludus::RenderScriptStaging ALIAS ludus_render_script_staging)
set_target_properties(ludus_render_script_staging PROPERTIES EXPORT_NAME RenderScriptStaging)
target_sources(ludus_render_script_staging PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/runtime/render_script_staging/staging.hpp
          include/ludus/runtime/render_script_staging/world_record.hpp)
target_link_libraries(ludus_render_script_staging PUBLIC Ludus::FoundationContainers Ludus::RenderGraphFormat PRIVATE Ludus::FoundationMath)
set_target_properties(ludus_render_script_staging PROPERTIES POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
ludus_apply_project_defaults(ludus_render_script_staging)
install(TARGETS ludus_render_script_staging EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_render_script_staging_tests tests/staging_tests.cpp tests/world_record_tests.cpp)
    target_link_libraries(ludus_render_script_staging_tests PRIVATE Ludus::RenderScriptStaging Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_render_script_staging_tests)
    ludus_enable_test_exceptions(ludus_render_script_staging_tests)
    add_test(NAME ludus_render_script_staging_tests COMMAND ludus_render_script_staging_tests)
    set_tests_properties(ludus_render_script_staging_tests PROPERTIES TIMEOUT 60 LABELS "unit;runtime")
endif()
