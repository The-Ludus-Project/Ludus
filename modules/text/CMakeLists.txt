# Ludus::Text — CPU font bytes/faces, UTF-8 validation, HarfBuzz shaping,
# FreeType metrics/rasterization. See .kiro/specs/text-font-rendering/design.md.
#
# FreeType (2.15.0) and HarfBuzz (14.5.1) are PRIVATE dependencies: their types
# never appear in a public header, and their headers are consumed as system
# includes (Conan marks them SYSTEM) so the project warning/tidy policy is not
# applied to vendored code (requirement T15, design section 2).

if(NOT EMSCRIPTEN)
    find_package(freetype CONFIG REQUIRED)
    find_package(harfbuzz CONFIG REQUIRED)

    # Integration correction (recorded in the F0 evidence): the FreeType
    # ConanCenter package consumed in this environment does not propagate its
    # `include/freetype2` directory through the imported target's interface include
    # dirs (the generated `freetype_INCLUDE_DIRS_*` is empty even though the recipe
    # appends it). FreeType headers live at `<pkg>/include/freetype2/ft2build.h`.
    # Resolve that directory robustly via find_path, seeded with the per-config
    # package folder Conan does record, and attach it as a SYSTEM include so vendor
    # headers stay outside the project warning/tidy policy.
    set(_ludus_ft_hints "")
    foreach(_cfg RELWITHDEBINFO DEBUG RELEASE MINSIZEREL "")
        if(_cfg STREQUAL "")
            set(_var freetype_PACKAGE_FOLDER)
        else()
            set(_var freetype_PACKAGE_FOLDER_${_cfg})
        endif()
        if(DEFINED ${_var})
            list(APPEND _ludus_ft_hints "${${_var}}/include/freetype2" "${${_var}}/include")
        endif()
    endforeach()
    find_path(LUDUS_FREETYPE_INCLUDE_DIR
        NAMES ft2build.h
        HINTS ${_ludus_ft_hints}
        NO_DEFAULT_PATH
    )
    if(NOT LUDUS_FREETYPE_INCLUDE_DIR)
        message(FATAL_ERROR "Ludus::Text could not locate ft2build.h from the FreeType package")
    endif()
endif()

add_library(ludus_text STATIC)
add_library(Ludus::Text ALIAS ludus_text)

set_target_properties(ludus_text PROPERTIES
    OUTPUT_NAME ludus_text
    EXPORT_NAME Text
)

target_sources(ludus_text
    PRIVATE
        src/status.cpp
        src/utf8.cpp
        src/font_system.cpp
        src/raster_layout.cpp
    PUBLIC
        FILE_SET public_headers
        TYPE HEADERS
        BASE_DIRS include
        FILES
            include/ludus/text/status.h
            include/ludus/text/font_system.h
)

target_include_directories(ludus_text PRIVATE src)

target_link_libraries(ludus_text
    PUBLIC
        Ludus::FoundationBase
    PRIVATE
        Ludus::FoundationContainers
        Ludus::FoundationLogging
)

if(EMSCRIPTEN)
    enable_language(C)
    include("${PROJECT_SOURCE_DIR}/cmake/WebTextDependencies.cmake")
    ludus_prepare_web_text()
    target_link_libraries(ludus_text PRIVATE "$<BUILD_INTERFACE:harfbuzz>" "$<BUILD_INTERFACE:freetype>"
        "$<INSTALL_INTERFACE:LudusWebTextHarfBuzz>")
    install(FILES "$<TARGET_FILE:harfbuzz>" "$<TARGET_FILE:freetype>"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/Ludus/text")
    install(FILES "${LUDUS_WEB_FREETYPE_LICENSE}" "${LUDUS_WEB_HARFBUZZ_LICENSE}"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/Ludus/licenses/Text")
else()
    target_include_directories(ludus_text SYSTEM PRIVATE "${LUDUS_FREETYPE_INCLUDE_DIR}")
    target_link_libraries(ludus_text PRIVATE Freetype::Freetype harfbuzz::harfbuzz)
endif()

if(LUDUS_BUILD_UNICODE)
    target_sources(ludus_text PRIVATE src/paragraph.cpp)
    target_sources(ludus_text PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
        include/ludus/text/paragraph.h)
    target_link_libraries(ludus_text PRIVATE Ludus::FoundationMath Ludus::Unicode
        "$<BUILD_INTERFACE:ludus_unicode_internal>")
endif()

if(APPLE)
    # The pinned HarfBuzz archive enables CoreText on Apple; its local Conan
    # metadata does not yet export the static archive's system framework closure.
    target_link_libraries(ludus_text PRIVATE
        "-framework CoreText" "-framework CoreGraphics" "-framework CoreFoundation")
endif()

ludus_apply_project_defaults(ludus_text)

install(TARGETS ludus_text
    EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)

    add_executable(ludus_text_tests)
    target_sources(ludus_text_tests
        PRIVATE
            tests/utf8_tests.cpp
            tests/shaping_tests.cpp
            tests/rasterization_tests.cpp
            tests/lifetime_tests.cpp
            tests/audit_tests.cpp
            tests/untrusted_font_tests.cpp
    )
    target_include_directories(ludus_text_tests PRIVATE src tests)
    # Fixture font locations are injected so tests load real packaged bytes
    # without a system-font or network assumption.
    target_compile_definitions(ludus_text_tests PRIVATE
        LUDUS_TEXT_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
    )
    target_link_libraries(ludus_text_tests
        PRIVATE
            Ludus::Text
            Ludus::FoundationContainers
            Catch2::Catch2WithMain
    )
    ludus_apply_project_defaults(ludus_text_tests)
    ludus_enable_test_exceptions(ludus_text_tests)
    add_test(NAME ludus_text_tests COMMAND ludus_text_tests)
    set_tests_properties(ludus_text_tests PROPERTIES LABELS "unit;text" TIMEOUT 120)

    # Allocation-failure injection replaces the aligned nothrow operator new used
    # by Ludus Array storage. It runs only without sanitizers, whose runtimes
    # provide their own allocation functions.
    if(NOT LUDUS_ENABLE_ASAN AND NOT LUDUS_ENABLE_UBSAN AND NOT LUDUS_ENABLE_TSAN)
        add_executable(ludus_text_alloc_tests)
        target_sources(ludus_text_alloc_tests PRIVATE tests/allocation_failure_tests.cpp)
        target_include_directories(ludus_text_alloc_tests PRIVATE tests)
        target_compile_definitions(ludus_text_alloc_tests PRIVATE
            LUDUS_TEXT_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        )
        target_link_libraries(ludus_text_alloc_tests
            PRIVATE
                Ludus::Text
                Ludus::FoundationContainers
                Catch2::Catch2WithMain
        )
        ludus_apply_project_defaults(ludus_text_alloc_tests)
        ludus_enable_test_exceptions(ludus_text_alloc_tests)
        add_test(NAME ludus_text_alloc_tests COMMAND ludus_text_alloc_tests)
        set_tests_properties(ludus_text_alloc_tests PROPERTIES LABELS "unit;text;alloc" TIMEOUT 120)
    endif()
endif()

if(LUDUS_BUILD_UNICODE AND (LUDUS_BUILD_TESTS OR EMSCRIPTEN))
    add_executable(ludus_text_paragraph_probe tests/paragraph_probe.cpp)
    target_link_libraries(ludus_text_paragraph_probe PRIVATE Ludus::Text Ludus::Unicode Ludus::FoundationContainers)
    ludus_apply_project_defaults(ludus_text_paragraph_probe)
    if(EMSCRIPTEN)
        set_target_properties(ludus_text_paragraph_probe PROPERTIES OUTPUT_NAME paragraph-probe SUFFIX ".js")
        target_compile_definitions(ludus_text_paragraph_probe PRIVATE LUDUS_TEXT_FIXTURE_DIR="/fonts")
        target_link_options(ludus_text_paragraph_probe PRIVATE
            -sENVIRONMENT=web,node -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1)
        foreach(font IN ITEMS NotoSans-Regular.ttf NotoSansArabic-Regular.ttf NotoSansKR-Subset-Regular.ttf
                NotoSansHebrew-VF.ttf NotoSansDevanagari-VF.ttf NotoSansThai-VF.ttf)
            set(font_file "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/${font}")
            target_link_options(ludus_text_paragraph_probe PRIVATE "SHELL:--embed-file \"${font_file}@/fonts/${font}\"")
            set_property(TARGET ludus_text_paragraph_probe APPEND PROPERTY LINK_DEPENDS "${font_file}")
        endforeach()
        configure_file(tests/paragraph-probe.html paragraph-probe.html COPYONLY)
    else()
        target_compile_definitions(ludus_text_paragraph_probe PRIVATE
            LUDUS_TEXT_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    endif()
    add_test(NAME ludus_text_paragraph_probe COMMAND ludus_text_paragraph_probe)
    set_tests_properties(ludus_text_paragraph_probe PROPERTIES LABELS "text;localization" TIMEOUT 60)
endif()
