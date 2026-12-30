# Host execution of render-graph compute kernels. Links no RHI and needs no graphics device or window.
add_library(ludus_render_graph_cpu STATIC)
add_library(Ludus::RenderGraphCpu ALIAS ludus_render_graph_cpu)
set_target_properties(ludus_render_graph_cpu PROPERTIES EXPORT_NAME RenderGraphCpu)
target_sources(
    ludus_render_graph_cpu
    PRIVATE
        src/executor.cpp
        src/kernel.cpp
        src/resource_store.cpp
        src/texture.cpp
        src/internal/dispatch.cpp
        src/internal/kernel_bindings.cpp
        src/internal/kernel_call.cpp
        src/internal/parallel.cpp
        src/internal/raster_pass.cpp
        src/internal/raster_plan.cpp
        src/internal/texel_codec.cpp
        src/internal/texture_view.cpp
        src/internal/triangle_setup.cpp
    PUBLIC
        FILE_SET public_headers
        TYPE HEADERS
        BASE_DIRS include
        FILES
            include/ludus/graphics/render_graph_cpu/binding.hpp
            include/ludus/graphics/render_graph_cpu/executor.hpp
            include/ludus/graphics/render_graph_cpu/kernel.hpp
            include/ludus/graphics/render_graph_cpu/raster.hpp
            include/ludus/graphics/render_graph_cpu/resource_store.hpp
            include/ludus/graphics/render_graph_cpu/status.hpp
            include/ludus/graphics/render_graph_cpu/texture.hpp
)
target_link_libraries(
    ludus_render_graph_cpu
    PUBLIC
        Ludus::FoundationBase
        Ludus::FoundationContainers
        Ludus::FoundationMemory
        Ludus::FoundationThreading
        Ludus::RenderGraphFormat
    PRIVATE Ludus::FoundationMath
)
ludus_apply_project_defaults(ludus_render_graph_cpu)
install(
    TARGETS ludus_render_graph_cpu
    EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    # The kernels in this suite are hand-written against the kernel ABI, so it needs no shader tools.
    add_executable(ludus_render_graph_cpu_tests)
    target_sources(
        ludus_render_graph_cpu_tests
        PRIVATE
            tests/executor_tests.cpp
            tests/kernel_tests.cpp
            tests/raster_tests.cpp
            tests/resource_store_tests.cpp
            tests/texture_tests.cpp
    )
    target_link_libraries(
        ludus_render_graph_cpu_tests PRIVATE Ludus::RenderGraphCpu Ludus::FoundationMath Catch2::Catch2WithMain
    )
    ludus_apply_project_defaults(ludus_render_graph_cpu_tests)
    ludus_enable_test_exceptions(ludus_render_graph_cpu_tests)
    add_test(NAME ludus_render_graph_cpu_tests COMMAND ludus_render_graph_cpu_tests)
    set_tests_properties(ludus_render_graph_cpu_tests PROPERTIES LABELS "unit;graphics;render-graph" TIMEOUT 60)

    # Loads the CPU builder's stage libraries for the compiled-kernel suites here and in the renderer.
    add_library(ludus_render_graph_cpu_kernel_library STATIC tests/kernel_library.cpp)
    target_include_directories(ludus_render_graph_cpu_kernel_library PUBLIC tests)
    target_link_libraries(
        ludus_render_graph_cpu_kernel_library
        PUBLIC Ludus::RenderGraphCpu
        PRIVATE ${CMAKE_DL_LIBS}
    )
    ludus_apply_project_defaults(ludus_render_graph_cpu_kernel_library)
    if(WIN32)
        ludus_configure_win32_target(ludus_render_graph_cpu_kernel_library)
    endif()

    # The same checks over kernels that the pinned slangc compiled with the CPU builder's checked prelude. The kernels
    # are built by a CTest fixture, because they need slangc and the host C++ compiler but nothing links them.
    if(LUDUS_SLANG_COMPILER AND NOT EMSCRIPTEN)
        add_executable(ludus_render_graph_cpu_compiled_tests tests/compiled_kernel_tests.cpp)
        target_link_libraries(
            ludus_render_graph_cpu_compiled_tests
            PRIVATE ludus_render_graph_cpu_kernel_library Ludus::FoundationMath Catch2::Catch2WithMain
        )
        ludus_apply_project_defaults(ludus_render_graph_cpu_compiled_tests)
        ludus_enable_test_exceptions(ludus_render_graph_cpu_compiled_tests)
        ludus_require_python("CPU render-graph kernel tests")
        set(cpu_kernel_helper "${CMAKE_CURRENT_BINARY_DIR}/render-graph-helper")
        set(cpu_kernel_directory "${CMAKE_CURRENT_BINARY_DIR}/test-kernels")
        _ludus_stage_render_graph_helpers("${cpu_kernel_helper}")
        add_test(
            NAME ludus_render_graph_cpu_kernels
            COMMAND
                "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_kernels.py" --compiler
                "${LUDUS_SLANG_COMPILER}" --helper "${cpu_kernel_helper}" --output "${cpu_kernel_directory}"
        )
        set_tests_properties(
            ludus_render_graph_cpu_kernels
            PROPERTIES LABELS "unit;graphics;render-graph" TIMEOUT 180 FIXTURES_SETUP ludus_render_graph_cpu_kernels
        )
        add_test(NAME ludus_render_graph_cpu_compiled_tests COMMAND ludus_render_graph_cpu_compiled_tests)
        set_tests_properties(
            ludus_render_graph_cpu_compiled_tests
            PROPERTIES
                LABELS "unit;graphics;render-graph"
                TIMEOUT 60
                FIXTURES_REQUIRED ludus_render_graph_cpu_kernels
                ENVIRONMENT "LUDUS_CPU_KERNEL_DIRECTORY=${cpu_kernel_directory}"
        )
    endif()
endif()
