include("${CMAKE_CURRENT_LIST_DIR}/LudusDependencies.cmake")

option(LUDUS_SANITIZER_RUNTIME_PROBE
    "Fail configuration when a trivial sanitized program cannot start on this host" ON)

# A sanitizer runtime that cannot initialize does not fail tests: it can hang
# every test process indefinitely. Build and run a trivial program with the
# selected sanitizers once per compiler/flags/host identity, bounded by a
# timeout, so an incompatible runtime stops configuration with a diagnosis.
#
# Thanks to Andrew Haberlandt (Apple), "[sanitizer_common] [Darwin] Adopt
# _dyld_get_dyld_header", llvm/llvm-project PR #182943 (rdar://167854578),
# backported to LLVM 22.1.3. Before it, compiler-rt's get_dyld_hdr() called
# dyld_shared_cache_iterate_text() during runtime initialization; on macOS 26
# that call allocates and uses dispatch_once, re-entering the uninitialized
# runtime (ASan deadlocks on its init mutex; TSan dereferences a null thread
# state). See docs/development/building.md, "macOS sanitizer runtimes".
# https://github.com/llvm/llvm-project/pull/182943
function(ludus_probe_sanitizer_runtime sanitizer_flags)
    if(NOT LUDUS_SANITIZER_RUNTIME_PROBE OR CMAKE_CROSSCOMPILING)
        return()
    endif()

    get_filename_component(compiler "${CMAKE_CXX_COMPILER}" REALPATH)
    set(identity "${compiler};${CMAKE_CXX_COMPILER_VERSION};${sanitizer_flags};${CMAKE_HOST_SYSTEM_NAME};${CMAKE_HOST_SYSTEM_VERSION}")
    if(LUDUS_SANITIZER_RUNTIME_PROBE_PASSED STREQUAL identity)
        return()
    endif()

    set(directory "${CMAKE_BINARY_DIR}/CMakeFiles/LudusSanitizerRuntimeProbe")
    set(source "${directory}/probe.cpp")
    set(executable "${directory}/probe${CMAKE_EXECUTABLE_SUFFIX}")
    file(WRITE "${source}" "int main() { delete[] new char[16]; return 0; }\n")
    file(REMOVE "${executable}")
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        set(probe_compile_options /fsanitize=address)
        set(probe_link_options /INCREMENTAL:NO)
    else()
        set(probe_compile_options -fsanitize=${sanitizer_flags} -fno-omit-frame-pointer)
        set(probe_link_options -fsanitize=${sanitizer_flags})
    endif()
    try_compile(compiled SOURCES "${source}"
        COMPILE_DEFINITIONS ${probe_compile_options}
        LINK_OPTIONS ${probe_link_options}
        OUTPUT_VARIABLE build_output
        COPY_FILE "${executable}"
        NO_CACHE)
    if(NOT compiled)
        ludus_dependency_error("Sanitizer configuration" "a compiler that can link -fsanitize=${sanitizer_flags}"
            "Compiler '${compiler}' (${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}) could not build a trivial sanitized program:\n${build_output}"
            "Install the sanitizer runtime for this compiler, or select a non-sanitizer preset.")
    endif()

    # Ten seconds is orders of magnitude above a healthy runtime's startup
    # (milliseconds) and bounds a deadlocked one. CMake's own TIMEOUT does not
    # kill the child, so the bounded runner owns and kills its process group.
    set(probe_timeout_seconds 10)
    ludus_require_python("Sanitizer runtime probe")
    execute_process(COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/python/sanitizer_runtime_probe.py"
            --child "${executable}" --log "${directory}/probe.log" --timeout ${probe_timeout_seconds}
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE error)
    if(result STREQUAL "0")
        set(LUDUS_SANITIZER_RUNTIME_PROBE_PASSED "${identity}" CACHE INTERNAL
            "Compiler, sanitizers and host for which a sanitized program last started")
        return()
    endif()
    unset(LUDUS_SANITIZER_RUNTIME_PROBE_PASSED CACHE)

    set(cause "")
    if(CMAKE_HOST_APPLE AND CMAKE_HOST_SYSTEM_VERSION VERSION_GREATER_EQUAL 25
            AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 22.1.3)
        string(CONCAT cause
            "\nKnown cause: LLVM sanitizer runtimes before 22.1.3 hang (ASan) or crash (TSan) while "
            "initializing on macOS 26 and newer (Darwin ${CMAKE_HOST_SYSTEM_VERSION} here); fixed upstream "
            "by llvm/llvm-project PR #182943. Tests built with this runtime hang instead of failing.")
    endif()
    string(CONCAT detail
        "A trivial program built with -fsanitize=${sanitizer_flags} by '${compiler}' "
        "(${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}) did not start and exit cleanly:\n"
        "${output}${error}${cause}")
    string(CONCAT recovery
        "Validate sanitizers in CI or on an unaffected host; see docs/development/building.md, "
        "\"macOS sanitizer runtimes\".\n"
        "  Local onboarding can skip this preset: ./init.sh --validate --skip-sanitizers\n"
        "  Bypass this check only to investigate the runtime: -DLUDUS_SANITIZER_RUNTIME_PROBE=OFF")
    ludus_dependency_error("Sanitizer configuration" "a sanitizer runtime that starts on this host"
        "${detail}" "${recovery}")
endfunction()

# Upstream Clang ships no Android sanitizer runtimes. Link the NDK's instead: the
# pinned Clang's instrumentation and the NDK runtime share the sanitizer interface.
# A resource directory that holds only the NDK runtimes is passed at link time, so
# compilation keeps the pinned Clang's own headers. The device runner copies the
# shared runtime beside each test executable (docs/architecture/behavior-s6.md).
# Android arm64 uses HWASan: the NDK's ASan runtime raised SIGILL in its thread-start
# interceptor on Android 17 with pointer authentication, even with the NDK's Clang.
function(ludus_use_android_sanitizer_runtime target_name sanitizers)
    file(GLOB runtime_directories LIST_DIRECTORIES true
        "${ludus_ndk}/toolchains/llvm/prebuilt/*/lib/clang/*/lib/linux")
    list(LENGTH runtime_directories runtime_directory_count)
    if(NOT runtime_directory_count EQUAL 1)
        ludus_dependency_error("Android sanitizer configuration" "the NDK sanitizer runtimes"
            "Expected one runtime directory under '${ludus_ndk}/toolchains/llvm/prebuilt', found ${runtime_directory_count}."
            "Install the pinned NDK with ./init.sh --cli --android-only.")
    endif()
    if("hwaddress" IN_LIST sanitizers)
        set(runtime "${runtime_directories}/libclang_rt.hwasan-aarch64-android.so")
    elseif("address" IN_LIST sanitizers)
        set(runtime "${runtime_directories}/libclang_rt.asan-aarch64-android.so")
    else()
        set(runtime "${runtime_directories}/libclang_rt.ubsan_standalone-aarch64-android.so")
    endif()
    ludus_require_file("${runtime}" "Android sanitizer configuration"
        "Install the pinned NDK with ./init.sh --cli --android-only.")
    set(resource "${CMAKE_BINARY_DIR}/android-sanitizer-resource")
    file(MAKE_DIRECTORY "${resource}/lib")
    file(CREATE_LINK "${runtime_directories}" "${resource}/lib/linux" SYMBOLIC)
    target_link_options(${target_name} INTERFACE "-resource-dir=${resource}")
    set(runner "${CMAKE_CROSSCOMPILING_EMULATOR};--library;${runtime}")
    if("hwaddress" IN_LIST sanitizers)
        # Android 14+ routes the platform allocator through HWASan only when the
        # loader sees LD_HWASAN=1; without it heap pointers carry scudo's tag.
        list(APPEND runner --environment LD_HWASAN=1)
    endif()
    set(CMAKE_CROSSCOMPILING_EMULATOR "${runner}" PARENT_SCOPE)
endfunction()

# Upstream Clang ships no iOS sanitizer runtimes either. Link Xcode's iOS and
# Simulator runtimes through a link-time resource directory, as for Android.
# Xcode's ASan runtime exports only AppleClang's version-check symbol, so the
# pinned Clang omits that check; the instrumentation interface is otherwise the
# same. The Simulator loads the runtime through the driver's absolute rpath; the
# device runner embeds and signs it in each test app (behavior-s6.md).
function(ludus_use_apple_mobile_sanitizer_runtime target_name sanitizers)
    execute_process(COMMAND xcrun clang -print-resource-dir
        OUTPUT_VARIABLE xcode_resource OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE result)
    if(NOT result EQUAL 0 OR NOT IS_DIRECTORY "${xcode_resource}/lib/darwin")
        ludus_dependency_error("iOS sanitizer configuration" "Xcode's sanitizer runtimes"
            "xcrun clang -print-resource-dir did not name a runtime directory (${result})."
            "Install Xcode and select it with xcode-select.")
    endif()
    if(LUDUS_IOS_SDK STREQUAL "iphonesimulator")
        set(platform iossim)
    else()
        set(platform ios)
    endif()
    if("address" IN_LIST sanitizers)
        set(runtime "${xcode_resource}/lib/darwin/libclang_rt.asan_${platform}_dynamic.dylib")
        target_compile_options(${target_name} INTERFACE "SHELL:-mllvm -asan-guard-against-version-mismatch=0")
    else()
        set(runtime "${xcode_resource}/lib/darwin/libclang_rt.ubsan_${platform}_dynamic.dylib")
    endif()
    ludus_require_file("${runtime}" "iOS sanitizer configuration" "Install Xcode and select it with xcode-select.")
    set(resource "${CMAKE_BINARY_DIR}/apple-sanitizer-resource")
    file(MAKE_DIRECTORY "${resource}/lib")
    file(CREATE_LINK "${xcode_resource}/lib/darwin" "${resource}/lib/darwin" SYMBOLIC)
    target_link_options(${target_name} INTERFACE "-resource-dir=${resource}")
    if(platform STREQUAL "ios")
        set(CMAKE_CROSSCOMPILING_EMULATOR "${CMAKE_CROSSCOMPILING_EMULATOR};--library;${runtime}" PARENT_SCOPE)
    endif()
endfunction()

function(ludus_configure_project_sanitizers target_name)
    if(LUDUS_ENABLE_ASAN AND LUDUS_ENABLE_TSAN)
        message(FATAL_ERROR "LUDUS_ENABLE_ASAN and LUDUS_ENABLE_TSAN cannot be enabled together")
    endif()
    if(LUDUS_ENABLE_HWASAN AND (LUDUS_ENABLE_ASAN OR LUDUS_ENABLE_TSAN OR NOT ANDROID))
        message(FATAL_ERROR "LUDUS_ENABLE_HWASAN is the Android arm64 address sanitizer; "
            "it excludes LUDUS_ENABLE_ASAN and LUDUS_ENABLE_TSAN")
    endif()

    if(LUDUS_ENABLE_TSAN AND LUDUS_ENABLE_COVERAGE)
        message(FATAL_ERROR "LUDUS_ENABLE_TSAN and LUDUS_ENABLE_COVERAGE cannot be enabled together")
    endif()

    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        if(LUDUS_ENABLE_UBSAN OR LUDUS_ENABLE_TSAN)
            message(FATAL_ERROR "MSVC supports LUDUS_ENABLE_ASAN only. Use the native Clang profiles for UBSan and TSan.")
        endif()
        if(LUDUS_ENABLE_ASAN)
            ludus_probe_sanitizer_runtime("address")
            target_compile_definitions(${target_name} INTERFACE LUDUS_BUILD_SANITIZED=1)
            # Thanks to Microsoft, "AddressSanitizer known issues and limitations":
            # uninstrumented Catch2 has no STL container annotations. Match that
            # boundary while retaining heap/stack instrumentation in engine code.
            # https://learn.microsoft.com/cpp/sanitizers/asan-known-issues
            target_compile_definitions(${target_name} INTERFACE
                _DISABLE_VECTOR_ANNOTATION _DISABLE_STRING_ANNOTATION)
            target_compile_options(${target_name} INTERFACE /fsanitize=address)
            target_link_options(${target_name} INTERFACE /INCREMENTAL:NO)
        endif()
        return()
    endif()

    set(enabled_sanitizers "")

    if(LUDUS_ENABLE_ASAN)
        list(APPEND enabled_sanitizers "address")
    endif()

    if(LUDUS_ENABLE_HWASAN)
        list(APPEND enabled_sanitizers "hwaddress")
    endif()

    if(LUDUS_ENABLE_UBSAN)
        list(APPEND enabled_sanitizers "undefined")
        # Thanks to LLVM, Clang 23 "UndefinedBehaviorSanitizer", Usage: the
        # default recovers after most findings. A diagnostic must fail a test.
        # https://releases.llvm.org/23.1.0/tools/clang/docs/UndefinedBehaviorSanitizer.html
        target_compile_options(${target_name} INTERFACE -fno-sanitize-recover=undefined)
    endif()

    if(LUDUS_ENABLE_TSAN)
        list(APPEND enabled_sanitizers "thread")
    endif()

    if(enabled_sanitizers)
        if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            message(FATAL_ERROR "Sanitizer presets require Clang or GCC")
        endif()

        list(JOIN enabled_sanitizers "," sanitizer_flags)
        ludus_probe_sanitizer_runtime("${sanitizer_flags}")
        target_compile_definitions(${target_name} INTERFACE LUDUS_BUILD_SANITIZED=1)
        target_compile_options(${target_name} INTERFACE -fsanitize=${sanitizer_flags} -fno-omit-frame-pointer)
        target_link_options(${target_name} INTERFACE -fsanitize=${sanitizer_flags} -fno-omit-frame-pointer)
        if(ANDROID)
            ludus_use_android_sanitizer_runtime(${target_name} "${enabled_sanitizers}")
            set(CMAKE_CROSSCOMPILING_EMULATOR "${CMAKE_CROSSCOMPILING_EMULATOR}" PARENT_SCOPE)
        elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
            ludus_use_apple_mobile_sanitizer_runtime(${target_name} "${enabled_sanitizers}")
            set(CMAKE_CROSSCOMPILING_EMULATOR "${CMAKE_CROSSCOMPILING_EMULATOR}" PARENT_SCOPE)
        endif()
    endif()
endfunction()
