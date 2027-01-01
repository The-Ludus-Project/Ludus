# The Android app's native library. Included by apps/device_player/CMakeLists.txt for android-device-player-* presets.
# apps/device_player/android packages it into an APK with Gradle.
include("${PROJECT_SOURCE_DIR}/apps/mobile/android/GameActivityHost.cmake")
add_library(ludus_device_player SHARED android/host.cpp android/player_bridge.cpp)
ludus_configure_game_activity_host(ludus_device_player)
target_include_directories(ludus_device_player PRIVATE
    "${PROJECT_SOURCE_DIR}/apps/mobile" "${PROJECT_SOURCE_DIR}/apps/mobile/android")
target_link_libraries(ludus_device_player PRIVATE ludus_device_renderer ludus_mobile_record ludus_mobile_session
    Ludus::FoundationContainers Ludus::FoundationLogging Ludus::FoundationStrings Ludus::FoundationThreading
    Ludus::FoundationTime)
ludus_apply_project_defaults(ludus_device_player)
