# The one conversion from a decoded LUSCN scene to renderer inputs, used by the first-person player and the
# device player.
add_library(ludus_cooked_scene STATIC cooked_scene.cpp)
target_include_directories(ludus_cooked_scene PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_cooked_scene PUBLIC Ludus::FoundationContainers Ludus::FoundationMemory Ludus::GraphicsRenderer Ludus::Resources
    PRIVATE Ludus::FoliagePages Ludus::FoundationMath Ludus::SceneFormat)
ludus_apply_project_defaults(ludus_cooked_scene)
