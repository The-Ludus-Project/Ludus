# The installed-terrain exercise (terrain.cpp), reused by the installed-SDK consumer and the standalone
# terrain_readback consumer that Windows and the browser SDK build. Its sources and the libraries their
# includes name are added together, so a source added to the exercise reaches every target that links it.
function(ludus_add_sdk_terrain_exercise target)
    set(tests "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    target_sources(${target} PRIVATE "${tests}/terrain.cpp" "${tests}/terrain_readback_corpus.cpp"
        "${tests}/terrain_drainage_fixtures.cpp" "${tests}/terrain_stream_route.cpp"
        "${tests}/terrain_physics.cpp" "${tests}/../support/test_files.cpp")
    target_include_directories(${target} PRIVATE "${tests}/../support")
    # terrain.cpp reads the installed EG0 environment fields (Ludus::ProceduralEnvironment).
    target_link_libraries(${target} PRIVATE Ludus::GameplayTerrain Ludus::GameplayPhysics Ludus::GraphicsTerrain Ludus::ContentTerrain
        Ludus::TerrainFormat Ludus::ProceduralEnvironment Ludus::PhysicsCollision Ludus::FoundationBase
        Ludus::FoundationContainers Ludus::FoundationFilesystem Ludus::FoundationMath Ludus::FoundationStrings
        Ludus::FoundationTime)
endfunction()
