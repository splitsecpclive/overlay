# Changelog

## [0.10.0](https://github.com/splitsecpclive/overlay/compare/v0.9.0...v0.10.0) (2026-12-31)


### Features

* **overlay:** add hud=0 to start with the HUD hidden ([5592f88](https://github.com/splitsecpclive/overlay/commit/5592f8831184d314b777898eeb1c2f31ff22be51)), refs [#11](https://github.com/splitsecpclive/overlay/issues/11)
* **overlay:** point online play at a configurable server ([2300218](https://github.com/splitsecpclive/overlay/commit/2300218a7f4ee221add9d2e1e9fa377b6ac678d8))


### Bug Fixes

* **overlay:** draw text after showing a hidden HUD mid-race ([571a8ea](https://github.com/splitsecpclive/overlay/commit/571a8ea7cf856f03c054a647054f6bd558c8e69d))
* **overlay:** red alert when auto-drive is unavailable, and no F11 prompt ([982729b](https://github.com/splitsecpclive/overlay/commit/982729bd9324f11b21ed47dd0cd0027b09e39b5f))

## [0.9.0](https://github.com/splitsecpclive/overlay/compare/v0.8.0...v0.9.0) (2026-12-22)


### Features

* **overlay:** development views of the server's map and the track's hazards ([e183c0f](https://github.com/splitsecpclive/overlay/commit/e183c0f498a11c61dda3d955c0a9960f94fd6d9b))
* **overlay:** log the stack and dump full memory on a crash ([ada3038](https://github.com/splitsecpclive/overlay/commit/ada30381221c689a5d6e7a2d61b8bf7405893bb5))


### Bug Fixes

* **overlay:** hook the server map feed on Windows ([5b0c1ee](https://github.com/splitsecpclive/overlay/commit/5b0c1eebc5b61a2ecedaff891df17db5cb3ae2af))
* **overlay:** outvote a wrong lap total on the local car ([cd49857](https://github.com/splitsecpclive/overlay/commit/cd4985758e6a00c69af693b9e2f1c06b933813d2))

## [0.8.0](https://github.com/splitsecpclive/overlay/compare/v0.7.0...v0.8.0) (2026-12-18)


### Features

* **overlay:** detect online login screen and add signin key action ([92522e7](https://github.com/splitsecpclive/overlay/commit/92522e709d1c27bedcc821c2c2b4d30efd6b4c1f))
* **overlay:** file-driven key script for lab runs (dev build only) ([2942f75](https://github.com/splitsecpclive/overlay/commit/2942f75d4b10e1fd03864b1f8ef62acfd7a72f8e))
* **overlay:** goto menu navigation with screen graph in overlay.keys ([f6e2ec9](https://github.com/splitsecpclive/overlay/commit/f6e2ec975c7d406dd2be4ed8a9de24b65edd50c6))
* **overlay:** native HUD notices with danger alert, F10 perf and thread panel ([9949b54](https://github.com/splitsecpclive/overlay/commit/9949b54fdd9951ca2712a453ab7a78694d6b7614))
* **overlay:** overlay.state game-state file and waitfor for lab runs (dev build only) ([1178910](https://github.com/splitsecpclive/overlay/commit/11789106cc10f680b15b2dd8b15aa3c271c1f388))
* **overlay:** read the game's UI state from its Scaleform calls (dev build) ([f814900](https://github.com/splitsecpclive/overlay/commit/f814900e4bac0da9d4aeba50fea9dc45672b2a03))
* **overlay:** read the highlighted 3D menu item into overlay.state ([4cd49f6](https://github.com/splitsecpclive/overlay/commit/4cd49f61b1506e47bedad86a54763f99c213d691))


### Bug Fixes

* **overlay:** leave the cursor hook off by default under Wine/Proton ([6053c74](https://github.com/splitsecpclive/overlay/commit/6053c7427ea5cf9dbe179bcb2a692c8429a8934c))
* **overlay:** read cNewQuickPlay's embedded menu directly and retry selection longer ([408f198](https://github.com/splitsecpclive/overlay/commit/408f198a6d1866b5072fb1e48707add07fe5859d))
* **overlay:** readable 720p text and focus the game at countdown 5s ([b6d62f7](https://github.com/splitsecpclive/overlay/commit/b6d62f7a83331134cc74abd88e277b067a62a9f0))

## [0.7.0](https://github.com/splitsecpclive/overlay/compare/v0.6.0...v0.7.0) (2026-12-14)


### Features

* **overlay:** dev .asi build and minimal local ASI loader ([bf544cb](https://github.com/splitsecpclive/overlay/commit/bf544cb5cf9ed66629283160c82e0efa8da87bc7))


### Bug Fixes

* **overlay/dev:** F9 route switch polls the PPHighlight hexagon, no show-message hook ([9af1a2e](https://github.com/splitsecpclive/overlay/commit/9af1a2e532798678ee71c9a680a44a17ac9e237f))
* **overlay/dev:** route-prompt hook off by default; it was the worker-pair trigger ([2206fdd](https://github.com/splitsecpclive/overlay/commit/2206fdd64214804632f81cf5fa98536e6b03a507))
* **overlay:** cursor entry hide, quieter boot threads, one boot bypass ([820b8cc](https://github.com/splitsecpclive/overlay/commit/820b8cc69a9133f4f037c32612c7663150025dea))
* **overlay:** lap gaps and tutorial laps, PowerBar by vtable, quieter log ([75b3f96](https://github.com/splitsecpclive/overlay/commit/75b3f9631f051fc8b41062994cff8c6727d370cc))
* **overlay:** restore XInput, bind and title hooks on unload ([6202709](https://github.com/splitsecpclive/overlay/commit/620270911b9a794cdccfed60ae1748db4c7af4c3))

## [0.6.0](https://github.com/splitsecpclive/overlay/compare/v0.5.0...v0.6.0) (2026-12-13)


### Features

* log race-clock jumps and slot joins while a race is live ([ca92ab5](https://github.com/splitsecpclive/overlay/commit/ca92ab5782e58195971ce638554f3bc81bd51516))
* **overlay:** auto-drive, menu cursor, power logging, dev route-switch hook ([2290f57](https://github.com/splitsecpclive/overlay/commit/2290f575e9d9ef2b2f32424321b41d445c40e2e6))
* **overlay:** eject unloads the release dinput8 copy too ([ead70f2](https://github.com/splitsecpclive/overlay/commit/ead70f28448e99576938d217912aa17216cb1f07))
* **overlay:** port login paste, prompt-bar hints and confident local-car detection ([5829fdd](https://github.com/splitsecpclive/overlay/commit/5829fdd6957937d4ab0d5a1fc56c700331fa1ee0))


### Bug Fixes

* **overlay:** keep the HUD up in rotated cameras; hide by race state ([ca0d4e4](https://github.com/splitsecpclive/overlay/commit/ca0d4e4e0240c8ec0f3d9446c6268141d4bd0cfc))
* **overlay:** sentinel laps read as lap 0 once the race timer runs ([f444eeb](https://github.com/splitsecpclive/overlay/commit/f444eeb031b036c181007ff2bd45cb0be650acdd))

## [0.5.0](https://github.com/splitsecpclive/overlay/compare/v0.4.0...v0.5.0) (2026-12-11)


### Features

* **overlay:** draw the HUD under the game's UI, with a crisp car HUD ([4737167](https://github.com/splitsecpclive/overlay/commit/47371679c4d8777fd6154127b1d491b7088d1587))


### Bug Fixes

* **overlay:** fade the HUD from the race state, not from frame reads ([b1429f9](https://github.com/splitsecpclive/overlay/commit/b1429f9940bf188a5aaf86c00c711d8f4380c942))
* **overlay:** hold the HUD out while the letterbox bars retract ([9a0ffbc](https://github.com/splitsecpclive/overlay/commit/9a0ffbc82994463923ffd518326939e884d2e48f))

## [0.4.0](https://github.com/splitsecpclive/overlay/compare/v0.3.1...v0.4.0) (2026-12-10)


### Features

* show the tutorial's drone cars and follow the letterbox ([cf61803](https://github.com/splitsecpclive/overlay/commit/cf618036d701250fe5c8f48b89b55da995795f15))

## [0.3.1](https://github.com/splitsecpclive/overlay/compare/v0.3.0...v0.3.1) (2026-12-08)


### Bug Fixes

* attach the zip to each release before it is published ([1258254](https://github.com/splitsecpclive/overlay/commit/1258254077635b06a6e10dd0bb09cd6539f9f0fa))

## [0.3.0](https://github.com/splitsecpclive/overlay/compare/v0.2.0...v0.3.0) (2026-12-08)


### Features

* run in a borderless window, so alt-tab no longer freezes the game ([4bb358e](https://github.com/splitsecpclive/overlay/commit/4bb358ec3d19c63257e52737da8b8af381c7029d))


### Bug Fixes

* a dark halo behind the speed unit, like the key prompts ([b4030fa](https://github.com/splitsecpclive/overlay/commit/b4030fafa990f82f89fd54abbd7a496a49f2140a))
* hide the HUD after a survival bomb too, not only a wreck ([6d6cd5a](https://github.com/splitsecpclive/overlay/commit/6d6cd5a55bae484de775df769f3c42b2fd08e328))
* show the gearbox's gear, not the engine sound's upshifts ([2252ba6](https://github.com/splitsecpclive/overlay/commit/2252ba64dd14cc804bb72508753eae16c9645490))

## [0.2.0](https://github.com/splitsecpclive/overlay/compare/v0.1.0...v0.2.0) (2026-12-07)


### Features

* an .asi build for ASI loaders, and one overlay per game ([aac4740](https://github.com/splitsecpclive/overlay/commit/aac4740c129bf6b2f46625b71051f355f2761d9b))

## 0.1.0 (2026-12-07)


### Features

* draw the map from the game's own track graph, on every track ([2e5aca5](https://github.com/splitsecpclive/overlay/commit/2e5aca523348d33c00a2f3dffe6155154476ab7d))
* drop-in dinput8.dll release built by CI ([bb3e933](https://github.com/splitsecpclive/overlay/commit/bb3e933c3fe0748f148f352b6348d8c857e2ac1f))
* F7 under the gauge, named for the units it switches to ([a31528e](https://github.com/splitsecpclive/overlay/commit/a31528eeda593543ad9e6c0c7315d39111c997a4))
* F9 under the map, like F7 under the gauge ([c00ff6f](https://github.com/splitsecpclive/overlay/commit/c00ff6fbff40dc88f65eca622c822bc238250a7e))
* fade out wrecked cars on the map and the lap bar until they respawn ([c3c90db](https://github.com/splitsecpclive/overlay/commit/c3c90dbc560397b25f434ed63d13a5b5a21b0d88))
* hexagons on the lap bar too ([66a39e0](https://github.com/splitsecpclive/overlay/commit/66a39e0aba526bc01095fca71bc509af9a283d37))
* keep shortcuts that closed again on the map, in grey ([dbe58ed](https://github.com/splitsecpclive/overlay/commit/dbe58edccf37d8cbcb246fb6f6216bbbe265ee11))
* key prompts beside the HUD, in the game's key-cap style ([a73cec4](https://github.com/splitsecpclive/overlay/commit/a73cec43c5645a7db558a06e11a4de20c486aec6))
* other cars as hexagons on the map, the game's own shape ([5173d5d](https://github.com/splitsecpclive/overlay/commit/5173d5dd9f5da1ace08a6f65ef7d092db8644dc7))
* standings gaps in yards and miles with mph ([1805d8c](https://github.com/splitsecpclive/overlay/commit/1805d8cc958395fceafe5cf8f950e3d939283894))
* standings gaps measured from you, not the leader ([58ceee0](https://github.com/splitsecpclive/overlay/commit/58ceee016b5fc48bd3dcd6ab325cad7c573e1077))
* the gauge waits for the engine to start after the intro ([ec55f76](https://github.com/splitsecpclive/overlay/commit/ec55f76f90f0b8dda6f41b1007e5a108b4b52f59))
* the map appears with the gauge, once the engine starts ([18fed88](https://github.com/splitsecpclive/overlay/commit/18fed88b14dcefb783f6f29c9c9c946dc9169c02))
* turn the map with the game camera, looking back included ([cc4a8e3](https://github.com/splitsecpclive/overlay/commit/cc4a8e398aa2915c48494dced9f61d6eeb11c150))


### Bug Fixes

* a dark halo around the key prompts' labels, readable on a bright road ([6fdf37b](https://github.com/splitsecpclive/overlay/commit/6fdf37b7477aad5f8101989297c58542dee2fa11))
* free the font texture and heap memory when unloading ([44cc441](https://github.com/splitsecpclive/overlay/commit/44cc4416516285adbbdcad0b9eaffdcb3b9b69c4))
* grey only shortcuts that opened after the intro ([ed4bab7](https://github.com/splitsecpclive/overlay/commit/ed4bab7f659db508db7636e400bf425b272bd2f6))
* hide the map and gauge during an instant replay ([8e2f58b](https://github.com/splitsecpclive/overlay/commit/8e2f58bea2160c467e1ba4d4d1ec5a4a6a9043b8))
* hide the standings too in a wreck's or an instant replay ([dd4945a](https://github.com/splitsecpclive/overlay/commit/dd4945adf03501b9f9430148c461472e61228232))
* keep your chevron on the map when looking sideways; a lighter road ([8c6235d](https://github.com/splitsecpclive/overlay/commit/8c6235d480297f10eece39036adfb52dae692f19))
* leave the game's glyph cache as it is ([7b6b57e](https://github.com/splitsecpclive/overlay/commit/7b6b57ece65f2413bd757317f498b8c0ce32246d))
* no map or gauge in the intro or a wreck's replay ([d44c71e](https://github.com/splitsecpclive/overlay/commit/d44c71e1728756ab00a7f2738d9552ce3ea1736f))
* the map's zoom in yards with mph ([58568c3](https://github.com/splitsecpclive/overlay/commit/58568c3c784b656da85f2c3b3175fee2057e695e))
