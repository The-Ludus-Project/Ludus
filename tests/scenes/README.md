# Engine test scenes

Ludus scene source files (`.luscene.json`) for the scenes the engine's tests render,
and character busts in `characters/` with their licence records.
Import one into a project's World with **Import scene…**. See the [six subsurface scattering scenes](../../docs/architecture/scene-source-format.md#subsurface-scattering-scenes) for usage and third-party terms. The
[MakeHuman head](../../docs/architecture/scene-source-format.md#makehuman-head),
[generated human](../../docs/architecture/scene-source-format.md#generated-human),
[generated human with hair](../../docs/architecture/scene-source-format.md#generated-human-with-hair)
and [eyeball comparison](../../docs/architecture/scene-source-format.md#eyeball-comparison)
include ready-to-open Worlds, as do the
[knife edge, single slit and double slit](../../docs/development/editor-workspace.md#measure-the-shipped-knife-edge-and-slit)
for the virtual detector in `diffraction/virtual-detector/`. See
[Ludus scene source format and test scenes](../../docs/architecture/scene-source-format.md).

Import the [PureLight Rough Flower and SMS Figure 18 PBRT scenes](../../docs/development/benchmark-scenes.md#import-rough-flower-and-the-double-refractive-slab)
directly from `specular_transport/`. Select `scene-v4.pbrt` in either folder. Keep the adjacent files together.

For a twelve-bulb luminaire, import [Glass Chandelier](../../docs/development/benchmark-scenes.md#glass-chandelier-in-a-cornell-box)
from `specular_transport/GlassChandelier/`. Choose `scene-v4.pbrt` for rough glass or `direct.pbrt` for the exposed bulbs.
