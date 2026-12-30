add_library(ludus_ui STATIC src/context.cpp src/text_edit.cpp src/virtual_list.cpp)
add_library(Ludus::Ui ALIAS ludus_ui)
set_target_properties(ludus_ui PROPERTIES EXPORT_NAME Ui)
target_sources(ludus_ui PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/ui/context.h
    include/ludus/ui/text_edit.h
    include/ludus/ui/virtual_list.hpp
    include/ludus/ui/cocoa_accessibility.h)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    target_sources(ludus_ui PRIVATE src/cocoa_accessibility.mm)
    set_target_properties(ludus_ui PROPERTIES OBJCXX_STANDARD 23 OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF)
    target_compile_options(ludus_ui PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc;-fno-objc-exceptions>)
    target_link_libraries(ludus_ui PRIVATE "-framework AppKit")
else()
    target_sources(ludus_ui PRIVATE src/cocoa_accessibility_stub.cpp)
endif()
target_link_libraries(ludus_ui PUBLIC Ludus::FoundationBase Ludus::FoundationStrings PRIVATE Ludus::FoundationContainers Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_ui)
install(TARGETS ludus_ui EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
# Opt-in source reader. Ui itself retains its small renderer-free dependency graph.
add_library(ludus_ui_authoring STATIC src/document.cpp)
add_library(Ludus::UiAuthoring ALIAS ludus_ui_authoring)
set_target_properties(ludus_ui_authoring PROPERTIES EXPORT_NAME UiAuthoring)
target_sources(ludus_ui_authoring PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/ui/document.hpp)
target_link_libraries(ludus_ui_authoring PUBLIC Ludus::Ui Ludus::FoundationContainers Ludus::Localization
    PRIVATE Ludus::FoundationParsingJson Ludus::FoundationMath)
ludus_apply_project_defaults(ludus_ui_authoring)
install(TARGETS ludus_ui_authoring EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(DIRECTORY "${PROJECT_SOURCE_DIR}/examples/ui-settings/" DESTINATION "${CMAKE_INSTALL_DATADIR}/Ludus/ui-settings"
    FILES_MATCHING PATTERN "*.hpp" PATTERN "*.cpp" PATTERN "*.json" PATTERN "CMakeLists.txt")
if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_ui_tests tests/context_tests.cpp tests/interaction_tests.cpp tests/document_tests.cpp tests/virtual_list_tests.cpp
        tests/scroll_headers_tests.cpp)
    target_include_directories(ludus_ui_tests PRIVATE "${PROJECT_SOURCE_DIR}/tools/ui-scroll-trials" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    add_dependencies(ludus_ui_tests ludus_localization_fixture)
    target_include_directories(ludus_ui_tests PRIVATE "${PROJECT_BINARY_DIR}/modules/localization/generated")
    target_link_libraries(ludus_ui_tests PRIVATE Ludus::UiAuthoring Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_ui_tests)
    ludus_enable_test_exceptions(ludus_ui_tests)
    add_test(NAME ludus_ui_tests COMMAND ludus_ui_tests)
    set_tests_properties(ludus_ui_tests PROPERTIES LABELS "unit;ui")
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        add_executable(ludus_ui_cocoa_accessibility_tests tests/cocoa_accessibility_tests.mm)
        set_target_properties(ludus_ui_cocoa_accessibility_tests PROPERTIES OBJCXX_STANDARD 23
            OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF)
        target_compile_options(ludus_ui_cocoa_accessibility_tests PRIVATE -fobjc-arc -fno-objc-exceptions)
        target_link_libraries(ludus_ui_cocoa_accessibility_tests PRIVATE Ludus::Ui Catch2::Catch2WithMain "-framework AppKit")
        ludus_apply_project_defaults(ludus_ui_cocoa_accessibility_tests)
        ludus_enable_test_exceptions(ludus_ui_cocoa_accessibility_tests)
        add_test(NAME ludus_ui_cocoa_accessibility_tests COMMAND ludus_ui_cocoa_accessibility_tests)
        set_tests_properties(ludus_ui_cocoa_accessibility_tests PROPERTIES LABELS "unit;ui" TIMEOUT 15)
    endif()
endif()

if(LUDUS_BUILD_TESTS AND NOT MSVC AND NOT LUDUS_ENABLE_ASAN AND NOT LUDUS_ENABLE_UBSAN AND NOT LUDUS_ENABLE_TSAN)
    add_executable(ludus_ui_allocation_tests tests/allocation_tests.cpp)
    target_link_libraries(ludus_ui_allocation_tests PRIVATE Ludus::Ui Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_ui_allocation_tests)
    ludus_enable_test_exceptions(ludus_ui_allocation_tests)
    add_test(NAME ludus_ui_allocation_tests COMMAND ludus_ui_allocation_tests)
    set_tests_properties(ludus_ui_allocation_tests PROPERTIES LABELS "unit;ui;alloc")
endif()
