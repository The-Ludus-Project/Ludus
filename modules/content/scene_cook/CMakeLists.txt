set(ludus_scene_cook_importer_files
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ludus/content/scene_cook/best_effort_import.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ludus/content/scene_cook/limits.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ludus/content/scene_cook/scene_cook.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bundle_trailers.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/scene_cook.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/python_compat.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/python_compat.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/python_json.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/python_json.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/authored_lighting.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/authored_lighting.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/best_effort_import.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/budget_planner.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/budget_planner.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/byte_source.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/decimal_number.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/decimal_number.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/environment_sun.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/environment_sun.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/front_end_support.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/front_end_support.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/import_diagnostics.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/import_diagnostics.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/imported_objects.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/imported_objects.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/mesh_compaction.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/mesh_compaction.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/name_index.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/name_index.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/parallel_tasks.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/parallel_tasks.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/scene_ir.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/source_resolver.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/source_resolver.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/tangent_generation.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/tangent_generation.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/texture_decode_queue.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/texture_decode_queue.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/transform_utilities.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/transform_utilities.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/gltf/gltf_reader.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/gltf/node_metadata.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/image/exr_reader.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/image/image_filter.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/image/image_reader.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/ludus/ludus_scene_reader.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/obj/obj_reader.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/pbrt/pbrt_parser.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/pbrt/pbrt_tokenizer.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/pbrt/ply_reader.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/pbrt/shape_tessellation.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/pbrt/spectrum_tables.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importers/voxel/voxel_reader.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/source_reconciliation.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/source_reconciliation.h")
set(ludus_scene_cook_publisher_files
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ludus/content/scene_cook/asset_publication.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/ludus/content/scene_cook/scene_assets.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/asset_publication.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/asset_store.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/asset_store.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/scene_assets.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/scene_import_cache.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/scene_import_cache.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/uuid.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/uuid.h")
set(ludus_scene_cook_digests_header "${CMAKE_CURRENT_BINARY_DIR}/generated/scene_import_digests.h")
add_custom_command(
    OUTPUT "${ludus_scene_cook_digests_header}"
    COMMAND "${CMAKE_COMMAND}"
        "-DOUTPUT_FILE=${ludus_scene_cook_digests_header}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DIMPORTER_FILES=${ludus_scene_cook_importer_files}"
        "-DPUBLISHER_FILES=${ludus_scene_cook_publisher_files}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_import_digests.cmake"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_import_digests.cmake"
        ${ludus_scene_cook_importer_files}
        ${ludus_scene_cook_publisher_files}
    COMMENT "Generating scene-import derived-data cache code digests"
    VERBATIM)

add_library(ludus_scene_cook STATIC
    src/static_groom.cpp
    src/scene_cook.cpp src/asset_publication.cpp src/asset_store.cpp src/scene_assets.cpp src/scene_import_cache.cpp src/python_compat.cpp src/python_json.cpp src/native_files.cpp src/uuid.cpp
    src/importers/import_diagnostics.cpp src/importers/decimal_number.cpp src/importers/transform_utilities.cpp
    src/importers/pbrt/pbrt_tokenizer.cpp src/importers/pbrt/ply_reader.cpp
    src/importers/pbrt/pbrt_parser.cpp src/importers/pbrt/shape_tessellation.cpp src/importers/pbrt/spectrum_tables.cpp
    src/importers/budget_planner.cpp src/importers/best_effort_import.cpp src/importers/authored_lighting.cpp
    src/importers/environment_sun.cpp
    src/importers/image/image_reader.cpp src/importers/image/image_filter.cpp src/importers/image/exr_reader.cpp src/importers/source_resolver.cpp
    src/importers/front_end_support.cpp src/importers/obj/obj_reader.cpp src/importers/ludus/ludus_scene_reader.cpp src/importers/voxel/voxel_reader.cpp src/importers/tangent_generation.cpp
    src/importers/name_index.cpp src/importers/mesh_compaction.cpp src/importers/gltf/gltf_reader.cpp src/importers/gltf/node_metadata.cpp src/importers/imported_objects.cpp
    src/source_reconciliation.cpp src/importers/texture_decode_queue.cpp
    src/importers/parallel_tasks.cpp src/file_digests.cpp
    "${ludus_scene_cook_digests_header}")
target_include_directories(ludus_scene_cook PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
add_library(Ludus::SceneCook ALIAS ludus_scene_cook)
set_target_properties(ludus_scene_cook PROPERTIES EXPORT_NAME SceneCook)
target_sources(ludus_scene_cook PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include
    FILES include/ludus/content/scene_cook/static_groom.h
    include/ludus/content/scene_cook/asset_publication.h include/ludus/content/scene_cook/scene_cook.h include/ludus/content/scene_cook/scene_assets.h
    include/ludus/content/scene_cook/best_effort_import.h include/ludus/content/scene_cook/limits.h)
target_link_libraries(ludus_scene_cook
    PUBLIC Ludus::Content Ludus::FoundationParsingJson Ludus::FoundationGeometry Ludus::FoundationContainers Ludus::FoundationIdentity Ludus::FoundationStrings
    PRIVATE Ludus::GameplayCamera Ludus::PhysicalCameraSource Ludus::SceneFormat Ludus::SceneSource Ludus::ContentVoxel Ludus::FoundationMath Ludus::FoundationHash Ludus::FoundationThreading ludus_stb_image ludus_mikktspace)
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    # Win32 file operations; the POSIX ones in native_files.cpp compile out.
    target_sources(ludus_scene_cook PRIVATE src/native_files_windows.cpp)
endif()
# Byte identity with the float64 reference requires unfused IEEE arithmetic.
# MSVC's /fp:precise emits no contractions unless /fp:contract is also given.
target_compile_options(ludus_scene_cook PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-ffp-contract=off>
    $<$<CXX_COMPILER_ID:MSVC>:/fp:precise>)
ludus_apply_project_defaults(ludus_scene_cook)
install(TARGETS ludus_scene_cook EXPORT LudusTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

# The CLI and golden tests need native file access (Linux, macOS and Windows hosts).
if(EMSCRIPTEN OR NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
    return()
endif()

# Developer tool; built in the tree, not part of the installed SDK.
add_executable(ludus_cook
    tool/ludus_cook.cpp
    tool/biome_command.cpp
    tool/biome_command_io.cpp
    tool/biome_classify_command.cpp
    tool/environment_inputs.cpp
    tool/habitat_command.cpp
    tool/kit_command.cpp
    tool/pack_command.cpp
    tool/sprite_command.cpp
    tool/tool_output.cpp)
set_target_properties(ludus_cook PROPERTIES OUTPUT_NAME ludus-cook)
# The CLI supplies operating-system entropy for new UUIDs; the entropy target
# avoids linking Platform's window backends into a command-line tool.
# `sprites` decodes its sheet with the importers' private image reader.
target_include_directories(ludus_cook PRIVATE src)
target_link_libraries(ludus_cook PRIVATE Ludus::SpriteAtlasWriter Ludus::SceneFormat Ludus::SceneCook Ludus::ContentIdentity Ludus::FoundationThreading Ludus::PlatformEntropy
    Ludus::EnvironmentPack Ludus::ProceduralBiome Ludus::ProceduralEnvironment Ludus::ContentTerrain Ludus::TerrainFormat Ludus::WeatherFormat
    Ludus::FoundationMath Ludus::FoundationParsingJson Ludus::FoundationStrings)
if(WIN32)
    # CommandLineToArgvW supplies UTF-8 arguments on Windows.
    target_link_libraries(ludus_cook PRIVATE shell32)
endif()
ludus_apply_project_defaults(ludus_cook)

# The World demo's atlases are checked in, so an installed-SDK build of the sample needs no cook step. Regenerate them
# after changing a sheet, a recipe or the LUSPR writer; the checks below reject a stale one.
if(LUDUS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    set(ludus_sprite_sheet_root "${PROJECT_SOURCE_DIR}/apps/world_demo")
    add_custom_target(ludus_generate_world_demo_sprites
        COMMAND ludus_cook sprites "${ludus_sprite_sheet_root}" sprites/actor.sprites.json sprites/actor.luspr
        COMMAND ludus_cook sprites "${ludus_sprite_sheet_root}"
            tests/sprites/marker.sprites.json tests/sprites/marker.luspr
        COMMENT "Cooking the World demo's sprite atlases"
        VERBATIM)
    add_test(NAME ludus_world_demo_actor_sprites_current
        COMMAND ludus_cook sprites "${ludus_sprite_sheet_root}" sprites/actor.sprites.json sprites/actor.luspr --check)
    add_test(NAME ludus_world_demo_marker_sprites_current
        COMMAND ludus_cook sprites "${ludus_sprite_sheet_root}"
            tests/sprites/marker.sprites.json tests/sprites/marker.luspr --check)
    set_tests_properties(ludus_world_demo_actor_sprites_current ludus_world_demo_marker_sprites_current PROPERTIES
        LABELS "unit;content;generated-source" TIMEOUT 30)
endif()

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_test(NAME ludus_scene_bundle_tests
        COMMAND Python3::Interpreter "${PROJECT_SOURCE_DIR}/tests/scenes/specular_transport/prepare.py"
            --cook "$<TARGET_FILE:ludus_cook>")
    set_tests_properties(ludus_scene_bundle_tests PROPERTIES LABELS "unit;content")
    # Headless EG1 biome workflow (check, canonical format, schema upgrade and digests) and EG2 classification,
    # inspection and WB08 habitat plans of the terrain and climates that the fixture tool cooks.
    add_executable(ludus_biome_cli_fixtures tests/biome_cli_fixtures.cpp)
    target_link_libraries(ludus_biome_cli_fixtures PRIVATE Ludus::Content Ludus::ContentTerrain Ludus::ContentWeather)
    ludus_apply_project_defaults(ludus_biome_cli_fixtures)
    add_test(NAME ludus_biome_cli_tests
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/biome_cli_tests.py")
    set_tests_properties(ludus_biome_cli_tests PROPERTIES LABELS "unit;content;procedural" TIMEOUT 120
        ENVIRONMENT "LUDUS_COOK=$<TARGET_FILE:ludus_cook>;LUDUS_BIOME_CLI_FIXTURES=$<TARGET_FILE:ludus_biome_cli_fixtures>;LUDUS_BIOME_MODULE=${PROJECT_SOURCE_DIR}/modules/content/procedural/biome")

    # H3 human export through ludus_export_human, then `ludus-cook scene import` of a pigment-only edit.
    add_test(NAME ludus_human_export_tests
        COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/human_export_tests.py")
    set_tests_properties(ludus_human_export_tests PROPERTIES LABELS "unit;content;procedural" TIMEOUT 180
        ENVIRONMENT "LUDUS_COOK=$<TARGET_FILE:ludus_cook>;LUDUS_EXPORT_HUMAN=$<TARGET_FILE:ludus_export_human>;LUDUS_CHARACTER_SCENES=${PROJECT_SOURCE_DIR}/tests/scenes/characters")

    # Headless LA4 pack workflow: library check, resolution, installation, rejection and override.
    add_test(NAME ludus_environment_pack_cli_tests
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/environment_pack_cli_tests.py")
    set_tests_properties(ludus_environment_pack_cli_tests PROPERTIES LABELS "unit;content;procedural" TIMEOUT 120
        ENVIRONMENT "LUDUS_COOK=$<TARGET_FILE:ludus_cook>;LUDUS_BIOME_CLI_FIXTURES=$<TARGET_FILE:ludus_biome_cli_fixtures>;LUDUS_ENVIRONMENT_PACK_MODULE=${PROJECT_SOURCE_DIR}/modules/content/environment_pack")

    add_executable(ludus_scene_cook_tests tests/scene_cook_tests.cpp)
    target_include_directories(ludus_scene_cook_tests PRIVATE src)
    target_compile_definitions(ludus_scene_cook_tests PRIVATE
        LUDUS_SCENE_GOLDENS_DIR="${PROJECT_SOURCE_DIR}/tests/goldens/scene_pipeline")
    target_link_libraries(ludus_scene_cook_tests PRIVATE Ludus::FoundationTime
        Ludus::SceneCook Ludus::FoundationMath Ludus::FoundationParsingJson Ludus::FoundationStrings ludus_test_files Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_scene_cook_tests)
    ludus_enable_test_exceptions(ludus_scene_cook_tests)
    add_test(NAME ludus_scene_cook_tests COMMAND ludus_scene_cook_tests)
    set_tests_properties(ludus_scene_cook_tests PROPERTIES LABELS "unit;content;goldens")

    add_executable(ludus_scene_assets_tests tests/scene_assets_tests.cpp tests/asset_publication_tests.cpp
        tests/scene_import_cache_tests.cpp
        tests/source_reimport_tests.cpp
        tests/reference_emitter_tests.cpp)
    target_include_directories(ludus_scene_assets_tests PRIVATE src)
    target_compile_definitions(ludus_scene_assets_tests PRIVATE
        LUDUS_SCENE_GOLDENS_DIR="${PROJECT_SOURCE_DIR}/tests/goldens/scene_pipeline"
        LUDUS_SCENE_IMPORT_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    target_link_libraries(ludus_scene_assets_tests PRIVATE
        Ludus::SceneCook Ludus::Resources Ludus::FoundationParsingJson Ludus::FoundationStrings
        Ludus::FoundationThreading ludus_test_files Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_scene_assets_tests)
    ludus_enable_test_exceptions(ludus_scene_assets_tests)
    add_test(NAME ludus_scene_assets_tests COMMAND ludus_scene_assets_tests)
    set_tests_properties(ludus_scene_assets_tests PROPERTIES LABELS "unit;content;goldens")
endif()

if(LUDUS_BUILD_TESTS)
    add_executable(ludus_best_effort_import_tests tests/best_effort_import_tests.cpp tests/mesh_compaction_tests.cpp)
    target_include_directories(ludus_best_effort_import_tests PRIVATE src)
    target_link_libraries(ludus_best_effort_import_tests PRIVATE
        Ludus::GameplayCamera Ludus::SceneCook Ludus::SceneFormat Ludus::Resources Ludus::FoundationMath Ludus::FoundationStrings
        ludus_test_files Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_best_effort_import_tests)
    ludus_enable_test_exceptions(ludus_best_effort_import_tests)
    add_test(NAME ludus_best_effort_import_tests COMMAND ludus_best_effort_import_tests)
    set_tests_properties(ludus_best_effort_import_tests PROPERTIES LABELS "unit;content")
endif()

if(LUDUS_BUILD_TESTS)
    add_executable(ludus_scene_import_tests
        tests/image_decoder_tests.cpp tests/obj_import_tests.cpp tests/gltf_import_tests.cpp tests/tangent_tests.cpp
        tests/texture_decode_tests.cpp tests/file_digest_tests.cpp tests/ludus_scene_import_tests.cpp
        tests/voxel_import_tests.cpp tests/environment_sun_tests.cpp)
    target_include_directories(ludus_scene_import_tests PRIVATE src)
    target_compile_definitions(ludus_scene_import_tests PRIVATE
        LUDUS_SCENE_IMPORT_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LUDUS_TEST_SCENES_DIR="${PROJECT_SOURCE_DIR}/tests/scenes")
    target_link_libraries(ludus_scene_import_tests PRIVATE
        Ludus::GameplayCamera Ludus::SceneCook Ludus::SceneFormat Ludus::Resources Ludus::FoundationMath Ludus::FoundationStrings
        Ludus::FoundationThreading Ludus::ContentVoxel ludus_voxel_golden_corpus ludus_test_files Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_scene_import_tests)
    ludus_enable_test_exceptions(ludus_scene_import_tests)
    add_test(NAME ludus_scene_import_tests COMMAND ludus_scene_import_tests)
    set_tests_properties(ludus_scene_import_tests PROPERTIES LABELS "unit;content")
endif()

# libFuzzer targets over the best-effort readers and image decoders (native Clang only).
option(LUDUS_BUILD_SCENE_COOK_FUZZERS "Build the instrumented best-effort importer fuzz target" OFF)
if(LUDUS_BUILD_SCENE_COOK_FUZZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "Scene cook fuzzing requires native Clang/libFuzzer")
    endif()
    # Coverage-guide the readers themselves, not only the fuzz entry points.
    target_compile_options(ludus_scene_cook PRIVATE -fsanitize=fuzzer-no-link)
    add_executable(ludus_scene_cook_pbrt_fuzzer tests/pbrt_fuzzer.cpp)
    target_include_directories(ludus_scene_cook_pbrt_fuzzer PRIVATE src)
    target_link_libraries(ludus_scene_cook_pbrt_fuzzer PRIVATE Ludus::GameplayCamera Ludus::SceneCook Ludus::FoundationMath)
    ludus_apply_project_defaults(ludus_scene_cook_pbrt_fuzzer)
    target_compile_options(ludus_scene_cook_pbrt_fuzzer PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_options(ludus_scene_cook_pbrt_fuzzer PRIVATE -fsanitize=fuzzer,address,undefined)

    # glTF/GLB and OBJ front-ends, HDR/EXR/JPEG decoders and tangent generation.
    add_executable(ludus_scene_cook_import_fuzzer tests/scene_import_fuzzer.cpp)
    target_include_directories(ludus_scene_cook_import_fuzzer PRIVATE src)
    target_link_libraries(ludus_scene_cook_import_fuzzer PRIVATE Ludus::GameplayCamera Ludus::SceneCook Ludus::FoundationMath)
    ludus_apply_project_defaults(ludus_scene_cook_import_fuzzer)
    target_compile_options(ludus_scene_cook_import_fuzzer PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_options(ludus_scene_cook_import_fuzzer PRIVATE -fsanitize=fuzzer,address,undefined)
endif()
