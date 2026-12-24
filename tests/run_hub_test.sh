#!/usr/bin/env bash
# Builds and runs the hub host test (needs gcc or clang and ffmpeg with an MP3 encoder).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
W="${TMPDIR:-/tmp}/nm-hub-test"
rm -rf "$W"; mkdir -p "$W/music" "$W/nitro" "$W/gen"
sed -e 's/@ONION_PLUGIN_ID@/GLXY00001/' -e 's/@ONION_PLUGIN_VERSION@/0.0/' -e 's/@ONION_PLUGIN_NAME@/Holendersky'"'"'s galaxy menu/' \
  "$HERE/include/plugin_config.h.in" > "$W/gen/plugin_config.h"
ffmpeg -loglevel error -f lavfi -i "sine=frequency=440:duration=4" -ac 2 -ar 44100 -b:a 128k "$W/music/b-second.mp3"
ffmpeg -loglevel error -f lavfi -i "sine=frequency=880:duration=4" -ac 1 -ar 22050 -b:a 64k "$W/music/a-first.mp3"
S="$HERE/source"
${CC:-gcc} -std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -DNM_HOST -I"$HERE/include" -I"$W/gen" -o "$W/hub_test" \
  "$HERE/tests/hub_test.c" "$S/nm_hub.c" "$S/nm_elf.c" "$S/nm_fan.c" "$S/nm_proc.c" "$S/nm_skin.c" "$S/nm_theme_data.c" "$S/nm_sys.c" "$S/nm_music.c" "$S/nm_audio.c" "$S/nm_settings.c" \
  "$S/nc_menu.c" "$S/nc_client.c" "$S/nc_scan.c" "$S/nc_values.c" "$S/nc_freeze.c" "$S/nc_loader.c" \
  "$S/nc_settings.c" "$S/fx_settings.c" -lpthread -lm
"$W/hub_test" "$W"
