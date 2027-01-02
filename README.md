# Moonlight PC — `vibe` fork

This is **alantian's personal fork** of [moonlight-stream/moonlight-qt](https://github.com/moonlight-stream/moonlight-qt),
tuned for the [Vibeshine](https://github.com/Nonary/vibeshine) host while staying compatible with stock
Sunshine and GFE (every addition is feature-detected and falls back to upstream behaviour).

[![Build (vibe)](https://github.com/alantian/moonlight-qt/actions/workflows/build.yml/badge.svg?branch=vibe)](https://github.com/alantian/moonlight-qt/actions/workflows/build.yml?query=branch%3Avibe)
[![Latest release](https://img.shields.io/github/v/release/alantian/moonlight-qt?label=download)](https://github.com/alantian/moonlight-qt/releases/latest)

**Download:** [latest release](https://github.com/alantian/moonlight-qt/releases/latest) — Windows (x64 / arm64) · macOS · Linux AppImage · Steam Link. Every push to `vibe` is also built by [CI](https://github.com/alantian/moonlight-qt/actions/workflows/build.yml?query=branch%3Avibe) (development builds under *Artifacts*; GitHub login required).

**macOS:** releases include `Moonlight-Vibe-<tag>.dmg`, a Developer ID-signed and notarized build that opens without a Gatekeeper prompt. It installs as **Moonlight Vibe** (bundle ID `io.github.alantian.moonlight`), so it can sit next to upstream's Moonlight. Settings, paired hosts and the pairing identity carry over: they are stored by organization domain, not bundle ID, and are shared with any other Moonlight build on the Mac (don't run two of them at the same time: they can overwrite each other's changes, e.g. to the host list). macOS asks once more for Local Network access (and for any other privacy permission you had granted to the old app), because those are tied to the app's identity. `Moonlight-<commit>.dmg` is the unsigned build of the same tag.

**Unsigned macOS build: install / update without the Gatekeeper prompt** (also for CI builds; downloads made this way aren't quarantined):
```sh
curl -fsSL https://raw.githubusercontent.com/alantian/moonlight-qt/vibe/scripts/install-macos.sh | bash            # latest release
curl -fsSL https://raw.githubusercontent.com/alantian/moonlight-qt/vibe/scripts/install-macos.sh | bash -s -- --ci # newest CI build of vibe (needs `gh auth login`)
```


## What this fork adds over upstream

- Linux checks the kernel transport when SDL reports a Bluetooth DualSense as USB ([MarkJabo](https://github.com/MarkJabo/moonlight-qt/commit/8628e6c32e0842d6b30d06975b3909861bdf4830)).
- List apps from a paired PC as JSON with `moonlight list --json HOST`, adapted from [karsyboy/Pyrolight](https://github.com/karsyboy/Pyrolight/commit/6d15e4c182909698e215bbf2ee9e4c2191da24ce) ([how to use](adds-doc.md#list-apps-as-json)).
- List saved PC addresses offline with `moonlight hosts` ([JohnAdib, #2159](https://github.com/moonlight-stream/moonlight-qt/pull/2159)) ([how to use](adds-doc.md#list-saved-pcs)).
- Toolbar focus preserves Back, Escape and gamepad menu shortcuts ([NanamiMio, #2162](https://github.com/moonlight-stream/moonlight-qt/pull/2162)).

How to turn on and use these features (settings, shortcuts per operating system, gamepad combinations, command-line options): **[adds-doc.md](adds-doc.md)**.

**Vibeshine host features**
- Launch options: "Use a virtual display on the host" (Automatic (host decides) / Always / Never) and "Host display scale" (50–300%) (sent only to hosts that support them), client name ([how to use](adds-doc.md#host-launch-options))
- Request VRR from host — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt) ([how to use](adds-doc.md#request-vrr-from-host))
- Host warnings shown in-stream — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt)
- PlayStation controller hint (`psmap`) — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt)
- Sleep host from the PC tile menu (sleep request from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt)); "Quit App and Sleep Host" while an app is still running (idea from [craigmdennis/moonlight-tvos](https://github.com/craigmdennis/moonlight-tvos)) ([how to use](adds-doc.md#sleep-host))
- Runtime bitrate change with Ctrl+Alt+Shift+Up/Down (above 500 Mbps on hosts that allow it) ([how to use](adds-doc.md#change-the-bitrate-while-streaming))
- Gamepad stream menu (Select+L1+R1+A, drawn in the status overlay): Increase / Decrease / Set Bitrate and Resolution... / Frame Rate... (reconnects with the new values for this stream only; from kiyor/moonlight-ios via our iOS client) on Vibeshine hosts that advertise runtime bitrate, Disconnect and Quit App and Exit Moonlight on every host — same items and gating as the Android and iOS stream menus; the button or combo that closes it never reaches the game (held buttons stay off the host until released, SDL pads and Steam Controller alike) ([how to use](adds-doc.md#gamepad-stream-menu))
- Host CPU/GPU/encoder metrics and frame-limiter info in the stats overlay ([how to use](adds-doc.md#stats-overlay-and-frametime-graph))
- Stats overlay like our iOS client: a "Bitrate" line (received video, without FEC) and, on PyroWave streams, "PyroWave frames with missing packets: n/m" ([how to use](adds-doc.md#stats-overlay-and-frametime-graph))
- Remote Monitor / Remote Input tiles with clear labels, no quit prompt, extra-monitor support
- Host OS (Windows / Linux / macOS / FreeBSD) shown in the PC's "View Details" when the host reports it (Vibeshine `HostPlatform`, canary builds; other hosts: no line) — from [Nonary/vibeshine](https://github.com/Nonary/vibeshine) c6c5acf4b; same on Android and iOS
- Box-art cache keyed on the host's art version
- Clear message when the host refuses a stream for exceeding its pacing limit
- Clear message when the host could not start the stream (RTSP 503), instead of a misleading firewall/port hint — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt)

**PyroWave codec**
- **[PyroWave user guide](https://github.com/alantian/moonlight-pyrowave/blob/vibe/docs/USER-GUIDE.md)**: settings, link calibration, overlay and troubleshooting, shared by the PC, Android and iOS/tvOS forks
- PyroWave decoder/renderer and UDP link calibration on Windows (D3D11), Linux (Vulkan/libplacebo) and macOS (MoltenVK + Metal) — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt) ([how to use](adds-doc.md#pyrowave-codec))
- Offered only when the host clearly advertises PyroWave (no clash with upstream's MPEG-2 values); follows host-side resolution caps
- "Hold Last Good PyroWave Frame" (off by default): on packet loss, keeps the last complete frame up to 100 ms instead of showing a damaged one, then decodes partial frames again — idea from [aixile/moonlight-ios](https://github.com/aixile/moonlight-ios); same setting on Android and iOS ([how to use](adds-doc.md#pyrowave-codec))
- PyroWave bitrate is the total wire budget (picture + error correction, packet headers, audio, control), as on Vibeshine: the automatic default is the author's image-quality recommendation converted to wire rate (1080p60 285, 1440p60 360, 4K60 365 Mbps) and is fine-tuned at launch for the host's advertised FEC and the route's packet size; a bitrate set by hand or by calibration is kept — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt) ([how to use](adds-doc.md#pyrowave-codec))
- PyroWave below 200 Mbps: a hint under the bitrate slider and a warning at launch (same threshold and wording on Android and iOS); the automatic default never goes below 200 Mbps, choosing PyroWave raises the bitrate to at least the PyroWave default (as Android and iOS) and leaving it returns to the default ([how to use](adds-doc.md#pyrowave-codec))
- "Severe packet loss" warning for PyroWave (unrecovered packet holes that shimmer without dropping frames) — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt); same thresholds and wording on Android and iOS
- macOS: native Metal PyroWave decoding on Apple silicon with upstream's Metal port (same bitstream as Vibeshine; 4:4:4 and HDR; MoltenVK not loaded), MoltenVK on other Macs or with `PYROWAVE_MOLTENVK=1` — after [andygrundman/moonlight-qt](https://github.com/andygrundman/moonlight-qt/tree/andyg.macos-metal-frame-pacing-pyrowave2)
- "PyroWave GPU boost" (off by default; Windows and Linux; slightly more power): a small GPU job whenever the GPU has been idle for 5 ms, so GPUs that power down between frames (e.g. AMD integrated Radeon) don't start each decode slowly; same setting as Android — from [MoreOrLessSoftware/moonlight-qt](https://github.com/MoreOrLessSoftware/moonlight-qt) ([how to use](adds-doc.md#pyrowave-gpu-boost))
- Faster 4:4:4 PyroWave decoding on the Vulkan path: color planes whose finest detail bands stay empty skip that reconstruction work (decoded picture unchanged, checked against the frozen corpus) — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt)
- Codec (upstream pyrowave a32b05e, bitstream v1, + our patch set; decodes the 186f0393 streams Vibeshine sends bit-exactly like the 186f0393 reference decoder on the same GPU, checked by a frozen corpus and verified on MoltenVK; any host id of the v1 family is accepted, via moonlight-common-c's `LiIsPyroWaveBitstreamCompatible()`), framing, LZ4 group expander and bitrate/link policy come from the shared [alantian/moonlight-pyrowave](https://github.com/alantian/moonlight-pyrowave) submodule (`moonlight-pyrowave/`), common to the alantian Moonlight clients
- Calibration lists only idle hosts that support the UDP bandwidth test, explains hosts that don't, and applying a result keeps the calibrated bitrate — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt) ([how to use](adds-doc.md#pyrowave-link-calibration))

**Video & pacing**
- VRR frame pacer (off by default), with Ultra Low Latency VRR (Windows 11, SteamOS, Wayland, and external Mac VRR displays in native Metal fullscreen; recommends a rate just below refresh, keeps custom rates) — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt) ([how to use](adds-doc.md#vrr-frame-pacing))
- End-to-end (capture → display) latency in the stats overlay, matched per frame on Metal, D3D11 and Vulkan, with a conservative uncertainty bound; shown only when the host negotiates capture timing (or VRR is requested) — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt) ([how to use](adds-doc.md#stats-overlay-and-frametime-graph))
- Fractional V-Sync (off by default): with V-Sync and frame pacing on a display at 2–4× the stream's frame rate (60 FPS on 120 Hz), every frame stays for the same number of refreshes, so motion doesn't judder; not used while VRR pacing is active — ported from [RamazanKara/nightjar](https://github.com/RamazanKara/nightjar) ([how to use](adds-doc.md#fractional-v-sync))
- Video Super Resolution: NVIDIA RTX VSR / Intel VPE on Windows — from [qiin2333/moonlight-qt](https://github.com/qiin2333/moonlight-qt); sharper Lanczos upscaling on Linux (off by default) ([how to use](adds-doc.md#video-super-resolution))
- Fix: Vulkan renderer no longer deadlocks on the first frame (black screen and unquittable app on macOS); this is an upstream bug, and the fix is kept ready for upstream on [`upstream-fix/plvk-colorspace-hint-deadlock`](https://github.com/alantian/moonlight-qt/compare/master...upstream-fix/plvk-colorspace-hint-deadlock)
- Fix: the average bitrate in the stats overlay no longer counts the partly filled current second (it read low); an upstream bug — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt), kept ready for upstream on [`upstream-fix/bandwidth-average`](https://github.com/alantian/moonlight-qt/compare/master...upstream-fix/bandwidth-average)

**Controllers**
- DualSense waveform haptics and speaker audio (off by default) — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt); audio device opens on demand. [MarkJabo/moonlight-qt](https://github.com/MarkJabo/moonlight-qt/commit/9e7609af12fc92a0cec824a6657d153a2a3da0ed) improves Bluetooth burst playback and softens speaker gaps up to 20 ms over USB and Bluetooth. Windows, Linux and macOS (USB via CoreAudio, Bluetooth via IOHID; macOS untested on hardware yet) ([how to use](adds-doc.md#dualsense-haptics-and-speaker-audio))
- Controller rumble intensity (0–200 %) and a "Haptic" rumble feel (default: rumble exactly as the host sends it) — ported from [Delos](https://github.com/DELOS-STREAM/DELOS-android) via the Android fork ([how to use](adds-doc.md#rumble-feel-and-intensity))
- Stick outer dead zone (0–50 %, full deflection before the rim for worn sticks) and trigger dead zone (0–30 %, the rest of the pull stretched to full); both off by default, any host, same settings on our Android and iOS forks — ported from [RamazanKara/nightjar](https://github.com/RamazanKara/nightjar)@70fae2398 / @1e6fb4d27 ([how to use](adds-doc.md#stick-outer-dead-zone-and-trigger-dead-zone))
- Setting to turn off gamepad navigation of Moonlight's windows (Settings > UI Settings > "Navigate the UI with a gamepad", on by default as in upstream; gamepads still work while streaming) — from [MoreOrLessSoftware/moonlight-qt](https://github.com/MoreOrLessSoftware/moonlight-qt) ([how to use](adds-doc.md#turn-off-gamepad-navigation-in-moonlights-windows))
- Video packet size presets for low-MTU links, from [qiin2333](https://github.com/qiin2333/moonlight-qt/commit/4e3d8b62) ([how to use](adds-doc.md#video-packet-size))
- Optional smoother gamepad mouse movement from [StreamLight](https://github.com/FoggyBytes/StreamLight/commit/3eaefd55) ([how to use](adds-doc.md#smooth-gamepad-mouse-movement))
- Optional startup library for the last online, paired PC, from [MoreOrLessSoftware](https://github.com/MoreOrLessSoftware/moonlight-qt/commit/1c32e781) ([how to use](adds-doc.md#open-last-pc-on-startup))
- Steam Controller (2026) driven directly over USB, the wireless puck or Bluetooth LE: trackpads with ordered touch updates ([jlobue10](https://github.com/jlobue10/moonlight-android/commit/d497d226)), gyro, grip sensors, Steam haptics relay, [macOS Input Monitoring guidance and separate game rumble duration](https://github.com/jlobue10/moonlight-qt-arm/tree/integrate/sc26-fixes), firmware attributes (off by default; full controller on Vibeshine hosts, a standard controller elsewhere) — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt) (jlobue10) ([how to use](adds-doc.md#steam-controller-2026))
- Controller model sent with the controller arrival (Xbox 360 / Xbox One / Xbox Series, DualShock 4, DualSense, Switch Pro), so a Sunshine host with gamepad type "auto" emulates the matching model; only to hosts that advertise it (Sunshine 2026.12+), others get the plain controller family as before (automatic; same on Android) — for [SunshineStream/Sunshine](https://github.com/SunshineStream/Sunshine)@6537135 (#6251)
- A gamepad that drops out (wireless hiccup, or the gone/back/gone sequence of a pad switching off) stays plugged in on the host for 5 seconds with nothing pressed; back by then, it carries on and the game never loses it (automatic; with "Force gamepad #1 always connected" the host's pad never unplugs anyway; no protocol change, any host) — from [bobbe3636/moonlight-qt_PenPressure](https://github.com/bobbe3636/moonlight-qt_PenPressure)
- Fix: a gamepad's stick and trigger moves are no longer sent ahead of a button press that came before them (the axis batching reached past queued button events); an upstream bug — after [anyosag/LuzLunar](https://github.com/anyosag/LuzLunar), kept ready for upstream on [`upstream-fix/gamepad-axis-fold-order`](https://github.com/alantian/moonlight-qt/compare/master...upstream-fix/gamepad-axis-fold-order)
- Optional controller reading on its own thread (Settings > Gamepad Settings > "Read controllers on their own thread", off by default): gamepads are read every 250 µs instead of with the stream's 1 ms event loop, so a press reaches the host a little sooner; events are still handled on the main thread (combos and mouse mode unchanged); needs SDL3 / sdl2-compat (all current builds), any host — from [anyosag/LuzLunar](https://github.com/anyosag/LuzLunar) ([how to use](adds-doc.md#read-controllers-on-their-own-thread))

**Pen and touch input**
- Windows pen tablets and pen displays as a real pen on the host: pressure, tilt, eraser, side buttons and hover, read natively from Windows (Settings > Input Settings > "Treat stylus as pen", off by default; only with hosts that support pen input, others keep the pen as a mouse) — from [bobbe3636/moonlight-qt_PenPressure](https://github.com/bobbe3636/moonlight-qt_PenPressure) ([how to use](adds-doc.md#pen-input-windows))
- Windows touchscreens: while the stream is fullscreen, edge swipes and three-finger swipes (Action Center, Widgets, Task View) go to the host instead of being taken by Windows (automatic, any host; set per stream window, nothing changes in Windows settings; leave fullscreen to use them on the client again) — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt)

**Audio**
- macOS spatial audio for 5.1/7.1 streams on headphones and built-in speakers via a native CoreAudio renderer (Settings > Audio Settings > "Spatial audio (surround on headphones and built-in speakers)", off by default) — from [andygrundman/moonlight-qt](https://github.com/andygrundman/moonlight-qt) ([how to use](adds-doc.md#spatial-audio-macos))
- Optional Audio catch-up trims sustained excess delay with short crossfades when Adaptive audio buffer is on. Ported from [DELOS-STREAM/DELOS-android](https://github.com/DELOS-STREAM/DELOS-android/commit/ab7458ffe) via our Android client ([how to use](adds-doc.md#audio-catch-up))
- Adaptive audio buffer for networks that deliver audio in bursts, such as Wi-Fi (Settings > Audio Settings > "Adaptive audio buffer", off by default): when the audio runs dry after a delivery gap, Moonlight waits until it has the gap plus 60 ms queued (at most 180 ms) before playing again and keeps the burst instead of discarding it; fewer crackles, more audio latency after a stall; same setting on Android and iOS — from [Aixile/moonlight-ios PR #1](https://github.com/alantian/moonlight-ios/pull/1) ([how to use](adds-doc.md#adaptive-audio-buffer))

**Connection**
- Auto-reconnect after a dropped stream, with fresh input-encryption keys per attempt; Esc, controller B/Back or the disconnect / quit shortcuts (Ctrl+Alt+Shift+Q/E) cancel it promptly, also while a host request is pending — from [qiin2333/moonlight-qt](https://github.com/qiin2333/moonlight-qt) ([how to use](adds-doc.md#auto-reconnect))
- Wait through network dropouts: optional longer wait (15/20/30/60 s instead of 10 s) before a silent network (Wi-Fi roam or dropout, VPN path change) ends the stream; off by default, needs the host's own timeout raised too — from [RamazanKara/nightjar](https://github.com/RamazanKara/nightjar) ([how to use](adds-doc.md#wait-through-network-dropouts))
- A game that exits on the host (quit from inside the game) ends the stream like a normal game exit instead of "Connection terminated, error -1" and is not auto-reconnected: on -1 Moonlight asks the host's /serverinfo whether a game is still running (any host; no answer or a running game keeps the old behaviour) — same rule on Qt, Android and iOS, from [FoggyBytes/StreamLight](https://github.com/FoggyBytes/StreamLight)
- `moonlight://stream?host=…&app=…` deep links (paired hosts only, by name — spaces and non-ASCII allowed — UUID or address, with confirmation) — from [MrOz59/Hestia](https://github.com/MrOz59/Hestia) ([how to use](adds-doc.md#deep-links))
- Other Wake Addresses (PC tile menu): MAC addresses of the PC's other network adapters, sent a Wake-on-LAN packet along with the address the host reports, on every network interface (client-only, any host; nothing changes until you add one; shown in View Details) — from [RamazanKara/nightjar](https://github.com/RamazanKara/nightjar)@fbb2e8c3c; same on Android and iOS ([how to use](adds-doc.md#other-wake-addresses))
- Fix: pairing no longer writes the host's pinned server certificate while the polling and host-saving threads read it (a data race); the log now records the pairing result and each host list save; an upstream bug, kept ready for upstream on [`upstream-fix/pair-servercert-lock`](https://github.com/alantian/moonlight-qt/compare/master...upstream-fix/pair-servercert-lock)

**Settings & HUD**
- Media keys can control the host on Linux when system keyboard shortcut capture is active, from [krystian-walczak, #2166](https://github.com/moonlight-stream/moonlight-qt/pull/2166) ([how to use](adds-doc.md#media-keys)).
- "Pointer region lock" setting for the remote-desktop mouse mode (Settings > Input Settings: Automatic / Off / Always; Automatic, the default, is upstream's fullscreen rule; Ctrl+Alt+Shift+L still toggles it per stream) — from [qiin2333/moonlight-qt](https://github.com/qiin2333/moonlight-qt) (Chenx Dust) ([how to use](adds-doc.md#pointer-region-lock))
- "Match the display's resolution" and "Match the display's refresh rate" (Settings > Basic Settings, off by default): the stream's resolution and frame rate are read at launch from the display the stream opens on (native resolution, below the notch on notched Macs; refresh rate rounded), the automatic default bitrate follows, `--resolution`/`--fps` still win; for laptops moving between displays — idea from [qiin2333/moonlight-qt](https://github.com/qiin2333/moonlight-qt) (Yundi339) ([how to use](adds-doc.md#match-the-displays-resolution-and-refresh-rate))
- Launch warnings collected in one readable card before the stream starts, kept visible until the connection succeeds or fails — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt)
- No client-side bitrate cap: the Video bitrate slider goes up to 2000 Mbps for H.264/HEVC/AV1 (the most Sunshine hosts can encode) and 3000 Mbps for PyroWave (upstream's "Unlock bitrate limit" checkbox is gone; defaults unchanged; the host may still limit the bitrate); the slider moves in steps that grow with the bitrate (0.5 Mbps at the bottom, 10 Mbps between 30 and 80 Mbps), the same steps as our Android and iOS clients ([how to use](adds-doc.md#video-bitrate-range))
- Coarse bitrate steps on the bitrate slider: PgUp/PgDn or LB/RB at least ±10 Mbps, Ctrl+PgUp/PgDn or LT/RT at least ±100 Mbps (to the nearest slider step) — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt) ([how to use](adds-doc.md#coarse-bitrate-steps-in-settings))
- Simplified in-stream latency/pacing HUD for VRR sessions (glass-to-glass estimate, p95, uncertainty); stock rows unchanged otherwise — from [Nonary/moonlight-qt](https://github.com/Nonary/moonlight-qt) ([how to use](adds-doc.md#stats-overlay-and-frametime-graph))

**Troubleshooting**
- Debug mode (Settings > Debug logging, `--debug` or `MOONLIGHT_DEBUG=1`): verbose SDL/Qt render logs, stream/decoder/display summary, shortcut tracing and a 5 s frame-flow heartbeat; one-click log ZIP export ([how to use](adds-doc.md#debug-logging-and-log-export))

## Builds, branches, provenance

- **Builds:** each `v<upstream>-vibe.<n>` tag (e.g. `v6.2.0-vibe.1`) is published automatically as a [GitHub Release](https://github.com/alantian/moonlight-qt/releases) with the CI-built binaries, plus the signed and notarized macOS DMG from the [macOS Signed](https://github.com/alantian/moonlight-qt/actions/workflows/macos-signed.yml) workflow (Developer ID via fastlane match, read-only; `fastlane/`, `scripts/codesign-macos-app.sh`).
- **Branches:** `vibe` = this fork (default). `master` = exact mirror of upstream (only fast-forwarded,
  e.g. via GitHub's "Sync fork"). Upstream is merged into `vibe` (never rebased), so history stays intact.
- **Provenance:** features from other repos are cherry-picked with `-x` keeping their original authors
  (Nonary/moonlight-qt, qiin2333, Hestia, …); our adaptations are separate `Adapt(...)` commits.
- **Protocol library:** uses [alantian/moonlight-common-c](https://github.com/alantian/moonlight-common-c/tree/vibe) (`vibe`).
- **Workspace:** this fork is maintained together with its sibling forks (Qt, Android, iOS, common-c) from
  [alantian/moonlight-workspace](https://github.com/alantian/moonlight-workspace) — the public, agent-driven control
  plane: repo manifest, sync / port / build / release tools, backlog and fork surveys. Use it to build these clients
  yourself, or to run the same workflow on your own forks.

### Reporting problems / debug logs

1. Turn on debug logging: **Settings > Debug logging > Enable debug logging** (takes effect immediately and
   stays on until you untick it; restart Moonlight to also capture startup/render-backend details), or start Moonlight once with `--debug` / `MOONLIGHT_DEBUG=1`.
   macOS: `open -a Moonlight --args --debug`, or `MOONLIGHT_DEBUG=1 /Applications/Moonlight.app/Contents/MacOS/Moonlight`.
2. Reproduce the problem (start the stream, press the shortcut, etc.) and quit Moonlight.
3. Click **Export logs (ZIP)** in the same Settings group. The ZIP lands on your Desktop and holds the 5 newest logs plus
   a short system-info file (OS, Qt, screens, graphics API, app version/commit); host IP addresses and pairing data are removed.
   Attach it to an issue.

Log files: macOS `/tmp/Moonlight-*.log`; Windows `%TEMP%\Moonlight-*.log`; Linux writes to the console and, in debug mode,
also to `/tmp/Moonlight-*.log`. The Settings group shows the current file and has an **Open log folder** button.
While streaming in debug mode, a `[debug] heartbeat` line every 5 s shows frames received / decoded / rendered / dropped,
so a black screen shows where frames stop.

Please report issues with this fork here, not upstream. Everything below is the original upstream README.

---

# Moonlight PC

[Moonlight PC](https://moonlight-stream.org) is an open source PC client for NVIDIA GameStream and [Sunshine](https://github.com/LizardByte/Sunshine).

Moonlight also has mobile versions for [Android](https://github.com/moonlight-stream/moonlight-android) and [iOS](https://github.com/moonlight-stream/moonlight-ios).

You can follow development on our [Discord server](https://moonlight-stream.org/discord) and help translate Moonlight into your language on [Weblate](https://hosted.weblate.org/projects/moonlight/moonlight-qt/).

 [![Build](https://img.shields.io/github/actions/workflow/status/moonlight-stream/moonlight-qt/build.yml?branch=master)](https://github.com/moonlight-stream/moonlight-qt/actions/workflows/build.yml?query=branch%3Amaster)
 [![Downloads](https://img.shields.io/github/downloads/moonlight-stream/moonlight-qt/total)](https://github.com/moonlight-stream/moonlight-qt/releases)
 [![Translation Status](https://hosted.weblate.org/widgets/moonlight/-/moonlight-qt/svg-badge.svg)](https://hosted.weblate.org/projects/moonlight/moonlight-qt/)

## Features
 - Hardware accelerated video decoding on Windows, Mac, and Linux
 - H.264, HEVC, and AV1 codec support (AV1 requires Sunshine and a supported host GPU)
 - YUV 4:4:4 support (Sunshine only)
 - HDR streaming support
 - 7.1 surround sound audio support
 - 10-point multitouch support (Sunshine only)
 - Gamepad support with force feedback and motion controls for up to 16 players
 - Support for both pointer capture (for games) and direct mouse control (for remote desktop)
 - Support for passing system-wide keyboard shortcuts like Alt+Tab to the host
 
## Downloads
- [Windows, macOS, and Steam Link](https://github.com/moonlight-stream/moonlight-qt/releases)
- [Snap (for Ubuntu-based Linux distros)](https://snapcraft.io/moonlight)
- [Flatpak (for other Linux distros)](https://flathub.org/apps/details/com.moonlight_stream.Moonlight)
- [AppImage](https://github.com/moonlight-stream/moonlight-qt/releases)
- [Raspberry Pi 4 and 5](https://github.com/moonlight-stream/moonlight-docs/wiki/Installing-Moonlight-Qt-on-Raspberry-Pi-4)
- [Generic ARM 32-bit and 64-bit Debian packages](https://github.com/moonlight-stream/moonlight-docs/wiki/Installing-Moonlight-Qt-on-ARM%E2%80%90based-Single-Board-Computers) (not for Raspberry Pi)
- [Experimental RISC-V Debian packages](https://github.com/moonlight-stream/moonlight-docs/wiki/Installing-Moonlight-Qt-on-RISC%E2%80%90V-Single-Board-Computers)
- [NVIDIA Jetson and Nintendo Switch (Ubuntu L4T)](https://github.com/moonlight-stream/moonlight-docs/wiki/Installing-Moonlight-Qt-on-Linux4Tegra-(L4T)-Ubuntu)

### Nightly Builds
- [Downloads](https://nightly.link/moonlight-stream/moonlight-qt/workflows/build/master)

#### Special Thanks

[![Hosted By: Cloudsmith](https://img.shields.io/badge/OSS%20hosting%20by-cloudsmith-blue?logo=cloudsmith&style=flat-square)](https://cloudsmith.com)

Hosting for Moonlight's Debian and L4T package repositories is graciously provided for free by [Cloudsmith](https://cloudsmith.com).

## Building

### Windows Build Requirements
* Qt 6.11 SDK or later (earlier versions may work but are not officially supported)
* [Visual Studio 2026](https://visualstudio.microsoft.com/downloads/) (Community edition is fine)
* Select **MSVC** option during Qt installation. MinGW is not supported.
* [7-Zip](https://www.7-zip.org/) (only if building installers for non-development PCs)
* Graphics Tools (only if running debug builds)
  * Install "Graphics Tools" in the Optional Features page of the Windows Settings app.
  * Alternatively, run `dism /online /add-capability /capabilityname:Tools.Graphics.DirectX~~~~0.0.1.0` and reboot.

### macOS Build Requirements
* Qt 6.11 SDK or later (earlier versions may work but are not officially supported)
* Xcode 15 or later (earlier versions may work but are not officially supported)
* [create-dmg](https://github.com/sindresorhus/create-dmg) (only if building DMGs for use on non-development Macs)

### Linux/Unix Build Requirements
* Qt 6 is recommended, but Qt 5.12 or later is also supported (replace `qmake6` with `qmake` when using Qt 5).
* GCC or Clang
* FFmpeg 4.0 or later
* Install the required packages:
  * Debian/Ubuntu:
    * Base Requirements: `libegl1-mesa-dev libgl1-mesa-dev libopus-dev libsdl2-dev libsdl2-ttf-dev libssl-dev libavcodec-dev libavformat-dev libswscale-dev libva-dev libvdpau-dev libxkbcommon-dev wayland-protocols libdrm-dev libexpat1-dev`
    * Qt 6 (Recommended): `qt6-base-dev qt6-declarative-dev libqt6svg6-dev qt6-wayland qml6-module-qtquick-controls qml6-module-qtquick-templates qml6-module-qtquick-layouts qml6-module-qtqml-workerscript qml6-module-qtquick-window qml6-module-qtquick`
    * Qt 5: `qtbase5-dev qt5-qmake qtdeclarative5-dev qtquickcontrols2-5-dev qml-module-qtquick-controls2 qml-module-qtquick-layouts qml-module-qtquick-window2 qml-module-qtquick2 qtwayland5`
  * RedHat/Fedora (RPM Fusion repo required):
    * Base Requirements: `openssl-devel SDL2-devel SDL2_ttf-devel ffmpeg-devel libva-devel libvdpau-devel opus-devel pulseaudio-libs-devel alsa-lib-devel libdrm-devel expat-devel`
    * Qt 6 (Recommended): `qt6-qtsvg-devel qt6-qtdeclarative-devel`
    * Qt 5: `qt5-qtsvg-devel qt5-qtquickcontrols2-devel`
* Building the Vulkan renderer requires a `libplacebo-dev`/`libplacebo-devel` version of at least v7.349.0 and FFmpeg 6.1 or later.

### Steam Link Build Requirements
* [Steam Link SDK](https://github.com/ValveSoftware/steamlink-sdk) cloned on your build system
* STEAMLINK_SDK_PATH environment variable set to the Steam Link SDK path

**Steam Link Hardware Limitations**  
Moonlight builds for Steam Link are subject to hardware limitations of the Steam Link device:
* Maximum resolution: **1080p (1920x1080)**
* Maximum framerate: **60 FPS**
* Maximum video bitrate: **40 Mbps**
* **HDR streaming is not supported** on the original hardware

### Docker containers
If you want to use Docker for building, look at [this repo](https://github.com/cgutman/moonlight-packaging) containing canonical containers
for different architectures, which handle building deps and extra linking for you.

### Build Setup Steps
1. Install the latest Qt SDK (and optionally, the Qt Creator IDE) from https://www.qt.io/download
    * You can install Qt via Homebrew on macOS, but you will need to use `brew install qt --with-debug` to be able to create debug builds of Moonlight.
    * You may also use your Linux distro's package manager for the Qt SDK as long as the packages are Qt 5.12 or later.
    * This step is not required for building on Steam Link, because the Steam Link SDK includes Qt 5.14.
2. Download submodules and dependencies
    * Run `git submodule update --init --recursive` from within `moonlight-qt/`.
    * On Windows and macOS, you must also run `setup-deps.ps1` (Windows) or `setup-deps.py` (macOS).
    * Perform these steps each time you pull new changes from the Git repository.
3. Open the project in Qt Creator or build from qmake on the command line.
    * To build a binary for use on non-development machines, use the scripts in the `scripts` folder.
        * For Windows builds, use `scripts\build-arch.bat` and `scripts\generate-bundle.bat`. Execute these scripts from the root of the repository within a Qt command prompt. Ensure  7-Zip binary directory is on your `%PATH%`.
        * For macOS builds, use `scripts/generate-dmg.sh`. Execute this script from the root of the repository and ensure Qt's `bin` folder is in your `$PATH`.
        * For Steam Link builds, run `scripts/build-steamlink-app.sh` from the root of the repository.
    * To build from the command line for development use on macOS or Linux, run `qmake6 moonlight-qt.pro` then `make debug` or `make release`.
        * The final binary will be placed in `app/moonlight`.
    * To create an embedded build for a single-purpose device, use `qmake6 "CONFIG+=embedded" moonlight-qt.pro` and build normally.
        * This build will lack windowed mode, Discord/Help links, and other features that don't make sense on an embedded device.
        * For platforms with poor GPU performance, add `"CONFIG+=gpuslow"` to prefer direct KMSDRM rendering over GL/Vulkan renderers. Direct KMSDRM rendering can use dedicated YUV/RGB conversion and scaling hardware rather than slower GPU shaders for these operations.

## Contribute
1. Fork us
2. Write code
3. Send Pull Requests

Check out our [website](https://moonlight-stream.org) for project links and information.
