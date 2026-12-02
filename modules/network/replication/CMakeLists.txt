add_library(ludus_network_replication STATIC)
add_library(Ludus::NetworkReplication ALIAS ludus_network_replication)
set_target_properties(ludus_network_replication PROPERTIES EXPORT_NAME NetworkReplication)
target_sources(ludus_network_replication PRIVATE
    src/latency.cpp src/replication_wire.cpp src/replication_server.cpp src/replication_client.cpp
    PUBLIC FILE_SET public_headers TYPE HEADERS BASE_DIRS include FILES
    include/ludus/network/replication/latency.hpp
    include/ludus/network/replication/replication.hpp)
target_link_libraries(ludus_network_replication PUBLIC Ludus::NetworkCore Ludus::FoundationContainers
    PRIVATE Ludus::FoundationHash)
ludus_apply_project_defaults(ludus_network_replication)
install(TARGETS ludus_network_replication EXPORT LudusTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET public_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(LUDUS_BUILD_TESTS)
    find_package(Catch2 3 REQUIRED CONFIG)
    add_executable(ludus_network_replication_tests tests/replication_tests.cpp tests/latency_tests.cpp tests/remote_latency_tests.cpp)
    target_include_directories(ludus_network_replication_tests PRIVATE src "${PROJECT_SOURCE_DIR}/tests/support")
    target_link_libraries(ludus_network_replication_tests PRIVATE
        Ludus::NetworkReplication Ludus::NetworkSession Ludus::FoundationHash Catch2::Catch2WithMain)
    ludus_apply_project_defaults(ludus_network_replication_tests)
    ludus_enable_test_exceptions(ludus_network_replication_tests)
    add_test(NAME ludus_network_replication_tests COMMAND ludus_network_replication_tests)
    set_tests_properties(ludus_network_replication_tests PROPERTIES LABELS "unit;network")
endif()
