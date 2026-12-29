# World Data published to the GPU across frames in flight (world_data_publication.cpp): a CTest natively and the
# world_data_publication.html page in a browser build.
function(ludus_add_world_data_publication_consumer target)
    set(fixture "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    add_executable(${target} "${fixture}/world_data_publication.cpp")
    target_link_libraries(${target} PRIVATE Ludus::WorldDataPublication Ludus::FoundationLogging
        Ludus::FoundationParsing Ludus::FoundationParsingJson Ludus::FoundationThreading Ludus::FoundationTime)
    ludus_compile_shader(TARGET ${target} NAME world_data_publication
        SOURCE "${fixture}/shaders/world_data_publication.lusl" COMPUTE ComputeMain)
    if(EMSCRIPTEN)
        target_link_options(${target} PRIVATE -g2 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sASSERTIONS=1)
        set_target_properties(${target} PROPERTIES OUTPUT_NAME world_data_publication SUFFIX ".js")
        configure_file("${fixture}/world_data_publication.html" world_data_publication.html COPYONLY)
    else()
        add_test(NAME ${target} COMMAND ${target})
        set_tests_properties(${target} PROPERTIES LABELS "rhi;gpu;build-contract" TIMEOUT 60 SKIP_RETURN_CODE 77)
    endif()
endfunction()
