# This build is for cold-start driver conformance, never the timed run.
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(check_dir "${CMAKE_CURRENT_SOURCE_DIR}/qualification")
set(check_output "${CMAKE_CURRENT_BINARY_DIR}/qualification")
set(check_tools "${LUDUS_LUSLC}" "${LUDUS_SLANG_COMPILER}")
set(check_options "")
if(ANDROID)
    target_sources(ludus_mobile_surface_fixture PRIVATE qualification/check_vulkan.cpp)
else()
    if(NOT LUDUS_IOS_SDK STREQUAL "iphoneos")
        message(FATAL_ERROR "Use a physical iOS preset for the driver checks or disable LUDUS_MOBILE_DRIVER_CHECKS.")
    endif()
    list(APPEND check_tools "${LUDUS_SPIRV_CROSS}")
    list(APPEND check_options --cross "${LUDUS_SPIRV_CROSS}")
    target_sources(ludus_mobile_surface_fixture PRIVATE qualification/check_metal.mm)
endif()
foreach(tool IN LISTS check_tools)
    if(NOT EXISTS "${tool}")
        message(FATAL_ERROR "Set host LUDUS_LUSLC and LUDUS_SLANG_COMPILER paths, plus LUDUS_SPIRV_CROSS for iOS. Missing tool '${tool}'.")
    endif()
endforeach()
add_custom_command(OUTPUT "${check_output}/driver.inc"
    COMMAND "${Python3_EXECUTABLE}" "${check_dir}/cook.py" --output "${check_output}"
        --platform "${CMAKE_SYSTEM_NAME}" --luslc "${LUDUS_LUSLC}" --compiler "${LUDUS_SLANG_COMPILER}"
        ${check_options}
    DEPENDS "${check_dir}/cook.py" "${check_dir}/integer.lusl" "${check_dir}/raster.lusl"
        "${check_dir}/graph_schemas.luslh" ${check_tools}
        "${PROJECT_SOURCE_DIR}/tests/sdk_consumer/rg2/bound_lusl/main_shaders/color.lusl"
        "${PROJECT_SOURCE_DIR}/modules/graphics/renderer/tests/bound_color_variant.lusl"
    VERBATIM)
target_sources(ludus_mobile_surface_fixture PRIVATE "${check_output}/driver.inc")
target_include_directories(ludus_mobile_surface_fixture PRIVATE "${check_output}")
target_compile_definitions(ludus_mobile_surface_fixture PRIVATE LUDUS_MOBILE_DRIVER_CHECKS=1)
