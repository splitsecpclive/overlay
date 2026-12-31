# Split/Second overlay

A HUD drawn into Split/Second (PC) itself: a minimap of the road, live
standings with gaps, and a rev gauge with gear and speed. It also runs the game
in a borderless window, skips the intro, and can point online play at a server.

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

If another mod already put an ASI loader in `dinput8.dll`, keep theirs and copy
only `splitsecpclive-overlay.asi` to where that loader looks for `.asi` files:
usually the game folder, or its `scripts` or `plugins` folder.

## Online play

To play on the community server without editing your hosts file, create
`overlay.ini` next to `SplitSecond.exe` (or edit it) so that it contains:

```ini
[overlay]
server=splitsecpc.live
```

Leave `server` out if you use the desktop app.

On the sign-in screen, **Ctrl+V** pastes into the name or password field.

## Keys

| Key | What it does |
|---|---|
| **F7** | km/h or mph |
| **F8** | show or hide the HUD |
| **F10** | debug view |
| **F11** | auto-drive: the game's AI drives your car (not in online races) |

## Settings

Settings go under `[overlay]` in `overlay.ini`, next to `SplitSecond.exe`.
Restart the game after changing them.

| Setting | Values (**default** in bold) | What it does |
|---|---|---|
| `server` | a host name or IPv4 address; **empty** | online server to use; empty leaves it to the game |
| `hud` | **`1`** shown, `0` hidden | whether the HUD is shown at launch (F8 toggles it) |
| `units` | **`kmh`**, `mph` | speed and distances in metric or miles |
| `borderless` | **`1`** on, `0` off | borderless window; off keeps exclusive fullscreen, where alt-tab can freeze the game |
| `skip_intro` | **`1`** on, `0` off | skip the intro movies |
| `boot_to_menu` | `1` on, `0` off; **same as `skip_intro`** | pass the Press Start screen by itself |
| `free_cursor` | **`1`** on, `0` off | a normal mouse cursor outside races (not active by default under Wine or Proton) |
| `cursor_idle_ms` | milliseconds, **`2000`**; `0` never | hide the cursor after it has been still this long |

## Remove

Delete `splitsecpclive-overlay.asi`, `dinput8.dll`, `overlay.ini` and
`overlay.log` from the game folder. To only turn the overlay off, delete the
`.asi`; the loader left behind does no harm.

## More

- [What the overlay does, in detail](docs/features.md)
- [Building and developing](docs/development.md)
- [Reading the game's state](docs/game-state.md)
- [How it hooks](docs/how-it-works.md)

Intro skipping is adapted from
[Back on Air](https://github.com/xenophobentx/back-on-air) under the MIT
licence; see [`NOTICE`](NOTICE).
