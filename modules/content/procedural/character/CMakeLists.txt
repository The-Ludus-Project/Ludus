add_library(ludus_procedural_character STATIC
    src/aquatic_family.cpp
    src/human_appearance.cpp
    src/human_appearance_model.cpp
    src/human_appearance_surface.cpp
    src/human_body.cpp
    src/human_body_evaluation.cpp
    src/human_body_model.cpp
    src/human_clearance.cpp
    src/human_dialogue.cpp
    src/human_face.cpp
    src/human_face_evaluation.cpp
    src/human_face_model.cpp
    src/human_family.cpp
    src/human_hair.cpp
    src/human_hair_choice.cpp
    src/human_hair_fit.cpp
    src/human_hair_model.cpp
    src/human_mesh.cpp
    src/human_motion.cpp
    src/human_motion_evaluation.cpp
    src/human_population.cpp
    src/human_population_assignment.cpp
    src/human_population_bytes.cpp
    src/human_rig.cpp
    src/human_rig_bytes.cpp
    src/human_rig_evaluation.cpp
    src/human_rig_model.cpp
    src/human_shape_choice.cpp
    src/human_slot_mesh.cpp
    src/human_wardrobe.cpp
    src/human_wardrobe_fit.cpp)
add_library(Ludus::ProceduralCharacter ALIAS ludus_procedural_character)
set_target_properties(ludus_procedural_character PROPERTIES EXPORT_NAME ProceduralCharacter)
target_sources(ludus_procedural_character PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES
        include/ludus/content/procedural/character/aquatic_family.h
        include/ludus/content/procedural/character/human_appearance.h
        include/ludus/content/procedural/character/human_body.h
        include/ludus/content/procedural/character/human_dialogue.h
        include/ludus/content/procedural/character/human_face.h
        include/ludus/content/procedural/character/human_family.h
        include/ludus/content/procedural/character/human_hair.h
        include/ludus/content/procedural/character/human_hair_choice.h
        include/ludus/content/procedural/character/human_motion.h
        include/ludus/content/procedural/character/human_population.h
        include/ludus/content/procedural/character/human_rig.h
        include/ludus/content/procedural/character/human_shape_choice.h
        include/ludus/content/procedural/character/human_wardrobe.h)
target_link_libraries(ludus_procedural_character
    PUBLIC Ludus::ProceduralSpatial Ludus::ProceduralCore Ludus::Animation Ludus::FoundationMath
    PRIVATE Ludus::FoundationParsingJson)
ludus_apply_project_defaults(ludus_procedural_character)

install(TARGETS ludus_procedural_character EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(NOT CMAKE_CROSSCOMPILING)
    add_executable(ludus_inspect_human src/inspect_human.cpp src/inspect_human_rig.cpp src/inspect_dialogue.cpp)
    target_link_libraries(ludus_inspect_human PRIVATE Ludus::ProceduralCharacter Ludus::FoundationLogging)
    ludus_apply_project_defaults(ludus_inspect_human)
    # Cooks an appearance and writes the glTF, textures and record that World imports.
    add_executable(ludus_export_human src/export_files.cpp src/export_hair.cpp src/export_human.cpp src/human_export.cpp
        "$<TARGET_OBJECTS:ludus_png_encoder>")
    target_include_directories(ludus_export_human PRIVATE "${PROJECT_SOURCE_DIR}/modules/content/png/src")
    target_link_libraries(ludus_export_human PRIVATE Ludus::ProceduralCharacter Ludus::FoundationLogging
        Ludus::FoundationParsingJson)
    ludus_apply_project_defaults(ludus_export_human)
endif()

if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/sdk_consumer/human_wardrobe" human_wardrobe)
    # The H3 atlas layout, maps and surface manifest are generated from the H0 mesh; stale output fails here.
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    set(ludus_human_surface_generator
        "${PROJECT_SOURCE_DIR}/tests/scenes/characters/neutral-human/generate_surfaces.py")
    add_custom_target(ludus_generate_human_surfaces
        COMMAND "${Python3_EXECUTABLE}" -B "${ludus_human_surface_generator}"
        COMMENT "Regenerating the neutral human's surface layout and maps"
        VERBATIM)
    add_test(NAME ludus_human_surfaces_current
        COMMAND "${Python3_EXECUTABLE}" -B "${ludus_human_surface_generator}" --check)
    set_tests_properties(ludus_human_surfaces_current PROPERTIES
        LABELS "unit;content;procedural;generated-source" TIMEOUT 120)
    add_test(NAME ludus_human_dialogue
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/dialogue_preview.py"
            "$<TARGET_FILE:ludus_inspect_human>" "${PROJECT_SOURCE_DIR}/tests/scenes/characters/neutral-human")
    set_tests_properties(ludus_human_dialogue PROPERTIES LABELS "unit;content;procedural" TIMEOUT 60)
    # The H4 hair library, its parts and strand maps are generated from the H3 surface; stale output fails here.
    set(ludus_human_hair_generator "${PROJECT_SOURCE_DIR}/tests/scenes/characters/neutral-human/generate_hair.py")
    add_custom_target(ludus_generate_human_hair
        COMMAND "${Python3_EXECUTABLE}" -B "${ludus_human_hair_generator}"
        COMMENT "Regenerating the neutral human's hair library"
        VERBATIM)
    add_test(NAME ludus_human_hair_current
        COMMAND "${Python3_EXECUTABLE}" -B "${ludus_human_hair_generator}" --check)
    set_tests_properties(ludus_human_hair_current PROPERTIES
        LABELS "unit;content;procedural;generated-source" TIMEOUT 120)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_procedural_character_tests
        tests/aquatic_family_tests.cpp
        tests/human_appearance_tests.cpp
        tests/human_body_tests.cpp
        tests/human_face_tests.cpp
        tests/human_family_tests.cpp
        tests/human_hair_choice_tests.cpp
        tests/human_hair_tests.cpp
        tests/human_motion_tests.cpp
        tests/human_population_tests.cpp
        tests/human_rig_tests.cpp
        tests/human_shape_choice_tests.cpp)
    target_link_libraries(ludus_procedural_character_tests PRIVATE Ludus::ProceduralCharacter Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_procedural_character_tests)
    ludus_enable_test_exceptions(ludus_procedural_character_tests)
    # Population replay cooks several complete rosters. Give it and hair their own deadlines.
    add_test(NAME ludus_procedural_character_tests COMMAND ludus_procedural_character_tests "~[hair]~[population]"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/tests/scenes/characters/neutral-human")
    add_test(NAME ludus_human_hair_tests COMMAND ludus_procedural_character_tests "[hair]"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/tests/scenes/characters/neutral-human")
    add_test(NAME ludus_human_population_tests COMMAND ludus_procedural_character_tests "[population]"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/tests/scenes/characters/neutral-human")
    set_tests_properties(ludus_procedural_character_tests ludus_human_population_tests PROPERTIES
        LABELS "unit;content;procedural" TIMEOUT 120)
    # ASan and UBSan run the hair cases about 10 times slower: 13 s became 131-213 s on a laptop
    # whose development run takes almost twice as long as the pull request runner's (7 s).
    set(human_hair_timeout_seconds 120)
    if(LUDUS_ENABLE_ASAN OR LUDUS_ENABLE_UBSAN)
        set(human_hair_timeout_seconds 300)
    endif()
    set_tests_properties(ludus_human_hair_tests PROPERTIES
        LABELS "unit;content;procedural" TIMEOUT ${human_hair_timeout_seconds})
    # The H5 rig, skin and motion documents are generated from the neutral mesh.
    add_custom_target(ludus_generate_human_rig
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/scenes/characters/neutral-human/generate_rig.py"
        VERBATIM)
    add_test(NAME ludus_human_rig_current
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/scenes/characters/neutral-human/generate_rig.py" --check)
    set_tests_properties(ludus_human_rig_current PROPERTIES LABELS "content;procedural;generated-source" TIMEOUT 30)
    # The manual observation path and native H5 gate need no media decoder or recording.
    add_test(NAME ludus_body_take
        COMMAND "${CMAKE_COMMAND}" -E env "LUDUS_INSPECT_HUMAN=$<TARGET_FILE:ludus_inspect_human>"
            "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tools/phone-capture/test_body.py")
    set_tests_properties(ludus_body_take PROPERTIES LABELS "unit;content;procedural" TIMEOUT 60)
    add_test(NAME ludus_face_take
        COMMAND "${CMAKE_COMMAND}" -E env "LUDUS_INSPECT_HUMAN=$<TARGET_FILE:ludus_inspect_human>"
            "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tools/phone-capture/test_face.py")
    set_tests_properties(ludus_face_take PROPERTIES LABELS "unit;content;procedural" TIMEOUT 120)
endif()
