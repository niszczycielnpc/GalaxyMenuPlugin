# GalaxyMenu home-screen app (PKG)

This folder builds a **GalaxyMenu** icon for the PS5 home screen. Opening it serves a
small web page on `http://<PS5_IP>:9099/` that can install the GalaxyMenu payload into a
HEN folder (or `/data` for no HEN) and load the menu right away — handy on a console with
no HEN, where there is no HEN tab to launch a payload from.

## Status

Work in progress. What is here:

- `eboot.c` — the launcher/installer: a tiny web server, the install targets, and
  `elfldr_spawn()` (from OnionHEN's `libonion_elfldr`) to run the payload with no HEN.
- `payload_blob.S` — embeds `GLXY00001.elf` into the app so it is self-contained.
- `sce_sys/param.json`, `sce_sys/icon0.png` — the app's metadata and icon.
- `make_fself.py` — John Törnblom's fake-signer, from the PS5 Payload SDK `install_app` sample.

What still needs doing **on a real console**, because it cannot be built or tested in a
sandbox:

1. A PS5 home-screen `eboot.bin` must be a **fake-signed static ELF** with an SCE
   procparam segment (`make_fself` only accepts `ET_EXEC` / `ET_SCE_*`). A normal
   payload built by the SDK is `ET_DYN`, so the eboot has to be linked the way the SDK's
   `install_app` sample links its stub (`eboot.x`), or the launcher has to run as a payload
   that a minimal stub spawns. This wiring needs testing on hardware.
2. The `.pkg` itself is assembled by a **packaging tool** (e.g. Packwright) that needs
   FUSE / tools not present in CI-less sandboxes. See the GitHub Actions workflow in
   `../.github/workflows/build-pkg.yml`: push to your repo and the workflow builds the
   `.pkg` and attaches it to a release — the same path FPKGEx and ps5-pkg-builder use.

## Build (local, once the SDK and a packager are set up)

```sh
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
# 1. build the plugin payload first (produces GLXY00001.elf + the onion static libs)
#    see ../build.sh
# 2. copy the payload next to this file as GLXY00001.elf, then:
make ONION_LIB=/path/to/onion/build/lib ONION_INC=/path/to/onionHEN/source/libonion_elfldr/include
# 3. package sce_sys + eboot.bin into a .pkg with your packager (Packwright, orbis-pub-gen, ...)
```

## Credits

The home-screen-app approach follows John Törnblom's PS5 Payload SDK `install_app` sample,
and the PKG/CI method follows [FPKGEx](https://github.com/Arash847/FPKGEx) and
[ps5-pkg-builder](https://github.com/khaledq84ever/ps5-pkg-builder). Loading the payload uses
`libonion_elfldr` from OnionHEN / LightningMods.
