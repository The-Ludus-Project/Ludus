# Ludus::AnimationFormat: header-only LACL compressed clip contract shared by the
# cooker (Ludus::AnimationCook) and the runtime decoder (owned by neither).
add_library(ludus_animation_format INTERFACE)
add_library(Ludus::AnimationFormat ALIAS ludus_animation_format)
set_target_properties(ludus_animation_format PROPERTIES EXPORT_NAME AnimationFormat)
target_sources(ludus_animation_format INTERFACE FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/animation/format/compressed_clip.h)
target_link_libraries(ludus_animation_format INTERFACE Ludus::FoundationBase)
install(TARGETS ludus_animation_format EXPORT LudusTargets
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
