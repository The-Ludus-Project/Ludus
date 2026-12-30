# Host profiles must be able to use the runner with only FoundationBase.
function(ludus_check_lifecycle_dependencies target)
    foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(dependencies ${target} ${property})
        if(NOT dependencies)
            continue()
        endif()
        foreach(dependency IN LISTS dependencies)
            if(dependency MATCHES "^[$]<LINK_ONLY:(.+)>$")
                set(dependency "${CMAKE_MATCH_1}")
            endif()
            if(NOT dependency STREQUAL "Ludus::FoundationBase"
               AND NOT dependency STREQUAL "$<BUILD_INTERFACE:ludus_project_options>"
               AND NOT dependency STREQUAL "$<BUILD_INTERFACE:ludus_project_warnings>")
                message(FATAL_ERROR "${target} cannot depend on ${dependency}")
            endif()
        endforeach()
    endforeach()
endfunction()
