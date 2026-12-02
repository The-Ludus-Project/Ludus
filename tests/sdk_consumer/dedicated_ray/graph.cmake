include_guard(GLOBAL)

# Share the authored sources with the Editor and cook both traversal strategies using the installed helper.
function(ludus_compile_dedicated_ray_graph target profiles)
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    set(scene_ray "${source}/../rg2/scene_ray")
    set(staged "${CMAKE_CURRENT_BINARY_DIR}/dedicated-ray-inputs")
    foreach(stage geometry color depth)
        configure_file("${scene_ray}/main_shaders/${stage}.slang" "${staged}/main_shaders/${stage}.slang" COPYONLY)
    endforeach()
    foreach(stage generate closest miss payload)
        configure_file("${source}/${stage}.slang" "${staged}/main_shaders/${stage}.slang" COPYONLY)
    endforeach()
    configure_file("${source}/main.lurender.json" "${staged}/main.lurender.json" COPYONLY)
    set(RG2_TEST_PROFILES "${profiles}")
    configure_file("${scene_ray}/main.lushader.json.in" "${staged}/main.lushader.json" @ONLY)
    ludus_compile_render_graph(TARGET ${target} NAME dedicated_ray_hardware
        MANIFEST "${staged}/main.lushader.json" CONFIGURATION Hardware RUNTIME_PACKAGE)
    ludus_compile_render_graph(TARGET ${target} NAME dedicated_ray_query
        MANIFEST "${staged}/main.lushader.json" CONFIGURATION Query RUNTIME_PACKAGE)
    target_compile_definitions(${target} PRIVATE
        LUDUS_DEDICATED_RAY_HARDWARE="${dedicated_ray_hardware_RUNTIME_PACKAGE}"
        LUDUS_DEDICATED_RAY_QUERY="${dedicated_ray_query_RUNTIME_PACKAGE}")
endfunction()

function(ludus_add_dedicated_ray_consumer target)
    find_library(dedicated_ray_metal Metal REQUIRED)
    add_executable(${target} "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/consumer.mm")
    target_link_libraries(${target} PRIVATE Ludus::GraphicsRenderer Ludus::FoundationFilesystem
        Ludus::FoundationLogging Ludus::FoundationThreading Ludus::FoundationTime "${dedicated_ray_metal}")
    target_compile_options(${target} PRIVATE -fobjc-arc -fno-exceptions -Wall -Wextra -Wpedantic -Werror)
    set_target_properties(${target} PROPERTIES OBJCXX_STANDARD 23 OBJCXX_STANDARD_REQUIRED YES OBJCXX_EXTENSIONS NO)
    ludus_compile_renderer_shaders(TARGET ${target} SHADERS renderer_composite)
    ludus_compile_dedicated_ray_graph(${target} "[\"metal\"]")
    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES LABELS "macos;acceptance" TIMEOUT 300 SKIP_RETURN_CODE 77)
endfunction()
