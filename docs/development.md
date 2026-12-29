# Fusion Windows development notes

Implementation notes, local validation and build instructions for contributors. The product
overview is in the [README](../README.md). Stage sections describe the design as each stage
introduced it. For current status read the controller authorities below.

## Project authority

Normative cross-platform requirements, decisions, roadmap and architecture live in
`fusion-controller`, not in this repository:

- Windows architecture authority —
  [fusion-controller D072 / windows-architecture.md](https://github.com/choicky/fusion-controller/blob/main/docs/windows-architecture.md)
- Branch governance authority —
  [fusion-controller D076 / branch-policy.md](https://github.com/choicky/fusion-controller/blob/main/docs/branch-policy.md)
- Repository-local execution rules — [AGENTS.md](../AGENTS.md)

`fusion-windows` owns the Windows product implementation, its tests, and this
repository entry point only.

## Repository structure

- `include/fusion/core.hpp` — portable FusionCore public model (Key/Kind/Result/Ticket, …).
- `include/fusion/host.hpp` — Stage 2 `fusion::Host` Host-side boundary (backend `Intent` → Core operations).
- `include/fusion/backend.hpp` — Stage 3B/4A/5 `fusion::Backend` interface and `BackendStimulus`/`BackendBatch`/`BackendOperation` types, plus the Stage 5 `CandidatePage`/`CandidateEntry`/`CandidateLayout` page projection and the non-key candidate action stimulus types. R76 part 1 defines the input-mode enum once at this lowest shared layer (`InputModeCode` unknown=0, inactive=1, shuangpin=2, pinyin=3, other active=4, `input_mode_bits_mask=0x7F`, `classify_input_mode`) plus `Backend::bind_with_mode` and `BackendBatch::mode` for display-only mode transport (legacy `context_was_active` unchanged).
- `include/fusion/ipc_protocol.hpp` — Stage 4A IPC protocol: length-prefixed binary framing and serialization (platform-free). `protocol_version` is defined there (3 added the candidate action types + `CandidatePage`; 4 added the preedit segment/format/cursor contract and the panel rows; later revisions up to 10 added dictionary/settings fields; R76 added the mode observation in 11, 12 added application entry, key admission and the preceding application input category, 13 added the optional commit caret, and 14 adds the pass-over mark and immediate pair deletion flag).
- `include/fusion/tray_settings_request.hpp` — R75/D093 single naming authority for the private, versioned, asynchronous, payload-free candidate-window Settings request and availability notification. Its registered message names carry the installation version directory, user SID and session id; the TIP and `FusionTray` share only this header, including the tray window's readiness property (`FusionTraySettingsReady-v1`, set only while the tray can handle Settings and removed before a withdrawal broadcast) and the single token-to-SID helper.
- `src/core.cpp` — FusionCore implementation.
- `src/tsf/` — Stage 2.5 real TSF/COM development shell (`FusionTsf` DLL): service, edit sessions, key map, semantic adapter, diagnostics, registration; `lifecycle.hpp` (Stage 4C) holds the lifecycle obligation table and the teardown summary shared by the sinks and their tests; `candidate_view.{hpp,cpp}` (Stage 5, refreshed in R75) is the in-process candidate surface split by responsibility into `candidate_view.cpp` (lifetime, reflow, window messages, tray bridge and hit testing), `candidate_view_paint.cpp` (panel drawing) and `candidate_view_detail.cpp` (full-text box, shared wrapping and pointer crossing). Geometry, displayed runs and half-open hit targets live once in the portable `candidate_layout.hpp`; colours, contrast and High Contrast live once in `candidate_palette.{hpp,cpp}`, shared by the panel and the detail box. A pointer hit reports a non-key action, while the gear bypasses candidate dispatch and asks a compatible live tray for its existing Settings action (the surface uses GDI32/USER32 and lazy DirectWrite for emoji, never Fcitx/LibIME); `display_attribute.{hpp,cpp}` + `preedit_presentation.hpp` present the Fcitx preedit format as TSF display attributes and the engine cursor as the composition caret. `candidate_view_shapes.hpp` is the private R75 antialiasing rasteriser for the gear, chevrons and selection block: each shape is sampled 8×8 into a coverage mask and blended with the actual background into a 32-bit DIB with `SetDIBitsToDevice`, writing only non-zero-coverage pixels so background pixels of a mask never erase anything underneath. The selection rasterises one radius×radius corner tile keyed by radius, mirrors it to the four corners and fills the rest solid (the same pixels as the full rounded rectangle); the per-view cache stays bounded at 64 entries and is released with the view (no GDI object, GDI+/Direct2D or process-wide library state). The TSF DLL builds on WIN32+MSVC regardless of `FUSION_WITH_FCITX5`. `FUSION_TIP_IPC=ON` (implied by `FUSION_WITH_FCITX5=ON`) links the IPC backend to talk to FusionHost.exe. R76 part 1 adds the input-mode provider in its own files: `input_indicator_decision.hpp` (pure display table), `input_indicator.{hpp,cpp}` (`GUID_LBI_INPUTMODE` button, lifetime/notification controller and icon resources); `service.cpp` only projects the focused context's already-observed facts into it and holds no language-bar item implementation.
- `src/ipc/` — Stage 4A IPC transport: `pipe_client.{hpp,cpp}` (overlapped I/O client), `pipe_server.{hpp,cpp}` (per-connection multi-instance server, Host-side only), `pipe_security.{hpp,cpp}` (per-user pipe name, server identity verification, security descriptor), `ipc_backend.{hpp,cpp}` (Backend over IPC).
- `src/host/` — Stage 4A FusionHost.exe: `main.cpp` (entry point), `host_server.{hpp,cpp}` (multi-client accept loop, per-connection threads, backend mutex, context remapping).
- `src/fcitx/` — Host-side real Fcitx backend: `backend.cpp` (Fcitx thread, InputContext frontend, dispatch and candidate actions) and `candidate_projection.{hpp,cpp}` (the engine's candidate page flattened to the transport `CandidatePage`, observing `Instance::outputFilter` per display field like the mature classic-ui display path).
- `tests/mock.{hpp,cpp}` — deterministic FusionMock scheduler, fault harness and oracles.
- `tests/mock_backend.{hpp,cpp}` — Stage 2 semantic Mock Backend (a test abstraction).
- `tests/rg0.cpp` — Stage 1 RG-0 invariant tests.
- `tests/stage2.cpp` — Stage 2 end-to-end tests (stimulus → Mock Backend → Host → Core).
- `tests/stage3b.cpp` — Stage 3B real Fcitx backend tests.
- `tests/stage3c.cpp` — Stage 3C faithful frontend tests.
- `tests/stage4a_ipc.cpp` — Stage 4A IPC tests: protocol serialization, loopback pipe, HostServer (multi-client, transport-failure separation, clean shutdown) and the FusionHost.exe integration mode. The first three modes run in the Mock-only build too; integration uses the IPC TIP build and a private Host.
- `tests/tsf_semantic.cpp` — Stage 2.5 deterministic tests for the key map and semantic adapter.
- `tests/tsf_lifecycle.cpp` — Stage 4C lifecycle obligation and teardown-reconciliation tests (context identity, unresolved responsibility, external termination, cross-context isolation).
- `tests/stage5_candidates.cpp` — Stage 5 candidate projection/action tests (platform-free): page STATE, placeholder index alignment, select-to-EFFECT ordering, paging highlight, stale-page and out-of-range refusal, truncated-page cursor normalization, focus-loss/presentation-failure invariants, and the closure modes (`utf16`, `preedit`, `panel`, `comment`). Runs in the Mock-only build; the Win32 painting itself is covered on the real product path by `candidate_window_layout`, `candidate_refresh`, `candidate_settings_gear` (isolated tray receiver and gear) and `candidate_appearance` (palette, contrast, control placement, capacity, rendered-pixel checks and live changes).
- `tests/stage5_real_projection.cpp` — Stage 5 closure against the real pinned pinyin engine (in-process `FusionFcitxHost`, `FUSION_WITH_FCITX5` build): preedit segments/format/cursor and their movement with Left/Right, partial selection and continued composition, stroke-filter and QuickPhrase auxUp, the real engine candidate label format (decimal digits, one ASCII dot, one trailing ASCII space such as `"1. "`), and the empty-panel hide signal.
- `tests/fcitx_candidate_filter.cpp` — Stage 5 display outputFilter contract against the real Fcitx5 core (Windows `FUSION_WITH_FCITX5` build against the pinned runtime, and non-Windows builds with Fcitx5 dev libraries): candidate label/text/comment like classic-ui, the client preedit like the dbus frontend (segments, flags, cursor, engine password masking), and the panel rows like classic-ui.
- `tools/tsf/*.ps1` — reversible development registration/unregistration/state check for the TSF service.
- `tools/package/` — Stage 6 WP4 owner-only test packaging: `build-package.ps1` (zip + manifest from a fresh Release build), `source-access.ps1` (writes the built addon revision into the shipped source-access text), `install.ps1` / `uninstall.ps1` (elevated; versioned install directory, logon task, orderly stop through the Host's stop event), `host-state.ps1` (shared read-only state/identity helpers), `walkthrough-assertions.ps1` (the argument formatter, the elevated launcher and the assertions on the installed TIP) and `verify-wp4.ps1` (the on-demand owner install and lifecycle walkthrough).
- `tools/installer/` — the single-EXE install entry point: `fusion-installer.nsi` (NSIS 3; unpacks the package, runs its own `install.ps1`/`uninstall.ps1`, and writes the "installed apps" entry) and `build-installer.ps1` (package zip → EXE, with the payload verified before it is compressed).
- `CMakeLists.txt` — C++20 library plus CTest targets; the TSF DLL builds on WIN32+MSVC; FusionHost.exe builds when `FUSION_WITH_FCITX5=ON`. The `candidate_emoji` test checks clustering, injected failures, lifetime and rendered surfaces. Pass the pinned upstream `im/pinyin/symbols` path for the optional table check. The test-only `r75_candidate_bench` target measures first-show and paint duration and GDI object count; it is never registered as a CTest and is excluded from the package by `tools/test/name-contract.psd1` and `tools/package/package-guard.ps1`.

## Local validation

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
clang-format --dry-run --Werror include/fusion/core.hpp include/fusion/host.hpp include/fusion/backend.hpp include/fusion/ipc_protocol.hpp src/core.cpp src/tsf/*.hpp src/tsf/*.cpp src/ipc/*.hpp src/ipc/*.cpp src/host/*.hpp src/host/*.cpp tests/mock.hpp tests/mock.cpp tests/mock_backend.hpp tests/mock_backend.cpp tests/rg0.cpp tests/stage2.cpp tests/stage3b.cpp tests/stage3c.cpp tests/stage4a_ipc.cpp tests/stage4b_reconnect.cpp tests/tsf_lifecycle.cpp tests/tsf_semantic.cpp
```

CMake 3.20+, a C++20 compiler, and CTest are sufficient. There are no external
runtime/test dependencies and no CI workflow. The original formatting baseline uses clang-format 18; native Stage 2.5 validation used the available clang-format 22.1.3 with the repository configuration.
The library alone builds with `-DBUILD_TESTING=OFF`. On Windows with MSVC the
build additionally produces the `FusionTsf.dll` development TSF shell for the selected target
(non-Windows and non-MSVC builds skip it).
When `FUSION_WITH_FCITX5=ON`, the build also produces `FusionHost.exe`.

**Standalone IPC TIP (R8).** Use separate fresh Native Tools PowerShell sessions
targeting x86 and x64 on x64 Windows. Start in the repository root. Use the
same checkout and absolute `$WorkRoot` as the x64 package build below. The TIP
alone needs no engine SDK. Build both clients first. The x86 client uses /MT
throughout so an application's older runtime cannot replace the TIP's runtime.
The x64 client keeps /MD. After building the normal x64 Release tree and ZIP
below, run the second block for each client in its corresponding shell.

```powershell
chcp 65001
$client = "$WorkRoot/client-$env:VSCMD_ARG_TGT_ARCH"
cmake -S . -B $client -G Ninja -DCMAKE_BUILD_TYPE=Release -DFUSION_TIP_IPC=ON "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$client/bin"
cmake --build $client
dumpbin /dependents "$client/bin/FusionTsf.dll"
```

```powershell
# Only the private Host fixtures and their dependencies come from the x64 tree.
$native = "$WorkRoot/build-release"
Copy-Item "$native/data","$native/lib" $client -Recurse
Get-ChildItem "$native/bin" -File | Where-Object {
    ($_.Extension -eq '.dll' -and $_.Name -ne 'FusionTsf.dll') -or
    $_.Name -in 'FusionHost.exe','FusionFaultHost.exe'
} | Copy-Item -Destination "$client/bin"
$version = (Get-Content VERSION -Raw).Trim()
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/run-all-isolated.ps1 -BuildDir $client -PackageZip "$WorkRoot/packages/fusion-windows-$version.zip" -SettingsPublishDir "$WorkRoot/publish" -RuntimeRoot "$WorkRoot/native/runtime-release" -VcpkgRoot "$WorkRoot/native/deps/vcpkg" -UpstreamRoot "$WorkRoot/native/upstream" -OutputRoot "$WorkRoot/client-tests" -DotnetExe "C:\Program Files\dotnet\dotnet.exe"
```

Compare the two CTest inventories. The runner supplies a private packaged Host
for integration and relocation. Recovery tests launch their own sibling Hosts.
The client builds run the frontend and wire sections of Stage 3C and R76 and
the scripted refresh cases. In-process engine cases stay in the full build.
Core and package suites still test the x64 package. Never package a client
test tree. Registration tests inject fakes. The x86 DLL owns only its COM
class in the 32-bit view. The x64 DLL also owns the shared profile, categories,
enablement and legacy cleanup. Both DLLs ship on x64 Windows.

**Windows/MSVC configure prerequisite (dependency tracking).** With a non-English MSVC
(e.g. Chinese), CMake mis-detects the localized `/showIncludes` banner, so Ninja records no
header dependencies: header-only edits silently stop recompiling dependents and stale mixed
objects can produce false failures (e.g. `/RTC` stack-corruption dialogs). A build
directory must therefore be **configured in a UTF-8 console** (`chcp 65001`, as
`tools/fcitx/build-native.ps1` already does); the prefix is detected at configure time, so
an existing build directory cannot be repaired by a later build. `VSLANG=1033` is harmless
but was measured not to change this installation's `cl.exe` banner, and is not what makes
dependency tracking work.

**Shared engine.** The Windows native build and packager read the revisions
from `cmake/pins.cmake`, following the controller's
[shared engine pin set](https://github.com/choicky/fusion-controller/blob/main/docs/ROADMAP.md#shared-engine-pin-set).
Packaging verifies the upstream checkout and records the built revision in
`SOURCE-ACCESS.txt` and `package.json`.

The native build stages the pin-verified MoQi table, English lexicon and mixed
phrase table, and builds the addons zh_CN catalog alongside the core catalogs.
The Windows patch builds the pinned addons' `scel2org5.exe` with the existing getopt
dependency, binary input and a final output-stream check. Rebuild the native runtime
before packaging. The converter ships in `bin` beside its DLLs under the Chinese
addons LGPL notice. Settings launches it for local files only. The isolated runner
uses generated fixtures and verifies lookup through the packaged Host.
It also stages the pinned OpenCC DLL, profile dictionaries and notices for chttrans.
Use `-TraditionalMatrix` with the isolated runner to check packaged output and learning.
A matching profile in the user's `opencc` directory takes precedence in Fcitx, so the
Host refuses conversion for that run and Settings explains how to resolve it.
The product build copies that locale tree into its data folder for both local
testing and packaging.

The script runs to completion by itself: Fcitx core, LibIME, the Chinese addon, the runtime tree,
the dictionaries and the language model, ending with `Native runtime ready` and exit code 0, with
the pinned sources, the vcpkg tree and the downloaded resources reused from the previous run. The
build directory must belong to this checkout (CMake records the source path a cache was generated
from), and one statement in the assembly step used to call `Join-Path` without its mandatory
`-ChildPath`, which made PowerShell wait for console input and left the build idle right after the
Chinese addon was linked; that is fixed.

## Portable model boundary

`Core` represents one Windows-owned logical context. The TSF adapter
supplies lawful admission and abstract STATE/EFFECT classification; neither
Host proposals nor backend acceptance choose ownership. Key/context/lifetime/
epoch identities are local value types, not a final wire schema.

An owned EVENT stays in a capacity-limited ledger until an explicit terminal
outcome is acknowledged. Capacity is supplied by the caller, with no production
default or timing threshold. An adapter must resolve pending work through
completion, rejection, cancellation or a discontinuity; the core does not
invent a timeout policy. The terminal audit fails if work remains unresolved.

STATE consumption advances a watermark only after abstract successful edit and
readback. EFFECT proposals are immutable and non-coalescible. `begin_effect`
is the execution boundary: it checks identity, readiness, prior causal work,
and consumed state, then issues one execution ticket. The document authority
performs the edit and reports `AppliedReadback`, `RefusedNoMutation`, or
`Indeterminate`. A known no-mutation refusal permits another opportunity;
an indeterminate result never does. Tickets are not asynchronous edit requests;
later adapters must call this boundary after grant/revalidation, immediately
before mutation. Core never edits a document or asserts Host semantic intent.

`probe_pass` requires drain/recovery while a prior owned effect is unresolved,
including an effect whose Host response has not arrived. The physical key is
still caller-owned at this probe; no synthetic replay or deferred PASS storage
is provided. Cancellation has a distinct terminal value and cannot be reported
as PASS. T/K availability and edit admission are abstract caller conditions.

Disconnect/restart fences work. Issued effects retain uncertain terminal
accounting; unsent effects terminate with no mutation. Rebind requires explicit
readiness and resolved uncertainty. Readback reconciliation resolves accounting
without returning another execution ticket. Context replacement is an explicit
authority event, not a rule that focus loss changes epoch.

FusionMock schedules deterministic logical ticks and observes abstract document
effects separately from core accounting. Its synchronous reference workload
computes expected effect order directly, then compares all six response-order
permutations against the scheduled core model. It contains no engine or TSF
implementation.

## Stage 2 — Mock Backend and Host boundary

`tests/mock_backend.*` is a Stage 2 test abstraction distinct from FusionMock: it
assigns deterministic semantics to symbolic inputs (`preedit:` STATE, `commit:`
EFFECT intent, `reject:` failure after ownership, everything else a genuine PASS)
and holds no correctness policy, no causal state machine and no engine. FusionMock
remains the scheduler/fault harness for delivery timing (delay, duplicate, stale).

`fusion::Host` (`include/fusion/host.hpp`) is the minimal explicit Host-side
boundary: it translates a backend `Intent` into existing FusionCore operations
(consume STATE, propose an EFFECT at the current consumed-STATE watermark, open one
execution ticket, settle with the observed edit, reject/cancel/reconcile, and probe
the PASS barrier). Every method delegates a single transition to `Core` and returns
Core's verdict. It adds no second ledger, ownership authority, document
materialization, reliability state machine or wire protocol. The document authority
(the test harness) still performs the real edit and reports the observed
`EditResult`/`Readback` between an opened ticket and its completion. `Core` itself
is unchanged by Stage 2.

`tests/stage2.cpp` drives stimulus → Mock Backend → Host → FusionCore → document
observation end-to-end and reuses the FusionMock terminal/uniqueness oracles. It
exercises STATE, EFFECT, genuine PASS, the PASS barrier, delayed response, illegal
reorder, duplicate response, stale cross-context response, backend restart/reset,
post-ownership rejection and indeterminate irreversible mutation, confirming the
semantic path does not bypass the RG-0 invariants. Run them with
`ctest --test-dir build -R stage2`.

P0-A/P0-B/P0-D, recovery UX, permanent identifiers, final protocol/IPC/Host
topology, key classification, timing thresholds, candidate renderer and
environment policy remain open. The enums here describe test/model outcomes;
they do not select those product policies. Stage 2 was implemented before
Fcitx5/LibIME integration existed; the Mock Backend remains a test abstraction.

## Stage 2.5 — Real TSF + existing Host/Core + Mock Backend

`src/tsf/` is a thin native TSF/COM development shell (`FusionTsf.dll`, x64 or x86,
apartment-threaded) implementing the minimum real text-service surface needed to
prove: real Windows application → real TSF callback → existing `fusion::Host` /
FusionCore → existing Mock Backend → real TSF edit session. Its Windows-side responsibilities are: hard policy, key ownership, context
identity, causal ordering/barriers, edit-session control, projection and the
bounded causal ledger — nothing else. It adds no second engine, ledger, decoder
or materializer: the semantic oracle is the same `tests/mock_backend.cpp`
source linked into the DLL, and causal transitions delegate to existing `Core`/`Host`.

The co-located Host/Core and Mock Backend are a bounded Stage 2.5 integration
fixture, not D072 production process topology. It validates only shell/semantic
properties actually exercised. It does not validate Host crash isolation, bounded
IPC, transport failures, cross-process Host restart/incarnation fencing or production
cross-process lifecycle. D072 still requires a thin TSF DLL, bounded causal IPC and
an out-of-process Host. No production backend is moved into this DLL; this fixture
must not grow into the Stage 3 production runtime. P0-A/P0-B/P0-D and final
protocol/identifiers/topology remain OPEN. Stage 2.5 was implemented before
Stage 4A moved the backend out-of-process; Mock-only builds still use the in-process Mock
Backend, while with `FUSION_TIP_IPC=ON` the Fcitx backend runs in `FusionHost.exe`.

Boundary mapping (development-only Stage 2.5 policy; the production
effect-capable key classification stays UNFROZEN per D072 §5):

- letters/digits → `preedit:<raw buffer>` STATE, materialized through a real
  `ITfComposition` in a synchronous edit session;
- Space with a non-empty buffer → `commit:<raw buffer>` EFFECT, materialized
  through `SetText` + composition end (or `InsertTextAtSelection`) with
  readback, inside `TF_ES_SYNC | TF_ES_READWRITE`;
- Escape during composition → `reject:<raw buffer>`: explicit FailedNoEffect
  terminal, never PASS, never replay;
- Backspace edits the raw buffer (STATE); everything else — including all
  modifier combinations — is a genuine PASS candidate.

Correctness follows D072 A′: the execution ticket opens only after edit-session
grant and revalidation, immediately before mutation; a refused synchronous
session never fakes success (the owned key queues for an async session); a
genuine PASS cannot overtake an unresolved prior effect (drain-before-PASS
attempt, and an explicit CANCELLED recovery disposition when lawful drain is
impossible); external composition termination cancels queued work to explicit
terminals. `tests/tsf_semantic.cpp` tests this routing deterministically
(`ctest --test-dir build -R tsf`).

**x64 development registration (reversible, elevated).** Persistent cross-process
TIP registration writes HKLM `CTF\TIP` and the HKLM COM CLSID key, which needs
an elevated token (D072 §14). These commands apply only to the x64 DLL.
From the repository root:

```powershell
powershell -ExecutionPolicy Bypass -File tools/tsf/register.ps1   <build>\FusionTsf.dll
powershell -ExecutionPolicy Bypass -File tools/tsf/check-state.ps1
powershell -ExecutionPolicy Bypass -File tools/tsf/unregister.ps1 <build>\FusionTsf.dll
```

Activate the service per application through the input-method switcher
(the entry is named by `kProfileDescription` in `src/tsf/register.cpp`, now
`kFusionProductLabel` = `Fusion 输入法` in R76). Registration keeps CLSID
`{8B7C4A90-5E2D-4B1F-9A31-6C0F42D1E7A4}`, profile GUID
`{D4A1F6B2-3C58-4E77-8A90-1B5D9C06E4F1}`, DLL paths, and COM mechanics unchanged. It registers and enables only
Chinese (Simplified, 0804), regardless of loaded layouts, replaces both the COM class default
label and `kProfileDescription` with `Fusion 输入法`, passes the installed DLL path and
brand icon index `0` (`IDI_FUSION_BRAND` = 1001, first icon group in `FusionTsf.rc`) to
`RegisterProfile`, and adds `GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT` alongside the three existing
categories (`GUID_TFCAT_TIP_KEYBOARD`, `GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER`,
`GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT`) with symmetric `UnregisterCategory`.
On upgrade the package checks the effective DLL, session user, both TSF stores,
Simplified Chinese in the language list and the stored default override. Only
then can DllInstall remove exact legacy Fusion profiles. Unknown evidence
preserves access. Setup never writes the language list or default. Uninstall
removes the service and owned TIP trees, removes only the exact 0804 list
token and reports survivors. `set_registration_deps_for_tests` injects fake profile/category
managers and registry callbacks for `tests/r76_registration.cpp` only (default `nullptr`
is always used by the product). With `FUSION_TSF_DIAGNOSTICS=1`, technical diagnostics go to `%LOCALAPPDATA%\fusion-tsf\`
in `fusion-tsf-<pid>.log` and `fusion-summary-tsf-<pid>.log`. Setting `FUSION_TSF_LOG`
selects the exact detail path and a sibling `fusion-summary-<basename>` (add `.log` if absent).
The summary starts with `PROCESS exe=<name> arch=<x86|x64>` once per process.
The name is the executable basename only, sanitized
to `[A-Za-z0-9._+-]` and limited to 64 characters. It records cumulative pairing and
windowed latency and outcomes every 200 key-down callbacks and on deactivation.
Each stream has its own 2 MiB limit. Detail starts over, summary stops appending.
No TIP log pruning runs. Delete both logs after measurement. Share the archive
only with people you trust to see the application names.
Detail events trace key arrival → classification → ownership → backend verdict →
edit-session request/outer/inner results → mutation/readback → terminal
disposition, plus focus/context/fencing events. `LAYOUT_CHANGE reprobe=admitted` counts
accepted asynchronous reads. Several notifications can share a read. A successful
`ANCHOR_PROBE source=layout-change` can leave the popup in place, so a corresponding
`CANDIDATE_VIEW` event is optional. Diagnostics never change
behavior. `FusionTsfProfile.exe on|off|query` activates the fixture, restores the
previous non-Fusion profile, or queries the active keyboard profile through TSF.
After testing, restore normal input, then unregister and verify with
`check-state.ps1`. The checker reports both HKLM and HKCU COM paths; any manual
HKCU override must also be removed explicitly before claiming complete cleanup.
Registration failures can leave partial state: inspect it rather than assuming
an unsuccessful registration made no changes.

## Stage 4A — Out-of-process FusionHost.exe + IPC

Stage 4A moves the Fcitx backend from in-process (FusionTsf.dll) to an
out-of-process `FusionHost.exe` connected by a length-prefixed binary IPC
protocol over a local Named Pipe. The TSF DLL links an `IpcBackend` that
implements `fusion::Backend` over the pipe; the Host links the real Fcitx
backend and serves IPC requests from connected TSF DLL clients.

**IPC protocol (UNFROZEN).** Length-prefixed binary framing: `[4 bytes:
payload_length][1 byte: message_type][N bytes: payload]`. Strict
request/response alternation per connection. All deserialization is fail-closed
and rejects trailing bytes. Message types: Hello, Bind, Reset, Unbind, Send.
The Hello handshake exchanges `protocol_version` and the backend
`session_id`; since Stage 4B every Host response payload is prefixed with the
responding Host incarnation (`[8 bytes: host_incarnation]`). Version mismatch
returns version=0 and the client disconnects, so a mixed Stage 4B/Stage 5 pairing
fails the handshake instead of misparsing it.

**Pipe name and security.** The default pipe name is computed from the user SID
and session ID (`\\.\pipe\FusionHost-v1-<SID>-<sessionId>`), ensuring per-user
per-session isolation. The pipe is created with `PIPE_REJECT_REMOTE_CLIENTS`
and a DACL granting access only to the current user (Medium IL baseline per
D072 §14). The client verifies server identity by comparing the server process
token SID with its own after connect.

**Multi-client and context remapping.** The Host accepts multiple concurrent
clients, each on its own pipe instance. Each connection has its own thread and
remaps client context IDs to Host-unique context IDs (a new connection to the
same Host is always remapped to a new Host context). On disconnect, the Host
unbinds all contexts owned by that connection. All backend calls are serialized
through a shared mutex.

**Transport failure separation.** `IpcBackend::send()` distinguishes pre-write
failure (no bytes written → a client-marked `Forward` with no ops) from
post-write failure (request on the wire, response lost → `Reject` + mark
unhealthy). `healthy()` is local state only — no IPC probe.

**TSF DLL fail-open.** When `FUSION_TIP_IPC` is ON, the TSF DLL creates its
`IpcBackend` during `Activate` and makes one bounded connection attempt
(200 ms). If the Host is unreachable, the DLL activates without a link and
keys follow the fail-open ordering below. The client object survives, so a Host that
appears later is reached by the bounded reconnect described under Stage 4B. The
DLL never launches the Host.

**FusionHost.exe startup.** The Host is a standalone executable that must be
started externally before the TSF DLL can connect. From a build directory:

```powershell
<build>\FusionHost.exe
```

The Host computes the default pipe name from the user SID and session ID. The
`--pipe-name <name>` override is for tests only. The Host enters an accept loop
and serves IPC requests until terminated.

**Tests.** `tests/stage4a_ipc.cpp` includes `protocol`, `loopback` and `hostserver`
in every Windows/MSVC build (Mock-only included). `integration` and `relocated`
require the IPC client. `relocated-profile` also requires LibIME.

- `protocol`: serialization round-trip, bounds, trailing byte rejection, malformed input
- `loopback`: real Named Pipe with a CallbackBackend server thread (no Fcitx)
- `hostserver`: real HostServer with a fake Backend that mirrors FcitxBackend admission
  (duplicate bind rejected, every call fails on admission contention) — concurrent
  multi-client bind/send with context remapping and disconnect isolation, transport-failure
  separation (definitely-not-written `Forward` vs uncertain-write `Reject` vs post-write
  `Reject`), `healthy()` performs no IPC (server-side received-frame count), completed
  connection reaping during normal operation, and `stop()`/join shutdown without hanging
- `integration`: full FusionHost.exe + Fcitx backend over IPC. Use the isolated runner
  above. Without `FUSION_STAGE4A_INTEGRATION_PIPE` it skips.

Run with `ctest --test-dir build -R stage4a`.

P0-A/P0-B/P0-D remain OPEN; Host startup/lifecycle belongs to P0-D. Recovery UX, permanent
identifiers, final wire format, timing thresholds, candidate renderer and environment
policy also remain OPEN. The IPC protocol is an engineering constant, not a frozen wire
format.

## Stage 4B — Host failure, reconnect, semantic readiness, incarnation fencing

Stage 4B makes the D072 §13 reconnect ladder reachable on the Stage 4A product path and
gives Host incarnations a concrete, testable identity. It changes no Fcitx/LibIME semantics
and adds no second ledger: ownership, uncertainty, ordering and accountings stay in the
existing `FusionCore` ledger.

**Identity.** `HostServer` owns one incarnation identity per Host process/instance
(a PoC engineering value from process id + monotonic clock + a process-local sequence; 0 is
reserved for "no incarnation"). The Hello response publishes it and every Host response
payload is prefixed with it (`[8 bytes: host_incarnation]`, `protocol_version` raised to 2 in Stage 4B, 3 in Stage 5, 4 at the Stage 5 closure, and subsequently through 14). The
client refuses a response whose incarnation is not the one its connection established, and
`LinkStatus` exposes `{state, host_incarnation, connection_generation}` — the two causal
distinctions D072 §11 already named.

**The ladder is explicit.** `LinkState` is `Disconnected` → `Connected` (transport up,
handshake incomplete) → `Established` (protocol and incarnation known). "Semantic ready" is
a further, per-context condition: the context binding must belong to the current
incarnation *and* connection generation, because the Host unbinds every context of a
dropped connection and remaps a new connection to new Host context ids.

**Bounded reconnect.** `IpcBackend::ensure_link` is idempotent, bounded (transport connect
plus one Hello round trip, 200 ms engineering constant) and performs no I/O when already
established; it never reuses a connection across an establishment. It is driven from the
existing key/context path (`SemanticController::begin_real_key`,
`resolve_or_create_entry`) — no background thread and no busy loop. A Host that is not
running fails the transport open. A failed reconnect or rebind follows the existing
fail-open rules. Because the DLL keeps its client object even when the Host is
unreachable at `Activate`, a Host started later is reached without switching the IME.

**Fencing and preserved responsibility.** On an incarnation or connection-generation move
the controller fences the previous incarnation's Host-provided semantic projection
(`buffer_`, `state_dependency_`, a deferred reset intent) and re-binds the context;
ownership/uncertainty accounting and the never-issued materialization queue are
deliberately *not* cleared, and the Core ledger (`prior_pending`, `consumed_state_`,
`probe_pass`) still prevents an effect from overtaking unresolved prior work. A request
whose execution certainty is unknown stays `Reject`/cancelled with an explicit terminal and
is never replayed; an indeterminate effect is never converted into ordinary PASS. Unresolved
P0-A/P0-B recovery is therefore preserved and observable, not resolved.

**Host loss during composition.** A provably unwritten request carries a local transport
mark. The printable fallback still runs first. An engine Forward preserves the composition.
On fail-open, synchronous cleanup removes the stale preedit before native pass. If cleanup
is deferred, the TIP inserts a queued character once at the selection after cleanup.
Application termination of the composition before that session cancels the queued character.
Enter and Tab are eaten if cleanup still blocks them. On a connection or incarnation change,
the TIP dispatches to the new engine only after the stale composition has ended.

**Diagnostics.** With TSF diagnostics enabled, the shell emits one `LINK` diagnostic per observed link transition
(state, incarnation, connection generation, semantic readiness, route), so disconnect,
reconnect and rebind are visible in `%LOCALAPPDATA%\fusion-tsf\`.

**Tests.** `tests/stage4b_reconnect.cpp` drives the real product classes (`IpcBackend` +
`HostServer` + the Stage 2.5/3C `SemanticController`) against a deterministic Host-side test
double, so every mode builds and runs in the Mock-only build too:

- `link`: the state ladder (including "transport connected but not established"), bounded
  `ensure_link`, idempotence without I/O, and the preserved definitely-not-written `Forward`
  boundary
- `failover`: Host death while idle, an observable loss, restart, bounded reconnect, a new
  incarnation, rebind and working new input
- `cycles`: four Host loss/restart cycles — distinct incarnations, exactly one connection
  generation per establishment, no context reuse inside a Host, no leaked handles, no replay
- `fencing`: a result stamped with a foreign incarnation and a response without an envelope
  are both refused deterministically, while a correct round trip on a fresh connection is
  accepted and the refused stimulus is never reissued
- `contexts`: isolation across an incarnation change; a context that has not re-established
  its binding cannot reach the new Host or affect another context
- `semantic`: stale STATE from the dead incarnation cannot become current STATE for the new
  one, owned/uncertain accounting survives, an effect cannot overtake unresolved prior STATE,
  a deferred action of the dead incarnation is not replayed, and an unresolved EFFECT is not
  converted into PASS or re-materialized

Run with `ctest --test-dir build -R stage4b`.

P0-A/P0-B/P0-D remain OPEN. Stage 4B deliberately does not choose the final user-visible
recovery policy: a composition that the dead incarnation had already materialized in the
document is left in place (recovery representation/UX is P0-B), and the exact
reconnect/readiness numbers remain engineering constants.

## Stage 4C — TSF lifecycle wiring and context reconciliation

Stage 4C wires the real TSF lifecycle to the Fusion context boundary (D072 §25 item 3). It adds no
engine, ledger or recovery policy: `src/tsf/lifecycle.hpp` states what one lifecycle event obliges the
shell to do with a Fusion context, and the sinks in `src/tsf/service.cpp` apply it.

**Obligation table (evidence-bounded).** Only *teardown* events end a Fusion context — `Deactivate`,
`OnPopContext`, `OnUninitDocumentMgr`. An external `OnCompositionTerminated` reconciles the projection
and settles queued/pending work but keeps the context identity and Host binding. Document focus,
thread foreground and a context push coalesce entry work on the reset window. A pending reset
runs before the entry exchange. For a document without a binding, an all-zero binding in
the exchange reports a visit for display only. It consumes no context slot. Focus uses cached
scope and compartment facts without requesting an edit session. A key arriving first takes that work in T or K even if posting failed.
Neither focus nor entry ends composition or advances an epoch. Focus loss hides
and focus must not silently become discontinuity policy. Since Stage 5 a focus-loss event additionally hides
a displayed candidate *presentation* — that is presentation only: no Host unbind, no incarnation advance, no
projection or semantic-state discard, and a later admitted dispatch may re-present. Whether push/pop and
transitory contexts constitute a discontinuity remains **UNFROZEN** (§9/§18).

**Teardown reconciliation.** Every context teardown now (a) computes what is still unresolved (owned
keys, unsettled or uncertain EFFECTs, owned callbacks never issued to the document), (b) fences the
ledger to explicit terminals and unbinds the Host context, (c) bumps the entry generation so late edit
sessions and pumps can no longer match, and (d) emits one `CONTEXT_TEARDOWN` audit record naming the
counts, the resulting terminal dispositions and a session-level tally of teardowns that had to record
unresolved responsibility. It deliberately chooses no user-visible recovery: that stays P0-A/P0-B. An
external composition termination reports the same accounting in `COMPOSITION_TERMINATED`.

**Document-manager destruction** reclaims entries recorded against that document manager *and*, for
entries created while their context was not the focused top context (no recorded document manager), asks
the live context through `ITfContext::GetDocumentMgr`, so destruction cannot leave a semantically live
Fusion context and Host binding behind. A failed or foreign lookup keeps the previous behaviour.

**Tests.** `tests/tsf_lifecycle.cpp` asserts transitions, not callbacks: the obligation table; a clean
teardown; an unresolved teardown (unknown execution certainty retained as an explicit indeterminate
terminal, never-issued work reaching an explicit no-effect terminal, a late result for a destroyed context
fenced as `Stale`); external termination (projection cleared, queue drained explicitly, an applied EFFECT
never undone, identity and binding preserved, the context still usable); identity preserved across focus,
thread-foreground, push and document creation; and cross-context isolation (tearing one context down
cannot rebind, mutate or admit work for another).

Run with `ctest --test-dir build -R tsf_lifecycle`.

P0-A/P0-B/P0-D remain OPEN. Stage 4C does not decide the user-visible disposition of work that a teardown
had to leave unresolved, and does not freeze whether push/pop or transitory contexts constitute a
semantic discontinuity.

## Stage 5 — Candidate page projection and a first non-key candidate action

Stage 5 closes the loop between the engine's candidate list and the Windows client on the real Stage 4A/4B
product path. It adds no engine, ledger or recovery policy and chooses no final presentation authority: it
projects the engine's *current candidate page* across the existing IPC and turns a pointer hit back into an
explicit **non-key** candidate action.

**Projection is STATE, not a second ledger.** `Backend::send` now always appends one `CandidateSnapshot`
operation whose payload is a `CandidatePage` (`src/fcitx/candidate_projection.cpp::project_candidate_page`,
called from `observe_candidate_page`): labelled
entries that stay index-aligned with `CandidateList::candidate(i)`, a page-local cursor, the canonical
`PageableCandidateList` pager truth, and a `truncated` bound flag. When a transport bound truncates the page
to a retained prefix, the producer normalizes the engine cursor against the retained entries
(`CandidatePage::normalize_cursor_to_retained_prefix`): a still-valid cursor is preserved, a cursor whose
entry was dropped becomes no-highlight (-1), no different candidate is ever highlighted in its place, and the
engine's own cursor is not touched. Display fields pass through Fcitx's own
`Instance::outputFilter` before flattening — label, text and comment each, the same per-field call the mature
classic-ui panel display path makes (`src/ui/classic/inputwindow.cpp` at the pinned revision): candidate
display data stays Fcitx-defined (D082), Windows adds no second filtering authority and nothing is filtered
twice. Fcitx has no explicit hide signal, so the
snapshot of an *empty* candidate slot is the authoritative close. The controller records that projection as
display text on `SemanticDecision::page`; it never owns a Core record and is never a second copy of semantic
state. `SemanticController::displayed_page()` is the current projection.

**Actions are explicit stimuli, never a simulated key.** `BackendStimulus::Type` gained
`SelectCandidate`/`PageNext`/`PagePrev` with a page-local `candidate_index` (and `keysym`/`modifiers` stay
zero). `SemanticController::begin_candidate_action` reuses the exact admission, batch-validation, ordered
Core-record and incarnation/connection fencing of a real key dispatch, so a selection commits and its EFFECT
is ordered after the preceding STATE like any other effect. On the Fcitx side the selection calls the
candidate's own `select()` (partial selection rebuilds the list); paging calls the pager and re-reads the
panel. `ipc_protocol` raised `protocol_version` 2→3 for the new payload shape, so a mixed Stage 4B/5 pairing
fails the handshake rather than misparsing; the wire format and numerical bounds stay UNFROZEN (D072 §16, P0 set).

**A stale page is never acted on.** A `PageFence` (session id, binding, stimulus id, host incarnation,
connection generation) records which dispatch produced the displayed page. `begin_candidate_action` refuses
fail-open before dispatch when the fence no longer matches the live link, the index is outside the page the
user was shown, or no page is present; `fence_previous_incarnation`, external composition termination,
context replacement and destroy all drop the projection, so a page can never materialize or fire against a
new context or incarnation.

**In-process surface, refreshed in R75 (D093).** `src/tsf/candidate_view.{hpp,cpp}` (with its
`candidate_view_paint.cpp` and `candidate_view_detail.cpp` translation units) is a non-activating, owned
`WS_POPUP` that paints the projected page and maps a `WM_LBUTTONUP` hit to a page-local index or a pager
request. `candidate_layout.hpp` owns the geometry and half-open hit targets for horizontal, vertical and
automatic-scrolling arrangements, a smaller dotless index measured independently from the user's font
(the single native `kIndexScalePercent` is mirrored, with a test, by the Settings preview), control
placement in the existing pager band or inline beside the first visible row (never adding a row; a
pager band shrinks only as far as needed to fit the work area while keeping both text rows, one
candidate row and the original capacity budget), hidden-row indicators and the shared wrapping rule for
the full-text detail box; the R42 vertical capacity budget is unchanged. Ordinary horizontal panels
add the 4 px scaled outer padding above the first row and below the last (dropped first when the work
area is too short); vertical and scroll panels keep their exact height. The selection block is assembled
from one radius-sized antialiased corner tile mirrored to the four corners plus solid middle
rectangles (equal pixel for pixel to the full rounded rectangle), inset 2 scaled px vertically while
its slot and hit rectangle stay unchanged; the panel outline is drawn last, after all content, so
no element can cover it. The full-text box and the panel share one `paint_surface` sequence: fill
the whole client rectangle with the background, draw all content, then draw the 1 px outline, so
rounded corners are never left unpainted; the outline uses the 8-DIP DWM corner radius scaled by DPI
when rounding is applied, and the separator is inset 5 scaled px (less in a reduced band). The hidden-row bar spans the
whole candidate area between the first column's left edge and the last column's right edge, inside the
existing padding, without touching text or the selection block. The gear is an antialiased solid
silhouette with a transparent centre (body radius 5.2, outer radius 7, hole radius 2.3 and eight
45-degree trapezoid teeth at 96 DPI, scaled by DPI and shrunk as a whole when its cell is smaller);
chevrons use a 1.5 px stroke with half height 4, half width 2 and round joins. The smaller index,
candidate body and comment share the body font's baseline in both the panel and the full-text box.
R77 uses `emoji_runs.hpp` for both wrapping and painting (Unicode 17.0 properties,
from [emoji-data.txt](https://www.unicode.org/Public/17.0.0/ucd/emoji/emoji-data.txt),
with the licence shipped in `licenses/runtime-distribution/licenses/unicode-license.txt`). The per-view `candidate_emoji.cpp` renderer
loads System32 DirectWrite on demand. It shapes a display copy, blends grayscale
coverage of flat colour layers into a premultiplied bitmap, then uses GdiAlphaBlend. In High Contrast it draws the original monochrome
glyph run in the role foreground so faces and keycaps retain their detail.
Ordinary runs stay in GDI. Cache limits are 32 entries and 8 MiB of bitmap data.
Renderer failure keeps the view on GDI. A cluster with no ink or no fit gets a
cached local GDI fallback. Oversized keys bypass the renderer. VS16 only requests
colour for a known emoji. The standalone white flag uses Segoe UI Symbol
for GDI fallback and in High Contrast. Regional pairs can appear as foreground letters.
Shared private GDI helpers
(`ScopedBrush`, `ScopedPen`, `fill_rect`, `draw_surface_outline`, `paint_surface`) live once in
`candidate_view_internal.hpp`. `candidate_palette.{hpp,cpp}` owns light/dark, system accent, High
Contrast and Windows 10/11 fallback colours for both surfaces; palette resolution is split into
reading system values (`read_system_appearance`) and a pure builder (`build_candidate_palette`) so tests
and the PNG renderer can supply synthetic values. For selection blocks on Windows 11, the builder reads
the raw `HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Accent` `AccentPalette` (`REG_BINARY`,
32 bytes, eight RGBA entries ordered Light3, Light2, Light1, base, Dark1, Dark2, Dark3, complement; any
other type or size rejected) and uses Dark1 on the light panel and Light2 on the dark panel; fallbacks
are the DWM `AccentColor` (a valid black accent is still an accent) and then the system highlight pair.
Text on the block (index and comment included) prefers white on the light panel and black on the dark
panel, switching to the other only when the preferred colour has WCAG contrast below 4.5; High Contrast
keeps the system highlight pair unchanged. Displayed index labels go through `display_index`: decimal
digits, one ASCII dot and optional trailing ASCII spaces (the real engine format `"1. "`) render as the
digits alone with the layout's own single gap, while every other label stays byte for byte and the
projection is never mutated; `stage5_real_projection` asserts the engine's real label format.
Drop shadow is kept wherever available except High
Contrast; a window whose DWM rounding was not actually applied paints a square outline. When DWM rounding
is applied to the panel or the full-text box, the DWM seam also sets `DWMWA_BORDER_COLOR` (34) to
`DWMWA_COLOR_NONE` (`0xFFFFFFFE`) so Windows draws no grey ring over our own outline, and sets it to
`DWMWA_COLOR_DEFAULT` (`0xFFFFFFFF`) otherwise and in High Contrast (failures ignored). Theme, accent,
system-colour, High Contrast, DPI, display, work-area and tray-availability notifications refresh
visible surfaces together without changing process-wide state, and a hidden page never reappears from a
notification. A colour-only refresh repaints without moving the window; any geometry or work-area
bounds change resizes and re-places it. The gear and its separator appear only while a live compatible `FusionTray` of the same
installation version, user and session advertises availability and its live window carries the readiness
property; the TIP checks that property in both the availability check and the request, and the tray
ignores requests while not ready or while a session end is pending. A gear press records its target so
releasing elsewhere after the gear disappears cannot become a candidate or pager action. A gear click
bypasses candidate dispatch and sends a private, versioned, payload-free request through the
`TrayBridge` seam, with no process launch, Host contact or protocol change. It owns no semantic state
and no engine; a candidate or pager click reports the index+generation and the service re-validates it
through the same stale-entry fence the edit sessions use before dispatching. `dumpbin /dependents` confirms
the TSF DLL links only Windows system libs plus `GDI32` — never Fcitx or LibIME; the engine stays solely in
`FusionHost.exe`. The caret anchor is resolved inside the read-only probe session from the authoritative
active view of the context itself (`ITfContext::GetActiveView`). On `TS_E_NOLAYOUT`, R46 retains this
context's last good anchor. If no anchor resolves, the TIP defers the page in a hidden window.
A layout change can place that page or move a visible one. R90 admits the first asynchronous read
immediately and coalesces further notifications on the popup's low-priority timer, including those
raised by the read itself. The last notification triggers a fresh check even if the previous anchor
was unchanged. The same visible anchor and owner need no move, repaint or accessibility announcement.
Key placement remains synchronous. Focus loss hides the displayed page in both `OnSetFocus` sinks (document-level and thread
foreground): presentation only, the projected page, incarnation, records and Host binding all survive, and a
normal dispatch after focus returns re-presents. `tests/stage5_candidates.cpp` locks the
presentation-failure/focus invariants at the controller level. This is the first seam only because it needs
no anchor-over-IPC and keeps the Host
headless; D072 §16 renderer placement remains **UNFROZEN** and is not decided here.

**Tests.** `tests/stage5_candidates.cpp` drives the real `SemanticController` real-frontend path against a
deterministic scripted Backend and asserts, without Fcitx/TSF/windows.h, page STATE and placeholder alignment,
select→EFFECT ordered after STATE with zero key identity, paging cursor/pager truth, the out-of-range and
stale-incarnation refusals that must dispatch nothing, truncated-page cursor normalization (inside boundary,
exactly/outside boundary, no-cursor, empty page), and the focus-loss/presentation-failure invariants (hide
only; context identity, binding, records and projection intact)
(`ctest -R stage5_candidates`, Mock-only build too).
`tests/fcitx_candidate_filter.cpp` drives the extracted `project_candidate_page` against the real Fcitx5
engine (the pinned runtime on Windows; on non-Windows builds only when the Fcitx5 development package is
present): projection identity when no consumer is connected, engine-filtered label/text/comment when one is,
and index identity, placeholder slot, cursor and pager truth preserved through filtering — the candidate
display outputFilter contract.
`tests/stage4a_ipc.cpp` extends the protocol tests to the `CandidatePage` round-trip and two new fail-closed
cases (cursor out of range, key stimulus claiming an index) plus the closure preedit/panel round-trip and its fail-closed cases (segments not tiling the text, cursor past the text, unknown format bits), and pins `protocol_version == 4`; its integration
mode adds real-engine evidence: typing `nihao` over the live `FusionHost` projects a non-empty pinyin page
across v3 IPC, and selecting a projected entry commits that entry's own text — proving selection is `select()`,
not a numeric candidate key.

**Stage 5 closure projection (the three accepted closure blockers).**
- *Faithful preedit.* `updatePreeditImpl` no longer flattens `clientPreedit().toString()`: `project_client_preedit`
  applies `Instance::outputFilter` to the InputPanel's own `clientPreedit()` Text (the dbus frontend boundary; the
  engine identity-checks that reference for password masking), normalizes it, and ships the flattened text plus a
  `FormattedPreedit` — segment byte lengths, `TextFormatFlag` bits and the engine byte cursor (-1 hidden; a cursor
  outside the text or inside a code point is shown hidden, the classic-ui rule). On the Windows build the pinyin
  defaults are `ComposingPinyin` with the cursor fixed at the beginning, so the HighLight|Underline segment is what
  shows the engine cursor. The controller rejects a projection that does not tile its text or does not sit on code
  points (CancelledRecovery, never re-interpreted); the TSF edit session maps it with `layout_preedit`
  (`fusion/text_utf16.hpp`: UTF-8 byte → UTF-16 unit, never inside a code point or a surrogate pair), puts the
  composition caret at the engine cursor (end when hidden or absent), and tags segments through
  `GUID_PROP_ATTRIBUTE` — Underline → composition input attribute, HighLight → highlighted attribute; Bold/Italic/
  Strike/DontCommit have no TSF display-attribute meaning and are not mapped. The text service is now an
  `ITfDisplayAttributeProvider` and registers `GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER` (re-run `register.ps1`).
  Attribute failures are presentation-only diagnostics; committed or externally terminated text keeps no styling.
- *Aux/panel.* The same `CandidateSnapshot` STATE now carries the panel rows of the same InputPanel update —
  `aux_up`, `panel_preedit` (server-side `preedit()`), `aux_down` — each through `Instance::outputFilter` and only
  when the InputPanel is not empty (classic-ui `InputWindow::update`). The presentation hides on
  `CandidatePage::panel_empty()` (no non-placeholder candidate and no row text), not on "no candidates": QuickPhrase
  (`;`, auxUp only, zero candidates) and the stroke filter (`` ` ``) stay visible. Candidate actions still need a
  candidate slot. No new identity or counter: the snapshot keeps the dispatch's `PageFence`.
- *Comment.* The renderer paints the already-projected, already-filtered comment after a complete candidate
  text (one space, the classic-ui default) in a secondary color; the slot rect covers the independently
  measured smaller dotless index, text and comment, so the hit index stays `CandidateList::candidate(i)`.
  Past the eight-ideograph cap the cell is ellipsized and the detail box carries the whole displayed string.

P0-A/P0-B/P0-D remain OPEN. Stage 5 does not freeze D072 §16 renderer placement or the wire format, and does not
decide multi-window/fixed-position or full keyboard-candidate UX; `customLabel`, `spaceBetweenComment`,
`overlayMessage` and the other deferred capabilities stay as recorded in the controller's §25 disposition.

## Stage 6 WP4 — packaging and lifecycle

The packaged Host has no console window (`FusionHost.exe` is a Windows-subsystem binary). The console mode with its
control handler stays available for development and tests through `--console`; a redirected stderr keeps working in
both modes, because the CRT binds stdio to the inherited handle.

Because there is no console, logoff/shutdown reaches the Host through a hidden **top-level** window (a message-only
`HWND_MESSAGE` window receives no session-end broadcast). `WM_QUERYENDSESSION` only answers TRUE: a logoff can still
be cancelled after it (an application asks to save and the user cancels), so nothing stops there. Only
`WM_ENDSESSION` with `wParam` TRUE — the session is really ending — requests the stop and waits, bounded (4 s, the
same bound as the console path), for the ordered shutdown; `WM_ENDSESSION` with `wParam` FALSE does nothing. A named
stop event (`Local\FusionHost-stop-<user SID>-<session id>`, the same user-only DACL as the singleton claim — the
data pipe is the one object that also names the search package, R49/D089) is the second non-console path:
`install.ps1` / `uninstall.ps1` signal it instead of terminating the Host. All
paths only *request* the stop — `main()` remains the single thread that runs `stop()` → `shutdown_backend()` →
Fcitx's own save on instance exit, and the singleton claim is held until the process exits.

The package is a zip whose root maps onto the installed version directory `C:\Program Files\Fcitx5 Fusion\<version>\`:
`bin\` (x64 Host, tray, TSF DLL, `FusionFcitxHost.dll` and native runtime DLLs),
`bin32\FusionTsf.dll` (x86 client), `data\` (fcitx5 + libime data), `lib\libime\`
(`zh_CN.lm`), `tools\` (the existing registration scripts), `install.ps1`, `uninstall.ps1` and `package.json`
(version, source commit, runtime identity, SHA-256 of every file). The shipped
`licenses/runtime-distribution/SOURCE-ACCESS.txt` is rewritten while the package is staged: its addon link is
filled in by `tools/package/source-access.ps1` from the `FUSION_CHINESE_ADDONS_COMMIT` the
runtime checkout was verified against, and packaging refuses a staged copy that still carries the
token or does not link that revision, so the notice, the link and the manifest record cannot name
three different commits. Fcitx resolves its data from the parent of the
directory that holds `Fcitx5Utils.dll`, which must therefore be named `bin`; the Host DLLs sit beside its executable.
`install.ps1` copies to the version directory, registers the x86 class with
SysWOW64 regsvr32 and the x64 DLL with System32 regsvr32, both by full path,
then checks both machine and effective registrations. Rerun setup to repair
a partial registration. Per-user overrides are reported and left alone.
Setup creates or
updates the per-user Host logon task (interactive token, limited run level, normal priority at level 5, no execution time limit, no second instance)
and starts the Host for the current user. An upgrade asks only this user's Host in this session
under the product directory to exit, waiting up to 20 seconds without forcing it.
Other Hosts and unreadable paths are logged and left alone. Before the first copy attempt,
failure triggers recovery of just the components setup stopped, Host before tray, via
their existing limited interactive tasks. If setup cannot confirm recovery, save work,
sign out and back in and retry. Once copying begins there is no rollback. Retry setup
to repair a partial installation. A successful upgrade installs a new directory, re-points
registration and task, and leaves an old directory that is still locked by running applications for a later run.
Uninstall removes the x86 class before x64 and shared state, only for machine
registrations inside the install root. The cleanup checks both module types and
requires exclusive write access to every present TIP DLL before removing a version.
An unreadable holder can therefore keep a folder even without a name in the notice.
`uninstall.ps1` stops the Host orderly, deletes the task and removes the version directories it can.
`%APPDATA%\Fcitx5` is kept unless `-RemoveUserData` is given. Both scripts set a step name before every phase and
print `INSTALL FAILED at step '<x>': <message>` (or `UNINSTALL FAILED …`) with the script position before exiting 1,
and both accept `-TranscriptPath <file>` so the whole run — including the part that only runs elevated — writes its own
log. A version directory that a process still holds is kept and reported, never force-deleted; a `.ps1` call is checked
with `$?`/`try`/`catch`, never with `$LASTEXITCODE` (a script call does not set it unless the callee calls `exit`).

Settings and the Host check the exact IPC protocol version during Hello. Protocol 14 carries the commit placement described under [Paired punctuation](#paired-punctuation). Sign out after upgrading to unload older TIPs. Protocol 14 supports Settings API 1 through 7. API 7 adds a status-only reply to an empty save-personal-data request for live backup. It also adds learned word search and edits (0x35–0x38). The Host lists and edits through the pinned pinyin addon on the engine thread. A page cursor detects changes to the ordered results between requests. Quick phrases require 5. API 6 adds configuration trees for application overrides and the session-only recent list. Only the application policy SetConfig takes Expected and Next trees. A stale baseline returns Conflict without changing any rule. The Host migrates ActiveByDefault to Chinese before recording the one-time marker in conf/fusion-application-state.conf. Relaunch components from the same build after upgrading.

**Personal backup and restore (R82, D097).** A manual backup uses API 7 to save and snapshot learned data
on the engine thread. Only a restore uses the restart mutex,
marker, `Stop-FusionHostOrderly` and logon task from the package. It never calls the restart
script's force fallback. The user confirms loss of any uncommitted reading. A startup timeout
leaves recovery pending. A later healthy reply allows keeping that completed swap. On a failed stop
Settings attempts the guarded task start again. Only after a verified stop can Settings replay the selected groups from
the automatic backup. See [Settings](../src/settings-winui3/README.md#personal-backup-and-restore)
for file handling and the isolated tests.

**Windows release versions.** [`VERSION`](../VERSION) starts at `0.1.0`. Versions in the `0.x` series are for pre-1.0 testing. Increment the patch for each owner-test release and the minor version for a notable feature set. The first public release is `1.0.0`. Tag an owner-test release `v<version>`, mark it as a GitHub pre-release, and title it `Fusion for Windows <version>（测试版）`. Publish only `fusion-windows-<version>-setup.exe` and keep `fusion-windows-<version>.zip` locally as evidence. The package manifest, versioned install directory, installer display version and Settings diagnostics use `<version>+<short commit>` as the build identity. Earlier `owner-test-0.0.0-winui3+…` tags retain their original names.

**The single EXE installer.** `fusion-windows-<version>-setup.exe` is the distribution entry point: the user downloads it and
runs it, with no unzip and no script. It is an NSIS 3 wrapper around the package above and adds nothing to the install
lifecycle — it unpacks the package into a temporary directory, runs that package's own `install.ps1` (so the manifest
check, the orderly stop, the version directory, the TIP registration, the logon tasks, the tray and Start Menu entries
and the user-data policy are the ones already described here), and then writes the Windows Add/Remove entry
(`Fusion 输入法`, `DisplayVersion`, `DisplayIcon`, `UninstallString`, `EstimatedSize`, `NoModify`/`NoRepair`). Its
uninstaller runs the package's `uninstall.ps1` and removes that entry only after it succeeded. The wizard is Chinese,
needs administrator rights for the same reason `install.ps1` does, and prints the real version on both the welcome and
the finish page; the Host it starts is the logon task's — interactive, `RunLevel Limited` — so it never inherits the
installer's administrator token. Both halves report failure as failure: a non-zero exit from `install.ps1` aborts the
wizard with the exit code and the transcript path (`%LOCALAPPDATA%\fusion-installer\`), and a failed uninstall leaves
the entry in place for a retry. Re-running the EXE is the repair path; it recognises an installed version and either
re-applies it or upgrades through the existing stop-then-install order.
Setup creates **Fusion 设置** and **重启输入法后台** in the Fusion Start menu folder before
removing the two former English links. Uninstall recognizes both sets and leaves unrelated files alone.
The shell writes an ASCII staging name under the version directory so the menu names
do not depend on the system code page. Run the standalone NSIS notice checks separately
from the isolated runner in Windows PowerShell 5.1 with
`tools/package/tests/installer-notices.tests.ps1 -WorkRoot $env:TEMP -MakeNsis 'C:\Program Files (x86)\NSIS\makensis.exe'`.

Both halves run those scripts through the **native 64-bit Windows PowerShell** (`$WINDIR\Sysnative\…`; an NSIS
installer is a 32-bit process, so `$SYSDIR` is redirected to SysWOW64 and would give the 32-bit shell, hence
`Program Files (x86)`, the WOW64 registry view and the 32-bit `regsvr32`). The Host, tray and Settings stay x64.
Both NSIS startup callbacks call `ImmDisableIME(-1)` before showing any UI to avoid loading
the x86 TIP in setup itself. This is best effort and does not affect other applications.
The installer refuses 32-bit Windows. After a successful uninstall the uninstaller
deletes itself from the install root and then removes that root only if it is empty.
When the folder remains, it shows the path for manual cleanup after a restart.
Nothing is scheduled for deletion, so a reinstall before restart is safe.

Both halves also set the **working directory to an empty directory** before starting PowerShell, never `$PLUGINSDIR`:
NSIS unpacks its own plug-ins there, including a native `System.dll`, and `Add-Type` in `host-state.ps1` resolves the
default reference `System.dll` against the working directory first — the owner's first install with `+c2a5ee1` died
exactly there, with `SOURCE_CODE_ERROR` and "not a valid assembly", before `install.ps1` could write a line.

**Build the WinUI owner-test package.** From a clean checkout in an x64 Visual
Studio Developer PowerShell with MSVC, the Windows SDK, CMake and Ninja on
PATH, choose a fresh, short build work root and run these commands from the
repository root. The work root may be under the Windows user profile. A short
root helps keep vcpkg's nested build and install paths within toolchain limits. Use Windows
PowerShell 5.1 for the packaging scripts. Set the vcpkg binary source to
`clear` in this shell so restored binaries cannot carry another work root into
the exact package guard.

```powershell
$WorkRoot = '<absolute work root>'
chcp 65001
$env:VCPKG_BINARY_SOURCES = 'clear'
powershell -ExecutionPolicy Bypass -File tools\fcitx\build-native.ps1 -Configuration Release -WorkRoot "$WorkRoot/native" -UseCurrentToolchainEnvironment
cmake -S . -B "$WorkRoot/build-release" -G Ninja -DCMAKE_BUILD_TYPE=Release -DFUSION_WITH_FCITX5=ON "-DFUSION_FCITX5_ROOT=$WorkRoot/native/runtime-release" "-DCMAKE_TOOLCHAIN_FILE=$WorkRoot/native/deps/vcpkg/scripts/buildsystems/vcpkg.cmake"
cmake --build "$WorkRoot/build-release"
```

Build the x86 IPC client as above from the same clean commit. Reconfigure both
builds after changing commits. The guard checks machine types, the numeric file
version, the product version and full source identity against VERSION, HEAD and
the staged manifest. It rejects dynamic VC runtime imports in the x86 DLL.

Publish the Release client using the [WinUI build instructions](../src/settings-winui3/README.md#build-and-test),
with `"$WorkRoot/publish"` as the publish directory. Then assemble the ZIP and EXE
with the same native roots used for the build. Packaging checks the resolved WinUI package versions against the runtime notice inventory. The dictionary catalog is staged at `bin/settings/dictionary-catalog/` and its pinned index hash, repository and release tag are recorded in `package.json`:

```powershell
$Version = (Get-Content -LiteralPath VERSION -Raw).Trim()
powershell -ExecutionPolicy Bypass -File tools\package\build-package.ps1 -BuildDir "$WorkRoot/build-release" -X86Tip "$WorkRoot/client-x86/bin/FusionTsf.dll" -SettingsAppDir "$WorkRoot/publish" -VcpkgRoot "$WorkRoot/native/deps/vcpkg" -UpstreamRoot "$WorkRoot/native/upstream" -OutDir "$WorkRoot/packages"
powershell -ExecutionPolicy Bypass -File tools\installer\build-installer.ps1 -PackageZip "$WorkRoot/packages/fusion-windows-$Version.zip" -OutDir "$WorkRoot/packages" -NsisRoot <nsis 3 directory>
```

`build-installer.ps1` verifies the payload with the package's own `install.ps1 -VerifyOnly` before compressing it,
compiles with `/INPUTCHARSET UTF8` (the wizard strings are Chinese), keeps makensis's verbose log beside the EXE, and
prints the EXE's size and SHA-256. NSIS 3 is not vendored; the EXE is **unsigned**, because signing is still undecided
(U4).

**Owner trial on x64 Windows.** Use the versions of WeCom, Foxit PDF Reader,
Xshell and WPS that run as 32-bit applications. Check Chinese and English input,
candidate selection and placement, Shift switching and closing a document mid-input.
Check Xshell starts in English. Upgrade with WeCom open, check the notice and that
the old directory stays complete, then close it and repeat the upgrade. Check
`host-diagnostics.ps1 -Status` for both views. Repeat typing in Word, Notepad and Firefox.

**Packaged Host recovery (D092).** FusionTray checks every two seconds for an unexpected
exit or a backend fence. It runs `restart-host.ps1` hidden in the current user session.
An exit needs only a start through the logon task. For a fenced Host the script first
requests an orderly stop. After 20 seconds it can force-stop the verified instance,
which can lose learning since the last autosave. Intentional stops suppress recovery.
The task's restart-on-failure setting stays off. Exiting the tray suspends automatic recovery.

The tray counts up to three automatic attempts, including failures. A further trigger
shows one balloon and blocks automatic restart until 30 minutes have passed without an
attempt. The tray then rechecks a pending exit or a still-signalled fence. A new tray
session starts a fresh count. At startup the tray selects Chinese for any Chinese Windows
display language and English otherwise. Use **重启输入法后台** / **Restart FusionHost**
for a Host already absent at tray startup or for manual recovery at the cap.
Manual restarts do not count. Opening the menu also requests the latest application and
its input policy on a worker. This Settings client uses the authenticated pipe and leaves
the submenu disabled without a usable reply. A choice rechecks the Host and the recent
name before a conditional save. A failed write is never replayed.

**Candidate Settings request (R75/D093).** For its ready lifetime in the current user ×
session, `FusionTray` publishes availability with the private registered message from
`include/fusion/tray_settings_request.hpp` and accepts only payload-free requests on the
matching version/user/session-scoped message. A valid request calls the existing
`open_settings()` policy (`settings_window.hpp/.cpp` instance discovery, activation and the
15 s `LaunchGuard`); no second launch path or process is added. Readiness is the live tray window's
`FusionTraySettingsReady-v1` property: it is set when the tray can handle Settings and removed before
any withdrawal broadcast, and the tray ignores requests while not ready or while a session end is
pending. Tray exit and a pending session end withdraw availability, so the candidate window drops the
gear and separator.
With no compatible tray, the TIP shows no gear and never launches a process or contacts the
Host for Settings.

**Local evidence.** Automatic attempts, skipped triggers and the cap are recorded in
`%LOCALAPPDATA%\fusion-tray\recovery.log` even with diagnostics off. This technical log
rotates at 256 KiB with one previous file. **打开日志文件夹** / **Open log folder**
opens the separate `%LOCALAPPDATA%\fusion-host` directory. With `FUSION_HOST_DIAGNOSTICS=1`,
`fusion-host-<pid>.log` recreates at 2 MiB (five newest files kept). A separate
`fusion-summary-host-<pid>.log` records latency windows and sends taking at least
50 ms, without application names. It stops appending at 2 MiB and keeps the
20 newest summary files. Delete both sets after measurement. On a name collision, both TIP and Host
summaries take the first free suffix before `.log` (`-2`, `-3`, …), including
TIP overrides. Treat each file as a separate process lifetime. Suffixed Host
files count toward the same 20-file limit. With diagnostics
enabled, automatic recovery of an unhealthy Host can write a full memory dump before
signalling stop, only when the log's startup time matches that process. Manual restarts
and exits produce no automatic dump. The two newest dumps are kept. **Never upload
dumps. They can contain recently typed text.** Uninstall leaves recovery logs and dumps in place.

Known limits at this scope: an old version directory stays locked until the applications that loaded its DLL exit;
the task, the pipe, the claim and the stop event are all
single user × session, so a machine with several interactive users needs the install per user; and the installer is
unsigned — signing and the distribution channel are still undecided (U4), and no MSI is produced.

## Paired punctuation

The Host looks up the normalized client executable once per binding in
`src/fcitx/application_policy.hpp`. With pairing enabled, Notepad and Word receive a UTF-8
byte offset (CommitText tag 2). The TIP converts it to UTF-16 and sets the selection during
the insertion edit. A refusal leaves the text in place and contributes to the diagnostic
summary `EFFECT_HOST_MODIFIED reason=commit-caret`.

VS Code and Foxit PDF Reader use tag 3, as do WPS Writer and WeCom in their listed focused
window classes. Entry returns an optional length-prefixed class requirement for this route.
An empty requirement means the executable suffices. For a required class the TIP checks the
focused window on its own thread at every dispatch, including candidate clicks. Bit 7 of
the preceding-input byte carries the match. A tab change needs no new entry.

Tag 3 inserts at the end. A successful write (AppliedReadback) and accepted settlement
allow one extended Left. A readback mismatch or refused selection is still recorded but
does not veto the motion. The TIP checks the current TSF context, focus,
foreground, required class, queue and composition on its own message window. With a modifier
held it checks again on a timer for up to 1000 ms from settlement. A new press, focus change
or new work cancels the request. Both directions check the current thread's pending keyboard
input (the high word of GetQueueStatus for QS_KEY) just before sending. This cannot
see another thread's queue, keys already removed or future input. Windows cannot bind
SendInput to a window. Focus can change after the final check.

Protocol 14 keeps the placement in the two low bits. Bit 2 adds the shared module's
passOverMark result before any caret offset. Bit 3 identifies a module-confirmed pair
with a caret. Settings API remains 7.

- In Notepad and Word a matching next mark and empty selection allow a selection-only
  edit. Otherwise the original commit runs. Only a fresh pair permits a synchronous,
  non-mutating read/write Backspace probe. Dispatch checks the selection and both marks
  again, deleting the pair or applying ordinary Backspace in one edit. A refused edit
  after a claim is counted and never queued.
- For the four motion clients, a complete Left starts tracking just the closing mark
  and the number of intervening characters. A matching Right stays at the FIFO head
  while waiting. Only a selection or a different character contradicts the
  prediction and makes a same-key quote open a new pair on the first check.
  A reported end, like unavailable text, still permits Right for a tracked pair.
  Once Right is armed, interruption or refusal writes just the closing mark through
  normal recovery. A missed mouse move can leave the mark missing at the end.
  Engine-owned navigation and a standalone Shift toggle with a genuine reply
  preserve tracking, even when the engine forwards the release. Native navigation,
  other shortcuts, resets, link changes and uncertain character boundaries end it.
- A closing candidate consumes its selection gesture. The TIP clears its own preedit
  and verifies that the composition ended and the selection collapsed at that site.
  Only the empty reset already satisfied by that cleanup can trail a waiting Right.
  The effect and reset still settle separately in FIFO order.
- A marked down/up batch is sent once. Zero accepted events leaves the text path in
  charge. One accepted event gets a single release-only repair, even if that repair
  fails. No press is repeated. If the application drops the marker, the TIP also
  recognizes the first non-repeated extended press of the accepted arrow in the
  same context and focus. Tests and dispatch of that press and its release pass
  through without ending the pair. Release, another press, a focus or context
  change, a new motion or 1000 ms ends the expectation. A marker remains valid
  independently. PAIR_MOTION reports only the outcome and skip reason.
  With diagnostics enabled, PAIR_CHECK records the first check once per close
  (match, end, other, selection or unknown).

All other clients, including unknown identities and unmatched classes, receive single marks.
The Host uses the punctuation addon's own per-context and per-key state for alternating quotes.
The addon clears it on `InputContextReset`. Restoration needs surrounding text, which this
frontend does not advertise. The TIP never probes the caret to choose a route.

## R76 — Windows input indicator (taskbar mode item)

Authority: `fusion-controller` `docs/windows-input-indicator.md` (D094, D072, D084 U6,
D089, D092). The display has no click action. Registration and guarded legacy cleanup are described above.

**Wire v14 (C++ and C#).** Entry starts with separate admission and display bytes. The Host
uses the connection process and window facts to decide the visit. It applies changes through
Fcitx without sending a key. The TIP passes a category (digit, other or none) with the next
non-modifier key. The punctuation module decides its effect. Idle digits remain application-owned.
SendResponse byte 40 carries disposition in bits 0–1 and optional admission in bits 2–3.
`BindResponse` is 2 bytes (`[acceptance byte][mode byte]`, refusal mode = 0). `SendResponse`
(`BackendBatch` fixed header byte 41) packs legacy `context_was_active` in bit 0 and an
unsigned 7-bit mode code in bits 1–7 (`input_mode_bits_mask = 0x7F`). Mode codes are
0 unknown, 1 inactive, 2 active shuangpin, 3 active pinyin, 4 other active; higher codes
are reserved (full byte on Bind, seven bits on Send) and displayed as unknown
(BrandOnly). `InputModeCode` and `classify_input_mode` are defined once in
`include/fusion/backend.hpp` and used by both Host and TIP; classification rejects empty names, then tests the active
flag before the method name because an inactive (off-slot) method can still be named
`pinyin`/`shuangpin`. Both `IpcBackend` and `FcitxBackend` implement `bind_with_mode`
(the base class default calls `bind` and returns mode 0 so existing fake backends compile
unchanged), and `IpcBackend::bind` / `FcitxBackend::bind` delegate to it. Mode is sampled on
the engine thread for that context *before* repeat suppression at activation (after bind)
and on every accepted dispatch (key including forward/modifier release, and candidate
action), and returned with that call's result. Indicator mode never consumes the
`ENGINE_STATE` queue, never changes `context_was_active` or `CachedMode` (R44/R53/R71) and
never changes R52 log sampling/suppression/history or Reset/Unbind replies. There is no
background probe or method string on the wire. Entry supplies a new sample without a display RPC.

**Per-binding samples (`SemanticController`).** `semantic.cpp/.hpp` stores a `ModeSample`
(mode, backend session id, `Binding`, stimulus id (0 for bind), Host incarnation,
connection generation) plus a monotonically increasing `mode_epoch_` fence and a
refusal/link-loss latch. Bind records a bind sample (refusal latches `英`); rebind in
`ensure_semantic_ready` replaces the sample only when link incarnation/generation did not
move during rebind; accepted real (non-transport, non-Reject) dispatch replies record a
sample only if binding, session, stimulus, link incarnation/generation and `mode_epoch_`
all still match after any re-entrant callback and stimulus is not older than the stored
sample. Invalid/transport-generated/Reject results invalidate via the existing reset path.
Samples are discarded on link loss, incarnation fence, executed backend reset, context
replace (which then binds fresh) and destroy; dropped releases (not admitted) leave the last
observation untouched. `indicator_mode_view()` performs local reads only (link atomics,
cached session id, `healthy()` local flag) and never dials, binds or probes the Host. Its
output is read *only* by Display: key admission, T/K answers, routing, modifier admission,
composition, recovery and `engine_has_work_for` never read it, and `context_was_active` is
independent of the displayed glyph (an active non-pinyin/shuangpin method or an inactive
off-slot can diverge). The display itself initiates no queries.

**Pure display decision (`src/tsf/input_indicator_decision.hpp`).**
`decide_indicator_glyph(const IndicatorDisplayInput&)` is a pure function applying the
design table in strict order, after resolving focus:
1. Another IME selected / Fusion deactivated (`fusion_active == false`) → `Withdraw`.
2. Observed Ctrl+Space close (`keyboard_open == false`, including before the first key) →
   `English` (`英`); reopen recomputes from the still-valid current sample (never forces
   activation or guesses a toggle).
3. Host absent/restarting/incompatible/link lost (`host_link_established == false`) →
   `English` once disconnection/refusal is observed (idle failure may surface on next
   normal operation); recovery comes only from a new accepted bind/sample.
4. Sensitive/password scope (cached `InputScopeClass::Sensitive` only; `Unknown` InputScope
   is not treated as password), keyboard disabled, empty context or missing context →
   `English` once the block is known.
5. Eligible context without a sample yet (lazy context awaiting ordinary bind, or
   BrandOnly/unknown observation including active unsupported method `mode 4` and
   reserved codes `> 4`) → `BrandOnly` until known.
6. Inactive sample (including Shift to English, even when the off-slot is named pinyin or
   shuangpin) → `English`, updated on the actual reply.
7. Active shuangpin / full pinyin (including Shift back) → `Shuangpin` (`双`) / `Pinyin`
   (`拼`); dropped release keeps the prior observation.

`BrandOnly` renders the static monochrome brand F (`IDI_FUSION_BRAND`) with neutral
accessible text `L"Fusion 输入法"` rather than claiming a mode glyph.

**Language-bar item and lifetime (`src/tsf/input_indicator.{hpp,cpp}`).**
Implements `ITfLangBarItemButton` and `ITfSource` for `GUID_LBI_INPUTMODE`
(`{2C77A81E-41CC-4178-A3A7-5F8A987568E6}`, declared in `<ctffunc.h>` and resolved from
`uuid.lib`, which `FusionTsf` already links). `GetInfo` sets `guidItem` =
`GUID_LBI_INPUTMODE`, `clsidService` = Fusion CLSID, `dwStyle` = `TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY`
and `szDescription` = `L"Fusion 输入法"`. Status is zero even during AddItem. Accessible text and tooltip come from
`GetText`/`GetTooltipString` (independent `SysAllocString` BSTRs): `Fusion 输入法（双）`,
`Fusion 输入法（拼）`, `Fusion 输入法（英）` for the three mode glyphs and neutral
`Fusion 输入法` for `BrandOnly`/`Withdraw`. `OnClick`, `InitMenu`, `OnMenuSelect` and
`Show` are inert `S_OK` no-ops (Windows keeps its own switcher).

`InputIndicatorController` mounts the item at `Activate` *after* U6
`declare_keyboard_open("activation")` and existing sinks, and tears it down first in
`Deactivate` and `~TextService`. U6 still declares open once at activation and once per new
document manager; Display never writes open/close or conversion compartments, never opens
an edit session and never requests text. `service.cpp` `refresh_input_indicator()` only
projects facts on focus/open-close/key/release/candidate-action notifications (and
observed `note_openclose_change`): resolves focus via `GetFocus`→`GetTop`→`find_entry`
(lookup only, never creates lazy entries or binds), reads cached `openclose_state_` and
`entry->input_scope`, reads `keyboard_disabled`/`empty_context` compartment `GetValue`
flags directly without `InputScopeProbe`, and uses `entry->semantic.indicator_mode_view()`
or the current connection's display sample for an unbound visit.

Notifications and icon resources:
- Notifies the advised `ITfLangBarItemSink` via `OnUpdate` once per effective rendering
  change and zero times for identical state. After `AddItem` (where the shell already read
  initial icon/text) no redundant `OnUpdate` is sent. Glyph changes send
  `TF_LBI_ICON | TF_LBI_TEXT | TF_LBI_TOOLTIP`; visual-only changes (taskbar theme, HC or DPI pixels while
  glyph unchanged) send `TF_LBI_ICON`. Non-HC system foreground/background changes are not
  part of the rendering signature, so they emit zero notifications.
- Visual resources are re-evaluated during projection and on the next `GetIcon` request.
  A DWORD SystemUsesLightTheme of 1 selects dark glyphs, otherwise white. No theme, DPI, runtime or
  process-wide library state is changed; candidate-window colours, ownership, tray
  signalling and lifetime are never shared with the mode provider.
- `GetIcon` returns an independent caller-owned `HICON` on every call (caller calls
  `DestroyIcon`), never a `LR_SHARED`/cached handle. Size maps shell small-icon DPI
  (`MulDiv(16, dpi, 96)` clamped to 16..48): 96/120/144/168/192/240/288 DPI →
  16/20/24/28/32/40/48 px. Default glyphs load embedded 32-bit alpha ICO families (original
  artwork from step b). In High Contrast, dynamic glyphs (双/拼/英) are recolored to system
  `COLOR_WINDOWTEXT` foreground on `COLOR_WINDOW` background using the white glyph’s
  alpha coverage into a fresh DIB; `BrandOnly` uses the static monochrome brand F (black
  F on white tile, verified legible in both HC polarities). An icon failure returns
  `E_FAIL` with `*phIcon == nullptr` so Windows draws its system fallback.
- Partial startup, `Withdraw` (another IME selected — item is removed via `RemoveItem` and
  never covers another IME), `Deactivate`, teardown and re-entrant callbacks all unadvise,
  remove and release, break sink references and discard pending notifications. The COM
  item holds only `shared_ptr<InputIndicatorSharedState>` (never a raw controller pointer);
  teardown sets `alive = false` and clears callbacks before releasing references, so a late
  shell `GetIcon` or `OnClick` on a still-held reference is safe. `flush_update()` holds a
  `ComRef` on the sink across `OnUpdate` (safe against re-entrant `UnadviseSink` or
  `deactivate()`), prevents nested `OnUpdate` (`in_update_`), tracks `sink_generation` so a
  newly advised sink syncs once, and converges re-entrant real `project()` changes with at
  most a bounded pass count; mount/unmount re-entry is guarded by `changing_mount_`.
- Failures never block activation, typing or deactivation. At most one opt-in diagnostic
  line per failed activation lifetime is emitted through `diag::diagf("INPUT_INDICATOR",
  "failed reason=%s", fixed_literal)` (only fixed literals such as `no-langbar-mgr`,
  `add-item-failed`, `icon-load-failed`, `notify-failed`, `remove-item-failed`), with no key,
  candidate, document, conversion or method text.

**Tests.** `r76_wire_modes` (wire v14 round-trip, bounds, codes and legacy bit semantics),
`r76_indicator_display` (all mode codes 0..127 table mapping and priority, sample identity,
rebind/reset/link invalidation, dropped release, `context_was_active` independence and
zero engine queries across focus churn), `r76_input_indicator` (item contract, accessible
text, independent icons, 7 DPI sizes, HC polarities and brand contrast, notifications,
Withdraw, visual re-eval, injected AddItem/icon/notify/RemoveItem failures with ≤1 real
opt-in log line per failed lifetime audited in file, sink disconnect/re-advise, re-entrant
GetIcon/GetText/Unadvise/Deactivate/project, and 50 activation/deactivation cycles with exact
COM sink/manager refs and USER/GDI resource baseline equality), and `r76_registration`
(injected fake TSF/profile/category/registry seams asserting exact `Fusion 输入法` labels,
CLSID/profile GUIDs, brand icon path + `cchFile` + index 0, 0804-only registration and
`EnableLanguageProfile`, exact 4 categories and symmetric removal including partial failure,
and read-only `PrivateExtractIconsW` index-0 brand lookup at 16/20/24/28/32/40/48 px in
`FusionTsf.dll`). None of these tests registers anything, touches real TSF managers or
alters the machine's language list or registry.
