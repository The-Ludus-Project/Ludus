cmake_minimum_required(VERSION 3.29)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(LudusSdkAgentReplay LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    include(CTest)
    find_package(Ludus REQUIRED CONFIG COMPONENTS FoundationFilesystem FoundationMemory GameplayWorld GameplayCamera ProceduralEnvironment PhysicsFluid Animation Resources)
endif()

include("../../../apps/world_demo/model.cmake")
ludus_add_world_demo_model()
ludus_add_world_hitch_replay()
ludus_add_world_agent_replay()
ludus_add_world_cell_replay()
ludus_add_world_checkpoint_replay()

add_subdirectory(waypoints)
