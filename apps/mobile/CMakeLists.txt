add_library(ludus_mobile_session STATIC session.cpp)
target_link_libraries(ludus_mobile_session PUBLIC Ludus::FoundationTime Ludus::FoundationContainers)
ludus_apply_project_defaults(ludus_mobile_session)
if(LUDUS_MOBILE_HOST)
    # The launch record that scripts/mobile-deploy reads back, shared by the fixture and the device player.
    add_library(ludus_mobile_record STATIC host_time.cpp)
    target_link_libraries(ludus_mobile_record PUBLIC Ludus::FoundationBase PRIVATE Ludus::FoundationTime)
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        enable_language(OBJCXX)
        set(CMAKE_OBJCXX_STANDARD 23)
        set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
        set(CMAKE_OBJCXX_EXTENSIONS OFF)
        target_sources(ludus_mobile_record PRIVATE ios/launch_record.mm)
        target_compile_options(ludus_mobile_record PRIVATE
            "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc;-fno-objc-exceptions>")
        target_link_libraries(ludus_mobile_record PUBLIC "-framework Foundation")
    endif()
    ludus_apply_project_defaults(ludus_mobile_record)
endif()
if(LUDUS_MOBILE_DEVICE_PLAYER)
    # The device player (apps/device_player) reuses only the lifecycle session and the launch record.
    return()
endif()
add_subdirectory("${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src/mobile" "${CMAKE_CURRENT_BINARY_DIR}/surface_fixture")
option(LUDUS_MOBILE_PLAY_DRAG "Enable the M3 drag qualification fixture" OFF)
option(LUDUS_MOBILE_PLAY_DELAY "Delay the M3 study's submitted image by at least 50 ms" OFF)
option(LUDUS_MOBILE_PLAY_CONTACT_CUES "Show received and accepted contact cues in the M3 study" OFF)
option(LUDUS_MOBILE_PLAY_SAVE_CHECKPOINT "Pause the mobile test process immediately before publishing its save" OFF)
option(LUDUS_MOBILE_PLAY_LARGER_COLLECT "Enlarge only the M3 study's Collect hit region" OFF)
if(LUDUS_MOBILE_PLAYABLE AND LUDUS_MOBILE_CLEAR_ONLY)
    message(FATAL_ERROR "The M3 playable fixture needs drawing. Turn off LUDUS_MOBILE_CLEAR_ONLY.")
endif()
if(LUDUS_MOBILE_PLAY_SAVE_CHECKPOINT)
    if(NOT LUDUS_MOBILE_HOST OR NOT LUDUS_MOBILE_PLAYABLE)
        message(FATAL_ERROR "The save checkpoint is available only in the packaged mobile play fixture.")
    endif()
    target_compile_definitions(ludus_foundation_filesystem PRIVATE LUDUS_FILESYSTEM_MOBILE_SAVE_CHECKPOINT=1)
endif()
if(LUDUS_MOBILE_PLAYABLE OR NOT LUDUS_MOBILE_HOST)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    set(play_pack "${CMAKE_CURRENT_BINARY_DIR}/assets/mobile-play.lupak")
    set(scene_cooker "${CMAKE_CURRENT_SOURCE_DIR}/content/cook.py")
    set(scene_source "${CMAKE_CURRENT_SOURCE_DIR}/content/route.json")
    add_custom_command(OUTPUT "${play_pack}"
        COMMAND "${Python3_EXECUTABLE}" "${scene_cooker}" "${scene_source}" "${play_pack}"
        DEPENDS "${scene_cooker}" "${scene_source}"
            "${PROJECT_SOURCE_DIR}/scripts/python/localization.py"
            "${PROJECT_SOURCE_DIR}/scripts/python/pack_builder.py"
        VERBATIM)
    add_custom_target(ludus_mobile_play_pack DEPENDS "${play_pack}")
    add_library(ludus_mobile_play STATIC play_session.cpp play_storage.cpp play_runtime.cpp)
    target_link_libraries(ludus_mobile_play PUBLIC ludus_mobile_surface_fixture
        Ludus::FoundationFilesystem Ludus::FoundationTime Ludus::Input Ludus::Audio Ludus::Localization
        PRIVATE Ludus::FoundationMath Ludus::FoundationThreading)
    target_compile_definitions(ludus_mobile_play PRIVATE
        LUDUS_MOBILE_PLAY_DRAG=$<BOOL:${LUDUS_MOBILE_PLAY_DRAG}>
        LUDUS_MOBILE_PLAY_DELAY=$<BOOL:${LUDUS_MOBILE_PLAY_DELAY}>
        LUDUS_MOBILE_PLAY_CONTACT_CUES=$<BOOL:${LUDUS_MOBILE_PLAY_CONTACT_CUES}>
        LUDUS_MOBILE_PLAY_SAVE_CHECKPOINT=$<BOOL:${LUDUS_MOBILE_PLAY_SAVE_CHECKPOINT}>
        LUDUS_MOBILE_PLAY_LARGER_COLLECT=$<BOOL:${LUDUS_MOBILE_PLAY_LARGER_COLLECT}>)
    ludus_apply_project_defaults(ludus_mobile_play)
endif()

option(LUDUS_MOBILE_WITHHOLD_READY "Exercise the M1 control with a visible shell and no engine boot" OFF)
if(NOT LUDUS_MOBILE_HOST)
    # A plain exception-free check, not a Catch2 suite: ludus_compile_policy reserves *_tests targets for
    # Catch2 executables, which re-enable exceptions. The CTest name keeps the suite's name.
    add_executable(ludus_mobile_session_check tests/session_tests.cpp tests/surface_replay.cpp)
    target_link_libraries(ludus_mobile_session_check PRIVATE ludus_mobile_session ludus_mobile_surface_fixture)
    ludus_apply_project_defaults(ludus_mobile_session_check)
    add_test(NAME ludus_mobile_session_tests COMMAND ludus_mobile_session_check)
    set_tests_properties(ludus_mobile_session_tests PROPERTIES LABELS "unit;mobile")
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_mobile_play_tests tests/play_tests.cpp)
    target_link_libraries(ludus_mobile_play_tests PRIVATE ludus_mobile_play ludus_test_files Catch2::Catch2WithMain)
    target_compile_definitions(ludus_mobile_play_tests PRIVATE LUDUS_TEST_PLAY_ASSETS="${CMAKE_CURRENT_BINARY_DIR}/assets")
    add_dependencies(ludus_mobile_play_tests ludus_mobile_play_pack)
    ludus_apply_project_defaults(ludus_mobile_play_tests)
    ludus_enable_test_exceptions(ludus_mobile_play_tests)
    add_test(NAME ludus_mobile_play_tests COMMAND ludus_mobile_play_tests)
    set_tests_properties(ludus_mobile_play_tests PROPERTIES LABELS "unit;mobile;persistence")
    return()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(LUDUS_MOBILE_BUNDLE_ID "org.ludus.mobile.smoke" CACHE STRING "Bundle identifier covered by the development profile")
    add_executable(ludus_mobile MACOSX_BUNDLE ios/host.mm ios/record.mm)
    if(LUDUS_MOBILE_PLAYABLE)
        set(play_shader "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src/mobile/shaders/play.metal")
        set(play_library "${CMAKE_CURRENT_BINARY_DIR}/mobile-play.metallib")
        string(REGEX REPLACE "^arm64-" "air64-" play_shader_target "${CMAKE_CXX_COMPILER_TARGET}")
        add_custom_command(OUTPUT "${play_library}"
            COMMAND xcrun --sdk "${LUDUS_IOS_SDK}" metal
                -target "${play_shader_target}" -c "${play_shader}" -o mobile-play.air
            COMMAND xcrun --sdk "${LUDUS_IOS_SDK}" metallib mobile-play.air -o "${play_library}"
            DEPENDS "${play_shader}" "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/src/mobile/shaders/play_layout.h"
            VERBATIM)
        set_source_files_properties("${play_pack}" "${play_library}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
        target_sources(ludus_mobile PRIVATE "${play_pack}" "${play_library}")
    endif()
    set_target_properties(ludus_mobile PROPERTIES MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/ios/Info.plist.in")
    target_compile_options(ludus_mobile PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc;-fno-objc-exceptions>")
    target_link_libraries(ludus_mobile PRIVATE "-framework UIKit" "-framework Foundation" "-framework QuartzCore")
elseif(ANDROID)
    file(READ "${PROJECT_SOURCE_DIR}/config/android_toolchain.json" pins)
    string(JSON version GET "${pins}" gameActivity)
    string(JSON digest GET "${pins}" gameActivitySha256)
    set(LUDUS_GAME_ACTIVITY_AAR "" CACHE FILEPATH "Local pinned Google Maven GameActivity AAR (optional)")
    if(LUDUS_GAME_ACTIVITY_AAR)
        file(SHA256 "${LUDUS_GAME_ACTIVITY_AAR}" actual)
        if(NOT actual STREQUAL digest)
            message(FATAL_ERROR "GameActivity checksum mismatch. Supply games-activity-${version}.aar from Google Maven.")
        endif()
        set(archive "${LUDUS_GAME_ACTIVITY_AAR}")
    else()
        set(archive "${CMAKE_CURRENT_BINARY_DIR}/games-activity-${version}.aar")
        # EXPECTED_HASH also skips the download when the cached file already matches.
        file(DOWNLOAD "https://dl.google.com/dl/android/maven2/androidx/games/games-activity/${version}/games-activity-${version}.aar"
            "${archive}" EXPECTED_HASH "SHA256=${digest}" TLS_VERIFY ON)
    endif()
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/game-activity" PATTERNS "prefab/modules/game-activity_static/*")
    set(prefab "${CMAKE_CURRENT_BINARY_DIR}/game-activity/prefab/modules/game-activity_static")
    # The pinned prefab declares c++_shared. Package that same NDK runtime for
    # the single JNI library. Standalone device test executables stay static.
    set(ndk_runtime "${CMAKE_SYSROOT}/usr/lib/aarch64-linux-android/libc++_shared.so")
    string(REPLACE "${ludus_android_libcxx}" "${ndk_runtime}" shared_runtime_libraries "${CMAKE_CXX_STANDARD_LIBRARIES}")
    if(shared_runtime_libraries STREQUAL CMAKE_CXX_STANDARD_LIBRARIES)
        message(FATAL_ERROR "Use the Ludus Android device toolchain to select the GameActivity C++ runtime.")
    endif()
    set(CMAKE_CXX_STANDARD_LIBRARIES "${shared_runtime_libraries}")
    add_library(ludus_mobile SHARED android/host.cpp)
    if(LUDUS_MOBILE_PLAYABLE)
        target_sources(ludus_mobile PRIVATE android/play_host.cpp)
        add_dependencies(ludus_mobile ludus_mobile_play_pack)
    endif()
    add_custom_command(TARGET ludus_mobile POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${ndk_runtime}" "$<TARGET_FILE_DIR:ludus_mobile>"
        VERBATIM)
    target_include_directories(ludus_mobile SYSTEM PRIVATE "${prefab}/include")
    target_link_libraries(ludus_mobile PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,${prefab}/libs/android.arm64-v8a/libgame-activity_static.a>" android log)
    target_link_options(ludus_mobile PRIVATE -Wl,--no-undefined -Wl,--build-id=sha1
        "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/ludus_mobile.map")
    set_target_properties(ludus_mobile PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/jniLibs/arm64-v8a")
endif()
target_sources(ludus_mobile PRIVATE host_record.cpp)
target_link_libraries(ludus_mobile PRIVATE ludus_mobile_record ludus_mobile_session ludus_mobile_surface_fixture)
ludus_apply_project_defaults(ludus_mobile)
target_compile_definitions(ludus_mobile PRIVATE LUDUS_MOBILE_WITHHOLD_READY=$<BOOL:${LUDUS_MOBILE_WITHHOLD_READY}>)

if(LUDUS_MOBILE_PLAYABLE)
    target_link_libraries(ludus_mobile PRIVATE ludus_mobile_play Ludus::FoundationMath)
endif()
target_compile_definitions(ludus_mobile PRIVATE LUDUS_MOBILE_PLAYABLE=$<BOOL:${LUDUS_MOBILE_PLAYABLE}>)
