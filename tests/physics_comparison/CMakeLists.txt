cmake_minimum_required(VERSION 3.29)
# Optional, test-only behavioral comparison of PhysicsRigid with the pinned Box3D probe (physics gate P2.7).
#
# Builds against an installed Ludus SDK and fetches Box3D at the commit the P0 probe used. Nothing in the engine or
# the SDK depends on it and it is never installed. Agreement with Box3D is behavioral evidence, not proof of
# correctness: the analytic fixtures in tests/sdk_consumer/rigid_qualification.cpp stay the primary check. See
# "Comparison with Box3D" in docs/architecture/physics-rigid.md.
#
# Offline builds can point FETCHCONTENT_SOURCE_DIR_BOX3D at a checkout of the pinned commit.
project(LudusPhysicsComparison LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Ludus CONFIG REQUIRED COMPONENTS PhysicsRigid)

# Box3D by Erin Catto and contributors, MIT license: https://github.com/erincatto/box3d. The same commit as the P0
# follow-up probe in docs/architecture/physics-systems.md, built serial and scalar in single precision.
set(LUDUS_BOX3D_COMMIT 336263320469e5e9febfe18697ab562488f7e97a)
include(FetchContent)
set(BOX3D_SAMPLES OFF CACHE BOOL "" FORCE)
set(BOX3D_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(BOX3D_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(BOX3D_DOCS OFF CACHE BOOL "" FORCE)
set(BOX3D_VALIDATE OFF CACHE BOOL "" FORCE)
set(BOX3D_PROFILE OFF CACHE BOOL "" FORCE)
set(BOX3D_DISABLE_SIMD ON CACHE BOOL "" FORCE)
set(BOX3D_DOUBLE_PRECISION OFF CACHE BOOL "" FORCE)
FetchContent_Declare(box3d
    GIT_REPOSITORY https://github.com/erincatto/box3d.git
    GIT_TAG ${LUDUS_BOX3D_COMMIT}
    GIT_SHALLOW FALSE
    EXCLUDE_FROM_ALL
    SYSTEM)
FetchContent_MakeAvailable(box3d)

add_executable(ludus_physics_comparison comparison.cpp)
target_link_libraries(ludus_physics_comparison PRIVATE Ludus::PhysicsRigid box3d)
target_compile_options(ludus_physics_comparison PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions)
target_compile_definitions(ludus_physics_comparison PRIVATE LUDUS_BOX3D_COMMIT="${LUDUS_BOX3D_COMMIT}")
