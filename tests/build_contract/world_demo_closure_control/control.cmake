# Negative control for tools/check_world_demo_closure.py (ADR 0028, World Demo and the
# build boundary). Configure a control tree with
#   -DCMAKE_PROJECT_Ludus_INCLUDE=<checkout>/tests/build_contract/world_demo_closure_control/control.cmake
# to inject two forbidden inputs into production targets once every target exists:
# a link edge from GameHost to the sample's model, and a Renderer translation unit
# that includes a sample-private header. The check must fail and name both. Never
# use this file in a build that is shipped or tested for anything else.
set(ludus_world_demo_closure_control_directory "${CMAKE_CURRENT_LIST_DIR}")
function(ludus_inject_world_demo_closure_control)
    if(NOT TARGET ludus_world_demo_model OR NOT TARGET ludus_runtime_game_host OR NOT TARGET ludus_graphics_renderer)
        message(FATAL_ERROR "World Demo closure control: the sample model, GameHost and Renderer must be configured")
    endif()
    # BUILD_INTERFACE keeps the injected edge out of the installed SDK export set.
    target_link_libraries(ludus_runtime_game_host PRIVATE "$<BUILD_INTERFACE:ludus_world_demo_model>")
    target_sources(ludus_graphics_renderer PRIVATE
        "${ludus_world_demo_closure_control_directory}/sample_include.cpp")
    target_include_directories(ludus_graphics_renderer PRIVATE "${PROJECT_SOURCE_DIR}/apps/world_demo")
    message(STATUS "World Demo closure control: injected GameHost -> ludus_world_demo_model and a Renderer include")
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL ludus_inject_world_demo_closure_control)
