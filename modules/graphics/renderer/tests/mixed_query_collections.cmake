# Cook the same three programs with separate v2 surface and visibility collections.
function(ludus_add_mixed_collection variant surface blocker)
    set(staged "${mixed_query_staged}_${variant}")
    ludus_stage_render_graph_inputs("${mixed_query_staged}" "${staged}" main.lushader.json main.lurender.json)
    file(READ "${mixed_query_staged}/main.lushader.json" manifest)
    file(READ "${mixed_query_staged}/main.lurender.json" graph)
    if(ARGC GREATER 3)
        string(JSON graph SET "${graph}" configurations 0 nodes 0 domains "${ARGV3}")
    endif()
    string(JSON manifest SET "${manifest}" version 2)
    # The ray suite also stages a raster fallback. These collections target native compute only.
    string(JSON profile GET "${manifest}" profiles 0)
    string(JSON manifest SET "${manifest}" profiles "[\"${profile}\"]")
    string(JSON technique_count LENGTH "${manifest}" techniques)
    math(EXPR technique_last "${technique_count} - 1")
    string(JSON manifest REMOVE "${manifest}" techniques ${technique_last} scene_interface scene_query_providers)
    string(JSON manifest SET "${manifest}" techniques ${technique_last} scene_interface query_collections
        [[{"surface":"Closest","blocker":"Visibility"}]])
    string(JSON manifest SET "${manifest}" operations [=[[
        {"id":"Closest","version":2,"cardinality":"Collection","role":"surface","reducer":"NearestSurface"},
        {"id":"Visibility","version":2,"cardinality":"Collection","role":"blocker","reducer":"AnyBlocker"}
    ]]=])
    string(JSON manifest SET "${manifest}" operations 0 providers "${surface}")
    string(JSON manifest SET "${manifest}" operations 1 providers "${blocker}")
    file(CONFIGURE OUTPUT "${staged}/main.lushader.json" CONTENT "@manifest@" @ONLY)
    file(CONFIGURE OUTPUT "${staged}/main.lurender.json" CONTENT "@graph@" @ONLY)
    set(name "rg2_mixed_query_${variant}")
    ludus_compile_render_graph(TARGET ludus_render_graph_ray_tests NAME ${name}
        MANIFEST "${staged}/main.lushader.json" RUNTIME_PACKAGE)
    cmake_path(GET ${name}_RUNTIME_PACKAGE PARENT_PATH directory)
    string(TOUPPER "${variant}" definition)
    target_compile_definitions(ludus_render_graph_ray_tests PRIVATE
        "LUDUS_RG3_MIXED_QUERY_${definition}_DIRECTORY=\"${directory}\"")
endfunction()

ludus_add_mixed_collection(collection [=[["Field","Analytic","TriangleBvh"]]=] "${mixed_query_providers_Field}")
ludus_add_mixed_collection(scan_collection [=[["TriangleScan","Analytic","Field"]]=] [=[["Field","TriangleScan","Analytic"]]=])
ludus_add_mixed_collection(blocker_field "${mixed_query_providers_Bvh}" "${mixed_query_providers_Field}"
    [[{"receiver":["Opaque","Analytic"],"surface":["Opaque","Analytic"]}]])
ludus_add_mixed_collection(empty "[]" "[]" [[{"receiver":[],"surface":[],"blocker":[]}]])
ludus_add_mixed_collection(ties "${mixed_query_providers_Reordered}" "${mixed_query_providers_Bvh}")
