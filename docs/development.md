# Building and developing

See also [how it hooks](how-it-works.md) and [reading the game's state](game-state.md).

## The loader

The `dinput8.dll` in the zip is a small ASI loader. It forwards DirectInput
calls from the game to the system DLL. It also loads
`splitsecpclive-overlay.asi` from the game folder. The overlay code runs
from that `.asi` file. A source build also produces a single-file proxy,
`build\x86\dinput8.dll`. That file is the DirectInput proxy and the overlay
in one DLL. It needs no `.asi` file.

## Build

Needs Visual Studio with the C++ tools. Any recent version works.
`build.cmd` finds it with `vswhere`, or set `VSDEVCMD` to its
`VsDevCmd.bat`. The game is 32-bit, so the DLL is 32-bit. `build.cmd`
writes the release builds `build\x86\dinput8.dll` and
`build\x86\splitsecpclive-overlay.asi`. It also writes
`build\x86\overlay.dll`, the development build. A development build can
replace a running injected copy. `build.cmd` also writes
`splitsecpclive-overlay-dev.asi`. That file is the same development build
for an ASI-loader install. It has no DirectInput exports. `build.cmd`
writes `asi-loader-dinput8.dll` too. That file is the minimal local ASI
loader. Copy it into the game folder as `dinput8.dll`. It loads one
`.asi` file beside the exe, the dev name first if both are present.
`build.cmd` also builds `eject.exe`. GitHub Actions builds pushes to
`main`. Release-please keeps a release pull
request from the Conventional Commits. Merging that pull request
publishes a release with the zip. The zip contains the ASI loader as
`dinput8.dll` and the release `.asi` beside it. Players install the
overlay the same way as the local development install.

## Route switching (development builds)

Only development builds (`overlay.dll`) have this. **F9** toggles
auto route switch. The toggle has no HUD prompt. Route switch is an L2
powerplay. While it is on, the overlay taps RShift, but only while the
route hexagon is actually up: it polls the game's PPHighlight HUD
elements for a `ShowRouteChanger*` index (the tutorial's
`PRESS RShift TO SWITCH ROUTES` text is only in the tutorial; the
hexagon shows in normal races too). It taps once when the hexagon
appears, then every 1.5 s while it stays up. No game code is patched
for this, so the old `routehook = 1` setting is gone (that hook made
the game spawn spinning worker threads a few minutes in). This lets
you bring on a route change on demand, for example on Downtown, and
watch the map follow. The flipped sections appear in `overlay.log`.
That log also records power level changes in every build
(`power level N (amount ...)`).

## Track data

For development, an `overlay-track.bin` next to the DLL replaces the game's
track graph on the map with the website's Downtown reconstruction (the road
edges from where cars drove; a live map from the server is planned instead).
`make_data.py` writes it, with the server repository (for
`mods/local-state/probe.py`) and the website checked out next to this one:

```
python make_data.py build\x86 --server ../server --web ../web
```

## Replacing a running copy

To try a build without restarting the game, inject the development
`overlay.dll` into the running game with the server repository's
`mods/telemetry-log` injector:

```
set dev=overlay-%RANDOM%.dll
copy build\x86\overlay.dll build\x86\%dev%
..\server\mods\telemetry-log\build\x86\inject_pid.exe <pid> build\x86\%dev%
build\x86\eject.exe <pid>      unloads the running one
```

A new development copy from a different path replaces the running one. It
signals the old copy to unload. It waits for the old copy to release the
instance. Then it takes over. An installed release `dinput8.dll` or
release `.asi` still prevents an injection. Swap those by restarting the
game onto the new file. With the development `.asi` installed through
the ASI loader, a fresh injection takes over live. No restart and no
eject are needed. Injecting the same file path again does nothing.
Windows returns the already-loaded module. Use a fresh copy with a new
name, as above.

When the game runs under a debugger, inject only once it has reached the
main menu and settled: injecting during startup, while shader compilation
is still loading `d3dcompiler_42.dll` repeatedly, races the debugger's
thread suspension and trips the game's heap checks (`HEAP: Free Heap block
modified after it was freed`, game frozen at the debugger prompt - seen
2026-12-13). At a stable menu the same injection is clean.

## Keys and settings

Keys, while the game has focus: **F7** switches the speed between km/h and
mph (kept in `overlay.ini` as `units`); **F8** shows or hides the HUD;
**F10** turns the debug layer on and off. The map zoom follows speed by
itself (60 m of road in view at a standstill, 600 m at 200 mph). It logs
to `build\x86\overlay.log`.

Settings, in `build\x86\overlay.ini` (read every 30 frames):

```
[overlay]
lead=0.033        seconds to move cars along their velocity (they trail the picture)
width_scale=0.5   each road edge is the node width times this from the centre
borderless=1      run in a borderless window, not exclusive fullscreen (read
                  once, when the game creates its device)
free_cursor=1     outside races the mouse is a normal cursor (visible,
                  uncaptured and not centred by the game, which otherwise
                  locks it in menus too; inside races the game's own
                  capture applies)
cursorhook=1      the hook behind free_cursor. Off by default under Wine/Proton:
                  patching any of the game's user32 cursor imports made the
                  game fault on a null read in its own code ~3 minutes in
                  (found by bisecting on Proton, 2026-12-14). Set 1 to force.
                  cursor_mask=<bits> (1 GetCursorPos, 2 SetCursorPos,
                  4 ShowCursor, 8 SetCapture) narrows which imports it patches
cursor_idle_ms=2000 hide that cursor over the game window after this long
                  still (0 = off; any move, or leaving the game, brings
                  it back; read once at launch)
skip_intro=1      tap A on pad 0 to skip the boot movies (on by default;
                  stopped by your first own input, and after 60 s)
boot_to_menu=1    pass the title screen's Press Start (on by default,
                  follows skip_intro when unset; stopped by your first own
                  input or once the main menu is reached). Scripted lab
                  runs on Proton: with it on, xdotool keys did not move the
                  menu (the game kept pad 0 as its device); use
                  boot_to_menu=0 and a held Enter (keydown, 0.25 s, keyup)
autodrive=0       F11's toggle, kept across runs like units
hud=1             0 starts with the HUD hidden; F8 still toggles it (read
                  once at launch)
server=           online server to use, a name or IPv4 address (off when
                  empty; read once at launch)
```

Creating `build\x86\capture.request` makes the overlay save the next finished
frame (with the overlay) to `build\x86\capture.bmp`, which works while the
game is in exclusive fullscreen.
