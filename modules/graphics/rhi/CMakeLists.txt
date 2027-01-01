if(NOT EMSCRIPTEN AND NOT APPLE AND NOT WIN32)
    find_package(volk CONFIG REQUIRED)
endif()

add_library(ludus_graphics_rhi STATIC)
add_library(Ludus::GraphicsRhi ALIAS ludus_graphics_rhi)

set_target_properties(ludus_graphics_rhi PROPERTIES
    OUTPUT_NAME ludus_graphics_rhi
    EXPORT_NAME GraphicsRhi
)

target_sources(ludus_graphics_rhi
    PRIVATE
        src/metal_encoder_diagnostics.cpp
        src/rhi.cpp
        src/adapter.cpp
        src/device.cpp
        src/presentation.cpp
        src/dxil_container.cpp
        src/shader_features.cpp
        src/frame_producer.cpp
        src/gpu_scope.cpp
        src/gpu_pass_timing_buffer.cpp
        src/graphics_capture.cpp
        src/profile.cpp
        src/raster.cpp
        src/compute_workload.cpp
        src/compute_cache.cpp
        src/hosted_consumer.cpp
        src/hosted_capture.cpp
        src/hosted_recorder.cpp
    PUBLIC
        FILE_SET public_headers
        TYPE HEADERS
        BASE_DIRS include
        FILES include/ludus/graphics/rhi/adapter.h include/ludus/graphics/rhi/compute_cache.hpp include/ludus/graphics/rhi/compute_workload.hpp include/ludus/graphics/rhi/frame_producer.h include/ludus/graphics/rhi/spatial_upscale.h include/ludus/graphics/rhi/native_compute.h include/ludus/graphics/rhi/gpu_scope.h include/ludus/graphics/rhi/graphics_capture.h include/ludus/graphics/rhi/native_interop.h include/ludus/graphics/rhi/hosted_capture.h include/ludus/graphics/rhi/hosted_recorder.h include/ludus/graphics/rhi/hosted_surface.h include/ludus/graphics/rhi/measurement.h include/ludus/graphics/rhi/ray.h include/ludus/graphics/rhi/profile.h include/ludus/graphics/rhi/compute.h include/ludus/graphics/rhi/graph.h include/ludus/graphics/rhi/lifetime.h include/ludus/graphics/rhi/pipeline_preparation.h include/ludus/graphics/rhi/rhi.h include/ludus/graphics/rhi/render.h include/ludus/graphics/rhi/device.h include/ludus/graphics/rhi/raster.h
)

target_link_libraries(ludus_graphics_rhi
    PRIVATE Ludus::FoundationMath Ludus::FoundationFilesystem
    PUBLIC
        Ludus::FoundationTime
        Ludus::FoundationBase
        Ludus::FoundationContainers
        # adapter.h stores bounded AdapterName text in the public catalog.
        Ludus::FoundationStrings
        Ludus::Platform
    PRIVATE
        Ludus::FoundationLogging
)
if(NOT EMSCRIPTEN)
    target_link_libraries(ludus_graphics_rhi PRIVATE Ludus::FoundationThreading)
endif()
# Browser and Direct3D 12 archives embed the unsupported ray backend's one compiled object.
if(EMSCRIPTEN OR WIN32)
    add_library(ludus_rhi_ray_unsupported OBJECT src/ray_unsupported.cpp)
    target_include_directories(ludus_rhi_ray_unsupported PRIVATE include)
    target_link_libraries(ludus_rhi_ray_unsupported PRIVATE Ludus::FoundationContainers Ludus::FoundationStrings Ludus::Platform)
    ludus_apply_project_defaults(ludus_rhi_ray_unsupported)
endif()
if(EMSCRIPTEN)
    # Browser Auto build: both web sub-backends plus the dispatcher are linked
    # into one artifact, each sub-backend in its own leaf namespace, and the
    # dispatcher provides backend:: with the WebGPU->WebGL 2 fallback policy.
    target_sources(ludus_graphics_rhi PRIVATE src/rhi_web.cpp src/rhi_webgpu.cpp src/rhi_webgl.cpp "$<TARGET_OBJECTS:ludus_rhi_ray_unsupported>" src/native_interop_unsupported.cpp src/hosted_consumer_unsupported.cpp src/queue_domains_unsupported.cpp)
    set_source_files_properties(src/rhi_webgpu.cpp PROPERTIES
        COMPILE_DEFINITIONS "LUDUS_RHI_WEBGPU_NAMESPACE=webgpu")
    set_source_files_properties(src/rhi_webgl.cpp PROPERTIES
        COMPILE_DEFINITIONS "LUDUS_RHI_WEBGL_NAMESPACE=webgl")
    target_compile_options(ludus_graphics_rhi PRIVATE "--use-port=emdawnwebgpu:cpp_bindings=false")
    # Propagate both browser backends' link requirements to installed consumers:
    # the emdawnwebgpu port (WebGPU) and the WebGL 2 / full GLES3 settings. An
    # Auto build therefore carries both browser paths.
    target_link_options(ludus_graphics_rhi INTERFACE
        "--use-port=emdawnwebgpu:cpp_bindings=false"
        "-sMAX_WEBGL_VERSION=2"
        "-sMIN_WEBGL_VERSION=2"
        "-sFULL_ES3=1")
elseif(APPLE)
    target_sources(ludus_graphics_rhi PRIVATE src/metal_recording.mm src/graphics_capture_metal.mm src/native_ray_metal.mm src/rhi_metal.mm src/hosted_metal.mm src/hosted_consumer_metal.mm)
    target_link_libraries(ludus_graphics_rhi PRIVATE
        "-framework Metal" "-framework QuartzCore" "-framework IOSurface" "-framework CoreFoundation")
    if(NOT LUDUS_IOS_SDK STREQUAL "iphonesimulator")
        target_sources(ludus_graphics_rhi PRIVATE src/spatial_upscale_metal.mm)
        target_link_libraries(ludus_graphics_rhi PRIVATE "-framework MetalFX")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        target_link_libraries(ludus_graphics_rhi PRIVATE "-framework AppKit")
    endif()
    ludus_configure_cocoa_target(ludus_graphics_rhi)
elseif(WIN32)
    # Direct3D 12 bring-up: device, swap chain, clear and present
    # (docs/architecture/windows-direct3d12.md). Unimplemented feature families
    # use the portable Unsupported implementations.
    target_sources(ludus_graphics_rhi PRIVATE src/rhi_d3d12.cpp src/compute_d3d12.cpp src/raster_d3d12.cpp src/raster_draw_d3d12.cpp src/transfer_d3d12.cpp src/measurement_d3d12.cpp src/debug_d3d12.cpp "$<TARGET_OBJECTS:ludus_rhi_ray_unsupported>"
        src/native_interop_d3d12.cpp src/hosted_d3d12.cpp src/hosted_consumer_d3d12.cpp src/queue_domains_unsupported.cpp)
    ludus_configure_win32_target(ludus_graphics_rhi)
    target_link_libraries(ludus_graphics_rhi PRIVATE d3d12 dxgi dxguid user32)
else()
    target_sources(ludus_graphics_rhi PRIVATE src/rhi_vulkan.cpp src/presentation_vulkan.cpp src/device_fault_vulkan.cpp src/surface_formats_vulkan.cpp src/window_surface_vulkan.cpp src/volk_impl.cpp src/vma.cpp src/hosted_vulkan.cpp src/hosted_consumer_vulkan.cpp src/queue_domains_unsupported.cpp)
    target_link_libraries(ludus_graphics_rhi PRIVATE volk::volk_headers ${CMAKE_DL_LIBS})
    file(READ "${PROJECT_SOURCE_DIR}/config/vulkan_memory_allocator.json" vma_pin)
    string(JSON vma_header_sha GET "${vma_pin}" sha256 "vk_mem_alloc.h")
    file(SHA256 "${PROJECT_SOURCE_DIR}/third_party/vma/vk_mem_alloc.h" vma_actual_sha)
    if(NOT vma_actual_sha STREQUAL vma_header_sha)
        message(FATAL_ERROR "Vendored Vulkan Memory Allocator differs from its reviewed pin")
    endif()
    string(JSON vma_license_sha GET "${vma_pin}" sha256 "LICENSE.txt")
    file(SHA256 "${PROJECT_SOURCE_DIR}/third_party/vma/LICENSE.txt" vma_license_actual)
    if(NOT vma_license_actual STREQUAL vma_license_sha)
        message(FATAL_ERROR "Vendored Vulkan Memory Allocator license differs from its reviewed pin")
    endif()
    target_include_directories(ludus_graphics_rhi SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/third_party/vma")
    target_compile_definitions(ludus_graphics_rhi PRIVATE
        VMA_STATIC_VULKAN_FUNCTIONS=0 VMA_DYNAMIC_VULKAN_FUNCTIONS=1 VMA_VULKAN_VERSION=1002000)
    target_compile_definitions(ludus_graphics_rhi PRIVATE VK_NO_PROTOTYPES)
    if(LUDUS_PLATFORM_ENABLE_WAYLAND)
        target_compile_definitions(ludus_graphics_rhi PRIVATE VK_USE_PLATFORM_WAYLAND_KHR)
    elseif(ANDROID)
        target_compile_definitions(ludus_graphics_rhi PRIVATE VK_USE_PLATFORM_ANDROID_KHR)
    endif()
endif()
# The Vulkan and Direct3D 12 backends look for an attached RenderDoc. Without one, captures are unavailable.
if(WIN32 OR ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(ludus_graphics_rhi PRIVATE src/graphics_capture_renderdoc.cpp)
    # Header-only application ABI, never a link dependency or installed SDK header.
    file(READ "${PROJECT_SOURCE_DIR}/config/renderdoc.json" renderdoc_pin)
    string(JSON renderdoc_header_sha GET "${renderdoc_pin}" sha256)
    file(SHA256 "${PROJECT_SOURCE_DIR}/third_party/renderdoc/renderdoc_app.h" renderdoc_actual_sha)
    if(NOT renderdoc_actual_sha STREQUAL renderdoc_header_sha)
        message(FATAL_ERROR "Vendored RenderDoc application API differs from its reviewed pin")
    endif()
    target_include_directories(ludus_graphics_rhi SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/third_party/renderdoc")
endif()
# The iOS Simulator SDK has no MetalFX.
if(NOT APPLE OR LUDUS_IOS_SDK STREQUAL "iphonesimulator")
    target_sources(ludus_graphics_rhi PRIVATE src/spatial_upscale_unsupported.cpp)
endif()
option(LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS "Record native GPU fault diagnostics in Debug and Development" ON)
if(LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS AND NOT EMSCRIPTEN AND NOT WIN32)
    target_compile_definitions(ludus_graphics_rhi PRIVATE LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS)
endif()
ludus_apply_project_defaults(ludus_graphics_rhi)

# Vulkan structs intentionally use partial designated initializers; omitted output
# fields are zero-initialized. Keep this exception private to the RHI target.
set_target_properties(ludus_graphics_rhi PROPERTIES LUDUS_ALLOW_PARTIAL_INITIALIZERS ON)

install(TARGETS ludus_graphics_rhi
    EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

if(LUDUS_BUILD_TESTS AND NOT APPLE AND NOT WIN32)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_graphics_rhi_tests
        tests/rhi_tests.cpp
        tests/vulkan_adapter_driver_tests.cpp
        tests/buffer_access_vulkan_tests.cpp
        tests/buffer_range_vulkan_tests.cpp
        tests/surface_formats_vulkan_tests.cpp
        tests/window_surface_vulkan_tests.cpp
        tests/presentation_vulkan_tests.cpp
        tests/depth_barrier_vulkan_tests.cpp)
    target_include_directories(ludus_graphics_rhi_tests PRIVATE src)
    if(LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS)
        target_compile_definitions(ludus_graphics_rhi_tests PRIVATE LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS)
    endif()
    target_link_libraries(ludus_graphics_rhi_tests PRIVATE
        Ludus::GraphicsRhi Ludus::FoundationLogging ludus_test_files volk::volk_headers Catch2::Catch2WithMain)
    if(LUDUS_PLATFORM_ENABLE_WAYLAND)
        target_compile_definitions(ludus_graphics_rhi_tests PRIVATE VK_USE_PLATFORM_WAYLAND_KHR)
    endif()
    ludus_apply_project_defaults(ludus_graphics_rhi_tests)
    ludus_enable_test_exceptions(ludus_graphics_rhi_tests)
    add_test(NAME ludus_graphics_rhi_tests COMMAND ludus_graphics_rhi_tests "~[driver-records]~[dual-driver-selection]")
    set_tests_properties(ludus_graphics_rhi_tests PROPERTIES TIMEOUT 60)
    add_test(NAME ludus_rhi_vulkan_driver_records COMMAND ludus_graphics_rhi_tests "[driver-records]" --success)
    # A skip must be identified by its message. Catch2 also returns 4 for four failed assertions.
    set_tests_properties(ludus_rhi_vulkan_driver_records PROPERTIES
        LABELS "rhi;gpu;linux" TIMEOUT 60
        SKIP_REGULAR_EXPRESSION "No Vulkan adapter (on this host|meets the backend baseline)")
    add_test(NAME ludus_rhi_vulkan_dual_driver_selection COMMAND ludus_graphics_rhi_tests "[dual-driver-selection]")
    set_tests_properties(ludus_rhi_vulkan_dual_driver_selection PROPERTIES
        LABELS "rhi;gpu;linux" TIMEOUT 60
        SKIP_REGULAR_EXPRESSION [=[\[capability-unavailable:dual-driver-selection\]]=])
endif()

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    # Storage failure injection is private to test-enabled builds, as renderer
    # readback is. Share the instrumented registry instead of recompiling the RHI.
    set_source_files_properties(src/profile.cpp PROPERTIES COMPILE_DEFINITIONS LUDUS_RHI_TEST_STORAGE=1)
    # The reference ray backend defaults to the unsupported profile; R16a/R17a cases opt in.
    add_library(ludus_rhi_reference_backend OBJECT tests/reference_raster.cpp tests/reference_ray.cpp)
    target_include_directories(ludus_rhi_reference_backend PRIVATE src)
    target_link_libraries(ludus_rhi_reference_backend PRIVATE Ludus::GraphicsRhi)
    target_compile_options(ludus_rhi_reference_backend PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>)
    ludus_apply_project_defaults(ludus_rhi_reference_backend)
    # The renderer and World Data publication tests drive the reference backend through this device.
    add_library(ludus_rhi_reference_device OBJECT tests/reference_device.cpp)
    target_include_directories(ludus_rhi_reference_device PRIVATE src)
    target_link_libraries(ludus_rhi_reference_device PRIVATE Ludus::GraphicsRhi)
    ludus_apply_project_defaults(ludus_rhi_reference_device)
    add_executable(ludus_rhi_lifecycle_tests
        tests/lifecycle_tests.cpp
        tests/gpu_scope_tests.cpp
        tests/metal_encoder_diagnostics_tests.cpp
        tests/graphics_capture_tests.cpp
        tests/device_tests.cpp
        tests/frame_producer_tests.cpp
        tests/profile_tests.cpp
        tests/raster_tests.cpp
        tests/binding_tests.cpp
        tests/native_interop_tests.cpp
        tests/compute_tests.cpp
        tests/compute_workload_tests.cpp
        tests/raster_storage_tests.cpp
        tests/indirect_tests.cpp
        tests/ray_graph_tests.cpp
        tests/ray_update_tests.cpp
        tests/hosted_ring_tests.cpp
        tests/hosted_adapter_tests.cpp
        tests/dxil_container_tests.cpp
        tests/queue_domain_tests.cpp
    )
    if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_include_directories(ludus_rhi_lifecycle_tests SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/third_party/renderdoc")
    endif()
    target_compile_definitions(ludus_rhi_lifecycle_tests PRIVATE LUDUS_RHI_TEST_STORAGE=1)
    target_include_directories(ludus_rhi_lifecycle_tests PRIVATE src)
    target_link_libraries(ludus_rhi_lifecycle_tests PRIVATE ludus_rhi_reference_backend
        Ludus::GraphicsRhi Ludus::FoundationFilesystem Ludus::FoundationMath Ludus::FoundationStrings
        Ludus::FoundationTime ludus_test_files Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_rhi_lifecycle_tests)
    ludus_enable_test_exceptions(ludus_rhi_lifecycle_tests)
    add_test(NAME ludus_rhi_lifecycle_tests COMMAND ludus_rhi_lifecycle_tests)
    set_tests_properties(ludus_rhi_lifecycle_tests PROPERTIES LABELS "unit;rhi;build-contract")
endif()

# LUSL L5d wave 1 (issue 1735): the fullscreen diagnostic in LUSL and its retained Slang original
# (config/lusl_migration.json). The parity test draws both on one device in the same run and
# requires identical pixels.
function(ludus_add_rhi_diagnostic_shaders target)
    set(diagnostic "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/diagnostic")
    ludus_compile_shader(TARGET ${target} NAME diagnostic
        SOURCE "${diagnostic}.lusl" VERTEX VertexMain FRAGMENT FragmentMain)
    ludus_compile_shader(TARGET ${target} NAME diagnostic_slang
        SOURCE "${diagnostic}.slang" VERTEX VertexMain FRAGMENT FragmentMain)
    target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/tests/lusl_diagnostic_parity_tests.cpp")
endfunction()

if(LUDUS_BUILD_TESTS AND NOT APPLE AND NOT WIN32 AND LUDUS_SLANG_COMPILER AND LUDUS_SPIRV_VALIDATOR)
    target_compile_definitions(ludus_graphics_rhi PRIVATE LUDUS_RHI_TEST_READBACK=1)
    add_executable(ludus_rhi_render_tests tests/render_tests.cpp)
    target_include_directories(ludus_rhi_render_tests PRIVATE src)
    target_link_libraries(ludus_rhi_render_tests PRIVATE Ludus::FoundationThreading Ludus::FoundationTime Ludus::GraphicsRhi Ludus::FoundationLogging Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_rhi_render_tests)
    ludus_enable_test_exceptions(ludus_rhi_render_tests)
    ludus_add_rhi_diagnostic_shaders(ludus_rhi_render_tests)
    add_test(NAME ludus_rhi_render_pixels COMMAND ludus_rhi_render_tests)
    set_tests_properties(ludus_rhi_render_pixels PROPERTIES LABELS "rhi;gpu" TIMEOUT 60)
endif()

if(LUDUS_BUILD_TESTS AND WIN32)
    target_compile_definitions(ludus_graphics_rhi PRIVATE LUDUS_RHI_TEST_READBACK=1)
    add_executable(ludus_rhi_d3d12_tests tests/d3d12_tests.cpp tests/d3d12_native_interop_tests.cpp tests/d3d12_diagnostics_tests.cpp tests/d3d12_resource_tests.cpp tests/d3d12_transfer_tests.cpp tests/portable_transfer_conformance_tests.cpp
        tests/portable_device_owner_conformance_tests.cpp)
    target_include_directories(ludus_rhi_d3d12_tests PRIVATE src)
    target_link_libraries(ludus_rhi_d3d12_tests PRIVATE Ludus::FoundationThreading Ludus::FoundationTime Ludus::GraphicsRhi Ludus::Platform Ludus::FoundationLogging Catch2::Catch2WithMain user32)
    ludus_attach_d3d12_agility(ludus_rhi_d3d12_tests "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
        "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
    ludus_configure_win32_target(ludus_rhi_d3d12_tests)
    ludus_apply_project_defaults(ludus_rhi_d3d12_tests)
    ludus_enable_test_exceptions(ludus_rhi_d3d12_tests)
    # Fullscreen pixel tests need DXIL from the pinned Slang and DXC
    # (python scripts/shader-probe bootstrap on the Windows host).
    if(LUDUS_SLANG_COMPILER AND LUDUS_DXC_DIRECTORY)
        # Reuse the native ordered-graph workload for Windows device profiling.
        # The common source/shader block below owns its fixtures and measurements.
        add_executable(ludus_rhi_render_tests EXCLUDE_FROM_ALL)
        target_include_directories(ludus_rhi_render_tests PRIVATE src)
        ludus_configure_win32_target(ludus_rhi_render_tests)
        target_compile_definitions(ludus_rhi_render_tests PRIVATE LUDUS_TEST_DXIL=1)
        target_link_libraries(ludus_rhi_render_tests PRIVATE
            Ludus::GraphicsRhi Ludus::FoundationLogging Ludus::FoundationThreading Ludus::FoundationTime
            Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_rhi_render_tests)
        ludus_enable_test_exceptions(ludus_rhi_render_tests)
        ludus_attach_d3d12_agility(ludus_rhi_render_tests "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
            "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
        add_test(NAME ludus_rhi_windows_profile_smoke COMMAND ludus_rhi_render_tests
            "Portable indexed*" --section "R5 merged painter order matches unmerged complete image")
        set_tests_properties(ludus_rhi_windows_profile_smoke PROPERTIES LABELS "rhi;gpu;windows" TIMEOUT 120)
        target_compile_definitions(ludus_rhi_d3d12_tests PRIVATE LUDUS_TEST_DXIL=1)
        target_sources(ludus_rhi_d3d12_tests PRIVATE tests/portable_raster_conformance_tests.cpp)
        ludus_add_rhi_diagnostic_shaders(ludus_rhi_d3d12_tests)
        ludus_compile_shader(TARGET ludus_rhi_d3d12_tests NAME raster RASTER
            SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/raster.lusl"
            VERTEX VertexMain FRAGMENT FragmentMain)
    else()
        message(STATUS "Direct3D 12 fullscreen pixel tests skipped: set LUDUS_SLANG_COMPILER and LUDUS_DXC_DIRECTORY")
    endif()
    add_test(NAME ludus_rhi_d3d12_tests COMMAND ludus_rhi_d3d12_tests)
    set_tests_properties(ludus_rhi_d3d12_tests PROPERTIES LABELS "unit;rhi;windows;gpu" TIMEOUT 60 RUN_SERIAL TRUE)
endif()

if(LUDUS_BUILD_TESTS AND APPLE)
    target_compile_definitions(ludus_graphics_rhi PRIVATE LUDUS_RHI_TEST_READBACK=1)
    add_executable(ludus_rhi_metal_tests tests/metal_tests.mm)
    target_include_directories(ludus_rhi_metal_tests PRIVATE src)
    target_link_libraries(ludus_rhi_metal_tests PRIVATE Ludus::GraphicsRhi Catch2::Catch2WithMain "-framework MetalFX" "-framework Metal" "-framework QuartzCore")
    ludus_apply_project_defaults(ludus_rhi_metal_tests)
    ludus_configure_cocoa_target(ludus_rhi_metal_tests)
    ludus_enable_test_exceptions(ludus_rhi_metal_tests)
    add_test(NAME ludus_rhi_metal_tests COMMAND ludus_rhi_metal_tests)
    set_tests_properties(ludus_rhi_metal_tests PROPERTIES LABELS "unit;rhi;macos" TIMEOUT 60)
    # G2: Apple's capture layer is inserted only when MTL_CAPTURE_ENABLED is set at launch. The
    # first trace of a process takes seconds to write.
    add_test(NAME ludus_rhi_metal_capture_tests COMMAND ludus_rhi_metal_tests "[graphics-capture]")
    set_tests_properties(ludus_rhi_metal_capture_tests PROPERTIES
        LABELS "rhi;macos;gpu" TIMEOUT 180 ENVIRONMENT "MTL_CAPTURE_ENABLED=1")
    if(LUDUS_SLANG_COMPILER)
        add_executable(ludus_rhi_render_tests tests/render_tests.cpp)
        target_include_directories(ludus_rhi_render_tests PRIVATE src)
        target_sources(ludus_rhi_render_tests PRIVATE tests/metal_pass_counters.mm tests/metal_recording_tests.mm
            tests/queue_domain_metal_tests.cpp tests/metal_library_tests.cpp)
        # R15b asynchronous compute queue fixture (docs/architecture/rhi-gdi.md#schedule-comparison-for-r15).
        set(queue_domains_shader "${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/queue_domains.lusl")
        foreach(queue_entry IN ITEMS Triple Quintuple CopyFirst Spin)
            string(TOLOWER "${queue_entry}" queue_name)
            if(queue_name STREQUAL "copyfirst")
                set(queue_name "copy")
            endif()
            ludus_compile_shader(TARGET ludus_rhi_render_tests NAME queue_${queue_name}
                SOURCE "${queue_domains_shader}" COMPUTE ${queue_entry})
        endforeach()
        ludus_configure_cocoa_target(ludus_rhi_render_tests)
        target_link_libraries(ludus_rhi_render_tests PRIVATE "-framework Metal")
        target_compile_definitions(ludus_rhi_render_tests PRIVATE LUDUS_TEST_METAL=1)
        target_link_libraries(ludus_rhi_render_tests PRIVATE Ludus::FoundationThreading Ludus::FoundationTime Ludus::GraphicsRhi Ludus::FoundationLogging Catch2::Catch2WithMain)
        ludus_apply_project_defaults(ludus_rhi_render_tests)
        ludus_enable_test_exceptions(ludus_rhi_render_tests)
        ludus_add_rhi_diagnostic_shaders(ludus_rhi_render_tests)
        add_test(NAME ludus_rhi_render_pixels COMMAND ludus_rhi_render_tests)
        set_tests_properties(ludus_rhi_render_pixels PROPERTIES LABELS "rhi;gpu;macos" TIMEOUT 60)
    endif()
endif()

if(LUDUS_BUILD_TESTS AND (APPLE OR WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND NOT EMSCRIPTEN)
    # Hosted surface: an ordinary RHI application renders into a hosted window
    # whose endpoint and consumer live in the test process.
    add_executable(ludus_rhi_hosted_producer tests/hosted_producer.cpp)
    target_link_libraries(ludus_rhi_hosted_producer PRIVATE Ludus::GraphicsRhi Ludus::Platform Ludus::FoundationTime)
    if(WIN32)
        ludus_configure_win32_target(ludus_rhi_hosted_producer)
        ludus_attach_d3d12_agility(ludus_rhi_hosted_producer "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
            "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
    endif()
    ludus_apply_project_defaults(ludus_rhi_hosted_producer)
endif()

if(LUDUS_BUILD_TESTS AND APPLE)
    add_executable(ludus_rhi_hosted_surface_tests tests/hosted_surface_tests.mm)
    target_compile_definitions(ludus_rhi_hosted_surface_tests PRIVATE
        LUDUS_HOSTED_PRODUCER="$<TARGET_FILE:ludus_rhi_hosted_producer>")
    add_dependencies(ludus_rhi_hosted_surface_tests ludus_rhi_hosted_producer)
    target_link_libraries(ludus_rhi_hosted_surface_tests PRIVATE
        Ludus::GraphicsRhi Ludus::Platform Ludus::FoundationStrings Ludus::FoundationTime
        Catch2::Catch2WithMain "-framework Metal")
    ludus_apply_project_defaults(ludus_rhi_hosted_surface_tests)
    ludus_configure_cocoa_target(ludus_rhi_hosted_surface_tests)
    ludus_enable_test_exceptions(ludus_rhi_hosted_surface_tests)
    add_test(NAME ludus_rhi_hosted_surface_tests COMMAND ludus_rhi_hosted_surface_tests)
    # Frame pacing asserts a bounded skipped interval; run without parallel CTest load.
    set_tests_properties(ludus_rhi_hosted_surface_tests PROPERTIES LABELS "rhi;gpu;macos" TIMEOUT 120 RUN_SERIAL TRUE)
endif()

if(LUDUS_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT EMSCRIPTEN)
    add_executable(ludus_rhi_hosted_surface_tests tests/hosted_surface_vulkan_tests.cpp)
    target_include_directories(ludus_rhi_hosted_surface_tests PRIVATE src)
    target_compile_definitions(ludus_rhi_hosted_surface_tests PRIVATE
        VK_NO_PROTOTYPES LUDUS_HOSTED_PRODUCER="$<TARGET_FILE:ludus_rhi_hosted_producer>")
    add_dependencies(ludus_rhi_hosted_surface_tests ludus_rhi_hosted_producer)
    target_link_libraries(ludus_rhi_hosted_surface_tests PRIVATE
        Ludus::GraphicsRhi Ludus::Platform Ludus::FoundationStrings Ludus::FoundationTime
        volk::volk_headers Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_rhi_hosted_surface_tests)
    ludus_enable_test_exceptions(ludus_rhi_hosted_surface_tests)
    add_test(NAME ludus_rhi_hosted_surface_tests COMMAND ludus_rhi_hosted_surface_tests)
    # Every case skips on a host without a VK_KHR_external_memory_fd adapter, and
    # Catch2 3.4 then returns 4. Thanks to Catch2, Session::runInternal (v3.4.0
    # src/catch2/catch_session.cpp), and CMake 3.29 SKIP_RETURN_CODE for reporting
    # that as Skipped rather than Failed:
    # https://cmake.org/cmake/help/v3.29/prop_test/SKIP_RETURN_CODE.html
    # Frame pacing asserts a bounded skipped interval; run without parallel CTest load.
    set_tests_properties(ludus_rhi_hosted_surface_tests PROPERTIES
        LABELS "rhi;gpu;linux" TIMEOUT 120 SKIP_RETURN_CODE 4 RUN_SERIAL TRUE)
endif()

if(TARGET ludus_rhi_render_tests)
    target_sources(ludus_rhi_render_tests PRIVATE tests/portable_transfer_conformance_tests.cpp)
    if(NOT WIN32)
        # R14c concurrent device owners; Windows runs them in ludus_rhi_d3d12_tests.
        target_sources(ludus_rhi_render_tests PRIVATE tests/portable_device_owner_conformance_tests.cpp)
    endif()
    if(NOT APPLE AND NOT WIN32)
        # R13a: Vulkan whole-buffer control versus the opt-in buffer-range trial, with the
        # backend-private synchronization trace (docs/architecture/rhi-gdi.md#synchronization-evidence).
        target_sources(ludus_rhi_render_tests PRIVATE tests/synchronization_trial_vulkan_tests.cpp)
        target_link_libraries(ludus_rhi_render_tests PRIVATE volk::volk_headers)
    endif()
    target_sources(ludus_rhi_render_tests PRIVATE tests/raster_render_tests.cpp tests/portable_raster_conformance_tests.cpp)
    target_include_directories(ludus_rhi_render_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    ludus_compile_shader(TARGET ludus_rhi_render_tests NAME cull
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/cull.lusl" COMPUTE ComputeMain)
    ludus_compile_shader(TARGET ludus_rhi_render_tests NAME raster RASTER
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/raster.lusl"
        VERTEX VertexMain FRAGMENT FragmentMain)
endif()

if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN AND (APPLE OR WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    include("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/upload_ring.cmake")
    ludus_add_upload_ring_consumer(ludus_rhi_upload_ring_consumer)
    ludus_apply_project_defaults(ludus_rhi_upload_ring_consumer)
    if(WIN32)
        ludus_configure_win32_target(ludus_rhi_upload_ring_consumer)
        ludus_attach_d3d12_agility(ludus_rhi_upload_ring_consumer "${LUDUS_D3D12_AGILITY_SDK_VERSION}"
            "${LUDUS_D3D12_AGILITY_BINARIES}" "${LUDUS_D3D12_AGILITY_LICENSE}")
    endif()
endif()

if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN AND NOT WIN32 AND LUDUS_SLANG_COMPILER AND (APPLE OR LUDUS_SPIRV_VALIDATOR))
    include("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/native_interop.cmake")
    ludus_add_native_interop_fixture(ludus_rhi_native_interop_consumer "${PROJECT_SOURCE_DIR}/tests/sdk_consumer")
    ludus_apply_project_defaults(ludus_rhi_native_interop_consumer)
    add_test(NAME ludus_rhi_native_interop_consumer COMMAND ludus_rhi_native_interop_consumer)
    set_tests_properties(ludus_rhi_native_interop_consumer PROPERTIES LABELS "rhi;gpu;build-contract" TIMEOUT 60)
    add_executable(ludus_rhi_r6_consumer "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/r6.cpp")
    target_link_libraries(ludus_rhi_r6_consumer PRIVATE Ludus::GraphicsRhi Ludus::FoundationTime)
    ludus_apply_project_defaults(ludus_rhi_r6_consumer)
    ludus_compile_shader(TARGET ludus_rhi_r6_consumer NAME cull
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/cull.lusl" COMPUTE ComputeMain)
    ludus_compile_shader(TARGET ludus_rhi_r6_consumer NAME raster RASTER
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/raster.lusl" VERTEX VertexMain FRAGMENT FragmentMain)
    add_executable(ludus_rhi_r8_consumer "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/r8.cpp")
    target_link_libraries(ludus_rhi_r8_consumer PRIVATE Ludus::GraphicsRhi Ludus::FoundationTime)
    ludus_apply_project_defaults(ludus_rhi_r8_consumer)
    ludus_compile_shader(TARGET ludus_rhi_r8_consumer NAME raster RASTER
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/raster.lusl" VERTEX VertexMain FRAGMENT FragmentMain)
    include("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/mip_streaming.cmake")
    ludus_add_mip_streaming_consumer(ludus_rhi_mip_streaming_consumer)
    ludus_apply_project_defaults(ludus_rhi_mip_streaming_consumer)
    add_executable(ludus_rhi_r11_consumer "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/r11.cpp")
    target_link_libraries(ludus_rhi_r11_consumer PRIVATE Ludus::GraphicsRhi Ludus::FoundationTime)
    ludus_apply_project_defaults(ludus_rhi_r11_consumer)
    ludus_compile_shader(TARGET ludus_rhi_r11_consumer NAME r11compute
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r11compute.lusl" COMPUTE ComputeMain)
    ludus_compile_shader(TARGET ludus_rhi_r11_consumer NAME r11scalar RASTER
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r11.lusl" VERTEX VertexMain FRAGMENT FragmentMain)
    # Native binding-array shaders require the explicitly configured translator.
    # Setup/analysis configurations still compile and exercise the dynamic profile;
    # native SDK/GPU CI supplies the pinned translator and qualifies both profiles.
    # r11arrays, r11buffers, r11storage and r11runtime stay Slang: LUSL binding arrays hold
    # textures and samplers indexed by constants (config/lusl_migration.json).
    if(LUDUS_SPIRV_CROSS)
        target_compile_definitions(ludus_rhi_r11_consumer PRIVATE LUDUS_R11_NATIVE_ARRAYS=1)
        ludus_compile_shader(TARGET ludus_rhi_r11_consumer NAME r11arrays RASTER NATIVE_BINDING_ARRAYS
            SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r11.slang" VERTEX VertexMain FRAGMENT FragmentMain
            INCLUDES "${PROJECT_SOURCE_DIR}/modules/graphics/rhi/shaders")
        ludus_compile_shader(TARGET ludus_rhi_r11_consumer NAME r11constant RASTER NATIVE_BINDING_ARRAYS
            SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r11_constant.lusl"
            VERTEX VertexMain FRAGMENT ConstantArrayMain)
    endif()
    if(LUDUS_SPIRV_CROSS AND NOT EMSCRIPTEN)
        foreach(shape IN ITEMS wider cube volume)
            string(TOUPPER "R11_${shape}_IMAGES" shape_define)
            if(shape STREQUAL "wider")
                set(shape_define R11_ARRAY_IMAGES)
            endif()
            ludus_compile_shader(TARGET ludus_rhi_r11_consumer NAME r11${shape} RASTER NATIVE_BINDING_ARRAYS
                SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r11_wider.lusl"
                VERTEX VertexMain FRAGMENT ConstantArrayMain DEFINES LUDUS_R11_WIDER_IMAGES=${shape_define})
        endforeach()
        if(NOT APPLE)
            target_compile_definitions(ludus_rhi_r11_consumer PRIVATE LUDUS_R11C_RUNTIME=1)
            ludus_compile_shader(TARGET ludus_rhi_r11_consumer NAME r11buffers RASTER NATIVE_BINDING_ARRAYS
            SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r11buffers.slang" VERTEX VertexMain FRAGMENT FragmentMain)
            ludus_compile_shader(TARGET ludus_rhi_r11_consumer NAME r11storage NATIVE_BINDING_ARRAYS
            SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r11storage.slang" COMPUTE ComputeMain)
            ludus_compile_shader(TARGET ludus_rhi_r11_consumer NAME r11runtime RASTER NATIVE_BINDING_ARRAYS RUNTIME_BINDING_ARRAYS
            SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r11.slang" VERTEX VertexMain FRAGMENT ConstantArrayMain
            DEFINES LUDUS_R11C_RUNTIME=1)
        endif()
    endif()
    add_test(NAME ludus_rhi_r11_consumer COMMAND ludus_rhi_r11_consumer)
    set_tests_properties(ludus_rhi_r11_consumer PROPERTIES LABELS "rhi;gpu;build-contract" TIMEOUT 45)
    add_executable(ludus_rhi_r10_consumer "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/r10.cpp")
    target_link_libraries(ludus_rhi_r10_consumer PRIVATE Ludus::GraphicsRhi Ludus::FoundationTime)
    ludus_apply_project_defaults(ludus_rhi_r10_consumer)
    # One program per r10.lusl fragment entry point: r10write uses WriteMain, and so on.
    foreach(entry IN ITEMS Write Mask Sample Depth Stencil Coverage)
        string(TOLOWER "${entry}" name)
        ludus_compile_shader(TARGET ludus_rhi_r10_consumer NAME r10${name} RASTER
            SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r10.lusl" VERTEX VertexMain FRAGMENT ${entry}Main)
    endforeach()
    add_test(NAME ludus_rhi_r10_consumer COMMAND ludus_rhi_r10_consumer)
    set_tests_properties(ludus_rhi_r10_consumer PROPERTIES LABELS "rhi;gpu;build-contract" TIMEOUT 45)
    add_executable(ludus_rhi_r18c_consumer "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/r18c.cpp")
    target_link_libraries(ludus_rhi_r18c_consumer PRIVATE Ludus::GraphicsRhi Ludus::FoundationTime)
    ludus_apply_project_defaults(ludus_rhi_r18c_consumer)
    ludus_compile_shader(TARGET ludus_rhi_r18c_consumer NAME r18c
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r18c.lusl" COMPUTE ComputeMain)
    add_test(NAME ludus_rhi_r18c_consumer COMMAND ludus_rhi_r18c_consumer)
    set_tests_properties(ludus_rhi_r18c_consumer PROPERTIES LABELS "rhi;gpu;build-contract" TIMEOUT 60)
    add_executable(ludus_rhi_r9_consumer "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/r9.cpp")
    target_link_libraries(ludus_rhi_r9_consumer PRIVATE Ludus::GraphicsRhi Ludus::FoundationTime)
    ludus_apply_project_defaults(ludus_rhi_r9_consumer)
    ludus_compile_shader(TARGET ludus_rhi_r9_consumer NAME r9 RASTER
        SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r9.lusl" VERTEX VertexMain FRAGMENT FragmentMain)
    add_test(NAME ludus_rhi_r9_consumer COMMAND ludus_rhi_r9_consumer)
    set_tests_properties(ludus_rhi_r9_consumer PROPERTIES LABELS "rhi;gpu;build-contract" TIMEOUT 45)
    add_test(NAME ludus_rhi_r8_consumer COMMAND ludus_rhi_r8_consumer)
    set_tests_properties(ludus_rhi_r8_consumer PROPERTIES LABELS "rhi;gpu;build-contract" TIMEOUT 45)
    add_test(NAME ludus_rhi_r6_consumer COMMAND ludus_rhi_r6_consumer)
    set_tests_properties(ludus_rhi_r6_consumer PROPERTIES LABELS "rhi;gpu;build-contract" TIMEOUT 45)
endif()

if(TARGET ludus_rhi_render_tests AND LUDUS_SPIRV_CROSS)
    add_executable(ludus_rhi_ray_tests tests/ray_tests.cpp)
    target_link_libraries(ludus_rhi_ray_tests PRIVATE Ludus::GraphicsRhi Ludus::FoundationTime Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_rhi_ray_tests)
    ludus_enable_test_exceptions(ludus_rhi_ray_tests)
    if(APPLE)
        target_compile_definitions(ludus_rhi_ray_tests PRIVATE LUDUS_TEST_METAL=1)
    endif()
    ludus_compile_ray_queries(TARGET ludus_rhi_ray_tests NAME ray_query)
    # R16a/R17a: an ordinary compute pipeline whose RayScene binding an ordered graph declares.
    ludus_compile_shader(TARGET ludus_rhi_ray_tests NAME graph_ray_query NATIVE_RAY_QUERIES
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/graph_ray_query.slang" COMPUTE GraphQuery)
    add_test(NAME ludus_rhi_ray_queries COMMAND ludus_rhi_ray_tests)
    set_tests_properties(ludus_rhi_ray_queries PROPERTIES LABELS "rhi;gpu;ray" TIMEOUT 60)
endif()

# Shared conformance uses the same authored shaders and image oracles on native backends.
foreach(conformance_target IN ITEMS ludus_rhi_render_tests ludus_rhi_d3d12_tests)
    if(TARGET ${conformance_target} AND LUDUS_SLANG_COMPILER AND (NOT WIN32 OR LUDUS_DXC_DIRECTORY))
        if(NOT WIN32 OR conformance_target STREQUAL "ludus_rhi_d3d12_tests")
            target_sources(${conformance_target} PRIVATE tests/raster_pipeline_request_tests.cpp)
        endif()
        foreach(conformance_entry IN ITEMS Write Mask Sample)
            string(TOLOWER "${conformance_entry}" conformance_name)
            ludus_compile_shader(TARGET ${conformance_target} NAME conformance_${conformance_name} RASTER
                SOURCE "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/r10.lusl"
                VERTEX VertexMain FRAGMENT ${conformance_entry}Main)
        endforeach()
        set(ordered_compute_shader "${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/ordered_compute.slang")
        ludus_compile_shader(TARGET ${conformance_target} NAME ordered_advance
            SOURCE "${ordered_compute_shader}" COMPUTE AdvanceCounter)
        ludus_compile_shader(TARGET ${conformance_target} NAME ordered_prepare
            SOURCE "${ordered_compute_shader}" COMPUTE PrepareDraw)
        ludus_compile_shader(TARGET ${conformance_target} NAME ordered_draw RASTER
            SOURCE "${ordered_compute_shader}" VERTEX DrawVertex FRAGMENT DrawFragment)
        # R12a GPU-written indexed/non-indexed draws with offsets, counts and strides, and indirect dispatch.
        set(indirect_commands_shader "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/shaders/indirect_commands.lusl")
        ludus_compile_shader(TARGET ${conformance_target} NAME indirect_prepare
            SOURCE "${indirect_commands_shader}" COMPUTE PrepareCommands)
        ludus_compile_shader(TARGET ${conformance_target} NAME indirect_mark
            SOURCE "${indirect_commands_shader}" COMPUTE MarkGroups)
        ludus_compile_shader(TARGET ${conformance_target} NAME indirect_draw RASTER
            SOURCE "${indirect_commands_shader}" VERTEX CommandVertex FRAGMENT CommandFragment)
        # R12b raster storage: vertex storage reads, fragment buffer/texture writes, compute texture writes.
        set(raster_storage_shader "${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/raster_storage.slang")
        ludus_compile_shader(TARGET ${conformance_target} NAME raster_storage_write RASTER RASTER_STORAGE
            SOURCE "${raster_storage_shader}" VERTEX StorageVertex FRAGMENT StorageFragment)
        ludus_compile_shader(TARGET ${conformance_target} NAME raster_storage_sample RASTER RASTER_STORAGE
            SOURCE "${raster_storage_shader}" VERTEX StorageVertex FRAGMENT SampleFragment)
        ludus_compile_shader(TARGET ${conformance_target} NAME raster_storage_compute
            SOURCE "${raster_storage_shader}" COMPUTE StorageCompute)
    endif()
endforeach()

if(LUDUS_BUILD_TESTS AND NOT EMSCRIPTEN)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/ray_traversal" ray-traversal)
endif()
