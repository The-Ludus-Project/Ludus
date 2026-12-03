# Focused wire study

Use the graph and views from this checkout for [Ludus #1418](https://github.com/The-Ludus-Project/Ludus/issues/1418).
Record the commit of the Editor build, the fixture commit and the SHA-256 of both
`.lurender.json` files with every session. Keep the fixture positions and
routes fixed across conditions. Use the same desktop, Qt platform, display
scaling, theme and viewport for each author. The launcher opens an isolated
copy in the native Renderer workspace with Properties hidden.

## Start a session

Build the Editor's `ludus_render_graph_configuration_tests` target. From the
checkout root, run the pilot on a desktop session with room for a 1200 × 760
logical-pixel workspace. Use the matching test binary from your build.

```sh
LUDUS_FOCUSED_WIRE_STUDY_ZOOM=100 \
  out/build/linux-clang-development/apps/editor/ludus_render_graph_configuration_tests '[.focused-wire-pilot]'
LUDUS_FOCUSED_WIRE_STUDY_ZOOM=80 \
  out/build/linux-clang-development/apps/editor/ludus_render_graph_configuration_tests '[.focused-wire-pilot]'
```

Each launch restores scene centre (555, 250), clears selection and starts with
tracing off. Keep that starting view for each task. Close and relaunch between
tasks if the author changes the view. Check that both endpoints and the relevant
crossing are on screen before timing. Use the current styles and controls
including wire selection, port highlighting and downstream dependency trace.

## Prompts

Show the author one prompt at a time. Start the timer when the prepared view and
prompt are both visible. Stop on the first committed answer and record the exact
response. Ask for the node ID and input port together. Allow the author to read
card and port labels. Skip wire tooltips, connection menus and the Execution Plan
during the timed task because they disclose the connection. After the response,
ask where the author lost track of the wire or used an alternate route to verify
it. Record any help and keep the first response even if the author self-corrects.

| ID | Preparation | Prompt |
| --- | --- | --- |
| P | Demonstrate on the short wire leaving the `cool` card | Follow the wire from `cool.color`. What node and input port receive it? |
| A1 | Select the wire leaving `upper` near its output | Follow the selected connection from `upper.texture`. What node and input port receive it? |
| A2 | Switch on downstream trace for `lower` | Follow the first hop from `lower.texture`. What node and input port receive it directly? |
| B1 | Select the wire leaving `lower` near its output | Follow the selected connection from `lower.texture`. What node and input port receive it? |
| B2 | Switch on downstream trace for `upper` | Follow the first hop from `upper.texture`. What node and input port receive it directly? |
| H | Point at the output port on `upper` without selecting it | Follow the wire highlighted by this port. What node and input port receive it? |
| C1 | Select the wire leaving `neutral` | Follow the selected connection from `neutral.color`. What node and input port receive it? |
| C2 | Switch on downstream trace for `reference` | Follow the first hop from `reference.texture`. What node and input port receive it directly? |

Score P as practice only. For selection prompts, position the pointer in empty
canvas after selecting the wire so card hover does not add more focus. For H,
leave the pointer on the output port until the response. For trace prompts,
select the named card and enable downstream dependency tracing before showing
the author the starting view.

For the baseline pilot, use three available graph authors unfamiliar with the
answer key. Give each author A1, A2 and C1 at one zoom and B1, B2 and C2 at the
other. Alternate which block goes first and swap the zooms across authors. Use
H once at the author's editing zoom. Rotate the task order within each block.
Keep the answer key hidden during the session.

## Moderator scoring

Keep this section out of the participant view. Use the following IDs in
`FocusedWireStudy / Default`. The destination must match both components.
Keep wrong destinations, incomplete answers and timeouts distinct. Preserve
each raw response alongside the score.

| ID | Source port | Destination port |
| --- | --- | --- |
| P | `cool.color` | `coolOut.texture` |
| A1 | `upper.texture` | `warm.color` |
| A2 | `lower.texture` | `cool.color` |
| B1 | `lower.texture` | `cool.color` |
| B2 | `upper.texture` | `warm.color` |
| H | `upper.texture` | `warm.color` |
| C1 | `neutral.color` | `referenceOut.texture` |
| C2 | `reference.texture` | `neutral.color` |

Retain one row per attempt with anonymized author ID, condition and order,
prompt ID, zoom, raw destination, elapsed seconds, score, first point of
confusion and any assistance. Report the crossing tasks and uncrossed controls
independently. If all three authors answer every scored baseline prompt
correctly at the assigned zooms, record the observed errors and times and close
the issue on the strength of that graph. A wrong endpoint attributable to a
crossing triggers the comparison. If the pilot surfaces an unclear prompt or practice effect, fix the procedure before
collecting comparison data. An isolated formative observation is grounds for
investigating a cue, with a shipping decision deferred until the comparison.

The same fixture can ask which Export reads imported version
`FocusedWireStudy/upper@0` for #1314. The expected root is
`FocusedWireStudy/warmOut`. Verify the logical uses with the accepted plan or
with the following command.

```sh
./scripts/ludus render-graph dump \
  apps/editor/tests/fixtures/focused-wire-study/crossings.lurender.json --resource-uses
```

## Comparison, if triggered

Compare current focus, a narrow casing at crossings and opacity dimming limited
to crossing distractors. Keep noncrossing wires at their normal activity or hub
opacity in the dimming condition. Cycle through all six orders of the three
styles and rotate task blocks and zooms independently. Repeat the same scored
tasks and starting views, keeping the answer key hidden. Record effect sizes
and uncertainty for paired per-author endpoint error and task times, separately
for crossings and controls.

Before comparison, use a minimum worthwhile reduction of one wrong crossing
endpoint per four scored crossing prompts (25 percentage points per author).
Allow at most a 10% increase in paired median completion time for crossings,
with no increase in control errors. Require the exact click order and route
persistence checks to pass. Keep the current cue if evidence is formative or
too uncertain to support a shipping decision.

If triggered, extend the fixture for the conditional cases on #1418. Score
editability, direction and false inferred dependencies independently. Use an
actual read-only link to test whether authors recognize its editability. This
checkout's ordinary canvas assembly constructs editable wires for authored edges
and configuration outputs. Establish a production source of a read-only link
before making an editability claim.

Measure the canvas separately using the same built test binary and Qt platform
for all styles.

```sh
QT_QPA_PLATFORM=offscreen \
  out/build/linux-clang-development/apps/editor/ludus_render_graph_configuration_tests '[.focused-wire-cost]'
```

This reports median and 95th-percentile GUI-thread microseconds for a port
hover update and synchronous viewport repaint at each zoom, warmed before
collecting 200 samples. Compare elapsed cost on the same machine with the
same build flags, Qt version and platform.
The canvas regression uses the same graph for hit order, selection, tracing,
undo and persisted route checks.

The reusable fixture, task prompts and scoring follow Jianu et al.,
[*VisUnit*, CHI 2025, §§4.1–4.2](https://doi.org/10.1145/3706598.3713104).
The pilot and decision rule follow Malpica et al.,
[*Effective User Studies in Computer Graphics*, Eurographics 2023](https://doi.org/10.2312/egt.20231030).
