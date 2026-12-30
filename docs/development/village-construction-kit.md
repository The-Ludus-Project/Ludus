# Village and route construction kit

`ludus.village` is an original, redistributable example kit for an inhabited
valley: streets, trails, crossings, building modules, farm elements and
landmarks, with worn and abandoned variants. It is an ordinary
[environment pack](../architecture/open-world.md#environment-packs-la4-implemented)
that ships with the engine. The file formats and the rules for joining pieces
are in [Construction kits](../architecture/open-world.md#construction-kits-wb14-implemented).

The kit holds meshes, materials and dimensions. It does not choose where a
settlement goes, change terrain or tell a story. Names of places and people
belong to your project.

## Put a sample in a World

1. Choose **Tools → Environment Packs…**, check `ludus.village` and choose
   **Install**.
2. Open a default World. In the World's entity list, choose **Add World
   Preset → Kit Assembly**, then a sample:
    - **Inhabited valley** joins a crossroads, four cottages, a bridge, a rising
      street, a fenced field, a barn, a well and a bell tower.
    - **Abandoned valley** is the same layout with damaged variants. Its bridge
      has fallen, so the route uses the ford.
3. The pieces are ordinary entities. All of them are selected after the
   addition, so you can move the whole sample. The parts of one piece follow its
   first part.
4. Add a **Sun** and a **First Person Player** from the same menu if the World
   has none. The route starts at the well.

**Undo** removes the whole assembly. Adding it again gives new entity IDs.

![Inhabited valley: four tiled cottages at a crossroads with a well, a street bridge and a ford over a stream, and a barn, fenced field and bell tower on the far side](../assets/village/inhabited-valley.png)

![Abandoned valley: the same layout with overgrown paving, a cottage and a barn without part of their roofs, a broken tower and a gap in the bridge](../assets/village/abandoned-valley.png)

Both images add two fill lights to the sample's Sun.

From a Ludus source build, the same World comes from the command line, with a
walk plan for the
[route check](../architecture/playable-world-workflow.md#walk-a-route-without-a-participant):

```bash
ludus-cook pack install PROJECT --library modules/content/environment_pack/packs
ludus-cook kit world PROJECT valley worlds/valley.world.json --sun --player --walk worlds/valley.walk.json
```

## Use your own facade and colours

A project changes the kit without editing the pack. Import your mesh and
material, then list them in a kit file of your own, for example
`art/own.kit.json`:

```json
{
  "schema": 1,
  "id": "own",
  "surfaces": [
    {"id": "plaster", "material": "material/11111111-1111-4111-8111-111111111111"}
  ],
  "pieces": [
    {
      "id": "cottage.facade",
      "name": "Own facade",
      "role": "facade",
      "bounds": {"minimum": [-3, 0, -0.3], "maximum": [3, 3, 0.3]},
      "access": [0, 0, 0.15],
      "sockets": [
        {"id": "mount", "connector": "facade", "position": [0, 0, 0], "facing_degrees": 180},
        {"id": "door", "connector": "entry", "position": [0, 0, 0.3], "facing_degrees": 0}
      ],
      "parts": [
        {"mesh": "mesh/22222222-2222-4222-8222-222222222222", "surface": "plaster", "collision": "solid"}
      ]
    }
  ]
}
```

Name it in `ludus.environment.json` and choose **Install** again:

```json
{
  "schema": 1,
  "profile": "native-desktop-1080p60",
  "packs": [{"id": "ludus.village", "version": "1.0.0"}],
  "kits": ["art/own.kit.json"]
}
```

A surface with the ID of a kit surface recolours every piece that uses it. A
piece with the ID of a kit piece replaces that piece and must keep its sockets,
so that every assembly still fits. If a socket differs, the installation is
rejected before anything is written, and the finding names both connectors.
Replace a worn or abandoned variant under its own ID. Other projects and the
pack are unchanged.

Installing again updates later additions. Pieces that are already in a World
keep the meshes and materials they were added with.

## Dimensions and connections

All dimensions are in metres, with +Y up. A piece's origin is on its walking
surface. Streets, trails and plots reach 1.5 m below it and hide small gaps to
the terrain. At a positive grade, a piece rises towards its −Z end. It is
sheared, so walls and posts stay upright.

Two sockets join only when they use the same connector. Adapters such as
`street.to-trail` join different ones. "Walkable" means that a character with
the default [walking body](../architecture/playable-world-workflow.md) can pass
between the piece's walkable sockets.

Keep an entrance of your own at least 2.2 m high. The default body is 1.75 m tall
and rises by up to 0.35 m to step over an edging stone, so a lower lintel stops it.

![A cottage entrance level with the street behind its edging stones](../assets/village/entrance.png)

Every condition of a piece has the same sockets, so a variant takes the place of
the original without moving its neighbours.

![The fitted bridge and the stepping-stone ford beside it](../assets/village/crossing.png)

![The abandoned bridge in the same place, with its middle fallen; the ford still crosses](../assets/village/fallen-crossing.png)

The tables are generated by
[`village_kit.py`](https://github.com/The-Ludus-Project/Ludus/blob/main/modules/content/environment_pack/authoring/village_kit.py).

<!-- village_kit.py: begin generated tables -->

| Connector | Clear width | Clear height | Pieces that have it |
| --- | --- | --- | --- |
| `street` | 6 m | 4.5 m | `street.straight`, `street.curve`, `street.junction`, `street.frontage`, `street.to-trail`, `crossing.abutment`, `crossing.bridge`, `landmark.well` |
| `trail` | 2 m | 2.5 m | `street.to-trail`, `trail.straight`, `trail.curve`, `trail.junction`, `trail.steps`, `crossing.stones`, `farm.barn`, `farm.gate`, `farm.field`, `landmark.tower` |
| `entry` | 1.2 m | 2.2 m | `street.frontage`, `cottage.facade`, `cottage.facade.timber` |
| `facade` | 6 m | 3 m | `cottage.shell`, `cottage.facade`, `cottage.facade.timber` |
| `fence` | 0.12 m | 1.1 m | `farm.fence`, `farm.fence.corner`, `farm.gate` |
| `stream` | 8 m | 2 m | `ground.stream` |

| Piece | Bounds X × Y × Z (m) | Grade | Sockets | Walkable | Styles | Variants | Triangles, near / far |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `street.straight` | 6 × 1.55 × 8 | ±12 % | `start` (street), `end` (street) | yes | valley, stone | worn, abandoned | 228 / 36 |
| `street.curve` | 9 × 1.5 × 9 | level | `start` (street), `end` (street) | yes | valley, stone | none | 96 / 96 |
| `street.junction` | 8 × 2.3 × 8 | level | `start` (street), `east` (street), `end` (street), `west` (street) | yes | valley, stone | abandoned | 140 / 140 |
| `street.frontage` | 6 × 1.55 × 8 | level | `start` (street), `end` (street), `left` (entry), `right` (entry) | yes | valley, stone | worn, abandoned | 228 / 36 |
| `street.to-trail` | 6 × 1.5 × 4 | level | `start` (street), `end` (trail) | yes | valley, stone, earth | abandoned | 24 / 24 |
| `trail.straight` | 2.0703 × 1.58 × 4 | ±15 % | `start` (trail), `end` (trail) | yes | valley, earth | abandoned | 76 / 76 |
| `trail.curve` | 4 × 1.5 × 4 | level | `start` (trail), `end` (trail) | yes | valley, earth | none | 72 / 72 |
| `trail.junction` | 4 × 1.75 × 4 | level | `start` (trail), `east` (trail), `end` (trail), `west` (trail) | yes | valley, earth | abandoned | 76 / 76 |
| `trail.steps` | 2.4 × 3 × 3.6 | level | `start` (trail), `end` (trail) | yes | valley, stone | worn | 96 / 96 |
| `crossing.abutment` | 6.1 × 3.4 × 2 | level | `start` (street), `end` (street) | yes | valley, stone | worn | 60 / 36 |
| `crossing.bridge` | 6.1 × 3.4 × 12 | level | `start` (street), `end` (street) | yes; abandoned: no | valley, stone | worn, abandoned | 720 / 432 |
| `crossing.stones` | 2 × 2.4 × 10 | level | `start` (trail), `end` (trail) | yes | valley, stone | none | 192 / 192 |
| `ground.stream` | 8 × 2.4 × 10 | level | `start` (stream), `end` (stream) | no | valley, grass | none | 48 / 48 |
| `ground.plot` | 20 × 1.5 × 20 | level | none | no | valley, grass | none | 12 / 12 |
| `cottage.shell` | 6.6 × 7.65 × 7.5 | level | `front` (facade) | yes | valley, plaster | worn, abandoned | 204 / 112 |
| `cottage.facade` | 6 × 4.5 × 0.42 | level | `mount` (facade), `door` (entry) | yes | valley, plaster | worn, abandoned | 276 / 276 |
| `cottage.facade.timber` | 6 × 4.5 × 0.38 | level | `mount` (facade), `door` (entry) | yes | valley, plaster, timber | worn | 264 / 240 |
| `farm.barn` | 9 × 7.3 × 8.8 | level | `door` (trail) | yes | valley, timber | abandoned | 328 / 172 |
| `farm.fence` | 0.12 × 2.6 × 3 | ±20 % | `start` (fence), `end` (fence) | no | valley, timber | abandoned | 48 / 48 |
| `farm.fence.corner` | 0.12 × 2.7 × 0.12 | level | `start` (fence), `end` (fence) | no | valley, timber | abandoned | 12 / 12 |
| `farm.gate` | 3 × 2.9 × 2.85 | level | `start` (trail), `end` (trail), `left` (fence), `right` (fence) | yes | valley, timber | abandoned | 132 / 84 |
| `farm.field` | 8 × 2.05 × 11 | level | `start` (trail) | yes | valley, earth | abandoned | 1096 / 1096 |
| `farm.trough` | 2 × 0.55 × 0.7 | level | none | no | valley, stone | abandoned | 72 / 72 |
| `landmark.well` | 8 × 4.62 × 8 | level | `start` (street) | yes | valley, stone | abandoned | 220 / 208 |
| `landmark.tower` | 6 × 13.5 × 6 | level | `start` (trail) | yes | valley, stone | abandoned | 214 / 214 |

| Surface | Material | Used by |
| --- | --- | --- |
| `paving` | Village paving | crossing, landmark, street |
| `paving-worn` | Village worn paving | crossing, landmark, street |
| `stone` | Village stone | building, crossing, facade, farm, landmark, street, trail |
| `stone-worn` | Village mossy stone | building, crossing, facade, farm, landmark, street, trail |
| `earth` | Village trodden earth | crossing, farm, street, trail |
| `earth-worn` | Village overgrown earth | farm, street, trail |
| `plaster` | Village plaster | building, facade |
| `plaster-worn` | Village stained plaster | building, facade |
| `timber` | Village timber | building, facade, farm, landmark |
| `timber-worn` | Village grey timber | building, facade, farm, landmark |
| `roof` | Village roof tiles | building, farm, landmark |
| `roof-worn` | Village mossy roof tiles | building, farm |
| `grass` | Village grass | farm, ground, landmark, street, trail |
| `soil` | Village tilled soil | farm, ground |
| `crop` | Village crop | farm |
| `water` | Village stream water | farm, ground, landmark |
| `bronze` | Village bronze | landmark |

<!-- village_kit.py: end generated tables -->

Collision is the triangles of each part marked `solid`. Crops, grass and
other parts marked `none` can be walked through.

## Levels of detail

Parts with small details have a second mesh without them, for use from 60 m. The
installation records these pairs in
`environment-packs/environment.lock.json`, as for every pack. The renderer does
not select them yet: an added assembly draws the near mesh at every distance.

## Storage

The installed kit, with every piece and both samples, takes less than 2 MiB. The
kit has one 4 × 4 texture; its colours come from materials. The limit is checked
by the `ludus_environment_pack_tests` test.

## Credits

The geometry was made for this kit by The Ludus Project and is available under
the MIT licence of the engine. The installation writes the credit and the
licence to `environment-packs/credits/`, and
[packaging](../architecture/game-packaging-publishing.md#environment-pack-credits) copies them
into the game.

## Limits

- Placement checks connectors, grades and closing joints. It does not test
  whether pieces overlap, and it does not fit them to terrain. Generating routes
  and settlements belongs to
  [WB05](https://github.com/The-Ludus-Project/Ludus/issues/3486) and
  [WB06](https://github.com/The-Ludus-Project/Ludus/issues/3487).
- The stream has a still, opaque surface without collision or flow.
- Doors are openings without a moving leaf.

## Change the kit

The geometry, dimensions and samples are written in
`modules/content/environment_pack/authoring/village_kit.py`. After a change to a
piece's description or an assembly, regenerate the files:

```bash
cmake --build <build> --target ludus_generate_village_kit
```

After a change of the geometry, cook it as well:

```bash
python modules/content/environment_pack/authoring/village_kit.py --cook <build>/modules/content/scene_cook/ludus-cook
```

Raise the pack version in the script when a released file changes. The
`ludus_village_kit_current` test reports files that differ from the script.
