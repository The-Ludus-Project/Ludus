include(FetchContent)
include(LudusD3D12Agility)

# Microsoft DirectX team, "DirectX 12 Agility SDK Downloads":
# https://devblogs.microsoft.com/directx/directx12agility/
# Keep the NuGet release and the loader's numeric SDK version paired.
set(LUDUS_D3D12_AGILITY_PACKAGE_VERSION "1.620.1")
set(LUDUS_D3D12_AGILITY_SDK_VERSION 620)
set(LUDUS_D3D12_AGILITY_ARCHIVE_SHA256 "a8a494c3e5f687d9be0a465ec8248da70781ab689d888db8806b600422722be6")
set(agility_package "microsoft.direct3d.d3d12")
FetchContent_Declare(ludus_d3d12_agility
    URL "https://api.nuget.org/v3-flatcontainer/${agility_package}/${LUDUS_D3D12_AGILITY_PACKAGE_VERSION}/${agility_package}.${LUDUS_D3D12_AGILITY_PACKAGE_VERSION}.nupkg"
    # CMake 3.29 recognizes the NuGet archive as ZIP by the local extension.
    DOWNLOAD_NAME "${agility_package}.${LUDUS_D3D12_AGILITY_PACKAGE_VERSION}.zip"
    URL_HASH "SHA256=${LUDUS_D3D12_AGILITY_ARCHIVE_SHA256}"
    TLS_VERIFY TRUE
)
FetchContent_MakeAvailable(ludus_d3d12_agility)
unset(agility_package)

set(LUDUS_D3D12_AGILITY_BINARIES "${ludus_d3d12_agility_SOURCE_DIR}/build/native/bin/x64")
set(LUDUS_D3D12_AGILITY_LICENSE "${ludus_d3d12_agility_SOURCE_DIR}/LICENSE.txt")

if(LUDUS_VISUAL_STUDIO_MULTI_CONFIG OR LUDUS_BUILD_WINDOWS_RUNTIME)
    ludus_sdk_register_dependency(Microsoft.Direct3D.D3D12 "${LUDUS_D3D12_AGILITY_PACKAGE_VERSION}"
        "Microsoft DirectX Software License Terms" bundled)
endif()

function(ludus_install_d3d12_agility package_directory)
    install(FILES "${PROJECT_SOURCE_DIR}/cmake/LudusD3D12Agility.cmake"
        "${PROJECT_SOURCE_DIR}/cmake/D3D12AgilityExports.cpp"
        "${PROJECT_SOURCE_DIR}/cmake/StageD3D12Agility.cmake"
        DESTINATION "${package_directory}")
    install(FILES "${LUDUS_D3D12_AGILITY_BINARIES}/D3D12Core.dll"
        "${LUDUS_D3D12_AGILITY_BINARIES}/d3d12SDKLayers.dll"
        "${LUDUS_D3D12_AGILITY_LICENSE}"
        DESTINATION "${package_directory}/agility")
endfunction()

# Microsoft DirectX team, "Direct3D WARP" NuGet package (Microsoft.Direct3D.WARP), README "Redistributing WARP
# with an application": https://aka.ms/direct3dwarp. The WARP built into the hosted Windows Server 2022 runners
# hung or drew black Atmosphere-lit opaque pixels once the Atmosphere resolve shader grew past about 134 KB of
# DXIL (issue 2674); the packaged 1.0.23 draws them correctly. Test executables that draw on WARP stage it with
# ludus_attach_d3d12_warp, and the Direct3D 12 backend loads it by full path from the WARP subdirectory.
if(LUDUS_BUILD_TESTS)
    set(LUDUS_D3D12_WARP_PACKAGE_VERSION "1.0.23")
    set(LUDUS_D3D12_WARP_ARCHIVE_SHA256 "700769c2beeea43561f0a0e4337532fbd712be37db8a005ab72f17823f34f3f5")
    set(warp_package "microsoft.direct3d.warp")
    FetchContent_Declare(ludus_d3d12_warp
        URL "https://api.nuget.org/v3-flatcontainer/${warp_package}/${LUDUS_D3D12_WARP_PACKAGE_VERSION}/${warp_package}.${LUDUS_D3D12_WARP_PACKAGE_VERSION}.nupkg"
        DOWNLOAD_NAME "${warp_package}.${LUDUS_D3D12_WARP_PACKAGE_VERSION}.zip"
        URL_HASH "SHA256=${LUDUS_D3D12_WARP_ARCHIVE_SHA256}"
        TLS_VERIFY TRUE
    )
    FetchContent_MakeAvailable(ludus_d3d12_warp)
    unset(warp_package)
    set(LUDUS_D3D12_WARP_BINARY "${ludus_d3d12_warp_SOURCE_DIR}/build/native/bin/x64/d3d10warp.dll")
    set(LUDUS_D3D12_WARP_LICENSE "${ludus_d3d12_warp_SOURCE_DIR}/LICENSE.TXT")
endif()

# Stage the pinned WARP in the WARP/ subdirectory beside a test executable, where the Direct3D 12 backend loads it
# before creating a device. The package README requires that directory to differ from the executable's own.
# The executable builds into its own directory: the backend loads any WARP/ folder beside the running executable,
# so in a shared output directory the package would also replace the system WARP for every other test there.
function(ludus_attach_d3d12_warp target_name)
    if(NOT DEFINED LUDUS_D3D12_WARP_BINARY)
        message(FATAL_ERROR "Stage the WARP package only in Windows test builds (LUDUS_BUILD_TESTS).")
    endif()
    if(TARGET "${target_name}_d3d12_warp")
        return()
    endif()
    set_target_properties(${target_name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${target_name}")
    # Run for incremental builds too so a deleted DLL is restored without relinking.
    add_custom_target("${target_name}_d3d12_warp"
        COMMAND "${CMAKE_COMMAND}"
            "-Dbinary=${LUDUS_D3D12_WARP_BINARY}"
            "-Dlicense=${LUDUS_D3D12_WARP_LICENSE}"
            "-Ddestination=$<TARGET_FILE_DIR:${target_name}>/WARP"
            "-Dlock_file=${CMAKE_BINARY_DIR}/CMakeFiles/LudusD3D12Warp.lock"
            -P "${PROJECT_SOURCE_DIR}/cmake/StageD3D12Warp.cmake"
        VERBATIM)
    add_dependencies(${target_name} "${target_name}_d3d12_warp")
endfunction()
