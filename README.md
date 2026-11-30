# Holendersky's galaxy menu

One big in-game menu for the PS5, as a plugin for [OnionHEN](https://github.com/aydencharles/onionHEN) —
think "VSH menu on PSP", with more in it. Hold a button combo and a window opens in the middle of the
screen with tabs for cheats, screen effects, a music player, power options, system info and settings.
The running game is frozen while it is open and continues when you close it.

It replaces two earlier plugins: **Nitro Cheats** (memory scanner) and **ScreenFX** (screen effects).

> **Status: 0.11, experimental.** A test release. It builds for the PS5 and the menu logic has host
> tests, but it has had only a few runs on one console (PS5 firmware 9.60, OnionHEN). It loads a small
> module into the system UI, so treat it as a beta and read [Safety](#safety) first.

## Features

- **Main** – freeze toggle, hide MAC address, close the running game, rest mode, restart,
  restart into Safe Mode *(experimental)*, shut down *(experimental)*
- **Nitro Cheats** – the full Nitro Cheats scanner (first scan, next scan, freeze values, saved lists)
- **ScreenFX** – scanlines, vignette, colour tint, black bars, dimming and presets, live
- **Music** – MP3 player with its own folder, track list, pause/stop, previous/next, volume, repeat and shuffle
- **System** – firmware, running game, temperatures, IP, MAC, free space, ps5debug state
- **Settings** – 8 menu colours, window size (70–130 %), window opacity, button combo, freeze options, reset
- **Credits**
- Settings are saved between sessions; a settings page also lives in the OnionHEN Toolbox

## Requirements

- A jailbroken PS5 running **OnionHEN 0.9.0 or newer** (the version with ELF plugins)
- An FTP client to copy files to the console
- For the Nitro tab: `ps5debug-NG.elf` (see [Nitro tab](#nitro-tab))

It is an OnionHEN plugin. It does **not** work with etaHEN: the two plugin formats are not compatible.

## Install

1. Delete the old `SCFX00001.elf` (ScreenFX), `NTRO00001.elf` (Nitro Cheats) and `NMNU00001.elf` (test build)
   from `/data/OnionHEN/plugins/` if you have them. The menu reminds you if they are still there.
2. Download `GLXY00001.elf` from the [Releases](../../releases) page.
3. Upload it over FTP to `/data/OnionHEN/plugins/GLXY00001.installing`
4. Rename it to `/data/OnionHEN/plugins/GLXY00001.elf`
5. OnionHEN picks it up and starts it. Open **Toolbox → Plugins → Holendersky's galaxy menu**.
6. Put your `.mp3` files in **`/data/OnionHEN/music/`**.
7. **Restart the console once** when you come from 0.10 or older. Later builds replace their drawing
   module in the system UI by themselves.

## Usage

Hold the combo (**L3 + R3** by default, about 0.1 s) to open and close the menu.

| Input | Result |
| --- | --- |
| Combo | Open / close the menu |
| L2 / R2 | Previous / next tab |
| D-pad, Cross, Circle | Move, select, back / close |
| Other keys | Shown in the footer of each tab |

Restart, Safe Mode, shut down and close game ask for a second Cross within 5 seconds.

### Music tab

Cross plays the selected track, Square pauses, Triangle stops, L1 / R1 go to the previous / next track,
Left / Right change the volume, Options cycles *repeat all → repeat one → shuffle → off*.
Tracks are read from `/data/OnionHEN/music/` (sorted by name, up to 256 files); open the tab or use
*Look for new MP3 files* in Settings to rescan.

### Nitro tab

The Nitro Cheats scanner works as before and needs **ps5debug-NG**. Put `ps5debug-NG.elf` in
`/data/OnionHEN/nitro/`; the menu starts it for you. Saved address lists are kept there too.

### Hide MAC address

Masks the address in this menu (`aa:bb:cc:**:**:**`). It does not change the console's real address and it does
not hide it in the console's own Settings screen.

## Good to know

- In a game the window is drawn on the game's system UI layer. On the **home screen** that layer is not
  shown, so by default the combo opens the menu's page in the Toolbox instead
  (*Settings → Combo on the home screen opens*: Toolbox page / Window (experimental) / Off).
- The menu only reads the pad; the game is frozen while the menu is open, so it does not react to your
  presses. If *Freeze the game* is off, the game still gets the button presses.
- Screen effects are **overlays** drawn over the picture: no blur, sharpening or real rescaling.
- Music output and playing music during a game are new and lightly tested.

## Safety

The plugin loads a drawing module into the PS5 system UI (SceShellUI), the same way OnionHEN loads its own
Toolbox. That is the experimental part.

- The module only loads when *Menu on screen* is on in the Toolbox page (on by default).
- It hooks into OnionHEN's existing per-frame hook. If that hook is not found, it installs nothing.
- If the system UI restarts within 90 seconds of loading the module, the plugin switches the on-screen menu
  off by itself and saves that. Switch it on again in the Toolbox.
- **Safe Mode** and **shut down** call system functions that have not been verified on every firmware.
  If the console refuses, you get a message in the menu and nothing else happens.
- Nothing is written to the system. If something goes wrong, restart the console.
  To remove the plugin, delete `/data/OnionHEN/plugins/GLXY00001.elf`.

You use this at your own risk.

## Troubleshooting

| Problem | Try this |
| --- | --- |
| No page in the Toolbox | Check the file name is exactly `GLXY00001.elf` and that OnionHEN supports ELF plugins |
| Combo does nothing | Check *Menu on screen* in the Toolbox page is on, and *Button combo* is not *Off* |
| Old look or new features missing after an update | Restart the console (needed once when coming from 0.10) |
| Nothing on the home screen | Check *Combo on the home screen opens*; send `renderer.log` (see below) |
| MAC / firmware show *unknown* | Send `GLXY00001.log` with your firmware version |
| *Menu on screen* switched itself off | The system UI restarted right after loading; see the logs and open an issue |

Logs and files on the console:

| Path | What |
| --- | --- |
| `/data/OnionHEN/GLXY00001.log` | Plugin log |
| `/data/OnionHEN/galaxymenu/renderer.log` | Drawing module log |
| `/data/OnionHEN/galaxymenu/effects.ini` | Screen effects settings |
| `/data/OnionHEN/plugins/GLXY00001.ini` | Saved settings |
| `/data/OnionHEN/music/` | Your MP3 files |

When you report a problem, please attach the logs and say which firmware and OnionHEN version you use.

## Roadmap

- The menu on the home screen (in progress)
- Screenshot, FTP on/off, update lock, fan threshold, battery and clock in the menu
- Hide the MAC address in the console's own Settings screen

## Building from source

The loader and the drawing module use OnionHEN internals, so the build runs inside an OnionHEN checkout.

```sh
git clone https://github.com/aydencharles/onionHEN
git clone https://github.com/OnionBuddies/onionHEN-plugin-sdk
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
./build.sh onionHEN onionHEN-plugin-sdk     # -> build/bin/GLXY00001.elf
tests/run_hub_test.sh                       # host tests (gcc and ffmpeg)
```

You need the [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) **with libc++** (its `libcxx.sh`),
CMake 3.20+, Ninja and Python 3. `build.sh` adds one line to the OnionHEN `source/CMakeLists.txt` and skips
OnionHEN's own daemon targets.

### How it works

| Part | Runs in | Job |
| --- | --- | --- |
| `source/` | plugin process | Tabs and key logic (`nm_hub.c`), Nitro scanner (`nc_*.c`), music player (`nm_music.c`), system and power calls (`nm_sys.c`), settings, Toolbox page; publishes the window to `screen.bin` |
| `renderer/` | SceShellUI | Draws PUI panels and labels centred on screen, draws the screen effects from `fx.bin`, reads the pad and sends key presses back in `input.bin` |

## Credits

- Holendersky - assisting Claude
- Claude (Anthropic) - AI developer
- [OnionHEN](https://github.com/aydencharles/onionHEN) and the
  [OnionHEN Plugin SDK](https://github.com/OnionBuddies/onionHEN-plugin-sdk): plugin system, remote ELF loader
- [onionHEN-ntp-plugin](https://github.com/OnionBuddies/onionHEN-ntp-plugin): project layout
- Pharaoh2k: ps5debug-NG
- John Törnblom and contributors: [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk)
- [minimp3](https://github.com/lieff/minimp3) by lieff (CC0)
- The etaHEN team, whose work OnionHEN builds on

## License

[GPL-3.0](LICENSE). The plugin links OnionHEN libraries, which are GPL-3.0.
