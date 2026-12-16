add_library(ludus_procedural_character STATIC
    src/human_body.cpp
    src/human_body_evaluation.cpp
    src/human_body_model.cpp
    src/human_face.cpp
    src/human_face_evaluation.cpp
    src/human_face_model.cpp
    src/human_family.cpp
    src/human_mesh.cpp)
add_library(Ludus::ProceduralCharacter ALIAS ludus_procedural_character)
set_target_properties(ludus_procedural_character PROPERTIES EXPORT_NAME ProceduralCharacter)
target_sources(ludus_procedural_character PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/content/procedural/character/human_body.h
        include/ludus/content/procedural/character/human_face.h
        include/ludus/content/procedural/character/human_family.h)
target_link_libraries(ludus_procedural_character
    PUBLIC Ludus::ProceduralCore Ludus::FoundationMath
    PRIVATE Ludus::FoundationParsingJson)
ludus_apply_project_defaults(ludus_procedural_character)

install(TARGETS ludus_procedural_character EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(NOT CMAKE_CROSSCOMPILING)
    add_executable(ludus_inspect_human src/inspect_human.cpp)
    target_link_libraries(ludus_inspect_human PRIVATE Ludus::ProceduralCharacter Ludus::FoundationLogging)
    ludus_apply_project_defaults(ludus_inspect_human)
endif()

if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_procedural_character_tests tests/human_body_tests.cpp tests/human_face_tests.cpp tests/human_family_tests.cpp)
    target_link_libraries(ludus_procedural_character_tests PRIVATE Ludus::ProceduralCharacter Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_procedural_character_tests)
    ludus_enable_test_exceptions(ludus_procedural_character_tests)
    add_test(NAME ludus_procedural_character_tests COMMAND ludus_procedural_character_tests
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/tests/scenes/characters/neutral-human")
    set_tests_properties(ludus_procedural_character_tests PROPERTIES LABELS "unit;content;procedural" TIMEOUT 120)
endif()
