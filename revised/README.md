# Split/Second overlay for Split/Second: Revised

A Lua mod version of the overlay HUD for the
[Split/Second: Revised](https://splitsecondrevised.com/) recompilation.
It draws the same three HUD pieces over the game:

- top left: `LAP n/n`, the race clock, a lap-progress bar and live standings
  with gaps to you (or to the leader before your own snapshot is available);
- bottom left: the circular chase-view track map, turning with your car, with
  the open route from the game's AI track graph and markers for the other
  cars;
- bottom right: the rev gauge (lit stripes and red zone), gear and speed
  (km/h by default, or mph).

It also has a Lua auto-drive (F11 or `autodrive = on` in `overlay.cfg`) that
follows the current open route using the game's control overrides; unlike the
desktop overlay's F11 it is our own path-follower, not the game's AI.

The mod only reads live game state through Revised's Lua API and its known
memory layout (the engine-sound states and track graph); it changes nothing
in the game. The HUD is hidden outside a running race, during the intro and
countdown, while wrecked or respawning, while the pause menu is open (the
race clock freezes while the pause screen is drawn), and after finishing.

## Install

Copy `splitsecpclive-overlay-revised.zip` into the game's `Mods` folder
(`.../SplitSecondRevised/Mods/`). Revised extracts the zip to
`Mods/.cache/<name>/` and runs `Scripts/main.lua`. Delete the zip to remove it.

The Windows overlay's DirectInput/ASI parts (borderless window, boot intro
skip, clipboard paste, debug view) are not available through the Revised mod
API.

## Configuration and keys

On first run the mod writes `overlay.cfg` next to the game executable (also
looked for in `Mods/`). It is re-read twice a second while the game runs, so
edits apply live:

```ini
# Draw the HUD at all (default on).
hud = on

# Show each HUD piece (default on).
standings = on
map = on
gauge = on

# kmh (default, metric: km/h, metres) or mph (mph, yards/miles).
units = kmh

# Auto-drive along the open route (off by default; F11 toggles in a race).
autodrive = off

# Per-session toggle keys. One key name: F1..F12, a letter or digit, space,
# tab, arrows, enter, escape, backspace, insert, delete, home, end, pageup,
# pagedown. Leave empty (or none) to disable a binding.
key_hud = F8
key_units = F7
key_standings =
key_map =
key_gauge =
key_autodrive = F11
```

Booleans accept `on`/`off`, `true`/`false`, `yes`/`no` or `1`/`0`; comments
start with `#` or `;`. Key bindings toggle the setting for the current
session only and do not rewrite the file. Revised's Lua API has no keyboard
events, so the defaults (F8 hides/shows the whole HUD, F7 switches km/h ↔ mph,
F11 toggles auto-drive) are read through X11's `XQueryKeymap`; if no X display
is reachable (for example a native Wayland launch without XWayland) the keys
are skipped silently and `overlay.cfg` still works.

Auto-drive follows the game's open route (including live route switches),
using pure-pursuit steering along the route centreline and braking for bends.
It holds `steer`, `throttle` and `brake` through `ss.vehicle.input`, so manual
controls are overridden while it is on; press F11 to release them. It does not
fire power plays and releases the controls when the race state is not active
racing (including wrecked/respawn and results).

## Build

The Lua mod is `main.lua`; its bitmaps are generated at build time:

```sh
python3 build.py
```

This needs Python 3 and `pycairo`. It writes
`build/revised/splitsecpclive-overlay-revised.zip` with:

- `Scripts/main.lua`
- `Assets/font.dds` (ASCII 33–126, italic bold, 48×80 cells, 1024×512)
- `Assets/hud.dds` (gauge background, 35 lit stripe cells, shift stripes,
  markers and pre-rendered words, 1024×512)
- `Assets/mapring.dds` (the map disc's cyan rim, 512×512)

`make_assets.py` documents the atlas layout and gauge geometry shared with
`main.lua` (the 512×512 master gauge space).

The map road follows the game's node headings as Hermite curves and uses each
node's corridor width (`+0x40`, scaled 0.5 each side like `overlay.c`'s
`width_scale`) projected through the chase view, so near roads are wide and
far ones narrow. Links that were open earlier in the race and close during a
route switch stay on the map in dark grey, like the desktop overlay's closed
shortcut memory.

## Layout and colours

The sizes, positions, colours and gauge geometry mirror `overlay.c` at its
720p/1080p scale (`ui = max(0.75, H/1080 * 0.75)`): panel 400×… left margin
24 ui; map rect 440×360 ui with its bottom cut at `H - margin - 42 ui`; gauge
400 ui square bottom right. Revised's `ss.draw` has a 256-command frame limit,
so each glyph is one image draw and the gauge's lit stripes are pre-rendered
image cells selected from the atlas (unlit stripes are dots in the gauge
background, as in the desktop overlay). Text is drawn from a bitmap font
atlas because `ss.draw.text` currently does not render in Revised builds
(the D3DX font creation fails).
