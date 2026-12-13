# Split/Second overlay

A HUD drawn into Split/Second (PC) itself: a minimap of the road, live
standings with gaps, and a rev gauge with gear and speed. It reads the game's
memory and draws over its picture; it changes nothing in the game and sends
nothing anywhere.

![The HUD in a race, drifting: standings top left, the map bottom left, the rev gauge bottom right](docs/race.jpg)

| On a straight, a power play ahead | In traffic at the start |
|---|---|
| ![On a straight under a power play, a rival ahead](docs/straight.jpg) | ![In traffic at the start, the standings with gaps to you](docs/traffic.jpg) |

## Install

1. Download `splitsecpclive-overlay.zip` from the
   [latest release](https://github.com/splitsecpclive/overlay/releases/latest).
2. Put `dinput8.dll` from it into the game's folder, next to `SplitSecond.exe`
   (Steam: right-click the game, Manage, Browse local files).
3. Start the game. The HUD shows during races.

The game then runs in a borderless window covering the screen instead of
exclusive fullscreen, at the resolution it is set to. The game has no
windowed mode of its own, and in exclusive fullscreen an alt-tab can freeze
it for good, with or without this overlay; in the window, alt-tab is an
ordinary switch. `borderless=0` in `overlay.ini` (next to the DLL) turns this
off.

Changing the resolution in the game's options works in that window too: the
display mode is never switched, so other monitors are not disturbed. (The
game still renders at the resolution chosen, then presents it at the window's
size.)

To remove it, delete `dinput8.dll` (and `overlay.ini`, `overlay.log`) from
that folder. The game loads it as its DirectInput DLL and the overlay passes
those calls on to Windows' own, so controls work as before.

If another mod already uses a `dinput8.dll` (an ASI loader, say), use
`splitsecpclive-overlay.asi` from the zip instead: put it where that loader
looks for `.asi` files (the game's folder, or its `scripts` or `plugins`
folder) and leave our `dinput8.dll` out. With both installed by mistake, only
one copy runs.

Keys: **F7** km/h or mph, **F8** HUD on or off, **F9** map zoom, **F10**
debug view; the HUD shows each key beside what it changes, as key caps in
the game's own style. The map works on every track: it is drawn from the game's own
track data.

## What it shows

`overlay.dll` draws a HUD into Split/Second itself, only while a race is
running. The HUD is drawn *under* the game's own UI, just before the game's
2D renderer draws: the cinematic letterbox bars, the pause menu (the byte at
`0xD8B104`; online the race goes on behind it), a wreck's replay and a
takedown's instant replay, and the results screen (you have finished: your
laps reach the race's lap count, taken from any car with a valid one, as the
local player's own can read `0xDEADBEEF`) all paint over it, so it never has
to be clipped. It does follow the game's own car-side HUD (position, lap and
power meter beside the car): gone the instant that one stops being drawn in
a pause, a wreck, a replay or the results, and back over the same fade the
game plays at the start of a race - a second's hold, then the dial movies'
own roughly one-second fade in. Before that movie is known (the first frames
after a load) the race's state is used instead.

(How that insertion point was found - the game's UI renderer call sites, the
full-size frame target and its `StretchRect` to the backbuffer - is in the
server repository's `docs/game-internals.md`, "The rendered frame".)

The game's own car-side readouts (your position, the lap, the power meter
beside the car) are movies the game composes on a 1280x720 stage and then
renders into a 512x288 texture that it stretches, which is why their text
looks blocky. The
overlay lets that one texture be created at the movie's own size instead, so
its text is drawn at full resolution; the movie itself is untouched, so its
animations and the power level are exactly the game's.

- **Top left: the race.** Lap (laps completed + 1, of the lap count at
  `cLaps+0x8C`; both match the game's own HUD), race time, a bar with
  every car's progress along the lap, and the live standings with each car's
  gap to you (metres, or yards and miles with mph; laps past a lap; + behind
  you, - ahead).
- **Bottom left: a map**, a zoomed-out chase view from behind and above your
  car, turned with the game camera (looking left, right or back turns it too), with no panel behind it and faded out
  towards its sides: the road from the game's own AI track graph (its nodes,
  their headings and widths, joined by smooth curves; only the sections open
  now; one that opened and closed again in this race, such as a shortcut,
  stays in grey), the other cars as hexagons (grey AI, pink players and
  yellow unnamed drone cars in the tutorial and survival; every marker has a
  black rim, and so does your chevron; staged drones below the track are
  hidden until they are placed on it), and you as a chevron;
  a wrecked car fades out until it respawns, here and on the lap bar.
- **Bottom right: a rev gauge** in the style of the game's power bar:
  engine RPM as glowing radial stripes with rounded corners, cyan up to the
  red line and red from there to the rev limiter (the gauge's end), a faint
  dot where a stripe is unlit, a thin frame, notches every 1000 rpm without
  numbers, and red stripes past the end that flash at the shift point. In the middle the gear (N standing, R rolling
  backwards; the gearbox's gear, so the engine sound's extra upshifts in
  top gear show only as the revs dropping)
  and the speed (km/h, or mph with F7). The gauge and the map come and go
  with the rest of the HUD (at the start with the game's own car HUD, after
  the intro and its letterboxed countdown) and stop on the results screen.
  While you are wrecked (handling block `+0xF60` is 2, from the crash
  through its replay to the respawn, or 1 after a survival bomb; the vehicle
  state `+0x67C` also leaves 0x1D, the state it drives and sends updates in,
  through the crash cinematic) or the game cuts away, as for an instant
  replay of a takedown (its camera more than 25 m from your car; driving, it
  stays within about 8 m), the HUD goes at once with the game's car HUD and
  the bars cover the rest, because it is drawn under the UI.
  The game's power bar already shows drifts, so the gauge does not. Gear and RPM
  are the engine sound's own (the server repository's `docs/game-internals.md`, "Gear and engine
  RPM").

The debug layer (F10, off by default) adds the full-screen projection (the
road, the game's AI line, every car's bounding box and name in the game
camera's own projection), the AI line, your trail and the cars' names on the map,
and steering, slip and RPM readouts.

Everything comes from the game's memory, with the addresses in the server
repository's `docs/game-internals.md` (github.com/splitsecpclive/server).

## Build

Needs Visual Studio with the C++ tools (any recent one; `build.cmd` finds it
with `vswhere`, or set `VSDEVCMD` to its `VsDevCmd.bat`). The game, and so the
DLL, is 32-bit. `build.cmd` writes `build\x86\dinput8.dll` and
`build\x86\splitsecpclive-overlay.asi` (the release builds for players) and
`build\x86\overlay.dll`, a development build that can replace a running
injected copy. `eject.exe` is built too. Pushes to `main` are built by GitHub
Actions; release-please keeps a release pull request from the Conventional
Commits, and merging it publishes a release with the zip.

For development, an `overlay-track.bin` next to the DLL replaces the game's
track graph on the map with the website's Downtown reconstruction (the road
edges from where cars drove; a live map from the server is planned instead).
`make_data.py` writes it, with the server repository (for
`mods/local-state/probe.py`) and the website checked out next to this one:

```
python make_data.py build\x86 --server ../server --web ../web
```

To try a build without restarting the game, inject the development
`overlay.dll` into the running game with the server repository's
`mods/telemetry-log` injector:

```
set dev=overlay-%RANDOM%.dll
copy build\x86\overlay.dll build\x86\%dev%
..\server\mods\telemetry-log\build\x86\inject_pid.exe <pid> build\x86\%dev%
build\x86\eject.exe <pid>      unloads the running one
```

A new development copy from a different path replaces the running one: it
signals the old copy to unload, waits for it to release the instance, and
takes over. An installed release `dinput8.dll` or `.asi` still prevents an
injection. Injecting the same file path again does nothing, because Windows
returns the already-loaded module; use a fresh copy with a new name, as above.

When the game runs under a debugger, inject only once it has reached the
main menu and settled: injecting during startup, while shader compilation
is still loading `d3dcompiler_42.dll` repeatedly, races the debugger's
thread suspension and trips the game's heap checks (`HEAP: Free Heap block
modified after it was freed`, game frozen at the debugger prompt - seen
2026-12-13). At a stable menu the same injection is clean.

Keys, while the game has focus: **F7** switches the speed between km/h and
mph (kept in `overlay.ini` as `units`); **F8** shows or hides the HUD; **F9**
zooms the map (60, 150, 300, 600, 1200 m of road in view; 300 by default);
**F10** turns the debug layer on and off. It logs to `build\x86\overlay.log`.

Settings, in `build\x86\overlay.ini` (read every 30 frames):

```
[overlay]
lead=0.033        seconds to move cars along their velocity (they trail the picture)
width_scale=0.5   each road edge is the node width times this from the centre
borderless=1      run in a borderless window, not exclusive fullscreen (read
                  once, when the game creates its device)
```

Creating `build\x86\capture.request` makes the overlay save the next finished
frame (with the overlay) to `build\x86\capture.bmp`, which works while the
game is in exclusive fullscreen.

The text uses the game's own HUD font, PositecBold-Italic, read from the
game's memory: the DLL finds the font object the game loaded
(the server repository's `docs/game-internals.md`, "Fonts"), decodes the outlines of its ASCII
glyphs and draws them into an atlas itself, on its own thread when loaded
(and again at a race's start if the game had not loaded it yet). No game
file is read or shipped. Until then, `overlay-font.bin` stands in if present
(`make_data.py --gfx` draws it from a Scaleform font library; by default the
Hungarian translation's copy in `D:/Git/WentTheFox/SplitSecondMagyaritas/res`);
without either there is no text.

## How it hooks

A throwaway Direct3D 9 device gives the address of `Present` (in exclusive
fullscreen the HAL device fails with `D3DERR_DEVICELOST`; the null-reference
device works). That function is hot-patched (its `mov edi, edi` and the five
bytes of padding before it) so the game's own device calls the hook; if the
prologue is already taken, the vtable entry is replaced instead. The hook
saves the device's state in a state block, draws pre-transformed triangles to
the back buffer, and restores everything before calling the real `Present`.
Unloading restores all seven bytes and waits for calls in flight.

Tried on 2026-12-07 with the game in 2560×1440 exclusive fullscreen.
