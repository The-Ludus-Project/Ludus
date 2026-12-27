cmake_minimum_required(VERSION 3.29)
project(FallingSphere LANGUAGES CXX)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Ludus CONFIG REQUIRED COMPONENTS PhysicsRigid FoundationLogging)

add_executable(falling_sphere main.cpp)
target_link_libraries(falling_sphere PRIVATE Ludus::PhysicsRigid Ludus::FoundationLogging)
ludus_apply_app_policy(falling_sphere)
if(EMSCRIPTEN)
    target_link_options(falling_sphere PRIVATE
        -fno-exceptions -sENVIRONMENT=node -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1)
endif()
