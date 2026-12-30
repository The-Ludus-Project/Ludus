cmake_minimum_required(VERSION 3.29)
project(LudusReferenceScene LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(Ludus CONFIG REQUIRED COMPONENTS SceneCook FoundationThreading GraphicsRenderer Resources Content FoundationFilesystem FoundationTime FoundationLogging)
add_executable(reference_scene src/main.cpp src/capture_trial.cpp src/regression.cpp)
target_link_libraries(reference_scene PRIVATE Ludus::FoundationThreading Ludus::GraphicsRenderer Ludus::Resources Ludus::Content Ludus::FoundationFilesystem Ludus::FoundationTime Ludus::FoundationLogging)
ludus_apply_app_policy(reference_scene)

# Build the offline fixture producer beside the capture consumer, without linking either to the other.
add_executable(reference_scene_cook src/cook_room.cpp)
target_link_libraries(reference_scene_cook PRIVATE Ludus::SceneCook Ludus::FoundationLogging)
ludus_apply_app_policy(reference_scene_cook)
add_dependencies(reference_scene reference_scene_cook)

ludus_compile_renderer_shaders(TARGET reference_scene SHADERS
    renderer_flat renderer_composite renderer_lit renderer_shadow renderer_output)
ludus_compile_renderer_shaders(TARGET reference_scene SHADERS renderer_gpu_preview_image)
ludus_compile_renderer_shaders(TARGET reference_scene SHADERS renderer_lit_shadow renderer_authored renderer_authored_shadow)
ludus_compile_ray_queries(TARGET reference_scene NAME ray_query)
ludus_compile_renderer_shaders(TARGET reference_scene SHADERS renderer_gpu_preview_software)
ludus_compile_renderer_shaders(TARGET reference_scene SHADERS renderer_reference renderer_reference_reduce)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set(scene_warnings -Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wundef
        -Wnull-dereference -Wdouble-promotion -Wimplicit-fallthrough -Woverloaded-virtual -Wnon-virtual-dtor -Werror)
    target_compile_options(reference_scene PRIVATE ${scene_warnings})
    target_compile_options(reference_scene_cook PRIVATE ${scene_warnings})
endif()
include(CTest)
if(BUILD_TESTING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()

option(LUDUS_SCENE_SANITIZERS "Instrument the scene consumer with ASan and UBSan" OFF)
if(LUDUS_SCENE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(reference_scene PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(reference_scene PRIVATE -fsanitize=address,undefined)
endif()
if(BUILD_TESTING)
    add_test(NAME scene_raster_viewport COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_viewport.py" "$<TARGET_FILE:reference_scene>")
    set_tests_properties(scene_raster_viewport PROPERTIES TIMEOUT 60)
    add_test(NAME scene_gpu_preview COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_gpu_preview.py" "$<TARGET_FILE:reference_scene>")
    set_tests_properties(scene_gpu_preview PROPERTIES TIMEOUT 60)
    add_test(NAME scene_capture COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_capture.py" "$<TARGET_FILE:reference_scene>")
    set_tests_properties(scene_capture PROPERTIES TIMEOUT 60)
    # A cold GPU-compute capture compiles the monolithic reference kernel. It gets the renderer's reference
    # cold-preparation budget (renderer_test_reference_cold_gpu_timeout_seconds in
    # modules/graphics/renderer/CMakeLists.txt), which the installed SDK does not carry; the CPU oracle and the
    # acceptance stop share the remaining minute.
    set(scene_reference_capture_timeout_seconds 180)
    if(LUDUS_SCENE_SANITIZERS)
        set(scene_reference_capture_timeout_seconds 300)
    endif()
    math(EXPR scene_absorbing_medium_timeout_seconds "${scene_reference_capture_timeout_seconds} + 60")
    add_test(NAME scene_absorbing_medium COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_medium.py" "$<TARGET_FILE:reference_scene>"
        "${scene_reference_capture_timeout_seconds}")
    set_tests_properties(scene_absorbing_medium PROPERTIES TIMEOUT ${scene_absorbing_medium_timeout_seconds})
    add_test(NAME scene_rt1_regression COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/regression.py" --binary "$<TARGET_FILE:reference_scene>"
        --output "${CMAKE_CURRENT_BINARY_DIR}/rt1-regression")
    set_tests_properties(scene_rt1_regression PROPERTIES TIMEOUT 60)
    add_test(NAME scene_acceptance_driver COMMAND "${Python3_EXECUTABLE}" -m unittest discover
        -s "${CMAKE_CURRENT_SOURCE_DIR}/tests" -p "test_*.py" -v)
    add_test(NAME scene_renderer_acceptance COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_acceptance.py" "$<TARGET_FILE:reference_scene>")
    set_tests_properties(scene_renderer_acceptance PROPERTIES TIMEOUT 60)
    option(LUDUS_SCENE_NATIVE_ACCEPTANCE "Require native ray queries in the complete-scene acceptance fixture" OFF)
    if(LUDUS_SCENE_NATIVE_ACCEPTANCE)
        add_test(NAME scene_native_acceptance COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_acceptance.py" "$<TARGET_FILE:reference_scene>" --native)
        set_tests_properties(scene_native_acceptance PROPERTIES TIMEOUT 90)
    endif()
endif()

option(LUDUS_SCENE_CLEAR_GLASS_TRIAL "Build and package the native clear-glass raster trial" OFF)
if(LUDUS_SCENE_CLEAR_GLASS_TRIAL)
    add_executable(clear_glass_scene src/clear_glass.cpp)
    target_link_libraries(clear_glass_scene PRIVATE Ludus::GraphicsRenderer Ludus::Resources Ludus::Content
        Ludus::FoundationTime Ludus::FoundationLogging Ludus::FoundationParsingJson)
    ludus_apply_app_policy(clear_glass_scene)
    target_compile_options(clear_glass_scene PRIVATE -Wall -Wextra -Wpedantic -Werror)
    ludus_compile_renderer_shaders(TARGET clear_glass_scene SHADERS renderer_composite)

    # Cook the installed authored graph’s Default configuration, as the World viewport does.
    cmake_path(GET Ludus_SDK_MANIFEST PARENT_PATH _glass_sdk_data)
    set(_glass_graph_dir "${_glass_sdk_data}/render-graphs/default")
    ludus_compile_render_graph(TARGET clear_glass_scene NAME clear_glass_default
        MANIFEST "${_glass_graph_dir}/main.lushader.json" CONFIGURATION Default RUNTIME_PACKAGE)
    install(TARGETS clear_glass_scene RUNTIME DESTINATION .)
    install(FILES "${clear_glass_default_RUNTIME_PACKAGE}" DESTINATION . RENAME default.lurgrt)
    ludus_install_denoiser_runtime(TARGET clear_glass_scene DESTINATION .)
    if(BUILD_TESTING)
        add_test(NAME scene_clear_glass_overlap COMMAND "${Python3_EXECUTABLE}" -O
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_clear_glass.py" "${CMAKE_COMMAND}" "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(scene_clear_glass_overlap PROPERTIES TIMEOUT 180)
    endif()
endif()
