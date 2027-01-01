function(add_primary_verification)
    target_sources(ludus_editor_tests PRIVATE "${CMAKE_SOURCE_DIR}/out/primary.cpp"
        "${CMAKE_SOURCE_DIR}/modules/graphics/renderer/tests/scene_query_oracle.cpp")
    target_include_directories(ludus_editor_tests PRIVATE
        "${CMAKE_SOURCE_DIR}/modules/graphics/renderer/tests"
        "${CMAKE_SOURCE_DIR}/tests/sdk_consumer/rg2/shared_primary/main_shaders")
endfunction()
cmake_language(DEFER CALL add_primary_verification)
