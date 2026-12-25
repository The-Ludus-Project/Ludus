cmake_minimum_required(VERSION 3.29)
project(GeneratedHumanHair LANGUAGES NONE)

add_custom_target(generated_human_hair SOURCES
    art/LICENSE.txt
    art/appearance.json
    assets/catalog.json
    authoring/generated-human-hair.world.json
)
