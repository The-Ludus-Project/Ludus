add_library(ludus_garment_format INTERFACE)
add_library(Ludus::GarmentFormat ALIAS ludus_garment_format)
set_target_properties(ludus_garment_format PROPERTIES EXPORT_NAME GarmentFormat)
target_sources(ludus_garment_format INTERFACE FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/garment_format/collar.h)
target_link_libraries(ludus_garment_format INTERFACE Ludus::FoundationBase)
install(TARGETS ludus_garment_format EXPORT LudusTargets
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
