cmake_minimum_required(VERSION 3.29)
# The rigid-body corpus of the native SDK consumer and its replay scene, linked against an installed SDK. Under
# Emscripten it builds a Node program whose exit status reports the result; natively it builds an ordinary executable.
project(LudusRigidSdkConsumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(Ludus CONFIG REQUIRED COMPONENTS PhysicsRigid FoundationTime)
include(../falling_sphere.cmake)
add_executable(ludus_sdk_rigid_consumer main.cpp ../rigid.cpp ../rigid_qualification.cpp ../rigid_replay.cpp ../rigid_example.cpp)
target_link_libraries(ludus_sdk_rigid_consumer PRIVATE Ludus::PhysicsRigid Ludus::FoundationTime)
target_compile_options(ludus_sdk_rigid_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
if(EMSCRIPTEN)
    target_link_options(ludus_sdk_rigid_consumer PRIVATE
        -fno-exceptions -sENVIRONMENT=node -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
    set_target_properties(ludus_sdk_rigid_consumer PROPERTIES OUTPUT_NAME rigid SUFFIX ".js")
endif()
