#!/usr/bin/env bash
# Builds GLXY00001.elf inside an OnionHEN source checkout.
#
#   PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk \
#   ./build.sh /path/to/onionHEN /path/to/onionHEN-plugin-sdk
#
# OnionHEN stopped publishing its source after v1.0.0-beta2, the last GPL-3.0 version:
#   git clone -b v1.0.0-beta2 https://github.com/aydencharles/onionHEN
# A checkout of the main branch has no source; this script then switches it to that tag.
#
# The OnionHEN checkout gets one extra add_subdirectory() line and its own
# util/daemon/bootstrapper/unpacker targets are skipped (they need extra blobs).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ONION="${1:?path to an onionHEN checkout}"
SDK="${2:?path to an onionHEN-plugin-sdk checkout}"
: "${PS5_PAYLOAD_SDK:?set PS5_PAYLOAD_SDK}"
LISTS="${ONION}/source/CMakeLists.txt"
ONION_TAG=v1.0.0-beta2

if [ ! -f "${LISTS}" ]; then
  echo "No OnionHEN source in ${ONION}, fetching ${ONION_TAG}"
  git -C "${ONION}" fetch --depth 1 origin "refs/tags/${ONION_TAG}:refs/tags/${ONION_TAG}"
  git -C "${ONION}" checkout -q "${ONION_TAG}"
fi

sed -i -E 's/^add_subdirectory\((util|daemon|bootstrapper|unpacker)\)/# &/' "${LISTS}"
grep -q 'GALAXYMENU_DIR' "${LISTS}" ||
  printf '\nif(GALAXYMENU_DIR)\n\tadd_subdirectory("${GALAXYMENU_DIR}/intree" galaxymenu)\nendif()\n' >> "${LISTS}"

BUILD="${BUILD_DIR:-${HERE}/build}"
"${PS5_PAYLOAD_SDK}/bin/prospero-cmake" -S "${ONION}/source" -B "${BUILD}" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DGALAXYMENU_DIR="${HERE}" -DONIONHEN_PLUGIN_SDK_SOURCE="${SDK}"
cmake --build "${BUILD}" --target galaxymenu
echo "Built ${BUILD}/bin/GLXY00001.elf"
