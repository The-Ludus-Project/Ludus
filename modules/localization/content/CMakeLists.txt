add_library(ludus_localization_content STATIC src/localized_content.cpp)
add_library(Ludus::LocalizationContent ALIAS ludus_localization_content)
set_target_properties(ludus_localization_content PROPERTIES EXPORT_NAME LocalizationContent)
target_sources(ludus_localization_content PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/localization/content/localized_content.hpp)
target_link_libraries(ludus_localization_content PUBLIC Ludus::Localization Ludus::Content
    PRIVATE Ludus::FoundationParsingJson)
ludus_apply_project_defaults(ludus_localization_content)
install(TARGETS ludus_localization_content EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
