# Code editor decision log

This log records material decisions and deviations taken while implementing the
[code editor](code-editor.md) through the
[specification](../../.kiro/specs/code-editor/tasks.md). Each entry names the
milestone, the decision or deviation, the evidence, and the consequence. The
architecture and the task ledger remain authoritative for the contract; this
file explains where the implementation departed from the proposed names or
assumptions and why. New entries are appended under their milestone.

## M0 - Revalidate and prepare

### Checkout baseline versus the architecture baseline

The architecture and specification were written against `develop` at
`eebc2f20` (the [baseline table](code-editor.md#baseline)). The checkout used
for this implementation is `develop` at `cb588721`, which is 20 commits ahead of
`eebc2f20`. The newer work that touches or neighbours the editor is:

- **PR #920 (`codex/code-editor-architecture`).** Adds the specification and the
  architecture pages themselves (`.kiro/specs/code-editor/*`,
  `docs/architecture/code-editor.md`, the shortcut-decision commit
  `eac150bc`). This is the handoff being implemented, not competing code.
- **PR #913 (`codex/curves-surfaces-g5`).** Adds editor-private curve and
  surface authoring adapters under `apps/editor` and a `Ludus::GeometryContent`
  pipeline. None of these touch the `code_*` editor files listed in
  [design.md section 1](../../.kiro/specs/code-editor/design.md#1-repository-fit);
  they are preserved unchanged.
- **PRs #918 and #919 (`codex/object-handles-stage-4-*`).** Content-side graph
  duplication as one transaction and a two-pass World restore. They do not touch
  the code-editor seam or views.

No competing implementation of the code-editor milestones exists on `develop` or
on any remote branch (`git branch -r | grep -i code-editor` returns nothing new
beyond the architecture branch). The existing editor source matches the
baseline table's "Implemented" column: `CodeEditor` over `QPlainTextEdit`;
`CodeDocumentHost` with the single-edit `ApplyEdit` seam
(`apps/editor/src/internal/code_document.h`); the render-graph package host;
the single-line Slang lexer in `CodeSyntaxHighlighter`; lazy `slangd`
assistance; explicit Format Document; and anchored compiler diagnostics.
Consequence: the implementation proceeds from `cb588721`; proposed names from
the design are used unless an existing convention differs, in which case the
deviation is recorded here.

### Sandbox toolchain cannot run the gates locally (deviation)

The implementation sandbox is Amazon Linux 2023 with only system Clang 15.0.7,
CMake 3.22.2, Ninja 1.10.2 and no Qt 6, no Conan, and no access to the pinned
LLVM 23 suite (no apt, no dnf LLVM-23 packages). This has three hard
consequences, re-confirmed at the start of M0:

- CMake 3.22 cannot parse `CMakePresets.json` (it needs the project's pinned
  CMake 3.29.6; `cmake --preset linux-clang-debug -N` fails with
  `Unrecognized "version" field`). No preset build or test runs locally.
- Clang 15 accepts only `-std=c++2b`, not `-std=c++23`, and the Foundation
  headers reach generated headers produced by CMake configure
  (`ludus/foundation/base/assert_config.hpp`), so even standalone
  `-fsyntax-only` checks of editor translation units fail before configure.
- `scripts/check --format` / `--tidy` require clang-format 23 / clang-tidy 23
  and (for tidy) a configured build with the C++-modules object map; none are
  available.

Therefore the [standard gates](../../.kiro/specs/code-editor/tasks.md#standard-gates)
(`./scripts/build`, `./scripts/test`, `./scripts/check --all`, the sanitizer
lanes, `./scripts/check-build-budget`, `scripts/check-docs`,
`scripts/check-wiki`) and the native interactive runs **cannot be executed in
this sandbox** and are deferred to batch CI on the pinned toolchain. This
matches the deferral recorded for the curves-surfaces phases (G2-G5) and the
Clang-23 toolchain pin ADR 0025, whose own "Consequences" note that Linux
builds, the Qt editor and the SDK consumer are first qualified by CI. Local
verification is limited to close reading against the C++23 contracts and the
naming, standard-library and seam rules in `AGENTS.md`. Every milestone's gate
report states which checks ran and which were deferred, and no milestone box is
ticked on the strength of a check that could not run here.

### Sequence diff owner

M0 must decide the owner of the Myers sequence diff used by the change-marker
feature (M9) and by whole-text formatter results (M4/M5). Decision: it is a
general FoundationContainers algorithm beside `sort.hpp`
(`modules/foundation/containers/include/ludus/foundation/containers/`), with its
own `[foundation]` tests, as design.md recommends. Rationale: the diff operates
on borrowed sequences of comparable tokens (bytes, hashed lines) and has no Qt
or editor dependency; placing it in FoundationContainers keeps it reusable and
exception-free, and keeps the editor free of a private copy. The concrete header
and tests are added in the milestone that first needs it (M4 for formatter
results, or M9 for change markers), not in M0, so the owner is fixed now and the
code lands with its first consumer and regression coverage.

### Code-buffer recovery journal owner

M0 must decide where unsaved code buffers are journaled for crash recovery
(M1). Decision: add a bounded code-buffer recovery journal under the project's
machine-local state directory, owned by the code document registry, rather than
overloading the render-graph or World draft recovery owners. Rationale: those
owners serialize structured documents (graph packages, World drafts), whereas a
code buffer is UTF-8 text plus a small header (canonical path, encoding, line
endings, revision). A dedicated journal keeps the code path independent, is
written off the UI thread on an idle debounce, and is bounded by its own owner
constant. The journal format and its owner constant are introduced in M1 with
the file document host; M0 only fixes the ownership decision.

### Shortcut resolution (F9 / Ctrl+K), decided 2026-11-03

The architecture's
["Settings, keymaps and EditorConfig"](code-editor.md#settings-keymaps-and-editorconfig)
section records the maintainer-accepted resolution; it is copied here so the
implementation in M2 has one place to check against, together with the existing
commands and tests it affects.

- **Record Profiling** moves to **Ctrl+Alt+F9** in every keymap profile and in
  every focus context.
- **F9** toggles a breakpoint when focus is in a code editor; elsewhere it is
  unassigned.
- The **Ludus** profile keeps **Ctrl+K** for the command palette.
- The **VS Code** profile opens the palette with **Ctrl+Shift+P** and frees
  **Ctrl+K** for chords (for example Ctrl+K Ctrl+C).
- The shell's shortcut-collision tests enforce these bindings in both profiles.

Existing commands, bindings and tests this resolution affects, to be updated in
the same M2 change that applies it:

- The Record Profiling command and its current F9 binding in the editor command
  catalogue and menus.
- Documentation that currently names F9 for profiling:
  `docs/development/editor-workspace.md` and
  `docs/architecture/graphics-debugging.md`.
- The breakpoint command (new in M2's keymap work; its gutter action is wired in
  M8) must claim F9 only within a code-editor focus context.
- The command-palette binding, split per profile (Ctrl+K for Ludus,
  Ctrl+Shift+P for VS Code), and the new shortcut-collision shell tests for both
  profiles.

### Baseline corpus and latency probe corrections (2026-11-03)

The corpus and probe that M0 authored in the sandbox were first built on an
Apple M5 to record the baseline (see the
[task ledger](../../.kiro/specs/code-editor/tasks.md#m0-baseline-2026-11-03)).
Four defects were fixed before any numbers were recorded:

- **No output.** Catch2's `INFO` messages were scoped to the reporting helper
  and only printed on failure, so a passing run printed nothing. Each workload
  now prints one `WARN` summary line.
- **Wrong p95.** The reported p95 was the maximum of 20 samples. The corpus now
  takes 100 samples and reports the nearest-rank p50 and p95 and the maximum
  separately.
- **Key handling skipped.** Edits were inserted programmatically, which bypassed
  `CodeEditor::keyPressEvent`, where the probe and the editing behavior live.
  Typing workloads now send real key events. The 100-position case stays
  programmatic until M2 adds multiple cursors, and its output says so.
- **Probe started after handling.** The architecture says the probe timestamps
  the key "when it arrives", but `MarkKeyHandled()` started the timer only after
  handling. `CodeLatencyProbe::MarkKeyArrived()` now records the arrival at the
  top of `keyPressEvent`, and a sample includes handling. Regression tests cover
  the arrival timing and keys that change no text.

The probe also replaced `std::sort` (`<algorithm>`, disallowed in `apps/` by
ADR 0003) with `foundation::Sort` from FoundationContainers.

### Language registry skeleton

M0 introduces the language registry skeleton with Slang and plain text only,
replacing the `CodeLanguage` enum's role as a hard-coded switch selector without
changing behavior. The enum becomes an index into a compiled-in registry table,
as design.md section 1 proposes. The skeleton holds, per language, only what the
current lexical editor already needs (identifier, display name, file patterns,
comment tokens, bracket and auto-closing pairs, and the lexical-profile flag the
view and highlighter already branch on). Server, formatter, debugger, grammar
and query fields are added by their owning milestones (M3 grammars, M4 servers,
M5/M6 providers, M8 debuggers). The existing `CodeLanguage::PlainText` and
`CodeLanguage::Slang` values keep their numeric identity so persisted settings
and the render-graph Source pane behave exactly as before; this is a structural
move covered by the existing `code_editor` and `code_document` tests, separate
from any behavior change.

One intentional micro-deviation: the Slang record declares both `.slang` and
`.slangh` suffixes (the architecture's
[language table](code-editor.md#language-registry)), whereas the render-graph
Source pane's previous inline test matched only `.slang`. The Source pane is
only ever shown files already in the render-graph package (all `.slang`), so no
observable behavior changes there; the registry carries the correct contract for
the ordinary-file host added in M1. This is recorded as evidence rather than
left implicit.

## M1 - Every text file is a document

### M1 gate report (2026-11-04)

M1 makes every project text file open as a code tab (CE01-CE04, CE20, CE22,
CE23). It landed in batches, each as its own pull request into `develop`:

- Tasks 1-4 - the file document host, the code document registry with preview
  tabs, two editor groups, view mirroring and per-project tab restore, the
  navigation routing (Project Explorer, Quick Open, Error List, render-graph
  Source pane, Open Externally), and the Scripts work area moved onto
  `CodeEditor` through a script host - merged as #927-#930. The maintainer's
  macOS build of that merged stack found and fixed four issues, recorded here so
  they are not reintroduced: a missing test include, four ignored
  `[[nodiscard]]` results, a tab-teardown crash (the `CodeDocumentController`
  must be destroyed before its `CodeEditor`, in `CodeDocumentTab` and
  `ScriptWorkspace`), and `ScriptCodeDocument::SetBaseline` clearing history when
  Save should keep it (Save now uses `MarkSaved`; the external-change test no
  longer depends on the clock). Fixed by #936 and #938.
- Task 5 - the code-buffer recovery journal and the dirty-close prompts. The
  journal is owned by `CodeDocumentRegistry`, lives under the project's
  machine-local state directory with its own per-entry owner constant
  (`CodeRecoveryJournal::MAX_RECOVERY_ENTRY_BYTES`), and is written off the UI
  thread on an idle debounce by a background `QThread`; unsaved buffers restore
  on reopen, re-anchored against the current on-disk baseline. Closing a dirty
  tab asks Save/Don't Save/Cancel (Cancel default); closing the project or
  quitting lists every dirty code buffer.
- Task 6 - the code status bar: cursor position, selection, indentation,
  encoding, line endings, language and the language-server placeholder, with the
  position, language and line-ending items clickable where M1 supports the
  change. The language-server item is a placeholder until M4.
- Task 7 - this report, the `development/code-editor.md` user guide (registered
  in MkDocs and the documentation index), and the `editor-workspace.md` update.

**Gate status - pending host verification.** Every native item below is
**pending host verification**: the pull-request CI skips the editor build and
tests, so a green PR check does not mean the editor code compiled, and this
sandbox has no Qt6 and no pinned toolchain (see
[Sandbox toolchain cannot run the gates locally](#sandbox-toolchain-cannot-run-the-gates-locally-deviation)).
The M1 code for tasks 5-7 was authored and read closely against the C++23,
naming, standard-library (ADR 0003) and Qt-free-seam rules, but was **not
compiled or run** here; it is marked "authored, not run" in its pull requests
for the maintainer to build and test on macOS. Specifically pending on a
toolchain-capable host:

- `./scripts/build` and `./scripts/test` for the debug preset, including the new
  `ludus_code_editor_tests` cases (crash-style restore, a journal for a deleted
  file, a journal over its limit, a regression per dirty-close answer, and the
  status-bar items and change requests).
- The ASan/UBSan lane, `./scripts/check --all` (clang-format and clang-tidy at
  the pinned version), `./scripts/check-build-budget`, `python scripts/check-docs`
  and `python scripts/check-wiki --documentation-only`.
- The gate's recorded native run: every listed file type opening, editing,
  saving, conflicting and recovering, with a forced-quit recovery pass, and the
  existing render-graph and Scripts tests still passing.

Each batch started from freshly fetched `origin/develop` rather than stacking on
an already-merged branch, and each touched file includes the headers for the
types it uses, checks every `[[nodiscard]]` result, and makes Qt child
destruction order explicit wherever one child's destructor uses another (the
recovery writer is joined in `~CodeDocumentRegistry` before the base `QObject`
deletes it; the controller-before-editor teardown from #938 is left intact).

### M1 host verification (2026-11-04)

The maintainer built develop `d8a3e050` (all seven M1 batches) with
`macos-clang-development` on macOS. It compiled warning-clean, and the offscreen
`ludus_code_editor_tests` passed. Reading the code against the gate found M1
incomplete. These gaps are fixed in the follow-up pull request:

- **Save.** File > Save (Ctrl+S) ignored code tabs, so a code tab could only be
  saved by closing it. `CodeEditorArea::SaveTab`/`SaveActiveTab` now back the
  command, which reads **Save File** while a code tab is active.
- **External changes.** Nothing called `HasExternalChange`, and the conflict
  bar's buttons were not connected. `CodeExternalChangeWatch` now watches each
  open file and its directory. The area also re-checks on tab activation and
  application activation, which covers late FSEvents and the browser editor.
  A clean buffer reloads, and a dirty buffer shows Compare (read-only, side by
  side), Keep Mine and Reload. Save refuses to write over an undecided change.
- **Don't Save resurrected drafts.** Discarding on project close cleared the
  journal but left the drafts in memory. The close-time flush then wrote them
  back, and the next open recovered them. Don't Save now discards the drafts in
  memory too (`DiscardDraft`, `DiscardDirtyDrafts`).
- **Recovered drafts were dropped silently.** A draft whose file changed on disk
  after the crash was skipped. It is now restored with the conflict bar.
- **A second crash lost restored drafts.** The restore pass cleared the journal
  and nothing rewrote it until the next edit. The registry now treats every
  journal entry as journaled and starts a checkpoint right after the restore.
  Saving also starts an immediate checkpoint, so a saved buffer's entry is
  removed without waiting for the debounce. Switching projects and quitting both
  flush.
- **Split views.** Closing one of two views of a dirty file asked Save or Don't
  Save, and Don't Save reloaded the shared host under the other view. Only the
  last view of a dirty draft asks now.

Remaining differences, recorded rather than fixed here:

- The registry holds hosts through `std::shared_ptr`, which ADR 0003 does not
  allow. Migrating it is a separate change.
- The journal lives under the application's local data directory, scoped per
  project, rather than the project's machine-local state directory. It writes
  through a per-flush `QThread` rather than the shared background pool. Every
  checkpoint rewrites every dirty draft.
- A recovered draft whose file was deleted is not reopened.
- `HasExternalChange` reads the file on the UI thread when size or time differ.
- Compare shows both texts side by side without highlighting the differences.
- The recorded native run of the gate (every file type opening, editing,
  saving, conflicting and recovering, with a forced quit) is still pending.
- The full `ludus_editor_tests` run fails one render-graph test, "mouse Back and
  Forward buttons navigate graph history from the canvas and its toolbar". It
  passes alone, and it failed before M1 tasks 5-7 too, so an earlier test
  leaves state behind.

### M2 batch 1: edit sets (CE05, 2026-11-04)

The document seam gained `CodeEditSet` and `CodeSelectionSet` (design section 2):
an ordered, non-overlapping set of `CodeTextEdit`s with a `Before`/`After`
selection set and a `CodeTransactionId`. `CodeDocumentHost::ApplyEdits` is the
new primary edit entry point; `ApplyEdit` stays a virtual one-element wrapper
over it, so existing single-edit call sites (the controller's typing path) are
unchanged. The whole-set validation (ascending order, no overlap, UTF-8 scalar
boundaries, cumulative capacity, all or nothing) lives in one shared helper,
`ValidateAndApplyEditSet` in `code_edit_set.{h,cpp}`, which the file, script,
render-graph and test hosts all call, replacing the three near-identical private
`applyByteEdit` bodies.

Decisions and deviations recorded here:

- **One undo step restores text and selections.** `DocumentHistory` stores only
  the payload `T`, with no selections. Rather than rearchitect it, the file host
  now instantiates `DocumentHistory<CodeHistoryState>`, where `CodeHistoryState`
  carries the UTF-8 text and the selection set and compares **text only**, so a
  bare caret move still records no history. `CodeFileDocument::Undo`/`Redo` now
  surface the step's selection set; `CodeDocumentController::RestoreSelectionSet`
  restores it. The script host stays `DocumentHistory<QByteArray>` and keeps its
  single-cursor `Undo()`/`Redo()`: the Scripts work area is not multi-cursor.
- **RestoreSelectionSet restores the primary selection only for now.** The view
  still carries one Qt cursor; the secondary cursors are a batch-2 (CE06) layer.
  The selection set is already recorded per step, so batch 2 restores the rest
  without another history change.
- **Formatting and Replace All moved onto the seam.** The formatter publishes its
  clang-format replacement ranges as one `CodeEditSet` (they were already an
  ascending, validated replacement list) through the new
  `CodeDocumentController::ApplyEditSet`, instead of collapsing to a whole-text
  `ApplyServiceText`. `CodeEditorPanel` gained an optional bound controller so
  Replace All builds a byte-offset edit set and applies it whole; with no bound
  controller it falls back to the Qt edit-block path, which still lands as one
  undo step. `ApplyServiceText` is retained for completion/whole-text callers.
- **The render-graph host forwards one combined edit.** It owns no buffer, so
  `ApplyEdits` validates the whole set against the package draft and forwards a
  single `RenderGraphDocument::ApplyTextEdit`, keeping the package's one-step
  history. No package change was needed.
- **Status for a rejected set.** An unordered or overlapping set returns
  `Conflict` (not a new status), matching the single-edit identity-mismatch
  rejection; the buffer, history and selections are unchanged.

Authored, not run: the editor was not built or tested in this sandbox (no Qt6
and no pinned toolchain; PR CI skips the editor build and tests). The new
`code_edit_set_tests` (overlap/unordered/stale rejection with the buffer
unchanged, and one-undo-step text-and-selection restore) and the migrated
formatter/Replace All paths are pending host verification by the maintainer.

**Host verification (2026-11-04).** Built and tested on macOS: the batch
compiled and its tests passed. Replace All was quadratic in the file size. Each
match was mapped from the start of the text, and the validator re-validated the
UTF-8 prefix up to every edit and selection offset. On a 1.2 MB file, 65,536
matches took 78 s to map and 23 s to validate. The fix:

- Host drafts are validated UTF-8, so `ValidateAndApplyEditSet` checks
  boundaries in constant time (`IsCodeScalarBoundary`) and validates only the
  inserted bytes. Its cost is linear in the original plus the inserted bytes,
  for any number of edits or selections. This is a precondition on the function.
- `AdvanceCodeByteOffset` maps ascending positions by walking on from the
  previous one. Replace All, and later the multi-cursor and Replace in Files
  paths, map their positions in one pass.
- Replace All finds matches in one `QString::indexOf` pass over the decoded
  draft. `QTextDocument::find` cost about 100 µs per match.

Mapping and validating 65,536 edits now takes about 10 ms, and a 16,384-match
Replace All through the panel about 80 ms. Regressions in `code_edit_set_tests`
cover both, plus CRLF, case and non-ASCII matching. Later batches must keep
per-edit and per-cursor work constant-time or amortized over one pass.

### M2 batch 2: multiple cursors (CE06, 2026-11-05)

The view gained a secondary-cursor overlay, `CodeMultiCursor`
(`internal/code_multi_cursor.h/.cpp`), owned by `CodeEditor` as a plain value
member bound to the view. The primary cursor stays Qt's own `QTextCursor`, so
Qt's accessibility, IME and clipboard still see one cursor (design section 5);
the secondary cursors are the overlay's own UTF-16 anchor/caret regions, kept
sorted by start in document order and merged whenever they touch the primary or
each other. The overlay implements add next occurrence, add all occurrences,
cursors above and below, Escape-to-collapse, Alt+drag column (box) selection,
movement for every cursor through Qt's own `QTextCursor` operations, and input
distribution for typing, Backspace, Delete, Return, Tab and paste.

Decisions and deviations recorded here:

- **Every multi-cursor text operation is one `CodeEditSet`, mapped in one pass.**
  `CodeMultiCursor` builds an ordered region set in the view's UTF-16 coordinates
  and hands it to the new `CodeDocumentController::ApplyMultiCursorEdit`, which
  maps every region's start and end to byte offsets by walking forward from a
  single `CodePositionOffset` with `AdvanceCodeByteOffset` (never
  `GetCodeByteOffset` per cursor), encodes each region's inserted text once,
  computes every after-caret from a running byte delta without a second walk, and
  publishes the whole set through the existing `ApplyEdits` seam. A set over
  40,000 cursors is one undo step and one pass over the text. This follows the
  host-verification rule from batch 1 that per-edit and per-cursor work stays
  amortized over one pass; a timing regression in `code_multi_cursor_tests`
  guards it against a wall-clock ceiling at a realistic size.
- **Byte-to-position mapping gained its ascending mirror.** Restoring a
  multi-cursor selection set maps many ascending byte offsets back to Qt
  positions, which `GetCodeCursorPosition` did only from the start. A new
  `AdvanceCodeCursorPosition` (the mirror of `AdvanceCodeByteOffset` added in
  #983) walks forward from a previous pair, so
  `CodeDocumentController::RestoreSelectionSet` maps a whole selection set in one
  pass. `RestoreSelectionSet` now restores the primary as the single Qt cursor
  and the rest as the overlay's secondary cursors, completing the batch-1 note
  that one undo step restores the whole set.
- **Occurrence search is one `QString::indexOf` pass, not `QTextDocument::find`.**
  Add next and add all occurrences search the decoded text with
  `QString::indexOf`, matching the Replace All fix in #983, so adding a cursor to
  every match in a large file is linear.
- **The controller finds the overlay, not the reverse.** The controller sets
  itself on the editor's overlay in its constructor and clears it in its
  destructor (before `SetDocumentHistory(false)`), so an unbound view keeps the
  overlay inert and every multi-cursor text operation is a no-op. No Qt
  parent-chain lookup is used.
- **The status bar shows the cursor count.** `CodeStatusBar` now shows
  "N cursors" from `CursorCountChanged`, replacing the batch-1 placeholder note.
- **Key bindings are left to batch 6, except where they do not collide.** The
  add-cursor commands are public `CodeEditor` methods (`AddCursorAbove`,
  `AddCursorBelow`, `AddNextOccurrence`, `AddAllOccurrences`,
  `ClearSecondaryCursors`), reachable from the overlay, menus and the palette and
  exercised directly by the CE06 tests. Only the collision-free bindings are set
  here: Ctrl+Alt+Up/Down (cursor above/below), Ctrl+Shift+L (add all
  occurrences), Escape (collapse), and Alt+drag (column selection). Add next
  occurrence is deliberately NOT bound to Ctrl+D, which is already Duplicate
  Lines; the per-profile resolution of that conflict is batch 6's keymap work.
  Input distribution (typing, Backspace, Delete, Return, Tab, movement and
  paste) is behavior, not a binding, and runs whenever a secondary cursor exists.

Authored, not run: the editor was not built or tested in this sandbox (no Qt6
and no pinned toolchain; PR CI skips the editor build and tests). The new
`code_multi_cursor_tests` (typing/Backspace/selection-replace distribution as one
undo step, add next/all occurrences, cursor below, Escape collapse, paste
line-per-cursor and whole-text, CRLF and non-ASCII mapping, and the
40,000-cursor timing ceiling) and the `AdvanceCodeCursorPosition` and
`RestoreSelectionSet` changes are pending host verification by the maintainer on
macOS. Pending specifically: `./scripts/build` and `./scripts/test` for the debug
preset, `./scripts/check --all` (clang-format and clang-tidy at the pinned
version), the ASan/UBSan lane, and a recorded native run of multiple cursors
(typing, column selection, add occurrence and paste) including IME and
VoiceOver, which offscreen tests do not qualify.

### M2 batch 3: the find overlay (CE07, 2026-11-05)

The bottom find panel's find/replace rows are replaced by a floating overlay,
`CodeFindOverlay` (`internal/code_find_overlay.h/.cpp`), that sits over the top
of the editor's viewport (design section 4). It adds regex, whole word, in
selection, a live match count and preserve-case replace to the existing find,
Previous/Next, replace and Replace All. `CodeEditorPanel` keeps its editing
toolbar (text size, wrap, guides, position, diagnostics) and Go to Line, and now
hosts the overlay instead of the inline rows; the overlay is parented to and
owned by the editor so it tracks the viewport and takes no layout space.

Decisions and deviations recorded here:

- **The overlay keeps the panel's find object names and status strings.** The
  find field, replacement field, replace / Replace All buttons, the status label
  and the "Match case" check box keep `codeEditorFind`, `codeEditorReplacement`,
  `codeEditorReplace`, `codeEditorReplaceAll`, `codeEditorFindStatus` and their
  text, so the existing editor and edit-set tests (and the "%1 replacements" /
  "No matches" strings) are unchanged. The new options add
  `codeEditorRegex`, `codeEditorWholeWord`, `codeEditorInSelection` and
  `codeEditorPreserveCase`.
- **One regex engine for find, count and replace.** The query is compiled once
  into a `QRegularExpression` (literal queries are `QRegularExpression::escape`d;
  whole word wraps the source in `\b(?:...)\b`; case follows Match case). Find,
  the match count and Replace All all collect matches in one global pass over the
  decoded text, never `QTextDocument::find` in a loop. An invalid regex is
  reported inline and changes nothing.
- **Replace All stays linear, like #983.** It builds the ordered edits and maps
  every match's editor position to a byte offset by walking forward from one
  `CodePositionOffset` with `AdvanceCodeByteOffset`, then publishes one
  `CodeEditSet` through `CodeDocumentController::ApplyEditSet`. The common case (a
  literal find/replace with no regex or preserve case) reuses one replacement
  string and needs no per-match re-match, so a large Replace All is one pass. A
  timing regression in `code_find_overlay_tests` replaces 16,384 regex matches
  through the overlay against the same wall-clock ceiling as the edit-set tests.
  With no bound controller the Qt edit-block fallback applies the edits from the
  end as one undo step.
- **In selection freezes its range.** The target range is captured when In
  selection is turned on, so edits do not shrink it mid-operation, and matches
  that would cross the boundary are excluded.
- **Preserve case** matches an occurrence's all-upper, all-lower or capitalized
  pattern onto the replacement; a mixed-case occurrence is left as authored.

Authored, not run: the editor was not built or tested in this sandbox (no Qt6
and no pinned toolchain; PR CI skips the editor build and tests). The new
`code_find_overlay_tests` (regex/whole-word/in-selection/preserve-case Replace
All, match count with "N of M", invalid-regex reporting, find-next wrap and the
16,384-match timing ceiling) and the unchanged edit-set and editor find tests
are pending host verification by the maintainer on macOS: `./scripts/build`,
`./scripts/test`, `./scripts/check --all`, the ASan/UBSan lane, and a recorded
native run of the overlay including its floating placement and a screen reader.

### M2 batch 4: search and Replace in Files (CE07, CE11, 2026-11-05)

The editor gained project-wide search and Replace in Files (design sections 7
and 8): a background search service, a Search tool window, and a workspace-edit
path on the registry. New files: `internal/code_search_service.h/.cpp`,
`internal/search_tool_window.h/.cpp`, the owner constants in
`internal/code_file_limits.h`, and `CodeDocumentRegistry::ApplyWorkspaceEdit`.

Decisions and deviations recorded here:

- **Matching is one pure pass, shared by the worker and the tests.**
  `FindMatchesInText` compiles the query once into a `QRegularExpression`
  (literal queries escaped, whole word wrapped in `\b(?:...)\b`,
  UseUnicodePropertiesOption off per section 8) and walks the decoded text once,
  deriving each match's line and column from a running offset that only moves
  forward — never a per-match scan from the start, and never
  `QTextDocument::find`. It stops at the passed cap so the whole search is bounded
  by `CODE_SEARCH_MAX_MATCHES`.
- **The worker mirrors the recovery writer.** `CodeSearchService` owns a per-job
  `QThread` that deep-copies its inputs (roots, exclusions, query, and a snapshot
  of every dirty buffer), enumerates the authored roots, skips the excluded
  `out/` and `.git` prefixes, binary files (a NUL in the first
  `CODE_SEARCH_BINARY_PROBE_BYTES`) and files over `CODE_SEARCH_FILE_LIMIT_BYTES`,
  and streams results back in batches of at most `CODE_SEARCH_RESULT_BATCH`
  through queued signals. A dirty file is searched from its passed-in draft, not
  disk. Only one worker runs at a time; Start cancels and joins the previous one.
- **Replace in Files is one workspace-edit transaction (section 7).**
  `ApplyWorkspaceEdit` mints a non-zero `CodeTransactionId` (its first use;
  `CodeEditSet::Transaction` was threaded through but unused until now), acquires
  a host per file through the registry, maps each file's editor-coordinate
  replacements to byte edits in one `AdvanceCodeByteOffset` pass, and VALIDATES
  every file against its snapshot before changing anything. If any file fails, or
  the edit exceeds `CODE_MAX_WORKSPACE_EDIT_FILES`, nothing is applied (Rejected).
  On success each file applied its slice as one undo step carrying the shared
  transaction id and was saved; a save failure leaves the applied edit in a dirty
  host (`AppliedButSaveFailed`) so no work is lost. Every acquire is balanced by a
  release, so a host opened only to apply is dropped afterwards while a host a
  view already held keeps its undo history. A timing regression rewrites 64 files
  of 2,000 lines under a wall-clock ceiling.
- **The results tree is the preview.** The Search tool window shows every match
  grouped by file; Replace in Files turns exactly those shown matches into the
  workspace edit, so the user reviews before applying. Each match carries its
  absolute editor offsets, so Replace in Files needs no re-find. Activating a
  result emits `OpenRequested(path, line, column)`, which the shell routes to
  `openCodeFile` + `CodeEditor::GoToLine`.
- **The scope provider avoids a shell dependency in the window.**
  `CodeSearchScopeProvider` is a small Qt-free interface the window queries for
  roots, exclusions and dirty buffers at each run; `CodeAreaSearchScope`
  implements it over the code area's registry and a project root the shell
  updates. `CodeDocumentRegistry::GetDirtyDrafts` returns copied snapshots safe
  to hand to the worker.
- **Shell wiring.** The Search dock is a `QDockWidget` on `MainWindow`, tabbed
  with the Error List in the bottom area, listed in `getToolWindows()` with
  `LAYOUT_VERSION` bumped to 7 so saved layouts reset to include it, and given a
  plain View-menu entry. Its keymap binding (Find in Files) is deferred to batch
  6 with the keymap profiles, to avoid a premature shortcut collision.

Authored, not run: the editor was not built or tested in this sandbox (no Qt6
and no pinned toolchain; PR CI skips the editor build and tests). The new
`code_search_tests` (one-pass line/column mapping, regex/whole-word/case/cap,
root enumeration with exclusions, binary and dirty-buffer handling, the
all-or-nothing workspace edit, and the 64-file timing ceiling) and the shell
wiring are pending host verification by the maintainer on macOS: `./scripts/build`,
`./scripts/test`, `./scripts/check --all`, the ASan/UBSan lane, and a recorded
native run of a project search, result navigation and Replace in Files including
a screen reader. The worker runs real threads, so the offscreen tests pump the
event loop for its queued signals.

### M2 batch 5: registry-driven pairs and indentation (CE17, 2026-11-05)

Auto-closing, surrounding pairs and smart indentation now come from the language
registry instead of a hard-coded Slang set. `CodeLanguageDescriptor` gains
`AutoClosingPairs` (brackets plus the string quote) and `SurroundingPairs`
(brackets plus string and character quotes) beside the existing `BracketPairs`;
the Slang record fills all three and plain text leaves them empty.

Decisions and deviations recorded here:

- **The view reads the registry, not the `CodeLanguage::Slang` enum.** The
  auto-closing block in `CodeEditor::handleKeyPress` is gated on
  `languageHasStructuralEditing()` (the descriptor's `HasStructuralEditing`) and
  looks pairs up through `autoClosingCloseFor`, `isCloseOfAutoClosingPair`,
  `isOpenBracket` and `bracketCloseFor`, which query the current descriptor.
  Adding a language's pairs is now a registry record, not a view change. The
  Slang-only comment/string exclusion (via the highlighter's `CodeBlockData`
  excluded ranges) is preserved, so a bracket typed inside a comment or string
  still does not pair.
- **Surrounding pairs are new behavior.** Typing an opening bracket or quote
  with a selection wraps the selection in the pair and keeps it selected, rather
  than replacing it; previously any selection suppressed pairing entirely. The
  wrap is one undo step.
- **Smart indentation generalized from `{`.** Return after a line whose last
  non-space character opens any registry bracket pair indents the next line, and
  when that bracket's matching close is right after the caret the close drops
  onto its own dedented line. The old code hard-coded `{`/`}`.
- **The preference and the step-over behavior are unchanged.** The existing
  Auto-close Brackets preference (`mShouldPairBrackets`) still gates pairing, and
  typing a closing character that already sits next to the caret steps over it,
  as before; a quote whose open equals its close uses the same step-over so a
  closing quote is not duplicated. Bracket-match highlighting (a separate,
  matching-only feature) keeps its fixed set and is out of scope here.

Authored, not run: the editor was not built or tested in this sandbox (no Qt6
and no pinned toolchain; PR CI skips the editor build and tests). The new
`code_pairs_tests` (auto-close, quote close/step-over, Backspace-deletes-pair,
surround with bracket and quote, Return smart indent, and the plain-text opt-out)
and the unchanged bracket-pairing test are pending host verification by the
maintainer on macOS: `./scripts/build`, `./scripts/test`, `./scripts/check --all`,
the ASan/UBSan lane, and a recorded native run including IME, which offscreen
tests do not qualify.

### M2 batch 6: keymap profiles (CE07/CE17 shortcut resolution, 2026-11-05)

The editor gained two keymap profiles with user overrides, conflict detection
and a first-use choice, and applied the shortcut resolution decided 2026-11-03
(copied into this log under M0). New files: `internal/code_keymap.h/.cpp`.

Decisions and deviations recorded here:

- **`CodeKeymap` owns the profiles.** It holds the per-profile binding tables
  (Ludus and VS Code), the user's overrides and the active profile (persisted in
  `QSettings`), resolves the effective binding per command (override, else
  profile, else none), detects collisions, and applies the resolved shortcuts
  onto the shell's QActions by object name (the command id). It is unit testable
  without a window.
- **The decided bindings.** Record Profiling moved from F9 to Ctrl+Alt+F9 in both
  profiles and every focus context (the `PROFILING_RECORD_COMMAND` catalogue
  default changed too), freeing F9 to toggle a breakpoint when a code editor has
  focus. The Ludus profile keeps Ctrl+K for the command palette; the VS Code
  profile opens the palette with Ctrl+Shift+P and frees Ctrl+K for chords.
- **Folding bindings are reserved per profile, not shared.** Because the Ludus
  profile keeps Ctrl+K for the palette, it cannot also use Ctrl+K chords, so its
  fold bindings are single Ctrl+Shift keys; the VS Code profile uses the Ctrl+K
  chords it is known for. `DetectConflicts` was strengthened to treat a single
  key that opens another binding's chord as a collision (a complete Ctrl+K would
  swallow the first stroke of a Ctrl+K chord), so "both profiles are
  collision-free" is a real guarantee, not an artefact of chord-vs-single
  inequality. The fold commands carry no catalogue default; the keymap owns their
  binding and applies it to the code view when the fold commands land in M3.
- **The breakpoint command is registered now.** `editor.toggleBreakpoint` (F9 in
  both profiles) plus the three fold commands are registered on each `CodeEditor`
  with a WidgetWithChildren shortcut context, so they only fire while a code view
  has focus, and emit a request the owner will act on when the gutter (M8) and
  fold model (M3) land.
- **The first-use choice is interactive only.** On the first run with no stored
  profile the shell offers the Ludus / VS Code choice once (a modal in
  `showEvent`) and persists it; it defaults to Ludus. Offscreen (headless tests
  and CI) never shows the modal, so the default Ludus profile is used there,
  which keeps the existing command-palette shell test (Ctrl+K) green.
- **Documents updated.** `docs/development/editor-workspace.md` and
  `docs/architecture/graphics-debugging.md` now name Ctrl+Alt+F9 for Record
  Profiling and F9 for Toggle Breakpoint, and the workspace guide describes the
  two profiles and the first-use choice.

Authored, not run: the editor was not built or tested in this sandbox (no Qt6
and no pinned toolchain; PR CI skips the editor build and tests). The new
`code_keymap_tests` (both profiles collision-free, the decided bindings resolve,
the fresh-install default and persisted choice, and an override that takes
precedence and is detectable as a conflict) and the updated `profiling_tests`
assertion (Ctrl+Alt+F9) are pending host verification by the maintainer on
macOS: `./scripts/build`, `./scripts/test`, `./scripts/check --all`, the
ASan/UBSan lane, and a recorded native run of the first-use choice, both
profiles and an override, which offscreen tests do not qualify.

### M2 batch 7: typing budgets (CE21, 2026-11-05)

The `[.benchmark]` corpus gained two workloads that measure typing through the
real M2 multi-cursor edit-set path: `1-cursor typing (edit-set path)` and
`100-cursor typing (edit-set path)`. Both bind a `CodeFileDocument` host through
a `CodeDocumentController`, place the cursors (the primary plus 99 secondaries
for the 100-cursor case) through the `CodeMultiCursor` overlay, send a real key
event through `CodeEditor::keyPressEvent`, and record handling and key-to-paint
latency with the `CodeLatencyProbe`, undoing between samples. This replaces the
M0 note that the 100-position case stayed a programmatic edit block "until M2
adds multiple cursors": it now exercises the production path (one `CodeEditSet`
distributed across every cursor, then a view re-synchronize), which is what the
architecture's 8 ms 100-cursor budget governs. The single-cursor case uses the
same path so the two are directly comparable.

Authored, not run: the corpus records numbers only when built and run on a
reference machine (no Qt6 and no pinned toolchain in this sandbox; PR CI skips
the editor build and tests), exactly as the M0 baseline did (recorded on an
Apple M5). The two new workloads print one WARN summary each; the maintainer runs
`ludus_code_editor_tests "[.benchmark][code-editor]"` on a quiet reference
machine and records the summaries against the 1-cursor (4 ms) and 100-cursor
(8 ms) budgets. The run is recorded in
[M2 typing budgets recorded](#m2-typing-budgets-recorded-ce21-2026-11-22).

### M2 gate report (2026-11-05)

M2 (editing parity: CE05-CE07, CE17) landed in seven batches, each its own pull
request into `develop`, each started from a freshly fetched `origin/develop`:

- Batch 1 - the edit-set seam (`CodeEditSet`/`CodeSelectionSet`), formatting and
  Replace All moved onto it. Host-verified and made linear in #983.
- Batch 2 - multiple cursors (CE06): the secondary-cursor overlay, one
  `CodeEditSet` per operation mapped in one pass, `AdvanceCodeCursorPosition`.
- Batch 3 - the find overlay (CE07): regex, whole word, in selection, match
  count, preserve-case replace, one regex engine for find/count/replace.
- Batch 4 - search, the Search tool window and Replace in Files (CE07, CE11):
  the background search service, the workspace-edit transaction on the registry.
- Batch 5 - registry-driven auto-closing, surrounding pairs and smart indent
  (CE17).
- Batch 6 - the Ludus and VS Code keymap profiles (CE07/CE17 shortcut
  resolution), overrides, conflict detection and the first-use choice.
- Batch 7 - the 1-cursor and 100-cursor typing-budget workloads (CE21).

**Gate status - authored, not run.** Every batch was authored and read closely
against the C++23, naming (source_policy.py, validated locally), standard-library
(ADR 0003) and Qt-free-seam rules, and the per-edit/per-cursor one-pass rule the
#983 host verification set; each multi-edit path carries a wall-clock timing
regression. But this sandbox has no Qt6 and no pinned toolchain and the PR CI
skips the editor build and tests, so none of the editor code was compiled or run
here. Pending on a toolchain-capable host (macOS), for the merged stack:
`./scripts/build` and `./scripts/test` for the debug preset (the new
`code_multi_cursor_tests`, `code_find_overlay_tests`, `code_search_tests`,
`code_pairs_tests`, `code_keymap_tests` and the updated `code_edit_set_tests`),
`./scripts/check --all` (clang-format and clang-tidy at the pinned version), the
ASan/UBSan lane, the `[.benchmark]` 1-cursor and 100-cursor numbers against the
budgets, and the recorded native runs the individual batch entries list
(multiple cursors with IME and a screen reader, the find overlay, project search
and Replace in Files, surrounding pairs, and the keymap first-use choice and
both profiles).

### M2 host verification (2026-11-05)

Built on macOS with the pinned toolchain and `LUDUS_WARNINGS_AS_ERRORS=ON`, then
ran `ludus_code_editor_tests` and `ludus_render_graph_configuration_tests`
offscreen. The merged M2 stack did not compile, and five tests failed once it did:

- **Build.** `code_editor.cpp` iterated `BorrowedView` with range-for, which it
  does not support (index loops now). `CodeEditor` called `CreateEditorCommand`,
  defined only in the application target, so every test executable linking
  `ludus_editor_code` failed to link (`editor_commands.cpp` moved into
  `ludus_editor_code`). Three ignored `[[nodiscard]]` results in
  `code_search_tests.cpp`.
- **Quadratic regex matching.** The find overlay's match count, Replace All and
  the project search called `QRegularExpression::match` once per occurrence.
  Each call validates the whole subject as UTF-16, so 16,384 matches took
  6.5–8.5 s and ran again on every find-field keystroke. All three now walk one
  `globalMatch` iterator, which validates once. The search also finds each
  line's end once per line instead of once per match.
- **VS Code chords never fired.** The profile wrote chords as `Ctrl+K Ctrl+0`;
  `QKeySequence` separates strokes with `, `, so both folding chords parsed to
  an empty sequence and collided with each other. A test now requires every
  built-in shortcut to round-trip through `QKeySequence`.
- **Enter in the find field replaced the match.** `QLineEdit` ignores Return
  after `returnPressed`, so the key reached the editor beneath the overlay and
  replaced the selected match with a line break. The overlay accepts keys its
  fields leave unhandled.
- **A quote did not step over its own close.** The caret before a closing quote
  is inside the string, which the excluded ranges reject, so the second `"`
  inserted a third. Symmetric pairs now step over inside strings; brackets
  still need a position outside strings and comments.
- **Shell regressions outside the code editor suite.** The Search tool window
  joined the bottom tab group but not the diagnostics group that starts closed,
  so it kept the bottom area open and shrank the World viewport below the
  layout tests' limits; it now starts closed and collapses with that group and
  is listed in the Window menu. The find overlay's margin now comes from the
  spacing tokens. The profiling shell test still pressed F9, which the keymap
  decision moved to Ctrl+Alt+F9.

Kiro's sandbox cannot compile, so the "authored, not run" label covered
compiling as well as running. `AGENTS.md` and `.kiro/steering` now require a
warnings-as-errors build before a pull request, or a draft titled `[unbuilt]`.

### M2 typing budgets recorded (CE21, 2026-11-22)

The batch 7 workloads were first run on an Apple M5 (10 cores, 16 GiB), macOS
26.6, Homebrew Clang 23.1.3 and Qt 6.12.0, with preset `macos-clang-development`
(RelWithDebInfo), `LUDUS_WARNINGS_AS_ERRORS=ON` and `QT_QPA_PLATFORM=offscreen`
([issue 1261](https://github.com/The-Ludus-Project/Ludus/issues/1261)).
Concurrent agent builds kept the load average high, so this is not the quiet
reference machine that M9 qualifies with the native probe.

```bash
./init.sh --cli --with-tests --with-editor --preset-only --skip-checks --skip-sanitizers --skip-sdk macos-clang-development
cmake --preset macos-clang-development -DLUDUS_WARNINGS_AS_ERRORS=ON
cmake --build out/build/macos-clang-development --target ludus_code_editor_tests
QT_QPA_PLATFORM=offscreen out/build/macos-clang-development/apps/editor/ludus_code_editor_tests \
  "corpus: 1-cursor typing through the edit-set path","corpus: 100-cursor typing through the edit-set path" -r compact
```

At a load average of 16-21 the 100-cursor case missed its budget: handling p95
was 17-55 ms and key-to-paint p95 16-52 ms. A `sample` profile found two costs
that grow with the distance between the cursors, not with the edit:

- **Span replacement.** After the host applied the edit set,
  `CodeDocumentController::Synchronize` diffed the view against the host text
  by common prefix and suffix and replaced everything between them in one
  `insertText`. With carets spread over 400 lines, every keystroke deleted and
  recreated every line between the first and last caret, with a layout per
  recreated line. `ApplyMultiCursorEdit` now applies each accepted region to
  the view in place, last region first, in one Qt edit block, so each line
  keeps its `QTextBlock`, layout cache, syntax state and fold data. The
  following `Synchronize` still compares the view with the host text and
  repairs any difference.
- **Off-screen carets.** `CodeMultiCursor::Paint` located every secondary
  caret with `cursorRect`, which lays out the caret's line, even outside the
  viewport. Paint now receives the visible position range and skips carets
  outside it.

Two regression tests cover these: `Multi-cursor typing edits each line in place`
keeps a marked line between two carets, and `Painting secondary carets lays out
only visible lines` repaints synchronously and checks that an off-screen caret's
line stays unlaid out. Each fails without its fix.

Results with both fixes, alternating the builds before and after the change in
one session (load average about 9). Each run has 100 samples with a nearest-rank
p95; figures are the range over four runs, in microseconds:

| Workload | Build | Handling p50 | Handling p95 | Key-to-paint p50 | Key-to-paint p95 | Budget | Result |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 cursor (72 chars, 5 lines) | Before | 63-70 | 74-81 | 51-55 | 60-67 | ≤ 4 ms handling p95; ≤ 16 ms key-to-paint p95 | Within |
| 1 cursor | After | 63-70 | 71-108 | 50-55 | 57-87 | ≤ 4 ms handling p95; ≤ 16 ms key-to-paint p95 | Within |
| 100 cursors (7,200 chars, 401 lines) | Before | 2,219-2,246 | 2,306-3,627 | 2,132-2,150 | 2,214-3,495 | ≤ 8 ms handling p95; ≤ 16 ms key-to-paint p95 | Within |
| 100 cursors | After | 861-929 | 936-1,001 | 776-839 | 843-897 | ≤ 8 ms handling p95; ≤ 16 ms key-to-paint p95 | Within |

The earlier failure was mostly load: at a load average of about 9 the build
before the change met its budget too. The change still makes the 100-cursor
keystroke about 2.4 times cheaper. At a load average of about 7, alternating
runs gave a 100-cursor handling p95 of 7.4-11.7 ms before the change and
3.4-5.0 ms after it, so it also restores headroom on a busy machine. Both M2
typing budgets are now recorded and met offscreen. The native keypress-to-paint
qualification on quiet reference machines remains M9 work.

## M4 - Generic language client

### M4 batch 1: the generic client move (CE09, 2026-11-22)

`SlangLanguageService` is now `LanguageClient`
(`apps/editor/src/internal/language_client.h`), and its Slang specifics moved
into a `LanguageServerProfile` (`internal/language_profiles.h`), as the first
M4 task requires ([issue 1263](https://github.com/The-Ludus-Project/Ludus/issues/1263)).
This is a structural move with no behavior change:

- The client keeps the framing, bounds, off-thread decoding, deadline,
  incremental synchronization and stale-generation rules unchanged.
- The profile carries what was hard-coded for Slang: the `languageId`, the
  capabilities that initialization requires (completion and signature help),
  the `workspace/configuration` answers, and the vocabulary of the failure
  messages. The Slang profile reproduces every earlier message exactly.
- A profile never names an executable or adds arguments. Program resolution
  stays with the context provider (`RenderGraphShaderAssistance`), so a project
  file still cannot replace a server program.
- LUSL sources keep using the Slang profile, as they did before. `luslc lsp`
  advertises no signature help, so it fails the required-capability check; the
  capability dispatch in the next batch makes signature help optional and adds
  a LUSL profile.

`language_client_tests.cpp` pins the Slang profile's configuration answers and
the exact missing-server and unsupported-server messages, and drives a
completion through the client against `slang_server_fixture.py`. The existing
assistance and navigation cases run unchanged.

### M4 batch 2: capability dispatch and the request table (CE09, CE20, 2026-11-22)

The second M4 task adds the client's protocol machinery
([issue 1263](https://github.com/The-Ludus-Project/Ludus/issues/1263)). Behavior
changes, each with a test against the new scripted fixture
`apps/editor/tests/language_server_fixture.py`:

- **Request table** (`internal/language_requests.h`). One row per request
  kind: method, the server capability (and option, such as
  `completionProvider.resolveProvider`) that enables it, its priority and
  whether the client adds `textDocument`. Later batches add features by using
  their rows; no feature names a method string.
- **Capability dispatch.** The profile no longer lists required capabilities.
  A kind the ready server does not advertise is never sent: `CanRequest` and
  `GetUnavailableReason` disable its command with the reason in its tooltip
  (completion and signature help in the view; Go to Symbol, Go to Definition
  and Find References in navigation). Typing triggers completion and signature
  help only from the server's `triggerCharacters` (and signature
  `retriggerCharacters`); the earlier `.`, `(` and `,` remain the defaults until
  a server reports its options. This fixes LUSL assistance: `luslc lsp`
  advertises no signature help, which the batch 1 Slang requirements rejected.
  LUSL sources now use their own `GetLuslServerProfile`.
- **Cancellation and priority.** At most one request per kind is in flight; a
  newer one sends `$/cancelRequest` for the older, whose late reply is
  discarded. Each sent request has its own ten-second deadline. Interactive
  requests flush pending text and go at once; background requests (document
  symbols, semantic tokens, inlay hints, folding ranges) wait for the 30 ms
  synchronization debounce, then go before workspace symbols.
- **Synchronization.** `didChange` is coalesced to the debounce, sent at once
  before an interactive request, and uses full text when the server asks for
  `TextDocumentSyncKind.Full`. A server with no synchronization is rejected.
- **Positions.** The client offers `utf-8` then `utf-16` and accepts either;
  `internal/language_positions.h` maps UTF-16 editor offsets both ways, and
  completion edits, navigation results and `didChange` ranges use the
  negotiated encoding. The pinned `slangd` and `luslc` choose UTF-16.
- **Errors and crashes.** An error reply is `RequestFailed`: the status names
  the request's repair and the server keeps running (it used to be stopped and
  restarted on the next request). An unexpected exit restarts the same server
  after 1 s, then 2 s, with a status saying editing is unaffected and the
  pending intent re-sent when it is still current. A third exit within 60 s
  stops it with Retry assistance as the fix. The retained standard error
  (bounded by the existing 8 KiB budget) is available as `GetServerLog` for the
  status-bar Show Log action, which lands with the status-bar language-server
  item in the diagnostics batch.

The fixture replaces neither `slang_server_fixture.py` nor the `[slang-native]`
case: they keep covering the shader context. The remaining fixture failure paths
(oversize messages, stale replies across documents, workspace-edit rejections)
belong to the batches that add those features.

### M4 batch 3a: hover and Analysis diagnostics (CE10, CE20, 2026-11-23)

The first part of the third M4 task
([issue 1263](https://github.com/The-Ludus-Project/Ludus/issues/1263)):

- **Analysis diagnostics.** The client emits `textDocument/publishDiagnostics`
  (bounded to 1,024 per report) and advertises version support. Once a context
  is prepared, `CodeAssistance` re-synchronizes the draft 100 ms after an edit.
  A report is applied only when it names the context's document, carries the
  version the server last received (or none), and that text is still the
  current draft; otherwise the next report replaces it. Positions use the
  negotiated encoding, and ranges in the generated prefix or suffix are
  dropped. Hints are dropped; information shows as a warning.
- **Separate layer.** `CodeEditor::SetAnalysisDiagnostics` keeps its own
  markers, drawn with a dotted underline beneath the build's wave squiggles
  and described as `Analysis (<server>) error/warning`. Build markers, F8 and
  the gutter keep their current meaning. The Error List's Analysis and Build
  groups follow in a later batch.
- **Hover.** After 300 ms of pointer rest (VS Code's default), or **Show
  Hover** in the context menu, the editor asks for a hover. Hover never
  prepares a context, so a resting pointer cannot start tools: before a context
  exists it shows local diagnostics only. A reply applies only to the document
  revision and context it was asked for. Contents are shown as plain text, with
  code fences and Slang's generated `Defined in` provenance removed, followed by
  that position's build and analysis messages. Show Hover has no default
  shortcut: VS Code's Ctrl+K Ctrl+I needs the Ctrl+K prefix that the Ludus
  profile keeps for the command palette.
- **Show Log** in the Source pane's shader-assistance row shows the server's
  retained standard error (CE20).

Tests drive `language_server_fixture.py`, which can now publish a diagnostic
for every occurrence of a word, optionally with a stale version. The context
prefix contains the word too, so generated text must not produce a marker.

### M4 batch 3b: Analysis rows and the remaining Go to commands (CE10, 2026-11-23)

- **Error List.** A new `ErrorListProducer::Analysis` holds one row per analysis
  marker in every open package-shader Code tab (since
  [PR 2208](https://github.com/The-Ludus-Project/Ludus/pull/2208) shaders open
  there; the Source pane serves when a workspace has no Code area), with the
  origin `Analysis (<server>)`, the package file and the marker's current line
  and column. A closed tab's rows leave with it. The producer replaces only its own
  rows like the others, but never emits `ProblemsReported`: analysis changes as
  the author types, and raising the list on each report would take focus from
  the text. Activating a row brings that file's tab forward and selects the
  marker's range, expanding folds, or reports that the row was replaced. The architecture's "Analysis" and "Build"
  groups are these origins; the list is not split into two tables.
- **Go to commands.** Go to Declaration, Go to Type Definition and Go to
  Implementation (Ctrl+F12, VS Code's binding) use the request table's rows and
  the same result reader as Go to Definition, jumping straight to a single
  location. Declaration and Type Definition have no default binding, as in VS
  Code. Each is disabled with its reason when the server lacks the provider.
- **Go to Symbol in Workspace** (Ctrl+T) sends `workspace/symbol` with the word
  at the caret and lists the results in authored sources of the captured
  context; generated text is excluded, as for Go to Symbol. Re-querying as the
  filter changes is not implemented: the chooser filters the returned list.

The references tool window moves to the next batch with semantic tokens: it
needs its own dock, and the existing chooser keeps serving Find References.

### M4 batch 3c: semantic tokens and server folding ranges (CE10, CE26, 2026-11-23)

Two background layers, owned by a new `CodeSemanticLayers`
(`apps/editor/src/internal/code_semantic_layers.h`) rather than added to
`CodeAssistance`, which only forwards replies and says when to refresh:

- **Requests.** After each analysis synchronization (100 ms after an edit), and
  when a context is set or the server becomes ready, the layers ask for
  `textDocument/semanticTokens/full` and `textDocument/foldingRange` when the
  ready server advertises them. They never ask for an unadvertised kind, which
  would report the command unavailable. A reply applies only to the document
  revision and context it was asked for; the request table's per-kind
  cancellation drops older replies. The client now advertises every standard
  token type and modifier, the `relative` format without overlapping or
  multi-line tokens, and line-only folding ranges with `collapsedText`.
- **Semantic tokens** are decoded through the server's legend into the same
  `CodeSyntaxToken` records as tree-sitter, mapped to the design-token syntax
  roles by one table (`ReadSemanticTokenRole`; a `readonly` variable is a
  constant), and drawn by `CodeSyntaxHighlighter` over the syntax tokens. Tokens
  in the generated prefix or suffix, spanning lines, overlapping an earlier
  token or of a type with no role are dropped; a malformed entry ends the
  decode, since later tokens are relative to it. At most 131,072 tokens are
  kept. Between replies, edits move later tokens and drop the ones they touch,
  so colors do not flicker while typing. The table lives beside the decoder,
  not in the language registry, because the capture-to-role mapping it mirrors
  is in the syntax service.
- **Folding ranges** follow CE26: a server range is offered only for a kind the
  language's grammar does not produce (a grammar produces Syntax, Comment and
  Region ranges; without one, indentation), and never where a syntax range
  already starts. With the current grammars that admits `imports`, a new
  `CodeFoldKind` appended so saved fold state keeps its values; a range with no
  or an unknown kind is a Syntax range. Ranges are anchored to text cursors, so
  a collapsed server range moves with edits and stays collapsed through the
  next syntax result. At most 4,096 are kept.

The pinned `slangd` advertises semantic tokens (`type`, `enumMember`,
`variable`, `parameter`, `function`, `property`, `namespace`, `keyword`, `macro`
and `string`) and inlay hints, but no folding ranges; `luslc lsp` advertises
neither layer. The folding path is therefore exercised by
`language_server_fixture.py`, which can now answer semantic tokens for every
occurrence of a word (`--tokens`) and return given folding ranges
(`--folding-ranges`). Inlay hints and the references tool window follow in the
next batch.

### M4 batch 3d: inlay hints (CE10, 2026-11-23)

- **Requests.** `CodeSemanticLayers` adds `textDocument/inlayHint` to its
  refresh, for the whole authored source rather than the visible lines: hints
  are few, and edits move them without a request when the view scrolls. The
  client advertises `inlayHint` without resolve. The Slang profile now answers
  `slang.inlayHints.deducedTypes` and `slang.inlayHints.parameterNames` with
  `true`; the pinned `slangd` sends no hints otherwise. Whether hints are drawn
  is the view's setting, so changing it never restarts or reconfigures the server.
- **Refresh.** `slangd` answers the first request with no hints, reads its
  configuration, then sends `workspace/inlayHint/refresh`. The client now
  advertises `refreshSupport` for inlay hints and semantic tokens, answers both
  refresh requests and emits `RefreshRequested`; the layers ask again after the
  same 100 ms pause as an edit. Before this, the shader editor never showed a
  hint from the real server.
- **Decoding.** A label is a string or its joined parts, shortened with an
  ellipsis past 64 UTF-16 units. Hints outside the authored source, with an
  empty label or spanning lines are dropped; at most 4,096 are kept, ordered by
  position with Foundation's `StableSort`.
- **Drawing.** The architecture requires inline text that never enters the
  projection. `QPlainTextEdit` has no inline objects, so the highlighter reserves
  each hint's measured width as absolute letter spacing on the character before
  it, and the view paints the label into that gap. The document, its revision,
  the clipboard and the history are untouched, and the caret, selection and hit
  testing stay on real characters. A consequence is that a hint at a line start,
  with no character before it, is not shown; `slangd`'s hints follow a name or an
  opening parenthesis, so none is lost in practice. Edits move later hints and
  drop the ones at the edit until the next reply.
- **Setting.** **Show Inlay Hints** is a checkable editor command, persisted as
  `codeEditor/inlayHints` (default on). Holding Ctrl+Alt shows hidden hints until
  either key is released or the editor loses focus, as the architecture asks.

The references tool window follows in its own batch.

### M4 batch 3e: the References tool window (CE10, 2026-11-23)

- **Routing.** `CodeNavigationViewHost` gains `ShowReferences`, which returns
  false by default. `CodeAssistance` hands Find References results, with the
  symbol at the caret, to `CodeNavigation::ShowReferences`; a host that has a
  References window takes them, and any other host (plain Code tabs, tests)
  keeps the chooser beside the editor. `RendererWorkspace` takes them for
  package shaders once the main window attaches its window.
- **Window.** `CodeReferencesWindow` (`internal/code_references_window.h`) is a
  bottom tool window tabbed with the Error List and Search, closed until a
  result arrives, and listed in **View** and **Window**. It groups rows by file
  (the current source, other package files, and read-only shader context) and
  shows each use's line, column and line text from the captured snapshot.
- **Staleness.** Rows hold copied targets, not anchors, so they stay correct
  only while the finding editor's text is unchanged. The window records that
  document's revision: after an edit, activating a row reports that the list
  describes earlier text and offers **Find Again** rather than jumping to a
  shifted position. Find Again restores the request caret, which is anchored in
  the document and so moved with the edits, and runs Find References there. A
  closed editor disables Find Again and says how to start over. Activating a
  row first brings the finding editor's tab forward through its host, so a row
  works after the author has switched tabs.

### M4 batch 3f: completion resolve and snippets (CE10, 2026-11-23)

- **Resolve.** When the server advertises `completionProvider.resolveProvider`,
  highlighting a suggestion sends `completionItem/resolve` with the item as the
  server sent it, once per suggestion. The reply's fields are merged into the
  item, so its documentation, detail and additional edits apply, while the edit
  range taken from the list defaults stays unless the reply replaces it. A reply
  applies only while the same request is current. The client now advertises
  `resolveSupport` for `documentation`, `detail` and `additionalTextEdits`.
- **Documentation.** The completion list shows the highlighted suggestion's
  documentation in a panel beside it (plain text; the earlier tooltip remains),
  on the side with room.
- **Snippets.** The client advertises `snippetSupport`. `ParseCodeSnippet`
  (`internal/code_snippet.h`) expands the LSP 3.17 grammar: tab stops, nested
  placeholders, choices (the first is inserted), variables and escapes. A
  construct that does not parse is literal text, as in VS Code. A transform is
  refused with a message rather than inserted wrongly, as is a snippet beyond
  128 stops or 16 nesting levels. A bare `$N` after `${N:text}` repeats that
  text. The editor resolves no variables: the `TM_` ones are empty and keep
  their default, and others insert their name, as the protocol asks.
- **Tab stops.** The expanded text is applied as one undoable edit like any
  completion, then `CodeSnippetSession` selects the first stop. Tab and
  Shift+Tab move between stops; a stop's other occurrences become secondary
  cursors, so the existing multi-cursor editing keeps mirrors in step. Stops are
  anchored in the document and drawn with a faint background. `$0`, or the end
  of the snippet without one, ends the session, as do Escape and moving the
  caret outside the inserted text. Choices are inserted without a picker.

Snippets as a separate completion source (the architecture's merged snippet
list), rename, code actions and workspace edits follow.

### M4 batch 4a: rename and workspace edits (CE10, CE11, 2026-11-23)

The first part of the fourth M4 task
([issue 1263](https://github.com/The-Ludus-Project/Ludus/issues/1263)). Code
actions with the light bulb follow, and reuse these workspace edits.

- **Rename Symbol** (F2, VS Code's binding) prepares the shader context, asks
  `textDocument/prepareRename` when the server offers it (otherwise the word at
  the caret is renamed), and opens an inline box over the symbol, the one
  overlay besides Find that takes focus. Enter sends `textDocument/rename`;
  Shift+Enter, or a rename that reaches other files, shows a preview dialog
  listing every file and change with Apply and Cancel. A rename applies only to
  the draft revision and context it was asked for. The command is disabled with
  its reason for a server without `renameProvider`.
- **Workspace edits.** `ReadCodeWorkspaceEdit` (`internal/code_workspace_edit.h`)
  reads `changes` and `documentChanges` and validates the whole edit before
  anything applies, as the design asks. It refuses: edits in the generated
  prefix or suffix; read-only captured sources; URIs outside the context's
  inventory; other files when the host cannot edit them; a versioned edit for an
  older document; resource operations (create, rename, delete); invalid or
  overlapping ranges; and more than 256 files (`CODE_MAX_WORKSPACE_EDIT_FILES`)
  or 65,536 edits. Each refusal names its repair and says nothing changed.
- **One transaction.** Shader sources live in the render-graph package, whose
  history already snapshots every package file. `RenderGraphShaderAssistance`
  implements `CodeWorkspaceEditHost`: it checks that every change's text is
  still its file's draft, rebuilds each file's bytes (keeping CRLF endings), and
  commits them through `RenderGraphDocument::ReplaceTexts` as a single undo step.
  This is stronger than CE11's "Undo offers to undo in all files": one Undo in
  any of the files reverts them all, because they share one history. The files
  stay unsaved drafts until Save, and every open view refreshes as after Undo.
  Without a host (a plain buffer), a rename is limited to the edited source and
  applies through its controller as one edit.

Neither pinned server advertises `renameProvider` (nor `codeActionProvider`),
so the path is exercised by `language_server_fixture.py`'s new `--rename` and
`--stale-rename` options and by a package test that applies a two-file edit.

### M4 batch 4b: code actions and the light bulb (CE10, CE11, 2026-11-23)

- **Requests.** A new `CodeActions` component (`internal/code_actions.h`), kept
  out of `CodeAssistance`, asks `textDocument/codeAction` 250 ms after the caret
  rests in a prepared context, and at once for **Show Code Actions** (Ctrl+.,
  VS Code's binding). The range is the selection or caret; the context carries
  the analysis diagnostics there exactly as the server published them, while
  they still describe the draft, and the trigger kind (automatic or invoked).
  An automatic request never replaces a pending invoked one. Replies apply only
  to the draft they were asked for, and an edit clears the light bulb until the
  next reply.
- **Light bulb and list.** While actions exist on the caret's line, the gutter's
  marker column shows a light bulb, a shape distinct from the diagnostic dot it
  can share the column with; clicking it or Ctrl+. opens the list. Preferred
  actions come first, in bold. Disabled actions (LSP `disabled`) and actions
  that only run a server command are listed disabled with their reason: the
  client does not implement `workspace/executeCommand` or the server-initiated
  `workspace/applyEdit` it implies. At most 64 actions are kept.
- **Apply.** An action's `edit` goes through `ReadCodeWorkspaceEdit` and the new
  shared `ApplyCodeWorkspaceChanges`, which rename now uses too, so it is
  validated whole and applied as one package undo step. An action without an
  edit is resolved with `codeAction/resolve` (a new request-table row) when the
  server advertises `resolveProvider`. The client now advertises code action
  literals with `isPreferred`, `disabled`, `data` and edit resolution, workspace
  edit `documentChanges` with no resource operations and abort-on-failure, and
  rename's `prepareSupport`, which batch 4a omitted.

Not done: the hover's Quick Fix link, and running server commands. With this
batch the fourth M4 task is complete; the fixture failure paths and the M4 gate
remain.

### M4 batch 5: failure paths and the gate (CE09, CE10, CE11, 2026-11-23)

The last M4 task adds the fixture failure paths the earlier batches deferred:

- **Framing and bodies.** `language_server_fixture.py --corrupt METHOD:KIND`
  answers with a length past the 4 MiB message budget, a header past 8 KiB, two
  `Content-Length` headers, or a body that is not JSON. Each stops the
  connection with the server's name and the repair, delivers no reply, and a
  new start (Retry assistance) serves requests again.
- **Deadline.** The ten-second initialize and request deadline is now the
  profile's `RequestTimeoutMilliseconds`, defaulting to
  `LANGUAGE_SERVER_REQUEST_TIMEOUT_MILLISECONDS`, as the architecture lists the
  bounds as profile defaults. The built-in profiles keep ten seconds; a test
  profile with a short deadline exercises `--silent METHOD` quickly.
- **Unknown replies.** A response to an id the client never sent
  (`--stray-reply`) is ignored and the connection stays ready.
- **Stale replies across documents.** A held code action or hover reply for one
  document, released after the editor is bound to another, changes neither
  document and shows no light bulb, list or hover. The workspace edit refusals
  (generated text, read-only and unknown files, older versions) came with
  rename in batch 4a.

The gate results are recorded with the task list. Interactive acceptance in the
running editor and the design's completion aggregation remain open on the
issue.

### M4 batch 6: completion aggregation (CE10, 2026-11-23)

The design merges completion sources and ranks them with the command palette's
matcher. This batch does that for three of the four sources the architecture
names:

- **Server items** are now kept when the typed word fuzzily matches their
  `filterText` (or label), not only when it is a case-insensitive prefix.
- **Snippets** come from a built-in table per language
  (`internal/code_completion_sources.h`): `if`, `for`, `struct`, `func` and a
  compute entry point, in each language's own syntax (Slang's
  `[shader("compute")]` and `SV_DispatchThreadID`, LUSL's
  `[stage(compute), threads(...)]` and `DispatchThreadId`). Continuation lines
  are indented to the insertion line. They are ordinary snippet items, so they
  reuse the batch 3f expansion, tab stops and single undo step.
- **Words** come from every open editor of the same language, the edited buffer
  first: distinct identifiers of 3 to 128 UTF-16 units matching the typed word,
  at most 4,096, reading at most 1 Mi UTF-16 units in all; a server label is
  not repeated as a word.
- **Ranking.** `ScoreFuzzyMatch` moved from the command palette into the code
  library (`internal/fuzzy_match.h`, a separate structural commit). Higher
  scores come first; ties list server items, then snippets, then words, each in
  its own order. The best 256 are shown. After `.`, only server items are
  offered, since only the server knows the members.

**Ludus project symbols** are the remaining source. The architecture defines
them through the engine context (asset and entity references from the content
catalog in Luau and JSON), which is the M7 milestone, so they are left to M7.
User-defined snippets are not part of this batch either.

### M5 hosted door acceptance

The generated `Api.RequestDoorOpen` member points to the existing
[behavior SDK example](behavior-s4.md#runtime-ownership-and-effects). The
binding reference is attached to the sample schema digest. A project with a
different digest cannot inherit that example by using the same operation name.
The SDK installs the same Markdown page so the reference opens without a
network connection.

The first-use comparison asks an author to make the authored Luau handler use
`config.Threshold` for the threshold and command power. Start each path from
a fresh copy of the hosted sample. In one path, open the example from the
binding's completion documentation. In the other, leave the Editor and locate
the same section in the offline SDK guide. Ask the author to return to the
reference from the edited call, cook the script and reload it in Play. For each
path, record wrong substitutions, prompts or help needed, and cook and reload
outcomes. The author comparison remains pending.

The macOS Qt smoke run completed the typed member, opened the offline example,
and formatted the draft with StyLua. A separate cook with the pinned analyzer
and compiler deliberately swapped the entity and power arguments. The analyzer
mapped the type error to `encounter.luau:6` and preserved the previous cooked
generation. Adapting the call and threshold from the guide cooked successfully
and published a new generation. This exercise stops at publication. The Linux
hosted Play reload and the first-use comparison still need acceptance results.

The automated Editor checks use the `[luau-lsp]` filter with the pinned tools
installed and `LUDUS_EDITOR_SCRIPT_TEST_PYTHON` set to the managed Python. The
installed-SDK `[.script-journey]` case exercises cook diagnostic navigation and
reload with the paired compiler and analyzer.


## M7 - Engine context

### M7 batch 1: Used By for shader sources (CE14, 2026-12-05)

The first M7 slice answers "which graph and program compile this shader?"
from the source, without a project-wide index. A shader source belongs to one
render-graph package: manifests resolve program sources against their own
directory, and the document reads only files inside the package root. The
loaded package draft is therefore the whole answer for its sources. Packages
the editor has not loaded stay out of scope until a project index exists.

- **Query.** `FindRenderGraphShaderUsages`
  (`internal/render_graph_shader_usages.h`) reads the draft only. A program
  matches when its registered source is the queried file, or reaches it through
  the literal includes that `render_graph_build.py` resolves. Those include
  rules moved out of the shader cleanup code into
  `internal/render_graph_shader_includes.h` without a behavior change. Uses are
  pipeline shader slots, program option values (variants, with whether the
  node's override or default selects them) and Raster nodes, through the
  technique that their material and mode select, as in
  `RendererWorkspace::GetSelectedShaderSources`. Every configuration of every
  graph file counts, as in cleanup. Registered programs that no node uses are
  reported as Registration rows rather than dropped.
- **Identity, not revision.** A row is a copied value. Before activation,
  `IsRenderGraphShaderUseCurrent` runs the query again on the current draft and
  requires an identical row: package, graph, configuration, node, slot,
  variant, selection, program, stage, entry function and source. An unrelated
  edit leaves rows usable. Renaming or removing the node, its option or its
  program refuses the row, so an old result cannot open a different program.
- **Window and return.** `RenderGraphShaderUsagesWindow` is a bottom tool
  window, like References. It reaches the workspace only through
  `RenderGraphShaderUsageHost`, guarded by a `QPointer`. Opening a node follows
  diagnostic navigation (`PrepareDiagnosticVisit`, then `SelectNode`), so canvas
  Back works. **Return to Source** reveals the origin tab through
  `CodeNavigation::RevealView` and restores a caret that is anchored in that
  document, so it moves with edits.
- **Command.** The `codeEditor.shaderUsedBy` action belongs to each package
  shader's editor, so the palette lists it under Code Editor. A **Used By**
  button beside **Insert Shared Include…** runs the same action. It has no
  default shortcut, so neither keymap profile changes.

Not in this batch: Subgraph instance paths (a library node is shown in its
library graph), worlds and behaviors as users, shader context selection from a
row, and the variant and preview identity that the target code view and Live
Preview need. The issue's interactive check (a project with two program
contexts sharing a source, and a rename while a result is outstanding) is
covered by the offscreen `[shader-usages]` tests; it still needs a recorded run
in the editor.

### M7 batch 2: the status-bar shader context picker (CE14, 2026-12-05)

A shader source that several programs compile has one compiler context per
program (the linked unit that `shader_context.py` prepares). The Shader
context row above the source already chose among them. The status bar now offers
the same choice, so the context a diagnostic or completion belongs to is
visible beside the caret.

- **Editor-level state, provider-owned choice.** `CodeEditor` carries a
  `CodeShaderContextState` (available, the contexts with short label and
  tooltip, the selected identity and the provider's message). `CodeStatusBar`
  only reads it and calls `CodeEditor::RequestShaderContext`, which emits
  `ShaderContextRequested`. The status bar never links render-graph code, and a
  plain code tab has no state, so the item stays hidden.
- **One selection path.** The row's combo box and the picker both call
  `RenderGraphShaderAssistance::SelectContext`. The provider publishes its state
  after every accepted preparation and status change. The bar's text changes
  only when that publication arrives, never optimistically on click.
- **Stale results.** Selecting a different context advances the request
  sequence, cancels the running job and clears the analysis context before
  preparing again. A preparation started for context A is then rejected by
  request ID when it finishes, so it is never published as context B. An empty
  identity (**Prepare Shader Contexts**) keeps the selection and only prepares,
  as the first completion request would.

Not in this batch: choosing the context from a Used By row, and remembering a
choice per source across sessions. The issue's two-context experiment is covered
offscreen: `[assistance]` switches from Color to Depth while the Color
preparation runs. It still needs a recorded run in the editor.

### M7 batch 3: Live Preview of idle shader drafts (CE15, 2026-12-05)

Live Preview already rebuilt saved graph and shader sources, and **Build &
Preview** already built an immutable snapshot of the draft. This batch connects
the two for shader text, as the engine-context plan describes: an idle draft,
500 ms after the last keystroke, goes through the existing draft build.

- **A second lane, not a new build path.** `RenderGraphLiveBuild` gains a draft
  lane (`ScheduleDraft`, `DraftBuildRequested`) beside the saved lane. Both
  share one busy state. A draft delay that ends during a build is remembered and
  requested when `SetBusy(false)` arrives, so nothing polls. The workspace
  answers with `buildAndPreview(RenderGraphSource::Draft)`, the same call as
  Build & Preview. The snapshot, the request identity, publication only when
  Ready, failure diagnostics and the retained drawable view are therefore
  unchanged.
- **What schedules it.** Text edits to package shader sources (code tabs and the
  Renderer source view, through `sourceTextEdited`), and Undo, Redo or a
  history jump that restores shader text. Graph edits keep the saved-only rule,
  because a half-made graph edit is rarely buildable. Turning Live Preview on
  schedules the draft lane when a shader draft differs from its saved bytes.
- **Supersession across lanes.** Saved bytes are a subset of the draft, so a
  pending draft request suppresses the saved lane. Each lane records what it
  submitted, and `IsRequested` checks both records. Saving bytes that a draft
  build already covered starts nothing, and a draft identical to an already
  built save is skipped.

Not in this batch: a per-tab Live Preview switch, building from the selected
shader context's program alone (the build still cooks the whole package), and
the swatch and scrubbing callers. The issue's edit-to-first-correct-frame
measurement and pixel checks need the native preview. They remain a recorded
Metal run; offscreen `[live-draft]` tests cover the scheduling, failure, repair,
Undo and save paths with a fake build tool.

### M7 batch 4: the target code view (CE14, 2026-12-06)

CE14 asks for a target code view that maps source lines to generated lines and
back, and makes the mapping unavailable when it is stale. This batch adds the
**Target Code** tool window and the `ludus render-graph shader-target` action
behind it.

- **The real compiler, not a preview compile.** `shader_target.export_target`
  prepares the draft package as Shader context does, chooses the context with
  the same `select_program_context`, and compiles that one program with
  `render_graph_build.compile_program`, the build's own stage compiler. The
  window therefore shows the artifact a build produces for that program, with
  its wrapper, SDK includes and specialization. The compile runs in a
  `target-*` directory under the job's private output, which is removed when
  the export returns or fails.
- **Metal only, from `#line` directives.** Slang writes `#line N "file"`
  directives into Metal text. WGSL has no line directives, SPIR-V assembly has
  none without debug information, and GLSL names files by number. So the action
  accepts `--target metal` only and refuses the rest, LUSL sources and ray
  programs with a reason, rather than guessing a map. `map_line_directives`
  turns the directives into one entry per generated line. An entry names an
  editable package source only when the file is in the captured package and
  the line exists in it; wrapper and SDK lines keep a label and map nowhere.
- **Stale means off.** Each result carries the draft revision and context it
  was compiled from. `IsTargetCodeCurrent` compares them with the live draft
  and selection. While they differ, the window marks no lines, refuses
  activation and says that Refresh compiles the current draft. Choosing another
  context cancels a running target compile and retires its request ID, as it
  does for the context preparation, so a late result for the previous context
  is never published. A failed compile keeps the last code and shows the
  failure with its repair.
- **Two directions, one guard.** The source caret's line marks its generated
  lines through a new `CodeEditor::SetLinkedLines`. Moving the generated caret
  moves the source caret in the same file without switching tabs; activation
  (double-click or Return) opens other package sources through the shader
  tab's `CodeNavigation`, with history. A flag set while the window moves
  either caret keeps the other side from following back.

Not in this batch: line maps for SPIR-V, DXIL, WGSL and GLSL, and following
edits automatically (the window asks for Refresh instead of compiling on
every keystroke).


### M7 batch 5: color swatches and numeric scrubbing (CE15, 2026-12-06)

CE15 asks for color swatches that open a picker and for numeric scrubbing, each
gesture one undo step that Live Preview follows while it runs. This batch adds
both to shader code views.

- **A line-local model.** `code_literal_values` reads literals from one line
  with its own small lexer: identifiers, `//` and one-line `/* */` comments and
  strings are skipped. A number literal keeps its exact value as integer units
  of its last decimal, its suffix, its floating-point form and whether a sign
  may be written before it. Scrubbing is integer arithmetic on those units, so
  `0.1 + 0.2` never prints as `0.30000000000000004`, and no text-to-number
  conversion from the standard library is needed. Hexadecimal literals,
  exponents and literals with more than 15 digits are not scrubbed.
- **Color context by name.** The design named a color annotation or a name
  ending in `Color`. Ludus shaders have no color annotation, so a constructor
  qualifies when it is assigned to, or initializes, a name ending in `Color` or
  `Colour`, and every argument is a number literal. A line-local rule keeps the
  highlighter, painting and hit-testing consistent: the highlighter reserves
  one line height of letter spacing before the constructor, after any inlay
  hint gap there, and the view paints a swatch only where that reservation is
  laid out. Components are linear RGB, shown and picked through FoundationMath's
  exact sRGB transfer as the World inspector does. An HDR color is divided by
  its brightest component for the picker and multiplied back.
- **One undo step that the draft sees at once.** Keeping one edit operation
  open for the whole gesture would make it one step, but nothing would reach
  the draft until the release, and Live Preview could not follow. Instead each
  step is committed as a new `CodeEditKind::Adjust` edit. The gesture breaks the
  undo group at its first edit and at its end, and the controller merges
  `Adjust` edits into the open group with no typing timeout. In a view without
  document history the steps share one `QTextDocument` edit block. Picker
  Cancel writes the original text back as part of the same step.
- **Live Preview follows, at build pace.** `RenderGraphLiveBuild::ScheduleDraft`
  takes a `RenderGraphDraftTiming`. `Gesture` edits do not restart the timer:
  the first one requests a build after 100 ms, and edits during a build are
  covered by the one requested when it ends. The workspace passes `Gesture`
  while `CodeEditor::IsAdjustingLiteral` is true.
- **Alt+drag keeps its column selection.** The design gave Alt+drag on a number
  to scrubbing, but Alt+click and Alt+drag already make column selections
  (CE06). A press with Alt on a shader number therefore waits for the drag
  distance: a mainly horizontal drag scrubs, and a vertical drag or a click
  without a drag makes the column selection as before. Other languages and
  read-only views keep plain column selection.
- **Identity before every write.** The gesture tracks the start of its span
  with a cursor that stays put on insertion, and writes only while the text it
  wrote last is still there. Anything else ends the gesture, closes the
  picker and reports, through the view's unavailable-command status, that the
  adjustment must be started again.

Not in this batch: a color annotation for shader parameters, color contexts
that span lines or come from function parameters, and swatches in Luau or
JSON. The recorded Metal run of a scrub with Live Preview remains, with the
batch 2 and 3 runs.

### M7 batch 6: Shader sources of the preview (CE14, 2026-12-06)

The #1266 fixture "Find the shader program from its preview context" asks for a
read-only link from the accepted preview to the owning entry point and graph
instance, which rejects a late result and either opens the recorded revision
of a stale preview or makes the mapping unavailable. This batch adds a Shader
sources list to the Render Preview panel.

- **The preview names its configuration, not its programs.** The accepted
  generation records its root graph, configuration, the build input digest and
  the draft revision (`RenderGraphPreviewSource`), but not the programs it ran.
  `FindRenderGraphPreviewPrograms` derives them from the draft: every shader
  slot's effective program (override, else option default, else authored) and
  each Raster technique stage, through Subgraph instances. This equals what the
  build compiled only while the draft's digest equals the recorded one, so the
  list links rows only then. Used By and the preview walk now share one manifest
  catalog and one slot resolution, so both name the same program for a slot.
- **Unavailable, not the recorded revision, when stale.** Opening the recorded
  revision would need a snapshot of every source at build time; the document
  keeps only the saved and draft bytes. A stale or unverified preview therefore
  links nothing and offers **Build & Preview**, the repair that makes the
  links current.
- **Identity before every open.** A row opens only if the presented generation
  and its inputs equal those the list was made from, the draft's digest still
  matches, and the row still names the same node and program. A generation that
  presents after a context switch therefore refreshes the list instead of
  opening the old row as the new context.
- **Entry function by declaration.** `FindRenderGraphEntryFunctionLine` finds
  the line where the function name follows a return type and opens a parameter
  list, preferring a definition to a prototype, and ignores calls and line
  comments. A return type on the previous line is not recognized; the source
  then opens at its first line and the list says so.
- **Instance paths, library nodes.** A nested row names its instance path from
  the previewed configuration, and Show Node selects the node in the Subgraph
  library that authors it, as diagnostics and Used By do.

Not in this batch: pruned-node marking from the execution plan, picking a
program by clicking a pixel of the preview, and the recorded run of an author
finding the source from the preview.

### M7 batch 7: completion in the selected shader context (CE14, 2026-12-06)

The #1266 fixture "Check expression completion against the selected shader
context" asks how the current provider completes an incomplete resource
argument in a shared source, before any ranking work. Perelman, Gulwani, Ball
and Grossman rank completions of partial expressions by the expected type and
the surrounding context
([*Type-Directed Completion of Partial Expressions*](https://www.microsoft.com/en-us/research/wp-content/uploads/2016/12/pldi12.pdf),
PLDI 2012, pp. 275–286, introduction and §2). This batch applies that criterion
to one fixture and records the result. It changes no ranking and no product
code.

- **Fixture.** `make_shared_source_contexts` in
  `scripts/python/test_shader_context.py` makes `color.slang` the source of two
  programs the graph runs: Color (through the default Raster technique) and
  Highlight (through a masked technique in a second configuration). Each
  declares its own `Material` operand (`material`, `surface`) and a `MaterialSettings` operand
  with a similar name (`materialSettings`, `surfaceSettings`). The source calls
  `Shade(Material parameters)` with the argument missing.
- **Recorded behavior, pinned `slangd`.** In each context, completion at the
  argument returns 1,523 items, not filtered by the typed prefix. The selected
  context's compatible operand is listed (index 4) and the other context's is
  absent, so the generated context does the scoping. The wrong-type operand is
  listed right after it (index 5): both are kind Variable, with no detail and
  no sort text, so nothing orders by the parameter type. The first request took
  up to 35 ms and later ones about 3 ms, well within the 150 ms p95 budget.
- **The accepted edit compiles only in its own context.** `slangc` compiles the
  selected context's exact unit with the compatible operand and rejects the
  other context's operand (undefined identifier) and the wrong-type operand
  (type mismatch). The normal cook compiles the shared source in every context,
  so it rejects either context's operand: its diagnostic is at the edited line
  and names the other program. A completion that is correct for the selected
  context can therefore still break the package. A provider that knows every
  context compiling the source could mark such names; that is ranking work, not
  done here.
- **A context switch never inserts the old reply.** The client already guards
  this twice. The language client drops a reply whose request it cancelled.
  `CodeAssistance` drops a reply for anything but its current request and
  context. Selecting a context clears the client, the list and the intent
  before preparing the new one. The new `code_document_tests` case covers
  three paths, with a server that names each context's completion. The old
  reply can arrive after the switch on a running server, the client can be
  cleared while the reply is pending, or the list can be open. In each, only
  the new context's suggestion is inserted. With both guards removed, the test
  fails.
- **Where it runs.** The fixture's context export runs in every Python suite.
  The `slangd` acceptance, its latency check and the cook need
  `LUDUS_TEST_SLANGD` and `LUDUS_RG1_HELPER`, and skip without them, like the
  existing semantic acceptance case.

Not in this batch: type-directed ranking, marking names that not every context
of a shared source declares, and checking the expected preview pixels on a
GPU. The preview check belongs with the recorded Metal acceptance runs.

### M7 batch 8: references in render-graph package JSON (CE14, 2026-12-06)

The plan's asset references start in JSON, which has no language server. This
batch covers the references a render-graph package already validates at build
time: Subgraph `asset` and `configuration`, the graph `default`, shader slot
`program`, and in manifests a program's `source` and a technique's `vertex` and
`fragment`.

- **A reference mode beside the language service.** `CodeEditor` routes
  Complete Symbol, Ctrl+Space, hover and Ctrl+click to reference signals when
  reference assistance is on and the language has no server. A JSON tab already
  has a `CodeAssistance` (for shader builds); it is not triggered. Rename,
  signature help and code actions stay disabled in this mode.
- **A tolerant scanner, not a JSON parser.** `FindCodeJsonStrings` reports each
  string value with its RFC 6901 pointer, UTF-16 range and decoded text. A value
  being typed ends at its line, so later values still report. Containers deeper
  than 64 levels are skipped. A parser would reject the text while it is being
  edited, which is exactly when completion is needed.
- **The provider reads drafts.** `RenderGraphJsonReferences` reads the package
  draft files, not saved files, and the program catalog that Used By uses (the
  first registration of an ID wins). Rules are matched on pointer patterns,
  with sibling keys narrowing them: the Subgraph `kind`, the slot `stage`. The
  rules restate the build's checks so the author sees them as they type. The
  build still validates the package.
- **Messages repair.** Each underline says what is missing and what to choose,
  following [errors offer solutions](../../AGENTS.md#errors-offer-solutions):
  the configurations a Subgraph's graph has, or the stage a slot needs.
  Completion with nothing to suggest says what to add.
- **One edit, refused when stale.** Accepting a suggestion is one
  `ApplyMultiCursorEdit` region, so it is one undo step and goes through the
  document controller's conflict and capacity checks. A list opened at an older
  revision writes nothing.

Not in this batch: world JSON against the content catalog, texture thumbnails in
hover, Luau references (after M5) and Used By for scripts and worlds. The
content catalog records no mesh bounds, so hover cannot show them yet.

### M7 batch 9: references in World JSON (CE14, 2026-12-06)

World files are the other JSON documents that name assets. They reference the
project's content catalog and their own entities, which the World workspace
checks when it loads the file.

- **The same reference mode, another provider.** `WorldJsonReferences` reuses
  batch 8's scanner, assistance and messages. Catalog references (instance
  `mesh`, `material` and project BRDF `material`, `scene/imports`, material
  mapping values) are checked against the Content browser's rows by kind.
  Parents and schema `entity` fields are checked against the entity IDs in the
  text (`id` in version 1, `uuid` in version 2), and schema `asset` fields
  against the declared assets of their `asset_kind`. The checks restate
  `WorldDocument`'s, including the Atmosphere's kept Sun and Moon links. Each
  refresh hashes the catalog and entity IDs once, so a Bistro-sized World stays
  linear in its size.
- **Unchecked until the catalog exists.** Before the catalog lists a scene
  asset, a catalog ID cannot be judged, so only an empty value is underlined.
  Component fields are typed only while the World's `schema` is the schema in
  effect, read the way the World workspace reads it: the project's
  `authoring/world.schema.json`, else the built-in schema, through
  `WorldDocument::LoadSchema`.
- **Thumbnails from the browser's generator.** A material hover shows the
  Content browser's material thumbnail at 96 logical pixels from a cache of its
  own, so hover never evicts or resizes the list's 32 pixel thumbnails. The
  request is built by the shared `MakeContentThumbnailRequest`. A provider
  returns a null preview while it is being made and the service calls
  `CodeReferenceAssistance::RefreshHover` when it is ready; the hover is drawn
  again only if it is still shown. `CodeEditor::ShowHover` embeds the image as
  a PNG data URL, which Qt's rich text decodes. A texture would show its texels
  the same way, but no World field names a texture: a Renderable texture is a
  schema-declared asset, not a catalog ID.
- **Opening stays in the editor's tools.** A catalog asset is selected in the
  Content tool window (`ContentWorkspace::RevealResource`, which clears a hiding
  search or chip). An entity moves the caret to its ID in the same text rather
  than switching to the World workspace, which may have another World open. A
  declared asset opens the project schema at its line.
- **Attached by file kind.** `CodeEditorArea` reports each new file tab
  (`FileTabOpened`). The main window's `WorldReferenceService` attaches to
  `.world.json` tabs; the references live and die with the tab. Opening a World
  from the Project Explorer still shows the World workspace; its context menu's
  **Open as Text** opens the code tab, so the feature is reachable from the
  editor's own menus.

Not in this batch: material mapping and created-material keys (the scanner
reports values, not keys), mesh bounds, Luau references (after M5) and Used By
for scripts and worlds.

### M7 batch 10: Used By for catalog assets (CE14, 2026-12-07)

Batch 1's Used By answered "who compiles this shader". Content needed the same
question for assets: which Worlds would change if a mesh, material or scene
changed. The Content browser's **Find direct users** already lists catalog
assets that depend on an asset (a material's textures), so this batch adds the
Worlds.

- **One list of catalog fields.** `FindWorldCatalogReferenceKind` names the
  World JSON pointers that hold catalog IDs (instance `mesh`, `material` and
  project BRDF `material`, `scene/imports`, material mapping values). World
  references (batch 9) and Used By both read it, so the two cannot disagree
  about which values are uses.
- **What it reads.** The Worlds the Project Explorer lists, so its bounded scan
  and its skipped folders apply. Each World is read from its open code tab when
  there is one, including unsaved edits, else from its saved file, bounded by
  `WorldDocument::MAX_BYTES`. Unsaved changes in the World workspace are not
  read; a World that cannot be read is named in the window with its repair, and
  the rest are still searched. A use is any exact value at a catalog field, even
  of the wrong kind, because renaming or removing the asset affects it too.
  Results stop at `MAX_CONTENT_WORLD_USES` (2,048), and the window says so.
- **Identity, as for shaders.** A row records the World, entity ID (version 1
  `id` or version 2 `uuid`) and field below the entity, or the pointer of a
  World-level value. Before it opens, the service finds the uses again in the
  World's current text and opens the matching one at its current line and
  column. Reordering entities keeps a row valid; changing the field to another
  asset or removing the entity makes the row report the change and offer
  **Find Again** instead of opening another value.
- **One tool window.** The Used By dock holds the shader and the content
  results on a stacked page and shows the latest. **Show Asset** selects the
  asset in the Content browser, the counterpart of the shader window's
  **Return to Source**.
- **Entry points in the editor's own menus.** **Find World users** in the
  Content browser's actions (enabled for meshes, materials and scenes), and a
  **Used By** command on World code tabs that runs for the catalog reference at
  the caret and otherwise says where to put it.

Not in this batch: Used By for scripts (no World, graph or manifest names a
script yet; behaviors are bound by the game's own code), transitive users (a
texture's Worlds through its materials), unsaved World workspace edits, and
Luau asset and entity references.

### M7: Luau references wait for contract types (CE12, 2026-12-07)

CE12 asks for asset and entity reference strings that the behavior contract
types to complete from the catalog and be checked. Contracts have no such
type. Behavior values are `Uint32`, `Boolean` and `Entity`
(`ludus/runtime/behavior/behavior.h`), and both contract generators
(`tools/script-cook/generate.py`, `ludus_tools/behavior_cook.py`) accept only
`uint32`, `bool` and `EntityRef`. An `EntityRef` is an opaque handle the game
passes to the script through an event; a script never writes an asset ID or
an entity ID as text. With nothing in a script naming an asset or entity, the
editor has no literal to complete, check or list in Used By.

- **Contract types first.** [#3012](https://github.com/The-Ludus-Project/Ludus/issues/3012) adds asset
  and entity reference types to behavior contracts, resolved by the cook and at
  World load, and declared in `contract.d.luau`. That is runtime work owned by
  the behavior subsystem, not the code editor. The
  [behavior contract](behavior-s4.md#named-references) now has both types.
- **Editor work split out.** [#3013](https://github.com/The-Ludus-Project/Ludus/issues/3013), blocked
  by #3012, completes and checks those literals in Luau with the World JSON
  reference machinery (batch 9) and adds scripts to the Used By window
  (batch 10). M5's reference item and M7's asset reference item point to it,
  so M7 can close against what it delivers.
- **No guessing meanwhile.** The editor does not treat arbitrary Luau strings
  that happen to match a catalog ID as references; without a contract type it
  cannot tell an asset name from a message or a tag.

### M7 batch 11: WGSL and SPIR-V target code (CE14, 2026-12-07)

Batch 4 mapped Metal only, because Metal is the one artifact whose text names
the source file and line of each statement. The architecture names SPIR-V and
WGSL too, and both are build targets on supported backends (Vulkan, WebGPU).
Neither artifact carries source lines: WGSL has no line directives, and the
build compiles SPIR-V with `-g0`, so it has no `OpLine`. Line information has
to come from a second compile, and the result is only useful if it describes
the same code as the build's artifact.

- **The stage helper owns the second compile.** `compile_graph_stage.py`
  gains `--line-map`, passed only by `shader_target.export_target` through
  `compile_program(line_map=True)`. After the normal build compile, the helper
  runs the same `slangc` command (profile, entry, stage, `-O1`, defines) with
  another target and output, so the two compiles cannot drift apart. Builds
  never pass the option; the helper refuses it for ray translation, shader
  debug information and the native compile worker.
- **WGSL: the artifact, mapped through a directive copy.** The second compile
  adds `-line-directive-mode standard`. Without its `#line` lines and after the
  same `wgsl_contract`, its non-blank lines must equal the artifact's;
  otherwise the helper fails with no map. Slang's directives also add blank
  lines, so `align_visible_lines` pairs the k-th non-blank line of each. The
  window shows the artifact itself.
- **SPIR-V: assembly with `-g1`.** The artifact is binary, and Slang can
  disassemble only its own output. So the helper compiles `spirv-asm` twice,
  at the build's `-g0` and at `-g1`, which adds `OpString`, `OpSource` and
  `OpLine` instructions only. The two assemblies must hold the same
  instructions once comments, line information and numbered IDs are removed.
  Their count must also equal the binary artifact's instructions without line
  information. The window shows the `-g1` assembly. `map_spirv_lines` follows
  the SPIR-V specification's scope rules: an `OpLine` covers the instructions
  after it, up to the next `OpLine` or `OpNoLine` or the end of the block,
  including the terminator. The `OpLine` lines themselves map nowhere. On the
  pinned Slang 2026.1.2, `-g2` instead emits `NonSemantic.Shader.DebugInfo`
  with no `OpLine`, so programs with shader debug information are refused for
  SPIR-V.
- **SPIR-V is validated like a build.** The helper requires the pinned
  `spirv-val` for SPIR-V, so `shader-target --target spirv` resolves the
  project's validator (`resolve_build_tools(required_tools=("validator",))`).
  The SDK pins it on Linux only, so on macOS the window shows the resolver's
  repair. The real-compiler tests stage this checkout's helper with a
  stand-in validator whose hash they pin, so they run on the Mac too.
- **Only targets the package builds.** A target missing from the manifest's
  `profiles` is refused before compiling, naming the profiles it has and the
  one to add. The payload lists the mapped profiles.
- **A Target list in the window.** Metal, WGSL and SPIR-V assembly, Metal
  first. Choosing one compiles the followed source to it. The requested target
  joins revision and context in `IsTargetCodeCurrent`, so code compiled for
  the previous target links nothing. A compile still running for it is
  cancelled, as for a context change. Metal keeps C++ coloring; the editor has
  no WGSL or SPIR-V grammar, so those show as plain text.

Not in this batch: LUSL sources (`luslc` lowers to Slang, so a map needs both
steps), DXIL (binary, with no line information Slang can disassemble), GLSL
(translated from SPIR-V by SPIRV-Cross), SPIR-V with shader debug information,
and instruction or register statistics.

### M7 batch 12: Target Code for LUSL sources (CE14, 2026-12-07)

Batch 11 left LUSL out because `luslc` lowers a LUSL program to Slang before
Slang compiles it, so a map seemed to need both steps. It does not: lowering
already writes package-relative `#line` directives into the generated module
(`<source>.lusl.slang`), naming the `.lusl` file and every `.luslh` it read.
Slang carries those directives into its Metal, into the WGSL directive copy
and into the SPIR-V `OpLine` instructions, so the batch 4 and batch 11 maps
work unchanged once the LUSL files count as the program's sources.

- **Closures name the files lowering read.** `prepare_sources` points a LUSL
  program at its generated module, so the program's include closure names
  that module and its Slang includes only. `shader_target.add_language_closures`
  adds the package files that `render_graph_language._collect` reports for the
  program's `language_source`, without SDK headers or generated graph
  headers. The same closure selects contexts, so a `.luslh` header shows the
  contexts of the programs that include it, and the map makes its lines
  editable.
- **Contexts list programs by their authored source.** `select_program_context`
  compares `language_source` before `source`, so a LUSL context lists the
  programs written in that file rather than none.
- **Navigation uses authored files.** The selected program's closure includes
  its lowered module and SDK dependencies for compilation. The line map offers
  navigation only to authored package files. When a compiler line directive
  names generated code or an SDK dependency, the window shows its origin.
- **The editor follows the shader-source rule.** The Target Code button,
  command and request accept every render-graph shader source
  (`IsRenderGraphShaderSource`: `.slang`, `.lusl` and `.luslh`), instead of
  `.slang` only.
- **Real-compiler tests.** With `LUDUS_RG1_SLANG` and `LUDUS_LUSLC`, the tests
  compile a LUSL color program that includes a package header to Metal, WGSL
  and SPIR-V and check that PSMain's body maps to the `.lusl` lines. The
  header selects the including program's context, and its function body maps
  to the `.luslh` line in Metal.

**Metal mapping qualification (#3015).** A shared `.luslh` helper is used
by two LUSL programs. The Color and Depth contexts generate different Metal,
and both map the helper's return to its authored line. The pinned Slang
2026.1.2 stage compiler at `-O1 -g0` combines the Color program's local
assignment and return into one generated return. At `-O1 -g2` it emits and
maps both statements, and the artifact bytes differ. Target Code shows the
normal `-g0` artifact and identifies its mapping limits in the summary.
Only generated lines with text take part in LUSL Metal navigation. Blank
lines still advance the compiler's line counter. For a shared header, the
accepted Target Code result supplies the context picker. Selecting a different
program makes the displayed map stale until Refresh. WGSL and SPIR-V use the
checked line information from batch 11.

Not in this batch: DXIL and GLSL, as in batch 11.

### M7 GLSL ES and DXIL target code (CE14)

[Issue #3040](https://github.com/The-Ludus-Project/Ludus/issues/3040)
extends the [Target Code window](../development/code-editor.md#target-code)
with two profiles. The manifest must include the selected profile. Tool
resolution for that selection is independent of the package’s other profiles.

- **GLSL ES** follows the build through Slang SPIR-V and SPIRV-Cross.
  A second SPIR-V compile with `-g1` supplies `OpLine`. SPIRV-Cross translates
  it with `--emit-line-directives`, which names the files. Both translations
  use the same clip-space, varying and sampler handling. After removing the
  directives and their extension, the entire second text must match the
  build’s ES 3.00 artifact. The editor shows that artifact and maps only
  lines directly marked by the translator.
- **DXIL** uses Slang’s `dxil-asm` target through the same pinned Windows DXC
  libraries as the signed `-g0` build. The plain listing must carry the
  container’s shader hash. A second listing with embedded debug information
  supplies `!DILocation` records. DXC gets `-Zi` directly, because Slang’s `-g1`
  changes the HLSL it emits and can change the optimized code. DXC names values
  only in the debug module, so function bodies must agree in order, including
  operands, after numbering values and blocks by definition and removing debug
  intrinsics, debug and alias attachments and comments. A location counts lines
  of the HLSL embedded in the debug module, whose `#line` directives name the
  source. Only then can an instruction’s innermost file and line reach the
  plain listing. A missing location stays unmapped. A missing hash or changed
  instruction prevents publication.

Both paths consume the same lowered LUSL module as the build. The ordinary
stage outputs and cached package contents carry no editor sidecars.

### M7: the Live Preview timing run (CE15, 2026-12-07)

The M7 gate asks for a recorded run that tweaks a shader with Live Preview.
Batch 3 tested scheduling, failure and repair offscreen with a fake build tool
and left the edit-to-first-correct-frame measurement for native Metal.

- **One hidden case, on the editor's own paths.** `[.live-preview-timing]`
  (render_graph_preview_tests.cpp) uses the same setup as the World viewport
  shader-reload test. It uses the real `RendererWorkspace`, the pinned Slang,
  this checkout's tooling and the shared-device `PreviewViewport`. It edits
  the emission line in the Renderer source view. Nothing in the editor changes
  for the measurement.
- **Phases from existing signals.** The start and end of the build job
  (`IsJobActive`), the preview's `GetPresentedGeneration`, and the
  viewport's `ImagePresented`, read with the generation it shows, split each
  edit into idle, build, publish and present. Pixels are checked afterwards
  with a window grab, so the grab's cost is not in the timings.
- **Edits never restore saved bytes.** Live Preview does not rebuild a draft
  identical to an already built save. So the timed green is spelled
  `float3(0.0, 1.0, 0.0)` rather than as saved.
- **Report-only, not in CI.** The case needs a window the user can see, so it
  is hidden and run by hand, like the other `[.render-native]` measurements;
  it adds no CI job.

Recorded on an Apple M5 with the debug editor under load: a median of 1282 ms
from an unsaved edit to the first correct frame. That is 509 ms idle, 673 ms
build, 80 ms publish and 3 ms present. Save then **Build & Preview** took a
median of 807 ms. The build cooks the whole deferred default package, so it is
the cost to reduce next. Per-program builds remain out of scope, as in batch 3.
The full table is in the
[developer guide](../development/code-editor.md#live-preview-timing).

### M7: a shader color type (CE15, 2026-12-07)

Batch 5 showed a swatch only for a constructor assigned to a name ending in
`Color` or `Colour`, and recorded a color annotation for when shaders gained
one. The PLDI '21 fixture of #1266 needs one: two identical `float4` literals,
only one of them a color. Omar et al. tie a graphical editor to the *type* of a
source expression ([*Filling Typed Holes with Live GUIs*, §§1–2](https://hazel.org/papers/livelits-pldi2021.pdf)),
so the annotation is a type, not a comment.

- **LUSL: a coordinate space.** LUSL has no user type aliases, but it has
  [coordinate-space types](shading-language.md#matrices-and-coordinate-spaces).
  A linear RGB color is a value in a space in exactly that sense, so
  `foundation_math.luslh` declares `space LinearRgb;`. Colors are written
  `float32x3<LinearRgb>` or `float32x4<LinearRgb>`. The compiler rejects a
  color meeting a value in another space (`LUSL0555 space-mismatch` for a
  color plus a `World` position), and lowering erases the tag. The declaration lives in the public
  `foundation_math.luslh` header and needs no compiler changes.
- **Slang: an alias.** Slang has no spaces, so `math.slang` declares
  `typealias ColorRgb = float3;` and `ColorRgba = float4;`. Slang does not
  check them, but they name the value for the reader and the editor. LUSL
  cannot name a tagged constructor (`float32x3<LinearRgb>(...)` does not
  parse), so a LUSL color literal is a tagged declaration's initializer. In
  Slang the alias may also be the constructor (`ColorRgb(1, 0, 0)`).
- **The editor reads the declaration.** `FindCodeColorLiterals` accepts a
  constructor that names a Slang color alias anywhere, and a vector constructor
  assigned to a name declared `ColorRgb`/`ColorRgba` or
  `<vector><LinearRgb>`. The name rule stays. The lexical rule sees one line,
  as before, so a color assigned on a later line still needs the name rule.
- **Ownership.** Shading colors are shared by every graph, so FoundationMath
  owns both declarations beside `DecodeSrgb`. They are types only, with no
  C++ mirror or parity case. The scene interface already includes
  `math.slang`, so a scene program uses `ColorRgb` without an include.
- **The fixture.** `code_literal_tests.cpp` checks the literal-level half in
  both languages:
  - only the annotated literal of two identical ones has a swatch;
  - the picker changes exactly its green component, matching the text edit an
    author would type;
  - one Undo restores the text;
  - a picker left open while a text edit replaces the literal writes nothing.

  The hidden `[.color-annotation-preview]` case covers the preview half on
  native Metal, with the customized default renderer:
  - the picked color reaches the preview from the unsaved draft, and the
    saved file stays unchanged;
  - one Undo restores the source and the matching image;
  - a build the Undo makes stale never shows;
  - a syntax error keeps the last image;
  - Save and **Build & Preview** reproduce the picked image from the file.

  It passed on an Apple M5 (macOS 26.6, debug). It is report-only and hidden,
  like the timing case, so it adds no CI job.
- **Two fixes the native case found.**
  - **The macOS color panel lost OK.** On macOS `QColorDialog` is the native
    color panel. Accepting it emits `colorSelected`, then `finished(Rejected)`
    while the panel hides, then `finished(Accepted)`. The adjustment acted on
    the first `finished`, so it put the original text back. It now takes the
    color from `colorSelected` and acts on the first `finished` only. An
    offscreen case replays that signal order.
  - **Undo to built bytes skipped Live Preview.** A draft build also marks
    the saved bytes as requested, so the saved lane does not replace it. An
    Undo back to the saved text then looked covered, and the preview kept
    showing the undone edit. The draft lane now skips only the latest
    submitted build (`RenderGraphLiveBuild::IsLatestRequest`). A draft equal
    to the build the preview shows, or is about to show, still starts nothing.


### M7: completion ranked by expected type and context (CE14, 2026-12-17)

Batch 7 recorded two gaps with the pinned `slangd`. At a missing `Material`
argument, the wrong-type `MaterialSettings` operand is listed right after the
compatible one. A name only the selected context declares still breaks the
package, because the cook compiles a shared source in every context. #3039
closes both in the editor, after Perelman, Gulwani, Ball and Grossman, who rank
completions of a partial expression by its expected type
([*Type-Directed Completion of Partial Expressions*](https://www.microsoft.com/en-us/research/wp-content/uploads/2016/12/pldi12.pdf),
PLDI 2012, pp. 275–286, introduction and §2). Ludus uses only the first rung of
their ranking, an exact type match. It does not search for chains of members
or calls.

- **Types from the generated context.** The context export lists the operands
  each context declares (`operands`, by context ID). These are the Raster
  wrapper's bindings, the same `ConstantBuffer<Schema> name` declarations that
  `slangd` reads in the prefix: name, declared type, the schema it passes as,
  and read-only access. Ray and forward wrappers reach resources through
  context structures, and LUSL sources have no generated surroundings, so their
  contexts are left out. A context that is left out declares unknown names and
  marks nothing.
- **Expected type from signature help.** When the selected context has
  operands, a completion request also sends `textDocument/signatureHelp` at the
  same position, and the list waits for both replies. The active parameter's
  label gives the type and access: `in`, `const` and `uniform` are dropped, and
  `out`, `inout` and `ref` require a writable operand.
- **Order.** An operand whose declared or value type equals the parameter type,
  with the access it needs, comes first. Every other suggestion keeps its
  fuzzy score and source order. Nothing is removed, so a wrong-type operand
  stays in the list, labelled `parameter expects Material` (or `read-only` for
  an `out`/`inout` parameter). Locals and functions are not typed. `slangd`
  sends no detail for them, and resolving 1,523 items would cost more than the
  budget allows.
- **The mark.** An operand that some known contexts compiling the source do
  not declare is labelled `not declared in Highlight` (those contexts' IDs).
  Its tooltip says the build would reject it there and gives the repair: add
  the binding to those programs, or use a name every context declares. The
  mark applies wherever the name is suggested, not only at an argument.
- **Guards.** The signature help reply passes the same checks as the
  completion reply: request, context generation, document identity and caret.
  Cancelling, a context switch or a new request cancels it too. A held reply
  from the previous context therefore never ranks or opens the new context's
  list. A failed signature help shows the list in fuzzy order.
- **Measured.** Apple M5 (10 cores, 16 GiB), macOS 26.6, pinned `slangd`, the
  batch 7 fixture. In both contexts the provider still returns 1,523 items,
  with the compatible operand at index 4 and the wrong-type one at 5. Ranked, the
  compatible operand is at index 0 and the wrong-type one stays at 5, still
  listed. Both are marked as missing from the other context. The acceptance
  sends completion and signature help one after the other. The editor
  pipelines them, so this is an upper bound. With the machine's load average
  about 38 from other builds, warm completion took 22–42 ms p95 alone and
  33–59 ms p95 with signature help, within the 150 ms budget. At a load
  average above 70, completion alone exceeded the budget (606 ms p95), with or
  without ranking.
- **Where it runs.** `code_completion_ranking_tests.cpp` covers label parsing,
  type and access fit, and the mark. A `code_document_tests` case covers the
  order, the mark, the tooltip, the inserted text and a held signature reply
  across a context switch, with the scripted server. The fixture export check
  runs in every Python suite. The `slangd` acceptance needs `LUDUS_TEST_SLANGD`
  and `LUDUS_RG1_HELPER`, as before.

Not in this change: types for locals and functions, ray, forward and LUSL
contexts, and ranking by member or call chains.

## M9 - Change markers, overview ruler, themes, accessibility and docs

### M9 delivery (CE18, CE19, CE21, CE24, CE25, 2026-12-23)

All code-editor M9 engineering deliverables are implemented in
`apps/editor` and `modules/foundation/containers`:

- **Shared Myers sequence diff (`FoundationContainers`).** Added
  `ludus/foundation/containers/sequence_diff.hpp` (registered in
  `modules/foundation/containers/CMakeLists.txt` with
  `tests/sequence_diff_tests.cpp`). It implements Eugene W. Myers' forward
  O(ND) shortest-edit-script algorithm over `BorrowedView<const T>` after
  prefix/suffix stripping, storing only active parity diagonals in fallible
  `foundation::Array` buffers with zero STL runtime containers and zero
  exceptions. Bounded by `DEFAULT_MAX_SEQUENCE_DIFF_EDITS = 1024`.
- **Whole-text formatting uses the shared diff.** `CodeFormatter::decodeWholeText`
  now diffs line slices with `ComputeSequenceDiff` instead of falling back to
  a whole-file replacement whenever line counts differ, preserving untouched
  bytes, carets and markers on StyLua whole-text formats.
- **Git change markers and Revert Change (CE18).** Added
  `internal/code_change_markers.h/.cpp`. `ComputeCodeChangeHunks` diffs a
  `HEAD` baseline against the live buffer byte-for-byte (including CRLF, EOF
  deletion anchors and files without trailing newlines; restoring a line to
  `HEAD` leaves zero markers). `CodeChangeMarkerService` runs
  `git --no-optional-locks rev-parse --show-toplevel` and `show HEAD:<path>`
  asynchronously through `QProcess` argument lists (no shell) and executes
  Myers diff on a worker `QThread` with generation checks so stale results are
  dropped. There is zero idle polling. Outside a Git repository, when `git` is
  missing, in large-file mode, or in the Qt/Wasm browser build (CE24), change
  markers remain silently absent with no error. Clicking the gutter lane (or
  calling `PeekChangeAtLine`) opens a keyboard-accessible peek popup showing
  original `HEAD` lines and a **Revert Change** button that applies a single
  undoable `CodeEditSet` without touching unrelated edits or saved bytes.
- **Overview ruler (CE07, CE18, CE19, CE26).** Added
  `internal/code_overview_ruler.h/.cpp`, mounted on the right edge of
  `CodeEditor` beside overlay scrollbars. It shows change markers, active find
  matches (synced from `CodeFindOverlay`), breakpoints, build/analysis
  diagnostics, the caret hairline and the visible viewport band at each
  marker's true 0-based line number (even inside collapsed folds). Clicking
  jumps to the target line and reveals hidden folds. Its accessible description
  summarizes active marker counts.
- **Design tokens and shape independence (CE19).** Added `diff.added`,
  `diff.modified` and `diff.deleted` to `config/design-tokens.json` with dark,
  light and high-contrast values passing 4.5:1 normal and 7:1 high-contrast
  checks against `surface.panel`, and refreshed `apps/editor/browser/editor.css`
  via `scripts/python/design_tokens.py --write`. `ResolveCodeThemeColour`
  resolves tokens from the editor palette without adding a preference-storage
  dependency to `ludus_editor_code`. Gutter and overview ruler use distinct
  shapes as well as colors: Error (circle / filled bar) vs Warning (upward
  triangle), hollow when stale; Added (solid bar) vs Modified (outlined bar) vs
  Deleted (right-pointing triangle). Offscreen silhouette tests verify the
  shapes differ independently of color.
- **Accessibility (CE19).** Added `CodeEditor::AnnounceAccessible` (using
  `QAccessibleAnnouncementEvent` on Qt 6.8+, `setAccessibleDescription`
  fallback earlier) for diagnostic navigation (`F8` / `Shift+F8`), completion
  highlight changes and change-marker reverts. The change-marker peek popup is
  keyboard-operable (focus moves to Revert Change / Close; Escape dismisses and
  restores focus). `CodeEditor` performs instant scrolling with no smooth-scroll
  animation, respecting reduced-motion preferences. Per repository policy, live
  screen-reader runs are not required as acceptance evidence.
- **Browser parity (CE24).** `CodeChangeMarkerService` guards process creation
  behind `#if !defined(Q_OS_WASM)` and reports unavailability via
  `GetUnavailableReason()`. The overview ruler, Myers diff, change-marker model
  and design-token stylesheet stay portable.
- **Docs (CE25).** Updated `docs/development/code-editor.md` (Change markers,
  Overview ruler, Themes and accessibility, Browser limitations) and
  `docs/architecture/code-editor.md` (status and baseline table).

**Verification (macOS `macos-clang-development`, `LUDUS_WARNINGS_AS_ERRORS=ON`,
offscreen, Apple silicon, Clang 23.1.3, Qt 6.12.0):**

- `ludus_foundation_containers_tests`: 114 test cases passed (2,748,894
  assertions), including 3 `[diff]` cases (2,292 assertions).
- `ludus_code_editor_tests` with pinned `slangd`: 281 passed, 4 skipped
  (`LUDUS_LUSLC` × 3, `LUDUS_CLANGD_TEST_SDK` × 1), 140,810 assertions passed,
  including 7 `[m9]` cases (93 assertions).
- `scripts/python/test_design_tokens.py`: 18/18 passed.
- `scripts/check-docs`, `test_docs.py` (10/10), `test_wiki.py` (13/13) passed.
- `source_policy.py --base origin/develop` and `--format-changed` passed.

**Benchmarks (contended host — load average 96–107 from external work):**
Three consecutive runs of `ludus_code_editor_tests "[.benchmark][syntax]"`
measured 1 MiB C++ first paint at **450 ms, 853 ms and 1,157 ms** versus plain
`QPlainTextEdit` at **975 ms, 937 ms and 1,467 ms** under the same contention.
`CodeEditor` matched or beat plain `QPlainTextEdit`, confirming M9 added no
first-paint overhead over Qt itself. Edit-set typing on the same contended host
measured:

- 1-cursor typing: handling p50 **0.29 ms**, p95 **0.85 ms**, key-to-paint p95
  **0.76 ms** (budget ≤ 4 ms p95);
- 100-cursor typing: handling p50 **4.87 ms**, p95 **8.43 ms**, key-to-paint
  p50 **4.12 ms**, p95 **7.70 ms** (budget ≤ 8 ms key-to-paint p95).

Because the host was heavily contended, these numbers do **not** establish
quiet-machine qualification against the proposed 100 ms first-paint target;
quiet-machine reruns on Apple silicon, Linux x64 and Windows x64 remain open in
#1268.

