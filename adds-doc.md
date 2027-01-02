# How to use what this fork adds

This page covers the additions of this fork that need you to do something: a setting to turn on,
a shortcut to press, or steps to follow. Additions that work on their own (fixes, automatic
behaviour) are not listed here. The full list is in the [README](README.md#what-this-fork-adds-over-upstream).

**Where the settings are.** Open **Settings** with the gear button in the toolbar of the main
window. The page is divided into groups with blue titles: Basic Settings, Audio Settings, Host
Settings, UI Settings, Input Settings, Gamepad Settings, Advanced Settings and Debug logging. Each
section below names the group and the exact label. Hover over a setting to read its tooltip.

**Keys while streaming.** Moonlight's in-stream shortcuts use three modifier keys held together.
The settings tooltips name them for your system.

| | Windows and Linux | macOS |
|---|---|---|
| Modifier keys | Ctrl + Alt + Shift | Control (⌃) + Option (⌥) + Shift (⇧) |

On macOS, use the Control key, not Command. Wherever this page says "the three modifier keys",
hold the keys from this table and then press the extra key.

**Gamepad buttons.** Buttons are named as on an Xbox controller: Select is the Back / View / Share
button, L1 and R1 are the shoulder buttons (LB and RB), and A / B / X / Y are Cross / Circle /
Square / Triangle on a PlayStation controller.

**Hosts.** "Vibeshine only" means the feature needs a [Vibeshine](https://github.com/Nonary/vibeshine)
host. On stock Sunshine or GeForce Experience the setting is ignored and the stream works as usual.

Contents:

- [Host launch options: virtual display, display scale, client name](#host-launch-options)
- [Request VRR from host](#request-vrr-from-host)
- [Sleep Host](#sleep-host)
- [Change the bitrate while streaming](#change-the-bitrate-while-streaming)
- [Gamepad stream menu](#gamepad-stream-menu)
- [Open last PC on startup](#open-last-pc-on-startup)
- [Turn off gamepad navigation in Moonlight's windows](#turn-off-gamepad-navigation-in-moonlights-windows)
- [Media keys](#media-keys)
- [Pointer region lock](#pointer-region-lock)
- [Stats overlay and frametime graph](#stats-overlay-and-frametime-graph)
- [PyroWave codec](#pyrowave-codec)
- [PyroWave link calibration](#pyrowave-link-calibration)
- [VRR frame pacing](#vrr-frame-pacing)
- [Fractional V-Sync](#fractional-v-sync)
- [Video Super Resolution](#video-super-resolution)
- [DualSense haptics and speaker audio](#dualsense-haptics-and-speaker-audio)
- [Rumble feel and intensity](#rumble-feel-and-intensity)
- [Stick outer dead zone and trigger dead zone](#stick-outer-dead-zone-and-trigger-dead-zone)
- [Smooth gamepad mouse movement](#smooth-gamepad-mouse-movement)
- [Steam Controller (2026)](#steam-controller-2026)
- [Read controllers on their own thread](#read-controllers-on-their-own-thread)
- [Pen input (Windows)](#pen-input-windows)
- [Spatial audio (macOS)](#spatial-audio-macos)
- [Adaptive audio buffer](#adaptive-audio-buffer)
- [Audio catch-up](#audio-catch-up)
- [Auto-reconnect](#auto-reconnect)
- [Wait through network dropouts](#wait-through-network-dropouts)
- [Other Wake Addresses](#other-wake-addresses)
- [List apps as JSON](#list-apps-as-json)
- [List saved PCs](#list-saved-pcs)
- [Deep links](#deep-links)
- [Match the display's resolution and refresh rate](#match-the-displays-resolution-and-refresh-rate)
- [Video packet size](#video-packet-size)
- [Video bitrate range](#video-bitrate-range)
- [Coarse bitrate steps in Settings](#coarse-bitrate-steps-in-settings)
- [Debug logging and log export](#debug-logging-and-log-export)
- [Command-line options](#command-line-options)

## Host launch options

**Hosts:** Vibeshine and Apollo. Other hosts ignore all three settings.

All three settings are in **Settings > Host Settings** and apply to the next stream you start.

- **Use a virtual display on the host** has three choices:
  - **Automatic (host decides)** is the default. Moonlight sends nothing and the host uses its own setting.
  - **Always** asks the host to create a virtual display for the stream.
  - **Never** asks the host to stream its existing display.
- **Host display scale** sets the resolution of the host's display as a percentage of the stream
  resolution. The stream itself keeps the resolution you chose. The choices are
  **100% (Default)**, listed first, then 50% to 300% in steps of 25%. For example, with a 1080p stream and 150%, the host
  renders a larger desktop and you see smaller text and more room.
- **Client name** is the name this device reports to the host when a stream starts. The host uses it
  to identify the session and its virtual display. Leave the field empty to use this computer's
  hostname, which is shown as the placeholder. The name can be up to 64 characters long.

## Request VRR from host

**Hosts:** Vibeshine only.

Tick **Settings > Host Settings > Request VRR from host**. It is off by default.

The host then captures with variable refresh rate timing, which lowers latency when your own display
uses VRR (G-SYNC or FreeSync). It mainly affects the host's virtual displays. You do not need to tick
it if you use [VRR frame pacing](#vrr-frame-pacing): Moonlight always sends the request while that is
active for a stream.

## Sleep Host

**Hosts:** Vibeshine only. The menu item appears only while the host is online and paired and allows this client to put it to sleep.

1. On the Computers page, open the menu of the PC tile: right-click the tile, press and hold it on a
   touchscreen, press the Menu key, or press X on a gamepad.
2. Choose **Sleep Host**. If an app is still running on the host (for example the game you just
   streamed, kept open for Resume), the item is called **Quit App and Sleep Host** instead: it quits
   that app first (unsaved progress in it is lost) and asks the host to sleep only if quitting worked.
3. Confirm the question. Streaming sessions on the host (including other devices' apps) must be closed first.

A message tells you whether the host accepted the request. To wake the host again you need
Wake-on-LAN (the **Wake PC** item in the same menu, shown while the PC is offline) or physical access.

## Change the bitrate while streaming

**Hosts:** Vibeshine only. On other hosts Moonlight shows "This host does not support changing the
bitrate while streaming" and nothing changes.

| Action | Windows and Linux | macOS |
|---|---|---|
| Raise the bitrate | Ctrl + Alt + Shift + Up arrow | Control + Option + Shift + Up arrow |
| Lower the bitrate | Ctrl + Alt + Shift + Down arrow | Control + Option + Shift + Down arrow |

Each press changes the bitrate by one tenth of its current value, and by at least 1 Mbps. A short
message shows the requested bitrate, for example "Bitrate: 55 Mbps...", and then the value the host
applied. "(host limit)" after the value means the host applied less than you asked for. Bitrates
above 500 Mbps (up to 2000 Mbps) work only on hosts that accept them: the first step past 500 Mbps
tests this, and a host that does not accept it stays at 500 Mbps or less.

The change lasts for the current stream only. The bitrate in Settings is not changed. With a gamepad,
use the [gamepad stream menu](#gamepad-stream-menu).

## Gamepad stream menu

**Hosts:** any host for Disconnect and Quit. The bitrate, resolution and frame rate items need a Vibeshine host; the resolution and frame rate items are not offered in Remote Monitor / Remote Input sessions.

While streaming, hold **Select + L1 + R1 + A** on the gamepad. The menu is drawn as text over the
stream. While it is open, the gamepad controls only the menu and nothing is sent to the host.

- Move with the **D-pad**, choose with **A**, and go back or close with **B**. Pressing the same
  four-button combination again also closes the menu.
- **Increase Bitrate** and **Decrease Bitrate** change the bitrate in the same steps as the
  [keyboard shortcut](#change-the-bitrate-while-streaming). The menu stays open, so you can press A several times.
- **Set Bitrate...** opens a list of fixed values from 5 to 500 Mbps. 800 to 2000 Mbps appear once
  the host has accepted more than 500 Mbps (use **Increase Bitrate** at 500 Mbps to try) or
  advertises a higher limit, and only up to that limit.
- **Resolution...** offers 1280x720, 1920x1080, 2560x1440, 3840x2160 and your display's native size.
- **Frame Rate...** offers 30, 60, 90 and 120 FPS, up to your display's refresh rate (60 FPS is always offered).
- **Disconnect** ends the stream and leaves the app running on the host.
- **Quit App and Exit Moonlight** closes the app on the host and exits Moonlight.
- **Cancel** closes the menu.

Choosing a resolution or a frame rate reconnects the stream with the new value. This takes a moment
and applies to the current stream only; your saved settings do not change. The menu opens with
Cancel selected, or with Increase Bitrate on a Vibeshine host, so pressing A by accident never disconnects you.

## Open last PC on startup

Turn on **Settings > UI Settings > Open last PC on startup**. Open a PC’s app list,
then close and reopen Moonlight. If that PC is online, paired and supported during
the first six seconds, its library opens. Back returns to Computers.

The setting is off by default. Startup never wakes a PC or starts a game, even with
Direct Launch configured. If the PC is unavailable, you stay on Computers. A key,
click or tap cancels the automatic selection. Links and command-line actions take priority.

## Turn off gamepad navigation in Moonlight's windows

**Hosts:** any host (this only changes Moonlight's own windows).

Like upstream Moonlight, a connected gamepad moves around Moonlight's windows (the PC and app grids,
Settings and dialogs) and selects things: D-pad or left stick to move, A to select, B to go back.
If that gets in the way, for example when a gamepad is connected for the game only and its buttons
keep moving the selection while you use the mouse, turn it off:

1. Open **Settings** > **UI Settings**.
2. Clear **Navigate the UI with a gamepad** (on by default).

With it off, the gamepad's buttons, left stick and triggers do nothing in Moonlight's windows, and
the pages no longer select their first item when a gamepad is connected. Gamepads still work as
usual while streaming, and the [gamepad stream menu](#gamepad-stream-menu) still opens with its
button combination. Check it on again to get gamepad navigation back.

## Media keys

On a Linux desktop, open **Settings > Input Settings**, enable **Capture system
keyboard shortcuts** and choose **in fullscreen** or **always**. Start a stream
and focus its window. For **in fullscreen**, enter fullscreen first.
**Ctrl + Alt + Shift + K** toggles keyboard capture during a stream.

Press volume up or down and check the volume on the host. Mute, play/pause,
stop, next track and previous track are also forwarded while capture is active.
Your desktop may reserve some keys before Moonlight can receive them.
Windows and macOS clients keep these media keys local.

## Pointer region lock

**Hosts:** any host (this only changes how Moonlight handles your mouse).

When **Optimize mouse for remote desktop instead of games** is checked, Moonlight does not capture
the mouse, and the pointer can leave the video. Upstream Moonlight then keeps the pointer inside the
video only in exclusive fullscreen, or in fullscreen when this computer has a single display. To
choose this yourself:

1. Open **Settings** > **Input Settings**.
2. Under **Pointer region lock**, choose:
   - **Automatic** (default): upstream's rule above.
   - **Off**: never keep the pointer in the video, for example to reach a second display while
     the stream is fullscreen on the first one.
   - **Always**: keep the pointer in the video also when the stream is in a window.

The setting applies from the next stream. The list is greyed out while the mouse is optimized for
games (the mouse is then captured anyway); if you switch to the remote-desktop mouse while
streaming with the three modifier keys + **M**, the chosen setting applies then too. While streaming, the three modifier keys + **L** still turn the
lock on or off for the rest of that stream, whatever the setting says. If the pointer is locked and
you need it outside the window, release the mouse with the three modifier keys + **Z** as usual.

## Stats overlay and frametime graph

**Hosts:** the overlay works with any host. The host lines need a Vibeshine host.

Turn the stats overlay on with **Settings > Advanced Settings > Show performance stats while
streaming**, or toggle it during a stream:

| Action | Windows and Linux | macOS | Gamepad |
|---|---|---|---|
| Toggle the stats overlay | Ctrl + Alt + Shift + S | Control + Option + Shift + S | Select + L1 + R1 + X |
| Toggle the frametime graph | Ctrl + Alt + Shift + F | Control + Option + Shift + F | Select + L1 + R1 + Y |

This fork adds these lines to the overlay when the information is available:

- **Bitrate** is the video data received over the last moment, in Mbps, without error-correction
  overhead. It is shown on every host, under the "Video stream" line.
- **PyroWave frames with missing packets: n/m** appears on PyroWave streams: n of the last m received
  frames arrived with packets that could not be recovered. It should stay at 0; if it does not, see
  [PyroWave codec](#pyrowave-codec).
- **Glass to Glass Latency (estimate)** is the time from capture on the host to display on your
  screen, with the median, the 95th percentile and an uncertainty bound. It appears when the host
  sends capture timing or when [VRR frame pacing](#vrr-frame-pacing) is active.
- **Host CPU usage** and **Host GPU** (load, encoder load, temperature and video memory) appear on
  Vibeshine hosts that have hardware metrics enabled.
- **Host frame limiter** shows the host's frame limiter setting (On with its limit, On for virtual
  displays, or Off) on hosts that report it.

The **frametime graph** shows planned, submitted and displayed frame intervals during a stream that
uses VRR frame pacing, so you can see where a stutter starts. To show it from the start of every
stream, tick **Settings > Advanced Settings > Show frametime graph while streaming**. It is off by default.

## PyroWave codec

**Hosts:** Vibeshine with PyroWave enabled. If you select PyroWave and the host does not support it,
the stream falls back to a standard codec (H.264, or HEVC/AV1 with HDR) and Moonlight says so before
the stream starts.

PyroWave is a very low latency codec that needs a wired network with several hundred Mbps to spare.
It runs on Windows, Linux and macOS. The shared
[PyroWave user guide](https://github.com/alantian/moonlight-pyrowave/blob/vibe/docs/USER-GUIDE.md)
covers troubleshooting and the other clients.

1. Add and pair a host that supports PyroWave. Until Moonlight has seen such a host, the codec is not offered.
2. Open **Settings > Basic Settings > Video codec** and choose **PyroWave (wired LAN, experimental)**.
   If the entry is missing, wait until the host shows as online on the Computers page and open Settings again.
3. The **Video bitrate** slider now ranges from 5 to 3000 Mbps (in steps that grow with the bitrate, see
   [Video bitrate range](#video-bitrate-range)) and moves to a default that suits
   PyroWave at your resolution and frame rate; the default is never below 200 Mbps. Raise or lower
   it to fit your network. If you had set the bitrate by hand, it is kept but raised to at least
   the PyroWave default; click **Use Default** to get exactly the PyroWave default. When you choose another codec
   again, the bitrate returns to the default for that codec.

   For PyroWave the bitrate is the **total network bandwidth** of the stream: the picture plus error
   correction, packet headers, audio and control. The default is the PyroWave author's picture-quality
   recommendation plus that overhead, for example 285 Mbps for 1080p at 60 FPS, 360 Mbps for 1440p60
   and 365 Mbps for 4K60 (4:2:0, SDR). While the bitrate is on its default (you haven't moved the
   slider and haven't applied a calibration), Moonlight fine-tunes it when the stream starts for the
   host's error-correction setting and the connection's packet size, so the bitrate in the log can be
   a little different from the one in Settings. A bitrate you chose yourself, one from calibration or
   from `--bitrate` is used exactly as set.
4. Run [PyroWave link calibration](#pyrowave-link-calibration) once to find settings that your
   network and this computer can keep up with.

PyroWave needs at least 200 Mbps. If you lower the slider below that, an orange hint appears under
it: "PyroWave needs at least 200 Mbps; below that the picture loses detail." Starting a stream then
also shows the warning "PyroWave is set to N Mbps. It needs at least 200 Mbps; below that the
picture loses detail." The stream still starts.

With **Enable HDR** on, PyroWave streams in 10-bit HDR when this computer's GPU can decode it. If it
can only decode 8-bit PyroWave, Moonlight shows the warning "This PC's GPU driver can't decode 10-bit
PyroWave, so PyroWave streams will be SDR." before the stream starts, and the stream uses PyroWave in
SDR. If the GPU can't decode PyroWave at all, the warning is "This PC's GPU driver can't decode
PyroWave. Using a standard video codec instead."

These settings appear under the bitrate slider while PyroWave is selected:

- **Packet speed (Mbps)** controls how fast each frame is sent. **0** means Automatic, where the host
  chooses the speed from the link; the **Automatic** button sets it back to 0. Lower the value if the
  picture shimmers from packet loss. Calibration fills in a measured value. The range is 0 to 9999 in
  steps of 50, and a change applies to the next stream.
- **Hold Last Good PyroWave Frame** is off by default. When packets are missing, Moonlight keeps
  showing the last complete frame for up to about 100 ms instead of a damaged one.
- <a id="pyrowave-gpu-boost"></a>**PyroWave GPU boost** (Windows and Linux) is off by default. Some
  GPUs, such as AMD's integrated Radeon graphics, power down when they have had nothing to do for a
  few milliseconds, so each PyroWave frame then decodes slowly. With this on, Moonlight gives the GPU
  a little work whenever it has been idle for 5 ms, so it stays ready. It uses slightly more power.
  Try it if the decode time in the stats overlay is high or jumpy at frame rates under about
  100 FPS. Not shown on Macs. The same option is on Android.
- **Enable YUV 4:4:4** (above the bitrate slider) also applies to PyroWave. It gives sharper text
  and needs a higher bitrate.
- **Windows only:** if your network adapter's settings can cause packet loss at these bitrates, an
  orange warning appears with a **Fix it** button and a **Copy command** button. **Fix it** applies
  the change for you; hover over it to read what it will do. **Copy command** copies the command so
  that you can run it yourself.

If Moonlight warns about severe packet loss during a PyroWave stream, packets are being lost without
recovery. Lower the bitrate or the packet speed, or calibrate again.

## PyroWave link calibration

**Hosts:** Vibeshine versions that support the UDP bandwidth test. The host must be online, paired and
idle (not streaming).

Calibration measures your network and this computer's decoder, then lets you apply a resolution,
format and bitrate that work together.

1. Select the PyroWave codec as described [above](#pyrowave-codec).
2. Click **Calibrate PyroWave…** under the bitrate slider in **Settings > Basic Settings**.
3. The dialog opens on **1 of 2 · Connection & quality**. Pick the **Host**. Then choose a quality target:
   - **Minimum** uses half of the codec developer's recommended bitrate and the least bandwidth.
   - **Recommended** uses the developer's recommended bitrate for each format. This is the default.
   - **Moderate** aims for 60% of the link speed, and never less than Recommended.
   - **Maximum** finds the highest bitrate that the connection and this computer can sustain.
4. Click **Test bandwidth** and wait for the result. **Stop test** ends a running test. If you
   change the host or the target afterwards, test again.
5. Click **Test decoder →**. The **2 of 2 · Decoder stress test** page decodes test frames on this
   computer at your frame rate for every resolution and format.
6. Read the table. Each row is a resolution and each cell is a format (4:4:4 or 4:2:0, HDR or SDR)
   with its bitrate and a coloured result:
   - **Any display** means this computer keeps up on any display.
   - **Needs VRR** means occasional slow frames stutter on a fixed-refresh display, and
     [VRR frame pacing](#vrr-frame-pacing) hides them.
   - **VRR · Smooth** means only the Smooth VRR timing preset hides the slow frames.
   - **Can't keep up** means the stream will stutter. You can still select it.
   - **Reduced quality** or **Low quality** means the bitrate is below the developer's recommendation.
   - **No HDR display** means this computer cannot show HDR, so the cell cannot be selected.

   Hover over a cell for the measured details, or click **About results** for an explanation of the colours.
7. Click the cell you want. Moonlight then sets the codec to PyroWave and sets the resolution,
   **Enable YUV 4:4:4**, **Enable HDR**, the video bitrate and the packet speed to the tested values.

With a gamepad or keyboard, use up and down to move, left and right to change the target or the
column, and the select button or Enter to choose. If no host is listed, the dialog explains why: the
host is offline, not paired, busy, or its version has no bandwidth test.

Calibration results are stored once for all hosts. Calibrate again after you change your network or
switch to a different host.

## VRR frame pacing

**Hosts:** any host. Your own display must support variable refresh rate (G-SYNC or FreeSync) and run
at a refresh rate above the stream's frame rate.

1. In **Settings > Basic Settings**, make sure **V-Sync** is ticked. The **VRR** checkbox next to it
   is greyed out without V-Sync.
2. Tick **VRR**. It is off by default.
3. Reconnect the stream if one is running.

Each frame is then presented when it is due instead of on a fixed V-Sync, using a small adaptive
buffer. Streams run in borderless fullscreen while VRR pacing is active. When the display's refresh
rate is not above the stream's frame rate, Moonlight uses its normal frame pacing instead.

More settings appear once **VRR** is ticked:

- **Ultra Low Latency VRR** is off by default. It uses scheduled low-latency presentation on
  Windows 11, on an external Mac VRR display in native fullscreen with the Metal renderer (**Renderer** set
  to **Automatic (Recommended)** or **Metal**), on SteamOS 3.10 or later (Desktop Mode also needs compositor commit
  timing), and on Linux Wayland displays that support scheduled Vulkan presentation. Ticking it
  switches the frame rate from the display's refresh rate to a rate just below it (116 FPS on a
  120 Hz display, listed as "116 FPS (Ultra Low Latency)"); unticking it switches back. A custom
  frame rate you entered is kept as it is, and any frame rate you pick is used as chosen. If the
  system or display doesn't qualify, Moonlight shows a warning when the stream starts and uses
  standard VRR at your chosen frame rate. On a Mac, the stream window goes to native fullscreen on
  that display; if you leave fullscreen or move it to another display during the stream, Moonlight
  keeps the frame rate and switches to normal frame pacing for the rest of the stream. Turning
  **V-Sync** or **VRR** off switches the frame rate back like unticking Ultra Low Latency VRR.
- **VRR timing > Preset** offers **Low Latency**, **Balanced** (the default), **Smooth** and
  **Custom**. Low Latency keeps the buffer smallest and Smooth keeps timing steadiest. The four values
  below the preset (buffer allowance, timing target, history window and frame interval tolerance)
  can be changed by hand, which switches the preset to Custom.
- **Reduce judder** is on by default. It smooths small variations in frame timing and can add a small delay.
- **High-performance GPU power while streaming** is shown on Linux only and is off by default. It
  keeps an AMD GPU at its high clocks for the whole stream and uses more power.
- **Settings > UI Settings > Hide VRR buffer limit warnings** turns off the in-stream warning about
  the VRR buffer limit.
- The **VRR diagnostics** group has **Trace VRR frames for debugging**, which records frame traces to
  a `vrr-diagnostics` folder on your Desktop, and buttons to export the latest recording as a ZIP and
  to open the folder. Leave tracing off unless you are investigating a problem, because it uses disk space.

Changes to the timing settings and to Reduce judder take effect after you reconnect the stream. To
check that VRR pacing is active, open the [stats overlay](#stats-overlay-and-frametime-graph): it
shows the VRR buffer and pacing lines, and the frametime graph becomes available.

## Fractional V-Sync

**Hosts:** any host. Windows and Linux (Wayland); not shown on macOS.

For a display that refreshes at 2, 3 or 4 times the stream's frame rate, such as a 60 FPS stream
on a 120 Hz, 180 Hz or 240 Hz display. Without it, a frame that arrives a little early can replace
the previous one after a single refresh, so frames alternate between 1 and 3 refreshes and motion
judders slightly.

1. In **Settings > Basic Settings**, tick **V-Sync** and **Frame pacing**. **Fractional V-Sync** is
   greyed out without both.
2. Tick **Fractional V-Sync**. It is off by default.
3. Reconnect the stream if one is running.

Each frame then stays on screen for exactly the same number of refreshes (two for 60 FPS on 120 Hz).
Frames that arrive early wait for their turn, which adds a few milliseconds of delay; that is why
it is off by default. It does nothing when the refresh rate is not such a multiple (60 FPS on 144 Hz)
or while [VRR frame pacing](#vrr-frame-pacing) is active. To check that it is active, export the
debug log after a stream (see [Debug logging and log export](#debug-logging-and-log-export)): it
contains "Fractional V-Sync: holding each frame for 2 refreshes". The command-line option is
`--fractional-vsync` / `--no-fractional-vsync`.

## Video Super Resolution

**Hosts:** any host. The setting is shown on Windows and Linux only.

Tick **Settings > Advanced Settings > Video Super Resolution (GPU upscaling)**. It is off by default
and takes effect at the start of the next stream. It upscales the picture on the GPU when the stream
resolution is smaller than the window or display, and it uses more GPU power.

- **Windows:** uses NVIDIA RTX Video Super Resolution or Intel Video Super Resolution. On NVIDIA,
  also enable RTX Video enhancement in the NVIDIA driver settings. Other GPUs are not affected.
- **Linux:** uses a sharper Lanczos upscaler when the Vulkan renderer is in use.

It works on SDR streams only. HDR and PyroWave streams are not changed. The checkbox is greyed out
when **Video decoder** is set to **Force software decoding**.

## DualSense haptics and speaker audio

**Hosts:** Vibeshine only. Other hosts fall back to normal rumble.

The setting is **Settings > Gamepad Settings > Native DualSense haptics and speaker audio (Vibeshine
hosts)**. It is off by default; tick it to use it. While it is off you get normal rumble on every
host. If you used an earlier version of this fork, where it was on by default, the update turns it
off once; tick it again and it stays on.

Connect a DualSense or DualSense Edge controller to the computer that runs Moonlight, over USB or
Bluetooth, before you start the stream. Games on the host that support DualSense haptics then play
them through the controller, and controller speaker audio comes out of the controller. It works on
Windows, Linux and macOS.

## Rumble feel and intensity

**Hosts:** any host.

Both settings are in **Settings > Gamepad Settings**.

- **Rumble feel** has two choices. **Original** is the default and plays rumble exactly as the host
  sends it. **Haptic** lifts quiet detail and keeps short pulses crisp, for a feel closer to a DualSense.
- **Controller rumble intensity** is a slider from 0% to 200% in steps of 5%. 100% is the default and
  the original strength, and 0% turns rumble off. It scales both controller and trigger rumble. It
  does not change native DualSense haptics.

## Stick outer dead zone and trigger dead zone

**Hosts:** any host.

Both settings are sliders in **Settings > Gamepad Settings**, below **Controller rumble intensity**. Both
are 0% (off) by default, which leaves sticks and triggers exactly as before. They apply to every
gamepad and take effect at the start of the next stream.

- **Stick outer dead zone** (0% to 50%): a stick pushed to (100% − the setting) of its travel already
  sends full deflection, and the travel below is stretched to match; the direction is kept. Raise it
  if a worn stick never reaches full speed or a full diagonal. Example: at 10% a stick that only gets
  to 90% of its range still reaches full. Leave it at 0% otherwise: it leaves less room for fine aim
  near the edge.
- **Trigger dead zone** (0% to 30%): light presses up to the setting read as released, and the rest of
  the travel is stretched so a full pull still sends full. Raise it if a resting trigger presses by
  itself (a "ghost" trigger in a game). With the Steam Controller (2026) driver, a set value
  replaces that controller's built-in 13% trigger dead zone (0% keeps the 13%).

To check it, open a gamepad tester on the host (for example the controller page in Steam's settings):
with the stick held against the rim, the axis should read full once the outer dead zone is above the
amount the stick falls short.

## Smooth gamepad mouse movement

In **Settings > Gamepad Settings**, enable **Enable mouse control with gamepads by holding the 'Start' button**
and **Smooth gamepad mouse movement**. The second option is off by default.

During a stream, hold Start and release it to switch to mouse control. Push either stick slightly
for fine adjustments or farther to cross the screen quickly. Both sticks keep their usual bindings.
Hold and release Start again to return to gamepad input.

## Steam Controller (2026)

**Hosts:** Vibeshine only for the full controller. Other hosts see a standard controller.

Moonlight can drive a 2026 Steam Controller itself, so a Vibeshine host sees a real Steam Controller:
both trackpads, gyro, grip buttons and grip sensors, battery, and Steam's own haptics. Other
controllers are not affected.

1. Connect the controller to the computer that runs Moonlight. All three ways work: the USB cable,
   the wireless puck, or Bluetooth LE (pair it in the system's Bluetooth settings first).
2. Close Steam on that computer, or turn Steam Input off for the controller. Steam and Moonlight
   cannot both use it.
3. On Linux only, add the udev rule from
   [docs/steam_controller.md](docs/steam_controller.md#before-the-first-stream), then unplug and
   replug the controller. On macOS, if prompted, allow Moonlight in **System Settings > Privacy & Security > Input Monitoring**, then quit and reopen Moonlight.
4. Tick **Settings > Gamepad Settings > Drive a Steam Controller (2026) directly (USB, wireless puck
   or Bluetooth LE)**. It is off by default.

The same group has the options that start with **Steam Controller:** (gyro and accelerometer,
trackpads as DualShock touchpad halves, grip buttons, rumble hold limit, stretch sticks to a full
circle) and three for Bluetooth LE haptics. **Steam Controller: rumble hold limit** applies only to
reports relayed by Steam. Ordinary game rumble continues until the host sends a stop or 30 seconds
pass. When background gamepad input is off, losing focus stops rumble.

**Moonlight's controller shortcuts work as with any other controller.** On the Steam Controller,
Select is **View** and Start is **Menu**. This is the same on Windows, Linux and macOS.

- Leave the stream: hold **Menu + View + L1 + R1**.
- The [gamepad stream menu](#gamepad-stream-menu): **View + L1 + R1 + A** opens and closes it; move
  with the D-pad, **A** selects, **B** goes back. While the menu is open the game gets nothing from
  the Steam Controller.
- The [stats overlay and frametime graph](#stats-overlay-and-frametime-graph): **View + L1 + R1 + X**
  and **View + L1 + R1 + Y**.
- **Swap A/B and X/Y gamepad buttons** and **Enable mouse control with gamepads by holding the
  'Start' button** (hold **Menu**) apply to it.
- On the reconnect screen, **B** or **View** cancels the reconnect.

Hold only the buttons of the shortcut. Resting your hands on the grips or touching the sticks is
fine, but a grip button, a trackpad click or a fully pulled trigger held at the same time turns the
shortcut into normal game input.

With **Force gamepad #1 always connected** ticked, the Steam Controller and other gamepads all act
as player 1 and their input is combined, as for any two gamepads.

**If Moonlight crashes or is killed during a stream,** the controller stays without its
keyboard-and-mouse mode on the desktop. Unplug and replug it (cable or puck), switch it off and on,
or start Steam. After a normal end of the stream Moonlight restores it.

Do not start a controller firmware update from Steam while streaming. Update with the controller
connected to a computer that runs Steam. More detail, including log lines, is in
[docs/steam_controller.md](docs/steam_controller.md).

## Read controllers on their own thread

**Hosts:** any host. Windows, macOS and Linux builds that use SDL3 (all current builds; not Steam Link).

Normally Moonlight reads your gamepads once per millisecond, together with the rest of the
stream's events, so a button press waits about half a millisecond on average before it is even
read. With this setting a separate thread reads them every quarter millisecond and hands the
input over at once. The gain is small (a few tenths of a millisecond); it is meant for players who
care about every bit of input latency, for example with a 1000 Hz controller.

1. In **Settings > Gamepad Settings**, tick **Read controllers on their own thread**. It is off by default.
2. Start a stream. The setting takes effect from the next stream.

What to expect: nothing changes in how the controllers behave (key combinations, mouse mode,
rumble, hot-plugging are as before). It costs a little CPU while a gamepad is connected; without
a gamepad the thread only checks every 20 ms. Controllers driven by Moonlight's own Steam
Controller (2026) driver are already read on their own threads and are not affected.

To see it working, turn on [debug logging](#debug-logging-and-log-export): the log shows
`Reading gamepads on their own thread, every 250 us` at the start of the stream. If your build
uses the older SDL2 library, it shows `Reading gamepads on their own thread needs sdl2-compat
(SDL3)` instead and gamepads are read as usual.
For a single stream from the command line, use `--gamepad-poll-thread` / `--no-gamepad-poll-thread`.

## Pen input (Windows)

**Hosts:** Sunshine or Vibeshine hosts that support pen input. On GeForce Experience and older
hosts the pen keeps working as a mouse.

**Platforms:** Windows only. The setting is hidden on macOS and Linux.

By default a pen or drawing tablet moves the host's mouse pointer: no pressure, no tilt. To send it
as a pen instead:

1. Open **Settings > Input Settings** and turn on **Treat stylus as pen**.
2. Start a stream (the setting takes effect when a stream starts).
3. Use the pen in a drawing app on the host (for example Krita or Photoshop).

What the host gets:

- **Pressure** while the pen touches, and **tilt** if your pen reports it.
- The **eraser** end (or an eraser button) as an eraser.
- The **lower side button** as the pen's barrel button. On a Windows host, holding it while tapping gives a right click.
- **Hover:** the pointer follows the pen above the surface without clicking.
- Side buttons that your tablet driver turns into a **middle click** or **back / forward** click
  (for example Wacom's default for the upper button) go to the host as those mouse buttons.

How to tell it works: in a drawing app on the host, line width or opacity changes with pressure.
With the setting on, Windows also stops drawing its tap ripples and press-and-hold rings over the
stream window.

If the host does not support pen input, nothing changes: the pen moves the mouse as before.

## Spatial audio (macOS)

**Hosts:** any host. The setting is shown on macOS only and needs an Apple silicon Mac.

1. In **Settings > Audio Settings**, set **Audio configuration** to **5.1 surround sound** or
   **7.1 surround sound**. The spatial audio setting is greyed out with Stereo.
2. Set **Spatial audio (surround on headphones and built-in speakers)** to **Enabled**. It is
   **Disabled** by default.
3. Optionally tick **Enable head-tracking**. This needs Apple or Beats headphones that support it.

Surround streams are then played as spatial audio on headphones, built-in MacBook speakers and
two-channel USB audio devices.

## Adaptive audio buffer

**Hosts:** any host. All platforms (Windows, macOS, Linux); it applies to Moonlight's standard
audio output, not to the macOS spatial audio renderer.

Turn it on if the stream's audio crackles or cuts out briefly on Wi-Fi or another network that
sometimes holds packets back and then delivers them in a burst.

1. In **Settings > Audio Settings**, tick **Adaptive audio buffer**. It is off by default.
2. Start a stream. The setting takes effect from the next stream.

What to expect: playback starts after 20 ms of audio is buffered. When the audio runs out after a
delivery gap of 30 ms or more, Moonlight pauses the sound and waits until it has buffered the
length of the gap plus 60 ms (at most 180 ms) before playing again, and keeps the burst of late
packets instead of throwing most of it away. The buffer target only grows during a stream, and
the extra delay is not worked off again: it lasts until the stream ends (or until Moonlight
reopens the audio device, for example after you switch the output device); the next stream starts
over at 20 ms. Queued audio is capped at 220 ms. The result is fewer crackles, at the price of more
audio delay after the first stall (up to about 0.2 s, so sound can lag slightly behind the
picture). Over a long stream the delay can also creep up slowly towards that cap when the host's
and your audio device's clocks run at slightly different speeds. On a wired or steady connection
there is usually nothing to gain; leave it off there. Muting (for example "Mute audio stream when
Moonlight is not the active window") does not count as a stall.

To see it working, turn on [debug logging](#debug-logging-and-log-export): the log shows
`Adaptive audio buffer refill: gap … ms, target … ms` for each refill, and a summary
`Adaptive audio buffer: … refills, final target … ms` when the stream ends.
For a single stream from the command line, use `--adaptive-audio-buffer` / `--no-adaptive-audio-buffer`.

## Audio catch-up

Under **Settings > Audio Settings**, enable **Adaptive audio buffer** and then
**Audio catch-up**. Both are off by default. Start a new stream with the standard
SDL audio output on Windows, Linux or macOS. Spatial audio on macOS and the
native Steam Link audio backend bypass this option.

If the queue stays at least 10 ms above its target for two seconds, Moonlight
trims short pieces of decoded audio and crossfades the join across all channels.
The extra delay should gradually shrink. The refill target itself stays the same.
Look for `Audio catch-up: trimmed` in debug logs. After the queue runs dry
following a trim, Moonlight waits longer before trying again.

For one stream, use `--adaptive-audio-buffer --audio-catch-up` or turn catch-up
off with `--no-audio-catch-up`.

## Auto-reconnect

**Hosts:** any host.

The setting is **Settings > Host Settings > Reconnect automatically if the connection drops**. It is on
by default. Untick it to return to the stock behaviour, where a lost connection ends the stream with
an error.

When the network connection to the host is lost during a stream, Moonlight shows "Connection lost.
Reconnecting (attempt 1 of …)..." and tries to resume the same session a few times before it gives
up. It does not reconnect when you end the stream yourself or when the host ends it.

To stop reconnecting and leave the stream, press **Esc**, controller **B** or **Select**, close the
stream window, or use the disconnect shortcut: the three modifier keys + **Q**. Moonlight returns to the
app list without an error message and does not quit the game on the host. The three modifier keys +
**E** also closes Moonlight. The cancel takes effect within a fraction of a second, even while Moonlight
is still waiting for the host to answer.

If the connection drops because the game exited on the host (for example you quit it from inside the game),
Moonlight asks the host whether a game is still running. If none is, the stream ends like a normal game exit,
without reconnecting and without an error message.

## Wait through network dropouts

**Hosts:** any host, but it only helps when the host also waits longer (see below).

The setting is **Settings > Host Settings > Wait through network dropouts**: Off (10 seconds), 15, 20,
30 or 60 seconds. It is Off by default.

Normally a stream ends (or, with [auto-reconnect](#auto-reconnect), starts reconnecting) after 10
seconds without any contact with the host. With a longer wait, Moonlight keeps the stream open
through a short network outage, for example while Wi-Fi roams between access points or a VPN moves
between networks. The picture freezes and input does not reach the host until the network returns;
then the stream continues where it was, without a reconnect.

**The host must wait too.** The host has its own timeouts and ends the session when they run out first; with their
defaults it drops a silent client after about 5 to 10 seconds, so without raising them this setting changes nothing.
Set them (in milliseconds) at least as long as the wait you choose here:

- **Vibeshine:** **Ping Timeout** (`ping_timeout`, 10000 by default) *and* **Control Peer Timeout**
  (`control_peer_timeout`, 0 by default) in the Web UI under **Configuration > Network**, or e.g.
  `ping_timeout = 30000` and `control_peer_timeout = 30000` in its config file. With Control Peer Timeout left at 0
  the host's control connection gives up after about 5 seconds of silence.
- **Sunshine v2026.1214 or newer:** **Ping Timeout** (`ping_timeout`, Configuration > Network) is enough.
  Older Sunshine releases drop a silent client after about 5 seconds whatever Ping Timeout says.

Otherwise Moonlight waits for nothing (with auto-reconnect on, a longer wait then only delays the reconnect).

If the wait runs out, the error says "The connection stayed silent for longer than the N-second
wait set in "Wait through network dropouts", or the host ended the session". With [debug
logging](#debug-logging-and-log-export) on, the log shows `Wait through network dropouts: N s` at
the start of each connection.

## Other Wake Addresses

**Hosts:** any host (this happens only on your device).

**Wake PC** sends a Wake-on-LAN packet to the MAC address the host reported while it was online.
If the PC has another network adapter that can wake it while the one used for streaming cannot
(for example a wired port next to the Wi-Fi card that you stream over), add that adapter's MAC
address here and **Wake PC** wakes the PC through both.

1. On the Computers page, open the menu of the PC tile: right-click the tile, press and hold it on a
   touchscreen, press the Menu key, or press X on a gamepad.
2. Choose **Other Wake Addresses**.
3. Type the MAC addresses, separated by commas or spaces: `00:11:22:33:44:55`, `00-11-22-33-44-55` and
   `001122334455` all work, up to 8. Press **OK**. Leave the field empty to remove them.

A MAC address that is not valid is refused and nothing is saved: the dialog opens again with a message
and what you typed. The addresses are
listed in the tile's **View Details** and are removed with the PC. On Windows, the MAC address of an
adapter is the "Physical address" in `ipconfig /all`; the adapter must have Wake-on-LAN turned on.

## List apps as JSON

Pair the PC in Moonlight and keep it online. From a terminal, replace `Gaming PC`
with its name, UUID or address. Quote names that contain spaces.

- Windows or Linux — `moonlight list --json "Gaming PC"`
- macOS — `/Applications/Moonlight.app/Contents/MacOS/Moonlight list --json "Gaming PC"`

A successful request prints one UTF-8 JSON line to standard output. Check that
`schema` is `1` and that `host.name` and `host.uuid` identify the intended PC.
Each entry in `apps` has `name`, numeric `id` and `hdrSupported`. Hosts may
also supply an app `uuid` or a `sources` array of launcher IDs. Local settings
such as hidden apps are omitted. An empty library gives `"apps":[]`.

Add `--verbose` for progress on standard error. Use `--csv` or `--json` separately.
If the command fails, check the exit status and the message on standard error.

## List saved PCs

Run `moonlight hosts` from a terminal. On macOS, use
`/Applications/Moonlight.app/Contents/MacOS/Moonlight hosts` if Moonlight is outside your PATH.
The command prints one address per saved PC with a known address, including offline PCs.
It omits the default port and shows nonstandard ports as `192.0.2.1:48001` or
`[2001:db8::1]:48001`. An empty list produces no output. Moonlight does not poll or wake PCs.

## Deep links

**Hosts:** any host that is already paired.

A link of this form starts a stream from a browser, a launcher or a script:

```
moonlight://stream?host=<host>&app=<app name>
```

- `host` is the PC's name as shown in Moonlight, its address, or its UUID. A name may have up to 64
  characters, including spaces and accented or other letters, but no control or formatting characters
  (such as line breaks or invisible text-direction marks) and none of `/ \ ? # @`, and it can't be only spaces. It must match the name of a paired PC exactly (upper/lower case does not matter). Encode
  spaces and other special characters with `%`, for example `host=Gaming%20PC`, or `host=B%C3%BCro`
  for "Büro". A link that breaks this rule fails with "Invalid moonlight:// link", followed by the
  rule. If two paired PCs share the name, Moonlight says "More than one paired computer matches …";
  use the UUID instead.
- `app` is the app's name as shown in Moonlight. Encode spaces as `%20`, for example
  `moonlight://stream?host=gaming-pc&app=Steam%20Big%20Picture`.

Deep links require a saved certificate pin and a cached app list. If your PC uses a publicly
trusted certificate without a saved pin, open the PC directly in Moonlight.

Moonlight opens and asks "A link wants to start streaming … from host …. Start streaming?". The stream
starts only after you choose **Yes**. A link can never pair a host or pass other
options, and it never quits a running app on its own. If another app is already running on the host,
Moonlight asks before quitting it. A link opened while Moonlight is already running opens a second
Moonlight window that asks the same question; while a stream is running, that window says "A stream
is already running. End it before opening a moonlight:// link." and closes. A link that is malformed or names a host that is not paired does not start a stream;
Moonlight shows an error and closes.

The link type is registered by the Windows installer, by the macOS app once it has been opened, and
by the Linux desktop entry (a bare AppImage has to be integrated into your desktop menu first). To
test a link from a terminal:

- Windows: `start "" "moonlight://stream?host=gaming-pc&app=Desktop"`
- macOS: `open "moonlight://stream?host=gaming-pc&app=Desktop"`
- Linux: `xdg-open "moonlight://stream?host=gaming-pc&app=Desktop"`

## Match the display's resolution and refresh rate

**Hosts:** any host. The host just receives an ordinary resolution and frame rate request.

Useful on a laptop that you use on its own screen and on an external monitor: the stream follows
the display it opens on instead of one fixed choice.

1. Open **Settings > Basic Settings**. Under **Resolution and FPS**, turn on
   **Match the display's resolution**, **Match the display's refresh rate**, or both. Both are off
   by default.
2. Keep a sensible resolution and frame rate selected in the two lists above them. They are used
   when the display can't be read, and when its resolution is above what this PC's decoder
   supports.
3. Move the Moonlight window to the display you want to stream on and start the stream.

Each time a stream starts, Moonlight reads the display that shows its window (the stream opens on
the same display):

- **Resolution:** the display's native resolution, the same value as the "Native" entry in the
  resolution list, read at that moment rather than when Settings was opened. On a Mac with a notch,
  the resolution below the notch ("Native (Excluding Notch)") is used unless **Display mode** is
  **Fullscreen**, which uses the whole screen.
- **Refresh rate:** the display's current refresh rate, rounded (59.94 Hz becomes 60 FPS).
- **Bitrate:** if the bitrate is the default (you haven't moved the slider, or clicked **Use
  Default**), it is the default for the resolution and frame rate actually used. A bitrate you
  chose yourself is kept.

The command-line options `--720`, `--1080`, `--1440`, `--4K`, `--resolution` and `--fps` win over
these settings for that stream, and a bitrate given with `--bitrate` is used as given.

**How to tell it works:** turn on the stats overlay while streaming; the video line shows the
stream's resolution and frame rate. Moonlight's log (see
[Debug logging and log export](#debug-logging-and-log-export)) has a line starting with "Match the
display" that names the screen and the mode used.

## Video packet size

Leave **Settings > Advanced Settings > Video packet size** on **Automatic (Recommended)**
for normal use. If video loses frames in bursts through a VPN, try **1200 bytes** or
**1024 bytes** and reconnect. Check packet loss in the [stats overlay](#stats-overlay-and-frametime-graph).

A fixed size overrides automatic remote detection, including the 1024-byte remote limit.
**1392 bytes** is the normal local size. An existing custom value stays in effect until
you pick a preset. The PyroWave calibration test also uses this setting.

## Video bitrate range

**Hosts:** any host. The host may apply less than you choose.

The **Video bitrate** slider in **Settings > Basic Settings** goes from 0.5 to 2000 Mbps for H.264,
HEVC and AV1, and from 5 to 3000 Mbps with PyroWave. The upstream **Unlock bitrate limit** checkbox
is gone; it is no longer needed. The default for your resolution and frame rate is unchanged; click
**Use Default** to return to it. The `--bitrate` command-line option warns outside the same range.

The slider moves in steps that grow with the bitrate, so it stays precise where most streams are:
0.5 Mbps up to 3 Mbps, 1 Mbps up to 10 Mbps, then 12, 15, 18, 20, 25, 30 Mbps, 10 Mbps up to 80 Mbps,
then 100, 120, 150 Mbps, 50 Mbps up to 500 Mbps, 100 Mbps up to 1000 Mbps and 250 Mbps up to
2000 Mbps (2500 and 3000 Mbps with PyroWave). Android and iOS use the same steps. For the keyboard
and gamepad keys, see [Coarse bitrate steps in Settings](#coarse-bitrate-steps-in-settings). A bitrate
between two steps (the default, the `--bitrate` option or **Calibrate
PyroWave…**) is shown and kept exactly until you move the slider.

Why 2000 Mbps: above about 2100 Mbps, Sunshine and Vibeshine hosts can't set up an H.264, HEVC or
AV1 encoder, so the stream may fail to start. PyroWave has no such limit on the host.

Only choose a high bitrate on a wired network that can carry it. GeForce Experience hosts never
stream above 100 Mbps. A Sunshine or Vibeshine host can apply a lower limit that is set on the host.

## Coarse bitrate steps in Settings

**Hosts:** any host.

Select the **Video bitrate** slider in **Settings > Basic Settings** with the keyboard or a gamepad.
A line under the slider lists the steps while it is selected.

| Step | Windows and Linux | macOS | Gamepad |
|---|---|---|---|
| One step of the slider | Left / Right arrow | Left / Right arrow | D-pad left / right |
| At least 10 Mbps | Page Up / Page Down | Page Up / Page Down (Fn + Up / Down arrow) | LB / RB |
| At least 100 Mbps | Ctrl + Page Up / Page Down | Command + Page Up / Page Down (Fn + Command + Up / Down arrow) | LT / RT |

The slider's steps grow with the bitrate (see [Video bitrate range](#video-bitrate-range)). The
10 Mbps and 100 Mbps keys move to the nearest step at least that far away, so above 500 Mbps, where
the steps are 100 Mbps or more, each press moves one step.

## Debug logging and log export

**Hosts:** any host.

1. Tick **Settings > Debug logging > Enable debug logging**. It takes effect immediately and stays on
   until you untick it. Restart Moonlight to also capture startup and graphics details.
2. Reproduce the problem, then quit the stream.
3. Click **Export logs (ZIP)** in the same group. The ZIP is saved to your Desktop. It holds the five
   most recent logs and basic system information. Host IP addresses and pairing data are removed, and
   nothing is uploaded.

**Open log folder** opens the folder with the log files, and the group shows the path of the current log file.

To turn debug logging on for a single run without changing the setting, start Moonlight with
`--debug` or with the environment variable `MOONLIGHT_DEBUG=1`:

- Windows: `Moonlight.exe --debug`
- Linux: `moonlight --debug` or `MOONLIGHT_DEBUG=1 moonlight`
- macOS: `open -a Moonlight --args --debug`

## Command-line options

These options are added to Moonlight's `stream` command, for example
`moonlight stream <host> "<app>" --vrr`. They apply to that one stream and do not change your saved settings.

| Option | Effect |
|---|---|
| `--video-codec PyroWave` | Use the [PyroWave codec](#pyrowave-codec). Without `--bitrate`, a PyroWave default bitrate is used unless PyroWave is already your saved codec. |
| `--vrr` / `--no-vrr` | Turn [VRR frame pacing](#vrr-frame-pacing) on or off. |
| `--vrr-smooth-frame-timing` / `--no-vrr-smooth-frame-timing` | Turn **Reduce judder** on or off. |
| `--video-super-resolution` / `--no-video-super-resolution` | Turn [Video Super Resolution](#video-super-resolution) on or off. |
| `--steam-controller` / `--no-steam-controller` | Turn the [Steam Controller (2026)](#steam-controller-2026) driver on or off. Its options have `--steam-controller-…` switches too, listed in [docs/steam_controller.md](docs/steam_controller.md#preferences-settings-gamepad-settings). |
| `--auto-reconnect` / `--no-auto-reconnect` | Turn [auto-reconnect](#auto-reconnect) on or off. |
| `--audio-catch-up` / `--no-audio-catch-up` | Turn [Audio catch-up](#audio-catch-up) on or off with the adaptive buffer. |
| `--adaptive-audio-buffer` / `--no-adaptive-audio-buffer` | Turn the [adaptive audio buffer](#adaptive-audio-buffer) on or off. |
| `--gamepad-poll-thread` / `--no-gamepad-poll-thread` | Turn [reading controllers on their own thread](#read-controllers-on-their-own-thread) on or off. |
| `--debug` | Turn [debug logging](#debug-logging-and-log-export) on for this run. It works with every command. |
