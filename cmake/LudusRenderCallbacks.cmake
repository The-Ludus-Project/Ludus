# Project C++ render callbacks (RV4). See
# docs/development/render-graph-authoring.md#write-a-render-callback-in-c.
include_guard(GLOBAL)

# ludus_add_render_callbacks(<target> (WORLD <path> | SCENE <path>) [PROJECT <directory>]
#     [GRAPH <key>] [CONFIGURATION <id>] [GENERATED <directory>] [PREVIEW] [SHIPPING])
#
# Create the static library <target> from the C++ callbacks that ludus.render-scripts.json attaches to
# one World or scene. Link it into a player and pass ludus_render::GetRegistry() and
# ludus_render::GetPlan() from <ludus_render/callbacks.hpp> to a StaticExecutor and a Session.
# PREVIEW also creates <target>_worker and <target>_replay, the programs the Editor runs.
# SHIPPING leaves out Development attachments. Use it for the player of a shipping package, whose cooked
# logic otherwise names a different registry.
# GENERATED names a directory that ludus_tools.render_callbacks already filled; the Editor uses it.
function(ludus_add_render_callbacks target)
    cmake_parse_arguments(PARSE_ARGV 1 CALLBACKS "PREVIEW;SHIPPING" "PROJECT;WORLD;SCENE;GRAPH;CONFIGURATION;GENERATED" "")
    if(CALLBACKS_UNPARSED_ARGUMENTS OR TARGET "${target}")
        message(FATAL_ERROR "ludus_add_render_callbacks requires a new target name and named arguments. "
                            "Unexpected: ${target} ${CALLBACKS_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT CALLBACKS_PROJECT)
        set(CALLBACKS_PROJECT "${PROJECT_SOURCE_DIR}")
    endif()
    get_filename_component(project "${CALLBACKS_PROJECT}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    if(CALLBACKS_GENERATED)
        get_filename_component(generated "${CALLBACKS_GENERATED}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    else()
        if((CALLBACKS_WORLD AND CALLBACKS_SCENE) OR (NOT CALLBACKS_WORLD AND NOT CALLBACKS_SCENE))
            message(FATAL_ERROR "ludus_add_render_callbacks(${target}) requires one WORLD or SCENE path")
        endif()
        set(generated "${CMAKE_CURRENT_BINARY_DIR}/ludus-callbacks/${target}")
        set(arguments --project "${project}" --output "${generated}")
        foreach(option IN ITEMS WORLD SCENE GRAPH CONFIGURATION)
            if(CALLBACKS_${option})
                string(TOLOWER "--${option}" name)
                list(APPEND arguments ${name} "${CALLBACKS_${option}}")
            endif()
        endforeach()
        if(CALLBACKS_SHIPPING)
            list(APPEND arguments --shipping)
        endif()
        ludus_require_python("Render callback generation")
        set(package "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/render_graph")
        if(EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/python/ludus_tools/render_callbacks.py")
            set(package "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/python")
        endif()
        # Declarations select the source list, so generation runs while configuring.
        execute_process(COMMAND "${CMAKE_COMMAND}" -E env "PYTHONPATH=${package}" PYTHONDONTWRITEBYTECODE=1
                "${Python3_EXECUTABLE}" -m ludus_tools.render_callbacks ${arguments}
            RESULT_VARIABLE status ERROR_VARIABLE cause)
        foreach(input IN ITEMS ludus.render-scripts.json ludus.rendering.json "${CALLBACKS_WORLD}${CALLBACKS_SCENE}")
            if(EXISTS "${project}/${input}")
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${project}/${input}")
            endif()
        endforeach()
        if(NOT status EQUAL 0)
            message(FATAL_ERROR "Render callback generation failed: ${cause}")
        endif()
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${generated}/callbacks.cmake")
    include("${generated}/callbacks.cmake")
    if(NOT CALLBACKS_GENERATED)
        # A code-first declaration lives in a callback source.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${LUDUS_RENDER_CALLBACK_SOURCES})
    endif()

    add_library(${target} STATIC "${generated}/registry.cpp" ${LUDUS_RENDER_CALLBACK_SOURCES})
    target_include_directories(${target} PUBLIC "${generated}/include" PRIVATE "${project}")
    target_link_libraries(${target} PUBLIC Ludus::RenderCallbacks)
    set(targets ${target})
    if(CALLBACKS_PREVIEW)
        foreach(program IN ITEMS worker replay)
            add_executable(${target}_${program} "${generated}/${program}.cpp")
            target_link_libraries(${target}_${program} PRIVATE ${target})
            list(APPEND targets ${target}_${program})
        endforeach()
    endif()
    foreach(item IN LISTS targets)
        ludus_apply_app_policy(${item})
        if(NOT MSVC)
            # Statuses and traces then name project-relative sources on every machine.
            target_compile_options(${item} PRIVATE "-fmacro-prefix-map=${project}/=")
        endif()
    endforeach()
endfunction()

# Build a project World Data adapter. Preview hosts include the generated header via <target>_schema
# without linking project functions. Players link <target> for its static registry.
function(ludus_add_world_data_producer target)
    cmake_parse_arguments(PARSE_ARGV 1 PRODUCER "PREVIEW" "SCHEMA;SOURCE" "")
    if(PRODUCER_UNPARSED_ARGUMENTS OR NOT PRODUCER_SCHEMA OR NOT PRODUCER_SOURCE)
        message(FATAL_ERROR "Supply SCHEMA <json> SOURCE <cpp> and optionally PREVIEW for ${target}")
    endif()
    ludus_require_python("World Data producer generation")
    set(package "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/render_graph")
    if(EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/python/ludus_tools/world_data_producer.py")
        set(package "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/python")
    endif()
    set(generated "${CMAKE_CURRENT_BINARY_DIR}/ludus-world/${target}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PRODUCER_SCHEMA}" "${PRODUCER_SOURCE}"
        "${package}/ludus_tools/world_data_producer.py" "${package}/ludus_tools/render_callbacks.py")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env "PYTHONPATH=${package}" PYTHONDONTWRITEBYTECODE=1
        "${Python3_EXECUTABLE}" -m ludus_tools.world_data_producer "${PRODUCER_SCHEMA}" "${PRODUCER_SOURCE}" "${generated}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" COMMAND_ERROR_IS_FATAL ANY)
    add_library(${target}_schema INTERFACE)
    target_include_directories(${target}_schema INTERFACE "${generated}/include")
    target_link_libraries(${target}_schema INTERFACE Ludus::WorldData)
    add_library(${target} STATIC "${generated}/registry.cpp" "${PRODUCER_SOURCE}")
    target_link_libraries(${target} PUBLIC ${target}_schema)
    set(targets ${target})
    if(PRODUCER_PREVIEW)
        add_executable(${target}_worker "${generated}/worker.cpp")
        target_link_libraries(${target}_worker PRIVATE ${target})
        list(APPEND targets ${target}_worker)
    endif()
    foreach(item IN LISTS targets)
        if(COMMAND ludus_apply_app_policy)
            ludus_apply_app_policy(${item})
        else()
            ludus_apply_project_defaults(${item})
        endif()
    endforeach()
endfunction()
