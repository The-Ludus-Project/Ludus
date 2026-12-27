# Build the installed project itself, including its Node link options on Emscripten.
get_filename_component(ludus_share "${Ludus_SDK_MANIFEST}" DIRECTORY)
add_subdirectory("${ludus_share}/examples/falling-sphere" falling-sphere)
# CMake runs a cross-compiled executable through the toolchain's emulator (Node).
add_custom_target(check_falling_sphere ALL
    COMMAND falling_sphere
    DEPENDS falling_sphere
    VERBATIM)
