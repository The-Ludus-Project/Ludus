# The iPad app of the device player. Included by apps/device_player/CMakeLists.txt for ios-*-device-player-* presets.
set(LUDUS_DEVICE_PLAYER_BUNDLE_ID "org.ludus.device.player"
    CACHE STRING "Bundle identifier of the built app; mobile-deploy replaces it with the profile's")
add_executable(ludus_device_player MACOSX_BUNDLE ios/host.mm)
set_target_properties(ludus_device_player PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/ios/Info.plist.in")
target_compile_options(ludus_device_player PRIVATE
    "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc;-fno-objc-exceptions>")
target_include_directories(ludus_device_player PRIVATE
    "${PROJECT_SOURCE_DIR}/apps/mobile" "${PROJECT_SOURCE_DIR}/apps/mobile/ios")
target_link_libraries(ludus_device_player PRIVATE ludus_device_renderer ludus_mobile_record ludus_mobile_session
    Ludus::FoundationTime "-framework UIKit" "-framework Foundation" "-framework QuartzCore")
ludus_apply_project_defaults(ludus_device_player)
