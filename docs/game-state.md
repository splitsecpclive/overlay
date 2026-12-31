# Reading the game's state (development build only)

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

## The UI capture (how it works)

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

## `goto` and the other key-script commands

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

## Where the menu screens are (research notes, 2026-12-16)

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
