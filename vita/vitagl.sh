#!/bin/sh
# Build build/vitagl/libvitaGL.a with VITAGL_FLAGS, inside the pes6-vita-sdk container, from the repository root.
# Shared by vita/live/build.sh and build_vpk.sh; vita/boot/build.sh links it when present. Downloads vitaGL once (pinned commit).
set -eu
mkdir -p build/vitagl
if [ ! -f build/vitagl/src/Makefile ]; then
  mkdir -p build/vitagl/src
  curl -fsSL https://github.com/Rinnegatamante/vitaGL/archive/a226645aa83088ec6824b3e2c695c9bdf5b51217.tar.gz | tar xz -C build/vitagl/src --strip-components=1
fi
if [ ! -f build/vitagl/libvitaGL.a ] || [ "$(cat build/vitagl/flags.txt 2>/dev/null || true)" != "$VITAGL_FLAGS" ]; then
  make -C build/vitagl/src clean >/dev/null
  # shellcheck disable=SC2086
  make -C build/vitagl/src -j4 $VITAGL_FLAGS libvitaGL.a >/dev/null
  cp build/vitagl/src/libvitaGL.a build/vitagl/libvitaGL.a
  printf "%s" "$VITAGL_FLAGS" > build/vitagl/flags.txt
fi
