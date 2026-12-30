add_subdirectory(format)
add_library(ludus_animation STATIC src/skeleton.cpp src/pose.cpp src/pose_compile.cpp src/pose_plan.cpp src/pose_layers.cpp
    src/modifiers.cpp src/constraints.cpp
    src/skin_binding.cpp src/inspection.cpp src/clip.cpp
    src/clip_player.cpp src/root_math.cpp src/compressed_clip.cpp src/acl_payload.cpp)
add_library(Ludus::Animation ALIAS ludus_animation)
set_target_properties(ludus_animation PROPERTIES EXPORT_NAME Animation)
target_sources(ludus_animation PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/animation/clip.hpp
    include/ludus/animation/clip_player.hpp
    include/ludus/animation/compressed_clip.hpp
    include/ludus/animation/inspection.hpp
    include/ludus/animation/modifiers.hpp
    include/ludus/animation/pose.hpp
    include/ludus/animation/pose_plan.hpp
    include/ludus/animation/skeleton.hpp
    include/ludus/animation/skin_binding.hpp
    include/ludus/animation/status.hpp)
target_link_libraries(ludus_animation PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::FoundationHash
    Ludus::FoundationMath PRIVATE Ludus::AnimationFormat $<BUILD_INTERFACE:ludus_acl>)
# Forward kinematics must match FoundationMath Compose exactly in the parity tests.
target_compile_options(ludus_animation PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
ludus_apply_project_defaults(ludus_animation)
install(TARGETS ludus_animation EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
add_subdirectory(cook)
if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/retarget" retarget)
endif()
if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_animation_tests tests/skeleton_tests.cpp tests/pose_tests.cpp tests/pose_plan_tests.cpp tests/modifier_tests.cpp
        tests/skin_binding_tests.cpp
        tests/inspection_tests.cpp tests/clip_tests.cpp tests/clip_player_tests.cpp tests/root_motion_tests.cpp
        tests/compressed_clip_tests.cpp)
    # The codec tests rebuild ACL payload hashes, so they read the vendored ACL headers.
    target_link_libraries(ludus_animation_tests PRIVATE Ludus::Animation Ludus::AnimationCook Catch2::Catch2WithMain
        ludus_acl)
    target_compile_options(ludus_animation_tests PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
    ludus_apply_project_defaults(ludus_animation_tests)
    ludus_enable_test_exceptions(ludus_animation_tests)
    add_test(NAME ludus_animation_tests COMMAND ludus_animation_tests)
    set_tests_properties(ludus_animation_tests PROPERTIES LABELS "unit;animation")
    # A2 qualification: per-clip size, cook and decode time and reconstructed motion error.
    add_executable(ludus_animation_codec_qualification_tests tests/codec_qualification_tests.cpp)
    target_link_libraries(ludus_animation_codec_qualification_tests PRIVATE Ludus::Animation Ludus::AnimationCook
        Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_animation_codec_qualification_tests)
    ludus_enable_test_exceptions(ludus_animation_codec_qualification_tests)
    add_test(NAME ludus_animation_codec_qualification_tests COMMAND ludus_animation_codec_qualification_tests)
    set_tests_properties(ludus_animation_codec_qualification_tests PROPERTIES LABELS "unit;animation;qualification")
endif()
# Replaces global operator new to fail chosen allocations; sanitizer runtimes
# replace it too, so sanitizer builds rely on the ordinary suite.
if(LUDUS_BUILD_TESTS AND NOT MSVC AND NOT LUDUS_ENABLE_ASAN AND NOT LUDUS_ENABLE_UBSAN AND NOT LUDUS_ENABLE_TSAN)
    add_executable(ludus_animation_allocation_tests tests/animation_allocation_tests.cpp)
    target_link_libraries(ludus_animation_allocation_tests PRIVATE Ludus::Animation Ludus::AnimationCook
        Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_animation_allocation_tests)
    ludus_enable_test_exceptions(ludus_animation_allocation_tests)
    add_test(NAME ludus_animation_allocation_tests COMMAND ludus_animation_allocation_tests)
    set_tests_properties(ludus_animation_allocation_tests PROPERTIES LABELS "unit;animation;alloc")
endif()
