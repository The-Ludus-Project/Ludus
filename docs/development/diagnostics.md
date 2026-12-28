# Native diagnostics and assertion policies

Use this guide for diagnostic-helper launches and build-policy validation.
The [assertion architecture](../architecture/assertions.md) owns the detailed
error and lifetime contracts; [debugging](debugging.md) covers RAD sessions.

## Build flavor and assertion policy

Every preset now supplies an explicit `LUDUS_BUILD_FLAVOR`. Debug uses CMake
Debug; Development and Profile both use RelWithDebInfo; Release uses Release
(or MinSizeRel for a manual build). Direct CMake invocations must supply the
matching flavor. Profile is its own engine flavor even though its optimization
configuration matches Development. Assertion policy never follows `NDEBUG`.

Debug/Development enable `LUDUS_ASSERT` and Check inspection breaks. Profile and
Release compile Assert away and disable Check breaks. Require/Check/Fatal stay
active everywhere. `REQUIRE`/`FATAL` always terminate, including after a debugger
continuation; `CHECK` returns its boolean. Enabled `ASSERT`/`ASSERT_F` is now
**resumable through explicit developer action** in non-CI runs — a debugger
Continue (Debug or Development) or, with no debugger in a non-CI Debug build, the
external helper's Continue-once dialog — otherwise it terminates. This is gated
by the generated `LUDUS_ASSERT_DIALOGS_AVAILABLE` (1 only for non-CI Debug) plus
a runtime CI veto; the assertion-policy version is 2. See
[interactive assertion contract](../architecture/assertions.md#51-interactive-development-resumable-assert) and
[ADR 0006](../decisions/0006-resumable-development-assertions.md).

The installed `assert_config.hpp` and SDK manifest carry the built variant's
policy. A Release consumer of a Development SDK uses Development's assertion
policy. Do not override the generated macros or mix headers/libraries from
different variants. Use separate prefixes. Installation refuses an incompatible
or legacy unversioned Ludus prefix before overwriting files; move an old generated
`out/install/<preset>` aside, then rerun `scripts/install-sdk`. Multi-config SDK
generation is explicitly unsupported until per-configuration packages exist.

### Diagnostic helper and report delivery

The external diagnostic helper is a Python development tool,
`tools/diagnostics/ludus_diagnostic_helper.py` (installed to the SDK `bin`
directory as `ludus_diagnostic_helper`). It launches an engine binary with the
diagnostic channels wired up so assertion/`FATAL`/`CHECK` reports are captured
independently of normal Logging. Run an engine binary under it with:

```bash
# Convenience launcher (resolves the installed or source-tree helper):
scripts/run out/build/linux-clang-debug/apps/smoke/ludus_smoke
# Or invoke the helper directly:
python3 tools/diagnostics/ludus_diagnostic_helper.py -- <engine-binary> [args...]
# or, from an installed SDK:
ludus_diagnostic_helper -- <engine-binary> [args...]
```

A binary launched **directly** (without the helper) also works: it configures
diagnostics at startup and runs report-only when no helper/channel is present.
When launched under the helper in a local, non-CI **Debug** build with a usable
terminal or live display, a
failed `ASSERT` presents a **Continue once / Terminate** prompt; *Continue once*
resumes past that assertion (the invariant is now known-broken), a second failure
is reported again, and *Terminate* exits. CI and headless runs stay report-only
and never wait for input.

The engine calls `ludus::diagnostics::InitializeDiagnosticSession()` (from
`ludus/diagnostics/session.hpp`, in the `Ludus::DiagnosticsIntegration` target,
which depends on FoundationBase but is not part of it) once at the top of `main`,
before workers or the logger. It reads these descriptors/policy from the
environment:

- `LUDUS_DIAGNOSTIC_REPORT_FD` — connected `AF_UNIX`/`SOCK_DGRAM` report socket.
- `LUDUS_DIAGNOSTIC_CONTROL_FD` — connected `AF_UNIX` control socket:
  `SOCK_SEQPACKET` on Linux, framed `SOCK_STREAM` on macOS (the same versioned
  Hello/HelloAck handshake and little-endian wire encoding).
- `LUDUS_DIAGNOSTIC_INTERACTIVE=0` — force report-only (local headless Debug).

The helper sets the first two for its child; a directly launched binary with no
helper simply runs report-only with no transport. Interactive presentation is
eligible only in a local, non-CI Debug build with a live terminal/display; CI is
auto-detected and forced report-only, and CI workflows additionally set
`LUDUS_DIAGNOSTIC_INTERACTIVE=0` explicitly. This layer changes no assertion's
fatal action.

### macOS native tooling

Use the same launcher with `out/build/macos-clang-debug/apps/smoke/ludus_smoke`.
The external Python helper captures report datagrams before logger initialization
and after shutdown. A local Debug launch in a usable terminal can ask for an
explicit Continue once or Terminate answer through `/dev/tty`; press `c` or type
`continue` to resume that one assertion. Blank input, unknown input, EOF and
helper errors terminate. Cocoa assertion dialogs are deferred, so a graphical
session alone does not make a macOS launch interactive. Development, CI,
headless launches and `scripts/run --report-only <binary>` capture reports without
prompting. Debugger continuation still follows the assertion policy above.

Darwin does not provide Unix sequenced-packet sockets. The private transport
reads a complete bounded header and payload across stream fragmentation; one
monotonic two-second deadline covers the startup acknowledgement. A decision
wait has no human-response timeout and never auto-continues. Closed/truncated
channels, malformed frames, oversized payloads and stale incident IDs resolve
to Terminate. Native sockets suppress SIGPIPE without replacing the process's
signal handler. The [assertion architecture](../architecture/assertions.md#52-startup-and-report-delivery-external-diagnostic-helper)
owns the wire and descriptor lifetime contracts.

Run local native helper regressions with:

```bash
./scripts/build macos-clang-debug
out/host-tools/venv/bin/ctest --preset macos-clang-debug --label-regex diagnostic-startup --output-on-failure
```

Startup tests run in every test-enabled native flavor. Explicit decision and
real-helper terminal tests require a Debug build with dialogs available; their
controlled child environments clear CI markers and use a PTY instead of user
input. macOS CI separately builds those test children with `LUDUS_CI_BUILD=OFF`
to exercise the capability and verifies the runtime CI veto as a regression.
Production CI remains noninteractive. Linux-only allocator interposition and
fake debugger/death harnesses remain guarded. Native assertion dialogs remain
future work; the macOS Editor has the separate crash-capture path below.

References: Apple's [socket(2), DESCRIPTION](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/socket.2.html)
explains stream/packet semantics; [XNU `bsd/sys/socket.h`, SO_NOSIGPIPE](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/sys/socket.h)
describes per-socket broken-peer signal suppression. Thanks to Apple for these
OS contracts; the bounded framing adapts the existing Ludus codec.

To run Release policy tests without changing the production preset:

```bash
out/host-tools/venv/bin/cmake --preset linux-clang-release -B out/build/linux-clang-release-assert-tests -DLUDUS_BUILD_TESTS=ON -DLUDUS_WARNINGS_AS_ERRORS=ON
out/host-tools/venv/bin/cmake --build out/build/linux-clang-release-assert-tests
out/host-tools/venv/bin/ctest --test-dir out/build/linux-clang-release-assert-tests --output-on-failure
```

### macOS Editor crash reporting

See the [crash and incident reporting roadmap](../architecture/engineering-quality.md#crash-and-incident-reporting-roadmap)
for Sentry rollout and planned coverage.

Native macOS editor builds enable `LUDUS_EDITOR_CRASH_CAPTURE` by default. The
editor registers with an external Crashpad handler **before QApplication starts**,
so direct executable, Finder, IDE and `scripts/editor` launches share capture.
Labmates do not need a special launcher, environment variables or Sentry accounts.
The handler, Crashpad's handler with the Ludus diagnostics postprocessor, is built and
copied to `ludus_editor.app/Contents/MacOS/ludus_crash_handler`; nothing downloads at launch.
Missing-handler or database failures produce a visible startup warning without
preventing editor use.

Only Crashpad is compiled from the checksummed source distribution pinned in
`config/editor_crash_reporting.json`. No Sentry SDK enters the editor, engine or
installed SDK. Healthy startup registers a Mach exception port; the external
handler saves the minidump and handles optional HTTPS submission. Ludus never
calls normal logging, a symbolizer, UI or network code on the failing thread.
Linux and browser editors do not build this adapter.

#### Choose a Sentry destination

New native macOS Editor build directories default to the private Ludus team's
Sentry project. Uploads are off until the user opts in. A fresh user sees the
choice on first launch and can change it under **Help > Crash Reporting**.
Submitting users do not need Sentry accounts.

An existing CMake build directory keeps its cached destination. To use the
Ludus team default there, reconfigure with `-DLUDUS_EDITOR_SENTRY_DSN=team` and
rebuild the Editor. An explicit destination saved in **Help > Crash Reporting**
takes precedence over the build default.

Maintainers building a different distribution can select their own Native/C++
project with the public ingestion DSN from its settings. Keep authorization
tokens in the symbol-upload tooling.

After normal Editor setup, configure and build the distribution with its DSN.

```sh
out/host-tools/venv/bin/cmake --preset macos-clang-development \
  -DLUDUS_BUILD_EDITOR=ON \
  -DLUDUS_EDITOR_SENTRY_DSN=https://publickey@ingest.example.com/123
out/host-tools/venv/bin/cmake --build --preset macos-clang-development --target ludus_editor
```

Replace the example DSN. Pass `-DLUDUS_EDITOR_SENTRY_DSN=` to build with local
capture and no default destination.
**Help > Crash Reporting** can also configure a local installation without
rebuilding, show pending/uploaded counts and open local reports/logs. Production
accepts HTTPS DSNs with no password, query or fragment. A destination change
pauses uploads immediately and takes effect after restart. Choose **Restart Now**
to reopen the Editor after its normal save and close checks, or choose **Later**
to keep working and apply the destination at the next launch. Restart all open
Editor instances after changing destinations or defaults. Destinations use
separate databases: old reports are never silently sent to a new project.
Previously unconfigured reports stay in the `unconfigured` folder and are not
automatically migrated.

On first launch with a destination that has no prior approval, choose **Send
Crash Reports** or **Keep Reports on This Mac**. Keeping reports local is the
default. Closing the prompt also leaves uploads off. Choosing **Send Crash
Reports** enables pending and future uploads immediately, including minidumps
from fatal assertions that crash the Editor.

In **Help > Crash Reporting**, editing the destination clears the automatic
upload checkbox so the user can make a new choice. Turning uploads off pauses
submission without deleting pending reports. An already in-flight request may
finish.

#### Separate qualification crashes in Sentry

For a deliberate macOS Editor crash test, start a fresh process with
`LUDUS_EDITOR_CRASH_QUALIFICATION=1` on that command only. For example, from the
directory containing the distributed app, run

```bash
LUDUS_EDITOR_CRASH_QUALIFICATION=1 "./Ludus Editor.app/Contents/MacOS/ludus_editor"
```

The marker covers the whole process, including startup and the consent prompt.
It does not trigger a crash or authorize submission. Use it only on launches
you intend to crash. Omit it on ordinary launches and upload retries. The
[World demo](../examples/world-demo.md#standalone-macos-package) marks the
`--qualify-world-crash` launch automatically, even when the report stays local
until a later launch.

In Sentry, select the **lab** environment for ordinary crashes. Select
**qualification** or search for `crash_kind:qualification` to inspect tests.
All environments still shows both. The test fingerprint adds
`ludus-qualification` to [Sentry’s default grouping](https://docs.sentry.io/concepts/data-management/event-grouping/fingerprint-rules/),
so the same stack in ordinary use gets a separate issue. Both the Crashpad
annotation and the diagnostics attachment carry the classification. Previously
captured reports keep their original identity.

#### Evidence, privacy and storage

Reports live under
`~/Library/Application Support/Ludus/Editor/CrashReports/<destination-hash>/`;
unconfigured builds use `unconfigured` instead. Crashpad's default pruning keeps
approximately 128 MiB of report payloads or one year of reports, deleting older
reports periodically. A new capture may temporarily exceed the limit until
pruning. Reports contain thread stacks/registers, loaded modules, selected process
memory and OS information. Sentry metadata includes revision, configure-time
modified-source status, build flavor and CPU architecture. Mach-O UUIDs identify
the actual binaries; matching commits alone do not establish matching builds.

Process memory can expose paths or research data. Project documents, screenshots
and session logs are **not** attached. Each report carries a bounded
[crash diagnostics manifest](#crash-diagnostics-manifest) with the assertion
context and recent log breadcrumbs, after the allowlist and redaction below. Keep the Sentry project private, select
appropriate service retention/access controls, and keep dumps out of public
GitHub issues. Local logs are retained separately in `logs/`: 4 MiB segments,
32 MiB inactive-session budget and 14-day age cap. Active sessions can exceed
inactive retention budgets.

Paused/offline reports persist. The handler retries transient failures with
bounded backoff and scans pending reports on subsequent launches. Permanent
rejections or exhausted retries can leave retained, unsubmitted reports: capture
does not establish server ingestion. Uploaded counts reflect acknowledgements.
The upstream hourly limiter is disabled because it permanently skips additional
reports; service quotas govern admission. No paid overage or account upgrade is
configured by the editor.

#### Crash diagnostics manifest

A report adds the committed fatal-assertion context and recent log breadcrumbs to
the minidump when they are available. The failing process does no extra work at
the fault. At healthy startup the Editor publishes a small locator annotation:
the addresses of FoundationBase's
[fatal packet](../architecture/assertions.md#13-crash-packets-stack-traces-and-termination)
(`ludus/foundation/base/fatal_packet.hpp`) and FoundationLogging's breadcrumb ring
(`ludus/foundation/logging/breadcrumb_storage.hpp`), its build identity and a
clock anchor. After a crash, `ludus_crash_handler` suspends the process and reads
both regions from that frozen snapshot. It checks their layout versions and ready
flags, applies the rules below, and writes two attachments:

| Attachment | Purpose |
| --- | --- |
| `ludus-crash-diagnostics.json` | Versioned manifest. [Editor problem reports](#report-a-problem-from-the-editor) reuse its build section. |
| `__sentry-event` | The same fields as a MessagePack event. Sentry merges it into the minidump event as tags, `ludus_assertion` and `ludus_diagnostics` contexts, and breadcrumbs. Once this attachment exists, Sentry ignores the Editor's `sentry` Crashpad annotation. The handler therefore copies that annotation's `release`, `environment` and string `tags` into the event. |

Crashpad stores the attachments with the report. It uploads them, compressed, only
under the same consent and destination as the minidump. If the handler cannot read
the evidence or write a file, it removes the attachment and leaves the minidump
unchanged. A child process that publishes no locator gets a manifest that marks
every section `unavailable`. The attachments are written to `<database>/diagnostics`.
Both the Editor at startup and the handler before each write require it to be a
real directory, not a symlink, owned by the current user and closed to others.
Otherwise, the report carries no attachments.

The `apps/editor` `crash_diagnostics` module owns the contract. Manifest version
1 contains only these sections:

| Section | Fields | States and reasons |
| --- | --- | --- |
| `build` | `component`, `revision`, `flavor`, `source_modified` | `available` from the locator. `partial` uses the assertion report's revision and flavor. `unavailable` otherwise. |
| `assertion` | `kind`, `thread`, `file`, `line`, `expression`, `function`, `message`, `truncated`, `redactions` | `available` when the complete region is committed. `partial` (`interrupted`) keeps only the minimal site. `unavailable` reasons: `no-assertion` (a native fault outside the assertion path), `uncaptured`, `layout-mismatch` and `unreadable`. |
| `breadcrumbs` | `retained`, `omitted_by_limit`, `omitted_by_size`, `interrupted`, `omitted_text`, `items` | `partial` with `count-limit`, `size-limit` or `interrupted`. `empty` and `unavailable` are also used. Interrupted slot writes are counted and never read. |
| `attribution` | `operation`, `attempt`, `phases`, `other_attempts`, `missing` | See operation breadcrumbs below. |

Each breadcrumb item has `sequence`, `unix_ms`, `level`, `category` and `text`,
plus `operation`, `attempt` and `phase` for an operation record. `text` is `omitted`
when the record contained free text and `none` when it did not.

Limits: 16 KiB per serialized attachment, the newest 32 breadcrumbs, 512 bytes of
assertion message and 256 bytes for each of file, function and expression. When
an attachment would exceed its size, the oldest breadcrumbs are dropped first and
counted. Truncated assertion fields are listed in `truncated`. The ring holds 256
records of at most 200 bytes. The Editor copies Info and higher severities into it
(`LogConfig::BreadcrumbLevel`); other applications keep the Warning default.

Redaction and allowlist rules:

- Breadcrumb free text is never included. A record keeps only its level, its
  category (unknown categories become `other`) and time. An operation record also
  keeps its allowlisted operation, attempt and phase. Fragments that are harmless
  alone cannot then combine into a project name or workspace path.
- The assertion message is the only free text. Quoted spans become `'<redacted>'`,
  and paths, URLs and e-mail addresses become `<path>`, `<url>` and `<email>`. A
  leading `key=` is kept. Invalid UTF-8 becomes U+FFFD. Do not format project
  content into assertion messages: unquoted words cannot be recognized as private.
- An absolute source file keeps only its file name. Build identity fields with
  characters other than letters, digits and `._+-` become `<invalid>`.
- Full logs, project files and screenshots are never read.

Operation breadcrumbs connect a crash to the attempt that caused it. `ToolProcess`
logs `operation=<id> attempt=<job> phase=<started|progress|finished|failed|cancelled>`
in the `Editor.Operation` category for each tool job. An assertion message can
name the same `operation=<id> attempt=<n>` tokens. Attribution then matches
structured fields, never timing or status text, so two overlapping attempts
remain distinguishable. `available` means retained breadcrumbs of the asserted
attempt exist. `partial` adds `attempt-start` to `missing` when the limit removed
that attempt's `started` record, so a maintainer can see that the reproduction
starting point is unavailable. `unavailable` lists `assertion`,
`assertion-attempt` or `attempt-breadcrumbs`.

`ludus_editor_crash_diagnostics_tests` checks these rules on synthetic frozen
bytes. Each case inspects the final manifest as a recipient would:

- A combined-records case splits a private project label and workspace path across
  two breadcrumbs and the assertion message. The manifest omits every fragment.
  It keeps the operation, failure site and build identity, and an ordinary crash
  control keeps its breadcrumbs.
- An overlapping-attempts case interleaves `build` attempts 7 and 8 with identical
  status text and asserts in attempt 8. The manifest attributes it to attempt 8
  and lists 7 under `other_attempts`. In its truncated control the limit removes
  every attempt-8 record. The manifest then reports `attempt-breadcrumbs` missing
  and keeps the assertion.
- A triage case gives a maintainer the subsystem from `file` and the phase to
  reproduce from `phases`. In its capped variant only the `started` phase is lost,
  and the manifest reports `attempt-start`.

The native `ludus_editor_crash_capture` test checks the uploaded attachments from
the real handler for an assertion, a native fault, a process without a locator and
an unwritable diagnostics directory.

#### Retain and upload matching symbols

Every successful editor link generates `ludus_editor.app.dSYM` beside the app.
Archive the **exact app and dSYM** for each distribution until its reports expire.
Do not regenerate symbols by rebuilding the commit. Compare UUIDs using
`llvm-dwarfdump --uuid` or Xcode's `dwarfdump --uuid` on both files.

An authorized maintainer uploads the dSYM/executable with Sentry's CLI or debug
file upload interface. After authenticating the CLI locally, for example:

```sh
sentry-cli debug-files upload --org YOUR_ORGANIZATION --project YOUR_PROJECT \
  out/build/macos-clang-development/apps/editor/ludus_editor.app.dSYM \
  out/build/macos-clang-development/apps/editor/ludus_editor.app/Contents/MacOS/ludus_editor
```

CLI authorization is separate from the public app DSN. Keep upload tokens in
local credentials or CI secrets, never in preferences/source control. The example
does not upload source files. Service processing/symbol quotas still apply.
Verify that a real Sentry event shows a caller stack with source lines before
declaring a distributed build fully qualified.

#### Standalone World demo handoff

For the [Apple silicon SDK package](../examples/world-demo.md#standalone-macos-package),
retain the installed app and sibling dSYM together under the release ID in
restricted storage. Give a maintainer who did not build it only the approved
report reference and this guide. They should identify `world-demo`, read the
`ludus-world-demo@BUILD_ID` release and app and SDK revisions from the event,
then retrieve the corresponding package. Match **the report's player image UUID**
against the executable and the dSYM for arm64. A matching app name or revision
alone can select a different link of the player.

With the approved raw dump and retained files, run the following offline.
The script reads the crashing thread's ARM64 frame chain and resolves the
controlled assertion caller with the specified DWARF file. It needs Xcode
command-line tools, the Python symbol scripts including `world_minidump.py` and no Editor or build tree.

```bash
python3 scripts/python/macos_world_symbols.py out/private-world-report/report.dmp \
    out/capture-package out/capture-package/ludus_world_demo.app.dSYM
```

For the wrong-build control, use the same dump and executable. Generate the
second build's symbols on the **builder** with
`dsymutil out/control-package/ludus_world_demo.app/Contents/MacOS/ludus_world_demo -o out/control-package/ludus_world_demo.app.dSYM`.
Offer that same-name dSYM as the last argument, then use a missing path.
Both must report unresolved and identify the required UUID. Retrieve the
original matching artifact instead of rebuilding. Record the report reference,
release, package location, UUID, caller file and line, missing and mismatched
outcomes, and independent reviewer's result privately. Do not post dumps,
paths or event attachments in a public issue.

The loopback check covers the local macOS arm64 Development package only.
For live qualification use a fresh qualification build with an approved
private project DSN and new build ID. Upload its exact debug files to that
project using the authorized procedure above. Set `LUDUS_WORLD_TEST_PROFILE`
to a new private absolute directory, leave `LUDUS_WORLD_TEST_PORT` unset and
run the installed player with `--qualify-world-crash` alone. Confirm one local
dump and no receipt. After consent, relaunch with `--send-crash-reports`,
keep the player open and confirm the same crash, caller lines and bounded
diagnostics in the private project. Reuse the report for the handoff. Local
verification cannot establish service ingestion or independent review.

#### Prepare a macOS Editor tester package in CI

Run **macOS Editor distribution** manually on `main` after batch promotion. It
builds the Apple silicon Development Editor and stages the Qt libraries and crash
handler. The run publishes a downloadable Actions artifact only after Sentry
processes the executable and dSYM. The workflow checks the UUID and DWARF line
information for each executable architecture after app deployment and signing.
A missing credential, mismatched symbol or failed upload stops the run before
the app archive is published. See [Sentry debug-file uploads][sentry-debug-files].

In the GitHub `macos-editor-distribution` environment, allow deployments from
`main` only. Set the `LUDUS_EDITOR_SENTRY_DSN` variable to the public DSN for the
team's `ludus-editor` project and the `SENTRY_AUTH_TOKEN` secret to a Sentry
organization token with debug-file upload access.

The Actions artifact contains the ad-hoc-signed app for second-Mac
qualification. Keep the exact package and the debug files available from the
private Sentry project's **Debug Files** in team storage for as long as the
build is supported. Sentry can expire inactive debug files. Confirm a consented
crash from the tester package shows first-party files and lines in Sentry before
qualifying distribution. Qt source lines require debug files for the shipped Qt.

[sentry-debug-files]: https://docs.sentry.io/cli/dif/

#### Distribute and validate normal launches

Preserve the bundled handler and `Contents/Resources/crash-reporting-licenses/`.
When deploying to another Mac, use the matching Qt `macdeployqt` for normal
runtime dependencies and also pass
`-executable=/absolute/path/ludus_editor.app/Contents/MacOS/ludus_crash_handler`.
Sign the embedded handler as well as the app when signing/notarizing a release.
Crash reporting does not replace [editor tooling/SDK setup](editor-workspace.md)
or supply a signed installer.

Enable `LUDUS_EDITOR_CRASH_CAPTURE_TESTS=ON`, build
`ludus_editor_crash_probe`, then run CTest's `ludus_editor_crash_capture` test.
It crashes only subprocess fixtures against the real handler and a local HTTP
receiver, checking pre-Qt startup, consent-off persistence, later submission,
acknowledgements, missing-handler failure, DSN validation and the
[diagnostics attachments](#crash-diagnostics-manifest). Preferences and
reports stay in private temporary directories. Real-account ingestion and
symbolization additionally require the maintainer's Sentry project and symbol
upload authorization.

This adapter covers native macOS editor crashes. It does not qualify standalone
games, browser failures, hangs, GPU device loss, faults before registration,
forced kills or whole-machine failures. The
[coverage decision](../architecture/engineering-quality.md#coverage-decision)
records the next target and when to take up the others. Debuggers can intercept native faults;
macOS can also inherit the handler into launched child processes. Such reports
may be captured under this editor session, but child-process coverage is not
qualified by the editor tests. The consent dialog discloses this inheritance.
Immediate-exit assertion recursion can bypass capture.

Thanks to the Chromium authors, **Crashpad Overview Design**, Overview,
Registration/macOS and Privacy Considerations
([design](https://github.com/chromium/crashpad/blob/main/doc/overview_design.md)),
for external Mach capture and consent/storage boundaries; and Sentry,
**Sentry Native 0.17.4**, `sentry_utils.c`, `sentry__dsn_get_minidump_url`
([source](https://github.com/getsentry/sentry-native/blob/0.17.4/src/sentry_utils.c)),
and **Relay**, `formdata.rs`, `merge_formdata`
([source](https://github.com/getsentry/relay/blob/master/relay-server/src/processing/errors/errors/utils/formdata.rs)),
for DSN routing and the optional JSON event form field. This adapter uses
Crashpad directly rather than embedding the Sentry SDK.

## Linux Release World demo crash reporting

The [World demo](../examples/world-demo.md) has an opt-in Linux x86-64
package in `tests/sdk_consumer/world_linux`. The app builds the pinned
Crashpad client and a sibling handler from the checkout. The engine and
installed SDK have no reporting dependency. The handler reuses the
[diagnostics manifest](#crash-diagnostics-manifest) and the bounded event
attachment. It runs outside the faulting process.

### Build and qualify a package

Use a prepared Linux checkout with Clang and LLD 23, GNU binutils,
`llvm-addr2line-23`, Wayland, curl and zlib development packages. Run the
[Linux bootstrap](building.md) for `linux-clang-release` and
`./scripts/shader-probe bootstrap`. Use a fresh build and install directory
for each variant. The analysis tools and the capture install step use
pyelftools. Run these commands from the repository root.

```bash
export PATH="$PWD/out/host-tools/venv/bin:$PWD/out/host-tools/bin:$PATH"
export CC=clang-23 CXX=clang++-23
python3 -m venv out/world-tools
. out/world-tools/bin/activate
python3 -m pip install pyelftools==0.33
cmake --preset linux-clang-release -DLUDUS_RELEASE_LINE_TABLES=ON \
    -DLUDUS_PLATFORM_ENABLE_WAYLAND=ON -DLUDUS_WARNINGS_AS_ERRORS=ON
./scripts/install-sdk linux-clang-release
sdk="$PWD/out/world-sdk"
mv out/install/linux-clang-release "$sdk"

build_linux_player() {
    variant=$1
    shift
    cmake -G Ninja -S tests/sdk_consumer/world_linux -B "out/$variant" \
        -DCMAKE_BUILD_TYPE=Release -DLudus_DIR="$sdk/lib/cmake/Ludus" \
        -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
        -DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val" "$@" &&
    cmake --build "out/$variant" &&
    cmake --install "out/$variant" --prefix "$PWD/out/$variant-package"
}
build_linux_player plain
build_linux_player capture -DLUDUS_WORLD_CRASH_CAPTURE=ON \
    -DLUDUS_WORLD_BUILD_ID=linux-4020 -DLUDUS_WORLD_CRASH_QUALIFICATION=ON
build_linux_player small -DLUDUS_WORLD_CRASH_CAPTURE=ON \
    -DLUDUS_WORLD_BUILD_ID=linux-stack-control -DLUDUS_WORLD_CRASH_QUALIFICATION=ON \
    -DLUDUS_WORLD_DEFAULT_STACK_CONTROL=ON
python3 tests/sdk_consumer/world_linux/qualify.py out/capture-package \
    out/plain-package out/small-package out/capture/symbols \
    /lib/x86_64-linux-gnu/libc.so.6 linux-4020
```

Adjust the libc path to the host's actual image. **Keep qualification builds
private.** They expose deliberate crashes, disposable profiles and a loopback
receiver. The default-stack control refuses registration with a visible error
when Crashpad supplies less than 64 KiB. The normal build raises the minimum
in Crashpad's allocator and uses its pthread wrapper for worker stacks.
The [original trial](../architecture/engineering-quality.md#linux-release-trial)
lost reports with the default stack.

For a distribution, configure from the intended revision with capture enabled,
a unique `LUDUS_WORLD_BUILD_ID` label and both test options off. Leave
`LUDUS_WORLD_SENTRY_DSN` empty for local-only builds or supply the player's
public `https://PUBLIC_KEY@HOST/PROJECT_NUMBER` destination. Ship just the
install directory. Keep its notices and the handler beside the player.
Check the [host libraries](game-packaging-publishing.md) before distribution.

### Consent and local storage

Only `--send-crash-reports` as the first player argument authorizes uploads
of pending and new reports for that launch. It requires a configured
destination. The Editor's preferences have no effect. Without the flag the
handler receives no upload URL. Changing the endpoint selects a different
database, including when switching from local-only capture.

Reports live under `$HOME/.ludus-world-crashes/<SHA-256 of endpoint>/`.
The player requires owner-only directories (0700), refuses symlinks there
and locks the database for one player session. Dumps are private (0600).
Crashpad prunes reports older than 365 days or beyond its 128 MiB database
threshold on startup and periodically. Usage can temporarily exceed that
threshold. The next launch removes staging copies of the two attachments.
The operating system's own core-dump handler can still run and store a
separate copy under its own policy. Dumps can contain user data and secrets.
Keep them and private symbols in restricted storage, outside issue trackers.

### Maintainer handoff

The link requests `--build-id=sha1`. Retain the entire
`out/<variant>/symbols/<ELF build ID>/` directory for each supported build.
It pairs the exact stripped `ludus_world_demo` with `ludus_world_demo.debug`.
The release label identifies the distribution. The ELF ID selects the files.

```bash
python3 tests/sdk_consumer/world_linux/symbols.py private/report.dmp \
    private/symbols --libc private/system/libc.so.6
```

Use trusted binaries. The tool reads the exception thread and prints
module-relative PCs from the executable's and libc's `.eh_frame` before
opening the debug file. It supports x86-64 position-independent images,
a register plus offset for the canonical frame address and stack-saved
return addresses. It stops on unsupported unwind rules. Then it resolves
player functions and source lines. Missing or mismatched symbols leave the
PCs unresolved and identify the required build ID.

An assertion can start in libc. If the maintainer has a different libc,
obtain the matching image from a trusted distribution archive using the
reported build ID. If unavailable, keep the report unresolved and use the
assertion kind, location and breadcrumbs in `ludus-crash-diagnostics.json`.
Never substitute the nearest library version.

### Linux qualification evidence

On Debian 13 x86-64 with Clang/LLD 23.1.9, the relocated Release SDK and
relocated player passed the three fault cases. Each main-thread null store,
worker null store and failed `LUDUS_REQUIRE` left one local report, sent
nothing before consent and delivered identical dump and attachment bytes
once to loopback after opt-in. A second opt-in produced no duplicate.
The control ran headless without the reporter. All three packages passed
`validate_native` with no debug sections or player transport dependencies.

For example, the assertion run recovered the return PCs `0x92a846`,
`0x92a83e`, `0x92a836` and `0x92a7cb` in the player. The test checks
the four calls against disassembly for each build. The matching symbols
resolved `TriggerFault`, `CallFault`, `EnterFault`, `RunFault` and the
engine's `TerminateForAssertion` at `diagnostics_linux.cpp:89`. Missing
and wrong-build symbol and libc controls reported the required IDs.

Keep `LUDUS_RELEASE_LINE_TABLES` **off by default**. Enabling
`-gline-tables-only` for this SDK grew 95 installed archives from 29,257,200
to 46,492,384 bytes (+58.9%). Enable it when producing an SDK for this
handoff so engine frames have source lines. Release frame-pointer policy
is unchanged. This evidence covers local capture and loopback on one
distribution. It does not qualify live ingestion, the Linux Editor, hangs
or GPU failures.

## Report a problem from the Editor

Use **Help > Report a Problem** in the desktop Editor. Describe what you expected
and enter numbered steps that include what happened and which condition changed
if a retry succeeded. Use the optional ordered action summary for action labels
and accepted or rejected outcomes when those details help someone reproduce the
problem.

**Review Report** shows the report ID, exact text, the crash diagnostics build
fields (component, revision, flavor and configure-time source modification),
OS and CPU architecture, and the last allowlisted failed tool operation and
attempt when available. Later successes leave that failure available. Clear its
checkbox if the failure was unrelated. The default report contains no project
files, screenshot, full log, or log breadcrumbs.

To include evidence, explicitly choose a PNG screenshot (up to 8 MiB and 24
million pixels) or UTF-8 log (up to 1 MiB). The preview lists each selected
file's basename, media type, byte count and SHA-256 digest. Inspect the selected
bytes from the preview. A screenshot can be viewed fitted or at actual size.
**Back to Draft** lets you remove an attachment or replace it with a crop. Two
files with the same name can have different contents. The exported JSON bundle
embeds exactly the selected bytes as Base64, including any metadata carried by
the file. No source path or thumbnail is added.

- **Save a local bundle** writes the reviewed report to the location you choose.
  Saving sends nothing. Hand the file to a maintainer through an approved private
  route when ready.
- **Submit to the private intake** shows its HTTPS address and who can inspect
  the report for triage. **Send Report** submits the reviewed bytes once. The
  Editor reports confirmed receipt only after it receives a matching receipt.
  A refusal or an unconfirmed reply keeps the draft and offers local save. If
  delivery is unconfirmed, use the shown report ID to check receipt with the
  maintainer before handing off a saved copy. Closing before confirmation sends
  nothing.

### Private intake contract

A distributor can set `LUDUS_EDITOR_INCIDENT_INTAKE_URL` at CMake configure time
to an approved HTTPS endpoint. Keep the setting empty for local-save-only
builds. This destination is independent of automatic crash reporting.
Use an intake whose read access is restricted to authorized maintainers. The
setting contains a public endpoint address, so keep credentials out of the URL.
The Editor sends a versioned `ludus.editor-incident` JSON bundle as an
`application/json` POST and does not follow redirects. An intake should commit
at most one report per `report_id` and return a JSON receipt with the matching
`report_id` and `"accepted": true` in an HTTP 2xx response. For an explicit
refusal before recording the report, return HTTP 4xx with that ID and
`"accepted": false`. Other outcomes leave delivery unconfirmed. The endpoint
must apply its own admission and retention controls.

### Validate a report handoff

Use a synthetic project with one intentional build rejection and a successful
control. Open the project in the Editor and invoke **Build > Build Game**.
Record one successful build, introduce an invalid token in the selected target's
source and build again, then remove only that token and repeat. Describe the
expected result, observed failure and one changed condition. Create a local
bundle from the same draft both with and without the optional ordered summary
and give them in that order to a maintainer who has no verbal handoff. Record
whether they reproduce the first failure and successful control, which steps
they use to distinguish them, and what clarification they need.

For attachment checks, add a synthetic screenshot with a readable error
identifier, a selection outline and another person's marked test information.
Add a synthetic log with a different marker. Select one attachment at a time.
Have the reporter name the destination, fields and attachment they expect to
send, then rate their confidence. Compare those predictions with the actual
bundle and private test receipt. Record confident misunderstandings separately
and repeat after switching from the private preview to local save.

Compare the preview with and without its recipient wording using the same test
recipient and same payload. Vary which version people see first where practical.
Ask who can inspect the screenshot, what concerns them, how likely and serious
the consequence seems, and whether they would include the image. Repeat the
file check with a crop of the same filename and with the image removed. Match
digests and ensure the original bytes and excluded markers are absent. Have a
maintainer transcribe the identifier and identify the selected item from the
fitted view, actual-size view and saved bundle. Use an intentionally degraded
copy as a control and record the identifier, outline and viewport separately.
For triage, add a report with different wording for the same build rejection and
one with similar wording for a different failure in the same command. Ask the
maintainer to group the reports from the descriptions, then from the full
bundles, and record whether an omitted-context control stays unresolved.

Finally, have the test intake explicitly refuse one report and withhold the
reply after storing another. Verify the Editor distinguishes those responses
from confirmed receipt. Switch to local save, verify the final attachment
selection and bundle bytes, and confirm no further request is made. After
restoring the test intake, verify a maintainer can receive the reviewed saved
bundle through the private handoff and reproduce the failure from it.
