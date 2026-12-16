#!/bin/sh
# Build build/pes6gfx.vpk in a container with VitaSDK and vitaGL. No game data included.
# Omit -s in vita-make-fself: a «safe» application cannot read libshacccg.suprx from ur0:.
# VITAGL_FLAGS controls vitaGL options (default USE_SCRATCH_MEMORY=1 DRAW_SPEEDHACK=1 NO_DEBUG=1; "default" uses the container library).
set -eu
cd "$(dirname "$0")/../.."
docker build -q -t pes6-vita-sdk vita >/dev/null
VITAGL_FLAGS="${VITAGL_FLAGS:-NO_SPLASHSCREEN=1 USE_SCRATCH_MEMORY=1 DRAW_SPEEDHACK=1 NO_DEBUG=1}"
docker run --rm -e VITAGL_FLAGS="$VITAGL_FLAGS" -v "$PWD:/src" -w /src pes6-vita-sdk sh -euc '
  VGL_LDFLAGS=""
  if [ "$VITAGL_FLAGS" != "default" ]; then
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
    VGL_LDFLAGS="-Lbuild/vitagl"
  fi
  arm-vita-eabi-gcc -std=gnu11 -O2 -Wall -mcpu=cortex-a9 -mthumb -mfpu=neon -fno-math-errno -Wl,-q -I/opt/samples vita/gfx/main.c vita/gfx/lists.c vita/aspect.c /opt/samples/debugScreen.c -o build/pes6gfx.elf \
    $VGL_LDFLAGS -lvitaGL -lvitashark -lSceShaccCgExt -lmathneon -ltaihen_stub -lSceShaccCg_stub -lSceGxm_stub -lSceDisplay_stub -lSceAppMgr_stub \
    -lSceCommonDialog_stub -lSceKernelDmacMgr_stub -lSceCtrl_stub -lScePower_stub -lSceSysmem_stub -lstdc++ -lm
  vita-elf-create build/pes6gfx.elf build/pes6gfx.velf
  vita-make-fself build/pes6gfx.velf build/pes6gfx.bin
  vita-mksfoex -s TITLE_ID=PESV00002 "pes6-vita gfx" build/pes6gfx.sfo
  vita-pack-vpk -s build/pes6gfx.sfo -b build/pes6gfx.bin build/pes6gfx.vpk'
ls -l build/pes6gfx.vpk
