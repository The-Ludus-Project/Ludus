# Ludus scene source format (`.luscene.json`)

Status: version 1, November 3, 2026; [point lights](#light) added December 7, 2026.
Reader `Ludus::SceneSource`
(`modules/content/scene_source`), importer profile `ludus-scene-v1` in
`Ludus::SceneCook`.

A Ludus scene source is a scene description that Ludus owns and that people can
read and edit by hand. It holds world-space convex polygons, parametric
[aperture screens](#aperture), materials with emission, [point lights](#light) and an optional camera. The engine's test scenes are written in it, so
the scenes the GPU tests render are files you can import into any project's World.

It is a source format, like pbrt-v4, glTF and OBJ: World **Import scene…** cooks it
into the project's LUSCN assets through the same planner, report and catalog as the
[best-effort importers](../development/best-effort-scene-import.md). It is not the
cooked runtime format ([LUSCN](content-resources.md)), and it is not a World
document. A World refers to cooked project assets; a scene source is what you import
to create them.

## Import an engine test scene into a project

1. Open the project in the Editor and open or create a World (**World → New World…**
   or **Open World…**).
2. Choose **Import scene…** and select a `.luscene.json` file, for example
   `tests/scenes/light_occlusion/louvre-near-emitter.luscene.json` from your Ludus
   checkout.
3. Check the preview: one area light, the cooked counts, and a
   `MATERIAL_APPROXIMATED` warning for the light's surface (see
   [what the cook changes](#what-the-cook-changes)). Choose **Import previewed scene**.
4. The viewport opens at the scene's camera (its
   [start view](../development/editor-workspace.md#scene-start-view)). Select a ray
   template, for example the Veach and Guibas MIS template, to see the light's
   soft shadows. **Save World** keeps the import.

A scene's [apertures](#aperture) import into a default World as aperture entities
rather than cooked geometry. Import `tests/scenes/diffraction/single-slit.luscene.json`,
select **Slit screen** in the entity list, change **Opening** under **Aperture** in
**Properties** and choose **Apply Changes**: the viewport and the ray templates show
the wider or narrower slit at once, without a reimport.

The command line cooks the same files: `ludus-cook import <file> <output-directory>`.

## Engine test scenes

The files live in `tests/scenes`, with a `LICENSE.txt` beside them,
which the import records. For third-party terms see the
[subsurface scattering scenes](#subsurface-scattering-scenes) and character sections below.

| File | Scene | Used by |
| --- | --- | --- |
| `light_occlusion/louvre-near-emitter.luscene.json` | A Lambertian wall lit by one rectangular, one-sided ceiling light through black slats just below the light. Most of the wall sees the light through several gaps. | `[shadow-occlusion]`: [partially occluded light, against an exact reference](../development/render-graph-ray-passes.md#compare-light-and-bsdf-sampling-with-mis) |
| `light_occlusion/louvre-at-wall.luscene.json` | The same wall and light with low slats that touch the wall: contact shadows with umbrae, and penumbrae that narrow towards the wall. | `[shadow-occlusion]` |
| `light_occlusion/occluded-penumbra.luscene.json` | After Peters 2021, Fig. 10: a blue diffuse plane and a white glossy plane under a rectangular light, with a horizontal wall that casts a large penumbra over their lower halves. | The occluded-penumbra check of the [polygonal-light-sampling template](../development/render-graph-ray-passes.md#compare-brdf-importance-sampling-for-polygonal-lights) |
| `cornell_box/cornell-box.luscene.json` | The Cornell room of the GPU tests: a white room spanning [−1, 1] on every axis, open towards the camera, with red and green side walls, a square one-sided ceiling light and the floating top of a block that shadows the floor. | Most ray-template tests, for example the [compute ray-tracing template](../development/render-graph-ray-passes.md#use-the-compute-ray-tracing-template) and the diffuse room of the [polygonal-light-sampling template](../development/render-graph-ray-passes.md#compare-brdf-importance-sampling-for-polygonal-lights) |
| `cornell_box/cornell-box-glossy.luscene.json` | The Cornell room with glossy metal (roughness 0.3) on its white surfaces and no sky. | The glossy room of the polygonal-light-sampling template |
| `many_lights/many-emitter-room.luscene.json` | The Cornell room with its ceiling light replaced by a 4 × 4 grid of small emitters, each its own material, whose radiance spans a factor of 64. | The many-emitter room of the [RIS projected-solid-angle template](../development/render-graph-ray-passes.md#resample-many-area-lights-with-projected-solid-angle-sampling) and the polygonal-light-sampling template's triangle-budget check |
| `many_lights/emitter-field-diffuse.luscene.json` | The Cornell room with a 40 × 40 field of small emitters (3200 emissive triangles) in four radiance levels and three tints; one object per level and tint; rough dielectric walls. | The diffuse variant of the hidden `[.ris-projected-solid-angle-benchmark]` |
| `many_lights/emitter-field-specular.luscene.json` | The same field over glossy metal (roughness 0.2), which mirrors the emitters. | The specular variant of `[.ris-projected-solid-angle-benchmark]` |
| `diffraction/single-slit.luscene.json` | A single slit for edge diffraction, such as the Uniform Theory of Diffraction (UTD): a [point light](#light) 0.5 m in front of an opaque black screen, an [aperture](#aperture) whose vertical slit is 80 cm long with a 5 cm opening, and a white Lambertian wall 1 m behind the screen. The slit's long edges are knife edges; in a default World its opening is an editable entity field. The camera stands between the screen and the wall. At a design wavelength of 5 mm and the 5 cm opening, the Fresnel number is 1.5; scale every length with the wavelength. | The import and aperture-deferral checks of `ludus_scene_import_tests`, the `[aperture]` import test of `ludus_editor_tests`, the `[single-slit]` CPU oracle check of `ludus_renderer_tests`, and the `[single-slit]` GPU parity tests of `ludus_render_graph_ray_tests` |
| `diffraction/knife-edge.luscene.json` | A thin half-plane with one central straight edge, under a point light. The receiver crosses the geometric shadow boundary at x = 0. | Scene cook and the [diffraction reference setup](#diffraction-reference-scenes) |
| `diffraction/right-angle-wedge.luscene.json` | Two perpendicular faces with a shared vertical edge, under a point light. The receiver crosses the geometric shadow boundary at x = 1 m. | Scene cook and the [diffraction reference setup](#diffraction-reference-scenes) |
| `diffraction/double-slit.luscene.json` | A thin screen with two fixed vertical openings, each 4 cm wide and 1 m tall, with their centres 20 cm apart, under a point light. | Scene cook and the [diffraction reference setup](#diffraction-reference-scenes) |
| `diffraction/virtual-detector/authoring/knife-edge.world.json`, `single-slit.world.json`, `double-slit.world.json` | Editable Worlds, not scene sources: unbounded half-planes or a planar mask, one point light and a virtual detector. | [Analytic diffraction controls](#analytic-diffraction-controls), the `[diffraction-worlds]` tests of `ludus_editor_tests` and `ludus_sdk_diffraction_*` |
| `materials/closure-program-block.luscene.json` | A weathered gold block on a grey floor under a square one-sided ceiling light. The block's [closure program](#closure-program) mixes a rust diffuse lobe, a gold conductor and a cosine-power sheen whose weights read the metallic and base colour inputs. | The closure-program cook check of `ludus_scene_import_tests` and the `[program]` World import test of `ludus_editor_tests` |
| `materials/skin-diffusion-bench.luscene.json` | A head-sized bench for [skin](#skin): a skin block beside a glossy white non-skin block at the same depth, a dark bar floating in front that casts a sharp shadow band across both faces, and a small one-sided light in front of them. The bar's silhouette is a depth edge over the skin and the white block a material edge at equal depth. Its scattering distances are exaggerated so the spread covers several pixels of the test image. | The skin cook and decode check of `ludus_scene_import_tests` |
| `materials/grain-mix-board.luscene.json` | A board leaning back on a grey floor under a square one-sided ceiling light. Its [closure program](#closure-program) reads a scalar grain mask from the base colour input: a white diffuse lobe takes the complement and a glossy gold conductor takes the mask. The authored base colour is an interior mask; a base texture supplies the grain. | The `[scene-source]` check of `ludus_render_graph_ray_tests`, which requires the file to compile to the [texture-weighted mixing](renderer-systems.md#texture-weighted-mixing-of-distinct-lobes) tests' program record, and the grain-mix cook check of `ludus_scene_import_tests` |
| `materials/varnished-wood-panel.luscene.json` | A varnished wood panel beside a black companion patch under the same coat, on a grey floor under a square one-sided ceiling light. Its [closure program](#closure-program) authors the first [opaque layered material](renderer-systems.md#the-first-opaque-layered-material): an ordered dielectric varnish coat over a diffuse wood substrate. A cosine-power lobe weighted by the coat's normal-incidence reflectance is the varnish highlight; the diffuse substrate is weighted by the coat's complementary transmittance, so the coat sits over the wood and attenuates it. The black patch's substrate is black, so its response is the coat reflection alone. | The varnished-wood cook check of `ludus_scene_import_tests`; import it into World to author the coat over the substrate and compare the two patches |
| `materials/metallic-paint-panel.luscene.json` | A metallic-paint panel beside a bare-gold control in the varnished-wood panel's layout, on a grey floor under a square one-sided ceiling light. The paint is a [coated conductor](#coated-conductor): a coat of index 1.5, alpha 0.05 and optical thickness 0.01 over a gold conductor of alpha 0.09. The control has the same coat alpha and conductor under an index-matched coat (index 1, thickness 0), which neither reflects nor absorbs, so the control is the bare conductor and the difference between the panels is the coat. | The metallic-paint cook check of `ludus_scene_import_tests` and the paired CPU/GPU reference captures of the [coated conductor layer](renderer-systems.md#coated-conductor-layer) |
| `materials/oren-nayar-provider.luscene.json` | A project-owned material provider: the `project/oren-nayar` [closure program](#closure-program), one qualitative Oren–Nayar lobe with σ = 0.5 radians whose weight is the base colour input, on a downward swatch far outside the boards' view. | The `[project-provider]` World tests of `ludus_editor_tests` and the [standalone provider qualification](../development/project-sdk-workflow.md#qualify-a-project-brdf-provider), which register it with Assign Project BRDF |
| `materials/oren-nayar-two-light-boards.luscene.json` | Two upward boards side by side, each with its own equal built-in Diffuse material so the cook keeps two slots, seen from 30° off their normal. The World adds two directional lights and assigns the provider's material to the Project board; the Control board stays Lambertian. | The same `[project-provider]` tests and standalone qualification |
| `materials/hair-card-patch.luscene.json` | A flat vertical [hair card](#hair-card) with a vertical strand beside an ordinary metallic/roughness control card of the same base colour and roughness, under a square one-sided ceiling light above a grey floor. | The hair-card cook check of `ludus_scene_import_tests`; import it into World to compare the strand highlight with the control |
| `line_sampling/large-line-grid.luscene.json` | A 20 m floor and a ceiling 4 m above it, each tessellated into 160 × 160 quads (102,400 triangles), under a 2 m square light. 3.2 MB, because it lists every quad. | The [`[scene-capacity]` regression](renderer-systems.md#l51-budgeted-scene-capacity) of the line-sampling template |

The diffraction scenes, large line grid and skin bench have their own cameras. The other
scenes use the Cornell room camera of the GPU tests: eye at (0, 0, 3.4) looking down −z,
with a vertical field of view of 2·atan(1/2.2) ≈ 48.89°.
The large line grid's camera stands at (15, 0.6, 10) and looks along −x, with a
vertical field of view of 2·atan(1/1.2) ≈ 79.61°. The single slit's camera stands at
(0, 0, −0.1) and looks down −z at the wall, with a vertical field of view of
2·atan(0.4/0.9) ≈ 47.92°, which shows the wall from y = −0.4 to 0.4. The test camera renders 96 × 64
pixels; the viewport keeps its own aspect ratio, so it can show a little more or less
of the scene. The skin bench's camera stands at (0, 0.02, 0.45) and looks at
(0, −0.02, 0) with the Cornell field of view, which shows about 40 cm of the bench.

Some test rooms need what version 1 cannot describe, so they stay in the test code:

- the grating room of the Steinberg PLT tests, whose cases also light it with a
  directional light, which the format does not describe;
- the glossy Cornell room under a grey sky (an environment light), and the Cornell
  light with a 4 × 4 emission map (a texture);
- the line-visibility scenes, whose line light is the test kernel's segment and whose
  occluders differ from case to case;
- the large line scene read from an exported reference scene, such as Intel Sponza,
  which is not part of the repository.

### Subsurface scattering scenes

Open a fresh World for each comparison. Choose **Import scene…**, select a
file below from `tests/scenes/sss/`, then choose **Import previewed scene**
and **Save World**. Keep the adjacent `LICENSE.txt` with each source.
Each file provides its own camera, two point lights and one editable
[skin material](#skin). No mesh download or manual slot conversion is needed.

| File | What to inspect |
| --- | --- |
| `infinite/head.luscene.json` | Follow the shadow across the nose and cheek of Lee Perry-Smith’s untextured Infinite head. |
| `infinite/ear.luscene.json` | Compare the backlit ear rim and its thicker attachment. The camera frames the ear on the full head. |
| `makehuman/hand.luscene.json` | Compare the backlit fingers and palm of the MakeHuman hm08 hand. |
| `stanford/dragon.luscene.json` | Compare the thin whiskers and thick coils of the jade Dragon. |
| `stanford/bunny.luscene.json` | Compare the marble Bunny’s ear edges and torso. |
| `stanford/happy-buddha.luscene.json` | Look for changes between the carved folds and the solid base of the jade Happy Buddha. |

Use a [reference capture](renderer-systems.md#reference-skin-subsurface-scattering)
to study transmission. For a control, set all three scattering distances to
zero and repeat with the same camera, lights and exposure. Clustered deferred
raster shows screen-space diffusion. Ray previews show surface reflection only.
The stone colours and distances are artistic presets for the skin diffusion
model. These faceted polygon scenes are visual comparisons. For quantitative
transmission tests use the [slab measurements](renderer-systems.md#metal-finite-slab-validation).
The reference judges skin transmission up to
[base colour 0.79](reference-renderer.md#material-support-decision).

The [Stanford Computer Graphics Laboratory scans](https://graphics.stanford.edu/data/3Dscanrep/)
allow research use and free redistribution with credit. Obtain Stanford’s
permission before commercial use. The [Infinite head](#character-bust) is
CC BY 3.0 and the MakeHuman base mesh is CC0.

### Character bust

`characters/infinite-head/infinite-head.gltf` is the static character bust of
[hair and skin rendering](renderer-systems.md#hair-and-skin-rendering): the
*Infinite, 3D Head Scan* by Lee Perry-Smith, from the three.js examples, with its
colour and tangent-space normal maps. It is glTF, not a scene source, and is not
covered by the engine's MIT license: its `LICENSE.txt` gives the Creative Commons
Attribution 3.0 terms, the source commit and the changes made for Ludus, and
**Import scene…** records that licence. The mesh is about 17 cm wide in metres,
so skin scattering distances keep their real millimetre scale. It has one
material slot, `Skin`, which imports as metallic-roughness; the scan has no
eyes, teeth or hair. `ludus_scene_import_tests` checks its slot, maps, licence
and scale. `infinite-head-lit.gltf` is the same bust standing on the ground with
a warm key and a cool fill directional light, for the
[skin measurements](../development/benchmark-scenes.md#measure-raster-skin-on-the-character-bust).
`infinite-head-hair.gltf` adds a second mesh and a separate `Hair` slot to
that same lit bust. The mesh has 44 overlapping ribbons in two layers. The
RGBA strand texture supplies colour and opacity, and the imported slot starts
as a masked dielectric at cutoff 0.5. The ribbons' UVs run along V from root
to tip. [Use Make Hair Card in the World inspector](../development/editor-workspace.md#make-a-slot-a-hair-card)
to set the strand direction and highlights.

The original Ludus **Open Eye Bust** is
`characters/open-eye-bust/open-eye-bust.gltf`. It is 32 cm tall and has a skin
mesh with open lids and two separate 24 mm eyeball meshes. The `Eye left` and
`Eye right` slots share colour and normal maps and each has an independent
World override. The skin slot has its own colour and tangent-space normal maps.
A steep directional key casts the lid shadow, and a cool point light fills
the shadowed side. The importer includes the
fixture's MIT `LICENSE.txt` in its input record. The importer regression checks
the slot names, sizes, projected UVs and the eye map's asymmetric lower-right
iris fleck. See [Make a slot an eye](../development/editor-workspace.md#make-a-slot-an-eye).

### MakeHuman head

Open `tests/scenes/characters/makehuman-head/ludus.project.json` in the Editor,
then open `authoring/makehuman-head.world.json` in **World → Open World…**.
The World opens at a portrait camera with editable **Skin**, **Hair**,
**Eye left** and **Eye right** slots. It includes the cooked textures and
materials. Use **View → Go to start view** to restore the portrait camera.

The default **Raster** graph shows corneal refraction, eyelid shadows, skin
diffusion and the cutout hair silhouette. The
[Forward lit template](../development/render-graph-authoring.md#use-the-forward-lit-template)
shows the Hair Card strand highlights. In the default graph, hair uses the
ordinary deferred lighting lobes. The Forward lit template uses the ordinary
eye surface.

Thanks to the MakeHuman Community for the CC0 hm08 base and system assets.
The fixture crops the head and shoulders, fits the published `short02` hair
with its MakeHuman proxy weights, and uses the original eye placements and
blue-green iris atlas with Ludus's front-projected globes. The asset revisions
and licences are in `art/LICENSE.txt`. [MakeHuman system assets](https://static.makehumancommunity.org/assets/assetpacks/makehuman_system_assets.html)

### Generated human

Open `tests/scenes/characters/generated-human/ludus.project.json` in the Editor,
then open `authoring/generated-human.world.json` in **World → Open World…**.
It shows the neutral adult with face A and the marked appearance of the
[human generator](human-character-generation.md#choose-an-appearance), at real
scale, with a fixed key, fill and back light. The slots are **Skin**,
**Eye left**, **Eye right**, **Teeth** and **Gums**.

At the start view, check that the orange fleck is on the person's left side of
the left iris, that the other iris is hazel and that the mole is on the left
cheek. Then choose **View → Back** and zoom to the head. The birthmark
above the neck crosses a UV seam and must look like one patch. Use **View → Go to start
view** to return.

`art/appearance.json` is the exporter's record of the choices, factors and
texture digests in this World. The mannequin and its maps are original Ludus
work under the MIT license in `art/LICENSE.txt`.

### Generated human with hair

Open `tests/scenes/characters/generated-human-hair/ludus.project.json` in the
Editor, then open `authoring/generated-human-hair.world.json` in
**World → Open World…**. It adds the cropped hair, brows, lashes and short
beard of the [hair library](human-character-generation.md#fit-hair) to the
[generated human](#generated-human). The added slots are **Hair**, **Brows**,
**Lashes** and **Facial hair**. Each is a [hair card](#hair-card) with its
strands along V.

At the start view, check that the beard frames the mouth, that both brows
sit on the brow ridge and that the lashes start at the upper lids. Then
choose **View → Left** and **View → Back** and zoom to the head: the hair
must cover the crown and end above the neck.

`art/appearance.json` records the styles, fit revisions, limits and measured
fits. The cards and strand maps are original Ludus work under the MIT license
in `art/LICENSE.txt`.

### Eyeball comparison

Open `tests/scenes/materials/eyeball-comparison/ludus.project.json` in the Editor,
then open `authoring/eyeball-comparison.world.json` in **World → Open World…**.
The project includes its cooked assets and material assignments. Use the default
**Raster** graph and choose **View → Go to start view** to restore the
comparison camera.

The World follows the [ASWF shader-ball approach](https://www.aswf.io/blog/getting-started-with-the-usd-working-group/)
of testing a material on a controlled shape, with three instances of the same
24 mm globe under shared lighting. From left to right, the materials are
metallic/roughness PBR, Eye with cornea index 1.0, and Eye with index 1.376. At
the 35° starting angle, the first two keep the iris on the authored projection.
The third shifts it. Orbit to compare the shift at other angles. The two Eye
variants share the same limbus and wetness settings.

Thanks to Lech Swirski and Neil Dodgson for the iris texture from the MIT-licensed
model published with their ETRA 2014 paper on rendering synthetic ground truth
eye images. The comparison uses a cropped and resized version of their light
iris texture on the Ludus globe. The upstream revision and licence are recorded
in `art/LICENSE.txt`. [Cambridge eye-rendering project](https://www.cl.cam.ac.uk/research/rainbow/projects/eyerender/)

### Keeping the files and the GPU fixtures in step

The GPU tests build their geometry in `modules/graphics/renderer/tests`. The
`[scene-source]` cases of `ludus_render_graph_ray_tests` parse each file and require
it to equal its fixture. Slat and light polygons, which the exact-irradiance oracle
reads, must match corner for corner in float64; everything else must match after
narrowing to float32, which is what the GPU receives. For the Cornell, many-light and
line rooms, each polygon's fan from its first corner must give the fixture mesh's
next triangles of the polygon's material, so the cooked triangles are the fixture's. These checks need no GPU. If
you change a fixture, regenerate the file's polygons from it (the louvre slats come
from `TryBuildLouvre` in `shadow_occlusion_oracle.cpp`) and print each coordinate
with the shortest decimal that round-trips, so it reads back as the same binary64
value.

### Diffraction reference scenes

Import these files into World to see the setup from behind the screen, or cook them with
`ludus-cook import`. The three fixtures use original Ludus meshes. Each has a single
[point light](#light) at z = 0.5 m, a diffracting edge or screen at z = 0, and a
Lambertian receiver at z = −1 m, like the single slit. Use a design wavelength of 5 mm.
The scene sources store the geometry and preview materials. Set the wavelength and
physical boundary conditions in the reference calculation.

The light is a point so that it is spatially coherent and the fringes keep their full
contrast. The wave-tracing template treats an area light as an incoherent source: it
squares each light sample's field before adding the samples (see
[fields, phases and wavelengths](../development/wave-optics-rendering.md#fields-phases-and-wavelengths)),
so the fringes from different points on the light shift against each other. They blur
once the light's image on the receiver, its width times the screen-to-receiver distance
divided by the light-to-screen distance, approaches the fringe spacing. The 3 cm square
light the single slit had before cast a 6 cm image against fringes about 10 cm apart.

- **Knife edge.** Sweep the receiver along x at y = 0 through x = 0. The screen covers
  the negative-x side. [Sommerfeld's half-plane solution](https://pmc.ncbi.nlm.nih.gov/articles/PMC4844525/)
  gives an independent reference for the ideal conducting half-plane with plane-wave
  illumination. The fixture's point light sends a spherical wave; match it in the
  comparison.
- **Right-angle wedge.** The faces border the x ≤ 0, z ≤ 0 quadrant, leaving a 270°
  exterior (UTD wedge index 3/2). The point light is at (−0.5, 0, 0.5) m. The wall
  sweep at y = 0 crosses the direct shadow boundary at x = 1 m. To test both the direct
  and reflected shadow boundaries, sweep virtual receivers on an arc centred on the
  edge in the xz plane. With angles measured from +z toward +x, the reflected and
  direct boundaries are at 45° and 135° respectively.
  The smooth metal material is a preview proxy. Use the conducting boundary conditions
  and polarization of the chosen analytic comparison.
  [Kouyoumjian and Pathak's conducting wedge](https://ntrs.nasa.gov/citations/19750029381)
  and [ITU-R P.526-16 §6](https://www.itu.int/dms_pubrec/itu-r/rec/p/R-REC-P.526-16-202511-I%21%21PDF-E.pdf#page=42)
  describe the perfect and finite conductor cases, respectively.
- **Double slit.** Sweep the wall along x at y = 0 through the central fringe.
  The paraxial fringe spacing near the centre is λ times the screen-to-wall distance
  divided by the slit-centre separation, or about 25 mm. For a quantitative reference,
  sum the fields from the two openings before computing intensity. The geometry is a symmetric
  slit-only case inspired by
  [Steinberg and Pharr, *Wave Tracing*, Figure 3](https://doi.org/10.1111/cgf.70322),
  which compares UTD and Fraunhofer predictions and also studies a setup with reflectors.

For a quantitative comparison, use receiver irradiance or derive it from raw linear
wall radiance using the wall's Lambertian factor. Match the source and receiver geometry,
wavelength and material assumptions to the reference. The cook regression covers geometry
and lighting inputs. The [scalar paraxial Wave Tracing profile](../development/wave-optics-rendering.md)
exercises angular-spectrum propagation in its own tests. Its
[UTD connection](../development/wave-optics-rendering.md#utd-edge-diffraction-connections)
reproduces the knife-edge, wedge and double-slit geometry of these scenes in
`wave_edge_diffraction_tests.cpp`. Those tests compare it with Fresnel–Kirchhoff references for
absorbing screens, and with Sommerfeld's half-plane, Kouyoumjian and Pathak's conducting wedge
and the wedge's exact series on the CPU and GPU, as the
[analytic validation](../development/wave-optics-rendering.md#analytic-validation-of-the-utd-operator)
declares. Its
[Fraunhofer connection](../development/wave-optics-rendering.md#fraunhofer-edge-diffraction-connections)
reproduces the knife-edge and double-slit screens in `wave_fraunhofer_diffraction_tests.cpp`,
against the Kirchhoff area integral of the connection's Gaussian beam.

#### Analytic diffraction controls

A knife edge, a single slit and a double slit ship as editable Worlds in
`tests/scenes/diffraction/virtual-detector`. They are the matched controls of
[the UTD bench design](rendering-algorithms.md#reusable-utd-test-bench). Follow
[Measure the shipped diffraction Worlds](../development/editor-workspace.md#measure-the-shipped-knife-edge-and-slit)
to open and change them.
The finite `.luscene.json` inputs above remain for mesh import, endpoint and
wall-radiance checks. A [virtual detector](../development/render-graph-diffraction-templates.md#measure-a-field-on-a-virtual-detector)
is a measurement in the World. It needs no diffuse material or receiver
triangles, and adds no keys to the scene source format.

Each World holds the point light at (0, 0, 0.5) m, the screen at z = 0,
the wavelength at 5 mm and the detector centre at (0, 0, −1) m. +X runs along
columns, +Y along rows and +Z is the detector normal. The thin absorbing
screens extend along Y without end. The double slit changes only the screen of the
single slit: its source and detector are the same entities. The light-to-detector segment crosses
the screen at one third of the detector x coordinate. These intervals predict
**direct visibility only**: a blocked centre can still measure diffracted light.

| World | Open x on the screen (m) | Boundary lines | Directly lit x on the detector (m) | Status |
| --- | --- | ---: | --- | --- |
| Knife edge | x > 0 | 1 | x > 0 | `authoring/knife-edge.world.json` |
| Single slit | (−0.025, 0.025) | 2 | (−0.075, 0.075) | `authoring/single-slit.world.json` |
| Double slit | (−0.12, −0.08) and (0.08, 0.12) | 4 | (−0.36, −0.24) and (0.24, 0.36) | `authoring/double-slit.world.json` |

The first two Worlds build their screens from half-planes. The double slit is one
[planar mask](../development/render-graph-diffraction-templates.md#read-a-planar-mask-in-a-graph)
whose list of openings supplies the opaque central strip. Its boundaries 0 to 3 lie at
x = −0.12, −0.08, 0.08 and 0.12 m.

The window is 0.8 m square. The files store 121 × 121 cells with one
footprint sample, which is a point value at each cell's centre, so a column
lies on x = 0. With 120 × 120 cells x = 0 falls between columns.

| Check on the shipped files | Tolerance |
| --- | --- |
| Complex field at cell centres against the exact point-source solution, for 121 and 120 cells | 0.012/(kL) + 10⁻⁶ for each edge: 3.0 × 10⁻⁵ for the knife, 5.9 × 10⁻⁵ for the slit and 1.2 × 10⁻⁴ for the double slit |
| The same field with the light moved to (0.03, 0.05, 0.5) m | The same |
| Edges that a graph reads: one, two and four, with their identities, places and opaque sides | 1 µm |
| Relative power of the same cells, and mean power over 4 × 4 footprints for 61 and 60 cells | The power error that the field tolerance allows |
| Direct field changes at x = 0 (knife), ±0.075 m (slit), and ±0.24 and ±0.36 m (double slit) only, while the total field stays continuous | 10 µm on either side of the boundary |
| Knife power falls steadily into the shadow, and both slit fields are symmetric | Each cell |
| Double-slit power of a cell with 4 × 4 samples equals the mean of its four quarters with 2 × 2 | 10⁻⁶ |
| Doubling the double slit's footprint samples reduces the error of a cell's mean power | At least 3 times, for 1 to 2 and 2 to 4 samples along x |
| Saved, reopened, moved and undone Worlds, with the double slit's gap, width and Transform | Equal cells |
| Refused double-slit edits: touching, overlapping and inverted openings | The World, its identity and its cells stay equal |
| A graph redraws the same World, then an edited one | No cell accumulates; every record names the new World's revision |
| An off-window cube marks only the cells whose paths it crosses | Each cell |
| GPU graph against the CPU, in the Editor and in an installed SDK program | Field 1.5 × 10⁻³, power 4 × 10⁻³, position 1 µm |

The exact solution is Macdonald's field of a point source behind one
half-plane. A slit adds the changes of its two edges, and the double slit adds the
fields of its two openings, with their phases. The reference shares no code with the
detector and takes no visibility from it. Light that diffracts at one edge and then
at another is in neither the reference nor the detector, so agreement
does not measure that omission.

![Relative power of the three Worlds along y = 0, and the phase of the double slit's field. Points of the exact solution lie on every curve. The double slit's power without interference jumps at the shadow edges and misses the measurement](../assets/editor/virtual-detector-diffraction-worlds.png)

**Negative control.** Adding the powers of the direct and edge terms, instead of
their fields, misses the double slit's power by up to 0.83 and jumps at the shadow
edges. The tests require a miss above 0.1 in each World, so a detector that dropped
interference would fail.

**Paraxial comparison, reported separately.** Fresnel–Kirchhoff openings keep only the
quadratic phase of each path. At every tenth cell of the double slit's middle row that
field differs from the measurement by up to 0.10. It is another approximation, so no
tolerance above uses it.

**Separate observable.** The detector measures relative power on a passive window. The
brightness of the wall in the finite `.luscene.json` scenes includes the wall's
material, the ends of the screen and the light's intensity. Do not compare the two
numbers.

`world_diffraction_worlds_tests.cpp`
runs the Editor checks, and `tests/sdk_consumer/diffraction_worlds` reads the
same saved files with an installed SDK. The
[coverage ledger](../development/gpu-coverage-ledger.md) lists the adapters.
[Unresolved cells](../development/render-graph-diffraction-templates.md#unresolved-cells)
lists the failures and their repairs.

To repeat the raw CPU and GPU comparison, configure the consumer against an installed
SDK and the pinned shader tools, then run its tests. On macOS add the compiler and
sysroot options that `renderer-consumers` passes in `scripts/ci/macos_native.py`.

```bash
cmake -S tests/sdk_consumer/diffraction_worlds -B out/diffraction-sdk -G Ninja \
  -DCMAKE_PREFIX_PATH="<installed SDK>;<its dependencies>" \
  -DLUDUS_SLANG_COMPILER=<slangc> -DLUDUS_SPIRV_CROSS=<spirv-cross>
cmake --build out/diffraction-sdk
ctest --test-dir out/diffraction-sdk -R ludus_sdk_diffraction_ -V
```

Each test compares 14,641 cells of the saved grid, 3,721 cells with 4 × 4 samples, and
the saved grid again with the light off the axis. On an Apple M5 with Metal the largest
difference between CPU and GPU was 4.0 × 10⁻⁶ in the field and 4.5 × 10⁻⁶ in the
power, over all three Worlds. The CPU's field was within 5.0 × 10⁻⁵ of the exact solution.
Run the program with `--profile` after its World to write 801 cells along y = 0 as
`profile` lines: x in metres, then the CPU's real part, imaginary part and power, the
GPU's three, the exact real and imaginary parts, and the power without interference.
`python tests/sdk_consumer/diffraction_worlds/plot.py knife.log slit.log double.log plot.png`
draws the figure above from three such logs with Matplotlib.

The SDK [compares detector responses](../development/render-graph-diffraction-templates.md#calibrate-a-planar-detector)
on each saved World. With the screen and light fixed, it switches from uniform
to linear sensitivity on a 5 × 5 grid of 4 × 4 footprints, then moves only the
detector 0.1 m along X. Worlds without `virtualDetector.response`
use `uniformV1`. Choose `linearXV1` for the calibrated ramp.

##### Equivalent slit constructions

Use a [World construction](../development/editor-workspace.md#save-a-planar-construction)
for [planar CSG](rendering-algorithms.md#planar-csg-for-slit-screens).
Keep the source, detector and screen frame above fixed. These are alternative
ways of authoring the same physical region in the
[slit walkthrough](rendering-workflows.md#build-single-and-double-slits-in-the-viewport).
They add no keys to version 1 scene source. Preserve the finite
[aperture](#aperture) fixture separately.

| Control | Direct opaque geometry | Subtract from the plane | Oriented lines in ascending local x (mm) |
| --- | --- | --- | --- |
| Single | Two outward half-planes | One 50 mm strip at zero | −25 (−X), +25 (+X) |
| Double | Exterior half-planes ending at −120 and starting at +120 mm, plus a 160 mm strip at zero | Two 40 mm strips centred at ±100 mm or their centred array with 200 mm pitch | −120 (−X), −80 (+X), +80 (−X), +120 (+X) |

Check interior probes separately from the exact transitions. For the double
slit, detector x = 0 and ±0.39 m are in geometric shadow. At ±0.30 m the
direct path is clear. Dropping the central strip would falsely illuminate
the centre. Reversing its occupied sides can block both openings. Test a
lateral source displacement to expose mirror errors.

Use [the same coherent measurement](rendering-algorithms.md#what-a-comparison-measures)
for every construction. Compare the raw field components, mean relative
power and validity at identical cells against an independent reference.
Keep an intentionally incoherent edge sum as a negative control. Removing a
diffraction candidate must leave the direct probes unchanged. Record the
input revision, model, tolerances and units with the detector plot.

##### Rectangular aperture controls

[Cut a rectangle in the World editor](../development/editor-workspace.md#cut-a-rectangle-in-a-screen)
to reproduce this visibility control.
Keep the point source, detector and axes from the
[analytic controls](#analytic-diffraction-controls). Subtract a centred
100 × 60 mm rectangle from the z = 0 plane. Retain a zero-thickness screen.
Save the editable operands, local dimensions, poses and stable IDs. Derive
the contours on evaluation. The existing [finite mesh aperture](#aperture)
and version 1 parser stay unchanged.

For the direct visibility control, count an exact rim hit as opaque.
A detector position `(x, y, −1)` in metres crosses at `(x/3, y/3, 0)`.
It is clear through the opening only when `abs(x) < 0.15` and
`abs(y) < 0.09`. Test exact ties separately from probes on either side.
This convention for direct hits says nothing about the limiting field.

| Detector point in mm | Infinite screen | Finite 200 × 140 mm plate with the same hole |
| --- | --- | --- |
| (0, 0), (149, 89) | Clear | Clear |
| (150, 0), (0, 90), (150, 90) | Opaque rim | Opaque rim |
| (151, 0), (0, 91) | Blocked | Blocked |
| (330, 0) | Blocked | Clear beyond the plate |

Reflect the probes across each axis. Expect one inner loop with four
segments and four corners on the infinite screen. The centred finite plate
adds an opposite-winding outer loop with four of each. Rotate the cutter
90° in its plane and expect the projected half-extents to exchange axes.

For a clipping control, add a second cut spanning x = 30 to 70 mm and
y = −10 to 10 mm on the original screen. The union of the openings has
eight corners and eight sides on one loop. The original right edge survives
only above and below the new opening. The second cut's left side disappears.
A saved selection of the original right side needs repair after the split.

The [contour evaluator](../modules/foundation/geometry.md#evaluate-a-rectangular-opening)
regressions check these crossings, reflections, contour counts, the rotated
cutter and the split side. Projection from a saved World is still pending.

## Document layout

```json
{
  "format": "ludus.scene",
  "version": 1,
  "name": "Lit wall",
  "description": "A wall under one ceiling light.",
  "camera": {
    "eye": [0, 0, 3.4],
    "target": [0, 0, -1],
    "up": [0, 1, 0],
    "vertical_fov_degrees": 48.88790956083307
  },
  "materials": [
    {"name": "Wall", "model": "diffuse", "base_color": [0.8, 0.5, 0.25]},
    {"name": "Light", "model": "diffuse", "base_color": [0, 0, 0],
     "emission": {"radiance": [6, 6, 6], "two_sided": false}}
  ],
  "objects": [
    {
      "name": "Wall",
      "material": "Wall",
      "positions": [[-3.2, -2.2, -1], [3.2, -2.2, -1], [3.2, 1.1, -1], [-3.2, 1.1, -1]],
      "polygons": [[0, 1, 2, 3]]
    },
    {
      "name": "Ceiling light",
      "material": "Light",
      "positions": [[-0.8, 1.1, -0.8], [0.8, 1.1, -0.8], [0.8, 1.1, 0.2], [-0.8, 1.1, 0.2]],
      "polygons": [[0, 1, 2, 3]]
    }
  ]
}
```

### Root

| Member | Required | Meaning |
| --- | --- | --- |
| `format` | yes, and first | `"ludus.scene"`. Being first lets an importer recognise the file from a short prefix. |
| `version` | yes | `1`. |
| `name` | yes | Display name, 1–1024 bytes. |
| `description` | no | Free text, at most 1024 bytes. |
| `camera` | no | Becomes the imported World's start view. Without it the import frames the scene's bounds. |
| `materials` | yes | 1–256 materials. |
| `objects` | yes | 1–4096 objects. |
| `lights` | no | 0–128 [point lights](#light). |

### Camera

| Member | Meaning |
| --- | --- |
| `eye` | Centre of projection, metres. |
| `target` | A point the camera looks at, distinct from `eye`. |
| `up` | Approximate up direction, not parallel to the view direction. |
| `vertical_fov_degrees` | Full vertical field of view, in (0, 180) degrees. Omit it when `physical` gives a focal length. |
| `physical` | Optional [physical camera](#physical-camera) settings. |

### Physical camera

The optional `physical` block describes the camera's sensor, lens, shutter and
sensitivity. Its values become the start view's
[physical camera settings](camera-systems.md#physical-camera-model). A 50 mm
lens at f/2 focused 3 m away needs only this:

```json
"camera": {
  "eye": [0, 1.6, 4],
  "target": [0, 1.2, 0],
  "up": [0, 1, 0],
  "physical": {
    "lens": {"focal_length_mm": 50, "f_number": 2, "focus_distance": 3},
    "effects": {"depth_of_field": "physical"}
  }
}
```

Every member is optional and defaults to the Game default preset, which turns
defocus and motion blur off and leaves exposure to the view.

| Member | Value |
| --- | --- |
| `sensor.width_mm`, `sensor.height_mm` | Sensor size, default 36 × 24 mm |
| `sensor.gate_fit` | `"fill"` (default), `"overscan"`, `"horizontal"` or `"vertical"` |
| `sensor.anamorphic_squeeze` | Horizontal desqueeze factor, default 1 |
| `lens.focal_length_mm` | Focal length. It replaces `vertical_fov_degrees`. |
| `lens.f_number`, `lens.t_stop` | Aperture; the T-stop, when given, sets exposure only |
| `lens.focus_distance` | Metres in front of the eye, or `"infinity"` |
| `lens.blade_count`, `lens.blade_rotation` | Aperture blades, 0 for a circle; rotation in radians |
| `shutter.exposure_time_seconds` | Exposure time |
| `shutter.angle_degrees` | Shutter angle, instead of an exposure time |
| `shutter.frame_rate`, `shutter.offset_seconds` | Frame rate for the angle; opening time relative to the frame |
| `sensitivity.iso`, `sensitivity.compensation_stops` | ISO speed; positive compensation brightens |
| `exposure.policy` | `"physical"`, `"metered"` or `"manual"` with `manual_ev100` |
| `exposure.priority` | `"aperture"`, `"shutter"` or `"iso"`: what a metered camera keeps fixed |
| `exposure.min_…`, `exposure.max_…` | Metering limits: `f_number`, `exposure_time_seconds` and `iso` |
| `white_balance.temperature_kelvin`, `white_balance.tint_duv` | Adapted white; omit the block for no adaptation |
| `effects.depth_of_field`, `effects.motion_blur` | `"off"`, `"physical"` or `"override"` |
| `effects.override_f_number`, `effects.override_exposure_time_seconds` | Values for `"override"` |
| `metres_per_world_unit` | World scale, default 1 |

A camera has one authority for its field of view. Import rejects a camera with
both `vertical_fov_degrees` and `physical.lens.focal_length_mm` and names both
members. It also rejects an unknown member and a value outside its range, naming
the member and the range that is accepted.

### Material

| Member | Required | Meaning |
| --- | --- | --- |
| `name` | yes | Unique name that objects refer to. |
| `model` | yes | `"diffuse"`: ideal Lambertian reflection. `"metallic_roughness"`: the engine's metallic-roughness model. `"mix"`: a weighted sum of Lambertian and rough conductor reflection. `"project_brdf"` selects a [project BRDF program](#project-brdf-program). `"program"` selects a [closure program](#closure-program). `"hair_card"` selects a two-sided [hair card](#hair-card). `"skin"` selects [skin](#skin). `"coated_conductor"` selects [metallic paint](#coated-conductor), a dielectric coat over a rough conductor. `"medium_interface"` makes the material the boundary of an [absorbing medium](#medium-interface) and takes only `name`, `model` and `medium`. |
| `base_color` | yes, except for a medium interface | Linear Rec. 709 reflectance, each channel in [0, 1]. |
| `metallic` | no | `metallic_roughness`, `program` and `coated_conductor` only; [0, 1], default 0 (1 for `coated_conductor`). |
| `roughness` | for project BRDF | Perceptual roughness in [0.045, 1] for `project_brdf`. Optional in [0, 1] for `metallic_roughness`, `program`, `hair_card`, `skin` and `coated_conductor`, default 1. |
| `hair` | no | `hair_card` only: the strand controls described below. |
| `scattering_distance` | for skin | Linear Rec. 709 [skin](#skin) scattering distance in metres, each channel in [0, 0.1]. |
| `brdf` | for project BRDF | Versioned reflection program described below. |
| `program` | for program | Versioned closure program described below. |
| `weight` | for Mix | Conductor fraction in [0, 1]. The Lambertian lobe uses the complementary weight and `base_color`. |
| `conductor` | for Mix and coated conductor | Contains `alpha` (isotropic GGX width in [0.0001, 1]), `eta` (three positive real IOR channels), and `k` (three nonnegative extinction channels). Optical constants are at most 10000. A Mix conductor may instead name a measured metal with `index_spectrum` (`"silver"`, `"aluminium"`, `"gold"` or `"copper"`) and only `alpha`; see [spectral conductor indices](../development/polarimetric-wave-tracing.md#spectral-conductor-indices). |
| `coat` | for coated conductor | The [coated conductor](#coated-conductor)'s dielectric coat: `alpha`, `eta` and `thickness`. |
| `emission` | no | Supplies the material’s linear RGB emission. |
| `emission.radiance` | yes | Constant emitted linear Rec. 709 radiance in W/(sr·m²) per channel; finite and nonnegative. |
| `emission.two_sided` | no | `true` enables emission on both faces. The default enables it on the front face only. |
| `emission.mode` | no | `physical` (default) makes emitting polygons area lights. `display_only` shows the glow in direct Raster views with zero transport emission. |

### Project BRDF program

Give the material a unique `project/name` within the source document. An object
can use it by name, for example `"material": "demo/glaze"`.

```json
{
  "name": "demo/glaze",
  "model": "project_brdf",
  "base_color": [0.3, 0.5, 0.7],
  "roughness": 0.35,
  "brdf": {
    "version": 1,
    "weights": [0.25, 0.5, 0.25],
    "powers": [0, 4, 12],
    "fixed_dimension_reflection": true
  }
}
```

Version 1 evaluates a weighted sum of three reciprocal cosine-power terms.
Enter three relative weights in [0, 1] with a total of at least 0.001 and
three powers in [0, 32]. A zero weight disables its term. A zero power gives
a Lambertian term. Roughness brings every term toward Lambertian as it
approaches 1. The optional `fixed_dimension_reflection` boolean declares
continuous reflection with exactly three random values per proposal.
Its default is `false`.

See [assign and edit a project BRDF in World](../development/editor-workspace.md#assign-and-edit-a-project-brdf)
and the [transport contract](renderer-systems.md#project-brdf-programs).

### Closure program

A closure program describes a material as a weighted mixture of leaf lobes.
Named parameters compute the lobe weights and roughness from constants and from
the material's surface inputs. This example is a rusted metal. Its conductor
weight is the metallic input, and the rust's diffuse weight is the remainder
tinted orange:

```json
{
  "name": "Rust",
  "model": "program",
  "base_color": [0.6, 0.3, 0.1],
  "metallic": 0.7,
  "roughness": 0.4,
  "program": {
    "version": 1,
    "parameters": [
      {"name": "metal", "input": "metallic"},
      {"name": "rust", "one_minus": "metal"},
      {"name": "tint", "multiply": ["rust", [0.6, 0.3, 0.1]]},
      {"name": "rough", "input": "roughness"}
    ],
    "lobes": [
      {"operation": "diffuse", "weight": "tint"},
      {"operation": "conductor", "weight": "metal", "roughness": "rough",
       "eta": [0.2, 0.9, 1.1], "k": [3.9, 2.4, 2.2]}
    ]
  }
}
```

`parameters` is an optional list evaluated in order. Each entry has a unique
`name` and exactly one expression:

| Expression | Value |
| --- | --- |
| `"constant": c` | A number for all three channels, or three numbers. Magnitudes are at most 10000. |
| `"input": "base_color"` | The base colour, after its texture. `"roughness"` and `"metallic"` give that input in every channel. |
| `"add": [a, b]`, `"multiply": [a, b]` | Per-channel sum or product. |
| `"lerp": [a, b, t]` | Per-channel `a + (b - a) * t`. |
| `"one_minus": a`, `"clamp": a` | `1 - a`, or `a` clamped to [0, 1]. |

An operand names an earlier parameter or gives an inline constant. Name
references must point backwards, so a program cannot form a cycle. `lobes` lists
one to eight leaf lobes. Each lobe takes a `weight` operand whose three channels
scale the lobe:

| `operation` | Other members | Lobe |
| --- | --- | --- |
| `"diffuse"` | none | Lambertian reflection. |
| `"conductor"` | `roughness`, `eta`, `k` | Isotropic GGX conductor. Alpha is the square of the roughness operand. `eta` holds three positive and `k` three nonnegative channels, each at most 10000. |
| `"cosine_power"` | `roughness`, `power` | The [project BRDF](#project-brdf-program) cosine-power term with exponent `(1 - roughness) * power`, power in [0, 32]. |
| `"oren_nayar"` | `roughness` | Qualitative Oren–Nayar rough diffuse reflection. The `roughness` operand is σ, the standard deviation of the facet slope angle **in radians**, not perceptual roughness; it is clamped to [0, 1]. σ = 0 is Lambertian. See [the project Oren–Nayar lobe](renderer-systems.md#project-oren-nayar-lobe-under-renderer-owned-lights). |

A nested mix is written as a product of weights, so the mixture is always flat.
The material's `base_color`, `metallic` and `roughness` are the surface inputs.
They are also the metallic-roughness approximation that raster profiles draw.

An ordered coat over a substrate is parameter layering: the coat lobe takes the
coat's reflectance and the substrate lobe takes the complementary transmittance,
so the coat sits over the substrate and attenuates it. This example is the
[first opaque layered material](renderer-systems.md#the-first-opaque-layered-material),
a dielectric varnish over diffuse wood. The coat's normal-incidence reflectance
`((eta − 1) / (eta + 1))²` of index 1.5 is 0.04; the wood substrate is weighted
by `1 − 0.04`:

```json
{
  "name": "Varnished wood",
  "model": "program",
  "base_color": [0.32, 0.17, 0.08],
  "metallic": 0,
  "roughness": 0.18,
  "program": {
    "version": 1,
    "parameters": [
      {"name": "coat_reflectance", "constant": 0.04},
      {"name": "coat_transmittance", "one_minus": "coat_reflectance"},
      {"name": "wood", "input": "base_color"},
      {"name": "substrate", "multiply": ["coat_transmittance", "wood"]},
      {"name": "coat_roughness", "input": "roughness"}
    ],
    "lobes": [
      {"operation": "diffuse", "weight": "substrate"},
      {"operation": "cosine_power", "weight": "coat_reflectance",
       "roughness": "coat_roughness", "power": 24}
    ]
  }
}
```

The lobe order records the layer order: the substrate lobe first, the coat lobe
over it. Raising `coat_reflectance` deepens the varnish; a black `base_color`
under the same coat leaves the coat reflection alone, which is the companion
patch of the fixture.

The reader compiles the program into bounded register code:
- At most 32 values, counting inline constants.
- At most 8 distinct constants.
- At most 8 values live at once.

It drops parameters that no lobe uses, and it reuses a register after the last
read of its value. A program that exceeds a limit fails with `LIMIT_EXCEEDED`
and a message that names the fix. The cook stores programs in LUSCN version 11; see
[closure programs in the renderer](renderer-systems.md#material-closure-programs).

### Hair card

A `hair_card` material shades a two-sided card whose highlights follow an authored
strand direction. Base colour and roughness keep their usual meaning; hair has no
`metallic` member. Every `hair` member is optional.

```json
{"name": "Hair", "model": "hair_card", "base_color": [0.35, 0.22, 0.12], "roughness": 0.35,
 "hair": {"strand_direction_degrees": 90, "primary_shift_degrees": -5,
          "secondary_shift_degrees": 7.5, "primary_weight": 0.1, "secondary_weight": 0.05}}
```

| Member | Meaning |
| --- | --- |
| `hair.strand_direction_degrees` | Strand direction in the card's plane, in [−180, 180]. Zero follows the surface tangent (increasing texture U) and 90 the bitangent. A card without tangents or texture coordinates uses the horizontal tangent `+Y × normal`, so 90 runs up a vertical card. Default 0. |
| `hair.primary_shift_degrees` | Tilt of the untinted primary highlight toward the card normal, in [−30, 30]. Default −5. |
| `hair.secondary_shift_degrees` | Tilt of the base-colour-tinted secondary highlight, in [−30, 30]. Default 7.5. |
| `hair.primary_weight` | Primary highlight weight in [0, 1]. Default 0.1. |
| `hair.secondary_weight` | Secondary highlight weight in [0, 1]. Default 0.05. |

The cook stores the material as a LUSCN v13 `HairCard` record. Scene sources have
no texture coordinates or masks; import a textured, alpha-masked card from glTF for
coverage and [make its World slot a hair card](../development/editor-workspace.md#make-a-slot-a-hair-card). See [raster hair cards](renderer-systems.md#raster-hair-cards) for the
shading model and its limits.

### Skin

A `skin` material is a dielectric whose diffuse lighting spreads under the
surface over a per-channel distance, like light in human skin. Its surface
reflection is the metallic-roughness model with zero metallic: Lambertian
diffuse from `base_color` and a GGX specular lobe from `roughness`.

```json
{"name": "Skin", "model": "skin", "base_color": [0.8, 0.5, 0.4],
 "roughness": 0.45, "scattering_distance": [0.012, 0.006, 0.003]}
```

`scattering_distance` is required: write `[0, 0, 0]` for no spread, which shades
exactly like the same `metallic_roughness` material. `metallic` is rejected
because skin is a dielectric. Distances are in metres, so the object must be modelled at real scale; human skin spreads
red light furthest, over millimetres. The cook stores the material as a LUSCN
v14 `Skin` record. An imported material becomes skin per World slot with
[make a slot skin](../development/editor-workspace.md#make-a-slot-skin).

The clustered deferred profile, which the engine's default render graph uses,
spreads skin's diffuse lighting over the distance with a screen-space filter
([raster skin diffusion](renderer-systems.md#raster-skin-diffusion)). Other
raster profiles show skin as its metallic-roughness surface. The CPU oracle and
GPU-compute reference tracers carry light from each entry point to exit points
of the same connected skin surface using the reference skin diffusion profile.
The [finite-slab correction](renderer-systems.md#finite-slab-correction)
allocates that diffuse light between the near and far faces of thin features. The
skin's base colour is the diffuse reflectance of a thick piece of it. A thin
piece reflects less and transmits the rest that it does not absorb.
GPU previews and render-graph ray passes shade its surface reflection only. See
[hair and skin rendering](renderer-systems.md#hair-and-skin-rendering).

### Eye

A material with `"model": "eye"` requires an `eye` object and the usual
`base_color`. It accepts optional `roughness`. Omit `metallic`. The authoring
values below are the defaults offered by the World inspector.

```json
{
  "name": "Eye",
  "model": "eye",
  "base_color": [1, 1, 1],
  "roughness": 0.36,
  "eye": {
    "cornea_index": 1.376,
    "iris_radius": 0.43,
    "limbus_radius": 0.52,
    "iris_depth": 0.24,
    "wetness": 0.65
  }
}
```

The dimensionless index is in [1, 2]. The iris radius is at least 0.01 of a
globe radius. The outer limbus is at least 0.01 beyond it and at most 0.95.
Depth is in [0, 0.5] globe radii measured back from the corneal apex. Wetness
is in [0, 1]. The [raster eye geometry and UV contract](renderer-systems.md#raster-eye)
applies to meshes using this material.

### Coated conductor

A `coated_conductor` material is opaque metallic paint: one ordered layer of a
rough dielectric coat over a rough conductor, with a non-scattering absorbing
medium between them. It is the
[coated conductor layer](renderer-systems.md#coated-conductor-layer), pbrt-v4's
`coatedconductor` with zero medium albedo.

```json
{"name": "Metallic paint", "model": "coated_conductor",
 "base_color": [1, 0.766, 0.336], "roughness": 0.3,
 "coat": {"alpha": 0.05, "eta": 1.5, "thickness": 0.01},
 "conductor": {"alpha": 0.09, "eta": [0.143, 0.374, 1.442], "k": [3.983, 2.385, 1.603]}}
```

Both `coat` and `conductor` are required:

| Member | Range | Meaning |
| --- | --- | --- |
| `coat.alpha` | [0.001, 1] | Isotropic GGX alpha of the coat. A smoother coat needs a delta interface, so use 0.001. |
| `coat.eta` | [1, 10000] | Real index of the coat. Index 1 neither reflects nor refracts. |
| `coat.thickness` | [0, 10000] | Optical thickness of the medium beneath the coat. 0 absorbs nothing. |
| `conductor.alpha` | [0.0001, 1] | Isotropic GGX alpha of the conductor. |
| `conductor.eta`, `conductor.k` | (0, 10000] and [0, 10000] | The conductor's RGB complex index relative to the outside. The layer divides it by the coat's index. |

`base_color`, `metallic` (default 1) and `roughness` are the raster
approximation; reference tracers read only the coat and the conductor. An index-matched coat
(`eta` 1, `thickness` 0) leaves the bare conductor, the control of the
engine's metallic-paint panel. Each invalid member fails with a message that
names its range and repair, and `coat` on any other model is rejected. The cook
stores the material as a LUSCN v15 `CoatedConductor` record: `AlphaU` holds the
coat alpha and `AlphaV` the conductor alpha, then `CoatingEta`,
`CoatingThickness` and the conductor's `Eta` and `K`. World creates the same
model from a slot with
[Make Coated Conductor…](../development/editor-workspace.md#make-metallic-paint-from-world).

Fixed-dimension profiles such as Rao-Blackwellized Metropolis reject the layer's
internal walk before they trace.

### Medium interface

A `medium_interface` material is the invisible, index-matched boundary of one
bounded homogeneous absorbing medium, like pbrt-v4's `interface` material with an
interior medium. Its objects neither reflect nor occlude. Together they must form
a closed surface whose polygons are wound counterclockwise seen from outside, so
their front faces point out of the medium. Several disjoint closed pieces may share
the material.

```json
{"name": "Ink", "model": "medium_interface",
 "medium": {"type": "homogeneous", "absorption": [0.5, 1, 2]}}
```

| Member | Meaning |
| --- | --- |
| `medium.type` | `"homogeneous"`, the only supported type. Any other type, such as a density grid, is rejected as `is an unsupported medium type`. |
| `medium.absorption` | Linear Rec. 709 absorption coefficient `σ_a` of the enclosed medium per metre, each channel in [0, 10000]. Transmittance along a length `d` inside is `exp(-σ_a d)`; zero is vacuum. |

A document declares at most one medium interface material, because overlapping
and nested media are unsupported. Scattering, emission and density members are
not part of version 1. The cook stores the material as a LUSCN v12
`MediumInterface` record. RT1 CPU-oracle and GPU-compute reference captures
render it as described in the
[homogeneous absorbing medium reference](renderer-systems.md#homogeneous-absorbing-medium-reference).
A World cannot import a medium yet: opening a cooked bundle with a medium in the
Editor names the material and asks you to remove its objects, then author the box
with the World's [Absorbing Medium preset](../development/editor-workspace.md#absorbing-media),
or to use a reference capture of the bundle.

### Object

An object is either explicit polygons (`positions` and `polygons`) or one
[aperture](#aperture) (`aperture`), never both.

| Member | Meaning |
| --- | --- |
| `name` | Unique, nonempty name. |
| `material` | Name of a declared material. |
| `positions` | World-space positions in metres, each `[x, y, z]` with every coordinate within ±1,000,000. |
| `polygons` | Each polygon lists 3–64 indices into the object's `positions`. |
| `aperture` | A parametric screen with a slit, described below, instead of `positions` and `polygons`. |

### Aperture

An aperture is a flat, opaque rectangular screen with a centred rectangular slit,
whose long edges are knife edges (the screen has no thickness). Its sizes are
parameters, so changing the opening is one number:

```json
{
  "name": "Slit screen",
  "material": "Black screen",
  "aperture": {
    "center": [0, 0, 0],
    "normal": [0, 0, 1],
    "up": [0, 1, 0],
    "screen_width": 3,
    "screen_height": 3,
    "slit_length": 0.8,
    "opening": 0.05
  }
}
```

| Member | Meaning |
| --- | --- |
| `center` | World-space centre of the slit, metres. |
| `normal` | Direction the screen's front face looks along; nonzero, normalised by the reader. |
| `up` | Direction along the slit; nonzero and perpendicular to `normal` (cosine at most 10⁻⁹). Across the slit is `up` × `normal`. |
| `screen_width` | Screen extent across the slit, in (0, 2,000,000] metres. |
| `screen_height` | Screen extent along the slit, in (0, 2,000,000] metres. |
| `slit_length` | Slit extent along `up`, in (0, `screen_height`] metres. |
| `opening` | Slit width across it, in [0, `screen_width`) metres. Zero closes the slit. |

The reader expands an aperture into up to four strictly convex quads, left and right
of the slit and then above and below it, omitting a part with no area. Their corners
count towards the position and corner limits, must stay within ±1,000,000 m, and are
exactly the corners you would write by hand: the single slit cooks to the same
triangles as when its screen was written as polygons.

### Light

A light is an analytic point light. All of its light leaves one point, so it is
spatially coherent; use it where diffraction fringes must keep their contrast. For an
area light, give a polygon object a material with `emission`.

```json
"lights": [
  {"name": "Point light", "type": "point", "position": [0, 0, 0.5], "intensity": [9, 9, 9]}
]
```

| Member | Meaning |
| --- | --- |
| `name` | Unique, nonempty name among the lights. The cooked scene keeps no light names. |
| `type` | `"point"`: isotropic emission from `position`. |
| `position` | World-space position in metres, each coordinate within ±1,000,000. |
| `intensity` | Linear Rec. 709 intensity in W/sr per channel, in [0, 1,000,000], on the scale of `emission.radiance`: a small polygon of radiance L and area A has intensity L × A along its normal. The single slit's 9 W/sr matches the 3 cm square of radiance 10,000 it replaced. |

## Conventions

- Space is the engine's world space: right-handed, +y up, metres. There are no
  per-object transforms or instances in version 1.
- A polygon's front face is the side from which its corners appear
  counterclockwise; its geometric normal follows the right-hand rule. One-sided
  emission leaves the front face.
- Polygons must be planar and strictly convex with distinct corners: every other
  corner lies strictly to the left of each edge (a sine above 10⁻⁹ relative to the
  edge and corner distances), and every corner lies within 10⁻⁹ times the longest
  edge of the plane through the first corner. This rejects collinear and repeated
  corners, reflex corners and self-intersecting orders, so fan triangulation and
  exact polygon oracles both apply.
- Numbers are read as IEEE binary64. Write the shortest decimal that round-trips
  when a value must be reproduced exactly.

## Validation and limits

The reader rejects the whole document on the first problem and names it by its JSON
path, for example `objects[2].polygons[0]: must be planar and strictly convex, with
distinct corners`. The import report shows that message as `MALFORMED_INPUT` (or
`LIMIT_EXCEEDED`). Unknown, missing and repeated members are errors, so a member
added in a later version cannot be silently ignored by an older reader.

| Limit | Value |
| --- | --- |
| Document size | 16 MiB |
| Names and description | 1024 bytes |
| Materials | 256 |
| Objects | 4096 |
| Lights | 128 |
| Corners per polygon | 64 |
| Positions in the document | 2²⁰ |
| Polygon corners in the document | 2²² |

These are the source format's own limits. The cooked scene must also fit the
[import profile](content-resources.md#import-profile-and-alpha-masks-luscn-v5),
whose emission and capacity limits the cook enforces.

## What the cook changes

- Each polygon becomes a triangle fan from its first corner, with its own vertices
  and its flat geometric normal, so shading never blends across polygon edges.
  Positions narrow to float32.
- An untextured base colour is kept exactly, as the linear reflectance factor over
  a white swatch, not as an 8-bit sRGB swatch.
- Each light becomes an analytic point light of the cooked scene with its exact
  intensity and the range the cook derives from the scene extent. The World lists it
  as an imported light.
- Emitting materials become required area lights with their exact radiance. Like
  pbrt area lights, their surfaces reflect as white rough `metallic_roughness` in
  LUSCN; the report records `MATERIAL_APPROXIMATED` when the authored surface
  differs.
- LUSCN stores no reflection sidedness, so how a renderer shades back faces is its own
  choice, as for other imports. Emission keeps its sidedness.
- `ludus-cook import` and tests cook an aperture as its quads, like any object. The
  Editor's **Import scene…** into a default World instead leaves each aperture out of
  the cooked bundle, with an `APERTURE_DEFERRED` note in the import report, and creates
  an aperture entity in the same undoable import. Its Transform places the aperture's
  frame and its **Aperture** component holds the sizes, so Properties edits the
  opening and World extraction regenerates the screen (see
  [apertures in the World](../development/editor-workspace.md#apertures)). The entity
  reflects as Lambertian with the material's base colour; the import warns when the
  material has other reflection terms or emission, which the entity does not keep.
  Reimporting the same file into the same World finds the entity it created and keeps
  its edits. A scene whose objects are all apertures has nothing left to cook, so its
  Editor import fails; add the scene's other geometry. Worlds with a project-owned
  schema cook apertures as quads.

## Implementation references

Polygon normals use Newell's method, credited to Martin E. Newell by Ivan E.
Sutherland, Robert F. Sproull and Robert A. Schumacker, "A Characterization of Ten
Hidden-Surface Algorithms", ACM Computing Surveys 6(1), 1974
(<https://doi.org/10.1145/356625.356626>).
