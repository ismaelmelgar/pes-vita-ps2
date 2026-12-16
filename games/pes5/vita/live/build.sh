#!/bin/sh
# Build build/pes5live.vpk: PES5 live match app for PS Vita (TITLE_ID=PESV00103).
# Reuses the shared core's (repository root) runtime/gfx/audio/live sources read-only and compiles with the
# PES5 profile and translated match units. Never bundles game data (user copies
# pes5.iso + live-ram.bin + live-spr.bin + live-vram.bin to ux0:data/pes5vita/).
set -eu
cd "$(dirname "$0")/../.."

PES6_ROOT="$(cd "${PES6_VITA:-../..}" && pwd)"
LIVE_JOBS="${LIVE_JOBS:-2}"
if [ "$LIVE_JOBS" -gt 2 ]; then
  echo "Capping LIVE_JOBS from $LIVE_JOBS to 2" >&2
  LIVE_JOBS=2
fi

# At most two pes6-vita-sdk containers at once on this machine: wait while two run.
while [ "$(docker ps -q --filter ancestor=pes6-vita-sdk | wc -l)" -ge 2 ]; do sleep 20; done

if [ "${LIVE_REUSE:-0}" != "1" ]; then
  python3 tools/live.py --code-only
fi

# LiveArea images: pes6-vita's drawing of a pitch (no game art) in the PES5 colours, byte for byte (tools/livearea.py)
PES6_VITA="$PES6_ROOT" python3 tools/livearea.py build/livearea
GIT_HASH=$(git rev-parse --short HEAD 2>/dev/null || echo unknown)

docker run --rm \
  -e GIT_HASH="$GIT_HASH" \
  -e LIVE_JOBS="$LIVE_JOBS" \
  -v "$PWD:/src" \
  -v "$PES6_ROOT:/core:ro" \
  -w /src \
  pes6-vita-sdk sh -euc '
    VGL_LDFLAGS=""
    if [ -f /core/build/vitagl/libvitaGL.a ]; then
      VGL_LDFLAGS="-L/core/build/vitagl"
    fi
    CC="arm-vita-eabi-gcc -std=gnu11 -mcpu=cortex-a9 -mthumb -mfpu=neon -DEE_HOST -DEE_FAST_FPU -fno-math-errno -ffp-contract=off -frounding-math -fno-strict-aliasing -Wl,-q -Ibuild/live/patched -I/core/runtime -I/core/vita -I/core/vita/live -I/core/vita/gfx -I/core/vita/audio -Ibuild/live/parts -I/opt/samples"
    export CC
    mkdir -p build/live/vita
    for c in build/live/parts/*.c; do
      o="build/live/vita/$(basename "${c%.c}").o"
      [ -f "$o" ] && [ "$o" -nt "$c" ] && [ "$o" -nt "${c%.c}.opt" ] && [ "$o" -nt build/live/patched/ee.h ] && [ "$o" -nt /core/vita/live/split.h ] && [ -z "$(find build/live/parts -name "*.h" -newer "$o" -print -quit)" ] || echo "$c"
    done | xargs -r -P "$LIVE_JOBS" -n1 sh -euc '\''o="build/live/vita/$(basename "${0%.c}").o"; opt=$(cat "${0%.c}.opt"); $CC "$opt" -w -c "$0" -o "$o.tmp"; mv "$o.tmp" "$o"'\''

    arm-vita-eabi-gcc -std=gnu11 -O2 -Wall -mcpu=cortex-a9 -mthumb -mfpu=neon -fno-math-errno -c /core/vita/gfx/lists.c -o build/live/vita/lists.o
    arm-vita-eabi-gcc -std=gnu11 -O2 -Wall -mcpu=cortex-a9 -mthumb -mfpu=neon -fno-math-errno -c /core/vita/audio/sfx.c -o build/live/vita/sfx.o
    arm-vita-eabi-gcc -std=gnu11 -O2 -Wall -mcpu=cortex-a9 -mthumb -mfpu=neon -fno-math-errno -c /core/vita/audio/voz.c -o build/live/vita/voz.o

    OBJS=$(sed "s@^@build/live/vita/@;s@\$@.o@" build/live/parts/link.txt)
    $CC -O2 -DGIT_HASH=\"$GIT_HASH\" -Wall -Wno-unused-function \
      vita/live/main.c vita/live/live.c \
      build/live/patched/disc.c /core/vita/live/copies.c /core/vita/live/transition.c /core/vita/aspect.c \
      build/live/patched/split.c /core/vita/live/lhilos.c \
      build/live/patched/native.c build/live/patched/native_stadium.c build/live/patched/native_tex.c build/live/patched/native_logic.c runtime/native_step.c \
      build/live/vita/lists.o build/live/vita/sfx.o build/live/vita/voz.o \
      $OBJS /opt/samples/debugScreen.c -o build/live/pes5live.elf \
      $VGL_LDFLAGS -lvitaGL -lvitashark -lSceShaccCgExt -lmathneon -ltaihen_stub -lSceShaccCg_stub \
      -lSceGxm_stub -lSceDisplay_stub -lSceAppMgr_stub -lSceCommonDialog_stub -lSceKernelDmacMgr_stub \
      -lSceAudio_stub -lSceCtrl_stub -lSceTouch_stub -lScePower_stub -lSceSysmem_stub -lSceIofilemgr_stub \
      -lstdc++ -lm

    arm-vita-eabi-size build/live/pes5live.elf
    vita-elf-create build/live/pes5live.elf build/live/pes5live.velf
    vita-make-fself build/live/pes5live.velf build/live/pes5live.bin
    vita-mksfoex -s TITLE_ID=PESV00103 -s APP_VER=01.00 -d ATTRIBUTE2=12 "PES5 Vita match test" build/live/pes5live.sfo
    vita-pack-vpk -s build/live/pes5live.sfo -b build/live/pes5live.bin \
      -a build/livearea/icon0.png=sce_sys/icon0.png -a build/livearea/template.xml=sce_sys/livearea/contents/template.xml \
      -a build/livearea/bg.png=sce_sys/livearea/contents/bg.png -a build/livearea/startup.png=sce_sys/livearea/contents/startup.png \
      build/pes5live.vpk
    rm -f build/live/pes5live.*'
ls -l build/pes5live.vpk
