# Stage 4 two-pass World restore (docs/architecture/object-handles-uuid.md).
# In-tree bridge between the version-2 authoring records (Ludus::ContentIdentity)
# and the runtime World boundary (Ludus::GameplayWorld): it creates entities and
# publishes durable bindings. Keeping it in its own library lets content and
# gameplay/world stay free of each other. The SDK also uses this boundary for
# versioned, transactional World graphs.
add_library(ludus_content_world_restore STATIC src/world_restore.cpp src/world_graph.cpp src/world_graph_codec.cpp)
add_library(Ludus::WorldRestore ALIAS ludus_content_world_restore)
set_target_properties(ludus_content_world_restore PROPERTIES EXPORT_NAME WorldRestore)
target_sources(ludus_content_world_restore PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/world_restore/world_restore.h
          include/ludus/content/world_restore/world_graph.h)
target_link_libraries(ludus_content_world_restore
    PUBLIC Ludus::Content Ludus::FoundationContainers Ludus::FoundationIdentity Ludus::FoundationStrings Ludus::GameplayWorld
    PRIVATE Ludus::ContentIdentity Ludus::FoundationParsingJson)
ludus_apply_project_defaults(ludus_content_world_restore)
install(TARGETS ludus_content_world_restore EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_content_world_restore_tests tests/world_restore_tests.cpp tests/world_graph_tests.cpp)
    # Keep the replaceable allocation functions out of sanitizer builds.
    if(NOT LUDUS_ENABLE_ASAN AND NOT LUDUS_ENABLE_UBSAN AND NOT LUDUS_ENABLE_TSAN)
        target_sources(ludus_content_world_restore_tests PRIVATE tests/world_graph_allocation_tests.cpp)
    endif()
    target_link_libraries(ludus_content_world_restore_tests PRIVATE
        Ludus::WorldRestore Ludus::GameplayWorld Ludus::FoundationIdentity Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_content_world_restore_tests)
    ludus_enable_test_exceptions(ludus_content_world_restore_tests)
    add_test(NAME ludus_content_world_restore_tests COMMAND ludus_content_world_restore_tests)
    set_tests_properties(ludus_content_world_restore_tests PROPERTIES LABELS "unit;content;restore" TIMEOUT 60)
endif()
