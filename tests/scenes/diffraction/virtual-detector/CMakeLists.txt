cmake_minimum_required(VERSION 3.29)
project(VirtualDetectorDiffraction LANGUAGES NONE)

add_custom_target(virtual_detector_diffraction SOURCES
    authoring/double-slit.world.json
    authoring/knife-edge.world.json
    authoring/single-slit.world.json
)
