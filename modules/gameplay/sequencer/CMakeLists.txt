add_library(ludus_gameplay_sequencer STATIC src/time.cpp src/sequence.cpp src/binding.cpp src/scene_extraction.cpp
    src/camera_rail.cpp)
add_library(Ludus::GameplaySequencer ALIAS ludus_gameplay_sequencer)
set_target_properties(ludus_gameplay_sequencer PROPERTIES EXPORT_NAME GameplaySequencer)
target_sources(ludus_gameplay_sequencer PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/gameplay/sequencer/time.hpp
    include/ludus/gameplay/sequencer/sequence.hpp
    include/ludus/gameplay/sequencer/binding.hpp
    include/ludus/gameplay/sequencer/scene_extraction.hpp
    include/ludus/gameplay/sequencer/camera_rail.hpp)
target_link_libraries(ludus_gameplay_sequencer PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::FoundationGeometry Ludus::FoundationIdentity Ludus::FoundationMath Ludus::GameplayCamera)
target_compile_options(ludus_gameplay_sequencer PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
ludus_apply_project_defaults(ludus_gameplay_sequencer)
install(TARGETS ludus_gameplay_sequencer EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_gameplay_sequencer_tests tests/sequence_tests.cpp tests/binding_tests.cpp
        tests/scene_extraction_tests.cpp tests/camera_rail_tests.cpp)
    target_link_libraries(ludus_gameplay_sequencer_tests PRIVATE Ludus::GameplaySequencer Ludus::FoundationMemory Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_gameplay_sequencer_tests)
    ludus_enable_test_exceptions(ludus_gameplay_sequencer_tests)
    add_test(NAME ludus_gameplay_sequencer_tests COMMAND ludus_gameplay_sequencer_tests)
    set_tests_properties(ludus_gameplay_sequencer_tests PROPERTIES LABELS "unit;sequencer")
endif()
