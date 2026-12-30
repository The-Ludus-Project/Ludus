add_library(ludus_physics_garment STATIC src/collar.cpp)
add_library(Ludus::PhysicsGarment ALIAS ludus_physics_garment)
set_target_properties(ludus_physics_garment PROPERTIES EXPORT_NAME PhysicsGarment)
target_sources(ludus_physics_garment PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/physics/garment/collar.h)
target_link_libraries(ludus_physics_garment PUBLIC Ludus::GarmentFormat Ludus::ProceduralCore Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_physics_garment)
install(TARGETS ludus_physics_garment EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
