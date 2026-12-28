# Ludus::PhysicalCameraSource: the JSON form of a GameplayCamera PhysicalCameraSettings record and its validating
# reader and writer (docs/architecture/scene-source-format.md#physical-camera). The scene source, World levels, sequence
# sources and the Editor share it, so one spelling and one set of messages describe a physical camera.
add_library(ludus_physical_camera_source STATIC src/physical_camera_source.cpp)
add_library(Ludus::PhysicalCameraSource ALIAS ludus_physical_camera_source)
set_target_properties(ludus_physical_camera_source PROPERTIES EXPORT_NAME PhysicalCameraSource)
target_sources(ludus_physical_camera_source PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/camera_source/physical_camera_source.h)
target_link_libraries(ludus_physical_camera_source
    PUBLIC Ludus::FoundationBase Ludus::FoundationContainers Ludus::FoundationParsingJson Ludus::FoundationStrings
        Ludus::GameplayCamera
    PRIVATE Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_physical_camera_source)
install(TARGETS ludus_physical_camera_source EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_physical_camera_source_tests tests/physical_camera_source_tests.cpp)
    target_link_libraries(ludus_physical_camera_source_tests PRIVATE Ludus::PhysicalCameraSource Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_physical_camera_source_tests)
    ludus_enable_test_exceptions(ludus_physical_camera_source_tests)
    add_test(NAME ludus_physical_camera_source_tests COMMAND ludus_physical_camera_source_tests)
    set_tests_properties(ludus_physical_camera_source_tests PROPERTIES LABELS "unit;content;camera" TIMEOUT 60)
endif()
