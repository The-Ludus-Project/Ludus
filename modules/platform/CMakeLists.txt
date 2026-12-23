# The entropy adapter is its own small target so tools that need only UUIDv4
# entropy (ludus-cook) do not link the window backends, AppKit or Wayland
# (docs/architecture/object-handles-uuid.md). Ludus::Platform re-exports it.
add_library(ludus_platform_entropy STATIC)
add_library(Ludus::PlatformEntropy ALIAS ludus_platform_entropy)
set_target_properties(ludus_platform_entropy PROPERTIES
    OUTPUT_NAME ludus_platform_entropy EXPORT_NAME PlatformEntropy)
target_sources(ludus_platform_entropy
    PRIVATE src/entropy.cpp
    PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
        FILES include/ludus/platform/entropy.h)
# FoundationIdentity owns the EntropySource contract; Identity never depends on Platform.
target_link_libraries(ludus_platform_entropy PUBLIC Ludus::FoundationBase Ludus::FoundationIdentity)
if(WIN32)
    target_link_libraries(ludus_platform_entropy PRIVATE bcrypt)
    ludus_configure_win32_target(ludus_platform_entropy)
endif()
ludus_apply_project_defaults(ludus_platform_entropy)

# Native frame pacing is its own small target so frame loops and their tests can
# use the policy without linking window backends
# (docs/architecture/high-resolution-time.md, "Native frame pacing").
add_library(ludus_platform_pacing STATIC)
add_library(Ludus::PlatformPacing ALIAS ludus_platform_pacing)
set_target_properties(ludus_platform_pacing PROPERTIES
    OUTPUT_NAME ludus_platform_pacing EXPORT_NAME PlatformPacing)
target_sources(ludus_platform_pacing
    PRIVATE src/frame_pacing.cpp
    PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
        FILES include/ludus/platform/frame_pacing.h)
target_link_libraries(ludus_platform_pacing PUBLIC Ludus::FoundationBase Ludus::FoundationTime)
if(WIN32)
    ludus_configure_win32_target(ludus_platform_pacing)
endif()
ludus_apply_project_defaults(ludus_platform_pacing)

add_library(ludus_platform STATIC)
add_library(Ludus::Platform ALIAS ludus_platform)

set_target_properties(
    ludus_platform
    PROPERTIES
        OUTPUT_NAME ludus_platform
        EXPORT_NAME Platform
)

# Wayland is the preferred Linux windowing backend, but it is optional at build
# time: if the development packages, protocol definitions, and wayland-scanner
# are all present we compile the Wayland backend; otherwise the module still
# builds against a headless null backend (see src/window.cpp). This keeps a
# clean clone buildable on headless CI runners and hosts without Wayland.
set(LUDUS_PLATFORM_WAYLAND_AVAILABLE OFF)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(PkgConfig)
    if(PkgConfig_FOUND)
        pkg_check_modules(WAYLAND_CLIENT IMPORTED_TARGET wayland-client)
        pkg_check_modules(WAYLAND_PROTOCOLS wayland-protocols)
        find_program(WAYLAND_SCANNER_EXECUTABLE NAMES wayland-scanner)

        if(WAYLAND_CLIENT_FOUND AND WAYLAND_PROTOCOLS_FOUND AND WAYLAND_SCANNER_EXECUTABLE)
            set(LUDUS_PLATFORM_WAYLAND_AVAILABLE ON)
        endif()
    endif()
endif()

option(LUDUS_PLATFORM_ENABLE_WAYLAND "Build the Wayland windowing backend" ${LUDUS_PLATFORM_WAYLAND_AVAILABLE})

if(LUDUS_PLATFORM_ENABLE_WAYLAND AND NOT LUDUS_PLATFORM_WAYLAND_AVAILABLE)
    message(FATAL_ERROR
        "LUDUS_PLATFORM_ENABLE_WAYLAND is ON but the Wayland build prerequisites were not found. "
        "Install the Wayland client dev headers, wayland-protocols, and wayland-scanner "
        "(see AGENTS.md / ./init.sh), or leave the option unset to build the headless backend.")
endif()

target_sources(
    ludus_platform
    PRIVATE
        src/hosted_protocol.cpp
        src/hosted_surface.cpp
        src/hosted_window_endpoint.cpp
        src/native_keymap.cpp
        src/window.cpp
        src/window_base.cpp
    PUBLIC
        FILE_SET public_headers
        TYPE HEADERS
        BASE_DIRS
            include
        FILES
            include/ludus/platform/browser/window.h
            include/ludus/platform/config.h
            include/ludus/platform/hosted_capture.h
            include/ludus/platform/hosted_recording.h
            include/ludus/platform/hosted_surface.h
            include/ludus/platform/hosted_window.h
            include/ludus/platform/keyboard_sink.h
            include/ludus/platform/log_categories.h
            include/ludus/platform/native_keymap.h
            include/ludus/platform/native_window.h
            include/ludus/platform/base/window.h
            include/ludus/platform/wayland/window.h
            include/ludus/platform/headless/window.h
)

target_include_directories(
    ludus_platform
    PRIVATE
        src
)

target_link_libraries(
    ludus_platform
    PUBLIC
        Ludus::FoundationBase
        Ludus::FoundationProfiling
        Ludus::PlatformEntropy
        Ludus::PlatformPacing
        Ludus::FoundationLogging
        # One-way dependency: Platform depends on Input for the normalized
        # keyboard record/sink vocabulary. Input never depends on Platform.
        Ludus::Input
    PRIVATE
        # Bounded buffers, paths and handshake deadlines of the hosted-window channel.
        Ludus::FoundationContainers
        Ludus::FoundationStrings
        Ludus::FoundationTime
)

# Objective-C++ settings shared by the Cocoa, UIKit and Metal targets of macOS and iOS.
if(APPLE AND NOT EMSCRIPTEN)
    enable_language(OBJCXX)
    ludus_get_pinned_llvm_major(ludus_llvm_major)
    if(NOT CMAKE_OBJCXX_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_OBJCXX_COMPILER_VERSION MATCHES "^${ludus_llvm_major}\\.")
        message(FATAL_ERROR "The Apple backends require the pinned upstream Clang ${ludus_llvm_major} Objective-C++ compiler")
    endif()
    function(ludus_configure_cocoa_target target)
        set_target_properties(${target} PROPERTIES OBJCXX_STANDARD 23 OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF)
        target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc;-fno-objc-exceptions>)
    endfunction()
endif()

if(EMSCRIPTEN)
    message(STATUS "Ludus platform: browser canvas backend enabled")
    target_sources(ludus_platform PRIVATE src/window_web.cpp)
    target_compile_definitions(ludus_platform PRIVATE LUDUS_PLATFORM_BROWSER=1)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    message(STATUS "Ludus platform: Cocoa backend enabled")
    target_sources(ludus_platform PRIVATE src/window_cocoa.mm)
    target_compile_definitions(ludus_platform PRIVATE LUDUS_PLATFORM_COCOA=1)
    target_link_libraries(ludus_platform PRIVATE "-framework AppKit" "-framework CoreFoundation" "-framework CoreGraphics")
    ludus_configure_cocoa_target(ludus_platform)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    # Win32 windows for the Direct3D 12 bring-up (docs/architecture/windows-direct3d12.md).
    message(STATUS "Ludus platform: Win32 backend enabled")
    target_sources(ludus_platform PRIVATE src/window_win32.cpp)
    target_compile_definitions(ludus_platform PRIVATE LUDUS_PLATFORM_WIN32=1)
    ludus_configure_win32_target(ludus_platform)
    target_link_libraries(ludus_platform PRIVATE user32)
elseif(LUDUS_PLATFORM_ENABLE_WAYLAND)
    message(STATUS "Ludus platform: Wayland backend enabled")

    pkg_get_variable(WAYLAND_PROTOCOLS_PKGDATADIR wayland-protocols pkgdatadir)

    set(LUDUS_PLATFORM_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
    set(LUDUS_PLATFORM_WAYLAND_GENERATED_DIR "${LUDUS_PLATFORM_GENERATED_DIR}/wayland")
    set(wayland_protocols stable/xdg-shell/xdg-shell)
    set(fractional_protocol staging/fractional-scale/fractional-scale-v1)
    if(EXISTS "${WAYLAND_PROTOCOLS_PKGDATADIR}/${fractional_protocol}.xml")
        list(APPEND wayland_protocols stable/viewporter/viewporter "${fractional_protocol}")
        target_compile_definitions(ludus_platform PRIVATE LUDUS_WAYLAND_FRACTIONAL_SCALE=1)
    endif()
    foreach(protocol IN LISTS wayland_protocols)
        get_filename_component(name "${protocol}" NAME)
        set(xml "${WAYLAND_PROTOCOLS_PKGDATADIR}/${protocol}.xml")
        set(header "${LUDUS_PLATFORM_WAYLAND_GENERATED_DIR}/${name}-client-protocol.h")
        set(code "${LUDUS_PLATFORM_WAYLAND_GENERATED_DIR}/${name}-protocol.cpp")
        add_custom_command(
            OUTPUT "${header}" "${code}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${LUDUS_PLATFORM_WAYLAND_GENERATED_DIR}"
            COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" client-header "${xml}" "${header}"
            COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" private-code "${xml}" "${code}"
            DEPENDS "${xml}"
            VERBATIM)
        list(APPEND wayland_generated "${header}" "${code}")
    endforeach()
    add_custom_target(ludus_platform_wayland_protocols DEPENDS ${wayland_generated})
    target_sources(ludus_platform PRIVATE src/window_wayland.cpp src/wayland_scale.cpp)
    target_include_directories(ludus_platform PRIVATE "${LUDUS_PLATFORM_WAYLAND_GENERATED_DIR}")
    add_dependencies(ludus_platform ludus_platform_wayland_protocols)
    target_link_libraries(ludus_platform PRIVATE PkgConfig::WAYLAND_CLIENT)
    target_compile_definitions(ludus_platform PRIVATE LUDUS_PLATFORM_WAYLAND=1)
else()
    message(STATUS "Ludus platform: native window backend unavailable, building headless window backend")
    target_sources(ludus_platform PRIVATE src/window_headless.cpp)
    target_compile_definitions(ludus_platform PRIVATE LUDUS_PLATFORM_HEADLESS=1)
endif()

# The hosted window backend needs only POSIX Unix sockets, so every native macOS
# and Linux build has it, with or without Wayland. WindowManager selects it at run
# time from LUDUS_HOSTED_WINDOW (docs/architecture/editor-gui-systems.md,
# "The hosted window").
set(LUDUS_PLATFORM_HOSTED_AVAILABLE OFF)
# iOS applications have no editor process to host them.
if(NOT EMSCRIPTEN AND (WIN32 OR CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Linux)$"))
    set(LUDUS_PLATFORM_HOSTED_AVAILABLE ON)
    target_sources(ludus_platform PRIVATE
        src/hosted_endpoint_session.cpp
        src/window_hosted.cpp)
    if(WIN32)
        target_sources(ludus_platform PRIVATE src/hosted_pipe.cpp)
        target_link_libraries(ludus_platform PRIVATE advapi32)
    else()
        target_sources(ludus_platform PRIVATE src/hosted_socket.cpp)
    endif()
    target_compile_definitions(ludus_platform PRIVATE LUDUS_PLATFORM_HOSTED=1)
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        # Hosted surface images cross the per-session Mach rendezvous; libbsm reads
        # the sender's audit token.
        target_sources(ludus_platform PRIVATE src/hosted_mach.cpp)
        target_link_libraries(ludus_platform PRIVATE bsm)
    endif()
endif()

ludus_apply_project_defaults(ludus_platform)

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_platform_headless_tests tests/headless_tests.cpp src/window_headless.cpp)
    target_include_directories(ludus_platform_headless_tests PRIVATE include)
    # Compile the headless backend independently while reusing WindowBase's
    # exception-free implementation from the production platform library.
    target_link_libraries(ludus_platform_headless_tests PRIVATE Ludus::Platform Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_platform_headless_tests)
    ludus_enable_test_exceptions(ludus_platform_headless_tests)
    add_test(NAME ludus_platform_headless_tests COMMAND ludus_platform_headless_tests)
    set_tests_properties(ludus_platform_headless_tests PROPERTIES LABELS "unit;platform")

    add_executable(ludus_platform_entropy_tests tests/entropy_tests.cpp)
    target_link_libraries(ludus_platform_entropy_tests PRIVATE
        Ludus::PlatformEntropy Ludus::FoundationIdentity Ludus::FoundationContainers Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_platform_entropy_tests)
    ludus_enable_test_exceptions(ludus_platform_entropy_tests)
    add_test(NAME ludus_platform_entropy_tests COMMAND ludus_platform_entropy_tests)
    set_tests_properties(ludus_platform_entropy_tests PROPERTIES LABELS "unit;platform;identity")

    add_executable(ludus_platform_pacing_tests tests/frame_pacing_tests.cpp)
    target_link_libraries(ludus_platform_pacing_tests PRIVATE Ludus::PlatformPacing Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_platform_pacing_tests)
    ludus_enable_test_exceptions(ludus_platform_pacing_tests)
    add_test(NAME ludus_platform_pacing_tests COMMAND ludus_platform_pacing_tests)
    set_tests_properties(ludus_platform_pacing_tests PROPERTIES LABELS "unit;platform;time")

    add_executable(ludus_platform_cocoa_keymap_tests tests/cocoa_keymap_tests.cpp)
    target_include_directories(ludus_platform_cocoa_keymap_tests PRIVATE src)
    target_link_libraries(ludus_platform_cocoa_keymap_tests PRIVATE Ludus::Input Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_platform_cocoa_keymap_tests)
    ludus_enable_test_exceptions(ludus_platform_cocoa_keymap_tests)
    add_test(NAME ludus_platform_cocoa_keymap_tests COMMAND ludus_platform_cocoa_keymap_tests)
    set_tests_properties(ludus_platform_cocoa_keymap_tests PROPERTIES LABELS "unit;platform;input")

    # The public key-code maps must return exactly what the private backend tables do.
    add_executable(ludus_platform_native_keymap_tests tests/native_keymap_tests.cpp)
    target_include_directories(ludus_platform_native_keymap_tests PRIVATE src)
    target_link_libraries(ludus_platform_native_keymap_tests PRIVATE Ludus::Platform Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_platform_native_keymap_tests)
    ludus_enable_test_exceptions(ludus_platform_native_keymap_tests)
    add_test(NAME ludus_platform_native_keymap_tests COMMAND ludus_platform_native_keymap_tests)
    set_tests_properties(ludus_platform_native_keymap_tests PROPERTIES LABELS "unit;platform;input")
endif()

if(LUDUS_BUILD_TESTS AND LUDUS_PLATFORM_HOSTED_AVAILABLE)
    if(WIN32)
        add_executable(ludus_platform_hosted_tests tests/hosted_pipe_tests.cpp)
        ludus_configure_win32_target(ludus_platform_hosted_tests)
    else()
        # Codec, endpoint session and window over socketpairs and a listening endpoint.
        add_executable(ludus_platform_hosted_tests tests/hosted_window_tests.cpp tests/hosted_surface_tests.cpp)
    endif()
    target_include_directories(ludus_platform_hosted_tests PRIVATE src)
    target_compile_definitions(ludus_platform_hosted_tests PRIVATE LUDUS_PLATFORM_HOSTED=1)
    target_link_libraries(ludus_platform_hosted_tests PRIVATE Ludus::FoundationThreading
        Ludus::Platform Ludus::FoundationContainers Ludus::FoundationStrings Ludus::FoundationTime
        Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_platform_hosted_tests)
    ludus_enable_test_exceptions(ludus_platform_hosted_tests)
    add_test(NAME ludus_platform_hosted_tests COMMAND ludus_platform_hosted_tests)
    set_tests_properties(ludus_platform_hosted_tests PROPERTIES LABELS "unit;platform;input" TIMEOUT 60)
endif()

if(LUDUS_BUILD_TESTS AND LUDUS_PLATFORM_HOSTED_AVAILABLE AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    # Mach rendezvous probe: a child process sends IOSurface send rights to the
    # endpoint's per-session bootstrap name.
    add_executable(ludus_platform_hosted_mach_child tests/hosted_mach_child.cpp)
    target_include_directories(ludus_platform_hosted_mach_child PRIVATE src)
    target_link_libraries(ludus_platform_hosted_mach_child PRIVATE
        Ludus::Platform Ludus::FoundationContainers Ludus::FoundationStrings
        "-framework IOSurface" "-framework CoreFoundation")
    ludus_apply_project_defaults(ludus_platform_hosted_mach_child)

    add_executable(ludus_platform_hosted_mach_tests tests/hosted_mach_tests.cpp)
    target_include_directories(ludus_platform_hosted_mach_tests PRIVATE src)
    target_compile_definitions(ludus_platform_hosted_mach_tests PRIVATE
        LUDUS_HOSTED_MACH_CHILD="$<TARGET_FILE:ludus_platform_hosted_mach_child>")
    add_dependencies(ludus_platform_hosted_mach_tests ludus_platform_hosted_mach_child)
    target_link_libraries(ludus_platform_hosted_mach_tests PRIVATE
        Ludus::Platform Ludus::FoundationContainers Ludus::FoundationStrings Ludus::FoundationTime
        "-framework IOSurface" "-framework CoreFoundation" Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_platform_hosted_mach_tests)
    ludus_enable_test_exceptions(ludus_platform_hosted_mach_tests)
    add_test(NAME ludus_platform_hosted_mach_tests COMMAND ludus_platform_hosted_mach_tests)
    set_tests_properties(ludus_platform_hosted_mach_tests PROPERTIES LABELS "unit;platform;macos" TIMEOUT 60)
endif()

if(LUDUS_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    add_executable(ludus_platform_cocoa_tests tests/cocoa_tests.mm)
    target_link_libraries(ludus_platform_cocoa_tests PRIVATE Ludus::Platform Catch2::Catch2WithMain "-framework AppKit")
    ludus_apply_project_defaults(ludus_platform_cocoa_tests)
    ludus_enable_test_exceptions(ludus_platform_cocoa_tests)
    ludus_configure_cocoa_target(ludus_platform_cocoa_tests)
    add_test(NAME ludus_platform_cocoa_tests COMMAND ludus_platform_cocoa_tests)
    set_tests_properties(ludus_platform_cocoa_tests PROPERTIES LABELS "platform;macos;integration" TIMEOUT 30 RUN_SERIAL TRUE SKIP_RETURN_CODE 4)
endif()

if(LUDUS_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Windows")
    add_executable(ludus_platform_win32_tests tests/win32_tests.cpp)
    target_link_libraries(ludus_platform_win32_tests PRIVATE
        Ludus::Platform Ludus::FoundationContainers Catch2::Catch2WithMain user32)
    ludus_configure_win32_target(ludus_platform_win32_tests)
    ludus_apply_project_defaults(ludus_platform_win32_tests)
    ludus_enable_test_exceptions(ludus_platform_win32_tests)
    add_test(NAME ludus_platform_win32_tests COMMAND ludus_platform_win32_tests)
    set_tests_properties(ludus_platform_win32_tests PROPERTIES LABELS "platform;windows;integration" TIMEOUT 30 RUN_SERIAL TRUE)
endif()

if(LUDUS_BUILD_TESTS AND LUDUS_PLATFORM_ENABLE_WAYLAND)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_platform_wayland_tests tests/wayland_event_tests.cpp)
    # The visibility cases name xdg_toplevel_state values from the generated protocol header.
    target_include_directories(ludus_platform_wayland_tests PRIVATE "${LUDUS_PLATFORM_WAYLAND_GENERATED_DIR}")
    add_dependencies(ludus_platform_wayland_tests ludus_platform_wayland_protocols)
    target_link_libraries(ludus_platform_wayland_tests PRIVATE Ludus::FoundationTime
        Ludus::Platform Catch2::Catch2WithMain PkgConfig::WAYLAND_CLIENT)
    target_compile_definitions(ludus_platform_wayland_tests PRIVATE LUDUS_PLATFORM_WAYLAND=1)
    ludus_apply_project_defaults(ludus_platform_wayland_tests)
    ludus_enable_test_exceptions(ludus_platform_wayland_tests)
    add_test(NAME ludus_platform_wayland_tests COMMAND ludus_platform_wayland_tests)
    set_tests_properties(ludus_platform_wayland_tests PROPERTIES TIMEOUT 10 SKIP_RETURN_CODE 4)

    # Compositor-INDEPENDENT keyboard-normalization tests: exercise the private
    # evdev->Key table and the sink seam without a running compositor. These
    # always run (no SKIP) since they need only Linux input-event-codes + Input.
    add_executable(ludus_platform_keyboard_tests tests/wayland_keyboard_tests.cpp)
    target_include_directories(ludus_platform_keyboard_tests PRIVATE src include)
    target_link_libraries(ludus_platform_keyboard_tests PRIVATE
        Ludus::Platform Ludus::Input Catch2::Catch2WithMain PkgConfig::WAYLAND_CLIENT)
    target_compile_definitions(ludus_platform_keyboard_tests PRIVATE LUDUS_PLATFORM_WAYLAND=1)
    ludus_apply_project_defaults(ludus_platform_keyboard_tests)
    ludus_enable_test_exceptions(ludus_platform_keyboard_tests)
    add_test(NAME ludus_platform_keyboard_tests COMMAND ludus_platform_keyboard_tests)
    set_tests_properties(ludus_platform_keyboard_tests PROPERTIES LABELS "unit;platform;input")

    # LIVE compositor keyboard lifecycle. Skips (code 4) unless LUDUS_TEST_WAYLAND
    # is set with a running compositor.
    add_executable(ludus_platform_live_keyboard_tests tests/wayland_live_keyboard_tests.cpp)
    target_link_libraries(ludus_platform_live_keyboard_tests PRIVATE Ludus::FoundationTime
        Ludus::Platform Ludus::Input Catch2::Catch2WithMain PkgConfig::WAYLAND_CLIENT)
    target_compile_definitions(ludus_platform_live_keyboard_tests PRIVATE LUDUS_PLATFORM_WAYLAND=1)
    ludus_apply_project_defaults(ludus_platform_live_keyboard_tests)
    ludus_enable_test_exceptions(ludus_platform_live_keyboard_tests)
    add_test(NAME ludus_platform_live_keyboard_tests COMMAND ludus_platform_live_keyboard_tests)
    set_tests_properties(ludus_platform_live_keyboard_tests PROPERTIES TIMEOUT 15 SKIP_RETURN_CODE 4)
endif()

install(
    TARGETS ludus_platform_entropy ludus_platform_pacing ludus_platform
    EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)
