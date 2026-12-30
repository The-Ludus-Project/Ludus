# Keep Network.framework and the Swift runtime private to the native Mac Editor.
# Use Xcode's Swift SDK, independently of the engine's pinned Clang toolchain.
set(tracker "${PROJECT_SOURCE_DIR}/apps/pose_tracker")
set(pose_sources "${tracker}/Link.swift" "${CMAKE_CURRENT_SOURCE_DIR}/tracking/Host.swift")
set(bridge "${CMAKE_CURRENT_SOURCE_DIR}/tracking/Bridge.swift")
set(host_library "${CMAKE_CURRENT_BINARY_DIR}/libLudusPoseHost.a")
set(swift_arch "${CMAKE_OSX_ARCHITECTURES}")
if(NOT swift_arch)
    set(swift_arch "${CMAKE_SYSTEM_PROCESSOR}")
endif()
set(swift_command xcrun --sdk macosx swiftc -warnings-as-errors -parse-as-library
    -target "${swift_arch}-apple-macosx${CMAKE_OSX_DEPLOYMENT_TARGET}"
    -module-cache-path "${CMAKE_CURRENT_BINARY_DIR}/swift-cache")
add_custom_command(OUTPUT "${host_library}"
    COMMAND ${swift_command} -emit-library -static -module-name LudusPoseHost
        ${pose_sources} "${bridge}" -o "${host_library}"
    DEPENDS ${pose_sources} "${bridge}" VERBATIM)
add_custom_target(ludus_pose_host DEPENDS "${host_library}")
add_dependencies(ludus_editor_application ludus_pose_host)
target_link_directories(ludus_editor_application INTERFACE "${CMAKE_OSX_SYSROOT}/usr/lib/swift")
target_link_libraries(ludus_editor_application PUBLIC "${host_library}" Qt6::Network)
target_sources(ludus_editor_application PRIVATE src/internal/tracker_controls.h src/tracker_controls.cpp)

if(LUDUS_BUILD_TESTS)
    set(pose_tests "${CMAKE_CURRENT_BINARY_DIR}/ludus_pose_link_tests")
    set(test_sources ${pose_sources} "${tracker}/Sender.swift" "${CMAKE_CURRENT_SOURCE_DIR}/tests/PoseLinkTests.swift")
    add_custom_command(OUTPUT "${pose_tests}"
        COMMAND ${swift_command} ${test_sources} -o "${pose_tests}"
        DEPENDS ${test_sources} VERBATIM)
    add_custom_target(ludus_pose_link_checks DEPENDS "${pose_tests}")
    add_dependencies(ludus_pose_host ludus_pose_link_checks)
    add_test(NAME ludus_pose_link_tests COMMAND "${pose_tests}")
    set_tests_properties(ludus_pose_link_tests PROPERTIES TIMEOUT 60)
endif()
