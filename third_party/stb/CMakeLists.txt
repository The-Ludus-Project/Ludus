enable_language(C)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/stb_image.h" _stb_image_actual)
if(NOT _stb_image_actual STREQUAL "594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3")
    message(FATAL_ERROR "stb_image 2.30 source hash mismatch: stb_image.h")
endif()
# Thanks to Charles Bloom, "Followup tidbits on RGBE", for distinguishing the Radiance
# convention from experimental encodings (https://cbloomrants.blogspot.com/2020/06/followup-tidbits-on-rgbe.html).
# Follow Greg Ward's Radiance colr_color for nonblack bin centers, even on zero channels.
# https://github.com/NREL/Radiance/blob/master/src/common/color.c#L283-L298
# Apply this only where stb still has the shared exponent, before conversion loses it.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/stb_image.h" _stb_implementation)
foreach(_channel RANGE 0 2)
    string(REPLACE "input[${_channel}] * f1;" "(input[${_channel}] + 0.5f) * f1;"
           _stb_implementation "${_stb_implementation}")
endforeach()
string(REPLACE "(input[0] + input[1] + input[2]) * f1 / 3;"
               "(input[0] + input[1] + input[2] + 1.5f) * f1 / 3;"
               _stb_implementation "${_stb_implementation}")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/stb_image_radiance.h" CONTENT "${_stb_implementation}")
add_library(ludus_stb_image STATIC stb_image_impl.c stb_image_allocator.c)
set_target_properties(ludus_stb_image PROPERTIES C_STANDARD 11 EXPORT_NAME StbImage POSITION_INDEPENDENT_CODE ON)
target_include_directories(ludus_stb_image SYSTEM PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>")
install(TARGETS ludus_stb_image EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(FILES LICENSE DESTINATION "${CMAKE_INSTALL_DATADIR}/Ludus/licenses" RENAME stb-LICENSE.txt)
