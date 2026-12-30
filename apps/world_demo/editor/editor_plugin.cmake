# The World Demo sample's editor library: legacy level import, the World-demo viewport
# scene, World validation and the Scatter tab. apps/editor/CMakeLists.txt includes this
# file only when LUDUS_EDITOR_WORLD_DEMO is ON; the Editor reaches the library through
# WorldDemoSupport (apps/editor/src/internal/world_demo_support.h) and never names its
# headers. See docs/decisions/0028-hosted-world-presentation.md#world-demo-and-the-build-boundary.
set(world_demo_editor_directory "${CMAKE_CURRENT_LIST_DIR}")
add_library(ludus_editor_world_demo OBJECT
    "${world_demo_editor_directory}/assembly_preview.cpp"
    "${world_demo_editor_directory}/collar_preview.cpp"
    "${world_demo_editor_directory}/building_preview.cpp"
    "${world_demo_editor_directory}/plan_grid.cpp"
    "${world_demo_editor_directory}/region_preview.cpp"
    "${world_demo_editor_directory}/internal/world_demo_editor.h"
    "${world_demo_editor_directory}/world_demo_editor.cpp"
    "${world_demo_editor_directory}/internal/world_demo_adapter.h"
    "${world_demo_editor_directory}/world_demo_adapter.cpp"
    "${world_demo_editor_directory}/internal/scatter_generation_session.h"
    "${world_demo_editor_directory}/scatter_generation_session.cpp"
    "${world_demo_editor_directory}/internal/world_scatter_panel.h"
    "${world_demo_editor_directory}/world_scatter_panel.cpp")
set_target_properties(ludus_editor_world_demo PROPERTIES AUTOMOC ON)
# The library's own headers come first: the Editor, the sample model and this library all
# keep private headers under internal/, with distinct names.
target_include_directories(ludus_editor_world_demo
    PUBLIC "${world_demo_editor_directory}"
    PRIVATE "${PROJECT_SOURCE_DIR}/apps/editor/src")
target_compile_definitions(ludus_editor_world_demo PRIVATE QT_NO_KEYWORDS QT_NO_CAST_FROM_ASCII)
target_link_libraries(ludus_editor_world_demo
    PUBLIC
        ludus_assembly_world
        ludus_building_world
        ludus_region_crossing
        ludus_world_demo_model
        ludus_world_render_items
        # The Scatter tab stages room scatter on the generation executor (Generation P1).
        Ludus::ProceduralCore
        Ludus::ProceduralEnvironment
    PRIVATE
        # Editor types the services use (WorldDocument, RenderScene); the executable links the objects.
        ludus_editor_application)
ludus_apply_project_defaults(ludus_editor_world_demo)

ludus_editor_add_resource_objects(ludus_editor_world_demo_resources)
qt_add_resources(ludus_editor_world_demo_resources world_demo_schema
    PREFIX "/world-demo" BASE "${PROJECT_SOURCE_DIR}/apps/world_demo/authoring"
    FILES "${PROJECT_SOURCE_DIR}/apps/world_demo/authoring/world.schema.json")
