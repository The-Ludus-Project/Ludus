cmake_minimum_required(VERSION 3.29)
project(GeneratedHuman LANGUAGES NONE)

add_custom_target(generated_human SOURCES
    art/LICENSE.txt
    art/appearance.json
    assets/catalog.json
    authoring/generated-human.world.json
)
