# Ludus::GameHost — Qt-free static runtime library (design section 2).
#
# Owns engine lifecycles, the game window, the RHI session and ONE play session.
# Loads a project's native gameplay module (dlopen) or dispatches to a statically
# linked implementation. The editor never links this; a project-owned host
# executable and the static shipping executable both reuse this library's
# entry/lifecycle logic. No Qt dependency anywhere in its closure.

add_library(ludus_runtime_game_host STATIC)
add_library(Ludus::GameHost ALIAS ludus_runtime_game_host)

set_target_properties(ludus_runtime_game_host PROPERTIES
    OUTPUT_NAME ludus_runtime_game_host
    EXPORT_NAME GameHost
)

# Generate the host/module ABI identity header from ACTUAL build inputs. The
# string both host and module stamp and the host compares exactly before Create.
# LUDUS_GAME_ABI_MAJOR and LUDUS_GAME_ABI_MINOR come from the root CMakeLists.txt.
if(NOT DEFINED LUDUS_TARGET_TRIPLE OR LUDUS_TARGET_TRIPLE STREQUAL "")
    set(LUDUS_TARGET_TRIPLE "${CMAKE_CXX_COMPILER_TARGET}")
endif()
if(LUDUS_TARGET_TRIPLE STREQUAL "")
    set(LUDUS_TARGET_TRIPLE "${CMAKE_SYSTEM_PROCESSOR}-${CMAKE_SYSTEM_NAME}")
endif()
set(LUDUS_COMPILER_ID "${CMAKE_CXX_COMPILER_ID}")
set(LUDUS_COMPILER_VERSION "${CMAKE_CXX_COMPILER_VERSION}")

set(LUDUS_GAME_HOST_GENERATED_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/include")
configure_file(
    "${PROJECT_SOURCE_DIR}/cmake/game_host_identity.hpp.in"
    "${LUDUS_GAME_HOST_GENERATED_INCLUDE_DIR}/ludus/runtime/game_host/game_host_identity.hpp"
    @ONLY
    NEWLINE_STYLE UNIX
)

target_sources(ludus_runtime_game_host
    PRIVATE
        src/host.cpp
        src/static_session.cpp
        src/entry.cpp
        src/frame_presenter.cpp
        src/presenter_lifecycle.cpp
        src/internal/frame_presenter.h
        src/render_frame_pool.cpp
        src/internal/render_frame_pool.h
        src/host_services.cpp
        src/identity.cpp
        src/protocol.cpp
        src/protocol_codec.cpp
        src/internal/host_services.h
        src/internal/identity.h
        src/internal/protocol_codec.h
    PUBLIC
        FILE_SET public_headers
        TYPE HEADERS
        BASE_DIRS include
        FILES
            include/ludus/runtime/game_host/host.h
            include/ludus/runtime/game_host/protocol.h
)

# Dynamic modules load and reload on every native host. Only the supervisor transport is
# platform-specific: a Unix socket descriptor, or an inherited Winsock socket (D6c).
target_sources(ludus_runtime_game_host PRIVATE
    src/control_replies.cpp src/internal/control_replies.h
    src/host_session.cpp src/host_commands.cpp src/property_exchange.cpp src/module_loader.cpp src/timing_telemetry.cpp
    src/internal/control_channel.h src/internal/host_session.h src/internal/module_loader.h
    src/internal/timing_telemetry.h
    src/reload_transaction.cpp src/internal/reload_transaction.h)
# Hosted World presentation (ADR 0028): prepared content, Renderer admission and Engine Raster drawing.
target_sources(ludus_runtime_game_host PRIVATE
    src/prepared_world.cpp src/internal/prepared_world.h
    src/frame_admission.cpp src/internal/frame_admission.h
    src/world_raster.cpp src/internal/world_raster.h
    src/world_presentation.cpp src/internal/world_presentation.h
    src/hosted_frame_tracker.cpp src/internal/hosted_frame_tracker.h)
# The first path draws through macOS Metal Engine Raster, with the same graph and compositor programs the
# first-person player compiles. Other builds report RenderingUnavailable for a windowed World session.
if(APPLE AND NOT EMSCRIPTEN AND LUDUS_BUILD_SHADER_WORKER)
    target_compile_definitions(ludus_runtime_game_host PRIVATE LUDUS_GAME_HOST_WORLD_RASTER=1)
    ludus_compile_renderer_shaders(TARGET ludus_runtime_game_host SHADERS renderer_flat renderer_composite)
    get_property(game_host_graph GLOBAL PROPERTY LUDUS_DEFAULT_RENDER_GRAPH_DIR)
    ludus_compile_render_graph(TARGET ludus_runtime_game_host NAME host_world_raster
        MANIFEST "${game_host_graph}/main.lushader.json")
endif()
if(WIN32)
    ludus_configure_win32_target(ludus_runtime_game_host)
    target_sources(ludus_runtime_game_host PRIVATE src/control_channel_windows.cpp)
    target_link_libraries(ludus_runtime_game_host PRIVATE ws2_32)
else()
    target_sources(ludus_runtime_game_host PRIVATE src/control_channel_posix.cpp)
endif()

set(game_host_private_includes src "$<TARGET_PROPERTY:Ludus::RuntimeLifecycle,INTERFACE_INCLUDE_DIRECTORIES>"
    "${PROJECT_SOURCE_DIR}/modules/runtime/game_api/src")
# Modules whose headers the private session, presenter and World headers name. Tests that include those
# headers link them for their include paths.
set(game_host_private_libraries
    Ludus::GraphicsRenderer Ludus::GameplayPlayableWorld Ludus::Resources Ludus::RenderGraphFormat Ludus::SceneFormat)
target_include_directories(ludus_runtime_game_host
    PRIVATE
        ${game_host_private_includes}
        "${LUDUS_GAME_HOST_GENERATED_INCLUDE_DIR}"
)

target_link_libraries(ludus_runtime_game_host
    PUBLIC
        Ludus::FoundationBase
        Ludus::GameApi
    PRIVATE
        "$<BUILD_INTERFACE:Ludus::RuntimeLifecycle>"
        Ludus::FoundationLogging
        Ludus::FoundationFilesystem
        Ludus::FoundationConfigJson
        Ludus::RuntimeConfiguration
        Ludus::FoundationContainers
        Ludus::FoundationStrings
        Ludus::FoundationTime
        Ludus::FoundationMath
        Ludus::Input
        Ludus::Platform
        Ludus::PlatformPacing
        Ludus::GraphicsRhi
        Ludus::GraphicsRenderer
        Ludus::GameplayPlayableWorld
        Ludus::Resources
        Ludus::RenderGraphFormat
        Ludus::SceneFormat
        ${CMAKE_DL_LIBS}
)

ludus_apply_project_defaults(ludus_runtime_game_host)

install(TARGETS ludus_runtime_game_host
    EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_static_game_host_tests tests/static_session_tests.cpp)
    target_link_libraries(ludus_static_game_host_tests PRIVATE Ludus::GameHost Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_static_game_host_tests)
    ludus_enable_test_exceptions(ludus_static_game_host_tests)
    add_test(NAME ludus_static_game_host_tests COMMAND ludus_static_game_host_tests)
    set_tests_properties(ludus_static_game_host_tests PROPERTIES LABELS "unit;game-host" TIMEOUT 30)
endif()

# L0 two-generation feasibility: build two tiny gameplay fixture modules (A and
# B) as MODULE libraries, plus a module that exports no entry and one with a
# wrong identity, then prove concurrent load, hidden symbols, correct code
# dispatch, and rejection of missing/incompatible modules. Windows builds them
# as DLLs (D6c); the socketpair session and process journeys stay Linux/macOS.
if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    find_package(Threads REQUIRED)
    # Fixture images keep full symbols in every policy profile: -g on ELF/Mach-O; on
    # Windows, debug records in the objects and a linked PDB beside each DLL.
    function(_ludus_game_fixture_symbols target)
        if(MSVC)
            set_target_properties(${target} PROPERTIES MSVC_DEBUG_INFORMATION_FORMAT Embedded)
            target_link_options(${target} PRIVATE /DEBUG)
        else()
            target_compile_options(${target} PRIVATE -g)
        endif()
        if(WIN32)
            ludus_configure_win32_target(${target})
        endif()
    endfunction()

    # Fixture module A and B share one source but differ by a compile define, so
    # each has its own code and the test can prove A and B run their own copy.
    foreach(variant A B C D H W BLegacy BNext BRejected)
        add_library(ludus_game_fixture_${variant} MODULE tests/fixture_module.cpp)
        target_link_libraries(ludus_game_fixture_${variant} PRIVATE Ludus::GameApi Threads::Threads)
        target_compile_definitions(ludus_game_fixture_${variant} PRIVATE
            LUDUS_FIXTURE_VARIANT=${variant}
            LUDUS_FIXTURE_IDENTITY="${LUDUS_GAME_COMPATIBILITY_IDENTITY}")
        ludus_apply_project_defaults(ludus_game_fixture_${variant})
        # Publication acceptance verifies embedded symbols in every policy
        # profile, including optimized Release. Keep the full acceptance there;
        # these test-only images retain symbols without changing optimization.
        _ludus_game_fixture_symbols(ludus_game_fixture_${variant})
        set_target_properties(ludus_game_fixture_${variant} PROPERTIES
            PREFIX "" OUTPUT_NAME "game_fixture_${variant}"
            C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    endforeach()

    # A module whose identity is deliberately wrong (rejected before Create).
    add_library(ludus_game_fixture_badid MODULE tests/fixture_module.cpp)
    target_link_libraries(ludus_game_fixture_badid PRIVATE Ludus::GameApi Threads::Threads)
    target_compile_definitions(ludus_game_fixture_badid PRIVATE
        LUDUS_FIXTURE_VARIANT=A
        LUDUS_FIXTURE_IDENTITY="wrong-sdk-identity-should-be-rejected")
    ludus_apply_project_defaults(ludus_game_fixture_badid)
    _ludus_game_fixture_symbols(ludus_game_fixture_badid)
    set_target_properties(ludus_game_fixture_badid PROPERTIES
        PREFIX "" OUTPUT_NAME "game_fixture_badid"
        C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

    # A module that exports no entry symbol (EntryMissing).
    add_library(ludus_game_fixture_noentry MODULE tests/fixture_noentry.cpp)
    ludus_apply_project_defaults(ludus_game_fixture_noentry)
    _ludus_game_fixture_symbols(ludus_game_fixture_noentry)
    set_target_properties(ludus_game_fixture_noentry PROPERTIES
        PREFIX "" OUTPUT_NAME "game_fixture_noentry"
        C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

    add_executable(ludus_game_host_loader_tests tests/loader_tests.cpp)
    target_include_directories(ludus_game_host_loader_tests PRIVATE src "${LUDUS_GAME_HOST_GENERATED_INCLUDE_DIR}")
    target_link_libraries(ludus_game_host_loader_tests PRIVATE
        Ludus::GameHost Ludus::GameApi Ludus::FoundationLogging Catch2::Catch2WithMain ${CMAKE_DL_LIBS})
    ludus_apply_project_defaults(ludus_game_host_loader_tests)
    ludus_enable_test_exceptions(ludus_game_host_loader_tests)
    if(WIN32)
        ludus_configure_win32_target(ludus_game_host_loader_tests)
    endif()
    add_dependencies(ludus_game_host_loader_tests
        ludus_game_fixture_A ludus_game_fixture_B ludus_game_fixture_badid ludus_game_fixture_noentry)
    target_compile_definitions(ludus_game_host_loader_tests PRIVATE
        LUDUS_FIXTURE_A_PATH="$<TARGET_FILE:ludus_game_fixture_A>"
        LUDUS_FIXTURE_B_PATH="$<TARGET_FILE:ludus_game_fixture_B>"
        LUDUS_FIXTURE_BADID_PATH="$<TARGET_FILE:ludus_game_fixture_badid>"
        LUDUS_FIXTURE_NOENTRY_PATH="$<TARGET_FILE:ludus_game_fixture_noentry>")
    add_test(NAME ludus_game_host_loader_tests COMMAND ludus_game_host_loader_tests)
    set_tests_properties(ludus_game_host_loader_tests PROPERTIES TIMEOUT 120 LABELS "unit;runtime;loader")

    add_executable(ludus_game_host_protocol_tests tests/protocol_tests.cpp)
    target_include_directories(ludus_game_host_protocol_tests PRIVATE src)
    target_link_libraries(ludus_game_host_protocol_tests PRIVATE
        Ludus::GameHost Ludus::FoundationContainers Ludus::FoundationLogging Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_game_host_protocol_tests)
    ludus_enable_test_exceptions(ludus_game_host_protocol_tests)
    add_test(NAME ludus_game_host_protocol_tests COMMAND ludus_game_host_protocol_tests)
    set_tests_properties(ludus_game_host_protocol_tests PROPERTIES TIMEOUT 60 LABELS "unit;runtime;protocol")

    add_executable(ludus_game_host_timing_tests tests/timing_tests.cpp)
    target_include_directories(ludus_game_host_timing_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/support")
    target_include_directories(ludus_game_host_timing_tests PRIVATE src)
    target_link_libraries(ludus_game_host_timing_tests PRIVATE
        Ludus::GameHost Ludus::FoundationContainers Ludus::FoundationTime Ludus::PlatformPacing Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_game_host_timing_tests)
    ludus_enable_test_exceptions(ludus_game_host_timing_tests)
    add_test(NAME ludus_game_host_timing_tests COMMAND ludus_game_host_timing_tests)
    set_tests_properties(ludus_game_host_timing_tests PROPERTIES TIMEOUT 60 LABELS "unit;runtime;timing")

    add_executable(ludus_game_host_session_tests
        tests/session_tests.cpp
        tests/hosted_timing_replay_tests.cpp
        tests/paused_script_step_tests.cpp
        tests/frame_presenter_tests.cpp
        tests/hosted_frame_tracker_tests.cpp
        tests/render_frame_pool_tests.cpp)
    target_include_directories(ludus_game_host_session_tests PRIVATE ${game_host_private_includes} "${LUDUS_GAME_HOST_GENERATED_INCLUDE_DIR}")
    target_link_libraries(ludus_game_host_session_tests PRIVATE ${game_host_private_libraries})
    target_link_libraries(ludus_game_host_session_tests PRIVATE Ludus::FoundationThreading
        Ludus::GameHost Ludus::GameApi Ludus::FoundationContainers Ludus::FoundationLogging Ludus::FoundationStrings
        Ludus::FoundationTime
        Ludus::Platform Ludus::PlatformPacing Ludus::Input Ludus::GraphicsRhi Catch2::Catch2WithMain Threads::Threads
        ${CMAKE_DL_LIBS})
    ludus_apply_project_defaults(ludus_game_host_session_tests)
    ludus_enable_test_exceptions(ludus_game_host_session_tests)
    if(WIN32)
        # Windows sessions speak over a loopback stream pair, as a Python supervisor's is.
        ludus_configure_win32_target(ludus_game_host_session_tests)
        target_link_libraries(ludus_game_host_session_tests PRIVATE ws2_32)
    endif()
    add_dependencies(ludus_game_host_session_tests
        ludus_game_fixture_A ludus_game_fixture_B ludus_game_fixture_badid
        ludus_game_fixture_W ludus_game_fixture_BLegacy ludus_game_fixture_BNext ludus_game_fixture_BRejected)
    target_compile_definitions(ludus_game_host_session_tests PRIVATE
        LUDUS_FIXTURE_A_PATH="$<TARGET_FILE:ludus_game_fixture_A>"
        LUDUS_FIXTURE_B_PATH="$<TARGET_FILE:ludus_game_fixture_B>"
        LUDUS_FIXTURE_WORKER_PATH="$<TARGET_FILE:ludus_game_fixture_W>"
        LUDUS_FIXTURE_LEGACY_PATH="$<TARGET_FILE:ludus_game_fixture_BLegacy>"
        LUDUS_FIXTURE_NEXT_PATH="$<TARGET_FILE:ludus_game_fixture_BNext>"
        LUDUS_FIXTURE_REJECTED_PATH="$<TARGET_FILE:ludus_game_fixture_BRejected>"
        LUDUS_FIXTURE_BADID_PATH="$<TARGET_FILE:ludus_game_fixture_badid>")
    target_include_directories(ludus_game_host_session_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/support")
    add_test(NAME ludus_game_host_session_tests COMMAND ludus_game_host_session_tests)
    set_tests_properties(ludus_game_host_session_tests PROPERTIES TIMEOUT 120 LABELS "unit;runtime;session;reload")

    # Hosted World presentation: prepared-World catalog, Renderer admission, the built-in provider and Engine
    # Raster drawing. The fixture Worlds come from the first-person player's cooked floor-and-wall builder.
    if(TARGET ludus_world_provider)
        ludus_require_python("Hosted World presentation fixtures")
        set(game_host_world_fixture "${CMAKE_CURRENT_BINARY_DIR}/world_fixture")
        add_custom_command(
            OUTPUT "${game_host_world_fixture}/world.luplay" "${game_host_world_fixture}/world-b.luplay"
                "${game_host_world_fixture}/world-path.luplay" "${game_host_world_fixture}/world.provider.json"
                "${game_host_world_fixture}/world-b.provider.json"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/make_world_fixture.py"
                "${game_host_world_fixture}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/make_world_fixture.py"
                "${PROJECT_SOURCE_DIR}/apps/first_person_player/tests/native_fixture.py"
            COMMENT "Writing the hosted World presentation fixtures"
            VERBATIM)
        add_custom_target(ludus_game_host_world_fixture DEPENDS "${game_host_world_fixture}/world.luplay")
        add_executable(ludus_game_host_world_tests
            tests/world_presentation_tests.cpp
            tests/script_suspension_tests.cpp)
        target_include_directories(ludus_game_host_world_tests PRIVATE
            ${game_host_private_includes} "${LUDUS_GAME_HOST_GENERATED_INCLUDE_DIR}")
        target_link_libraries(ludus_game_host_world_tests PRIVATE
            Ludus::GameHost Ludus::GameApi ${game_host_private_libraries} Ludus::GraphicsRhi
            Ludus::FoundationContainers Ludus::FoundationFilesystem Ludus::FoundationLogging Ludus::FoundationThreading
            Ludus::FoundationTime Ludus::Platform Ludus::PlatformPacing Ludus::Input Catch2::Catch2WithMain
            Threads::Threads ${CMAKE_DL_LIBS})
        ludus_apply_project_defaults(ludus_game_host_world_tests)
        ludus_enable_test_exceptions(ludus_game_host_world_tests)
        add_dependencies(ludus_game_host_world_tests ludus_world_provider ludus_game_host_world_fixture)
        target_compile_definitions(ludus_game_host_world_tests PRIVATE
            LUDUS_WORLD_PROVIDER_PATH="$<TARGET_FILE:ludus_world_provider>"
            LUDUS_WORLD_FIXTURE_DIRECTORY="${game_host_world_fixture}")
        add_test(NAME ludus_game_host_world_tests COMMAND ludus_game_host_world_tests)
        set_tests_properties(ludus_game_host_world_tests PROPERTIES TIMEOUT 300 LABELS "unit;runtime;session;renderer")
        # Jobs that build an explicit target list and then select tests by the session label (macOS ASan and
        # UBSan) name ludus_game_host_session_tests; building it builds every session-labelled executable.
        add_dependencies(ludus_game_host_session_tests ludus_game_host_world_tests)

        # ADR 0028 supervised Play traces: the game host process presents a reloadable World module
        # into a hosted window the test consumes like the Editor viewport. A draws white light (A),
        # each B variant lights blue and fails its first extraction one way.
        # ludus_game_host_app is added after this module (apps/game_host), so it is named only by
        # generator expression and dependency.
        if(APPLE)
            foreach(variant A B_OverBound B_Unresolved B_Rejected)
                if(variant STREQUAL "A")
                    set(trace_marker 0)
                    set(trace_fault 0)
                elseif(variant STREQUAL "B_OverBound")
                    set(trace_marker 1)
                    set(trace_fault 1)
                elseif(variant STREQUAL "B_Unresolved")
                    set(trace_marker 1)
                    set(trace_fault 2)
                else()
                    set(trace_marker 1)
                    set(trace_fault 3)
                endif()
                add_library(ludus_game_world_trace_${variant} MODULE tests/world_trace_fixture.cpp)
                target_link_libraries(ludus_game_world_trace_${variant} PRIVATE
                    Ludus::GameApi Ludus::FoundationMath Ludus::GameplayPlayableWorld)
                target_compile_definitions(ludus_game_world_trace_${variant} PRIVATE
                    LUDUS_WORLD_TRACE_IDENTITY="${LUDUS_GAME_COMPATIBILITY_IDENTITY}"
                    LUDUS_WORLD_TRACE_MARKER=${trace_marker}
                    LUDUS_WORLD_TRACE_FAULT=${trace_fault})
                ludus_apply_project_defaults(ludus_game_world_trace_${variant})
                _ludus_game_fixture_symbols(ludus_game_world_trace_${variant})
                set_target_properties(ludus_game_world_trace_${variant} PROPERTIES
                    PREFIX "" OUTPUT_NAME "game_world_trace_${variant}"
                    C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
            endforeach()
            add_executable(ludus_game_host_world_trace_tests tests/world_trace_tests.mm)
            target_include_directories(ludus_game_host_world_trace_tests PRIVATE
                ${game_host_private_includes} "${LUDUS_GAME_HOST_GENERATED_INCLUDE_DIR}"
                "${PROJECT_SOURCE_DIR}/tests/support")
            target_link_libraries(ludus_game_host_world_trace_tests PRIVATE
                Ludus::GameHost ${game_host_private_libraries} Ludus::GraphicsRhi Ludus::Platform
                Ludus::FoundationContainers Ludus::FoundationStrings Ludus::FoundationTime Catch2::Catch2WithMain
                "-framework Metal" "-framework Foundation")
            ludus_apply_project_defaults(ludus_game_host_world_trace_tests)
            ludus_configure_cocoa_target(ludus_game_host_world_trace_tests)
            ludus_enable_test_exceptions(ludus_game_host_world_trace_tests)
            add_dependencies(ludus_game_host_world_trace_tests ludus_game_host_app ludus_game_host_world_fixture
                ludus_game_world_trace_A ludus_game_world_trace_B_OverBound ludus_game_world_trace_B_Unresolved
                ludus_game_world_trace_B_Rejected)
            target_compile_definitions(ludus_game_host_world_trace_tests PRIVATE
                LUDUS_GAME_HOST_PATH="$<TARGET_FILE:ludus_game_host_app>"
                LUDUS_WORLD_TRACE_B_REJECTED_PATH="$<TARGET_FILE:ludus_game_world_trace_B_Rejected>"
                LUDUS_WORLD_TRACE_A_PATH="$<TARGET_FILE:ludus_game_world_trace_A>"
                LUDUS_WORLD_TRACE_B_OVER_BOUND_PATH="$<TARGET_FILE:ludus_game_world_trace_B_OverBound>"
                LUDUS_WORLD_TRACE_B_UNRESOLVED_PATH="$<TARGET_FILE:ludus_game_world_trace_B_Unresolved>"
                LUDUS_WORLD_FIXTURE_DIRECTORY="${game_host_world_fixture}")
            add_test(NAME ludus_game_host_world_trace_tests COMMAND ludus_game_host_world_trace_tests)
            set_tests_properties(ludus_game_host_world_trace_tests PROPERTIES
                TIMEOUT 300 RUN_SERIAL TRUE LABELS "runtime;session;reload;renderer;gpu;macos")
            add_dependencies(ludus_game_host_session_tests ludus_game_host_world_trace_tests)
        endif()
    endif()

    add_executable(ludus_game_host_reload_tests tests/reload_tests.cpp)
    target_include_directories(ludus_game_host_reload_tests PRIVATE ${game_host_private_includes} "${LUDUS_GAME_HOST_GENERATED_INCLUDE_DIR}")
    target_link_libraries(ludus_game_host_reload_tests PRIVATE ${game_host_private_libraries})
    target_link_libraries(ludus_game_host_reload_tests PRIVATE
        Ludus::GameHost Ludus::GameApi Ludus::FoundationContainers Ludus::FoundationLogging Ludus::FoundationStrings
        Ludus::FoundationTime
        Ludus::PlatformPacing Catch2::Catch2WithMain ${CMAKE_DL_LIBS})
    ludus_apply_project_defaults(ludus_game_host_reload_tests)
    ludus_enable_test_exceptions(ludus_game_host_reload_tests)
    if(WIN32)
        ludus_configure_win32_target(ludus_game_host_reload_tests)
    endif()
    add_dependencies(ludus_game_host_reload_tests ludus_game_fixture_A ludus_game_fixture_B)
    target_compile_definitions(ludus_game_host_reload_tests PRIVATE
        LUDUS_FIXTURE_A_PATH="$<TARGET_FILE:ludus_game_fixture_A>"
        LUDUS_FIXTURE_B_PATH="$<TARGET_FILE:ludus_game_fixture_B>")
    add_test(NAME ludus_game_host_reload_tests COMMAND ludus_game_host_reload_tests)
    # Reload latency evidence (LUDUS_RELOAD_METRICS) must not include parallel CTest load.
    set_tests_properties(ludus_game_host_reload_tests PROPERTIES TIMEOUT 180 LABELS "unit;runtime;reload;stress"
        RUN_SERIAL TRUE)

    # Debug-only native source stepping acceptance. Release/ASan run all
    # runtime regressions; this journey requires usable Debug source/locals.
    find_program(LUDUS_GDB NAMES gdb)
    find_package(Python3 3.10 COMPONENTS Interpreter)
    if(NOT Python3_Interpreter_FOUND)
        message(FATAL_ERROR "Native play-supervisor acceptance requires Python 3.10+")
    endif()
    if(WIN32)
        # A real host process over an inherited loopback control socket (D6c).
        add_test(NAME ludus_game_host_windows_supervisor
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/windows_supervisor_acceptance.py"
                --host "$<TARGET_FILE:ludus_game_host_app>"
                --a "$<TARGET_FILE:ludus_game_fixture_A>" --b "$<TARGET_FILE:ludus_game_fixture_B>"
                --incompatible "$<TARGET_FILE:ludus_game_fixture_badid>")
        set_tests_properties(ludus_game_host_windows_supervisor PROPERTIES
            TIMEOUT 120 LABELS "runtime;session;supervisor;reload")
    endif()
    if(MSVC)
        # The live-play symbol check accepts a DLL only with the PDB its CodeView GUID/age names.
        add_test(NAME ludus_game_host_windows_symbols
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/windows_symbols_acceptance.py"
                --a "$<TARGET_FILE:ludus_game_fixture_A>" --a-pdb "$<TARGET_PDB_FILE:ludus_game_fixture_A>"
                --b "$<TARGET_FILE:ludus_game_fixture_B>" --b-pdb "$<TARGET_PDB_FILE:ludus_game_fixture_B>")
        set_tests_properties(ludus_game_host_windows_symbols PROPERTIES
            TIMEOUT 60 LABELS "runtime;reload;symbols")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE)
        add_test(NAME ludus_game_host_configuration_acceptance
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/configuration_acceptance.py"
                "$<TARGET_FILE:ludus_game_host_app>" "$<TARGET_FILE:ludus_game_fixture_A>")
        set_tests_properties(ludus_game_host_configuration_acceptance PROPERTIES
            TIMEOUT 60 LABELS "runtime;configuration;acceptance")
        add_test(NAME ludus_game_host_supervisor_acceptance
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/python/test_play_host_acceptance.py"
                --root "${PROJECT_SOURCE_DIR}"
                --host "$<TARGET_FILE:ludus_game_host_app>"
                --a "$<TARGET_FILE:ludus_game_fixture_A>"
                --b "$<TARGET_FILE:ludus_game_fixture_B>"
                --crash "$<TARGET_FILE:ludus_game_fixture_C>"
                --hang "$<TARGET_FILE:ludus_game_fixture_H>"
                --destructor-crash "$<TARGET_FILE:ludus_game_fixture_D>")
        set_tests_properties(ludus_game_host_supervisor_acceptance PROPERTIES
            TIMEOUT 120 LABELS "runtime;session;supervisor;reload")
        if(APPLE)
            get_filename_component(_ludus_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
            get_filename_component(_ludus_compiler_bin "${_ludus_compiler_real}" DIRECTORY)
            find_program(LUDUS_DSYMUTIL NAMES dsymutil HINTS "${_ludus_compiler_bin}" NO_DEFAULT_PATH REQUIRED)
            # Both journeys publish native generations through test_play_host_acceptance.publish_native.
            set_tests_properties(ludus_game_host_supervisor_acceptance ludus_game_host_configuration_acceptance
                PROPERTIES ENVIRONMENT "LUDUS_DSYMUTIL=${LUDUS_DSYMUTIL}")
        endif()
    endif() # Native process supervisor/configuration journeys
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE MATCHES "^(Debug|RelWithDebInfo)$"
       AND NOT LUDUS_ENABLE_ASAN AND NOT LUDUS_ENABLE_UBSAN AND NOT LUDUS_ENABLE_TSAN)
        string(REGEX MATCH "^[0-9]+" native_dap_llvm_major "${CMAKE_CXX_COMPILER_VERSION}")
        find_program(LUDUS_LLDB_DAP NAMES "lldb-dap-${native_dap_llvm_major}")
        if(LUDUS_LLDB_DAP)
            add_test(NAME ludus_game_host_native_dap
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_dap_acceptance.py"
                    --adapter "${LUDUS_LLDB_DAP}" --host "$<TARGET_FILE:ludus_game_host_app>"
                    --module "$<TARGET_FILE:ludus_game_fixture_A>"
                    --source "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixture_module.cpp")
            set_tests_properties(ludus_game_host_native_dap PROPERTIES TIMEOUT 60 LABELS "runtime;debugger;lldb-dap")
        endif()
    endif()
    set(_ludus_debugger_eligible OFF)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "Debug"
       AND NOT LUDUS_ENABLE_ASAN AND NOT LUDUS_ENABLE_UBSAN AND NOT LUDUS_ENABLE_TSAN)
        set(_ludus_debugger_eligible ON)
    endif()
    if(_ludus_debugger_eligible)
        if(NOT LUDUS_GDB OR NOT Python3_Interpreter_FOUND)
            message(FATAL_ERROR "Debug gameplay acceptance requires GDB and Python 3.10+; install these tools")
        endif()
        # Single-process same-session reload journey harness the debugger steps.
        add_executable(ludus_game_host_debugger_journey tests/debugger_journey.cpp)
        target_include_directories(ludus_game_host_debugger_journey PRIVATE ${game_host_private_includes} "${LUDUS_GAME_HOST_GENERATED_INCLUDE_DIR}")
        target_link_libraries(ludus_game_host_debugger_journey PRIVATE ${game_host_private_libraries})
        target_link_libraries(ludus_game_host_debugger_journey PRIVATE
            Ludus::GameHost Ludus::GameApi Ludus::FoundationLogging Ludus::FoundationContainers Ludus::FoundationStrings
            Ludus::FoundationTime
            Ludus::PlatformPacing ${CMAKE_DL_LIBS})
        ludus_apply_project_defaults(ludus_game_host_debugger_journey)
        add_dependencies(ludus_game_host_debugger_journey ludus_game_fixture_A ludus_game_fixture_B)

        if(LUDUS_GDB)
            add_test(NAME ludus_game_host_debugger_acceptance
                COMMAND Python3::Interpreter
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/gdb_acceptance.py"
                    "${LUDUS_GDB}"
                    "$<TARGET_FILE:ludus_game_host_debugger_journey>"
                    "$<TARGET_FILE:ludus_game_fixture_A>"
                    "$<TARGET_FILE:ludus_game_fixture_B>")
        endif()
        if(LUDUS_GDB)
            set_tests_properties(ludus_game_host_debugger_acceptance PROPERTIES
                TIMEOUT 180 LABELS "runtime;debugger;acceptance")
            add_test(NAME ludus_game_host_debugger_attach_acceptance
                COMMAND Python3::Interpreter
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/gdb_acceptance.py"
                    "${LUDUS_GDB}"
                    "$<TARGET_FILE:ludus_game_host_debugger_journey>"
                    "$<TARGET_FILE:ludus_game_fixture_A>"
                    "$<TARGET_FILE:ludus_game_fixture_B>" --attach)
            set_tests_properties(ludus_game_host_debugger_attach_acceptance PROPERTIES
                TIMEOUT 180 LABELS "runtime;debugger;acceptance")
        endif()
    endif()
endif()
