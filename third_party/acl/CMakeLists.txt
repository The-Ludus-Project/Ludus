# Animation Compression Library 2.1.0 and its Realtime Math 2.2.0 dependency, vendored as
# header-only sources. Every file SOURCE-LOCK.json lists is verified here, without network access,
# before any target can include it. The interface target is build-only: Ludus::Animation and
# Ludus::AnimationCook include it privately, so no ACL or RTM header enters the installed SDK.
function(ludus_verify_source_lock lock_directory)
    file(READ "${lock_directory}/SOURCE-LOCK.json" lock_text)
    string(JSON lock_name GET "${lock_text}" name)
    string(JSON file_count LENGTH "${lock_text}" files)
    if(file_count EQUAL 0)
        message(FATAL_ERROR "${lock_name}: SOURCE-LOCK.json lists no files")
    endif()
    math(EXPR last_file "${file_count} - 1")
    foreach(file_index RANGE ${last_file})
        string(JSON relative_path MEMBER "${lock_text}" files ${file_index})
        string(JSON expected_hash GET "${lock_text}" files "${relative_path}")
        set(source_path "${lock_directory}/${relative_path}")
        if(NOT EXISTS "${source_path}")
            message(FATAL_ERROR "${lock_name}: missing vendored file ${relative_path}")
        endif()
        file(SHA256 "${source_path}" actual_hash)
        if(NOT actual_hash STREQUAL expected_hash)
            message(FATAL_ERROR "${lock_name}: ${relative_path} differs from its reviewed pin")
        endif()
    endforeach()
    # A header added beside the pinned ones would be reachable through the include path unreviewed.
    file(GLOB_RECURSE present_files RELATIVE "${lock_directory}" "${lock_directory}/includes/*")
    foreach(relative_path IN LISTS present_files)
        string(JSON expected_hash ERROR_VARIABLE lookup_error GET "${lock_text}" files "${relative_path}")
        if(lookup_error)
            message(FATAL_ERROR "${lock_name}: ${relative_path} is not listed in SOURCE-LOCK.json")
        endif()
    endforeach()
endfunction()

ludus_verify_source_lock("${CMAKE_CURRENT_SOURCE_DIR}")
ludus_verify_source_lock("${PROJECT_SOURCE_DIR}/third_party/rtm")

add_library(ludus_acl INTERFACE)
target_include_directories(ludus_acl SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/includes"
    "${PROJECT_SOURCE_DIR}/third_party/rtm/includes")
# ACL's assertions stay compiled out (its default). The Ludus adapters validate every input before
# it reaches ACL, so an assertion could only report an adapter defect, never recover from one.
install(FILES LICENSE DESTINATION "${CMAKE_INSTALL_DATADIR}/Ludus/licenses" RENAME acl-LICENSE.txt)
install(FILES "${PROJECT_SOURCE_DIR}/third_party/rtm/LICENSE" DESTINATION "${CMAKE_INSTALL_DATADIR}/Ludus/licenses"
    RENAME rtm-LICENSE.txt)
