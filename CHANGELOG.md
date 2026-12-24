# Changelog

## 0.36 - not released yet

### New
- **Runs without a HEN (experimental, not yet tested on a console).** If neither OnionHEN nor etaHEN is running, the
  plugin installs its own `Application.Update` and `GamePad.GetData` hooks in the system UI (using OnionHEN's detour
  helper) instead of chaining onto a HEN's. Start it from a plain ELF loader on port 9021. The *System* tab then shows
  "no HEN".

## 0.35 - 2026-12-24

### New
- **etaHEN support, experimental**: put `GLXY00001.elf` in `/data/etaHEN/payloads/`; the menu loads from there. It waits
  for the etaHEN Toolbox and uses its hooks. Tested on firmware 12.00. For etaHEN 2.5B there is also `GLXY00001.plugin`
  (not tested).
- The ELF Loader tab also looks in etaHEN's payload folders.
- The System tab shows which HEN the menu runs under.

### Changed
- Starting the menu a second time ends the older one first.
- Without OnionHEN the log lists the running programs, to see which HEN it is.

## 0.32 - 2026-12-23

The first public version since 0.11. The builds in between were only tested by the author.

### New
- **New look**: neon frames, icons, switches, sliders, temperature gauges, a side panel with live equalizer and a
  temperature graph. Everything is drawn by the plugin in one of 8 colours.
- **The menu opens on the home screen**, not only in games. A short one-time setup finds the right place to draw it.
- **ELF Loader tab**: starts and stops `.elf` files from the console and from USB drives.
- **Works with both plugin protocols of OnionHEN**, from before and since v1.0.0-beta2.
- If the plugin crashes, it writes down where, in `GLXY00001.log`.

### Fixed
- **Music can be heard now.** The PS5 mutes programs in the background, so the sound is played from inside the system
  UI. It goes on during games.
- The home screen no longer reacts to the controller while the menu is open.

### Changed
- Default colour is cyan, and the combo on the home screen opens this menu instead of the Toolbox page. If you had
  picked something else, your choice is kept; the Toolbox page can be chosen again in Settings.
- Builds against OnionHEN v1.0.0-beta2, the last version with source.

## 0.11 - 2026-11-30

First public version: Main, Nitro Cheats, ScreenFX, Music, System, Settings and Credits tabs.
