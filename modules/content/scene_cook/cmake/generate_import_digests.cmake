# Generates scene_import_digests.h from SHA-256 digests of the importer and publisher source files.
# Pass -DOUTPUT_FILE=<path>, -DSOURCE_ROOT=<dir>, -DIMPORTER_FILES=<semicolon list>,
# -DPUBLISHER_FILES=<semicolon list>.

if(NOT DEFINED OUTPUT_FILE OR NOT DEFINED SOURCE_ROOT)
    message(FATAL_ERROR "OUTPUT_FILE and SOURCE_ROOT are required")
endif()

function(ludus_compute_group_digest out_variable label files)
    set(sorted_files ${files})
    list(SORT sorted_files)
    set(manifest "")
    foreach(file_path IN LISTS sorted_files)
        file(RELATIVE_PATH relative_path "${SOURCE_ROOT}" "${file_path}")
        file(SHA256 "${file_path}" file_digest)
        string(APPEND manifest "${label}:${relative_path}:${file_digest}\n")
    endforeach()
    string(SHA256 group_digest "${manifest}")
    set(${out_variable} "${group_digest}" PARENT_SCOPE)
endfunction()

ludus_compute_group_digest(importer_digest "importer" "${IMPORTER_FILES}")
ludus_compute_group_digest(publisher_digest "publisher" "${PUBLISHER_FILES}")

get_filename_component(output_directory "${OUTPUT_FILE}" DIRECTORY)
file(MAKE_DIRECTORY "${output_directory}")

set(content
"#pragma once

// Generated from the SHA-256 digests of Ludus::SceneCook importer and publisher sources.
// Used only to key the local derived-data cache; frozen Phase 0 catalog digests remain separate.

#include <string_view>

namespace ludus::content::scene_cook::detail
{
inline constexpr std::string_view IMPORTER_CODE_SHA256 = \"${importer_digest}\";
inline constexpr std::string_view PUBLISHER_CODE_SHA256 = \"${publisher_digest}\";
} // namespace ludus::content::scene_cook::detail
")

set(should_write TRUE)
if(EXISTS "${OUTPUT_FILE}")
    file(READ "${OUTPUT_FILE}" existing_content)
    if(existing_content STREQUAL content)
        set(should_write FALSE)
    endif()
endif()
if(should_write)
    file(WRITE "${OUTPUT_FILE}" "${content}")
endif()
