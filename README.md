# Split/Second overlay

A HUD drawn into Split/Second (PC) itself: a minimap of the road, live
standings with gaps, and a rev gauge with gear and speed. It reads the game's
memory and draws over its picture; it changes nothing in the game and sends
nothing anywhere. It can also point online play at a server you name (see
`server` under Install).

![The HUD in a race at speed: standings top left, the map bottom left, the rev gauge bottom right](docs/race.jpg)

| On a straight, a power play ahead | In traffic at the start |
|---|---|
| ![On a straight under a power play, a rival ahead](docs/straight.jpg) | ![In traffic at the start, the standings with gaps to you](docs/traffic.jpg) |

## Install

1. Download `splitsecpclive-overlay.zip` from the
   [latest release](https://github.com/splitsecpclive/overlay/releases/latest).
2. Put both `dinput8.dll` and `splitsecpclive-overlay.asi` from it into the
   game's folder, next to `SplitSecond.exe` (Steam: right-click the game,
   Manage, Browse local files).
3. Start the game. The HUD shows during races.

The `dinput8.dll` in the zip is a small ASI loader. It forwards DirectInput
calls from the game to the system DLL. It also loads
`splitsecpclive-overlay.asi` from the game folder. The overlay code runs
from that `.asi` file. A source build also produces a single-file proxy,
`build\x86\dinput8.dll`. That file is the DirectInput proxy and the overlay
in one DLL. It needs no `.asi` file.

The game then runs in a borderless window covering the screen instead of
exclusive fullscreen, at the resolution it is set to. The game has no
windowed mode of its own, and in exclusive fullscreen an alt-tab can freeze
it for good, with or without this overlay; in the window, alt-tab is an
ordinary switch. `borderless=0` in `overlay.ini` (next to the DLL) turns this
off. The window never retakes the front on loads or resets - only at the
start countdown's 5-second mark and again when a race starts, as its input
capture resumes - and outside races the mouse cursor is
left alone: visible and free to click away with, hiding itself after a few
seconds still over the game window (`cursor_idle_ms`) and returning on any
move.

Changing the resolution in the game's options works in that window too: the
display mode is never switched, so other monitors are not disturbed. (The
game still renders at the resolution chosen, then presents it at the window's
size.)

To remove the overlay, delete `splitsecpclive-overlay.asi`, `dinput8.dll`,
`overlay.ini` and `overlay.log` from the game folder. Delete only the
`.asi` to turn the overlay off. The loader stays in place and keeps
forwarding DirectInput calls, so the game still runs.

At boot the overlay skips the intro movies and passes the title screen's
Press Start by itself, along the game's own paths (a tap of A on pad 0 while
the boot movies run, then the same step the game takes on a Start press), so
the main menu is there in seconds with nothing pressed. The taps stop at
your first own button or key press. `skip_intro=0` and `boot_to_menu=0` in
`overlay.ini` turn each off (see Settings). This part is adapted from
[Back on Air](https://github.com/xenophobentx/back-on-air) under the MIT
licence; see `NOTICE`.

For online play, the overlay can point the game at a server, with no hosts
file line needed. Create `overlay.ini` next to `SplitSecond.exe` if it is not
there, and put this in it:

```ini
[overlay]
server=splitsecpc.live
```

`server` takes a host name or an IPv4 address and is read when the game
starts. It changes only the lookup of the game's own server name,
`splitsecpclive.quazal.net`. Without it, a hosts file line, the desktop app
or a server on your own computer work as before; remove it before using the
desktop app.

To use the overlay without its HUD (for the borderless window and alt-tab,
say), put `hud=0` under `[overlay]` in `overlay.ini`. **F8** still shows the
HUD until the game is closed.

On the online sign-in screen, **Ctrl+V** pastes the clipboard into the name
or password field that has focus (the game's 16-character limit applies).
This types through the keyboard, so characters that need AltGr on the
current layout work too. The field actions on this screen are: a fresh open
focuses the username with the cursor at the end of the prefilled name;
**Tab** moves focus to the password field (typing only reaches the password
after that Tab); **Backspace** deletes in the focused field; **Tab** again
focuses the username with its whole text selected, so typing starts a new
username and Backspace deletes it; **Enter** saves the credentials and closes
the screen.

If another mod already puts an ASI loader in `dinput8.dll`, leave our loader
out. Put `splitsecpclive-overlay.asi` where that loader looks for `.asi`
files. That is usually the game folder, or a `scripts` or `plugins` folder
next to the exe. Installing both our proxy `dinput8.dll` and the `.asi`
runs only one copy of the overlay. The instance mutex stops the second
copy.

Keys: **F7** km/h or mph, **F8** HUD on or off, **F10**
debug view, **F11** auto-drive (the game's own AI drives your car, as it
does in its scripted sequences; kept in `overlay.ini` as `autodrive` and
across restarts and races, until F11 again or any steering input; your
powerplay fire buttons still work while it drives;
signalled by a cyan ring sweeping round the map and an
"AUTO-DRIVE ON" line along the bottom of the map, under your car marker
and above the prompt (the F11 prompt itself always reads "AUTODRIVE"),
with the road pale cyan. Toggle notices go through the game's own HUD
banner: F11 off reads "AUTO-DRIVE OFF", steering back in reads
"AUTODRIVE DISENGAGED" in the game's orange alert style. Released builds never engage
it in an online race, and leave out its F11 prompt there. When the game itself puts its AI on your car that
line reads "AI DRIVING" with a grey ring and a grey road, and neither
F11 nor steering can take the car back until the game hands it over);
the HUD shows each key beside what it changes, as key caps in the game's
own style. The map works on every track: it is drawn from the game's own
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
  `cLaps+0x8C`, outvoted by the count most cars hold; both match the game's own HUD), race time, a bar with
  every car's progress along the lap, and the live standings with each car's
  gap to you (metres, or yards and miles with mph; laps past a lap; + behind
  you, - ahead). Car colours are the map's everywhere: grey AI, pink
  players, yellow unnamed drones.
- **Bottom left: a circular map with a flat bottom** (Forza-style, the key
  prompts fitted under the flat), a zoomed-out chase view from behind and above your
  car, turned with the game camera (looking left, right or back turns it too), with no panel behind it and faded out
  towards its sides. Its zoom follows speed: near at a standstill, easing
  out to far at 200 mph. The road from the game's own AI track graph (its nodes,
  their headings and widths, joined by smooth curves; only the sections open
  now; one that opened and closed again in this race, such as a shortcut,
  stays in borderless grey), the other cars as hexagons (grey AI, pink players and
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
steering, slip and RPM readouts, and a panel at the top right: the frame
time and fps against the overlay's own draw time (one sample per frame,
0-50 ms), and the game's threads grouped by start address with each
group's share of one CPU core. Groups that grow between snapshots, and
the known runaway-worker starts, are shown in red.

Everything comes from the game's memory, with the addresses in the server
repository's `docs/game-internals.md` (github.com/splitsecpclive/server).

With `server_map=1` in `overlay.ini` the overlay asks the server for its solved road map of the track (the server needs `SPLITSECPC_MAP_FEED=1`), from the same race tunnel port the game talks to, and draws it in magenta over the game's graph, with a red tie where a node is more than 5 m off. It asks again every 10 s, so during a race you see the server rebuild it from what has been driven. `overlay.log` says how far off it is. The request goes out when the game sends to that port, so only in a race with another player or a stand-in. Before the first request the overlay says hello on the port the game reaches the server on, and only asks a server that answers: an older one would pass the request on to the other player. It also draws the cars the server itself drives (stand-ins), as the server means them: a cyan mast where each should be, an arrow the way it heads and a thin line to the point it steers for. A development build logs them once a second (`server car:`), beside the game's own cars (`trace:`).

With `game_log=1` the overlay also writes the game's own log messages to `game.log` beside the game: the retail build still sends them to an empty print function (Steam build only), which the overlay redirects. A message among the last 64 is not repeated.

## Reading the game's state (dev build only)

The development build (`splitsecpclive-overlay-dev.asi` / the injected
`overlay.dll`; never the release `dinput8.dll`) writes `overlay.state` next to
the DLL about four times a second, so a lab driver reads where the game is
with one `cat` instead of a screenshot (the file is replaced in one step, never
half written):

The development build also appends every change of the start countdown (`_root.SetCountdown`, per movie) to `countdown.log` beside the game, with the time and frame, and rewrites `overlay.state` on the next frame after one: the state file alone is written every 15 frames.

```
time=03:47:13.144     wall clock of the write (same clock as overlay.log)
frame=1680            overlay frames so far; if it stops, the game is hung
focus=1               the game window has input focus (scripted keys only go then)
phase=race            title | menu | loading | race | paused
screen=TimerOverlay   the top UI movie's name ("" when none)
stack=promptbar/Hud/Letterbox/InfoBar/PowerBar/TimerOverlay   every UI movie, bottom to top
layers=7,9,27         active front-end layer ids, bottom to top (empty in a race)
race=running          running | stopped
keys=idle             idle, or n/total while an overlay.keys script runs
at=online             classified screen (see `goto` below)
nav=idle              idle | running | reached | failed: last `goto`
nav_target=public-lobby-survival
nav_route=online>mode-public>lobby-public-survival
nav_step=3/3
nav_message=reached   short result or failure reason of the last `goto`
```

The screen names are the game's own: the front-end manager (at `0x00D64E0C`:
the movie slots from `+0x0C`, the top index at `+0x54`, each movie's name at
`+0x14`) keeps a stack of the UI movies on screen, the stack `pause_menu_open()`
already reads. Every change of the stack is also logged as `screen: <stack>`.

What the stack tells you (sampled on 2026-12-16, VM1 and the ThinkPad):

| Where the game is | `stack` |
|---|---|
| title, "PRESS ENTER TO START" | `onlinecountdown/promptbar/FE_Press_Start` (`phase=title`) |
| profile creation | `.../FE_Press_Start/createsave` (`at=createsave`) |
| online login, "Enter login credentials" | `onlinecountdown/promptbar/createsave/onlineprofilecreation` (`phase=menu`, `at=signin`) |
| main menu, online menu, mode select, **the lobby** | `onlinecountdown/promptbar` (`phase=menu`) |
| loading between screens, the race loading | empty (`phase=loading`) |
| in a race | `promptbar/Hud/Letterbox/InfoBar/PowerBar/TimerOverlay` (`phase=race`, `race=running`) |
| pause menu | contains `pause` (`phase=paused`) |

On the online login screen (`onlineprofilecreation`) the movie stack also
keeps a `createsave` movie below it. The screen detector checks for the
onlineprofile / signin / profilecreation movie first, so this screen is
`at=signin`, while a plain profile creation screen (only `createsave` on the
stack) stays `at=createsave`.

**Which menu, and the lobby.** The movie stack cannot tell the menus apart, so
the dev build also wraps the game's Scaleform movie calls (below) and adds what
the C++ last wrote into the UI to `overlay.state`:

```
title=PUBLIC LOBBY - RACE        the screen's title (a TEXT_ key or literal text)
legend=A: | B:TEXT_QUIT_LOBBY | X:TEXT_CHANGE_CAR | Y:TEXT_MY_STATS | START:START GAME
message=TEXT_CHECKING_FOR_DLC_UNLOCKS   the prompt bar's message box
help=TEXT_SEASON_HELP            help line of the highlighted menu item (a TEXT_ key)
menu_selected=0                  highlighted item of the active 3D menu (0-based)
menu_items=10                    that menu's item count
countdown=18 | true | true       lobby countdown (seconds | shown | ...)
event=0 | TEXT_airport_test_03_A_TRACK | TEXT_airport_test_03_A_SUBTRACK
player[0]=0 | Selected | VM1 | - | true | 99     slot | state | name or TEXT_INVITE | ...
player[1]=1 | Unselected | TEXT_INVITE |  | true | 0
ui_frame=1618                    frame of the newest UI write (staleness)
```

Seen so far: `title` is `TEXT_FE_main_menu_NAME`, `TEXT_FE_online_play_NAME`,
`TEXT_CHOOSE_GAMEMODE`, then `PUBLIC LOBBY - RACE`; empty lobby slots read
`TEXT_INVITE` and a joining player's row reads `TEXT_SYNCHING` until its
setup syncs (seen live 2026-12-17 on the ThinkPad during a stand-in
station join: `player[2]=2 | Unselected | TEXT_SYNCHING | - | true | 0`;
every `SetupPlayer[i]` row is written whatever its name). `help` is the prompt bar's scrolling help line: the 3D menu
rewrites it on every selection change (`TEXT_SEASON_HELP`,
`TEXT_FE_online_play_NAME_HELP`, `TEXT_PUBLIC_RACE_HELP`, ...), so it names
the highlighted tile together with `menu_selected` / `menu_items`.
`menu_selected` comes from the C++ `cDynamicMenu` of the active front-end
layer (the Scaleform movie only receives the resulting help text and tile
animations), and is empty on screens without one (title, loading, lobby, and
the two embedded menu components of cNewQuickPlay are read too: mode select
shows `menu_selected=0..2 menu_items=3`, track select its own list).
Values lag nothing but can be stale when a screen closes: a `title` stays
until the next screen writes its own, so compare `ui_frame` with `frame` and
use `screen:` log lines for transitions. Still not visible: anything the
movie draws on its own (including the lobby's selected row, which is not a
`cDynamicMenu`).

**`at=` and the screen graph.** The movie stack cannot tell the menus apart;
`at=` classifies the current screen from the UI movie stack (title,
createsave, signin, loading, race, paused), then the active front-end layer id
(`layers=`), and where needed the screen's title text and game state:
`title`, `main` (9), `episode` (54), `event` (55), `vehicle` (45), `online`
(27), `mode-public` / `mode-private` / `mode` (10: cNewQuickPlay's mode select
screen, split by the game state at `0xD6EE78` being 6 / 7 / other),
`track` (10 with `+0x240` == 1), `lobby-public-race` / `-survival` /
`-elimination` (and `lobby-private-*`, layer 46, from its title, e.g.
`PUBLIC LOBBY - SURVIVAL BATTLE`), `lobby` (46 without a known title),
`quickmatch` (49), `create` (48), `options` (30), `controls` (56), `profile`
(36), `invites` (40), `friends` (41), `more` (28), `stats` (29),
`leaderboards` (15), `decals` (16), `credits` (13), `popup` (47), `race`,
`paused`, `loading`, `createsave`, `signin`, `title` and `unknown`. The layer
manager keeps every screen pushed below the top one (a lobby can read
`7,9,27,10,49,46`); the top id is the active screen.

### The UI capture (how it works)

Every Scaleform movie in the game shares one vtable at `0xC41CF4` (found via the
prompt bar's movie, the manager table's slot 0, object `+0x68`, then `+4`).
Slot `+0x2C` (`0x991010`, `ret 12`) sets a path to a value; slot `+0x48`
(`0x98D2E0`, `ret 16`) invokes a function `(name, &ret, &args, n)`. The dev build
replaces both slots with wrappers (data patch, nothing in `.text`), keeps the
latest value per `(movie, path)` and writes `overlay.ui` whenever it changes:

```
m3 main.bar_mc.buttonB_mc.text_txt.text = TEXT_QUIT_LOBBY @1767 x203
m16 ()_root.SetupPlayer[3] = 3 | Unselected | TEXT_INVITE |  | true | 0 @1767 x416
```

`m<n>` numbers movies in first-use order, `()name` is an Invoke with its
arguments (`SetupPlayer`, `SetActive`, `SetTrack`, `VoipStatus` get one line per
first argument), `@frame` the last write and `xN` how often. Screens announce
themselves with `()_root.theController_mc.SetLayerName`, `TransitionIn` and
`TransitionOut`. The movie sources are in `resident.ark` (extract it per the
notes; the `.gfx` strings list each movie's functions, for example the lobby
movie has `SetupPlayer`, `SetEventDetails`, `SetCountdown`).

### `goto` and the other key-script commands

`overlay.keys` (written atomically next to the DLL; consumed once) takes, one
per line: `tap <Key>` (also `End` / `Start` for the End key), `type <text>`,
`wait <ms>`, `goto <target> [timeout_ms]` (alias `nav`),
`signin <Username> <Password>` (alias `login`) and

- `signin <Username> <Password>` - fill the online login screen and submit it
  from the screen's default state (fresh open: cursor at the end of the
  username). It expands to the screen's field action mapping: Tab (focus the
  password field), 16 Backspaces (clear the password field), type the
  password, Tab (select the whole username), type the username (replaces the
  selection; pass `-` as the username to clear it with Backspace instead),
  Return (save and close). The field actions behind it: Tab moves focus
  between username and password; moving from password to username selects the
  whole username; typing replaces a selection, Backspace deletes; Return saves
  and closes the screen. This command assumes the default state on the
  `signin` screen (does not work from a password-focused or partially edited
  state); after it the script can continue with `wait` / `goto`.

- `goto <target> [timeout_ms]` - navigate the menus to the named screen by
  the shortest route over the front-end screen graph and hold the script until
  the game is there (default timeout 90000 ms). The overlay does everything
  in-process, so no key round trips or fixed sleeps are needed: it reads
  `menu_selected` every frame, taps Left/Right closed-loop to the wanted item
  (retrying a swallowed key), taps Return/End, and waits for the destination
  screen in `overlay.state`. If a menu just opened and is still loading, a
  swallowed selection or confirm is retried after a short settle. It writes
  `nav=running|reached|failed`, `nav_target=`, `nav_route=`, `nav_step=` and
  `nav_message=` to `overlay.state` and logs each step (`nav: ...`) to
  `overlay.log`; a failed `goto` stops the script like a timed-out `waitfor`.
  Targets are the graph's screens: `title`, `main`, `episode`, `mode` (offline
  quick play mode select), `online`, `mode-public`, `mode-private`, `track`,
  `lobby-public-race`, `lobby-public-survival`, `lobby-public-elimination`,
  `lobby-private-race`, `lobby-private-survival`, `lobby-private-elimination`,
  `race`, `paused`, `invites`, `profile`, `options`, `controls`, `more`.
  Aliases: `public-lobby` / `public-lobby-{race,survival,elimination}` (same
  for `private-*`), `public-mode`, `private-mode`, `pause`, `menu`,
  `online-menu`, `invitations`, `friends-list`, `start`, `season`. `lobby`
  and `lobby-public` / `lobby-private` match any lobby variant when already
  there; routing to the generic name takes the first mode (Race). Examples:

  ```
  goto online 45000
  goto public-lobby-survival 60000
  goto race 120000
  ```

  Edges currently in the graph: title Return -> main; main item 0 episode,
  1 mode, 2 online, 4 profile, 6 options, 7 controls, 8 more; Escape back to
  main from each of those; online item 0 mode-public, 1 mode-private,
  2 invites, Escape -> main, invites Escape -> online; mode-public/private
  items 0/1/2 -> lobby-{public,private}-{race,survival,elimination}; mode item
  0 -> track; track item 0 -> race; lobby-* End -> race; race Escape ->
  paused; paused Escape -> race. Leave a lobby in-game with Escape, not via
  the API.
- `waitfor <timeout_ms> <text>` - hold until a movie name on the stack contains
  the text (case-insensitive); if the timeout passes first the script stops and
  logs it, so no keys are sent blind. `waitfor 60000 pause` after an Escape,
  `waitfor 90000 timeroverlay` for the start of a race.
- Research commands that write to `overlay.log`: `dump <label>` (raw words of
  the front-end manager), `scan <label>` (every distinct `FE_...` name in
  private memory), `refscan <label>` (every word that points at one of the
  game's screen-name strings: `refscan lobby` found the lobby screen's object).
  Touching `overlay.dump` logs the manager's named children once.

### Where the menu screens are (research notes, 2026-12-16)

The game keeps a static table of its screen names (`FE_title_screen`,
`FE_main_menu`, `FE_online_play`, `FE_lobby`, `FE_quick_play`, `FE_start_game`,
`FE_create_match`, `FE_vehicle_select`, `FE_event_select`, `FE_episode_select`,
`FE_popup`, `FE_options`, `FE_stats`, `FE_leaderboards`, ...), present on every
screen; `refscan` over the whole private address space finds words pointing at
those names. The front-end **layer** manager is at `0x00D64E04`: `+0x04` is a
table of `0x98`-byte entries with the layer/screen object pointer at `+0x94`
(the layer ID is the table index), `+0x24` the active layer stack count and
`+0x28` its ID array. The top of that stack is the active screen: `[7, 9]` on
the main menu (id 9 = `cMainMenu`, vptr `0xBB0F1C`), `[7, 9, 27]` on the online
menu (id 27 = `cOnlinePlay`, vptr `0xBAFAD4`), and id 46 = `cLobby` (vptr
`0xBAF814`). The 3D menus are not Scaleform screens: each menu screen owns a
`System::UI::cDynamicMenu` (vptr `0xBABBB4`; cMainMenu `+0x140`, cOnlinePlay
`+0x13C`) whose config object (`+0x88`) points back to the screen at `+0x04`,
which is how `overlay.state` finds the active one without hard-coding every
screen's menu offset. The scan is limited to the active layer object's first
`0x400` bytes (looking for the vtable itself or a pointer to it), so it never
scans process memory per menu transition.

`cDynamicMenu` holds the highlighted item: `+0x58` is the current index and
`+0x60`/`+0x64` a small (3-entry) pending queue; `GetMenuPosition` (`0x44EA00`)
returns the newest queued index or `+0x58`. `+0x7C` is the item count passed
to `Configure` (`0x45E230`): 10 on the main menu, 3 on the online menu. The
screen's input handler steps it through `0x45DBF0`/`0x45DC70` (left/right)
into `0x45DB70`, and the per-frame update calls the config object's vfunc
(`[config vtable+4]`: for cMainMenu `0x47E2C0`) for every item with a
selected bool. That vfunc calls `SetActive` on the tile's
`FE_MediaModule03_Movie` and directly invokes `PlaySelectedLoop` /
`PlayDeselectedLoop`, which is why the Scaleform setter/invoke capture alone
never revealed the highlight (the `SetActive` bool is not the selection).
The main menu's label and help key tables (`0xD6FBE0`, `0xD6FBEC`, ten `{key,
TEXT_...}` entries each) are read by that vfunc and the prompt-bar help
update; they are game data and not copied here.
Do not copy game code or tables into this repository: note what a field is and
where, as above.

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
