cmake_minimum_required(VERSION 3.29)

include(cmake/EngineSetupPreflight.cmake)

set(LUDUS_ENGINE_PROJECT_NAME "Ludus")
set(LUDUS_ENGINE_EXPORT_NAMESPACE "Ludus::")
set(LUDUS_ENGINE_PACKAGE_NAME "Ludus")

project(${LUDUS_ENGINE_PROJECT_NAME} VERSION 0.1.0 LANGUAGES CXX)

# Keep the standalone M0 toolchain probes available independently of the app.
option(LUDUS_MOBILE_PROBE_ONLY "Configure only the mobile toolchain probes" OFF)
if(LUDUS_MOBILE_PROBE_ONLY)
    include(CTest)
    add_subdirectory(tools/mobile-probe)
    return()
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    # Enable in the common parent scope for both Platform and GraphicsRhi.
    enable_language(OBJCXX)
    # Ninja normally removes, appends to, indexes and touches each archive.
    # The native LLVM toolchain can replace and index it in a single process.
    # Leave custom tools, universal binaries and other generators alone.
    if(CMAKE_GENERATOR STREQUAL "Ninja" AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
       AND CMAKE_AR STREQUAL "/usr/bin/ar" AND CMAKE_RANLIB STREQUAL "/usr/bin/ranlib"
       AND NOT CMAKE_OSX_ARCHITECTURES MATCHES ";")
        get_filename_component(ludus_llvm_bin "${CMAKE_CXX_COMPILER_AR}" DIRECTORY)
        set(ludus_libtool "${ludus_llvm_bin}/llvm-libtool-darwin")
        if(EXISTS "${ludus_libtool}")
            foreach(language IN ITEMS CXX OBJCXX)
                if(NOT DEFINED CMAKE_${language}_CREATE_STATIC_LIBRARY)
                    set(CMAKE_${language}_CREATE_STATIC_LIBRARY
                        "\"${ludus_libtool}\" -static -o <TARGET> <LINK_FLAGS> <OBJECTS>")
                endif()
            endforeach()
        endif()
    endif()
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Ludus does not use C++20 named modules. Left on, CMake (CMP0155) runs
# clang-scan-deps on every C++ source and collates each target before it
# compiles; see docs/development/build-profiling.md. Turn this back on only
# when the codebase adopts modules.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

include(CTest)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

include(EngineOptions)
include(EngineCompilerWarnings)
include(EngineSanitizers)
include(EngineTargets)
include(EnginePch)
include(LudusShaders)
include(LudusRenderGraph)
include(LudusRenderCallbacks)
include(LudusReflection)
include(EngineSdkIdentity)

option(LUDUS_BUILD_TESTS "Build Ludus tests" ON)
option(LUDUS_BUILD_SHADER_WORKER "Build the optional native Slang compiler library and headless worker" OFF)
option(LUDUS_SHADER_WORKER_ONLY "Configure only the headless shader tooling closure" OFF)
# Cross builds (Emscripten) compile luslc for the target, so they lower LUSL sources with a
# host luslc built from the same sources in this mode (scripts/bootstrap-luslc, LUDUS_LUSLC).
option(LUDUS_LUSLC_ONLY "Configure only luslc, the host LUSL compiler for cross builds" OFF)
option(LUDUS_BUILD_SMOKE_APP "Build the smoke executable" ON)
option(LUDUS_BUILD_WINDOWS_RUNTIME "Build the Windows source runtime beyond Platform and RHI" OFF)
option(LUDUS_BUILD_WORLD_DEMO "Build the graphical game world reference (requires shader tools)" OFF)
option(LUDUS_BUILD_SHADER_PROBE "Build the isolated offline shader feasibility probe" OFF)
option(LUDUS_BUILD_RENDER_SCRIPTS "Build the Qt-free project render callback host and acceptance loop" OFF)
option(LUDUS_BUILD_LUAU_PROBE "Build the private S0 Luau feasibility probe (requires scripts/luau-probe bootstrap)" OFF)
option(LUDUS_BUILD_ICU_PROBE "Build the private L0 ICU4C localization backend probe (requires scripts/icu-probe bootstrap)" OFF)
option(LUDUS_BUILD_UNICODE "Build Ludus::Unicode and ICU-backed localization formatting (requires scripts/icu-probe bootstrap)" OFF)
option(LUDUS_BUILD_WEB_TEXT "Build the browser Text component from bootstrapped font sources" "${LUDUS_BUILD_UNICODE}")
option(LUDUS_BUILD_SCRIPT_SESSION "Build the experimental S2 Luau debug/replacement session" OFF)
option(LUDUS_BUILD_VISUAL_SEQUENCE "Build the private S3 visual sequence authoring bridge" OFF)
option(LUDUS_BUILD_BEHAVIOR "Build and install the opt-in S4 C++/Luau behavior provider" OFF)
option(LUDUS_BUILD_WEB_SAMPLES "Build precompiled browser editor sample players" OFF)
option(LUDUS_BUILD_BEHAVIOR_ACCEPTANCE "Build S4 project-owned acceptance examples" OFF)
option(LUDUS_BUILD_SCRIPT_INTERACTION "Build the experimental S1 native/Luau headless interaction" OFF)
# The Editor workspace (apps/editor) is an OPTIONAL developer tool, OFF by
# default. When OFF, configure/build/install and browser targets must not search
# for, link, or export Qt. Qt discovery happens only inside the enabled app
# subdirectory (see apps/editor/CMakeLists.txt), never globally. See
# .kiro/specs/editor-workspace/{requirements,design}.md (E01/E02).
option(LUDUS_BUILD_EDITOR "Build the optional Qt editor workspace (apps/editor)" OFF)
option(LUDUS_BUILD_NETWORK_NATIVE_PROBE "Build the private N2 GameNetworkingSockets transport qualification" OFF)
option(LUDUS_BUILD_NETWORK_QUALIFICATION "Build the N5 browser interoperability fixture" OFF)
option(LUDUS_BUILD_WEB_AUDIO "Build the isolated shared-memory browser audio package" OFF)
option(LUDUS_BUILD_WEB_PROBES "Build browser feasibility probes" ON)
option(LUDUS_BUILD_WEB_EDGE_PARITY "Build the browser edge record parity probe, which needs the host shader tools" OFF)
option(LUDUS_BUILD_WEB_REFERENCE_PARITY "Build the RT1 browser parity probe with the host shader tools" OFF)
include(EngineInitOptions)
include(EngineEditorOptions)
if(LUDUS_BUILD_BEHAVIOR)
    include(LudusBehaviorProfile)
    ludus_behavior_admit_profile("${PROJECT_SOURCE_DIR}/config/behavior_profiles.json" LUDUS_BEHAVIOR_TARGET_PROFILE)
endif()
if(LUDUS_BUILD_NETWORK_NATIVE_PROBE AND
        (NOT CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Linux)$" OR LUDUS_SHADER_WORKER_ONLY))
    message(FATAL_ERROR "The N2 network transport probe needs a native Linux or macOS engine build")
endif()
if(LUDUS_BUILD_NETWORK_NATIVE_PROBE)
    # GNS exports C compile features to its adapter and test consumers.
    enable_language(C)
endif()
if(EMSCRIPTEN)
    # Native Catch2 test targets are not browser executables.
    if(LUDUS_BUILD_TESTS)
        message(FATAL_ERROR "Use a web-emscripten preset; native tests are not browser targets")
    endif()
endif()
option(LUDUS_ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(LUDUS_ENABLE_COVERAGE "Enable coverage instrumentation" OFF)

# ccache defaults on when the environment requests it (e.g. CI exports
# LUDUS_ENABLE_CCACHE=1), otherwise off for plain local builds.
if(DEFINED ENV{LUDUS_ENABLE_CCACHE} AND NOT "$ENV{LUDUS_ENABLE_CCACHE}" STREQUAL "" AND NOT "$ENV{LUDUS_ENABLE_CCACHE}" STREQUAL "0")
    set(LUDUS_ENABLE_CCACHE_DEFAULT ON)
else()
    set(LUDUS_ENABLE_CCACHE_DEFAULT OFF)
endif()

option(LUDUS_ENABLE_CCACHE "Use ccache when available" ${LUDUS_ENABLE_CCACHE_DEFAULT})

# A directory where every render graph of this tree reads and publishes compiled shader stages, so
# graphs that link the same stage compile it once. Empty by default; CI names one it caches between jobs
# (docs/development/continuous-integration.md#shared-shader-stages).
set(LUDUS_SHADER_STAGE_CACHE "$ENV{LUDUS_SHADER_STAGE_CACHE}" CACHE PATH "Directory of shader stages shared by render graph builds")

# Opt-in reuse of ccache results between checkouts at different paths, such as
# concurrent agent worktrees (LUDUS_CCACHE_SHARE_CHECKOUTS=1). Off by default:
# it changes __FILE__ and debug-info paths; see docs/development/building.md.
if(DEFINED ENV{LUDUS_CCACHE_SHARE_CHECKOUTS} AND NOT "$ENV{LUDUS_CCACHE_SHARE_CHECKOUTS}" STREQUAL "" AND NOT "$ENV{LUDUS_CCACHE_SHARE_CHECKOUTS}" STREQUAL "0")
    set(LUDUS_CCACHE_SHARE_CHECKOUTS_DEFAULT ON)
else()
    set(LUDUS_CCACHE_SHARE_CHECKOUTS_DEFAULT OFF)
endif()

option(LUDUS_CCACHE_SHARE_CHECKOUTS "Let ccache reuse objects compiled in checkouts at other paths" ${LUDUS_CCACHE_SHARE_CHECKOUTS_DEFAULT})
option(LUDUS_ENABLE_TIME_TRACE "Emit Clang -ftime-trace per-TU compile profiles" OFF)

if(DEFINED ENV{CI} AND NOT "$ENV{CI}" STREQUAL "")
    set(LUDUS_WARNINGS_AS_ERRORS_DEFAULT ON)
else()
    set(LUDUS_WARNINGS_AS_ERRORS_DEFAULT OFF)
endif()

option(LUDUS_WARNINGS_AS_ERRORS "Treat project compiler warnings as errors" ${LUDUS_WARNINGS_AS_ERRORS_DEFAULT})
option(LUDUS_ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(LUDUS_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
option(LUDUS_ENABLE_HWASAN "Enable HWAddressSanitizer (Android arm64)" OFF)

include(EngineBuildFlavor)
if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    include(EngineWindowsMsvc)
endif()
ludus_configure_project_options(ludus_project_options)
ludus_configure_project_warnings(ludus_project_warnings)
ludus_configure_project_sanitizers(ludus_project_options)

if(LUDUS_ENABLE_CCACHE)
    find_program(LUDUS_CCACHE_PROGRAM ccache)
    if(LUDUS_CCACHE_PROGRAM)
        message(STATUS "Using ccache: ${LUDUS_CCACHE_PROGRAM}")
        set(ludus_ccache_launcher "${LUDUS_CCACHE_PROGRAM}")
        if(LUDUS_CCACHE_SHARE_CHECKOUTS)
            # CMake can spell the checkout through a symlink (it always keeps
            # macOS /tmp for /private/tmp) while init's Conan toolchain uses the
            # resolved path. base_dir then lists both spellings, and PWD names
            # the build directory as CMake spells it: ccache relativizes paths
            # against $PWD when it is the working directory, and otherwise
            # against the resolved directory, which would route every
            # /tmp-spelled path through / and this checkout's own name.
            file(REAL_PATH "${PROJECT_SOURCE_DIR}" ludus_real_source_dir)
            set(ludus_ccache_base_dir "${PROJECT_SOURCE_DIR}")
            set(ludus_ccache_minimum_version "4.8")
            set(ludus_ccache_environment "")
            if(NOT ludus_real_source_dir STREQUAL PROJECT_SOURCE_DIR)
                string(APPEND ludus_ccache_base_dir ":${ludus_real_source_dir}")
                set(ludus_ccache_minimum_version "4.12")
                find_program(LUDUS_ENV_PROGRAM env)
                if(LUDUS_ENV_PROGRAM)
                    set(ludus_ccache_environment "${LUDUS_ENV_PROGRAM}" "PWD=${CMAKE_BINARY_DIR}")
                endif()
            endif()
            execute_process(COMMAND "${LUDUS_CCACHE_PROGRAM}" --version
                OUTPUT_VARIABLE ludus_ccache_version_text ERROR_QUIET)
            string(REGEX MATCH "version ([0-9]+\\.[0-9]+)" ludus_ccache_version_match "${ludus_ccache_version_text}")
            if("${CMAKE_MATCH_1}" VERSION_LESS ludus_ccache_minimum_version)
                message(WARNING "LUDUS_CCACHE_SHARE_CHECKOUTS needs ccache ${ludus_ccache_minimum_version} or newer "
                    "for base_dir=${ludus_ccache_base_dir}; found '${ludus_ccache_version_match}', so results stay "
                    "specific to this checkout")
            else()
                # base_dir rewrites paths inside this checkout relative to the
                # build directory, so other checkouts hash the same command line.
                # hash_dir=false lets -g objects match too; a reused object's
                # debug info names the build directory that first compiled it.
                list(APPEND ludus_ccache_launcher "base_dir=${ludus_ccache_base_dir}" "hash_dir=false"
                    "absolute_paths_in_stderr=true")
                list(PREPEND ludus_ccache_launcher ${ludus_ccache_environment})
                message(STATUS "ccache shares results with other checkouts (base_dir=${ludus_ccache_base_dir})")
            endif()
        endif()
        # Wrap compilation only. ccache is a compiler cache, not a linker, so it
        # must not be attached to the link rule (doing so corrupts link commands).
        set(CMAKE_C_COMPILER_LAUNCHER "${ludus_ccache_launcher}" CACHE STRING "" FORCE)
        set(CMAKE_CXX_COMPILER_LAUNCHER "${ludus_ccache_launcher}" CACHE STRING "" FORCE)
    else()
        message(WARNING "LUDUS_ENABLE_CCACHE is ON, but ccache was not found")
    endif()
else()
    # The launcher above is a forced cache entry. Drop it when ccache is turned
    # off so an existing build tree stops using ccache without --fresh.
    foreach(ludus_language IN ITEMS C CXX)
        if(LUDUS_CCACHE_PROGRAM AND CMAKE_${ludus_language}_COMPILER_LAUNCHER)
            list(FIND CMAKE_${ludus_language}_COMPILER_LAUNCHER "${LUDUS_CCACHE_PROGRAM}" ludus_ccache_index)
            if(ludus_ccache_index GREATER_EQUAL 0)
                unset(CMAKE_${ludus_language}_COMPILER_LAUNCHER CACHE)
            endif()
        endif()
    endforeach()
endif()

# Gameplay compatibility identity comes from the same actual SDK inputs.
# The gameplay ABI version matches game_api::kAbiMajor/kAbiMinor (abi.h); the identity,
# the generated GameHost identity header and the SDK manifest all read it from here.
set(LUDUS_GAME_ABI_MAJOR 1)
set(LUDUS_GAME_ABI_MINOR 2)
set(LUDUS_GAMEPLAY_ABI "${LUDUS_GAME_ABI_MAJOR}.${LUDUS_GAME_ABI_MINOR}")
set(LUDUS_COMPILER_ID "${CMAKE_CXX_COMPILER_ID}")
set(LUDUS_COMPILER_VERSION "${CMAKE_CXX_COMPILER_VERSION}")
find_package(Git QUIET)
set(LUDUS_GIT_REVISION "unknown")
if(Git_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${PROJECT_SOURCE_DIR}" rev-parse HEAD
        OUTPUT_VARIABLE LUDUS_GIT_REVISION_OUTPUT
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(LUDUS_GIT_REVISION_OUTPUT)
        set(LUDUS_GIT_REVISION "${LUDUS_GIT_REVISION_OUTPUT}")
    endif()
    # The installed manifest, build metadata and Editor setup checks compare this
    # revision. Re-run configure when HEAD moves (commit, pull, checkout) so a
    # plain `cmake --build` or IDE build after a pull cannot install an engine
    # labelled with the previous revision. Worktrees keep HEAD in their own
    # git directory, so ask git for each path instead of assuming `.git/`.
    foreach(LUDUS_GIT_HEAD_RELATIVE_PATH IN ITEMS HEAD logs/HEAD packed-refs)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${PROJECT_SOURCE_DIR}" rev-parse --path-format=absolute --git-path
                    "${LUDUS_GIT_HEAD_RELATIVE_PATH}"
            OUTPUT_VARIABLE LUDUS_GIT_HEAD_PATH
            ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        if(LUDUS_GIT_HEAD_PATH AND EXISTS "${LUDUS_GIT_HEAD_PATH}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${LUDUS_GIT_HEAD_PATH}")
        endif()
    endforeach()
endif()

option(LUDUS_MOBILE_PLAYABLE "Build the packaged mobile route and runtime services" OFF)
option(LUDUS_MOBILE_DEVICE_PLAYER "Build the iPad player of Play on Device packages with Renderer and Metal" OFF)
option(LUDUS_MOBILE_HOST "Build the static mobile host and toolchain probes" OFF)
if(LUDUS_MOBILE_HOST)
    if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Android|iOS)$")
        message(FATAL_ERROR "Select an ios-* or android-* preset for LUDUS_MOBILE_HOST.")
    endif()
    if(LUDUS_MOBILE_DEVICE_PLAYER)
        # docs/architecture/playable-world-workflow.md, "Play on Device". Its own presets keep the
        # rendering closure out of the lifecycle and toolchain builds.
        if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" OR LUDUS_MOBILE_PLAYABLE)
            message(FATAL_ERROR "Select an ios-device-player-* preset for LUDUS_MOBILE_DEVICE_PLAYER.")
        endif()
        include(IosDevicePlayer)
        return()
    endif()
    set(LUDUS_BUILD_TESTS OFF)
    string(APPEND LUDUS_SDK_VARIANT "-${CMAKE_CXX_COMPILER_TARGET}-playable-${LUDUS_MOBILE_PLAYABLE}")
    configure_file(cmake/CheckSdkVariant.cmake.in "${PROJECT_BINARY_DIR}/cmake/CheckSdkVariant.cmake" @ONLY)
    install(SCRIPT "${PROJECT_BINARY_DIR}/cmake/CheckSdkVariant.cmake" ALL_COMPONENTS)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    # Retain line information for the archive dSYM and Android native symbols.
    if(LUDUS_MOBILE_PLAYABLE)
        add_compile_options("$<$<CONFIG:Release>:-g>")
    endif()
    add_subdirectory(modules/foundation/base)
    add_subdirectory(modules/foundation/time)
    add_subdirectory(modules/foundation/memory)
    add_subdirectory(modules/foundation/containers)
    add_subdirectory(modules/foundation/hash)
    add_subdirectory(modules/foundation/strings)
    add_subdirectory(modules/foundation/math)
    add_subdirectory(modules/foundation/logging)
    add_subdirectory(modules/foundation/filesystem)
    add_subdirectory(modules/input)
    if(LUDUS_MOBILE_PLAYABLE)
        add_subdirectory(modules/foundation/threading)
        add_subdirectory(modules/foundation/profiling)
        add_subdirectory(modules/localization)
        add_subdirectory(third_party/miniaudio)
        add_subdirectory(modules/audio)
    endif()
    if(LUDUS_BUILD_BEHAVIOR)
        # The mobile SDK packages the provider with its host cooker tools
        # (docs/architecture/behavior-s6.md#mobile-device-qualification).
        add_subdirectory(modules/runtime/scripting)
        add_subdirectory(modules/runtime/behavior)
        if(LUDUS_BUILD_BEHAVIOR_ACCEPTANCE)
            add_subdirectory(tools/script-provider)
        endif()
    endif()
    add_subdirectory(tools/mobile-probe)
    add_subdirectory(apps/mobile)
    include(InstallMobileSdk)
    return()
elseif(CMAKE_SYSTEM_NAME MATCHES "^(Android|iOS)$")
    message(FATAL_ERROR "Select a mobile host preset. Mobile targets require a native lifecycle adapter.")
endif()

if(LUDUS_VISUAL_STUDIO_MULTI_CONFIG)
    include(EngineWindowsSdk)
    ludus_install_windows_sdk_guard()
else()
    set(LUDUS_GAME_COMPATIBILITY_IDENTITY
        "${LUDUS_GIT_REVISION}|${LUDUS_SDK_VARIANT}|${LUDUS_CXX_RUNTIME_ABI}|${LUDUS_COMPILER_ID} ${LUDUS_COMPILER_VERSION}|${LUDUS_TARGET_TRIPLE}|abi-${LUDUS_GAMEPLAY_ABI}")

    configure_file(cmake/CheckSdkVariant.cmake.in "${PROJECT_BINARY_DIR}/cmake/CheckSdkVariant.cmake" @ONLY)
    install(SCRIPT "${PROJECT_BINARY_DIR}/cmake/CheckSdkVariant.cmake" ALL_COMPONENTS)
endif()

if(LUDUS_BUILD_WINDOWS_RUNTIME AND (NOT WIN32 OR LUDUS_VISUAL_STUDIO_MULTI_CONFIG))
    message(FATAL_ERROR "LUDUS_BUILD_WINDOWS_RUNTIME requires a single-configuration Windows build. Use the windows-msvc-runtime preset.")
endif()

# The luslc-only host tree links none of the initialized packages the preflight checks.
if(NOT LUDUS_LUSLC_ONLY)
    include(EngineDependencyPreflight)
endif()

include(EngineTestDiagnostics)
include(EngineTestFiles)

if(LUDUS_BUILD_WEB_AUDIO)
    if(NOT EMSCRIPTEN)
        message(FATAL_ERROR "Browser audio requires the web-emscripten-audio-development preset")
    endif()
    # Every object in the dedicated package uses the SDK's shared-memory ABI.
    add_compile_options(-sWASM_WORKERS=1)
    add_subdirectory(modules/foundation/base)
    foreach(module IN ITEMS memory containers hash strings math time profiling threading logging)
        add_subdirectory(modules/foundation/${module})
    endforeach()
    add_subdirectory(third_party/miniaudio)
    add_subdirectory(modules/audio)
    add_subdirectory(modules/foundation/filesystem)
    add_subdirectory(third_party/yyjson)
    add_subdirectory(modules/foundation/parsing)
    add_subdirectory(modules/content)
    add_subdirectory(modules/audio/content)
    add_subdirectory(apps/browser_audio)
    return()
endif()

add_subdirectory(modules/foundation/base)
if(LUDUS_LUSLC_ONLY)
    if(EMSCRIPTEN OR LUDUS_SHADER_WORKER_ONLY OR NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
        message(FATAL_ERROR "LUDUS_LUSLC_ONLY builds the host luslc: configure it natively on Linux, macOS or Windows, without LUDUS_SHADER_WORKER_ONLY")
    endif()
    add_subdirectory(modules/foundation/memory)
    add_subdirectory(modules/foundation/hash)
    add_subdirectory(modules/foundation/strings)
    add_subdirectory(modules/foundation/containers)
    add_subdirectory(modules/foundation/time)
    add_subdirectory(modules/foundation/filesystem)
    add_subdirectory(third_party/yyjson)
    add_subdirectory(modules/foundation/parsing)
    add_subdirectory(modules/tooling/shader_compiler)
    add_subdirectory(modules/tooling/shader_language)
    add_subdirectory(tools/luslc)
    return()
endif()
if(LUDUS_SHADER_WORKER_ONLY)
    if(EMSCRIPTEN OR NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
        message(FATAL_ERROR "The shader worker requires a native Linux, macOS or Windows host")
    endif()
    set(LUDUS_BUILD_SHADER_WORKER ON)
    add_subdirectory(modules/foundation/memory)
    add_subdirectory(modules/foundation/hash)
    add_subdirectory(modules/foundation/strings)
    add_subdirectory(modules/foundation/containers)
    add_subdirectory(modules/foundation/time)
    add_subdirectory(modules/foundation/filesystem)
    add_subdirectory(third_party/yyjson)
    add_subdirectory(modules/foundation/parsing)
    if(NOT WIN32)
        # POSIX workers serve concurrent connections on FoundationThreading lanes.
        add_subdirectory(modules/foundation/profiling)
        add_subdirectory(modules/foundation/threading)
    endif()
    add_subdirectory(modules/tooling/shader_compiler)
    # The worker lowers LUSL sources in process; luslc shares that library.
    add_subdirectory(modules/tooling/shader_language)
    add_subdirectory(tools/luslc)
    add_subdirectory(tools/lusl-declarations)
    configure_package_config_file("${PROJECT_SOURCE_DIR}/cmake/LudusShaderToolsConfig.cmake.in"
        "${PROJECT_BINARY_DIR}/LudusShaderToolsConfig.cmake"
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/LudusShaderTools")
    install(FILES "${PROJECT_BINARY_DIR}/LudusShaderToolsConfig.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/LudusShaderTools")
    install(EXPORT LudusTargets NAMESPACE Ludus:: FILE LudusShaderToolsTargets.cmake
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/LudusShaderTools")
    return()
endif()
if(WIN32 AND LUDUS_BUILD_EDITOR AND NOT LUDUS_BUILD_WINDOWS_RUNTIME)
    message(FATAL_ERROR "The Windows Editor requires the windows-msvc-runtime preset and -DLUDUS_BUILD_EDITOR=ON.")
endif()
if(WIN32 AND (LUDUS_BUILD_TESTS OR LUDUS_VISUAL_STUDIO_MULTI_CONFIG OR LUDUS_BUILD_WINDOWS_RUNTIME))
    include(EngineD3D12Agility)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    if(NOT LUDUS_BUILD_WINDOWS_RUNTIME)
        # Windows builds the FoundationThreading closure (threading.md, T3) and the
        # Direct3D 12 bring-up closure: Platform's Win32 window and the RHI
        # (docs/architecture/windows-direct3d12.md). Keep the installed Windows
        # module list in dependency order and closed over its Ludus::* links.
        # FoundationProfiling links
        # FoundationStrings, which links FoundationHash; Platform links Input, Logging
        # and Identity (through PlatformEntropy); the RHI links Math and Threading.
        # scripts/python/test_ci.py checks this list against the modules' links.
        foreach(module IN ITEMS memory containers hash strings time profiling threading identity math logging filesystem)
            add_subdirectory(modules/foundation/${module})
        endforeach()
        if(LUDUS_BUILD_TESTS)
            # The RHI tests lower LUSL shaders (the fullscreen diagnostic), so the closure carries
            # luslc and its libraries, as the LUDUS_LUSLC_ONLY host build does.
            add_subdirectory(third_party/yyjson)
            add_subdirectory(modules/foundation/parsing)
            add_subdirectory(modules/tooling/shader_compiler)
            add_subdirectory(modules/tooling/shader_language)
            add_subdirectory(tools/luslc)
        endif()
        add_subdirectory(modules/input)
        add_subdirectory(modules/platform)
        add_subdirectory(modules/graphics/rhi)
        if(LUDUS_VISUAL_STUDIO_MULTI_CONFIG)
            ludus_install_windows_sdk()
        endif()
        if(LUDUS_BUILD_TESTS AND LUDUS_ENABLE_ASAN)
            add_subdirectory(tests/quality)
        endif()
        return()
    endif()
endif()
# Portable bounded networking primitives are shared by native and web targets.
add_subdirectory(modules/network/core)
add_subdirectory(modules/foundation/memory)
add_subdirectory(modules/foundation/hash)
# FoundationIdentity depends only on FoundationBase and builds for native and web.
add_subdirectory(modules/foundation/identity)
add_subdirectory(modules/foundation/strings)
# Opt-in pinned ICU4C owner; ordinary configure/build/install stay offline and ICU-free.
if(LUDUS_BUILD_UNICODE)
    add_subdirectory(modules/foundation/unicode)
endif()
add_subdirectory(modules/localization)
add_subdirectory(modules/foundation/containers)
add_subdirectory(modules/foundation/filesystem)
add_subdirectory(modules/foundation/threading)
add_subdirectory(tools/container-bench)
add_subdirectory(modules/gameplay/world)
# FoundationMath depends only on FoundationBase. It is added before any consumer
# and outside the native-only branch so native and browser targets share it.
add_subdirectory(modules/foundation/math)
# FoundationGeometry (ADR 0024) depends on Base, Math and Containers only.
add_subdirectory(modules/foundation/geometry)
add_subdirectory(modules/gameplay/camera)
add_subdirectory(modules/gameplay/sequencer)
# Animation depends on Base, Containers, Hash and Math only and builds for native and web.
# Its private ACL decoder and the AnimationCook compressor include the vendored, hash-locked
# ACL 2.1.0 and RTM 2.2.0 headers.
add_subdirectory(third_party/acl)
add_subdirectory(modules/animation)
add_subdirectory(modules/physics/fluid)
# PhysicsCollision depends on Base, Containers, Identity and Math only and builds for native and web.
add_subdirectory(modules/physics/collision)
add_subdirectory(modules/gameplay/traversal)
# PhysicsRigid adds bodies and the fixed tick over PhysicsCollision and builds for native and web.
add_subdirectory(modules/physics/rigid)
# GameplayCameraPhysics adapts PhysicsCollision read views to camera collision queries (native and web).
add_subdirectory(modules/gameplay/camera/physics)
add_subdirectory(modules/foundation/time)
option(LUDUS_PHYSICS_WORKLOAD_PROBES "Instrument private P5 comparisons in a dedicated SDK build" OFF)
if(LUDUS_PHYSICS_WORKLOAD_PROBES)
    foreach(target IN ITEMS ludus_physics_collision ludus_physics_rigid)
        target_compile_definitions(${target} PRIVATE LUDUS_PHYSICS_WORKLOAD_PROBES)
        target_link_libraries(${target} PRIVATE Ludus::FoundationTime)
    endforeach()
endif()
if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(apps/mobile)
endif()
add_subdirectory(modules/network/session)
add_subdirectory(modules/network/replication)
if(LUDUS_BUILD_NETWORK_QUALIFICATION)
    if(NOT EMSCRIPTEN)
        message(FATAL_ERROR "Configure tests/network_qualification against an installed SDK for the native gate")
    endif()
    add_subdirectory(tests/network_qualification)
endif()
add_subdirectory(modules/foundation/logging)
add_subdirectory(modules/foundation/profiling)
add_subdirectory(tools/memory-bench)
add_subdirectory(tools/ltc-fit)
# Runtime Ui has no Platform/RHI/Text dependency and builds on both toolchains.
add_subdirectory(modules/ui)
# Input is configured before Platform: Platform depends on Input for the
# normalized keyboard record/sink vocabulary (one-way dependency).
add_subdirectory(modules/input)
# Private pinned miniaudio C dependency (locked source bootstrap, hash-verified
# at configure time). Added before the audio module, which links it PRIVATE. It
# deliberately enables the C language for its own targets; the root project
# otherwise declares CXX only (audio spec design section 2, decision log A0).
add_subdirectory(third_party/miniaudio)
# Audio depends only on FoundationBase/Containers/Logging and the private
# miniaudio dependency; it does not depend on Platform/RHI/Input/Text. It builds
# for both native and web targets (same production renderer; design section 1).
add_subdirectory(modules/audio)
if(NOT EMSCRIPTEN)
    add_subdirectory(modules/audio/midi)
endif()
add_subdirectory(third_party/yyjson)
add_subdirectory(modules/foundation/parsing)
add_subdirectory(modules/tooling/shader_compiler)
add_subdirectory(modules/tooling/shader_language)
# Web builds get only its language service, for the browser Editor.
add_subdirectory(tools/luslc)
# The world demo compiles LUSL renderer recipes, which a native tree lowers with the luslc target
# defined above (cmake/LudusShaders.cmake resolves it while configuring the demo).
add_subdirectory(apps/world_demo)
# The SDK .luslh generator needs the Slang-linked compiler of shader-worker builds.
if(TARGET ludus_shader_compiler)
    add_subdirectory(tools/lusl-declarations)
endif()
add_subdirectory(modules/foundation/reflection)
add_subdirectory(modules/foundation/serialization)
# Native game modules are shared libraries that link the installed reflection
# and serialization codecs statically. Their whole static closure must be
# position-independent, whether or not the Behavior provider is built.
if(NOT EMSCRIPTEN)
    set_target_properties(ludus_foundation_base ludus_assert_runtime ludus_foundation_memory ludus_foundation_math
        ludus_foundation_parsing ludus_foundation_parsing_json ludus_yyjson PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
add_subdirectory(modules/foundation/config)
add_subdirectory(modules/runtime/configuration)
if(NOT EMSCRIPTEN)
    add_subdirectory(tools/configuration)
endif()
add_subdirectory(modules/content)
add_subdirectory(modules/localization/content)
# LUSCN cooked scene format contract shared by SceneCook, the Editor and Resources.
add_subdirectory(modules/content/scene_format)
add_subdirectory(modules/content/render_graph_format)
# Render-graph compute execution over host memory (#4172); Foundation and the graph format only, native and web.
add_subdirectory(modules/graphics/render_graph_cpu)
# LUGEO cooked geometry format contract shared by GeometryContent's cooker,
# the Editor composer and GeometryContent's loader (curves and surfaces, G5).
add_subdirectory(modules/content/geometry_format)
# JSON form of a physical camera, shared by scene sources, World levels, sequences and the Editor (C6).
add_subdirectory(modules/content/camera_source)
# Hand-readable Ludus scene source (.luscene.json) and its validating reader.
add_subdirectory(modules/content/scene_source)
# LUSTR cooked string dictionary contract, validating reader and deterministic writer.
add_subdirectory(modules/content/string_dictionary_format)
add_subdirectory(modules/content/string_dictionary)
# LUSPR cooked sprite atlas contract, validating reader and deterministic writer.
add_subdirectory(modules/content/sprite_format)
add_subdirectory(modules/content/sprite_atlas)
# LUFOL cooked foliage placement page contract, encoder and validating reader (foliage F0).
add_subdirectory(modules/content/foliage_format)
add_subdirectory(modules/content/foliage_pages)
# Versioned UUID authoring records and the one-time World ID migration manifest.
add_subdirectory(modules/content/identity_records)
# LUSEQ cooked sequence format contract shared by the sequence cooker and decoder.
add_subdirectory(modules/content/sequence_format)
# .luseq.json source document, LUSEQ cooker and decoder over GameplaySequencer.
add_subdirectory(modules/content/sequence_content)
# Stage-4 two-pass World restore; bridges ContentIdentity and GameplayWorld.
add_subdirectory(modules/content/world_restore)
# LUTRN cooked terrain revision format contract shared by ContentTerrain's cooker and reader.
add_subdirectory(modules/content/terrain_format)
# Open-world budget table, reference workloads and cost estimator (OW1); Foundation and format headers only.
add_subdirectory(modules/content/world_budget)
# LUWCM World cell manifest contract, encoder and validating reader, and the automatic partition cook that
# writes it (OW2); Foundation and content only, native and web.
add_subdirectory(modules/content/world_cell_format)
add_subdirectory(modules/content/world_cells)
add_subdirectory(modules/content/world_cell_cook)
# Headless terrain fields, drainage, wetness and material rules (T1); Foundation-only, native and web.
add_subdirectory(modules/content/terrain)
add_subdirectory(modules/gameplay/terrain)
add_subdirectory(modules/gameplay/physics)
if(NOT CMAKE_CROSSCOMPILING AND NOT EMSCRIPTEN)
    add_subdirectory(tools/terrain-import EXCLUDE_FROM_ALL)
endif()
# Bounded terrain foliage placement cook producing LUFOL page sets (foliage F0); native and web.
add_subdirectory(modules/content/foliage_cook)
# LUWTH climate contract, its headless cooker and the deterministic fixed-tick weather runtime;
# Foundation-only, native and web (docs/modules/gameplay/weather.md).
add_subdirectory(modules/content/weather_format)
add_subdirectory(modules/content/weather)
add_subdirectory(modules/gameplay/weather)
# Spatial ambience zones of a World and their deterministic listener mix (WB10); native and web.
add_subdirectory(modules/content/ambience)
add_subdirectory(modules/gameplay/ambience)
# LUVOX cooked voxel format contract and its source parser, .vox importer, deterministic cook and CPU ray
# oracle (voxel worlds V1); Foundation-only, native and web (docs/modules/content/voxel.md).
add_subdirectory(modules/content/voxel_format)
add_subdirectory(modules/content/voxel)
# Procedural generation digests, validated stage cache and traces (P1); Foundation-only, native and web.
add_subdirectory(modules/content/procedural/core)
# Headless procedural scatter kernel (P0), staged coordinator (P1) and EG0 shared environment fields.
add_subdirectory(modules/content/procedural/environment)
# EG1 data-only biome definitions, project palettes, validation and canonical sources; native and web.
add_subdirectory(modules/content/procedural/biome)
# EG5 climate profiles and generated weather presets, seasonal schedules and regions; native and web.
add_subdirectory(modules/content/procedural/climate)
add_subdirectory(modules/gameplay/wildlife)
# Ambience zones generated from biome weights and terrain water (WB10); native and web.
add_subdirectory(modules/content/procedural/ambience)
# Shared socket assembly, wardrobe binding resolution and chassis validation (P3); Core and Math.
add_subdirectory(modules/content/procedural/spatial)
# Cooked regional plan contract and its planner-free runtime reader (P5); native and web.
add_subdirectory(modules/content/plan_format)
add_subdirectory(modules/content/region_tiles)
# Modular assembly stages on the procedural executor (P1); Foundation-only, native and web.
add_subdirectory(modules/content/procedural/architecture)
# Stored-block PNG encoder shared by the human exporter and sequence capture.
add_subdirectory(modules/content/png)
add_subdirectory(modules/content/procedural/character)
add_subdirectory(modules/content/garment_format)
add_subdirectory(modules/content/procedural/garment)
add_subdirectory(modules/physics/garment)
# Persistent procedural generation cache store on Content's file adapter (P1).
add_subdirectory(modules/content/procedural/storage)
# Scene cooker (pbrt-reference-v1). The library builds for every target; its
# file I/O reports Unsupported where Ludus::Content has no native file access,
# and the ludus-cook CLI plus golden tests are native-host only (Linux, macOS, Windows).
# Private pinned stb_image (PNG/JPEG/Radiance decoding for the best-effort scene
# importers) and MikkTSpace (their tangent generation).
add_subdirectory(third_party/stb)
add_subdirectory(third_party/mikktspace)
# Windows uses its Win32 file operations (D6a).
add_subdirectory(modules/content/scene_cook)
# Cooked curves/surfaces geometry codecs, loading and publication (G5).
add_subdirectory(modules/geometry/content)
add_subdirectory(modules/audio/content)
# Versioned environment packs over the biome, scene cook and audio content stores (LA4).
add_subdirectory(modules/content/environment_pack)
# Audio configuration schema and Live mix owner; links Audio and FoundationConfig.
add_subdirectory(modules/audio/configuration)
add_subdirectory(modules/runtime/resources)

# Ludus::GameApi is a header-only INTERFACE target defining the gameplay module
# ABI (project-live-reload design section 2). It links no engine implementation,
# so it is available to both native and browser configures; the native GameHost
# runtime library and the loader live under the native branch below.
add_subdirectory(modules/runtime/game_api)
add_subdirectory(modules/runtime/lifecycle)
add_subdirectory(modules/runtime/property_binding)
add_subdirectory(modules/runtime/render_variables)
add_subdirectory(modules/runtime/render_callbacks)
add_subdirectory(modules/runtime/render_script_staging)
add_subdirectory(modules/runtime/world_data)

if(NOT EMSCRIPTEN OR LUDUS_BUILD_WEB_TEXT)
    add_subdirectory(modules/text)
endif()

if(EMSCRIPTEN)
    add_subdirectory(modules/platform)
    add_subdirectory(modules/graphics/rhi)
    add_subdirectory(modules/runtime/world_data_publication)
    add_subdirectory(modules/graphics/renderer)
    # Cooked first-person playable World decoder; needs Renderer description types.
    add_subdirectory(modules/gameplay/playable_world)
    add_subdirectory(modules/graphics/terrain)
    add_subdirectory(modules/runtime/shader_development)
    add_subdirectory(modules/graphics/text)
    add_subdirectory(modules/graphics/ui_render)
    add_subdirectory(modules/graphics/sprites)
    add_subdirectory(modules/graphics/ui_text)
    if(LUDUS_BUILD_WEB_PROBES)
        add_subdirectory(tools/web-rhi-probe)
        add_subdirectory(tools/web-frame-probe)
        add_subdirectory(tools/web-platform-probe)
        add_subdirectory(tools/ui-scroll-trials EXCLUDE_FROM_ALL)
        add_subdirectory(tools/web-foundation-probe)
        add_subdirectory(tools/web-math-probe)
        add_subdirectory(tools/web-localization-probe)
        add_subdirectory(tools/web-fluid-probe)
        add_subdirectory(tools/web-collision-probe)
        add_subdirectory(tools/web-weather-probe)
        add_subdirectory(tools/web-voxel-probe)
        add_subdirectory(tools/web-catch2)
        add_subdirectory(tools/web-render-variables-probe)
        add_subdirectory(tools/web-region-probe)
        if(LUDUS_BUILD_WEB_EDGE_PARITY)
            add_subdirectory(tools/web-edge-parity-probe)
        endif()
        if(LUDUS_BUILD_WEB_REFERENCE_PARITY)
            add_subdirectory(tools/web-reference-parity-probe)
        endif()
        add_subdirectory(tools/web-observability-probe)
    endif()
    if(LUDUS_BUILD_SMOKE_APP)
        add_subdirectory(apps/smoke)
    endif()
else()
    add_subdirectory(modules/platform)
    add_subdirectory(modules/graphics/rhi)
    add_subdirectory(modules/runtime/world_data_publication)
    add_subdirectory(modules/graphics/renderer)
    # Cooked first-person playable World decoder; needs Renderer description types.
    add_subdirectory(modules/gameplay/playable_world)
    add_subdirectory(modules/graphics/terrain)
    add_subdirectory(modules/runtime/shader_development)
    add_subdirectory(modules/graphics/text)
    add_subdirectory(modules/graphics/ui_render)
    add_subdirectory(modules/graphics/sprites)
    add_subdirectory(modules/graphics/ui_text)

    # Built-in Qt-free World provider that GameHost loads for prepared-World Play (ADR 0028).
    add_subdirectory(apps/world_provider)
    # Qt-free static GameHost runtime library and loader (project-live-reload
    # design section 2). Native-only: it uses dlopen and the Platform/RHI
    # session. The editor never links it; a project-owned host executable does.
    add_subdirectory(modules/runtime/game_host)
    if(LUDUS_BUILD_TESTS AND NOT WIN32)
        add_subdirectory(tests/sdk_consumer/game_frame)
    endif()

    # SQ1 sequence capture runner and its raster producer; the CLI compiles renderer shaders.
    add_subdirectory(modules/runtime/sequence_capture)
    if(LUDUS_SLANG_COMPILER AND NOT WIN32)
        add_subdirectory(tools/sequence-capture)
    endif()

    # Startup-only development diagnostic integration (depends on Base; Base does
    # not depend on it). Provides InitializeDiagnosticSession and the Python helper.
    # Its report transport uses POSIX sockets, so Windows builds it only on request
    # (for example through the smoke apps) and the installed runtime SDK omits it.
    if(WIN32)
        add_subdirectory(tools/diagnostics EXCLUDE_FROM_ALL)
    else()
        add_subdirectory(tools/diagnostics)
    endif()

    if(LUDUS_BUILD_SMOKE_APP)
        add_subdirectory(apps/smoke)
        add_subdirectory(apps/content_pack)
        add_subdirectory(apps/audio_content_demo)
        add_subdirectory(apps/input_demo)
    endif()

    # Reference GameHost executable (project-live-reload). Built alongside the
    # smoke apps; it links Ludus::GameHost and no Qt. Windows hosts it too (D6c).
    add_subdirectory(apps/game_host)
    if(LUDUS_BUILD_SMOKE_APP OR LUDUS_BUILD_TESTS)
        add_subdirectory(apps/link_session)
    endif()

    if(LUDUS_BUILD_TESTS)
        enable_testing()
    endif()

    if(NOT WIN32)
        add_subdirectory(tests)
    elseif(LUDUS_BUILD_TESTS)
        add_subdirectory(tests/fixtures/curves_surfaces)
        if(LUDUS_ENABLE_ASAN)
            add_subdirectory(tests/quality)
        endif()
    endif()
endif()

add_subdirectory(apps/cooked_scene)
add_subdirectory(apps/first_person_player)
add_subdirectory(apps/device_player)

# Skeletal animation A5 (#1181): the playable character, also installed as a standalone SDK sample.
if(NOT EMSCRIPTEN AND NOT LUDUS_MOBILE_HOST AND
        (LUDUS_BUILD_EDITOR OR LUDUS_BUILD_TESTS OR (LUDUS_SLANG_COMPILER AND LUDUS_BUILD_SMOKE_APP)))
    add_subdirectory(examples/character-demo)
endif()
if(NOT EMSCRIPTEN AND NOT LUDUS_MOBILE_HOST)
    set(character_demo_install "${CMAKE_INSTALL_DATADIR}/Ludus/examples/character-demo")
    install(FILES examples/character-demo/CMakeLists.txt examples/character-demo/CMakePresets.json
        examples/character-demo/profile_skinning.py
        DESTINATION "${character_demo_install}")
    install(DIRECTORY examples/character-demo/src examples/character-demo/shaders
        DESTINATION "${character_demo_install}")
    # Only the documents the demo cooks; the character's hair, face and surface sources stay in the engine.
    foreach(character_document IN ITEMS LICENSE.txt family.json mesh.json body.json targets.json rig.json rig-skin.json
            builds/neutral.json builds/short.json builds/tall.json motions/idle.json motions/walk.json motions/run.json
            motions/carry.json motions/aim.json motions/reach.json)
        cmake_path(GET character_document PARENT_PATH character_document_directory)
        install(FILES "tests/scenes/characters/neutral-human/${character_document}"
            DESTINATION "${character_demo_install}/assets/neutral-human/${character_document_directory}")
    endforeach()
    unset(character_demo_install)
endif()

if(LUDUS_BUILD_EDITOR OR LUDUS_BUILD_TESTS OR (EMSCRIPTEN AND LUDUS_BUILD_WEB_PROBES))
    add_subdirectory(apps/editor/document_core)
endif()

# Editor-OFF builds never discover Qt; browser and native shells share widgets.
if(LUDUS_BUILD_EDITOR)
    add_subdirectory(apps/editor)
endif()

if(LUDUS_BUILD_SHADER_PROBE)
    add_subdirectory(tools/shader-probe)
endif()

if(LUDUS_BUILD_LUAU_PROBE)
    add_subdirectory(tools/luau-probe)
endif()

if(LUDUS_BUILD_ICU_PROBE)
    add_subdirectory(tools/icu-probe)
endif()

if(LUDUS_BUILD_SCRIPT_INTERACTION OR LUDUS_BUILD_SCRIPT_SESSION OR LUDUS_BUILD_VISUAL_SEQUENCE OR LUDUS_BUILD_BEHAVIOR OR LUDUS_BUILD_RENDER_SCRIPTS)
    add_subdirectory(modules/runtime/scripting)
endif()
if(LUDUS_BUILD_RENDER_SCRIPTS OR (LUDUS_BUILD_BEHAVIOR AND NOT CMAKE_CROSSCOMPILING))
    enable_testing()
    add_subdirectory(modules/runtime/render_scripts)
endif()
if(LUDUS_BUILD_BEHAVIOR_ACCEPTANCE AND NOT LUDUS_BUILD_BEHAVIOR)
    message(FATAL_ERROR "Behavior acceptance requires LUDUS_BUILD_BEHAVIOR=ON")
endif()
if(NOT LUDUS_BUILD_BEHAVIOR)
    configure_file(cmake/LudusBehaviorPrune.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/LudusBehaviorPrune.cmake" @ONLY)
    install(SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/LudusBehaviorPrune.cmake")
endif()
if(LUDUS_BUILD_BEHAVIOR)
    add_subdirectory(modules/runtime/behavior)
    if(LUDUS_BUILD_BEHAVIOR_ACCEPTANCE)
        add_subdirectory(tools/script-provider)
    endif()
endif()
if(LUDUS_BUILD_WEB_SAMPLES)
    if(NOT EMSCRIPTEN OR NOT LUDUS_BUILD_BEHAVIOR)
        message(FATAL_ERROR "Web sample players require Emscripten and LUDUS_BUILD_BEHAVIOR=ON")
    endif()
    add_subdirectory(apps/web_samples)
endif()
if(EMSCRIPTEN AND LUDUS_BUILD_WEB_PROBES)
    add_subdirectory(tests/sdk_consumer/game_frame EXCLUDE_FROM_ALL)
endif()
if(LUDUS_BUILD_SCRIPT_INTERACTION OR LUDUS_BUILD_SCRIPT_SESSION OR LUDUS_BUILD_VISUAL_SEQUENCE)
    add_subdirectory(tools/script-interaction)
endif()
if(LUDUS_BUILD_SCRIPT_SESSION OR LUDUS_BUILD_VISUAL_SEQUENCE)
    add_subdirectory(tools/script-session)
endif()
if(LUDUS_BUILD_VISUAL_SEQUENCE)
    add_subdirectory(tools/visual-sequence)
endif()

install(
    EXPORT LudusTargets
    NAMESPACE ${LUDUS_ENGINE_EXPORT_NAMESPACE}
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${LUDUS_ENGINE_PACKAGE_NAME}"
)


if(WIN32)
    install(FILES "${PROJECT_SOURCE_DIR}/cmake/sdk/THIRD_PARTY_NOTICES.md" DESTINATION . RENAME NOTICE.txt)
    configure_file(cmake/LudusWindowsSdk.cmake.in "${PROJECT_BINARY_DIR}/cmake/LudusWindowsSdk.cmake" @ONLY)
    install(FILES "${PROJECT_BINARY_DIR}/cmake/LudusWindowsSdk.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${LUDUS_ENGINE_PACKAGE_NAME}")
    ludus_install_d3d12_agility("${CMAKE_INSTALL_LIBDIR}/cmake/${LUDUS_ENGINE_PACKAGE_NAME}")
endif()

configure_package_config_file(
    "${PROJECT_SOURCE_DIR}/cmake/LudusConfig.cmake.in"
    "${PROJECT_BINARY_DIR}/cmake/LudusConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${LUDUS_ENGINE_PACKAGE_NAME}"
)

write_basic_package_version_file(
    "${PROJECT_BINARY_DIR}/cmake/LudusConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

# --- Redistributable dependency inventory (P02/P03/P11) ----------------------
# Public exported components (one per installed Ludus:: module target).
foreach(_component
    FoundationBase FoundationMemory FoundationHash FoundationIdentity FoundationStrings FoundationContainers FoundationThreading FoundationFilesystem FoundationParsing FoundationParsingJson FoundationMath FoundationGeometry FoundationTime FoundationLogging ShaderCompilerClient ShaderLanguage
    FoundationProfiling FoundationThreadingProfiling FoundationReflection FoundationSerialization FoundationConfig FoundationConfigJson RuntimeConfiguration GamePropertyBinding NetworkCore NetworkReplication Input Audio Content ContentIdentity WorldRestore ProceduralCore ProceduralSpatial ProceduralEnvironment ProceduralBiome ProceduralClimate ProceduralAmbience ProceduralArchitecture ProceduralCharacter GarmentFormat ProceduralGarment PhysicsGarment ProceduralStorage SceneFormat GeometryFormat GeometryContent RenderGraphFormat RenderGraphCpu PhysicalCameraSource SceneSource SequenceFormat StringDictionaryFormat StringDictionary StringDictionaryWriter SpriteFormat SpriteAtlas SpriteAtlasWriter FoliageFormat FoliagePages TerrainFormat ContentTerrain GameplayTerrain GameplayPhysics WorldBudget WorldCellFormat WorldCells WeatherFormat ContentWeather GameplayWeather ContentAmbience GameplayAmbience GameplayWildlife VoxelFormat ContentVoxel AudioContent Resources GameplayWorld GameplayCamera GameplayTraversal GameplaySequencer Animation AnimationFormat AnimationCook GameApi RenderVariables RenderCallbacks RenderScriptStaging WorldData PhysicsFluid PhysicsCollision PhysicsRigid GameplayCameraPhysics Ui UiAuthoring Localization LocalizationContent PlanFormat RegionTiles)
    ludus_sdk_register_component(${_component})
    ludus_sdk_register_feature(${_component})
endforeach()
ludus_sdk_register_component(FoliageCook)
ludus_sdk_register_feature(FoliageCook)
# Audio configuration and the engine schema catalog (configuration C4), kept
# apart from the shared list above.
foreach(_component AudioConfiguration RuntimeConfigurationSchemas)
    ludus_sdk_register_component(${_component})
    ludus_sdk_register_feature(${_component})
endforeach()
if(LUDUS_BUILD_BEHAVIOR)
    ludus_sdk_register_component(Behavior)
    ludus_sdk_register_feature(Behavior)
    ludus_sdk_register_dependency(Luau "1eca9fda3e4753a1592000f6cfdf659aaa778b7d-reviewed-loader-v1" "MIT" bundled)
endif()
if(LUDUS_BUILD_UNICODE)
    # Opt-in pinned ICU4C closure behind Ludus::Unicode (docs/modules/foundation/unicode.md).
    ludus_sdk_register_component(Unicode)
    ludus_sdk_register_feature(Unicode)
    ludus_sdk_register_dependency(ICU4C "78.3" "Unicode-3.0" bundled)
endif()
if(NOT EMSCRIPTEN)
    foreach(_component Midi Platform PlatformEntropy PlatformPacing GraphicsRhi WorldDataPublication WorldPreparation WorldBoundaries GraphicsRenderer GameplayPlayableWorld GraphicsTerrain GraphicsText GraphicsSprites UiRender UiText)
        ludus_sdk_register_component(${_component})
        ludus_sdk_register_feature(${_component})
    endforeach()
    # Shader file delivery is native (Linux, macOS and Windows since D6c); the
    # manifest must list only exported components.
    if(TARGET Ludus::ShaderDevelopment)
        ludus_sdk_register_component(ShaderDevelopment)
        ludus_sdk_register_feature(ShaderDevelopment)
    endif()
else()
    foreach(_component Platform PlatformEntropy PlatformPacing GraphicsRhi WorldDataPublication WorldPreparation WorldBoundaries GraphicsRenderer GameplayPlayableWorld GraphicsTerrain GraphicsText GraphicsSprites UiRender UiText)
        ludus_sdk_register_component(${_component})
        ludus_sdk_register_feature(${_component})
    endforeach()
endif()

if(TARGET Ludus::Text)
    ludus_sdk_register_component(Text)
    ludus_sdk_register_feature(Text)
    # Native FreeType comes from conan.lock; the browser build pins its own archive.
    set(_ludus_freetype_version "2.15.0")
    if(EMSCRIPTEN)
        file(READ "${PROJECT_SOURCE_DIR}/config/web_toolchain.json" _ludus_web_toolchain)
        string(JSON _ludus_freetype_version GET "${_ludus_web_toolchain}" font_sources freetype version)
    endif()
    ludus_sdk_register_dependency(freetype "${_ludus_freetype_version}" "FTL-or-GPLv2" bundled)
    ludus_sdk_register_dependency(harfbuzz "14.5.1" "MIT-modern" bundled)
endif()

if(TARGET Ludus::EnvironmentPack)
    ludus_sdk_register_component(EnvironmentPack)
    ludus_sdk_register_feature(EnvironmentPack)
endif()
if(TARGET Ludus::SceneCook)
    ludus_sdk_register_component(SceneCook)
    ludus_sdk_register_feature(SceneCook)
endif()

if(TARGET Ludus::GameHost)
    ludus_sdk_register_component(GameHost)
    ludus_sdk_register_feature(GameHost)
endif()

if(TARGET Ludus::RuntimeSequenceCapture)
    ludus_sdk_register_component(RuntimeSequenceCapture)
    ludus_sdk_register_feature(RuntimeSequenceCapture)
endif()

if(LUDUS_BUILD_SHADER_WORKER)
    # Windows links the compiler library statically into the worker and its tests; only the
    # worker executable and its Slang/DXC runtime install there (D6c).
    if(NOT WIN32)
        ludus_sdk_register_component(ShaderCompiler)
        ludus_sdk_register_feature(ShaderCompiler)
    endif()
    ludus_sdk_register_dependency(Slang "2026.1.2" "Apache-2.0-WITH-LLVM-exception" bundled)
    if(WIN32)
        # dxcompiler.dll is NCSA and MIT; dxil.dll ships under Microsoft's DXC license terms.
        ludus_sdk_register_dependency(DirectXShaderCompiler "1.9.2609" "NCSA AND MIT AND LicenseRef-Microsoft-DXIL" bundled)
    endif()
endif()

# Redistributable static link-closure dependencies. These are the libraries the
# FINAL consumer links even when it only names one Ludus:: target (PRIVATE link
# deps of a static library are still part of the consumer's link line). Audited
# from conanfile.py + the module CMakeLists (GraphicsRhi->volk, Text->
# FreeType/HarfBuzz, assertion/concurrency paths->Threads).
if(NOT APPLE AND NOT WIN32)
    ludus_sdk_register_dependency(volk "1.4.357.0" "MIT" bundled)
    if(NOT EMSCRIPTEN)
        set(vma_pin_path "${PROJECT_SOURCE_DIR}/config/vulkan_memory_allocator.json")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vma_pin_path}")
        file(READ "${vma_pin_path}" vma_sdk_pin)
        string(JSON vma_sdk_version GET "${vma_sdk_pin}" version)
        string(JSON vma_sdk_license GET "${vma_sdk_pin}" license)
        ludus_sdk_register_dependency(VulkanMemoryAllocator "${vma_sdk_version}" "${vma_sdk_license}" bundled)
    endif()
endif()
ludus_sdk_register_dependency(yyjson "0.10.0" "MIT" bundled)
ludus_sdk_register_dependency(miniaudio "0.11.26" "MIT-0" bundled)
ludus_sdk_register_dependency(stb_image "2.30" "MIT-or-Unlicense" bundled)
ludus_sdk_register_dependency(MikkTSpace "3e895b49d05ea07e4c2133156cfa94369e19e409" "Zlib" bundled)
ludus_sdk_register_dependency(xxHash "0.8.3" "BSD-2-Clause" bundled)
# Header-only ACL 2.1.0 and its RTM 2.2.0 compile into Ludus::Animation (decoder) and
# Ludus::AnimationCook (compressor); see third_party/acl/SOURCE-LOCK.json.
ludus_sdk_register_dependency(ACL "2.1.0" "MIT" bundled)
ludus_sdk_register_dependency(RTM "2.2.0" "MIT" bundled)
ludus_sdk_register_dependency(Threads     "system"    "system"             system)

# System prerequisites that cannot reasonably be bundled.
if(WIN32)
    ludus_sdk_register_system_prerequisite("x64 Microsoft STL and dynamic CRT matching the SDK configuration")
    ludus_sdk_register_system_prerequisite("Windows SDK for Win32 and Direct3D 12 system libraries")
    ludus_sdk_register_system_prerequisite("Pinned Slang and DXC for offline DXIL compilation")
elseif(APPLE)
    ludus_sdk_register_system_prerequisite("macOS libc / libc++ runtime matching the recorded cxx_runtime_abi")
else()
    ludus_sdk_register_system_prerequisite("libc / libstdc++ runtime matching the recorded cxx_runtime_abi")
endif()
if(NOT EMSCRIPTEN AND NOT WIN32)
    if(NOT APPLE)
        ludus_sdk_register_system_prerequisite("Vulkan loader (libvulkan.so.1) and a Vulkan-capable GPU/driver for RHI runtime")
    endif()
    ludus_sdk_register_system_prerequisite("POSIX threads (pthread)")
    if(LUDUS_PLATFORM_ENABLE_WAYLAND)
        ludus_sdk_register_system_prerequisite("Wayland client development package (wayland-client) for the Wayland Platform backend")
    endif()
    ludus_sdk_register_system_prerequisite("Host shader compiler (pinned Slang) and spirv-val for ludus_compile_shader at build time")
endif()

include(InstallSdkMetadata)

# Redistributable dependency notices (P02). Bundle the third-party license
# notices alongside the engine LICENSE so a relocated SDK carries its obligations.
install(
    FILES "${PROJECT_SOURCE_DIR}/cmake/sdk/THIRD_PARTY_NOTICES.md"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/${LUDUS_ENGINE_PACKAGE_NAME}/licenses"
)

# Package-local dependency CMake metadata directory. When a build exports the
# bundled dependency configs (volk/freetype/harfbuzz), they are staged under this
# directory so LudusConfig.cmake resolves them without the producer Conan cache.
# The directory is created at install time; the release packaging step populates
# it with the actual dependency *.cmake + static libraries (see
# docs/development/project-sdk-workflow.md). Create it unconditionally so a
# relocated consumer finds a stable, documented search root.
install(
    DIRECTORY
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${LUDUS_ENGINE_PACKAGE_NAME}/dependencies"
)

install(FILES cmake/LudusDependencies.cmake cmake/LudusShaders.cmake cmake/LudusRendererShaders.cmake cmake/LudusRenderGraph.cmake cmake/LudusRenderCallbacks.cmake cmake/LudusWindowsDistribution.cmake DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus")
if(CMAKE_CROSSCOMPILING AND LUDUS_LUSLC)
    # A cross SDK's consumers lower LUSL shaders, including the built-in renderer recipes, on the
    # build machine. Install the host luslc this tree lowered them with as bin/luslc, with the host
    # it runs on, so a consumer on that kind of host needs no LUDUS_LUSLC (cmake/LudusShaders.cmake).
    install(PROGRAMS "${LUDUS_LUSLC}" DESTINATION "${CMAKE_INSTALL_BINDIR}" RENAME luslc)
    file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/LudusHostLuslc.cmake"
        CONTENT "set(LUDUS_SDK_LUSLC_HOST \"@CMAKE_HOST_SYSTEM_NAME@-@CMAKE_HOST_SYSTEM_PROCESSOR@\")\n" @ONLY)
    install(FILES "${PROJECT_BINARY_DIR}/LudusHostLuslc.cmake" DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus")
endif()
install(FILES cmake/render_graph/build.py DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/render_graph")
install(FILES scripts/export-light-transformer DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/render_graph" RENAME export-light-transformer.py)
install(FILES scripts/python/ludus_tools/__init__.py scripts/python/ludus_tools/errors.py
    scripts/python/ludus_tools/light_transformer.py scripts/python/ludus_tools/light_transformer_encoder.py
    scripts/python/ludus_tools/buildlock.py scripts/python/ludus_tools/render_graph.py
    scripts/python/ludus_tools/render_graph_bindings.py
    scripts/python/ludus_tools/render_graph_endpoints.py
    scripts/python/ludus_tools/render_graph_scripts.py
    scripts/python/ludus_tools/render_variables.py
    scripts/python/ludus_tools/render_variable_header.py
    scripts/python/ludus_tools/render_callbacks.py
    scripts/python/ludus_tools/world_data_producer.py
    scripts/python/ludus_tools/render_graph_strip.py
    scripts/python/ludus_tools/render_graph_language.py
    scripts/python/ludus_tools/render_graph_layout.py
    scripts/python/ludus_tools/render_graph_upscale.py scripts/python/ludus_tools/render_graph_sizes.py
    scripts/python/ludus_tools/render_graph_quality.py
    scripts/python/ludus_tools/render_graph_diagnostics.py
    scripts/python/ludus_tools/render_graph_build.py scripts/python/ludus_tools/render_graph_build_inventory.py
    scripts/python/ludus_tools/render_graph_cpu.py scripts/python/ludus_tools/render_graph_cpu_run.py
    scripts/python/ludus_tools/render_graph_stage_cache.py
    scripts/python/ludus_tools/render_graph_sampled_resources.py
    scripts/python/ludus_tools/render_graph_execution.py
    scripts/python/ludus_tools/render_graph_executors.py scripts/python/ludus_tools/render_graph_controls.py
    scripts/python/ludus_tools/render_graph_pipeline.py scripts/python/ludus_tools/render_graph_options.py scripts/python/ludus_tools/render_graph_ray.py
    scripts/python/ludus_tools/render_graph_ray_invocation.py scripts/python/ludus_tools/render_graph_query_slots.py scripts/python/ludus_tools/render_graph_query_catalog.py
    scripts/python/ludus_tools/render_graph_provider_library.py scripts/python/ludus_tools/render_graph_operation_choices.py
    scripts/python/ludus_tools/render_graph_collections.py
    scripts/python/ludus_tools/render_graph_operations.py scripts/python/ludus_tools/render_graph_operation_plan.py
    scripts/python/ludus_tools/render_graph_metal_ray.py
    scripts/python/ludus_tools/render_graph_compute.py
    scripts/python/ludus_tools/render_graph_forward.py scripts/python/ludus_tools/render_graph_domains.py
    scripts/python/ludus_tools/render_graph_buffers.py scripts/python/ludus_tools/render_graph_scene.py
    scripts/python/ludus_tools/render_graph_settings.py scripts/python/ludus_tools/render_graph_templates.py
    scripts/python/ludus_tools/render_graph_template_update.py
    scripts/python/ludus_tools/slang_format.py
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/render_graph/ludus_tools")
install(FILES tools/cpu_graph/CMakeLists.txt tools/cpu_graph/main.cpp
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/render_graph/cpu_host")
foreach(template_directory IN ITEMS default forward_lit restir_di visibility_buffer visibility_secondary_rays hybrid_shadows
        hybrid_reflections hybrid_indirect_diffuse tiled_vbuffer_nee compute_ray_tracing simple_compute_ray_tracing mixed_geometry
        virtual_detector
        veach_guibas_mis line_sampling ris_projected_solid_angle
        salesin_jarosz_lines polygonal_light_sampling slice_sampling_luminaire rough_pair_slice steinberg_plt
        steinberg_physical_optics wave_tracing restir_gi rao_blackwell_mh guided_restir_fg_plus conditional_restir one_more_vertex_nee light_transformer)
    install(DIRECTORY "modules/graphics/renderer/render_graphs/${template_directory}/"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/render_graph/templates/${template_directory}")
endforeach()
# Gameplay project helper + host/shipping main templates (project-live-reload).
if(TARGET Ludus::GameHost)
    install(FILES
        cmake/LudusGame.cmake
        cmake/LudusGameShippingMain.cpp
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus")
    install(FILES apps/game_host/main.cpp
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus" RENAME LudusGameHostMain.cpp)
endif()
install(FILES modules/graphics/rhi/shaders/metal_ray_pipeline_layout.h modules/graphics/renderer/shaders/native_metal_ray.slang modules/graphics/rhi/shaders/raster_bindings.slang modules/graphics/rhi/shaders/runtime_bindings.slang modules/graphics/rhi/shaders/ray_query.slang cmake/shaders/compile_ray.py cmake/shaders/compile_shader.py cmake/shaders/lower_lusl.py cmake/shaders/compile_raster.py cmake/shaders/compile_graph_stage.py cmake/shaders/compile_metal_ray.py cmake/shaders/native_worker.py cmake/shaders/cook_texture.py cmake/shaders/cpu_kernel_prelude.h config/shader_toolchain.json config/spirv_cross_toolchain.json DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/shaders")

install(FILES third_party/xxhash/LICENSE DESTINATION "${CMAKE_INSTALL_DATADIR}/${LUDUS_ENGINE_PACKAGE_NAME}/licenses" RENAME xxhash-LICENSE)

install(FILES cmake/LudusReflection.cmake DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus")
install(FILES tools/reflection/generate.py DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus/reflection")

install(FILES third_party/vma/LICENSE.txt DESTINATION "${CMAKE_INSTALL_DATADIR}/${LUDUS_ENGINE_PACKAGE_NAME}/licenses" RENAME VMA-LICENSE)
