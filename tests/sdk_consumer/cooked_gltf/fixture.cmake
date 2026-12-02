# Also included by the Editor-created project after its normal Release helper.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
if(NOT DEFINED GLTF_DELIVERY_FIXTURE_DIRECTORY)
    set(GLTF_DELIVERY_FIXTURE_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}")
endif()
set(fixture_directory "${GLTF_DELIVERY_FIXTURE_DIRECTORY}")
set_target_properties(GltfDelivery PROPERTIES SOURCES "${fixture_directory}/player.cpp")
target_link_libraries(GltfDelivery PRIVATE Ludus::GraphicsRenderer Ludus::Resources Ludus::Content
    Ludus::FoundationLogging Ludus::FoundationThreading Ludus::FoundationTime)
ludus_apply_app_policy(GltfDelivery)

add_executable(gltf_delivery_cook "${fixture_directory}/cook.cpp")
target_link_libraries(gltf_delivery_cook PRIVATE Ludus::SceneCook Ludus::FoundationLogging)
ludus_apply_app_policy(gltf_delivery_cook)
foreach(target GltfDelivery gltf_delivery_cook)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
endforeach()

set(forward_source "${Ludus_DIR}/render_graph/templates/forward_lit")
set(forward_staged "${CMAKE_CURRENT_BINARY_DIR}/forward_lit")
foreach(file main.lurender.json rasterize.lurender.json main_shaders/geometry.slang main_shaders/color.slang)
    configure_file("${forward_source}/${file}" "${forward_staged}/${file}" COPYONLY)
endforeach()
set(LUDUS_DEFAULT_RENDER_GRAPH_PROFILES "[\"metal\"]")
configure_file("${forward_source}/main.lushader.json.in" "${forward_staged}/main.lushader.json" @ONLY)
ludus_compile_renderer_shaders(TARGET GltfDelivery SHADERS renderer_composite)
ludus_compile_render_graph(TARGET GltfDelivery NAME forward_lit
    MANIFEST "${forward_staged}/main.lushader.json")

# Resolve the current saved World and its exact catalog every build. The build
# tool closes over material dependencies before writing the runtime payload.
set(payload "${CMAKE_CURRENT_BINARY_DIR}/qualified-content")
add_custom_target(gltf_delivery_payload
    COMMAND "${Python3_EXECUTABLE}" "${fixture_directory}/stage.py"
        "$<TARGET_FILE:gltf_delivery_cook>" "${CMAKE_CURRENT_SOURCE_DIR}" "${payload}"
        "$<IF:$<BOOL:${GLTF_DELIVERY_FROM_WORLD}>,world,import>"
    DEPENDS gltf_delivery_cook
    VERBATIM)
add_dependencies(GltfDelivery gltf_delivery_payload)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ludus.release.json")
    install(DIRECTORY "${payload}/" DESTINATION GltfDelivery.app/Contents/Resources/qualified-content
        COMPONENT GameRelease)
    install(FILES "${fixture_directory}/LICENSE.txt" DESTINATION licenses/GltfMaps COMPONENT GameRelease)
endif()
