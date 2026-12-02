add_library(ludus_gameplay_traversal STATIC src/walking_controller.cpp)
add_library(Ludus::GameplayTraversal ALIAS ludus_gameplay_traversal)
set_target_properties(ludus_gameplay_traversal PROPERTIES EXPORT_NAME GameplayTraversal)
target_sources(ludus_gameplay_traversal PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/gameplay/traversal/walking_controller.h)
target_link_libraries(ludus_gameplay_traversal PUBLIC Ludus::PhysicsCollision)
ludus_apply_project_defaults(ludus_gameplay_traversal)
install(TARGETS ludus_gameplay_traversal EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
