cmake_minimum_required(VERSION 3.29)
project(EyeballComparison LANGUAGES NONE)

add_custom_target(eyeball_comparison SOURCES
    art/LICENSE.txt
    art/eyeball-comparison.bin
    art/eyeball-comparison.gltf
    art/generate.py
    art/iris.png
    assets/catalog.json
    authoring/eyeball-comparison.world.json
)
