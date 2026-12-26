add_executable(ludus_browser_audio main.cpp content.cpp)
set_target_properties(ludus_browser_audio PROPERTIES
    OUTPUT_NAME browser-audio
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/package")
target_link_libraries(ludus_browser_audio PRIVATE Ludus::AudioContent)
ludus_apply_project_defaults(ludus_browser_audio)
set(browser_audio_host "${PROJECT_SOURCE_DIR}/modules/audio/src/browser/host.js")
set(browser_audio_imports "${PROJECT_SOURCE_DIR}/modules/audio/src/browser/imports.js")
target_link_options(ludus_browser_audio PRIVATE
    -g0 -g2
    "$<$<BOOL:${LUDUS_WARNINGS_AS_ERRORS}>:-Werror>"
    "-sWASM_WORKERS=1"
    "-sAUDIO_WORKLET=1"
    "-sAUDIO_WORKLET_SUPPORT_AUDIO_PARAMS=0"
    "-sENVIRONMENT=web,worker,worklet"
    "-sALLOW_MEMORY_GROWTH=0"
    "-sINITIAL_MEMORY=256MB"
    "-sSTACK_SIZE=1MB"
    "-sABORTING_MALLOC=0"
    "-sSTACK_OVERFLOW_CHECK=2"
    "-sTEXTDECODER=1"
    "-sEXPORTED_FUNCTIONS=['_main','_realloc','_free','_emscripten_get_sbrk_ptr']"
    "-sEXPORTED_RUNTIME_METHODS=['HEAPU8','HEAPF32','UTF8ToString']"
    "SHELL:--post-js \"${browser_audio_host}\""
    "SHELL:--js-library \"${browser_audio_imports}\"")
set_property(TARGET ludus_browser_audio APPEND PROPERTY LINK_DEPENDS "${browser_audio_host}" "${browser_audio_imports}")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(browser_audio_packager "${PROJECT_SOURCE_DIR}/scripts/python/browser_audio_package.py")
set(browser_audio_toolchain "${PROJECT_SOURCE_DIR}/config/web_toolchain.json")
set(browser_audio_package "${CMAKE_CURRENT_BINARY_DIR}/package")
get_filename_component(emscripten_directory "${CMAKE_CXX_COMPILER}" DIRECTORY)
set(emscripten_license "${emscripten_directory}/LICENSE")
add_custom_command(
    OUTPUT "${browser_audio_package}/manifest.json"
    BYPRODUCTS "${browser_audio_package}/index.html" "${browser_audio_package}/demo.js"
        "${browser_audio_package}/capture.js" "${browser_audio_package}/music.wav"
        "${browser_audio_package}/effect.flac" "${browser_audio_package}/catalog.json"
        "${browser_audio_package}/theme.json" "${browser_audio_package}/impact.json"
        "${browser_audio_package}/licenses/yyjson.txt"
        "${browser_audio_package}/licenses/Ludus.txt" "${browser_audio_package}/licenses/miniaudio.txt"
        "${browser_audio_package}/licenses/Emscripten.txt"
    COMMAND "${Python3_EXECUTABLE}" "${browser_audio_packager}" package
        "${browser_audio_package}" "${CMAKE_CURRENT_SOURCE_DIR}" "${browser_audio_toolchain}" "${emscripten_license}"
    DEPENDS ludus_browser_audio "${browser_audio_packager}" "${browser_audio_toolchain}"
        "${PROJECT_SOURCE_DIR}/LICENSE" "${PROJECT_SOURCE_DIR}/third_party/miniaudio/LICENSE-MIT-0.txt"
        "${PROJECT_SOURCE_DIR}/third_party/yyjson/LICENSE" "${emscripten_license}" index.html demo.js capture.js
    VERBATIM)
add_custom_target(ludus_browser_audio_package ALL DEPENDS "${browser_audio_package}/manifest.json")
