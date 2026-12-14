# Board integration tests

UI usability tests use isolated config/state paths and virtual endpoints.
With a candidate in `/tmp/board`, run each stage after implementing it:

```sh
export PIPEMIXER_BINARY=/tmp/board/pipemixer
python3 /tmp/board/board_usability.py --stage help
python3 /tmp/board/board_usability.py --stage status
python3 /tmp/board/board_usability.py --stage layout
python3 /tmp/board/board_usability.py --stage anchor
# Or --stage all for the complete flow.
```

They observe actual PTY cells and check configured/unbound keys, docked help
with normal main-view input and menu selection, responsive notification-history/details footer hints,
their F7/F8 remaps and removal after unbinding, continued WAV recording, stalled-worker response,
centered-menu mouse hitboxes, visible narrow tabs, 1x1 through 160x30 resizing,
and complete Chinese labels. The anchor stage checks device/monitor/diagnostics/
effect/fade/history-source popup placement in the main view and routing matrix,
actual mouse picking, dynamic row replacement, missing/recreated sources,
single-node and ambiguous groups, and centered global panels. Keep existing
board layouts stable while checking the original-object invariants. Monitor
tests read their automatically created
name and can coexist with an existing monitor1. For a reproducible crash, the
PTY harness supports `PIPEMIXER_TUI_DEBUGGER=/path/to/gdb` and writes its debugger
log to `/tmp/board/ui-backtrace.log`.

The native menu-cell test exercises CJK clipping, reverse-video selection,
blank-row navigation, scroll arrows/page boundaries and extreme resize recovery
under ASan/UBSan:

```sh
cc -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc \
  $(pkg-config --cflags ncursesw) tests/menu_layout_test.c src/tui/menu.c \
  src/tui/text.c src/collections/wstring.c src/xmalloc.c src/log.c src/i18n.c \
  -o /tmp/pipemixer-menu-layout-test $(pkg-config --libs ncursesw)
ASAN_OPTIONS=detect_leaks=0 /tmp/pipemixer-menu-layout-test
```

The routing label test checks hardware model names, capture/monitor distinction,
duplicate and truncated Chinese names, preserved channel suffixes, displayed-name
search, bus display names/notes, duplicate-name disambiguation and stable group keys.
It stubs the graph and needs PipeWire/SPA headers
without a running server. Adjust the SDK path for your host:

```sh
SDK_SYSROOT=/home/kinho/Lyra-sdk/buildroot/output/rockchip_rk3506_luckfox/host/arm-buildroot-linux-gnueabihf/sysroot
cc -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -D_GNU_SOURCE \
  -Isrc -I"$SDK_SYSROOT/usr/include/pipewire-0.3" \
  -I"$SDK_SYSROOT/usr/include/spa-0.2" $(pkg-config --cflags ncursesw) \
  tests/routing_labels_test.c src/tui/routing-view.c src/tui/text.c \
  src/labels.c src/collections/dict.c src/utils.c src/xmalloc.c src/i18n.c src/log.c \
  -o /tmp/pipemixer-routing-labels-test $(pkg-config --libs ncursesw)
ASAN_OPTIONS=detect_leaks=0 /tmp/pipemixer-routing-labels-test
```

`board_routing_ux.py` checks actual terminal cells for readable target headers,
monitor markers, duplicate Chinese port/node IDs, cursor totals, connection
counts and state badges. It also covers the column-header divider and clicks on
it, bracketed focus, single/double-click connections, unused grid/footer hitboxes
and all three sidebars across 30–160
columns. It uses isolated files and endpoints, preserving the original graph.

The localization text/locale test also runs on a native host with UTF-8 locales
and ncursesw. It checks malformed UTF-8 without mutating an existing string,
translated parameter IDs and positional formats, and actual curses cells at
the right edge of a clipped Chinese label:

```sh
cc -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc \
  $(pkg-config --cflags ncursesw) tests/i18n_test.c src/i18n.c src/tui/text.c \
  src/collections/wstring.c src/xmalloc.c -o /tmp/pipemixer-i18n-test \
  $(pkg-config --libs ncursesw)
ASAN_OPTIONS=detect_leaks=0 /tmp/pipemixer-i18n-test
```

## Object display names, notes and shared help

Run the three stages sequentially after copying the current helpers to the board:

```sh
export PIPEMIXER_BINARY=/tmp/board/pipemixer
python3 /tmp/board/board_object_labels.py --stage scenes
python3 /tmp/board/board_object_labels.py --stage buses
python3 /tmp/board/board_object_labels.py --stage rules
```

Each stage uses its own `/tmp/board/object-label-config/STAGE` directory and
refuses to replace an existing one. Test files remain for inspection. Before
removing a completed fixture to repeat a stage, verify its saved original scene
against the live state and make sure no fixture workers remain. Tests compare
the original graph IDs, full scene including configured/effective defaults, and
the hashes of the user's config files.

Scene checks cover Chinese, quotes, backslashes, printable tool keys and Unicode
characters whose code points overlap curses key constants; character-wise cursor
edits; cancellation; F2 and 8×30–160-column resizing; preview notes; persistence;
deleted targets; invalid text and F9/F10 remaps in contextual help. Bus checks
cover management/main/target/matrix displays, live CLI updates, ID/note search,
same-ID recreation, stale node guards and automatic creation skipping retained
labels. The captured tone must retain its level and the graph/parameters must
remain unchanged after label edits. Rule checks keep definitions and link IDs
stable during edits, then exercise priority, enable/disable, alias badges,
disconnect feedback, preview details, duplicate names and metadata deletion.

The native metadata test covers validation, malformed files, atomic field
updates, permissions, kind isolation and cache invalidation without PipeWire:

```sh
SDK_SYSROOT=/home/kinho/Lyra-sdk/buildroot/output/rockchip_rk3506_luckfox/host/arm-buildroot-linux-gnueabihf/sysroot
cc -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc \
  -I"$SDK_SYSROOT/usr/include/spa-0.2" $(pkg-config --cflags ncursesw) \
  tests/labels_test.c src/labels.c src/utils.c src/collections/dict.c \
  src/xmalloc.c src/log.c -o /tmp/pipemixer-labels-test \
  $(pkg-config --libs ncursesw)
ASAN_OPTIONS=detect_leaks=0 /tmp/pipemixer-labels-test
```

## Automation configuration editor and MIDI learning

```sh
export PIPEMIXER_BINARY=/tmp/board/pipemixer
python3 /tmp/board/board_automation_editor.py --stage definitions
python3 /tmp/board/board_automation_editor.py --stage mappings
python3 /tmp/board/board_automation_editor.py --stage learn
```

Run sequentially. Each stage refuses to replace an existing
`/tmp/board/automation-editor-config/STAGE` and retains its files for inspection.
Verify its original scene against the live state and remove only the completed
stage's owned directory before repeating it. Helpers compare full audio state,
configured/effective defaults, graph IDs and user config hashes after cleanup.
MIDI uses a raw PTY character device; physical controller hardware is not covered.
OSC tests need a working local IPv4 route (normally loopback). The external-control
helper also accepts `PIPEMIXER_TEST_OSC_HOST` for another configured local address.

Definitions exercise nested conditions, AND/OR preservation, thresholds/timing,
action add/copy/delete/move/conversion, disabled new rules, draft/discard/quit,
outside-CLI conflicts, F1/F2, tiny/wide resize, right-click numeric cancellation,
main-view shortcut isolation and real multi-step execution. Actual effect/parameter
pickers verify known bounds, translated numeric drafts and parameter fades.
Mapping checks author complete OSC/MIDI definitions through the TUI, preserve a
quoted Unicode device path, run actual CC/Note/Program/OSC traffic, change direct
control explicitly, hot-reload rules, edit periodic triggers and disable MIDI.
Learning checks shared-reader suppression, unsupported messages, explicit
confirmation/save, timeout/cancel, a second editor, killed owner, device loss,
reconnection, outside changes and IPC lease ownership/device/duration validation.

The native document test checks schema roundtrips, eight nested conditions,
atomic mode-0600 writes, preserved fields, validation, CLI conflicts and busy locks.
It stubs path/ID validation and unused meter destruction without an audio server:

```sh
SDK_SYSROOT=/home/kinho/Lyra-sdk/buildroot/output/rockchip_rk3506_luckfox/host/arm-buildroot-linux-gnueabihf/sysroot
cc -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
  -ffunction-sections -fdata-sections -Isrc \
  -I"$SDK_SYSROOT/usr/include/pipewire-0.3" -I"$SDK_SYSROOT/usr/include/spa-0.2" \
  $(pkg-config --cflags ncursesw) tests/automation_document_test.c \
  src/automation-config.c src/utils.c src/xmalloc.c src/log.c \
  -Wl,--gc-sections -o /tmp/pipemixer-automation-document-test \
  $(pkg-config --libs ncursesw) -lm
ASAN_OPTIONS=detect_leaks=0 /tmp/pipemixer-automation-document-test
```

Run against an existing PipeWire session with WirePlumber, Python 3, `pw-cli`,
`pw-link` and `pw-dump`. The PCM suites also need `audio-probe` and the loopback,
filter-chain and builtin filter plugins. Tests use isolated virtual nodes and
synthetic stereo tones; they leave the default device unchanged and remove
their own paths in `finally` blocks. Run the suites sequentially. Test group
names beginning with `test_` and `pipemixer.board-test.` are reserved while the
suite runs; those names must not already be in use.

Build pipemixer with `./build.sh` for the RK3506 board. Build the probe with the
same cross compiler and sysroot (adjust `SDK_HOST` for your SDK):

```sh
SDK_HOST=/home/kinho/Lyra-sdk/buildroot/output/rockchip_rk3506_luckfox/host
SDK_SYSROOT="$SDK_HOST/arm-buildroot-linux-gnueabihf/sysroot"
"$SDK_HOST/bin/arm-buildroot-linux-gnueabihf-gcc" -O2 -Wall -Wextra -Wno-unused-parameter \
  -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64 \
  -I"$SDK_SYSROOT/usr/include/pipewire-0.3" -I"$SDK_SYSROOT/usr/include/spa-0.2" \
  tests/audio_probe.c -o .cache/audio-probe -lpipewire-0.3 -lm
```

Upload the binary, `pipemixer-dynamics.so`, probe and all `board_*.py` files into `/tmp/board` on
the board. Mark both binaries executable, then run on the board:

```sh
export XDG_RUNTIME_DIR=/run/user/0
export PIPEMIXER_BINARY=/tmp/board/pipemixer
export PIPEMIXER_LANGUAGE=en
python3 /tmp/board/board_i18n.py
python3 /tmp/board/board_graph.py
python3 /tmp/board/board_routing.py
python3 /tmp/board/board_routing_groups.py
python3 /tmp/board/board_routing_batch.py
python3 /tmp/board/board_audio.py
python3 /tmp/board/board_effects.py
python3 /tmp/board/board_effect_chain.py
python3 /tmp/board/board_effect_chain_failures.py
python3 /tmp/board/board_compressor.py
python3 /tmp/board/board_limiter.py
python3 /tmp/board/board_diagnostics.py
python3 /tmp/board/board_history.py
python3 /tmp/board/board_recording.py
python3 /tmp/board/board_monitoring_resources.py
python3 /tmp/board/board_capture_control.py
python3 /tmp/board/board_scenes.py
python3 /tmp/board/board_scene_transactions.py
python3 /tmp/board/board_scene_preview.py
python3 /tmp/board/board_recovery.py
python3 /tmp/board/board_profiles.py
python3 /tmp/board/board_rules.py
python3 /tmp/board/board_rule_ui.py
python3 /tmp/board/board_rule_batch.py
python3 /tmp/board/board_rule_priority.py
python3 /tmp/board/board_rule_fallback.py
python3 /tmp/board/board_monitors.py
python3 /tmp/board/board_monitor_ui.py
```

- Graph: compare ports/links with `pw-dump`; observe external links and removal.
- Localization: isolated Chinese/English config and locale selection, F2 across
  panels and during a fade, Chinese search and mouse tab geometry, narrow CJK
  menu borders, real effect parameter edits and monitor/Solo controls, WAV
  finalization with Unicode paths, byte-locale fallback and unchanged JSON.
  The suite selects its own language and restores its inherited environment.
- Routing: native links, fan-out, idempotency, feedback rejection, keyboard and
  mouse matrix control, terminal resizing and endpoint removal/reappearance.
- Routing groups: node/type headers, independently folded axes, class filters,
  UTF-8 search/cancel/backspace, device reappearance and preservation of links.
  `board_terminal.py` observes the rendered ncurses display using standard Python.
- Manual batches: node/group multi-selection across sources and destinations,
  channel matching, idempotency, selected-only disconnect, a cycle formed only
  by the combined plan, stale/recycled port IDs, real incompatible-format
  errors and cancellation rolling back only new links. The digital-format probe
  uses a fresh source channel to prevent PipeWire reusing an existing format.
- Monitors: simultaneous main/monitor PCM proves mix and multi-Solo isolation,
  gain/mute independence, listening source changes and restoration after Solo,
  missing source silence/reappearance, engine restart, scene ownership,
  malformed reload retention and foreign/unmanaged input conflicts. TUI covers
  M/S/L/U, mix/Solo lists, source choice, resize, matrix/menu input separation,
  disable/enable/delete and continued audio after TUI exit.
- Audio: concurrent bus creation, actual mixing of 440/880 Hz tones,
  independent send gain/mute, internal feedback detection and TUI persistence.
  The TUI test waits for asynchronous creation to finish before closing the UI.
- Effects: actual 6 dB EQ gain, idle/live parameters without replacing nodes,
  bypass, high-pass filtering, noise gating, custom graphs and invalid graph
  cleanup; TUI creation, adjustment, reset, bypass, resize and removal.
- Editable chains: empty chain, adding/removing/reordering processors, DSP
  order measured by PCM, live per-stage bypass, preservation of manual stereo
  links and Send gains, loading different chains over existing ones, retention
  of manual edits with recovery active, TUI editing and signal exit during an
  edit. A bad graph retains original nodes; terminating a replacement worker
  restores the original graph, parameters, links and Send gain.
- Dynamics: compressor ratio/threshold, makeup and parallel mix, limiter sample
  ceilings under input boost, combined chains and scene/startup reconstruction;
  TUI adjustment/reset/bypass and actual float PCM. Detectors are per channel;
  the limiter is a sample peak limiter without oversampling/lookahead.

- Diagnostics: analytic stereo peak/RMS, overload counters, real PipeWire
  profiler timing/rate/quantum, CPU/RSS, unavailable sources and TUI counter
  reset/resize/menu isolation. Diagnostics use the client profiler protocol.
- History: separate 440/880 Hz stereo float WAVs with equal frame ranges,
  repeated ring wraps over 60 seconds, RSS plateau/CPU/drop counters, malformed
  requests and duplicate/memory-budget rejection, missing-source silence and
  stable-name reconnect. Internal captures are hidden from graph snapshots.
- Recording: continuous 60-second two-track runs with preroll and default
  segmentation, eight-track resource measurements, valid RIFF/fact/data lengths
  and tone content, missing sources/reconnect, SIGTERM finalization, configurable
  segment continuity, export/recording exclusion, existing-directory and
  admission/runtime disk-reserve protection. TUI covers
  source selection, async export/recording, resize and continued recording after
  exit. Files use /tmp for resource tests; tmpfs costs consume RAM and do not
  represent SD/eMMC/USB write performance. `board_monitoring_resources.py` measures
  process RSS during sustained diagnostics/history-menu refresh.
  `board_capture_control.py` additionally verifies concurrent same-name creation,
  text/JSON control, actual TUI two-source selection and stop-cache finalization.
  Each fixture deletes only its own sessions/files and retains pre-existing user nodes and link IDs.

- Scenes: self-contained graph snapshots, channel levels, defaults, DSP/bypass,
  recreation with new IDs and without the original custom config, scene
  switching and actual PCM restoration; conflict/missing-device rejection,
  malformed/cyclic scenes, atomic concurrent writes, offline listing and TUI
  save/load/delete. Uses a separate config directory under `/tmp/board` and
  restores the previous defaults after testing.
- Scene transactions: late feedback failure, replacement-worker failure,
  CLI/TUI cancel/exit and deadlines; independent recovery after a missing
  endpoint; real hardware Profile/Route restoration across new node generations;
  preserved live parameters/recovery ledger and actual PCM. Complete pre-load
  snapshots remain in the isolated test directory with mode 0600.
- Scene preview: read-only text/JSON diffs, absent nodes/ports and invalid
  controls, stale live state/scene file checks before TUI apply, Chinese/narrow
  reflow, configured/effective default restoration, removal of extra managed
  paths on snapshot restore, and automatic-rule hints for manually created glob
  matches with priority suppression. Uses isolated paths/configs and verifies
  the full original board state after cleanup.
- Selective recovery: late/returning endpoint channel gains, mute, defaults,
  skipped send creation, repeated source/send generation changes, preserved
  live bus/EQ/send values, engine restart ledger, application stream target
  recovery and explicit disable; actual PCM before/after reconnection.
- Hardware recovery (Luckfox): saves stable ALSA Profile/Route names, restores
  the USB gadget card from off, re-enumerates real cards by restarting
  WirePlumber, verifies gains/mute/sends/Solo and independent PCM. Restores
  original hardware settings. The gadget clock requires its USB host, so
  its links are checked separately from the virtual PCM measurements.
  Tests unknown names, blocked route reporting and v1 scene compatibility.
- Automatic routing: offline rule creation/validation, one engine per config
  directory, stereo links after endpoint reappearance with new IDs, no fallback,
  source gain retained, feedback blocking, ownership and independent rule sets,
  malformed reload retaining the last good rules, and scene-lock coordination.
  The TUI suite saves rules from the matrix, toggles/deletes rules, resizes the
  menu, and checks reconnection with the TUI closed. Both use isolated configs.
- Batch: version 1/2 compatibility, channel-safe glob expansion, multiple
  source/target nodes, dynamic new ports, manual connection retention, rejection
  of implicit mono/stereo mapping and TUI A creation with the TUI closed.
- Priority: independent election per source node, late higher-priority targets,
  lower-rule takeover, lexical ties, offline edits, ungrouped fan-out and TUI
  priority adjustment without changing source levels.
- Fallback: ordered stereo candidate selection, delayed failback, primary
  flapping, preserved gain/mute and actual PCM; scene ownership restoration,
  two real incompatible-format candidates, daemon survival and strict offline
  JSON validation. `audio-probe reject NODE_NAME` supplies stereo S16-only
  filter ports that cannot negotiate with DSP F32 source ports.

Startup restoration tests span a real reboot and use persistent fixture
files. Install `scripts/install-board-startup` on the board as described in
the main README, then copy all `board_*.py` helpers and the probe to
`/root/.local/share/pipemixer-tests/`. Run these commands on the board:

```sh
export XDG_RUNTIME_DIR=/run/user/0
export PIPEMIXER_BINARY=/usr/local/bin/pipemixer
python3 /root/.local/share/pipemixer-tests/board_startup.py prepare
/etc/init.d/S98pipemixer restart
python3 /root/.local/share/pipemixer-tests/board_startup.py verify
sync
reboot
# Reconnect over SSH and export the two variables above again.
python3 /root/.local/share/pipemixer-tests/board_startup.py verify --reboot
python3 /root/.local/share/pipemixer-tests/board_startup.py cleanup
```

The fixture checks offline startup selection, selection/disable in the TUI,
missing-device/stream pruning, and actual PCM through restored buses, sends,
EQ and a self-contained custom effect. It checks channel levels and parameters
after restarting the service and after a changed kernel boot ID. Service
and board restart checks also compare saved hardware Profile/Route and levels,
then recreate a late external endpoint and verify its per-channel levels,
mute and skipped send are replayed automatically without changing the main PCM.
Service startup is idempotent with one PipeWire and one WirePlumber process. Cleanup
restores the previous startup selection and audio graph. This suite uses the
real root config directory; do not leave its prepared fixture enabled after
testing. Keep its state file until cleanup completes.

For startup integration with automatic routing, use `board_rule_boot.py`
instead of `board_startup.py` in the prepare/verify/cleanup commands above.
Copy it and `board_rules.py` to the persistent helper directory. This adds
persisted rules to the startup fixture, verifies the supervised engine after
audio-session restart and board reboot, repairs a deliberately lost link,
and connects an endpoint that appears later. It checks the existing channel
levels, EQ and actual PCM before and after late connection. Cleanup removes
only the fixture's rules and restores the original scene selection and graph.

Use `board_rule_advanced_boot.py` in the same prepare/verify/cleanup sequence
for version 2 startup integration. It persists batch rules, priorities, an
exclusive group, a backup list and failback delay; two late sources switch
between primary, backup and the lower-priority rule after service restart and
after a changed boot ID. The original startup chain retains its saved levels,
EQ and measured PCM. All fixture rules and nodes are removed during cleanup.

Use `board_monitor_boot.py` in that sequence to include independent monitoring
and all advanced routing/startup checks. It persists normal mix sources,
listening choice and active Solo, reconnects late headphones, recreates a
removed monitor worker and compares main/Solo/restored-listen PCM after service
restart and a real board reboot. The wrapper deletes its monitor before the
original graph/scene fixture is restored. Keep fixtures until cleanup completes.

The event-queue regression can run on the host without PipeWire. It forces
callbacks to grow the queue during dispatch and verifies the after callback
and all nested events. Address/undefined sanitizers verify memory lifetime:

```sh
cc -g -fsanitize=address,undefined -Isrc -Wno-unused-parameter \
  tests/events_reentrant.c src/events.c src/xmalloc.c -o /tmp/pipemixer-events-test
ASAN_OPTIONS=detect_leaks=0 /tmp/pipemixer-events-test
```

Captured PCM is stereo 48 kHz float. Measurements use RMS after discarding
the first 0.5 seconds and reject nonfinite samples. The probe allocates before
processing and writes files outside its realtime callback. The volume CLI's
percentage uses the existing cubic scale: 50% corresponds to gain 0.125.
Test sends explicitly reset gain/mute because WirePlumber can remember them
across repeated runs. The TUI diagnostic log is `/tmp/board/routing-test.log`.
The startup monitor test records an Audio/Sink through `audio-probe capture-sink`,
which explicitly selects its monitor ports; ordinary `capture` targets sources.

The PCM probe gives playback streams distinct media names so unrelated tests
do not share remembered application gains. Captures disable property restoration
and all probe streams disable remembered destinations. Its
`play-reconnect` mode permits explicit stream destination changes for the
application recovery tests; ordinary playback retains no-reconnect behavior.

The bundled DSP can also be checked independently of PipeWire on the host:

```sh
gcc -O2 -shared -fPIC src/dsp/dynamics.c -o .cache/native-dynamics.so -lm
gcc -O2 -Isrc tests/dynamics_test.c -o .cache/native-dynamics-test -ldl -lm
.cache/native-dynamics-test "$PWD/.cache/native-dynamics.so"
```

This checks the compressor against its analytic transfer curve, soft knee,
Attack/Release and mixing, and checks the limiter with impulses, sustained
overload, release and non-finite inputs. Build the same test for ARM with the
SDK compiler, copy it beside the board plugin and run
`./dynamics-test ./pipemixer-dynamics.so`.

After installation, copy helpers/probe into `/root/.local/share/pipemixer-tests`.
The dynamics startup fixture requires the board's startup selection to be off
and no active recovery scene; it saves the current hardware settings, creates
an isolated three-processor chain and Send, then selects its scene for startup:

```sh
export PIPEMIXER_BINARY=/usr/local/bin/pipemixer
python3 /root/.local/share/pipemixer-tests/board_dynamics_boot.py prepare
/etc/init.d/S98pipemixer restart
python3 /root/.local/share/pipemixer-tests/board_dynamics_boot.py verify
# Reboot the board and reconnect before the following two commands.
python3 /root/.local/share/pipemixer-tests/board_dynamics_boot.py verify --reboot
python3 /root/.local/share/pipemixer-tests/board_dynamics_boot.py cleanup
```

Cleanup restores the saved hardware state, removes the fixture and switches
startup restoration off. Its records and probe survive the board reboot.


Stage 6 automation tests run against the candidate or installed binary:

```sh
python3 /tmp/board/board_automation_fades.py
python3 /tmp/board/board_automation_rules.py
python3 /tmp/board/board_automation_integration.py
python3 /tmp/board/board_external_control.py
python3 /tmp/board/board_automation_ui.py
python3 /tmp/board/board_automation_supervisor.py
python3 /tmp/board/board_automation_resources.py
```

Copy `scripts/pipemixer-automation-session` into `/tmp/board/` for the supervisor
test. Each test uses a separate XDG_CONFIG_HOME, cleans its own nodes/definitions,
and checks the original graph. The MIDI test uses a raw PTY character device;
physical MIDI hardware is not covered. The resource test measures engine memory
and engine/PipeWire/WirePlumber CPU during eight concurrent fades. It requires
WirePlumber to stay below 85% of one core, checks all eight controls advance, 24
fresh quiet volume queries and eight concurrent starters, and
verifies an unrelated short sequence finishes during a long fade/wait. Policy
integration covers route-rule and monitor actions plus link/default/parameter
conditions. External controls include OSC scene/parameter/rule methods and rapid
MIDI press/release bursts with verified final mute and parameter states.
See [automation usage](../docs/AUTOMATION.md) for the persistent start/stop preference.

For the installed service's real reboot test, copy `board_automation_boot.py` and
`board_graph.py` to a persistent directory first. The fixture requires startup
scene restoration to be off, no active recovery scene and no existing root
automation definitions. It saves the current audio state and engine preference,
installs rules targeting only its own late virtual bus, then restores those
settings during cleanup:

```sh
export XDG_RUNTIME_DIR=/run/user/0
export PIPEMIXER_BINARY=/usr/local/bin/pipemixer
python3 /root/.local/share/pipemixer-tests/stage6-helpers/board_automation_boot.py prepare
# Reboot the board and reconnect, then export the same two variables.
python3 /root/.local/share/pipemixer-tests/stage6-helpers/board_automation_boot.py verify
python3 /root/.local/share/pipemixer-tests/stage6-helpers/board_automation_boot.py cleanup
```

Verification checks a changed kernel boot ID, the persisted definitions/OSC
mapping, a late target's fade, installed supervisor SIGKILL recovery, reset
counters and persistent off after a supervisor restart. Always run cleanup,
including after a failed verification; the state file survives interruptions.

`board_metadata_unbind.py` tests the board's PipeWire metadata compatibility fix.
It briefly pauses the sole WirePlumber exporter, binds and kills eight metadata
clients before their snapshot handshake completes, then resumes WirePlumber.
With the original module, `--expect-bug` requires a lost live notification and a
confirmed switch visible through a fresh metadata query. With the patched module,
the default switch and the preexisting metadata watcher must both update. It
always resumes the exporter and restores its own bus/default fixture; run it in
the isolated board test session rather than during a live performance.

## Remaining TUI interaction checks

`board_interaction.py`, `board_routing_ux.py` and `board_parameter_ux.py` run on
real curses PTYs with isolated config/state directories and preserve the original
graph node, port and link IDs. Run them sequentially; they share the fixture
directory `/tmp/board/usability-fixture` and refuse to replace an existing one.

```sh
python3 /tmp/board/board_interaction.py
python3 /tmp/board/board_routing_ux.py
python3 /tmp/board/board_parameter_ux.py
```

The interaction test observes swapped feedback/status rows, sticky errors,
explicit acknowledgement, notification history, short successes, single/double
clicks and the shared F1/F3/F4 sidebar. It starts closed, remains available
without capturing volume/mute controls, follows selection, and scrolls complete
Chinese names with PageUp/PageDown or its mouse wheel. Checks include toggling
between help, details and notifications, menus, error acknowledgement by Del/button
without consuming Enter or editing/search keys, the 80-column visibility boundary,
remembered choices while hidden, and extreme resize recovery. Routing tests
inspect the actual terminal reverse/bold attributes, friendly device/channel
headers, the source → target state and deliberate connections/folding. Parameter
tests cover direct input, limits/nonfinite/integer validation, normal/coarse/fine
steps, independent resets, custom controls, exponent input, contextual sidebar help, stale
objects, real fades, effective remaps and Chinese numerical input/error/help
messages. Their custom-filter PCM check uses a
private virtual sink with `node.driver=true`, so it does not depend on an active
USB audio clock; it verifies the captured gain ratio and removes the clock.

## Effect rebuild and terminal resize regression

`board_ui_transition.py` observes every changed PTY frame during effect-chain
add, move, removal and an unedited preset's first bypass. It checks both input
and output tabs, the selected row, attached menu position, processor list and
dependent Send connections/gain. A normal chain whose name starts with
`pmcheck_` stays visible and editable while private validation nodes stay hidden.

```sh
python3 /tmp/board/board_ui_transition.py
```

The suite uses `/tmp/board/ui-transition-fixture`, refuses to replace an existing
fixture, and removes its own chains, Send and virtual sink on exit. Select the
binary with `PIPEMIXER_BINARY` and the frame-record directory with
`PIPEMIXER_UI_RECORDS`. `--stage effects`, `--stage layout` and `--stage cells`
run subsets; `--observe` records the original visible regressions.

Resize checks cover repeated wide/narrow transitions with the sidebar enabled,
menus and all three sidebars, numerical input including sidebar switches while a draft is open,
Chinese tabs and same-size resize events.
The `cells` check discards the terminal observer's previous screen on each
resize, modelling clients that erase/reflow cells. It requires the TUI to
repaint tabs, device names, peak meters, channel labels, borders and status;
an observer that preserves old cells would miss this regression. All modes
verify that existing graph node, port and link IDs survive cleanup.

`board_parameter_ux.py` also starts a native stream while the TUI is already
running. Its clock fixture waits for both FL/FR ports before connecting. The
stream can initially publish zero channels, then negotiate stereo Format;
deferred volume callbacks must synchronize the UI layout before writing channel
values, and fresh CLI volume requests must await usable stream channels. This
guards the startup crash and transient "target has no volume channels" failure.

## Recording library and multitrack playback

`board_playback.py` uses its own `/tmp/board/playback-test` config/state and
`pipemixer.board-test.playback-output` virtual sink. It does not play into physical
outputs or modify existing recordings. Upload `audio-probe` and the Python test
helpers, then run stages sequentially against the candidate binary:

```sh
python3 /tmp/board/board_playback.py --stage library
python3 /tmp/board/board_playback.py --stage playback
python3 /tmp/board/board_playback.py --stage transport
python3 /tmp/board/board_playback.py --stage ui
python3 /tmp/board/board_playback.py --stage roundtrip
PIPEMIXER_PLAYBACK_RECORDS=/root/.local/share/pipemixer-tests/playback-results \
  python3 /tmp/board/board_playback.py --stage resources
```

Stages cover offline listing/details, Unicode, unfinished/corrupt metadata,
real PCM from two tracks, WAV-part continuity, output/singleton guards, pause,
fractional seek, single-frame and cross-part short loops, independent mute, EOF/replay, repeated
transport operations, and missing files at later positions. UI assertions use
actual terminal cells for output selection, asynchronous commands, input with
F1/F4 sidebars, remapped toggle/enable/disable mute keys, Chinese, 1×1–150-column resizing and background/reopen
control. Roundtrip records two live sources with one-second parts, exports the
cache, removes the original sources, then validates the mixed playback PCM.
Resources loops eight tracks for 60 seconds, checks stable RSS and no new
underruns/clipping, and optionally preserves raw status samples in the specified
evidence directory. This tmpfs run does not establish slow external-media read
performance or shared hardware clocks. Also run `board_capture_control.py` and
`board_usability.py --stage status` for the shared recording menu/status paths.

The native session reader test validates metadata arithmetic/overflow,
truncated JSON, track/part bounds, WAV sizes and symlink rejection:

```sh
SDK_SYSROOT=/home/kinho/Lyra-sdk/buildroot/output/rockchip_rk3506_luckfox/host/arm-buildroot-linux-gnueabihf/sysroot
cc -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc \
  -I"$SDK_SYSROOT/usr/include/spa-0.2" $(pkg-config --cflags ncursesw) \
  tests/recording_session_test.c src/recording-session.c src/utils.c \
  src/xmalloc.c src/log.c -o /tmp/pipemixer-recording-session-test \
  $(pkg-config --libs ncursesw)
ASAN_OPTIONS=detect_leaks=0 /tmp/pipemixer-recording-session-test
```

## Loudness, true peak, spectrum and maintenance

Run stages sequentially with the candidate and audio probe in `/tmp/board`:

```sh
export PIPEMIXER_BINARY=/tmp/board/pipemixer
python3 /tmp/board/board_analysis.py --stage meters
python3 /tmp/board/board_analysis.py --stage ui
python3 /tmp/board/board_analysis.py --stage resources
python3 /tmp/board/board_analysis.py --stage spectrum-resources
python3 /tmp/board/board_maintenance.py --stage export
python3 /tmp/board/board_maintenance.py --stage import
python3 /tmp/board/board_maintenance.py --stage rollback
python3 /tmp/board/board_maintenance.py --stage engines
python3 /tmp/board/board_maintenance.py --stage aliases
python3 /tmp/board/board_maintenance.py --stage diagnostics
python3 /tmp/board/board_maintenance.py --stage ui
```

Analysis tests use owned virtual sinks and verify actual -23 LUFS M/S/I,
intersample peaks including +3 dBTP without sample clipping, optional spectrum,
ordinary-meter isolation, pause/continue/reset, Chinese and resize recovery.
The two 60-second resource stages must run alone. Set
`PIPEMIXER_ANALYSIS_RECORDS` to retain their CPU/RSS JSON samples.

Maintenance uses independent config/state directories and versioned standard
tar packages. It checks Unicode/binary configuration, all managed schemas and
cross-configuration monitor/rule name conflicts, read-only change previews,
stale config/package rejection, type/path/link/checksum rejection, complete
pre-import backups, no-op imports and stable writer exclusion. Running-engine
tests use no monitor definitions and create no audio nodes. The alias stage
removes the last rules directory through an aliased XDG parent and verifies
that routing/automation IPC remains reachable. Support packages tolerate
missing servers and locked config and omit recordings/process environments.
TUI checks one-click actions, explicit import confirmation, language/help/details,
1x1 recovery and completion before exit.

The rollback stage needs the **test-only** preload library:

```sh
# Use the target compiler when running on the board.
cc -O2 -shared -fPIC tests/maintenance_fault.c -ldl -o /tmp/board/maintenance-fault.so
```

It injects backup-rename and post-exchange parent-fsync failures, verifying
that the original configuration returns. Production code has no fault switch.

Native ASan/UBSan tests use the SDK headers without a running audio server:

```sh
SDK_SYSROOT=/home/kinho/Lyra-sdk/buildroot/output/rockchip_rk3506_luckfox/host/arm-buildroot-linux-gnueabihf/sysroot
cc -g -O2 -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc \
  -I"$SDK_SYSROOT/usr/include/spa-0.2" tests/analysis_test.c src/analysis.c \
  -lm -o /tmp/pipemixer-analysis-test
ASAN_OPTIONS=detect_leaks=0 /tmp/pipemixer-analysis-test
cc -g -O2 -fsanitize=address,undefined -fno-omit-frame-pointer \
  -DANALYSIS_MAX_SECONDS=5 -Isrc -I"$SDK_SYSROOT/usr/include/spa-0.2" \
  tests/analysis_limit_test.c src/analysis.c -lm -o /tmp/pipemixer-analysis-limit-test
ASAN_OPTIONS=detect_leaks=0 /tmp/pipemixer-analysis-limit-test
cc -g -O1 -ffunction-sections -fdata-sections -fsanitize=address,undefined \
  -fno-omit-frame-pointer -Isrc -I"$SDK_SYSROOT/usr/include/pipewire-0.3" \
  -I"$SDK_SYSROOT/usr/include/spa-0.2" tests/support_archive_test.c \
  src/support-archive.c src/sha256.c src/automation-config.c src/utils.c \
  src/xmalloc.c src/log.c -Wl,--gc-sections -lm -o /tmp/pipemixer-archive-test
ASAN_OPTIONS=detect_leaks=0 /tmp/pipemixer-archive-test
```

The core tests synthesize EBU-described calibration/gating/window/true-peak
cases, including surround gains/LFE exclusion, anti-phase spectrum and extreme
finite/nonfinite input. The shortened-limit test exercises storage/time cap and
reset without asserting 24-hour runtime resource validation. Archive tests cover
NIST SHA-256 vectors and private bounded tar round-trips. Full official EBU
test-file/certification coverage and 24-hour board resource use remain untested.
