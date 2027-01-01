# The pinned GameActivity native glue of an Android host library. Included by apps/mobile/CMakeLists.txt and
# apps/device_player/cmake/AndroidPlayer.cmake, each in the directory that adds its own JNI library.
#
# ludus_configure_game_activity_host(<target>) links the static glue whole, selects the shared NDK C++ runtime that
# the glue was built with for this directory, and writes both libraries to <binary directory>/jniLibs/arm64-v8a.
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
set(ludus_game_activity_prefab "${CMAKE_CURRENT_BINARY_DIR}/game-activity/prefab/modules/game-activity_static")
# The pinned prefab declares c++_shared. Package that same NDK runtime for
# the single JNI library. Standalone device test executables stay static.
set(ludus_shared_cxx_runtime "${CMAKE_SYSROOT}/usr/lib/aarch64-linux-android/libc++_shared.so")
string(REPLACE "${ludus_android_libcxx}" "${ludus_shared_cxx_runtime}" shared_runtime_libraries "${CMAKE_CXX_STANDARD_LIBRARIES}")
if(shared_runtime_libraries STREQUAL CMAKE_CXX_STANDARD_LIBRARIES)
    message(FATAL_ERROR "Use the Ludus Android device toolchain to select the GameActivity C++ runtime.")
endif()
set(CMAKE_CXX_STANDARD_LIBRARIES "${shared_runtime_libraries}")

function(ludus_configure_game_activity_host target)
    target_sources(${target} PRIVATE "${PROJECT_SOURCE_DIR}/apps/mobile/android/activity.cpp"
        "${PROJECT_SOURCE_DIR}/apps/mobile/android/motion.cpp")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${ludus_shared_cxx_runtime}" "$<TARGET_FILE_DIR:${target}>"
        VERBATIM)
    target_include_directories(${target} SYSTEM PRIVATE "${ludus_game_activity_prefab}/include")
    target_link_libraries(${target} PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,${ludus_game_activity_prefab}/libs/android.arm64-v8a/libgame-activity_static.a>"
        android log)
    target_link_options(${target} PRIVATE -Wl,--no-undefined -Wl,--build-id=sha1
        "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
    set_target_properties(${target} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/jniLibs/arm64-v8a")
endfunction()
