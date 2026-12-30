add_library(ludus_procedural_garment STATIC src/cook.cpp)
add_library(Ludus::ProceduralGarment ALIAS ludus_procedural_garment)
set_target_properties(ludus_procedural_garment PROPERTIES EXPORT_NAME ProceduralGarment)
target_sources(ludus_procedural_garment PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/procedural/garment/collar.h)
target_link_libraries(ludus_procedural_garment PUBLIC Ludus::GarmentFormat Ludus::ProceduralCore Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_procedural_garment)
install(TARGETS ludus_procedural_garment EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
