---
description: Understand the tiled terrain core, generation, editing and planned streaming boundaries.
---

# Terrain and generation

Use the canonical engineering documents below to work with the tiled terrain
core or plan its generation, editing and streaming extensions. They
contain the contracts, implementation gates and reference attribution; this page
provides a reading path.

| Your task | Read |
| --- | --- |
| Connect a landscape to settlements, wildlife and a playable route | [World-building workflow](../../architecture/world-building.md) |
| Plan a playable landscape from an empty project | [Outdoor World creation and qualification](../../architecture/open-world.md) |
| Add versioned biome, mesh and material packs to a project, or write one | [Environment packs](../../architecture/open-world.md#environment-packs-la4-implemented) |
| Generate biomes, water and dressing while protecting artist edits | [Environment generation](../../architecture/environment-generation.md) |
| Coordinate loading, collision and distant representations | [World partition](../../architecture/world-partition.md) |
| Check a landscape against its memory, I/O and frame budgets | [Landscape budgets](../../architecture/world-budgets.md) |
| Cook tiles from height fields, query the surface or export meshes | [Canonical tiled terrain](../../modules/content/terrain.md#canonical-tiled-terrain) |
| Draw a cooked terrain revision with palette materials | [Static terrain rendering](../../modules/graphics/terrain.md) |
| Choose the terrain representation and integration boundaries | [Terrain systems architecture](../../architecture/terrain.md) |
| Implement coordinates, queries, LOD, materials, editing or residency | [Terrain contracts](../../architecture/terrain.md#coordinates-and-canonical-surface) |
| Design the World viewport workflow for adding and editing terrain | [Terrain authoring in the World viewport](../../architecture/terrain.md#terrain-authoring-in-the-world-viewport) |
| Design source layers, deterministic recipes, hydrology, erosion or cooking | [Terrain generation](../../architecture/terrain-generation.md) |
| Paint trees, shrubs and grass on a terrain | [Paint foliage in World](../../architecture/foliage.md#paint-foliage-in-world) |
| Plan foliage placement, rendering and World authoring | [Terrain foliage architecture](../../architecture/foliage.md) |
| Assess which Gems articles changed the design and which were deferred | [Gems and research review](../../architecture/terrain-gems-review.md) |
| Plan research after the baseline is implemented and validated | [Post-baseline research queue](../../architecture/terrain-gems-review.md#post-baseline-research-queue) |
| Decide whether a massive World needs curved terrain | [Planetary accuracy and qualification](../../architecture/planetary-terrain.md) |
| Plan delivery and performance acceptance | [Terrain delivery gates](../../architecture/terrain.md#performance-and-delivery-gates) and [generation validation](../../architecture/terrain-generation.md#validation-and-delivery) |

For existing engine integration, continue with [platform and rendering](rendering.md),
[world publication](world.md) and [content ownership](content.md). Check
[current capabilities](../getting-started/status.md) before treating a proposed
adapter or renderer as an available SDK facility.
