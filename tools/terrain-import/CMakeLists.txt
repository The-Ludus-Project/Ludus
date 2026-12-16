# Explicit host target. Importing GeoTIFFs needs Rasterio only in the calling script.
add_executable(ludus_terrain_import main.cpp)
target_link_libraries(ludus_terrain_import PRIVATE
    Ludus::ContentTerrain Ludus::FoundationFilesystem Ludus::TerrainFormat)
ludus_apply_project_defaults(ludus_terrain_import)
