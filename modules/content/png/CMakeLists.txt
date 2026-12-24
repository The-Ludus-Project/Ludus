# Private deterministic RGBA8 PNG encoder. Consumers add $<TARGET_OBJECTS:ludus_png_encoder> and this src directory;
# it is neither exported nor installed.
add_library(ludus_png_encoder OBJECT EXCLUDE_FROM_ALL src/png_encoder.cpp)
target_link_libraries(ludus_png_encoder PRIVATE Ludus::FoundationBase Ludus::FoundationContainers)
set_target_properties(ludus_png_encoder PROPERTIES POSITION_INDEPENDENT_CODE ON)
ludus_apply_project_defaults(ludus_png_encoder)
