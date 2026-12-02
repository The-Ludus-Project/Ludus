cmake_minimum_required(VERSION 3.29)
project(MakeHumanHead LANGUAGES NONE)

add_custom_target(makehuman_head SOURCES
    art/LICENSE.txt
    art/eye-left.png
    art/eye-right.png
    art/generate.py
    art/hair-normal.png
    art/hair.png
    art/makehuman-head.bin
    art/makehuman-head.gltf
    art/skin.jpg
    assets/catalog.json
    authoring/makehuman-head.world.json
)
