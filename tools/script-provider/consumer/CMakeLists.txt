cmake_minimum_required(VERSION 3.28)
project(BehaviorConsumer LANGUAGES CXX)
find_package(Ludus REQUIRED COMPONENTS Behavior)
ludus_cook_behaviors(NAME encounter CONTRACT "../fixtures/contract.json"
    PACKAGE "../fixtures/package.json")
add_executable(behavior_consumer main.cpp)
add_dependencies(behavior_consumer encounter_cook)
target_include_directories(behavior_consumer PRIVATE "${encounter_DIRECTORY}")
target_link_libraries(behavior_consumer PRIVATE Ludus::Behavior)
if(COMMAND ludus_apply_app_policy)
    ludus_apply_app_policy(behavior_consumer)
else()
    # Mobile SDKs carry no app policy helper; apply its language contract directly.
    target_compile_features(behavior_consumer PRIVATE cxx_std_23)
    set_target_properties(behavior_consumer PROPERTIES CXX_SCAN_FOR_MODULES OFF)
    target_compile_options(behavior_consumer PRIVATE -fno-exceptions)
endif()
enable_testing()
add_test(NAME installed_behavior_consumer COMMAND behavior_consumer)

# iOS executables are app bundles; the device runner signs a copy of the bundle.
install(TARGETS behavior_consumer RUNTIME DESTINATION bin COMPONENT GameRelease
    BUNDLE DESTINATION bin COMPONENT GameRelease)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE.txt" DESTINATION . COMPONENT GameRelease)
get_filename_component(behavior_share "${Ludus_SDK_MANIFEST}" DIRECTORY)
install(DIRECTORY "${behavior_share}/licenses/" DESTINATION licenses/Ludus COMPONENT GameRelease)
