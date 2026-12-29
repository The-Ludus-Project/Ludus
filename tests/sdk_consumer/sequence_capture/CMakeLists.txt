cmake_minimum_required(VERSION 3.29)
project(sequence_lighting LANGUAGES CXX)
find_package(Ludus CONFIG REQUIRED COMPONENTS RuntimeSequenceCapture GraphicsRenderer FoundationTime)
add_executable(sequence_lighting lighting.cpp)
target_compile_features(sequence_lighting PRIVATE cxx_std_23)
set_target_properties(sequence_lighting PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(sequence_lighting PRIVATE Ludus::RuntimeSequenceCapture Ludus::GraphicsRenderer
    Ludus::RenderGraphFormat Ludus::FoundationTime Ludus::FoundationLogging Ludus::FoundationThreading)
ludus_apply_app_policy(sequence_lighting)
ludus_compile_renderer_shaders(TARGET sequence_lighting SHADERS renderer_composite)

# Package the same installed graph as the World preview. ComputeBvh also runs on software Vulkan.
if(APPLE)
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"metal\", \"wgsl\"]")
else()
    set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"spirv\", \"wgsl\"]")
endif()
set(template "${Ludus_DIR}/render_graph/templates/compute_ray_tracing")
set(staged "${CMAKE_CURRENT_BINARY_DIR}/graph")
file(COPY "${template}/" DESTINATION "${staged}" PATTERN "*.in" EXCLUDE)
configure_file("${template}/main.lushader.json.in" "${staged}/main.lushader.json" @ONLY)
ludus_compile_render_graph(TARGET sequence_lighting NAME compute_ray_tracing
    MANIFEST "${staged}/main.lushader.json" CONFIGURATION ComputeBvh RUNTIME_PACKAGE)
install(TARGETS sequence_lighting RUNTIME DESTINATION bin)
install(FILES "${compute_ray_tracing_RUNTIME_PACKAGE}" DESTINATION . RENAME graph.lurgrt)

# This fixture authors the sequence in C++, with a separate prior-lighting control.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS lighting.cpp)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/lighting.cpp" definition)
string(SHA256 lit "${definition}\nsun=on")
string(SHA256 unlit "${definition}\nsun=off")
target_compile_definitions(sequence_lighting PRIVATE LIT_DIGEST="${lit}" UNLIT_DIGEST="${unlit}")
