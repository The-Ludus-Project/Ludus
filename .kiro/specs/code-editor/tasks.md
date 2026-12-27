# Code editor implementation milestones

All boxes start unchecked: nothing in this handoff has been implemented or
validated. Use [requirements.md](requirements.md) and [design.md](design.md) as
the contract and the
[architecture](../../../docs/architecture/code-editor.md) for rationale and
budgets. After each batch, update this file with the changed paths, commands,
results and remaining gates. Preserve working code and unrelated specs. Each
milestone ends with the [standard gates](#standard-gates).

## M0 - Revalidate and prepare

Requirements: CE21, CE25. Prerequisite: none.

- [x] Read `AGENTS.md`, `.kiro/steering/`, ADRs 0003-0005 and 0007, the
  architecture, and the existing editor files listed in design.md section 1.
- [x] Compare the checkout with the architecture's baseline table. Record the
  actual revision and any newer editor work in
  `docs/architecture/code-editor-decision-log.md`. Reuse compatible code; do not
  overwrite another implementation.
- [x] Add the keypress-to-paint latency probe through the existing editor
  profiling scopes, and the `[.benchmark]` corpus (real shaders, 100,000-line
  C++, 8 MiB JSON, a 1 MiB single line, typing during diagnostics, 100 cursors).
  Record baseline numbers for the current editor. *(Probe and corpus authored in
  the sandbox; baseline recorded on an Apple M5 on 2026-11-03, see
  [M0 baseline](#m0-baseline-2026-11-03).)*
- [x] Write the tree-sitter dependency ADR under `docs/decisions/`: library and
  grammar revisions, licenses, recipes, the Wasm build, warning handling and
  update policy. Verify each grammar's license and query set at the pinned
  revision. *(ADR 0026, opened as its own pull request; licenses verified MIT,
  exact tags/hashes recorded in M3's recipe change per the ADR.)*
- [x] Decide the owner of the sequence diff (recommended: FoundationContainers)
  and of the code-buffer recovery journal. *(Both recorded in the decision log.)*
- [x] Add the language registry skeleton with Slang and plain text, replacing
  the `CodeLanguage` switch statements without changing behavior.
- [x] Copy the decided shortcut resolution (architecture, "Settings, keymaps
  and EditorConfig", decided 2026-11-03) into the decision log, and list the
  existing commands and tests it affects.

Gate: the baseline benchmark results are recorded; the ADR is ready for review;
behavior is unchanged.

### M0 status (branch `codex/code-editor-m0`; ADR on `codex/code-editor-m0-tree-sitter-adr`)

Changed paths (M0 core branch):

- `docs/architecture/code-editor-decision-log.md` (new): baseline comparison,
  sandbox-toolchain deviation, sequence-diff and recovery-journal owners,
  shortcut resolution with affected commands/tests, registry-skeleton note.
- `apps/editor/src/internal/code_language_registry.h`,
  `apps/editor/src/code_language_registry.cpp` (new): Qt-free language registry
  skeleton (PlainText, Slang) replacing the hard-coded file-classification
  switch; `apps/editor/src/renderer_workspace.cpp` now classifies through it.
- `apps/editor/src/internal/code_latency_probe.h`,
  `apps/editor/src/code_latency_probe.cpp` (new): keypress-to-paint probe, idle
  until started; wired into `CodeEditor::keyPressEvent`/`paintEvent` with
  `LUDUS_PROFILE_SCOPE` zones (`CodeEditorKeyPress`, `CodeEditorPaint`).
- `apps/editor/tests/code_language_registry_tests.cpp`,
  `apps/editor/tests/code_latency_probe_tests.cpp` (new, `[code-editor]`):
  registry and probe regressions.
- `apps/editor/tests/code_editor_benchmark.cpp` (new, `[.benchmark]`): the six
  corpus workloads against the current editor.
- `apps/editor/CMakeLists.txt`: registers the new sources and tests; links
  `Ludus::FoundationProfiling` into `ludus_editor_code`.
- `docs/README.md`: indexes the decision log (ADR index line is on the ADR
  branch).

Changed paths (ADR branch): `docs/decisions/0026-tree-sitter-syntax-dependency.md`
(new), `docs/README.md` (ADR index line).

Gate status — **the standard gates and the baseline measurement could not be
run in this sandbox** (Amazon Linux 2023; system Clang 15 only, CMake 3.22 which
cannot parse the pinned `CMakePresets.json`, no Qt 6, no Conan, no LLVM 23). See
the decision log's "Sandbox toolchain cannot run the gates locally" entry. All
of `./scripts/build`, `./scripts/test`, `./scripts/check --all`, the sanitizer
lanes, `./scripts/check-build-budget`, `scripts/check-docs` and
`scripts/check-wiki` are **deferred to batch CI on the pinned toolchain**.
Local verification was limited to close reading against the C++23, naming,
standard-library (ADR 0003) and Qt-free-seam rules. The `[.benchmark]` corpus
records numbers only when built and run on a reference machine; those numbers
are **not yet recorded** and remain outstanding for M0's performance intent
(CE21), to be captured on a toolchain-capable host. Behavior is unchanged: the
registry reproduces the existing `.slang`-to-Slang mapping (with the documented
`.slangh` micro-deviation), and the probe is inert unless explicitly started.

### M0 baseline (2026-11-03)

Measured against `origin/develop` `a7239cb9` (before any M1 change) on branch
`codex/code-editor-m0-baseline`. This was also the first build of the M0 code.
Host: Apple M5 (10 cores, 16 GiB), macOS 26.6, Homebrew Clang 23.1.3,
Homebrew Qt 6.12.0, preset `macos-clang-development` (RelWithDebInfo),
`QT_QPA_PLATFORM=offscreen`. Concurrent agent builds kept the load average at
3.4-4.7, so this is not a quiet reference machine. The M9 qualification still
uses the native probe on quiet reference machines.

Commands:

```bash
./init.sh --cli --with-tests --with-editor --preset-only --skip-checks --skip-sanitizers --skip-sdk macos-clang-development
cmake --build --preset macos-clang-development --target ludus_code_editor_tests
QT_QPA_PLATFORM=offscreen out/build/macos-clang-development/apps/editor/ludus_code_editor_tests
QT_QPA_PLATFORM=offscreen out/build/macos-clang-development/apps/editor/ludus_code_editor_tests "[.benchmark][code-editor]" -r compact
```

Results:

- The M0 code compiled warning-clean.
- `ludus_code_editor_tests`: 57 test cases passed, 2 skipped. The skipped cases
  need `LUDUS_TEST_SLANGD`, which was not set.
- The `[.benchmark][code-editor]` corpus ran three times.

Each benchmark sample is one `x` key event sent through `keyPressEvent`, then
an undo, with 100 samples per workload. The p95 is nearest-rank. The table gives
the range of each figure across the three runs, in microseconds unless stated.
"Handling" covers key press and release, the document change, relayout and the
offscreen paint. "Key-to-paint" is the view's `CodeLatencyProbe`, measured from
the key's arrival to the paint that shows the edit.

| Workload | Handling p50 | Handling p95 | Key-to-paint p50 | Key-to-paint p95 | Budget check |
| --- | --- | --- | --- | --- | --- |
| Slang shader, 1,001 lines, lexical highlighter | 185-249 | 203-299 | 52-70 | 62-92 | Within 4 ms |
| 100,000-line C++ as plain text (6.7 M chars) | 1,302-1,554 | 1,359-1,671 | 807-1,001 | 838-1,077 | Within 4 ms |
| 8 MiB JSON as plain text (134,190 lines) | 133-154 | 148-175 | 117-135 | 129-153 | Within 4 ms |
| Single 1 MiB line | 917-934 ms | 959-1,111 ms | 657-673 ms | 693-794 ms | Fails by about 250x |
| Slang, 2,001 lines, 200 build markers | 1,428-1,597 | 1,484-1,977 | 1,015-1,129 | 1,055-1,366 | Within 4 ms |
| 100 inserts in one edit block (pre-M2) | 793-901 | 855-2,475 | n/a | n/a | Within the 8 ms 100-cursor budget |

Observations for later milestones:

- The single long line is the known Qt whole-block layout cost. CE22's
  20,000-unit long-line threshold (M1 file host, M3 formats) has to keep such
  files out of this path. This measurement is the evidence the escape hatch in
  the architecture's alternatives would be judged against.
- 200 static build markers cost about 7x the plain shader per keystroke. Live
  analysis diagnostics (M4) add more markers, so M4 should re-measure this case.
- The 100,000-line plain-text file costs about 10x the 8 MiB JSON file, which
  has more lines and more characters. Neither has a highlighter, so the cause is
  unexplained. M3 should profile it before attributing any change to
  tree-sitter.
- The 100-position case showed one run with a 6 ms maximum under load. This is
  the pre-M2 Qt path, not the edit-set path.

## M1 - Every text file is a document

Requirements: CE01-CE04, CE20, CE22, CE23. Prerequisite: M0.

- [x] Implement the file document host (design section 3), including
  thresholds, read-only invalid UTF-8, atomic save, external-change conflicts
  and EditorConfig.
- [x] Implement the code document registry, preview tabs, two editor groups,
  view mirroring and restoring tabs per project.
- [x] Route Project Explorer, Quick Open, Error List and navigation to code
  tabs. Files owned by a render-graph package open its Source pane. Keep Open
  Externally.
- [x] Move the Scripts work area's text onto `CodeEditor` through a script host,
  keeping S5 draft, Save, reload and source-stop behavior.
- [x] Add code-buffer recovery and the dirty-close prompts.
- [x] Add the status bar items: position, selection count, indentation,
  encoding, line endings, language and tool state.
- [x] Update the user guide: create `docs/development/code-editor.md`, register
  it, and update `editor-workspace.md`.

Gate: every listed file type opens, edits, saves, conflicts and recovers in
offscreen tests and a recorded native run; existing render-graph and Scripts
tests pass. See the [M1 gate report](../../../docs/architecture/code-editor-decision-log.md#m1-gate-report-2026-11-04);
every native item is **pending host verification** because the PR CI skips the
editor build and tests and this sandbox has no Qt6/pinned toolchain.

## M2 - Editing parity

Requirements: CE05-CE07, CE17. Prerequisite: M1.

- [ ] Extend the seam with `CodeEditSet` and the selection set (design
  section 2). Move formatting and Replace All onto it.
- [x] Implement multiple cursors, column selection, add next and all
  occurrences, and cursors above and below (design section 5). *(Batch 2;
  `internal/code_multi_cursor.h/.cpp`, `CodeDocumentController::ApplyMultiCursorEdit`,
  `AdvanceCodeCursorPosition`; one `CodeEditSet` per operation mapped in one pass;
  authored, not run — see the
  [M2 batch 2 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m2-batch-2-multiple-cursors-ce06-2026-11-05).)*
- [x] Replace the bottom find panel with the find overlay: regex, whole word,
  in selection, match count and preserve-case replace. *(Batch 3;
  `internal/code_find_overlay.h/.cpp` replaces the panel's find rows, one regex
  engine for find/count/replace, Replace All as one linear `CodeEditSet`;
  authored, not run — see the
  [M2 batch 3 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m2-batch-3-the-find-overlay-ce07-2026-11-05).)*
- [x] Implement the search service, the Search tool window and Replace in
  Files with preview (design section 8). *(Batch 4; `internal/code_search_service.h/.cpp`
  (worker + one-pass `FindMatchesInText`), `internal/search_tool_window.h/.cpp`,
  `CodeDocumentRegistry::ApplyWorkspaceEdit` minting one `CodeTransactionId`;
  authored, not run — see the
  [M2 batch 4 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m2-batch-4-search-and-replace-in-files-ce07-ce11-2026-11-05).)*
- [x] Add auto-closing and surrounding pairs and indentation rules from the
  registry. *(Batch 5; `CodeLanguageDescriptor` gains `AutoClosingPairs` and
  `SurroundingPairs`; the view's pairing, surround-on-selection and smart indent
  read the registry and `HasStructuralEditing` instead of a hard-coded Slang
  set; authored, not run — see the
  [M2 batch 5 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m2-batch-5-registry-driven-pairs-and-indentation-ce17-2026-11-05).)*
- [x] Add the Ludus and VS Code keymap profiles, user overrides, conflict
  detection and the first-use choice. Apply the decided bindings: Record
  Profiling to Ctrl+Alt+F9, F9 Toggle Breakpoint in code editors, Ctrl+K palette
  in the Ludus profile, and Ctrl+Shift+P palette with Ctrl+K chords in the VS
  Code profile. Update the documents that name F9 for profiling
  (`docs/development/editor-workspace.md`, `docs/architecture/graphics-debugging.md`)
  in the same change. Reserve the folding bindings from the architecture in
  both profiles, so the collision tests cover them before M3 adds the commands.
  Add shortcut-collision tests for both profiles. *(Batch 6;
  `internal/code_keymap.h/.cpp`, `editor.toggleBreakpoint`/fold commands,
  `profiling.record` moved to Ctrl+Alt+F9; authored, not run — see the
  [M2 batch 6 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m2-batch-6-keymap-profiles-ce07ce17-shortcut-resolution-2026-11-05).)*
- [x] Measure 1-cursor and 100-cursor typing against the budgets. *(Batch 7;
  `code_editor_benchmark` gains 1-cursor and 100-cursor `[.benchmark]` workloads
  that type a real key event through the M2 multi-cursor edit-set path; the
  numbers are recorded on a reference machine by the maintainer, as the M0
  baseline was — authored, not run here. See the
  [M2 batch 7 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m2-batch-7-typing-budgets-ce21-2026-11-05).
  Recorded on an Apple M5 on 2026-11-22, both within budget after the in-place
  projection and visible-caret paint fixes; see
  [M2 typing budgets recorded](../../../docs/architecture/code-editor-decision-log.md#m2-typing-budgets-recorded-ce21-2026-11-22).)*

Gate: the CE05-CE07 and CE17 tests pass; the typing budgets are recorded. The
test cases are authored; the budgets are recorded on a reference machine by the
maintainer (the benchmark corpus does not run in the sandbox, as in M0), and the
functional CE05-CE07/CE17 cases are pending host verification. See the
[M2 gate report](../../../docs/architecture/code-editor-decision-log.md#m2-gate-report-2026-11-05).

## M3 - Syntax service

Requirements: CE08, CE19 (syntax roles), CE22, CE26. Prerequisite: M0 ADR accepted, M1, M2 (folding bindings).

- [x] Build the pinned runtime, seven upstream grammars and the repository-owned
  LUSL grammar in the private native and Wasm editor syntax target.
- [x] Post debounced snapshots, cancel stale work, and reuse packed UTF-16
  tokens and structure outside a validated local edit.
- [x] Apply visible tokens first with lexical fallback and bounded later slices.
- [x] Add grammar queries, role mappings and workbench colors with contrast checks.
- [x] Add folding and reveal, manual folds, named regions, per-view restoration,
  edit-set mapping, line commands and both shortcut profiles. Exercise fold
  visibility across randomized edits.
- [x] Add outline, breadcrumbs, sticky scroll and expand/shrink selection.
- [x] Measure open, scroll, reparse and large-file folding behavior.

Gate evidence, 2026-11-12. The macOS editor suite passed 168 cases with the
pinned Slang server, including eight language profiles, malformed and superseded
revisions, incremental products compared with a clean parse, and folded editing.
The pinned Qt 6.10.3 and Emscripten 4.0.23 syntax target ran in Chromium with
LUSL tokens, outline, folding, reveal and a malformed edit.

In the macOS Development offscreen run, the 100,001-line corpus folded in
16 ms and unfolded in 4 ms. A local edit in the 1 MiB C++ corpus took 10.2 ms
on the worker and the slowest sampled scroll plus paint took 1.7 ms. First
paint measured 106 ms against the proposed 100 ms target. This is local
offscreen evidence; the remaining first-paint margin and cross-platform
interactive qualification are recorded for review.

## M4 - Generic language client

Requirements: CE09-CE11, CE20. Prerequisite: M2, M3.

- [x] Move `SlangLanguageService` into `LanguageClient` with no behavior change;
  all existing slangd tests must pass unchanged. *(Batch 1;
  `internal/language_client.h/.cpp` and `internal/language_profiles.h/.cpp`;
  see the [M4 batch 1 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-1-the-generic-client-move-ce09-2026-11-22).)*
- [x] Add capability dispatch, the request table, priorities, cancellation,
  incremental synchronization, position-encoding negotiation and the restart
  policy. *(Batch 2; `internal/language_requests.h/.cpp`,
  `internal/language_positions.h/.cpp`, the LUSL profile and
  `tests/language_server_fixture.py`; the status-bar Show Log action lands with
  the diagnostics batch. See the [M4 batch 2 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-2-capability-dispatch-and-the-request-table-ce09-ce20-2026-11-22).)*
- [x] Add hover, Analysis diagnostics, semantic tokens, inlay hints, folding
  ranges (merged by kind per CE26), document and workspace symbols, the remaining Go to commands, references window,
  completion resolve and snippets. *(Batch 3a: hover and Analysis markers; see the
  [M4 batch 3a decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-3a-hover-and-analysis-diagnostics-ce10-ce20-2026-11-23).
  Batch 3b: the Error List's Analysis rows, Go to Declaration, Type Definition and
  Implementation, and Go to Symbol in Workspace; see the
  [M4 batch 3b decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-3b-analysis-rows-and-the-remaining-go-to-commands-ce10-2026-11-23).
  Batch 3c: semantic tokens and server folding ranges merged by kind; see the
  [M4 batch 3c decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-3c-semantic-tokens-and-server-folding-ranges-ce10-ce26-2026-11-23).
  Batch 3d: inlay hints; see the
  [M4 batch 3d decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-3d-inlay-hints-ce10-2026-11-23).
  Batch 3e: the References tool window; see the
  [M4 batch 3e decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-3e-the-references-tool-window-ce10-2026-11-23).
  Batch 3f: completion resolve, the documentation panel and server snippets
  with tab stops; see the
  [M4 batch 3f decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-3f-completion-resolve-and-snippets-ce10-2026-11-23).
  Batch 6: completion merges server items, built-in snippets and open-buffer
  words, ranked by the palette's fuzzy matcher; see the
  [M4 batch 6 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-6-completion-aggregation-ce10-2026-11-23).
  Ludus project symbols in completion belong to the M7 engine context.)*
- [x] Add rename with preview, code actions with the light bulb, and workspace
  edits with transaction undo. *(Batch 4a: rename with preview and validated
  workspace edits applied as one package transaction; see the
  [M4 batch 4a decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-4a-rename-and-workspace-edits-ce10-ce11-2026-11-23).
  Batch 4b: code actions with the light bulb and resolve; see the
  [M4 batch 4b decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-4b-code-actions-and-the-light-bulb-ce10-ce11-2026-11-23).
  Server commands and the hover's Quick Fix link are not run or shown.)*
- [x] Add the fake LSP fixture and its failure-path tests. *(Batch 5:
  oversized, over-long, doubly framed and invalid messages, a deadline from the
  profile, replies to unknown requests and replies for a document the editor no
  longer shows; see the
  [M4 gate decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m4-batch-5-failure-paths-and-the-gate-ce09-ce10-ce11-2026-11-23).)*

Gate: the CE09-CE11 tests pass against the fake server, and the `[slangd]` tests
pass against the pinned server.

Gate evidence, 2026-11-23, macOS `macos-clang-development` with warnings as
errors, offscreen. `ludus_code_editor_tests` passed all 226 cases with the
pinned `slangd`; its `[assistance]` cases (CE09-CE11, against
`language_server_fixture.py`) passed 56 of 57, the one skip being the pinned
server case that needs `slangd`, and `[slang-native]` passed both cases.
`ludus_editor_tests` passed the layout, diagnostics, navigation and code
editor groups (83 cases, one skipped without a native display). An offscreen
capture of the native case shows `slangd`'s semantic colors and the `amount:`
inlay hint.

Open for the issue: interactive acceptance in the running editor. Completion
aggregation followed in batch 6; project symbols in completion belong to M7. The pinned `slangd` and `luslc lsp` offer
no rename, code actions, folding ranges or (for `slangd`) references, so those
features are verified against the fixture only.

## M5 - Luau provider

Requirements: CE12. Prerequisite: M4.

- [x] Pin `luau-lsp` and StyLua with per-platform hashes; install them from
  `init.sh` only when scripting is enabled; add their resolvers and
  Choose Executable.
- [x] Implement the script context: the active package's `contract.d.luau` and
  target profile.
- [x] Show the script cook's diagnostics as Build diagnostics in the editor.
- [ ] Add project-symbol completion and validation for asset and entity
  references. *(Completion offers generated operations and the program's
  declared `require` identities, and entity arguments use `EntityRef`. Asset
  and entity reference strings are not completed or checked: behavior
  contracts type only `uint32`, `bool` and the opaque `EntityRef` handle, so no
  script names an asset or an entity. The contract types are
  [#3012](https://github.com/The-Ludus-Project/Ludus/issues/3012); the editor work moved to
  [#3013](https://github.com/The-Ludus-Project/Ludus/issues/3013), blocked by it.)*
- [x] Add StyLua formatting through the whole-text diff path.

*(M5 closed as completed on 2026-12-05 in
[#1264](https://github.com/The-Ludus-Project/Ludus/issues/1264) with its
acceptance evidence; the checked items record that delivery.)*

Gate: the `[luau-lsp]` tests pass; a recorded run edits, completes, formats and
cooks a behavior.

## M6 - C/C++ provider

Requirements: CE13. Prerequisite: M4. Can run in parallel with M5.

- [x] Resolve clangd and clang-format from the pinned LLVM.
- [x] Implement the native context: the active preset's compile database, and
  the Configure banner when it is missing or stale.
- [x] Open engine SDK headers read-only from navigation.

*(M6 closed as completed on 2026-12-05 in
[#1265](https://github.com/The-Ludus-Project/Ludus/issues/1265) after batch
validation; the checked items record that delivery.)*

Gate: the `[clangd]` tests pass; a recorded run navigates from a game module
into an SDK header.

## M7 - Engine context

Requirements: CE14, CE15, CE12 (references). Prerequisite: M4; M5 for Luau references.

- [x] Add the shader context picker to the status bar. *(Batch 2: the status
  bar's Context item lists and selects a source's program contexts through the
  same provider path as the Shader context row; see the
  [M7 batch 2 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-2-the-status-bar-shader-context-picker-ce14-2026-12-05).
  Batch 7: completion in the selected context, recorded against the pinned
  `slangd` with the shared-source fixture, and a context switch that discards a
  pending reply; see the
  [M7 batch 7 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-7-completion-in-the-selected-shader-context-ce14-2026-12-06).
  #3039: call arguments ranked by the parameter's type and access, and names
  other contexts lack marked; see the
  [ranking decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-completion-ranked-by-expected-type-and-context-ce14-2026-12-17).)*
- [x] Add Live Preview with the existing render-graph build. Keep the last
  drawable view until Ready; add pending, failure and success regression tests.
  *(Batch 3: idle shader drafts build through Build & Preview's draft path; see
  the [M7 batch 3 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-3-live-preview-of-idle-shader-drafts-ce15-2026-12-05).
  The recorded Metal timing run: the hidden `[.live-preview-timing]` case; see
  the [Live Preview timing run decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-the-live-preview-timing-run-ce15-2026-12-07).)*
- [x] Add the target code view with two-way line mapping. *(Batch 4: the
  Target Code tool window shows the Metal of the selected context, compiled by
  the real build stage compiler from the draft, and maps lines both ways through
  its `#line` directives; see the
  [M7 batch 4 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-4-the-target-code-view-ce14-2026-12-06).
  Other targets need their own line maps. Batch 11: WGSL and SPIR-V assembly
  in a Target list, mapped through a second compile with line information
  that the stage helper checks against the build's artifact; see the
  [M7 batch 11 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-11-wgsl-and-spir-v-target-code-ce14-2026-12-07).
  Batch 12: LUSL sources and headers, through the line directives that
  lowering writes; see the
  [M7 batch 12 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-12-target-code-for-lusl-sources-ce14-2026-12-07).
  [GLSL ES and DXIL](../../../docs/architecture/code-editor-decision-log.md#m7-glsl-es-and-dxil-target-code-ce14) use checked compiler line information.)*
- [x] Add color swatches with the workbench picker, and numeric scrubbing as
  one undo group. *(Batch 5: swatches before Slang and LUSL color constructors
  assigned to a `Color`/`Colour` name, the picker and horizontal Alt+drag
  scrubbing as one `Adjust` history step, and Live Preview builds that follow
  the gesture; see the
  [M7 batch 5 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-5-color-swatches-and-numeric-scrubbing-ce15-2026-12-06).
  The color annotation: `ColorRgb`/`ColorRgba` in Slang and the `LinearRgb`
  space in LUSL; see the
  [shader color type decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-a-shader-color-type-ce15-2026-12-07).)*
- [x] Add asset reference hover previews, Open, and Used By. *(Batch 1: Used By
  for package shader sources, with the graphs, nodes, programs and variants that
  compile them, identity-checked activation and Return to Source; see the
  [M7 batch 1 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-1-used-by-for-shader-sources-ce14-2026-12-05).
  Asset references and Used By for scripts and worlds remain. Batch 6: the
  Render Preview's Shader sources list links the presented preview's programs
  to their entry functions and nodes; see the
  [M7 batch 6 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-6-shader-sources-of-the-preview-ce14-2026-12-06).
  Batch 8: references in render-graph package JSON (Subgraph assets and
  configurations, defaults, programs, manifest sources) complete, underline
  with their repair, describe on hover and open with Ctrl+click; see the
  [M7 batch 8 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-8-references-in-render-graph-package-json-ce14-2026-12-06).
  Batch 9: references in World JSON (catalog meshes, materials and scene
  imports, entity parents and fields, schema assets) with material thumbnails
  in hover and Ctrl+click to the Content browser; see the
  [M7 batch 9 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-9-references-in-world-json-ce14-2026-12-06).
  Batch 10: Used By for catalog meshes, materials and scenes, listing the
  project Worlds, entities and fields that name them, from the Content browser
  and from World code tabs; see the
  [M7 batch 10 decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-batch-10-used-by-for-catalog-assets-ce14-2026-12-07).
  Luau asset and entity references and Used By for scripts moved to
  [#3013](https://github.com/The-Ludus-Project/Ludus/issues/3013): behavior contracts have no asset or
  entity reference type for a script to name ([#3012](https://github.com/The-Ludus-Project/Ludus/issues/3012)); see the
  [Luau references decision-log entry](../../../docs/architecture/code-editor-decision-log.md#m7-luau-references-wait-for-contract-types-ce12-2026-12-07).)*

Gate: the CE14 and CE15 tests pass; a recorded run tweaks a shader with Live
Preview.

## M8 - Debugging

Requirements: CE16. Prerequisite: M5, M6.

- [x] Implement the DAP client and the fake DAP fixture.
- [x] Implement the in-process Luau adapter over GameHost.
- [x] Start the supervised GameHost from the project's Play description and
  support attaching and disconnecting with pinned `lldb-dap`.
- [x] Implement the breakpoint lane, current statement, Call Stack, Variables,
  inline watches and Run to Cursor. Native breakpoint conditions, hit counts
  and logpoints depend on the adapter's advertised capabilities.
- [x] Step between authored graph nodes and retain the compiled location in
  the read-only generated Luau view.

On Linux with `lldb-dap` 23.1.8 and Clang 23.1.4, the real GameHost
attach journey resolved and hit the fixture source breakpoint, retrieved its
stack and locals, detached, and confirmed that the host answered Status and
exited cleanly on Stop. A separate native attach with inputs `1, 2` stopped in
GameHost's scripted-game publication callback. It reported all threads
stopped and one command with operation `200`, entity slot `0` and amount `2`.
After detach, the host published one command at tick `2`. The Luau journey
with the same inputs produced the same outcome. The nested helper copied
`amount = 1` at its breakpoint, `amount = 2` after Step Into and the caller's
`amount = 1` after Step Out.

For the generated graph on the same Linux host, the false branch stopped at
compiled lines `20, 21, 27, 30` and the true branch at `20, 21, 22, 23, 24,
27, 30`. The authored node sequences were Increment, If, next If and
Increment, If, DoorOpen, next If. Compiled line 30 has no authored node.
The two invocations applied one door command in total.

The Linux installed-SDK Editor journey passed with Clang 23.1.4 and pinned
`lldb-dap` 23.1.8 for the Development game module (`-O2 -g`) and the same
module compiled with `-O0 -g`. It verified the Luau breakpoint relocation,
the compiled location without an authored node, stack selection and copied
locals, reconnect and reload, the unpublished door command and its committed
outcome. In the native editor, the input `1` completed without a stop and
input `2` hit the conditional breakpoint in `Control`. The selected local
and inline watch both showed `amount = 2`. Continue applied one command
at tick `2`, and detach cleared debugger values.

On X11 with Orca 50.3, the hosted Luau breakpoint kept focus in source
and Orca spoke the stop reason and `encounter.luau`, line `7`, once.
AT-SPI recorded no breakpoint announcement for the next invocation with
alerts disabled. Shift+F9 focused Call Stack and keyboard navigation selected
the caller and returned to the helper. Ctrl+Shift+F9 moved to Variables,
where the copied local value was `1`.

Set `LUDUS_TEST_NATIVE_DEBUG_JOURNEY=1` to include the supervised native
conditional-breakpoint and detach path. Set it to `unoptimized` to run the
game module with `-O0 -g`. Record the author walkthroughs in
[#1267](https://github.com/The-Ludus-Project/Ludus/issues/1267).

Gate: the `[lldb-dap]` tests and the Luau adapter tests pass, and a recorded
Editor run stops at a Luau breakpoint and at a native breakpoint.

## M9 - Polish and qualification

Requirements: CE18, CE19, CE21, CE24, CE25. Prerequisite: M1-M8.

- [x] Add Git change markers through the sequence diff, with the original-lines
  view and Revert Change. *(`FoundationContainers` `sequence_diff.hpp`,
  `apps/editor/src/internal/code_change_markers.h/.cpp`, gutter/overview lanes,
  keyboard-accessible peek popup and single-undo `CodeEditSet` revert;
  `CodeFormatter::decodeWholeText` upgraded to use the shared diff.)*
- [x] Finish the overview ruler and theme roles.
  *(`apps/editor/src/internal/code_overview_ruler.h/.cpp`,
  `config/design-tokens.json` `diff.added`/`diff.modified`/`diff.deleted` with
  dark/light/high-contrast contrast checks, refreshed browser `editor.css`,
  and `CodeFindOverlay` match-line integration.)*
- [x] Carry out the accessibility audit with automated keyboard, shape and
  announcement checks. *(Distinct shapes for Error vs Warning and Added vs
  Modified vs Deleted verified via offscreen silhouette tests;
  `QAccessibleAnnouncementEvent` on diagnostic navigation, completion selection
  and revert; keyboard-operable peek popup; instant scroll for reduced motion.
  Per `AGENTS.md`, live screen-reader runs are not required.)*
- [x] Check browser editor parity and the unavailable-capability reporting.
  *(`CodeChangeMarkerService` guards `QProcess` behind `!defined(Q_OS_WASM)`
  and exposes `GetUnavailableReason()`; overview ruler, diff and CSS tokens
  stay portable. Browser Wasm runtime execution runs in batch CI.)*
- [ ] Qualify every budget on the reference machines and record the results or
  accepted exceptions. *(Apple silicon contended run at load avg 96–107 showed
  1 MiB first paint matching/beating plain `QPlainTextEdit`: 450–1,157 ms vs
  937–1,467 ms. Quiet-machine Apple silicon, Linux x64 and Windows x64 runs
  remain open in #1268.)*
- [x] Update the architecture status and baseline table, and the user guide.
  *(`docs/architecture/code-editor.md`, `docs/development/code-editor.md`,
  `docs/architecture/code-editor-decision-log.md`.)*

Gate: CE18, CE19, CE24 and CE25 verified locally on macOS (warnings-as-errors,
114/114 container tests, 281/281 code-editor tests with pinned `slangd`,
18/18 design-token tests, docs/wiki checks and source policy); quiet-machine
cross-platform benchmark qualification (CE21) remains open on reference hosts.

## Standard gates

Run these at the end of every milestone, with the pinned toolchain, and report
anything unavailable, skipped or failed accurately:

```bash
./scripts/build   macos-clang-debug          # or the host's debug preset
./scripts/test    macos-clang-debug
./scripts/build   linux-clang-asan-ubsan     # where available; otherwise state it
./scripts/test    linux-clang-asan-ubsan
./scripts/check   macos-clang-development --all
python3 scripts/python/source_policy.py --base <merge-base> --clang-format <pinned clang-format>
./scripts/check-build-budget
python scripts/check-docs
python scripts/check-wiki --documentation-only
```

Editor tests need `QT_QPA_PLATFORM=offscreen` when run directly. Do not raise
budgets, weaken warnings or enable exceptions to pass a gate.
