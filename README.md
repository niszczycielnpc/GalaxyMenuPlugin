# Holendersky's galaxy menu

**One menu for your jailbroken PS5: cheats, screen effects, music, ELF loader, power options and console info, over
any game and over the home screen.** Think "VSH menu on PSP", with more in it.

![The menu, Main tab](docs/main.png)

Hold a button combo and a neon overlay opens. The running game is frozen while it is open and goes on when you close
it. It runs under [OnionHEN](https://github.com/aydencharles/onionHEN), [etaHEN](https://github.com/etaHEN/etaHEN),
[nexHEN](https://github.com/LightningMods/nexHEN), or with **kstuff alone (no HEN)** - the same single payload works in
all of them.

It replaces two earlier plugins: **Nitro Cheats** (memory scanner) and **ScreenFX** (screen effects).

> **Status: 0.45, beta.** The menu runs under OnionHEN, etaHEN, nexHEN and with kstuff alone (no HEN), in games and on
> the home screen. Tested on firmware 12.00; older builds also ran on 9.60. It loads a small module into the system UI,
> so please read [Safety](#safety) first. [Reports from other firmwares](#help-and-feedback) are very welcome.

| | |
| --- | --- |
| ![ELF Loader tab](docs/elf-loader.png) | ![ScreenFX tab](docs/screenfx.png) |
| ![Music tab](docs/music.png) | ![Settings tab in red](docs/settings-red.png) |

*Pictures rendered on a PC with the plugin's own drawing code; the readings and file names in them are made up.*

What is new in each version: see the [changelog](CHANGELOG.md).

## Features

- **Main** – freeze toggle, hide MAC address, close the running game, rest mode, restart,
  restart into Safe Mode *(experimental)*, shut down *(experimental)*
- **Nitro Cheats** – the full Nitro Cheats scanner (first scan, next scan, freeze values, saved lists)
- **ScreenFX** – scanlines, vignette, colour tint, black bars, dimming and presets, live
- **Music** – MP3 player that keeps playing in games and on the home screen, with its own folder, track list, pause/stop, previous/next, volume, repeat and shuffle
- **ELF Loader** – lists `.elf` files from the console and USB drives, starts and stops them
- **System** – fan speed control (Auto / Quiet / Normal / Cool / Max), plus firmware, running game, temperatures, IP, MAC, free space, ps5debug state
- **Processes** – lists running payloads and apps with their pid and closes the selected one (system processes are protected)
- **Settings** – 8 menu colours, window size (70–130 %), window opacity, button combo, freeze options, reset
- **Themes** – animated effects over the menu: Snow (flakes + frosty corner images), Fireworks, Anime Waifu (characters in the corners), or Standard
- **Credits**
- On every tab: CPU and SoC temperature gauges, volume, console info, and a side panel with the active
  screen effects, the current track with a live equalizer, and the temperature of the last minute
- Works on the **home screen** too (see [Home screen](#home-screen))
- Settings are saved between sessions; with OnionHEN a settings page also lives in its Toolbox

### Themes

Pick an animated background on the **Themes** tab. *Standard* is the original neon look; the others add effects over the
menu without covering the text.

| | |
| --- | --- |
| ![Snow theme](docs/theme-snow.png) | ![Fireworks theme](docs/theme-fireworks.png) |
| *Snow - falling flakes and frosty corners* | *Fireworks - shells burst in the background* |
| ![Anime Waifu theme](docs/theme-waifu.png) | |
| *Anime Waifu - characters rest in the corners* | |

## Requirements

- A jailbroken PS5 running **OnionHEN 0.9.0 or newer** (the version with ELF plugins), **etaHEN** (Toolbox on) or
  **nexHEN**, or **kstuff alone** with no HEN
- An FTP client to copy files to the console
- For the Nitro tab: `ps5debug-NG.elf` (see [Nitro tab](#nitro-tab))

OnionHEN changed the format of its plugin messages in v1.0.0-beta2. The menu speaks both the old and the new one and
finds out by itself which it needs; `GLXY00001.log` says which one it was.

Run only one HEN at a time. The menu finds out by itself which one it is; the *System* tab shows it.

## Install

### OnionHEN

Download `GLXY00001.elf` from the [Releases](../../releases) page and upload it over FTP to `/data/OnionHEN/plugins/`:
the menu loads from there. Its page appears under **Toolbox → Plugins → Holendersky's galaxy menu**. Hold
**L1 + R1 + Touchpad** in a game or on the home screen; the first time on the home screen it asks one question, see
[Home screen](#home-screen).

Optional: put `.mp3` files in `/data/GalaxyMenu/music/` and `.elf` files in `/data/GalaxyMenu/elf/`.

**Updating:** replace the file and restart the console.

### etaHEN / nexHEN

Use the same `GLXY00001.elf` as for OnionHEN, from the [Releases](../../releases) page. Start etaHEN (or nexHEN,
which is built on etaHEN) first, then upload the file over FTP to `/data/etaHEN/payloads/` (for nexHEN,
`/data/nexHEN/payloads/`). Open the HEN's **Payloads** menu and launch `GLXY00001.elf` from there - that is where the
plugin is started, unlike OnionHEN where it loads from the **Plugins** tab. nexHEN is recognised and handled the same
way as etaHEN; the *System* tab shows which one is running.

A message says that the menu has started, and a second one when it is ready. Then hold **L1 + R1 + Touchpad**.

For etaHEN 2.5B there is also `GLXY00001.plugin`, the same program with that version's plugin header, for
`/data/etaHEN/plugins/`.

What is different with etaHEN:

- The menu needs the **etaHEN Toolbox**. It waits until the Toolbox is up, for a minute or so if it cannot tell; if the
  Toolbox is off, you get a message and the menu follows as soon as you switch it on.
- There is no page in the Toolbox. Everything is in the menu's own *Settings* tab.
- Logs, settings, artwork and music all stay in `/data/GalaxyMenu/`, whatever launched the payload. The menu creates them.
- The ELF Loader tab and the start of ps5debug-NG need an ELF loader on port 9021 (John Törnblom's elfldr), and cannot
  see whether a file is still running.

### No HEN (kstuff only)

The menu can run with no HEN, as long as kstuff is loaded. Send `GLXY00001.elf` to an ELF loader on port 9021 and hold
the combo. Hooking the system UI needs a working userland `mprotect`; kstuff's HV bypass provides it, and the renderer
goes through that instead of the ptrace-based kernel path a HEN would set up. If kstuff's HV mprotect is not available,
the menu cannot be shown and `renderer.log` says so - load a HEN (OnionHEN, etaHEN or nexHEN) in that case. The
`no_own_hook` file still turns the own-detour off.

**Coming from the old plugins?** Delete `SCFX00001.elf` (ScreenFX), `NTRO00001.elf` (Nitro Cheats) and
`NMNU00001.elf` (test build) from `/data/OnionHEN/plugins/`. The menu reminds you if they are still there.

## Usage

Hold the combo (**L1 + R1 + Touchpad** by default, about 0.1 s) to open and close the menu. In *Settings* you can
change it to L2 + R2 + Options, L3 + R3 + Touchpad or L3 + R3.

| Input | Result |
| --- | --- |
| Combo | Open / close the menu |
| L2 / R2 | Previous / next tab |
| D-pad, Cross, Circle | Move, select, back / close |
| Other keys | Shown in the footer of each tab |

Restart, Safe Mode, shut down and close game ask for a second Cross within 5 seconds.

### Home screen

The PS5 system UI is a stack of layers, and which one can be seen on the home screen differs between firmwares.
So the first time you use the combo there, a one-time setup runs: a small box appears on one layer after the
other, about four seconds each. **Press Cross when you can see the box.** The menu opens there from then on.

- While the menu is open, the home screen underneath does not react to the controller.
- Wrong layer, or the menu disappeared after a firmware update? Use *Settings → Home screen: set up the display
  again* (open the menu in a game if you cannot see it on the home screen), or delete
  `/data/GalaxyMenu/home_layer.txt` and restart the console.
- If you never confirm a box, the menu's page in the Toolbox opens instead (OnionHEN only).
- *Settings → Combo on the home screen opens* switches between this menu, the Toolbox page and nothing.

### Music tab

Cross plays the selected track, Square pauses, Triangle stops, L1 / R1 go to the previous / next track,
Left / Right change the volume, Options cycles *repeat all → repeat one → shuffle → off*.
Tracks are read from `/data/GalaxyMenu/music/` (sorted by name, up to 256 files); open the tab or use
*Look for new MP3 files* in Settings to rescan.

### ELF Loader tab

Shows the `.elf` files it finds; the list refreshes by itself when you plug in a drive or upload a file.

| Shown as | Folder |
| --- | --- |
| Console | `/data/GalaxyMenu/elf/` (created by the menu) |
| Autostart | `/data/OnionHEN/payloads/` (OnionHEN starts these at boot) |
| etaHEN | `/data/etaHEN/payloads/` |
| USB 0 - 3 | the main folder of the drive, `elf/`, `payloads/`, `OnionHEN/payloads/` and `etaHEN/payloads/` |

Cross starts a file, or stops it when it is running (press twice). The file goes to OnionHEN's own ELF loader
(port 9020), and running programs are recorded the same way OnionHEN does it. If that loader does not answer, the
file is sent to port 9021 instead; the menu can then not tell whether it is still running.
OnionHEN plugins are refused here: those belong in `/data/OnionHEN/plugins/`.
**An ELF can do anything on your console. Only start files you trust.**

### Nitro tab

The Nitro Cheats scanner works as before and needs **ps5debug-NG**. Put `ps5debug-NG.elf` in
`/data/GalaxyMenu/nitro/`; the menu starts it for you. Saved address lists are kept there too.

### Hide MAC address

Masks the address in this menu (`aa:bb:cc:**:**:**`). It does not change the console's real address and it does
not hide it in the console's own Settings screen.

## Good to know

- The artwork is drawn by the plugin itself, in your menu colour. After a colour or opacity change the window is
  rebuilt, which takes about a second. If the system UI cannot load the pictures, the menu falls back to plain panels.
- In a game the menu only reads the pad; the game is frozen while the menu is open, so it does not react to your
  presses. If *Freeze the game* is off, the game still gets the button presses.
- Screen effects are **overlays** drawn over the picture: no blur, sharpening or real rescaling.
- The PS5 mutes programs that run in the background, so the plugin only decodes the music and its module inside the
  system UI plays it. That way it is also heard during a game, mixed with the game's own sound.

## Safety

The plugin loads a drawing module into the PS5 system UI (SceShellUI), the same way OnionHEN loads its own
Toolbox. That is the part to understand before you use it.

- The module only loads when *Menu on screen* is on in the Toolbox page (on by default).
- It hooks into the per-frame hook OnionHEN or etaHEN has already placed. If that hook is not found, it installs
  nothing.
- If the system UI restarts within 90 seconds of loading the module, the plugin switches the on-screen menu
  off by itself and saves that. Switch it on again in the Toolbox. With etaHEN it stays off until the plugin is
  started again.
- **Safe Mode** and **shut down** call system functions that have not been verified on every firmware.
  If the console refuses, you get a message in the menu and nothing else happens.
- Nothing is written to the system. If something goes wrong, restart the console.
  To remove the plugin, delete `/data/OnionHEN/plugins/GLXY00001.elf`.

You use this at your own risk.

## Troubleshooting

| Problem | Try this |
| --- | --- |
| No page in the Toolbox | `GLXY00001.log` should say *signed in* and *ready* after *starting*. Check the file name is exactly `GLXY00001.elf` and that OnionHEN supports ELF plugins |
| Combo does nothing | Check *Menu on screen* in the Toolbox page is on, and *Button combo* is not *Off* |
| Old look or new features missing after an update | Restart the console |
| Nothing on the home screen | See [Home screen](#home-screen) and run the setup again; check *Combo on the home screen opens*; send `renderer.log` (see below) |
| No music | Look at the volume in the Music tab, then send `renderer.log` (lines starting with `sound:`) and `GLXY00001.log` (`[music]`) |
| MAC / firmware show *unknown* | Send `GLXY00001.log` with your firmware version |
| Menu opens without the neon artwork | See the `artwork:` lines in `GLXY00001.log`; pick another colour or opacity to draw it again |
| *Menu on screen* switched itself off | The system UI restarted right after loading; see the logs and open an issue |

Logs and files on the console:

| Path | What |
| --- | --- |
| `/data/GalaxyMenu/GLXY00001.log` | Plugin log |
| `/data/GalaxyMenu/renderer.log` | Drawing module log |
| `/data/GalaxyMenu/home_layer.txt` | Where the menu is drawn on the home screen |
| `/data/GalaxyMenu/skin/` | Menu artwork, drawn by the plugin |
| `/data/GalaxyMenu/elf/` | Your ELF files for the ELF Loader tab |
| `/data/GalaxyMenu/effects.ini` | Screen effects settings |
| `/data/GalaxyMenu/GLXY00001.ini` | Saved settings |
| `/data/GalaxyMenu/music/` | Your MP3 files |


## Help and feedback

This is made for the scene, by one person with one console, so your reports really help. Please open an
[issue](../../issues) when something does not work, and also when it does, on a firmware nobody has confirmed yet.
Say which **firmware**, which **HEN and version** and which **version of the menu** you use, what you did, and attach
`GLXY00001.log` and `renderer.log`. The logs hold no account names or passwords, but they do
show the console's local user number and the paths of files you start with the ELF Loader.

Ideas and pull requests are welcome too.

## Home-screen app (PKG) — in progress

A separate **GalaxyMenu** home-screen app is being built so the payload can be installed and launched without digging
through a HEN's menus — useful above all on a console with **no HEN** (kstuff only), where there is no HEN tab to start
a payload from. The app is a fake-signed PKG that, when opened, serves a small web page on `http://<PS5_IP>:9099/` to:

- **install** the payload into a HEN folder — `/data/OnionHEN/plugins`, `/data/etaHEN/payloads`,
  `/data/nexHEN/payloads` — or into `/data` for no HEN,
- **load GalaxyMenu now** (runs the payload directly), and
- show where the payload file is, so a `plgmgr` auto-loader user can drop it in and have it start too.

The source for the app and the CI that builds the `.pkg` live in [`pkg/`](pkg/). Because a PS5 home-screen `eboot`
must be a fake-signed static ELF and the `.pkg` needs the publishing tools, the `.pkg` is produced by a
**GitHub Actions** workflow (see [`.github/workflows/`](.github/workflows/)) — the same way FPKGEx and ps5-pkg-builder
ship theirs — and attached to the [Releases](../../releases) page.

### Where the payload lives

| Setup | Put `GLXY00001.elf` in |
| --- | --- |
| OnionHEN | `/data/OnionHEN/plugins/` |
| etaHEN | `/data/etaHEN/payloads/` |
| nexHEN | `/data/nexHEN/payloads/` |
| No HEN / plgmgr | `/data/` (or wherever your auto-loader watches) |

Whatever launches it, GalaxyMenu keeps its own files in `/data/GalaxyMenu/`.

## Still planned

- The home-screen PKG above (finishing the eboot loader and the CI `.pkg`)
- Hiding the MAC address in the console's own Settings screen
- Screenshot, FTP on/off, update lock, battery and clock in the menu

## Building from source

The loader and the drawing module use OnionHEN internals, so the build runs inside an OnionHEN checkout.
OnionHEN stopped publishing its source after **v1.0.0-beta2**, the last GPL-3.0 version, so that is the one to use. If
you clone the main branch instead, `build.sh` switches it to that tag for you.

```sh
git clone --branch v1.0.0-beta2 https://github.com/aydencharles/onionHEN
git clone https://github.com/OnionBuddies/onionHEN-plugin-sdk
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
./build.sh onionHEN onionHEN-plugin-sdk     # -> build/bin/GLXY00001.elf and .plugin
tests/run_hub_test.sh                       # host tests (gcc and ffmpeg)
```

`tests/preview.c` and `tests/preview.py` render every tab to a PNG on a PC, using the plugin's own layout and artwork
code.

You need the [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) **with libc++** (its `libcxx.sh`),
CMake 3.20+, Ninja and Python 3. `build.sh` adds one line to the OnionHEN `source/CMakeLists.txt` and skips
OnionHEN's own daemon targets.

### How it works

| Part | Runs in | Job |
| --- | --- | --- |
| `source/` | its own process | Tabs and key logic (`nm_hub.c`), Nitro scanner (`nc_*.c`), music player (`nm_music.c`, `nm_audio.c`), ELF loader (`nm_elf.c`), system and power calls (`nm_sys.c`), artwork (`nm_skin.c`), sign-in to OnionHEN (`nm_session.c`), differences between HENs (`nm_hen.c`), settings, Toolbox page; publishes the window to `screen.bin` and the equalizer to `live.bin` |
| `renderer/` | SceShellUI | Lays the window out (`include/nm_view.h`) with PUI images, panels and labels, finds the home screen layer, draws the screen effects from `fx.bin`, plays the music (`include/nm_player.h`), reads the pad and sends key presses back in `input.bin` |

## Credits

- Holendersky - assisting Claude
- Claude (Anthropic) - AI developer
- [OnionHEN](https://github.com/aydencharles/onionHEN) / LightningMods and the
  [OnionHEN Plugin SDK](https://github.com/OnionBuddies/onionHEN-plugin-sdk): plugin system, remote ELF loader,
  `libonion_proc`, `libonion_elfldr`. The **fan control** (`/dev/icc_fan` ioctl) and **process kill** (DECID authid +
  `sceKernelTerminateProcess`) were adapted from OnionHEN's `daemon_fan.cpp` and `daemon_fs.cpp`.
- [onionHEN-ntp-plugin](https://github.com/OnionBuddies/onionHEN-ntp-plugin): project layout
- Pharaoh2k: ps5debug-NG
- John Törnblom and contributors: [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) and its `install_app`
  sample (home-screen app / `make_fself.py`)
- [nexHEN](https://github.com/LightningMods/nexHEN) team: HEN compatibility target
- The home-screen **PKG** method follows [FPKGEx](https://github.com/Arash847/FPKGEx) and
  [ps5-pkg-builder](https://github.com/khaledq84ever/ps5-pkg-builder) (fake-signed eboot + CI packaging)
- [minimp3](https://github.com/lieff/minimp3) by lieff (CC0)
- [ps5-hud-dualsense-overlay](https://github.com/erickdavestech/ps5-hud-dualsense-overlay) by erickdavestech:
  showed how to load pictures into system UI image widgets
- [dcord](https://github.com/abhi245y/dcord) by abhi245y: found out that sound played from the system UI is heard
  during games
- [etaHEN](https://github.com/etaHEN/etaHEN) by LightningMods and its team, whose work OnionHEN builds on

## License

[GPL-3.0](LICENSE). The plugin links OnionHEN libraries, which are GPL-3.0.
