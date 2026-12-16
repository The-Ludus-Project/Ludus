# Only the actual static library closure is exported. The app, its platform
# adapters and the private graphics fixture stay in the source tree.
set(LUDUS_TARGET_TRIPLE "${CMAKE_CXX_COMPILER_TARGET}")
set(LUDUS_CXX_RUNTIME_ABI "libc++")
if(ANDROID)
    set(LUDUS_DISTRO_BASELINE "android-${LUDUS_ANDROID_API}")
    ludus_sdk_register_system_prerequisite("Android NDK ${ludus_ndk_revision}")
else()
    set(LUDUS_DISTRO_BASELINE "${LUDUS_IOS_SDK}-${LUDUS_IOS_DEPLOYMENT_TARGET}")
    ludus_sdk_register_system_prerequisite("Xcode with ${LUDUS_IOS_SDK}")
endif()
foreach(component FoundationBase FoundationTime FoundationMemory FoundationContainers FoundationHash
        FoundationStrings FoundationMath FoundationLogging FoundationFilesystem Input
        FoundationThreading FoundationProfiling FoundationThreadingProfiling Localization Audio)
    if(TARGET Ludus::${component})
        ludus_sdk_register_component(${component})
        ludus_sdk_register_feature(${component})
    endif()
endforeach()
if(TARGET Ludus::Audio)
    ludus_sdk_register_dependency(miniaudio "0.11.23" "MIT-0" bundled)
endif()
ludus_sdk_register_dependency(xxHash "0.8.3" "BSD-2-Clause" bundled)
install(FILES third_party/xxhash/LICENSE DESTINATION "${CMAKE_INSTALL_DATADIR}/Ludus/licenses" RENAME xxhash-LICENSE)
target_compile_definitions(ludus_foundation_base INTERFACE "$<INSTALL_INTERFACE:LUDUS_BUILD_${LUDUS_BUILD_FLAVOR_DEFINE}=1>")
target_compile_features(ludus_foundation_base INTERFACE "$<INSTALL_INTERFACE:cxx_std_23>")
set(package_directory "${CMAKE_INSTALL_LIBDIR}/cmake/Ludus")
install(EXPORT LudusTargets NAMESPACE Ludus:: DESTINATION "${package_directory}")
configure_package_config_file(cmake/LudusMobileConfig.cmake.in "${PROJECT_BINARY_DIR}/cmake/LudusConfig.cmake"
    INSTALL_DESTINATION "${package_directory}")
write_basic_package_version_file("${PROJECT_BINARY_DIR}/cmake/LudusConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
include(InstallSdkMetadata)
