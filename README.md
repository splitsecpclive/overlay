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

| Setting | Default | What it does |
|---|---|---|
| `server=` | empty | online server to use, a host name or IPv4 address |
| `hud=0` | 1 | start with the HUD hidden (F8 still shows it) |
| `units=mph` | kmh | speed and distances in miles |
| `borderless=0` | 1 | keep the game's exclusive fullscreen (alt-tab can freeze it) |
| `skip_intro=0` | 1 | watch the intro movies |
| `boot_to_menu=0` | follows `skip_intro` | stop at the Press Start screen |
| `free_cursor=0` | 1 | leave the mouse cursor to the game in menus |
| `cursor_idle_ms=` | 2000 | hide the still cursor after this long (0 = never) |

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
