# The Catch2 stand-in and runner for probes that compile native test sources in Wasm; browser presets have no Catch2.
add_library(ludus_web_catch2 OBJECT main.cpp)
target_include_directories(ludus_web_catch2 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ludus_web_catch2 PUBLIC Ludus::FoundationBase)
ludus_apply_project_defaults(ludus_web_catch2)
