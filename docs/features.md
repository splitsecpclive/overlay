# What the overlay does, in detail

Setup is in the [README](../README.md).

## The borderless window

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

## Skipping the intro

At boot the overlay skips the intro movies and passes the title screen's
Press Start by itself, along the game's own paths (a tap of A on pad 0 while
the boot movies run, then the same step the game takes on a Start press), so
the main menu is there in seconds with nothing pressed. The taps stop at
your first own button or key press. `skip_intro=0` and `boot_to_menu=0` in
`overlay.ini` turn each off (see the [README](../README.md#settings)). This part is adapted from
[Back on Air](https://github.com/xenophobentx/back-on-air) under the MIT
licence; see [`NOTICE`](../NOTICE).

## Online play

`server` takes a host name or an IPv4 address and is read when the game
starts. It changes only the lookup of the game's own server name,
`splitsecpclive.quazal.net`. Without it, a hosts file line, the desktop app
or a server on your own computer work as before; remove it before using the
desktop app.

## The sign-in screen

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

## Keys and auto-drive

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

## The font

The text uses the game's own HUD font, PositecBold-Italic, read from the
game's memory: the DLL finds the font object the game loaded
(the server repository's `docs/game-internals.md`, "Fonts"), decodes the outlines of its ASCII
glyphs and draws them into an atlas itself, on its own thread when loaded
(and again at a race's start if the game had not loaded it yet). No game
file is read or shipped. Until then, `overlay-font.bin` stands in if present
(`make_data.py --gfx` draws it from a Scaleform font library; by default the
Hungarian translation's copy in `D:/Git/WentTheFox/SplitSecondMagyaritas/res`);
without either there is no text.
