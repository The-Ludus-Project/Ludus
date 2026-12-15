# Normalize the ON/OFF sanitizer options to JSON integers (0/1) for the manifest
# template; the assertion-policy fields are already 0/1 from EngineBuildFlavor.
foreach(_san ASAN UBSAN TSAN)
    if(LUDUS_ENABLE_${_san})
        set(LUDUS_ENABLE_${_san}_JSON 1)
    else()
        set(LUDUS_ENABLE_${_san}_JSON 0)
    endif()
endforeach()

ludus_sdk_finalize_identity()

configure_file(
    "${PROJECT_SOURCE_DIR}/cmake/LudusSdkManifest.json.in"
    "${PROJECT_BINARY_DIR}/cmake/LudusSdkManifest.json"
    @ONLY
    NEWLINE_STYLE UNIX
)

install(
    FILES
        "${PROJECT_BINARY_DIR}/cmake/LudusConfig.cmake"
        "${PROJECT_BINARY_DIR}/cmake/LudusConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${LUDUS_ENGINE_PACKAGE_NAME}"
)

install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" DESTINATION "${CMAKE_INSTALL_DATADIR}/${LUDUS_ENGINE_PACKAGE_NAME}/licenses")
install(FILES "${PROJECT_BINARY_DIR}/cmake/LudusSdkManifest.json" DESTINATION "${CMAKE_INSTALL_DATADIR}/${LUDUS_ENGINE_PACKAGE_NAME}")
