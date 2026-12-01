# Ludus::AnimationCook: offline ACL compression of reference clips into LACL packages.
# Tooling, not evaluation: it links the runtime only to admit its own output.
add_library(ludus_animation_cook STATIC src/compressed_clip_cook.cpp)
add_library(Ludus::AnimationCook ALIAS ludus_animation_cook)
set_target_properties(ludus_animation_cook PROPERTIES EXPORT_NAME AnimationCook)
target_sources(ludus_animation_cook PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/animation/cook/compressed_clip_cook.hpp)
target_link_libraries(ludus_animation_cook PUBLIC Ludus::Animation Ludus::AnimationFormat Ludus::FoundationContainers
    PRIVATE $<BUILD_INTERFACE:ludus_acl>)
ludus_apply_project_defaults(ludus_animation_cook)
install(TARGETS ludus_animation_cook EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
