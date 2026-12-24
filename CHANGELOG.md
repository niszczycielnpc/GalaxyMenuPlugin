# Changelog

## 0.45 - not released yet

### Added
- **Processes tab.** A new tab lists the running homebrew payloads and apps (name + pid); the console's own system
  programs (SceShellUI, the HENs, kstuff, elfldr, the menu itself) are shown greyed out and refused. Cross closes the
  selected process after a confirm - DECID authid + `sceKernelTerminateProcess`, with a SIGKILL fallback (the same path
  OnionHEN's daemon uses). Triangle rescans; the list also refreshes itself while open.
- **Fan speed control** on the System tab (top row). Presets Auto / Quiet / Normal / Cool / Max map to a fan threshold
  in Celsius; lower makes the fan ramp up sooner (cooler and louder). It is written to `/dev/icc_fan` (ioctl
  `0xC01C8F07`) and re-applied every ~2 s, because the system otherwise reasserts its own curve. Auto hands control back.

- **Themes tab with animated backgrounds.** A new "Themes" tab (ninth in the bar) picks the background scene:
  - **Standard** - the original neon galaxy HUD, unchanged.
  - **Anime Waifu** - the two characters rest in the bottom corners and sway gently, with drifting motes.
  - **Fireworks** - shells rise and burst across the screen, sparks falling under gravity and fading out.
  - **Snow** - light-blue flakes drift down, with frosty winter images (snow-laden pine, ice crystals) in the four
    screen corners.
  Everything a scene adds - the particle pool and the corner images - is drawn **in front** of the window (the corner
  images and waifu characters are finished PNGs embedded in the plugin and written into the artwork set on the console).
  There is no full-screen background fill: an earlier draft put a backdrop behind the window, but on console that layer
  did not composite and disturbed the menu, so scenes now only add foreground effects and corner art. Standard is
  untouched. The scene is saved and published to the renderer as `screen.scene`.
- The tab bar now holds nine tabs; tab artwork is regenerated (artwork id bumped) and the labels use a slightly
  smaller font so "Nitro Cheats" still fits the narrower tab.

### Notes
- Snow and fireworks are procedural (no artwork files). The particle animation updates ~30 times a second while the
  menu is open and a non-standard scene is active; watch for any frame-rate cost on console and tell me if it stutters.

## 0.44 - not released yet

### Changed
- **No HEN: hook the system UI through kstuff's userland mprotect (HV bypass).** The reason no-HEN failed was that every
  mprotect went through the ptrace-based kernel path, which needs a HEN and fails (and could reset ShellUI) without one.
  The renderer now resolves `sceKernelMprotect`, probes whether it can make a page RWX (exactly as OnionHEN's ShellUI
  does to set `has_hv_bypass`), and routes all of its patching - and the detour library's - through it when it works.
  With kstuff loaded and no HEN, the own-detour can now install and the menu appears. If that userland mprotect is not
  available, the renderer reports it and the menu needs a HEN; it no longer falls back to the path that reset ShellUI.

## 0.43 - not released yet

### Changed
- **No HEN: the plugin no longer touches the system UI, and says the menu needs a HEN.** Console logs showed that with
  no HEN, `mprotect` on the system UI's code pages fails and even loading the renderer into it can reset it - hooking
  SceShellUI needs the kernel read/write a HEN sets up, which is why the exact same method patches cleanly under nexHEN
  but not with no HEN. The menu therefore requires a HEN (OnionHEN, etaHEN or nexHEN); with none, the plugin starts,
  reports that a HEN is needed, and leaves the system UI alone instead of risking a reset. The own-detour and its
  `no_own_hook`/prologue machinery are kept in the renderer but are now unreachable without a HEN.

## 0.42 - not released yet

### Changed
- **No HEN: the menu just works, no setup.** The own-detour is now on by default with no HEN, so swapping HENs or running
  without one needs no `enable_own_hook` file anymore. It installs its own `Application.Update` hook with the same
  two-phase relocating detour OnionHEN uses for its own hooks, and fails safe (no patch, no crash) if a prologue cannot
  be relocated. An escape hatch remains: a `no_own_hook` file in the menu folder turns the own-detour off.

## 0.41 - not released yet

### Changed
- **Spelling: the HEN is "nexHEN"** (not "NextHEN") - corrected on the *System* tab, in all log messages and
  throughout the code and docs.
- **No HEN: one hook attempt instead of two minutes of retrying.** With no HEN there is nothing to chain onto, so the
  renderer no longer loops for ~120 s retrying (which kept ShellUI elevated the whole time and could reset it). It makes
  one attempt and restores the process state immediately. To actually draw the menu without a HEN, enable the own-detour
  path with an empty `enable_own_hook` in the menu folder; the original `Application.Update` prologue is a standard,
  relocatable frame setup, so the self-hook has a real chance there now.

## 0.40 - not released yet

### Changed
- **Much lighter, faster renderer load (fixes the nexHEN freeze during loading).** On every start the renderer used to
  dump the full Mono introspection of several system-UI classes - hundreds of log lines, taking the Mono loader lock the
  whole time. Under nexHEN, which keeps patching the React-Native home screen, that stalled the system UI for the whole
  load and could take it down on the first try. The dump is now off unless an empty `log_mono` file is placed in the
  menu folder. The menu never needed it.
- **nexHEN: stop retrying the controller hook for a minute.** nexHEN never detours `GamePad.GetData`, so the renderer
  now tries a few times and moves on instead of spinning for ~60 s, shortening the load. (The home screen still moves
  under the menu, as noted in 0.39.)

## 0.39 - not released yet

### Fixed
- **nexHEN now chains cleanly and no longer resets the system UI.** nexHEN does place a Mono detour on
  `Application.Update`, but with a `mov r11, imm64; jmp r11` jump instead of OnionHEN's `jmp [rip]`. The menu already
  chained onto it, but it patched that target with a non-atomic, misaligned 8-byte write; a thread running the method
  mid-write could read half an address and crash SceShellUI (it reset once, then came up on the retry). That target is
  now swapped with the same atomic 16-byte `cmpxchg16b` write used for the `jmp [rip]` form, so the method is never seen
  half-updated.

### Known
- Under nexHEN the controller hook (`GamePad.GetData`) is not placed - nexHEN does not detour it, so there is nothing
  to chain onto. The menu draws and takes input, but the home screen keeps moving underneath it rather than freezing.

## 0.38 - not released yet

### Changed
- **nexHEN: inject right away and probe the hook.** nexHEN patches the home screen through React Native/Hermes, not
  through the Mono `Application.Update` detour that OnionHEN and etaHEN place - so there is nothing for the menu to chain
  onto, and it was stuck waiting for a Toolbox signal that never comes. Now the menu injects its renderer into the
  system UI immediately (its UI is already up when nexHEN launches the payload) and, finding no detour to chain onto,
  writes the method prologue to `renderer.log`. Showing the menu under nexHEN needs the own-detour path (as for no HEN):
  opt in with `enable_own_hook`.

### Known
- Under nexHEN the menu does not draw yet unless own-detour is enabled, because nexHEN installs no Mono hook to chain
  onto. The prologue now logged under nexHEN is what the own-detour relocator needs to be made reliable.

## 0.37 - not released yet

### New
- **nexHEN support.** nexHEN is built on etaHEN, so the menu now recognises it (process `nexHEN Daemon`,
  `/system_tmp/nexHEN`), names it on the *System* tab, and chains onto its hooks and waits for its Toolbox the same way
  it does for etaHEN. Load `GLXY00001.elf` from `/data/etaHEN/payloads/`.

### Changed
- **No-HEN mode is now safe by default.** When no HEN is recognised, the renderer first tries to chain onto an existing
  hook (covers any unrecognised HEN whose Toolbox is already up). It only installs its own detour - the step that could
  reset the system UI - when nothing is hooked **and** the user opts in with an empty file `enable_own_hook` in the menu
  folder. The method prologue is written to `renderer.log` before the detour, so a failed attempt leaves the bytes
  needed to fix it instead of only a reset.

### Fixed
- No-HEN standalone previously reset the system UI on a console: it tried to relocate the live system-UI code on the
  first attempt. That path is now opt-in and instrumented (see above); chaining is preferred whenever a hook exists.

## 0.36 - superseded by 0.37

### New
- **Runs without a HEN (experimental).** If no HEN is running, the plugin installs its own `Application.Update` and
  `GamePad.GetData` hooks in the system UI instead of chaining onto a HEN's. Start it from a plain ELF loader on port
  9021. The *System* tab then shows "no HEN". (Reworked in 0.37 after it reset the system UI on a console.)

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
