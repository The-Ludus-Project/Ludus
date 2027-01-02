cmake_minimum_required(VERSION 3.29)
project(LudusTracker LANGUAGES Swift)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    message(FATAL_ERROR "Configure for iPad with -G Xcode -DCMAKE_SYSTEM_NAME=iOS")
endif()
set(LUDUS_TRACKER_BUNDLE_ID "org.ludus.PoseTracker" CACHE STRING "Unique identifier for your development team")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in")
add_executable(LudusTracker MACOSX_BUNDLE Link.swift Sender.swift Tracker.swift View.swift Viewfinder.swift
    PictureSurface.swift)
set_target_properties(LudusTracker PROPERTIES
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${LUDUS_TRACKER_BUNDLE_ID}"
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "2"
    XCODE_ATTRIBUTE_SWIFT_VERSION "5.0"
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
    XCODE_ATTRIBUTE_SWIFT_TREAT_WARNINGS_AS_ERRORS YES
    XCODE_GENERATE_SCHEME YES)
