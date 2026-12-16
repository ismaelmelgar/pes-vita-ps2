#!/bin/sh
# Build build/pes6live.vpk: live match (vita/live/main.c). No game data included: tools/live.py exports it.
# As in vita/gfx/build.sh, omit -s in vita-make-fself to read libshacccg.suprx from ur0:.
# VITAGL_FLAGS controls vitaGL options (default USE_SCRATCH_MEMORY=1 DRAW_SPEEDHACK=1 NO_DEBUG=1; "default" uses the container library).
set -eu
cd "$(dirname "$0")/../.."
python3 tools/live.py --code-only --translation "${LIVE_TRANSLATION:-compact}"
python3 tools/livearea.py build/livearea
GIT_HASH=$(git rev-parse --short HEAD 2>/dev/null || echo unknown)
# Docker answers the inspect slowly while other builds run: retry before rebuilding (rebuilding downloads the SDK).
for _ in 1 2 3 4 5; do docker image inspect pes6-vita-sdk >/dev/null 2>&1 && break; sleep 5; done
docker image inspect pes6-vita-sdk >/dev/null 2>&1 || docker build -q -t pes6-vita-sdk vita >/dev/null
VITAGL_FLAGS="${VITAGL_FLAGS:-NO_SPLASHSCREEN=1 USE_SCRATCH_MEMORY=1 DRAW_SPEEDHACK=1 NO_DEBUG=1}"
docker run --rm -e GIT_HASH="$GIT_HASH" -e LIVE_JOBS="${LIVE_JOBS:-5}" -e VITAGL_FLAGS="$VITAGL_FLAGS" -v "$PWD:/src" -w /src pes6-vita-sdk sh -euc '
  VGL_LDFLAGS=""
  if [ "$VITAGL_FLAGS" != "default" ]; then sh vita/vitagl.sh; VGL_LDFLAGS="-Lbuild/vitagl"; fi
  CC="arm-vita-eabi-gcc -std=gnu11 -mcpu=cortex-a9 -mthumb -mfpu=neon -DEE_HOST -DEE_FAST_FPU -fno-math-errno -ffp-contract=off -frounding-math -fno-strict-aliasing -Wl,-q -Iruntime -Ivita/live -Ibuild/live/parts -I/opt/samples"
  export CC
  mkdir -p build/live/vita
  # Recompile only changed parts.
  for c in build/live/parts/*.c; do o=build/live/vita/$(basename "${c%.c}").o; [ -f "$o" ] && [ "$o" -nt "$c" ] && [ "$o" -nt "${c%.c}.opt" ] && [ "$o" -nt runtime/ee.h ] && [ "$o" -nt vita/live/profile.h ] && [ "$o" -nt vita/live/native.h ] && [ "$o" -nt vita/live/split.h ] && [ -z "$(find build/live/parts -name "*.h" -newer "$o" -print -quit)" ] || echo "$c"; done |
    xargs -r -P "$LIVE_JOBS" -n1 sh -euc '\''o="build/live/vita/$(basename "${0%.c}").o"; opt=$(cat "${0%.c}.opt"); $CC "$opt" -w -c "$0" -o "$o.tmp"; mv "$o.tmp" "$o"'\''
  arm-vita-eabi-gcc -std=gnu11 -O2 -Wall -mcpu=cortex-a9 -mthumb -mfpu=neon -fno-math-errno -c vita/gfx/lists.c -o build/live/vita/lists.o
  arm-vita-eabi-gcc -std=gnu11 -O2 -Wall -mcpu=cortex-a9 -mthumb -mfpu=neon -fno-math-errno -c vita/audio/sfx.c -o build/live/vita/sfx.o
  arm-vita-eabi-gcc -std=gnu11 -O2 -Wall -mcpu=cortex-a9 -mthumb -mfpu=neon -fno-math-errno -c vita/audio/voz.c -o build/live/vita/voz.o
  OBJS=$(sed "s@^@build/live/vita/@;s@\$@.o@" build/live/parts/link.txt)
  $CC -O2 -DGIT_HASH=\"$GIT_HASH\" -Wall -Wno-unused-function vita/live/main.c vita/live/live.c vita/live/profile.c vita/live/disc.c vita/live/copies.c vita/live/native.c vita/live/native_tex.c vita/live/native_stadium.c vita/live/native_logic.c vita/live/native_load.c runtime/native_inline_check.c runtime/ee_inflate.c vita/live/transition.c vita/live/detail.c vita/aspect.c vita/live/split.c vita/live/lhilos.c vita/audio/adxt.c build/live/vita/lists.o build/live/vita/sfx.o build/live/vita/voz.o $OBJS /opt/samples/debugScreen.c -o build/live/pes6live.elf \
    $VGL_LDFLAGS -lvitaGL -lvitashark -lSceShaccCgExt -lmathneon -ltaihen_stub -lSceShaccCg_stub -lSceGxm_stub -lSceDisplay_stub -lSceAppMgr_stub \
    -lSceCommonDialog_stub -lSceKernelDmacMgr_stub -lSceAudio_stub -lSceCtrl_stub -lSceTouch_stub -lScePower_stub -lSceSysmem_stub -lSceIofilemgr_stub -lstdc++ -lm
  arm-vita-eabi-size build/live/pes6live.elf
  vita-elf-create build/live/pes6live.elf build/live/pes6live.velf
  vita-make-fself build/live/pes6live.velf build/live/pes6live.bin
  vita-mksfoex -s TITLE_ID=PESV00003 -s APP_VER=01.00 -d ATTRIBUTE2=12 "PES6 Vita match test" build/live/pes6live.sfo
  vita-pack-vpk -s build/live/pes6live.sfo -b build/live/pes6live.bin \
    -a build/livearea/icon0.png=sce_sys/icon0.png -a build/livearea/template.xml=sce_sys/livearea/contents/template.xml \
    -a build/livearea/bg.png=sce_sys/livearea/contents/bg.png -a build/livearea/startup.png=sce_sys/livearea/contents/startup.png \
    build/pes6live.vpk
  rm build/live/pes6live.*'
ls -l build/pes6live.vpk
