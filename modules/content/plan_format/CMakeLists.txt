# Ludus::PlanFormat: header-only contract of cooked plan products, shared by the planners in
# Ludus::ProceduralArchitecture and the runtime reader Ludus::RegionTiles (owned by neither).
# Contract: docs/architecture/procedural-content-generation.md#p5-regional-planning-and-streamed-execution.
add_library(ludus_plan_format INTERFACE)
add_library(Ludus::PlanFormat ALIAS ludus_plan_format)
set_target_properties(ludus_plan_format PROPERTIES EXPORT_NAME PlanFormat)
target_sources(ludus_plan_format INTERFACE FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/plan_format/plan_cell.h include/ludus/content/plan_format/region_tile_format.h)
target_link_libraries(ludus_plan_format INTERFACE Ludus::FoundationBase)
install(TARGETS ludus_plan_format EXPORT LudusTargets
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
