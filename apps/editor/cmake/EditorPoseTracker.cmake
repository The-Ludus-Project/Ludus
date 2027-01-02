# Keep Network.framework and the Swift runtime private to the native Mac Editor.
# Use Xcode's Swift SDK, independently of the engine's pinned Clang toolchain.
set(tracker "${PROJECT_SOURCE_DIR}/apps/pose_tracker")
set(pose_sources "${tracker}/Link.swift" "${tracker}/View.swift" "${CMAKE_CURRENT_SOURCE_DIR}/tracking/Host.swift"
    "${CMAKE_CURRENT_SOURCE_DIR}/tracking/Offer.swift"
    "${CMAKE_CURRENT_SOURCE_DIR}/tracking/MotionGuide.swift"
    "${CMAKE_CURRENT_SOURCE_DIR}/tracking/ViewEncoder.swift"
    "${CMAKE_CURRENT_SOURCE_DIR}/tracking/ViewHost.swift")
set(bridge "${CMAKE_CURRENT_SOURCE_DIR}/tracking/Bridge.swift")
set(host_library "${CMAKE_CURRENT_BINARY_DIR}/libLudusPoseHost.a")
set(swift_arch "${CMAKE_OSX_ARCHITECTURES}")
if(NOT swift_arch)
    set(swift_arch "${CMAKE_SYSTEM_PROCESSOR}")
endif()
set(swift_command xcrun --sdk macosx swiftc -warnings-as-errors -parse-as-library
    -target "${swift_arch}-apple-macosx${CMAKE_OSX_DEPLOYMENT_TARGET}"
    -module-cache-path "${CMAKE_CURRENT_BINARY_DIR}/swift-cache")
set(host_outputs "${host_library}")
set(host_options)
if(LUDUS_BUILD_TESTS)
    set(host_module "${CMAKE_CURRENT_BINARY_DIR}/LudusPoseHost.swiftmodule")
    list(APPEND host_outputs "${host_module}")
    list(APPEND host_options -enable-testing -emit-module -emit-module-path "${host_module}")
endif()
add_custom_command(OUTPUT ${host_outputs}
    COMMAND ${swift_command} -emit-library -static -module-name LudusPoseHost
        ${host_options} ${pose_sources} "${bridge}" -o "${host_library}"
    DEPENDS ${pose_sources} "${bridge}" VERBATIM)
add_custom_target(ludus_pose_host DEPENDS ${host_outputs})
add_dependencies(ludus_editor_application ludus_pose_host)
target_link_directories(ludus_editor_application INTERFACE "${CMAKE_OSX_SYSROOT}/usr/lib/swift")
target_link_libraries(ludus_editor_application PUBLIC "${host_library}" Qt6::Network)
target_sources(ludus_editor_application PRIVATE src/internal/tracker_controls.h src/tracker_controls.cpp)

if(LUDUS_BUILD_TESTS)
    set(pose_tests "${CMAKE_CURRENT_BINARY_DIR}/ludus_pose_link_tests")
    set(test_sources "${tracker}/Sender.swift" "${tracker}/Viewfinder.swift"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/PoseLinkTests.swift"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/ViewChecks.swift"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/ViewLinkChecks.swift")
    add_custom_command(OUTPUT "${pose_tests}"
        COMMAND ${swift_command} -D LUDUS_POSE_LINK_TESTS -I "${CMAKE_CURRENT_BINARY_DIR}"
            ${test_sources} "${host_library}" -o "${pose_tests}"
        DEPENDS ludus_pose_host ${host_outputs} ${test_sources} VERBATIM)
    add_custom_target(ludus_pose_link_checks DEPENDS "${pose_tests}")
    add_test(NAME ludus_pose_link_tests COMMAND "${pose_tests}")
    set_tests_properties(ludus_pose_link_tests PROPERTIES TIMEOUT 120 LABELS editor)
    # The iPad app has its own Xcode project, which no desktop build compiles.
    # Check its sources against the iPad SDK so that a shared change cannot break it unnoticed.
    execute_process(COMMAND xcrun --sdk iphoneos --show-sdk-path OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE ios_sdk_status)
    if(ios_sdk_status EQUAL 0)
        file(GLOB tracker_sources CONFIGURE_DEPENDS "${tracker}/*.swift")
        add_test(NAME ludus_pose_tracker_sources COMMAND xcrun --sdk iphoneos swiftc -typecheck -warnings-as-errors
            -swift-version 5 -target arm64-apple-ios17.0 -module-name LudusTracker
            -module-cache-path "${CMAKE_CURRENT_BINARY_DIR}/swift-cache-ios" ${tracker_sources})
        set_tests_properties(ludus_pose_tracker_sources PROPERTIES TIMEOUT 120 LABELS editor)
    endif()
endif()
