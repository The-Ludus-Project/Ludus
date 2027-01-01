# Runtime UI architecture

Status: U0 implemented in `Ludus::Ui`. U1 is in progress: the
[render adapter](#u1-render-adapter) (`Ludus::UiRender`), its clip/hit
qualification and the [text adapter](#u1-text-adapter) (`Ludus::UiText`) with
atlas exhaustion and device-loss handling are implemented. The installed SDK
[qualification](ui-validation.md#u1-text-adapter) covers native display-scale
raster sizing, a fractional filter-footprint control and
[horizontal-origin and baseline-phase sweeps](ui-validation.md#shaped-fractional-origins-and-baseline-phase).
At 8 px UiText keeps one atlas bitmap per glyph and raster size
([decision](ui-validation.md#8-pixel-raster-decision)).
Exploratory captures with tight glyph quads found a backend difference at the
half-pixel vertical phase, which the one-texel gutter geometry removed.
U2 adds retained semantic and modal input, bounded text editing, and the
macOS AppKit accessibility projection. The
[validation record](ui-validation.md#u2-modal-input-and-accessibility) tracks
the installed-SDK Sandbox journey and its live qualification. [U3](#u3-authoring-and-live-settings) adds an opt-in document reader, a native settings preview and an installed SDK example. [U4](#u4-virtualized-lists-and-update-scaling) adds bounded large-list virtualization, explicit dirty revisions, selective template-layout caching, redraw-interval reflow transitions, wheel delta conversion, opt-in section slowdown and opt-in fast-traversal overview.

## Decision and current constraints

Use a small, renderer-independent, bounded document resolver with retained
interaction state and game-owned data. Submit plain value descriptions; resolve
layout once; route ordered events against that exact layout; apply returned
actions; consume paint and semantic geometry. There are no widget inheritance
hierarchies, callbacks into game code, pointers as identities, ECS dependency,
implicit global context, script VM, or platform objects in the core.

The current RHI admits one fullscreen draw with up to 16 KiB of uniforms, no sampled textures, vertex/index
buffers or scissor API. Native `Ludus::Text` owns shaping/rasterization; its web
bootstrap and GPU atlas are pending. The Editor uses Qt. Browser game controls
already use accessible DOM. Those boundaries determine the first delivery:
solid rectangles, layout, focus and pointer ownership, plus a real HUD consumer.
General UI rendering and text input require subsequent capabilities.

A AAA production UI must eventually support shaping/bidi/fallback, IME,
controller navigation, accessibility, localization, virtualized lists, animation,
authoring and inspection. Calling U0 a complete AAA toolkit would be misleading.
Its value is a small tested foundation and a migration seam that does not require
those systems to be invented simultaneously.

## Alternatives considered

| Approach | Strength | Decision for Ludus now |
| --- | --- | --- |
| Qt for editor and DOM for browser forms | Existing native controls, input methods and accessibility | Keep these adapters for their current surfaces. Do not port the Editor to a game HUD toolkit. |
| Dear ImGui | Established debug UI API, game-owned data | Suitable as a future optional developer overlay. Introducing it now still requires rendering capabilities absent from the current RHI; it does not remove the player UI requirements. |
| RmlUi | Established document/style and renderer boundary | Re-evaluate for complex authored screens once the renderer/text adapter exists. Avoid duplicating a complete rich document engine in U0. |
| Fully custom retained widget/object hierarchy | Flexible arbitrary behavior | Reject initially: ownership, callbacks, state synchronization and invalidation increase the maintenance surface. |
| Bounded value documents plus retained focus/capture | Small explicit contracts; reusable across current render/platform constraints | Adopt for U0 HUDs and simple controls, with deliberate feature limits and a measured expansion path. |

## Baseline before the Gems review

1. Application models remain the source of truth. Documents are immutable value
   snapshots, and actions carry stable IDs back to the application.
2. Keep a persistent surface context for focus and capture, rather than retaining
   the application's data or rebuilding interaction state each frame.
3. Separate layout, events, painting, text services and platform bridges. Qt
   continues to serve desktop authoring; DOM continues to serve browser input.
4. Use logical pixels, deterministic flow/anchors and bounded storage. Avoid
   general CSS, global constraint solvers and a new dependency tree initially.
5. Make geometry and commands inspectable and GPU-free to test. Optimize based
   on captures and counters; do not promise performance without measurements.

This API/implementation separation follows the [Dear ImGui author's discussion](https://github.com/ocornut/imgui/wiki/About-the-IMGUI-paradigm):
immediate submission can coexist with persistent internal state. The
[RmlUi render interface](https://mikke89.github.io/RmlUiDoc/pages/cpp_manual/interfaces/render.html)
also demonstrates a useful boundary between UI output and renderer resources.
These support the separation, not an assertion that U0 matches either toolkit's
feature coverage or speed.

## Gems review and resulting changes

The index is a discovery aid, not evidence of an article's contents. The
following chapters were read from the repository PDFs (Gems 3 is scanned;
its pp. 109-116 were rendered and OCR-transcribed).

| Article from `references/game-dev-gems-toc.md` | Useful finding | Change adopted | Limits |
| --- | --- | --- | --- |
| Gero Gerber, *A Flexible User Interface Layout System for Divergent Environments*, Game Programming Gems 8, 4.10, pp. 442-452 ([index](../../references/game-dev-gems-toc.md#L7410)) | Layout variants, safe regions and shared defaults avoid copied screens. Runtime-changing conditions cannot safely use initialization-only caches. | Viewport is an explicit safe-area rectangle; uniform DPI conversion belongs to the adapter. Fractional lengths and anchors coexist with logical fixed sizes. Future theme variants have explicit viewport/locale/input revisions. | Do not copy its XML condition-class hierarchy, arbitrary expression language, platform names, resolution exclusions or stretched virtual screen. U0 has no theme/variant parser. |
| Greg Seegert, *Real-Time Input and UI in 3D Games*, Game Programming Gems 3, 1.13, pp. 109-116 ([index](../../references/game-dev-gems-toc.md#L6886)) | Buffered events preserve brief transitions; authoring data and localization need separation; character input is different from raw gameplay key input. | Ordered event routing with immediate action results, explicit capture/consumption, stable action IDs independent of labels. Future text composition uses platform text events and Text shaping, never key-to-character synthesis. | DirectX8, Windows character APIs and wide strings are historical examples, not portable APIs to adopt. Network prediction is outside this UI change. |
| Hyunwoo Ki, *Optimizing a 3D UI Engine for Mobile Devices*, GPU Pro 1, VI.4, pp. 397-411 ([index](../../references/game-dev-gems-toc.md#L9051)) | Clip invisible work, reduce state changes, batch text, and selectively cache costly composites. | U0 emits only visible clipped rectangles in paint order. Future renderer batches adjacent compatible commands, retains atlas resources, and measures overdraw/cache costs. | Do not reorder translucent commands globally for texture batching. Do not adopt its device timings, 16-bit texture defaults, nearest filtering, manual resource GC or whole-panel caching as universal optimizations. |

The resulting architecture adds safe-area/scale revision ownership, a common
clip contract for rendering and hit testing, release consumption after a widget
is removed, and explicit text/IME milestones. These are engineering adaptations
of the articles, not their original implementations.

## Module boundaries

```
Game model / view descriptions / stable IDs
                  |
                  v
Ludus::Ui -> FoundationBase (public)
         -> FoundationContainers + FoundationMath (private)
                  |
       layout snapshot + paint commands + action result
          /                         \
Platform/DOM semantic adapter      Ludus::UiRender -> Renderer overlays -> RHI
          |                         |
 text composition events      Ludus::UiText -> GraphicsText -> Ludus::Text (native)
```

Ui does not link Platform, Input, Text, RHI, Qt or any third-party UI framework.
Input adapters translate platform records to ordered `Event` values. They route
UI before gameplay and honor `Consumed`; pointer IDs must remain stable for a
gesture. Multiple surfaces use different contexts. UI resolution and event
routing are main-thread operations. Rendering may copy committed commands into
its own frame storage; it cannot retain borrowed spans across document commits.

The game owns domain state and localized names and values. Ui owns geometry,
paint order, focus and capture. The retained tree derives from authored roles
and names. A browser adapter can project them through real DOM controls.
The [U2 native adapter](#u2-modal-focus-text-entry-and-accessibility) projects
the same meaning into AppKit.

## U0 document and lifecycle contract

`TryInitialize(capacity)` allocates two bounded buffers and an ID table once.
Capacity must be 1..65536; allocation failure returns `OutOfMemory`. It cannot
be resized in play. Destroy and recreate a context explicitly to change capacity.
No allocation occurs in document resolution, painting, focus or event routing.

`TrySetDocument(elements, viewport)` copies plain values into staging, checks
IDs, parents, finite geometry, enum ranges and RGBA channels, and resolves each
element once. Successful resolution publishes the complete staging buffer;
failure leaves the previous document, paint and interaction state intact. An
empty document is valid and clears obsolete focus. Input capture ownership stays
until release/cancel even when its target disappears, so a UI gesture cannot
release into gameplay. Identity is a nonzero application-owned 64-bit key;
reusing an ID for a different logical control during an active gesture is a
caller error. Labels, array addresses and submission indices are unsuitable IDs.

Parents are earlier indices in the submitted span. Submission order is paint
order and focus order; the caller emits the desired order explicitly. This
precludes cycles without traversal stacks, recursion or virtual dispatch. There
is no z-index sorter. Children inherit authored visibility and enabled state.
A hidden child consumes no flow space. Disabled controls paint but never focus
or activate. Disabled buttons still consume pointer gestures over their surface.
Decorations are pointer-transparent unless `BlockPointer` is set.

Layout uses logical pixels, top-left origin and +Y down. Fraction lengths use
the parent's content extent, after padding. Row/column flow overrides the child's
alignment on the flow axis; cross-axis alignment and explicit offsets still
apply. Flow does not auto-shrink or wrap. Overflow is clipped by default; explicit
`ClipChildren=false` permits overflow inside the ancestor clip. Viewport clipping
always applies. Hit testing uses half-open rectangles and the same clip as paint,
in reverse paint order. Zero-area boxes cannot focus. Extents/padding/gaps must
be finite and nonnegative; offsets may be negative. Malformed and overflowing
geometry are rejected, not silently converted into huge GPU coordinates.

The adapter converts framebuffer positions to logical coordinates with one
uniform scale and removes platform safe-area insets before resolution. It must
re-resolve before routing events following a viewport/DPI change. U0 does not
read DPI, rotate, infer device breakpoints or store stale viewport caches.

A button captures on down and activates on release inside its current clipped
rectangle; release outside cancels activation. Unrelated pointer releases cannot
activate it. Cancel/focus loss terminates capture. `GetHeld()` names the captured
control so the application can draw a press before its release activates anything.
It does not follow the pointer: a pointer dragged off the button still holds it
until release. `FocusNext/Previous` wrap in
submission order, skipping hidden/disabled/fully clipped elements; `Activate`
returns the focused button's ID. Platform repeat policy is the adapter's concern.
Applications apply returned actions after `Route`, preventing reentrant mutation.
U0 omits pointer movement/hover, multipointer gestures and keyboard press/release
capture. Those extensions must preserve gesture ownership, including cancellation.

Paint output is a sequence of clipped solid rectangles with straight alpha and
linear RGB. The renderer handles alpha composition and attachment encoding.
There are no resource handles or borrowed strings in the U0 document. Theme
selection is ordinary application data. A future renderer adds explicit typed
image/glyph resources and scissor commands without changing identity or input.

## Maintainability, debugging and optimization

A single implementation file owns validation, resolution and input state. The
public header uses Base and span only. Inspect `GetLayout()` to find the exact
ID, bounds, clip, enabled/visible state; inspect `GetPaintCommands()` to reproduce
paint order; inspect `InputResult` for ownership and action. `GetStats()` exposes
submitted elements, painted elements and layout visits. Add a debug view as a
consumer of this data, not a second layout/input system. Stable IDs connect a
future authored source location to screenshots and event recordings.

Normal resolution is O(capacity + elements), with open-addressed ID checking;
adversarial collisions can make validation O(elements squared). Capacity is
bounded and documents are trusted application values. Input hit testing/focus
lookup is linear in elements, which is appropriate for HUDs. A spatial index,
virtualized list or cached subtree requires an actual measured large-screen
consumer. U0 intentionally resolves full documents; there is no dirty graph or
hash-based change detection whose invalidation must be debugged.

GPU layout state never feeds back into layout. Preserve translucent order;
merge only adjacent compatible paint commands. Cache shaped runs by font face
revision, locale, bidi direction, text and wrap width. Cache layout only with
explicit dependency revisions. Prefer virtualization to clipping thousands of
live list items. Render-target caching requires measured benefit after accounting
for memory, invalidations and overdraw. Do not sample these counters inside a
text-shaping callback or use synchronous GPU queries on the UI path.

The Sandbox's six-command fullscreen uniform adapter is deliberately bounded.
It proves U0 on the current renderer, but per-fragment rectangle loops scale with
screen area and are not the eventual general UI renderer. U1's
[render adapter](#u1-render-adapter) replaces it with scissored overlay quads.

## U1 render adapter

`Ludus::UiRender` (`ludus/graphics/ui_render/ui_render.hpp`) converts committed
`PaintCommand` values into the renderer's existing `OverlayList`. The list and
`OverlayRenderer` already own the indexed quad upload, R8 coverage sampling,
scissor and bounded versioning (see
[renderer overlays](renderer-systems.md#implemented-l2-mutable-versions-and-overlays)),
so UiRender adds no pipeline, shader or GPU resource of its own and Ui still
links no renderer code.

A `SurfaceMapping` names one uniform scale, the physical position of the logical
origin (safe-area insets) and the framebuffer extent. Physical point *p* maps to
logical (*p* - origin) / scale, computed in float64 and rounded once to float32.
`MapPhysicalToLogical` is that mapping; adapters use it for every pointer
`Event`. A physical pixel is painted for a command exactly when its centre maps
inside the command's half-open `Bounds`, with the right and bottom edges summed
in float32 as Ui hit testing sums them. `TryComputePhysicalRectangle` corrects
its float64 estimate against the float32 mapping, so a pixel-centre tie (logical
34.25 at scale 2 lands on physical 68.5) resolves the same way for paint and
routing. Painted coverage and the activatable region therefore agree pixel for
pixel at integer and fractional scales; GPU tie-breaking rules never decide an
edge because every quad edge lies on a pixel boundary.

Each command carries its effective clip (`PaintCommand::Clip`, the same clip hit
testing uses). Its quad is the snapped clipped bounds, and its scissor is the
snapped clip. Bounds never exceed the clip in real arithmetic; if float32
rounding of the clipped right/bottom edge would leave a painted pixel outside the
snapped clip, the scissor grows to include it rather than diverging from routing.
Commands that cover no pixel centre are culled. Adjacent commands with the same
clip merge into one draw; translucent order is never changed. UiText labels
share this scissor contract; image commands in later milestones will too.

`AppendPaint` validates the mapping and every command, then checks the list's
remaining vertices (six per quad) and runs, before appending anything. Every
failure leaves the list and report unchanged and does not count as a dropped
overlay command. `PaintReport` records commands read, quads, culled commands and
new runs; these are the batching counters U1 acceptance measures. The overlay
list's bounds (512 quads, 256 runs per prepared version) are the current limit;
a document needing more must split across prepared versions or wait for a
measured larger list.

Qualification lives in two places. The CPU tests in
`modules/graphics/ui_render/tests` check the pixel-centre rule over 1260 edge,
scale and origin combinations, and route a press at every pixel of the
clip/hit document at scales 1, 1.5 and 2 and after a resize. The installed-SDK
fixture `tests/sdk_consumer/ui_render.cpp` renders that document offscreen
through `OverlayRenderer`, reads the RGBA8 target back, and requires every
pixel's colour and routed press to match the snapped paint list, plus explicit
probes inside the clip, on its half-open edge, in the overflow and in the
sibling that follows the scissor change. Native CI runs it on the Linux
(Vulkan) and macOS (Metal) SDK jobs; the browser suite runs it on WebGPU and
WebGL 2 and requires byte-identical readbacks across both. Results and pending
evidence are in [UI validation](ui-validation.md#u1-render-adapter).

## U1 text adapter

`Ludus::UiText` (`ludus/graphics/ui_text/ui_text.hpp`) draws shaped text on Ui
elements as GraphicsText coverage quads in the runs UiRender emits. Ui still
links neither Text nor the renderer: a `Label` names its element by
`WidgetId`, the identity Ui already requires, and carries glyph quads the caller
prepared. Labels are adapter input beside the document, not document fields, so
`Element` stays a plain value and Ui never sees strings, fonts or atlas UVs.

`AppendUi` walks `GetLayout()` in submission order. For each element it appends
the element's fill exactly as `AppendPaint` would (the shared
`TryComputePaintQuad`), then every label naming the element. A later sibling's
fill therefore covers an earlier element's text, and a transparent element
(which emits no paint command) can still carry a label. A label is positioned
from the element's unclipped layout box: its pen origin and baseline are logical
offsets, mapped with the surface scale and origin and not snapped. Its scissor is
the element's effective clip, the clip its fill and hit region use; when the
element has a fill, the label reuses the fill's overlay style, so the fill and its
text share one draw. Text outside the element's own bounds is drawn where that
clip allows, so size the element to contain its ink or nest it in a clipping
element. Labels of hidden or absent elements append nothing. Each label records
the scale its glyphs were rasterized for, and a mismatch with the mapping is
rejected rather than drawn at the wrong raster size.

Each glyph is drawn over its whole filter footprint. The overlay samples the
atlas bilinearly, so a glyph at a fractional pixel position has ink up to one
texel outside its bitmap. `AppendUi` (and GraphicsText `AppendText`) therefore
draws every nonempty glyph as `text::ExtendIntoGutter` returns it: one texel
larger on each side, reaching into the cell's transparent gutter with matching
UVs, scaled by the quad's own pixels per texel. The boundary pixels sample zero
coverage, so a pixel centre lying exactly on a quad edge produces the same bytes
whichever way a backend's rasterizer breaks the tie. Labels keep the tight
quads that `PrepareText` returns; `LabelCache` compaction rewrites their UVs in
place, so extending them before submission would mismatch rectangle and UVs.
Glyph UVs must address a cell interior, which lies at least one texel inside the
page; others are rejected. The measurements behind this choice are in
[the U1 text adapter validation](ui-validation.md#fractional-atlas-filter-footprint).

The renderer's `CanMergeOverlayStyles` is the one merge rule; both adapters
count runs with it. `AppendUi` validates every label (including hidden ones),
command and glyph, and the list's remaining vertex and run capacity, before
appending anything, so failures change nothing. `UiTextReport` adds glyph,
culled-glyph and text-run counts to the fill counters, plus the pixel centres the
appended quads shade inside their scissors, including glyph gutters, which
divided by the framebuffer area is the overdraw factor. Glyphs whose extended
quad lies wholly outside their scissor are culled rather than uploaded. The browser build has all of this; only shaping is native.

### Label cache, atlas exhaustion and device loss

`LabelCache` (`ludus/graphics/ui_text/label_cache.hpp`, native only) holds at
most 32 labels of up to 64 glyphs, one per element, and the GraphicsText atlas
they sample. `SetLabel` copies a shaped run through `PrepareText`; the layout is
borrowed only during the call. The atlas key includes the physical pixel height,
so a run shaped for another display scale uses new cells and stale cells cannot
serve it; returning to an earlier scale reuses its cells without rasterizing.

When the live atlas is full, `SetLabel` compacts automatically: it copies the
coverage of the glyphs live labels use into a second CPU atlas (no rasterizing),
adds the new run there and swaps atlases. Compaction loses no authored data, so
it needs no confirmation (see "Errors offer solutions" in `AGENTS.md`). If the
run still does not fit, `SetLabel` returns `CapacityExceeded`, keeps every
label, including that element's last ready label, and the cells they address,
and reports a `LabelRepair` with the counts: `RemoveLabel` (all slots used),
`ShortenLabel` (more than 64 glyphs) or `ReduceGlyphs` (remove labels, use fewer
pixel sizes or shorten text). An application shows that repair with the counts
where the label was edited.

`GetAtlasRevision()` advances whenever labels may address cells a previously
published texture lacks; publish a new atlas texture then and keep earlier
textures until the overlay versions that sample them are released. The cache owns
no GPU objects. After device loss, reinitialize `OverlayRenderer`, publish
`GetAtlas()` to the new device and rebuild the list from `GetLabels()`; nothing is
shaped or rasterized again, and the application keeps presenting its last
drawable frame until the rebuilt version is ready.

The CPU tests in `modules/graphics/ui_text/tests` check paint-order interleaving,
run merging, parity with `AppendPaint` when no labels are attached, clip culling,
hidden labels, scale/origin mapping and atomic failures, plus Latin, Hangul and
right-to-left Arabic shaping fixtures, display-scale keys, compaction and the
failures that keep the last ready label. The installed-SDK fixture
`tests/sdk_consumer/ui_text.cpp` renders labels on a clipped document offscreen and
checks every pixel against a composite of the snapped fills and atlas coverage;
natively it also rejects an atlas-exhausting label and rebuilds every GPU object
after destroying the device, and both must reproduce the last frame byte for byte.
Results are in [UI validation](ui-validation.md#u1-text-adapter).

## U2 modal focus, text entry and accessibility

Publish an active dialog ID using DocumentOptions. The active scope includes
the dialog and its descendants. Background paint can remain visible. Tab and
Shift+Tab wrap inside the scope, skipping disabled or hidden controls.
Directional movement prefers controls overlapping the origin on the cross axis,
then uses center distance and submission order. Opening prefers the declared
initial focus and closing prefers the opener. If the opener disappeared,
declare a fallback ID. The first eligible control in submission order is the
final recovery target. A new dialog ID replaces the current modal scope.

Route keyboard and controller commands before gameplay. Set Control to a
stable nonzero physical identity, including the device, and supply Press,
Repeat and Release phases. Presses consumed by Ui retain ownership across
successful document replacement, modal closure and input-device changes. This
also suppresses repeated activation. Focus loss resets the ownership table
and pointer capture but keeps the focused control, including inside an active
modal, so input resumes there when the window regains focus. `CancelInput`
also clears focus. Adapters drop held inputs at that boundary and resume on
fresh presses.
Route UI pointer ownership before dispatching pointer events to the game.

A vertical scroll panel declares ScrollMaximum and ScrollOffset in logical
pixels, with clipping enabled. Route returns a clamped absolute ScrollRequest
for wheel events and for focus that needs revealing. Apply the request to the
game-owned offset and republish before the next input. SemanticScrollIntoView
reveals readable content without changing keyboard focus. Use the platform's
usable viewport for layout and hit testing.

Use TextEdit to retain bounded logical UTF-8, grapheme-aligned selection and
a separate IME preview. Selection and deletion follow Unicode 17 extended
grapheme boundaries, including combining marks, emoji sequences and Indic
conjuncts. A native editor can submit a visual bidi selection mapped back to
UTF-8 byte offsets. The text buffer preserves logical order for display shaping
and submission. The adapter routes the physical key to TextInput while the
focused field owns composition, then applies the host's commit or cancellation
event. Submission needs a fresh activation after the candidate key is
released.

CocoaAccessibility attaches to a main-thread NSView and copies the current
semantic snapshot into native accessibility objects. The active semantic tree
contains named groups, buttons, readable text, fields and status. It omits
decorative wrappers and background controls while a modal is active. Disabled
controls remain inspectable. Native button and focus requests return to the
same UI action route using stable IDs. Bind an AppKit text view to expose its
value, selection, bidi editing and composition. Publish after semantic, layout
or focus changes. Status changes for an existing node can request a VoiceOver
announcement without moving keyboard focus, with identical values suppressed.
The adapter reports unavailable on other platforms.

## U3 authoring and live settings

Use the native [settings example](../../examples/ui-settings/settings.ui.json)
to edit one player preference. Install a Development SDK from this revision.
The optional example needs Qt 6.4 or later with Widgets, the native SDK's C++23
toolchain, CMake and Ninja. Point `SDK` at its install prefix and make Qt
discoverable through `Qt6_DIR`. Use the same compiler, standard library, sysroot
and deployment target as the SDK. In a configured native shell run

```sh
cmake -S "$SDK/share/Ludus/ui-settings" -B out/settings -G Ninja \
    -DCMAKE_PREFIX_PATH="$SDK" -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build out/settings
ctest --test-dir out/settings --output-on-failure
cd out/settings
./LudusSandboxSettings settings.ui.json player.ini
```

Edit the **build copy** of `settings.ui.json`. Keep the original in the SDK
unchanged. Copy working revisions into your project before reconfiguring the
example. The installed source is also usable from an external Sandbox build
with `add_subdirectory`. Only this sample and the native Editor use Qt.
`Ludus::UiAuthoring` depends on Ui, Foundation and Localization. It has no
window, renderer or user-code validation hooks.

### Bind a control

Start with the two buttons under **High contrast** and **Default**. Both say
**Use**. Edit the `apply` message in `source` and its counterpart in
`translations.de`. Change a button's `asset` to `contrast`, `reset` or an empty
string for no symbol. This fixture maps the two keys to text glyphs. It does
not load image files. Keep the button's numeric `id` and earlier group
`parent` together. The button ID is the command binding. Action 101 selects
high contrast, 102 the authored default. Both save the player's choice.
Changing the text or symbol never rebinds an action. A new command requires a game handler and an entry in
the admitted action list. This fixture accepts exactly the two pairs.

Use Tab or the arrow keys to move, Return or Space to activate, or click.
The player polls the source every 300 ms on the GUI thread. Save a new
revision with the keyboard focus on 101. The selection and focus should
survive. Quit and reopen with the same INI path, then activate 102. A
different, empty profile belongs to a player who has not chosen yet. It starts
in high contrast when the system asks for more contrast, and with the authored
default otherwise. A saved choice always wins over the system. Reading the
system request needs Qt 6.10 or later. Omit the profile
for the user's Ludus/Sandbox settings location, or append `play de` after the
profile to select the expanded translation. Keep the profile separate from
the document.

### Preview a revision

In the native Editor choose **Tools → UI Settings…** and open the working
copy. Inspect the resolved name, parent, action, eligibility, rectangle,
preferred row threshold, effective gap and focus origin. The variant choice
previews the authored default or high contrast without reading player
preferences. Select **Expanded · de** to repeat a measurement in German.
The preview retains the last valid layout while the message identifies a
rejected draft revision. Fix the source before saving.

1. Select **Shared normal**. Both normal cells carry an asterisk. Use **Edit
   RGB…** to preview a color. The three columns show normal, focused and
   disabled fills. The contrast numbers use the actual opaque linear colors.
2. Select **Shared focused**. Only the first button inherits this value.
   The second has a local `focused` RGB triple in both variants. Set it to
   `null` to inherit. **Local focused · first** changes just that button.
   Cancel to discard the pending swatch. OK creates one undoable draft edit.
3. To exercise the warning, preview white as the shared focused color in
   the harbor theme. The first button fails. **Preview repair…** proposes a
   black or white background for the selected scope. Check both text and
   ring ratios before accepting. This aid does not enforce a general color
   policy. **Save and publish** atomically replaces the file after validation
   and a disk revision check. Reopen it to inspect the same binding.
4. Read the message for the views you are not looking at. It names a contrast
   failure in the other variant and a translation that no longer fits the
   preview width, so you do not have to try each choice from memory. It also
   checks the title, prompt and headings against the panel `surface`. Each
   entry says which scope to repair or which `themes` field to edit. These
   are warnings. You can still save.

![UI Settings previewing the authored default in the source language. The message under the preview reports the high contrast focus fill at text 1.00 and a German prompt that needs 794 px of a 620 px viewport.](../assets/editor/ui-settings-hidden-views.png)

Thanks to **Alan Dalton**,
[*Good designers, bad websites: a proposal*](https://alistapart.com/article/good-designers-bad-websites-a-proposal/)
(A List Apart, April 23, 2026), section "Recognizing accessibility issues while
designing", for applying Jakob Nielsen's "Recognition rather than Recall" to the
person making the design. Step 4 adapts that idea as measured checks on the
document. It does not use the article's personas.

### Source and publication contract

The UTF-8 JSON root has exactly `version` (1), `default` (theme key),
`themes`, `source`, `translations` and `nodes`. The reader admits at most
65,536 input bytes and 32 nodes. FoundationParsingJson rejects duplicate
keys and limits nesting and object members to 32. Each named theme defines
`surface`, `normal`, `focused`, `disabled`, `text` and `ring` as opaque
sRGB byte triples. The reader decodes to linear light once. Every node has

| Fields | Contract |
| --- | --- |
| `id`, `parent`, `role` | Unique nonzero unsigned ID, earlier group ID or zero for root, and group, text, button or decoration. Only registered IDs may be buttons. |
| `label`, `asset` | UTF-8 keys up to 128 bytes. Decorations have an empty label key. Nonempty names must resolve within the Context semantic byte limit. Assets are resolved by the app. |
| `bounds`, `minimum`, `gap` | Parent-relative [x, y, width, height], required width and preferred spacing in logical pixels. Components are nonnegative up to 1,048,576. Both extents must be positive. |
| `enabled`, `focused` | Boolean eligibility inherited from ancestors. Local focus fill or null. Disabled fill wins over focus. |

Call `ReadDocument` with borrowed source, registered actions and the desired
variant and locale. An empty locale uses `source`, an explicit locale selects
its complete table. A supplied prepared `localization::Catalog` takes precedence
and binds static messages in its domain using the catalog's own fallback
policy. Resolve dynamic messages outside this profile. Selection validates
the active message set. The result owns the chosen values. Keep the editable
source separately to retain unselected translations and variants.

Measure and adjust a private candidate, then call `PublishDocument` on the
existing initialized Context with the logical safe area. Replace the
application's accepted source and inspection data only on success. Use
`DocumentDiagnostic` for a known JSON byte offset or node index, ID and repair.
The Context retains its previous snapshot on failure. Draw current interaction
states with `ResolveFill`, effective eligibility from `GetLayout()` and
`GetFocused()`. A theme has no held color, so the sample swaps the fill and label
colors of the button that `GetHeld()` names, which keeps their contrast. Route
events against the same Context. Never recreate the
context to reload a file or recycle a captured ID for another command.

![Settings sample with High contrast held, before and after, in both themes](../assets/ui/held-button.png)

*UI Settings sample at 2x scale while a pointer holds **Use** under **High
contrast**. The button already had focus, so its earlier drawing did not change.*

### Settings layout policy

The example uses the panel width and height as caps, the prompt height,
the node minimum widths and the panel gap. It recomputes child positions
and sizes. A row needs the measured prompt, both measured group/button
minimums, two 16 px insets and two gaps of at least 8 px. Give up extra
gap first, then stack if the row still cannot fit. In the row the first
action grows and the trailing edge stays 16 px from the panel end. Widening
restores the preferred spacing. Selection uses the same font as painting.
Neither IDs nor focus order change at a breakpoint.

If a stack fails, compare the available width with the maximum measured
content or required control width plus both insets. Check the viewport and
parent width cap first, then the named control minimums and prompt.
Increase the cap, reduce an excessive local minimum or shorten the
translation. The example rejects overflow instead of wrapping or shrinking
the hit region. The general document reader imposes no breakpoints.

## U4 virtualized lists and update scaling

`VirtualList` (`ludus/ui/virtual_list.hpp`) virtualizes large variable-height
lists inside `Ludus::Ui` without adding renderer, platform, text or allocation
dependencies on hot paths. `TryInitialize` allocates all row, Fenwick prefix-sum
(`float64`), open-addressed ID hash, section metadata, recycled slot pool,
transition and bounded shared-cache storage once. Subsequent item updates,
height edits, scrolls, kinetic steps, `Update` calls and `PopulateElements`
emissions perform zero heap allocations.

### Explicit revisions, anchoring and slot recycling

- **Revisions.** `VirtualListRevisions` tracks `Data`, `Layout`, `Paint` and
  `Cache` separately; `Context::GetRevision()` advances on every successful
  `TrySetDocument`. When neither data nor layout is dirty and no transition is
  active, `Update` returns immediately and increments `SkippedUpdates`, leaving
  `Paint` unchanged.
- **Variable-height anchoring.** A `float64` Fenwick tree gives `O(log N)` row
  offsets, prefix updates and offset-to-row lookup. When a row above the
  anchored row grows or shrinks via `TrySetRowHeight`, the scroll offset shifts
  by the same delta so the anchored row and its owning section remain visually
  stationary, clamped to `[0, GetScrollMaximum()]`.
- **Identity over slot indices.** Focus, anchoring and active transitions are
  keyed by `WidgetId`, never by recycled pool slot index. `PopulateElements`
  emits one clipping root container plus the active visible slots for direct
  submission to `Context::TrySetDocument`.

### Selective layout caching and memory accounting

Following Tang and Linton (*Blending Structured Graphics and Layout*, UIST
1994), shared layout reuse is keyed by `(TemplateKey, ContentRevision,
FontRevision, AvailableWidthBits)` (with `-0.0` normalized to `+0.0`). Two
visible instances of the same template share work only when all four inputs
agree; distinct widths remain separate, font revision changes invalidate the
cache, and per-instance `WidgetId`, bounds, focus and hit targets stay distinct.
`IsSelectiveCacheEnabled = false` bypasses reuse for baseline comparisons.

Following Calder and Linton (*Glyphs: Flyweight Objects for User Interfaces*,
UIST 1990) and Calder and Weston (*Building User Interfaces with Shared
Objects*, §5.1 and Table 2), `GetMemoryReport()` reports `SharedCacheBytes` and
active/capacity entry counts separately from `PerRowStateBytes`,
`VisibleSlotBytes` and `SectionMetadataBytes`. Bounded LRU eviction keeps the
cache strictly within `MaxSharedCacheEntries` while preserving focus, clipping
and hit targets.

### Transitions, wheel conversion, kinetic slowdown and overview

- **Delayed redraws and reduced motion.** Row reflow transitions run against
  caller-supplied monotonic nanosecond timestamps (Hudson and Stasko, *Animation
  Support in a User Interface Toolkit*, UIST 1993, §4 and Figs. 6–8). A
  surviving row follows its smoothstep trajectory and lands on exact
  `TargetBounds` on the first update at or after the endpoint. When a slot is
  recycled to a different `RowId`—even during a redraw delay spanning the
  endpoint—the prior owner's transition is immediately discarded. Under
  `MotionMode::Reduced`, transitions and kinetic coasting are suppressed and
  layout changes land immediately.
- **Wheel conversion.** `ConvertWheelDeltaToCssPixels` matches the browser
  Platform contract in `modules/platform/include/ludus/platform/browser/window.h`
  (`Pixels = 1`, `Lines = 16`, `Pages = viewportHeightCss`; Quinn et al.,
  *Exposing and Understanding Scrolling Transfer Functions*, UIST 2012).
  `ApplyWheelScroll` optionally populates a `WheelTraceEntry` with raw delta,
  mode, CSS pixels, previous/next offset, clamping and frame index.
- **Opt-in section slowdown and overview.** `BoundarySlowdownMode` defaults to
  `Off` (preserving baseline scrolling). `OptInSectionSlowdown` applies bounded
  damping near named section starts only below `SlowdownBypassSpeed`, so fast
  long traversals pass through unimpeded (Kim et al., *Content-Aware Kinetic
  Scrolling for Supporting Web Page Navigation*, UIST 2014). `OverviewMode`
  also defaults to `Off`; `OptInFastTraversal` activates a compact overview flag
  above `OverviewEnterSpeed` and restores normal view below `OverviewExitSpeed`
  around the anchored identity without activating rows or altering focus
  (Igarashi and Hinckley, *Speed-dependent Automatic Zooming for Browsing Large
  Documents*, UIST 2000). Both are disabled under `MotionMode::Reduced`.

### Bind a header to scrolling

Read the logical offset after scrolling and before laying out the header. For
example, to fade in a name and shrink a portrait to half size over 100 pixels,
include `<ludus/ui/virtual_list.hpp>` and use the same progress for both.

```cpp
constexpr ludus::ui::ScrollTransition PORTRAIT{0, 100};
const ludus::ui::float32 progress = PORTRAIT.ComputeProgress(list.GetScrollOffset());
const ludus::ui::float32 nameOpacity = progress;
const ludus::ui::float32 portraitScale = 1 - 0.5f * progress;
```

Change the two endpoints to choose where the effect starts and ends. Progress
is linear and clamps to zero and one. Non-finite inputs and empty or reversed
ranges return zero. A jump or reversal needs no history. For two effects on
one list, sample its offset once and pass it to each range. At 75 pixels the
portrait is 75% through its transition and an inventory range of 50–250 is
12.5% through its own. For independent panels, read each list separately.

The [U4 header example](../../tools/ui-scroll-trials/scroll_headers.hpp) binds
inventory height and summary opacity to that second range. It uses the same
clip for drawing and pointer routing. When the summary disappears, it sets
the Details button’s `Visible` flag to false in the same document update.
Opacity alone leaves a hit target. If Details had focus, the example moves
focus to Sort. Reversing the scroll makes Details reachable again without
moving focus. A held press that loses its target cannot activate Sort on
release.

With a native [Editor build](ui-validation.md#u4-virtualized-lists-and-update-scaling)
configured for Qt, build the optional example. Substitute your native preset
for `macos-clang-development` in both lines.

```sh
cmake --build --preset macos-clang-development --target ludus_ui_scroll_headers
out/build/macos-clang-development/tools/ui-scroll-trials/ludus_ui_scroll_headers
```

Scroll each panel independently. Use Tab or the arrow keys to focus a button
and Return to activate it. Press M to switch to reduced motion. The compact
portrait and name stay visible, and the inventory summary and Details button
switch off together at 250 pixels without intermediate motion. To reproduce
these views, append `--capture` and an existing output directory to the
executable command. This writes three PNGs using each range’s start, midpoint
and end.

| Expanded | Midway | Collapsed |
| --- | --- | --- |
| [![Large pilot portrait and full inventory header](../assets/ui/scroll-headers/expanded.png)](../assets/ui/scroll-headers/expanded.png) | [![Name appearing while the summary and Details button fade](../assets/ui/scroll-headers/midway.png)](../assets/ui/scroll-headers/midway.png) | [![Compact portrait with name and inventory capacity above Sort](../assets/ui/scroll-headers/collapsed.png)](../assets/ui/scroll-headers/collapsed.png) |

## Delivery sequence and acceptance

| Milestone | Deliverable | Acceptance |
| --- | --- | --- |
| U0 (this change) | CPU document layout, clipped rect paint, button routing/focus, SDK export, shared Sandbox HUD | Debug/Development and ASan/UBSan tests; format/tidy; installed native/web consumer; transactional failure/capture regressions; actual browser pixels |
| U1 (UiRender and UiText implemented) | RHI quad/index/texture/scissor capabilities; UiRender and UiText adapters, atlas uploads | Vulkan/WebGPU/WebGL 2 pixel parity; shaping fixtures, atlas exhaustion/device loss; no GPU work in Ui; batching/overdraw measurements |
| U2 | Semantic names/values, native accessibility, text edit/IME, modal scopes, controller direction navigation, scrolling | Keyboard/controller/host IME journeys; automated native accessibility-tree tests; composition/bidi/grapheme tests; focus restore and cancellation under removal/reload |
| U3 | Versioned authoring documents, shared themes/variants, localization, atomic hot reload, inspector | Bounds/ID/source diagnostics; rejected reload preserves live UI; portrait/ultrawide/DPI/safe-area/text-expansion matrix; no user-code callbacks in validation |
| U4 (VirtualList implemented) | Virtualized lists, explicit dirty revisions, selective cache/animation, wheel conversion, opt-in slowdown/overview | CPU scaling and memory measurements, invalidation, delayed-redraw and reduced-motion checks, Noto Sans repeated-vs-unique LabelCache check; real-device/player sessions remain open |

Do not claim a universal performance target before defining representative
screens and hardware. Record CPU resolution/input/paint time, allocation count,
capacity/high-water, quads/batches, atlas misses/uploads and overdraw separately.
The initial correctness suite exercises failure rollback, flow/clip consistency,
reorder identity, disabled/hidden ancestors, pointer ownership and focus loss.
Validation results and unfulfilled gates belong in `ui-validation.md`.
