#!/bin/sh
# Private VPK, without ISO, textures, saves or other game data.
set -eu
cd "$(dirname "$0")/../.."
if [ "${BOOT_REUSE:-0}" = 1 ]; then
  python3 tools/boot.py --code-only --reuse
else
  python3 tools/boot.py --code-only
fi
python3 tools/livearea.py build/livearea
GIT_HASH=$(git rev-parse --short HEAD 2>/dev/null || echo unknown)
# Docker answers the inspect slowly while other builds run: retry before rebuilding (rebuilding downloads the SDK).
for _ in 1 2 3 4 5; do docker image inspect pes6-vita-sdk >/dev/null 2>&1 && break; sleep 5; done
docker image inspect pes6-vita-sdk >/dev/null 2>&1 || docker build -q -t pes6-vita-sdk vita >/dev/null
docker run --rm -e GIT_HASH="$GIT_HASH" -e BOOT_JOBS="${BOOT_JOBS:-5}" -v "$PWD:/src" -w /src pes6-vita-sdk sh -euc '
  mkdir -p build/boot/vita
  CC="arm-vita-eabi-gcc -std=gnu11 -mcpu=cortex-a9 -mthumb -mfpu=neon -DEE_HOST -DEE_FAST_FPU -DBOOT_GFX -DEE_CLOCK_REG -ffixed-r10 -fno-math-errno -ffp-contract=off -frounding-math -fno-strict-aliasing -Iruntime -Ivita/boot -Ivita/live -Ibuild/boot/src -I/opt/samples"
  export CC
  # EE_CLOCK_REG: the virtual clock in r10 (runtime/kernel.h), so everything that can run EE code is compiled with -ffixed-r10.
  # -O2 or -Os per unit, according to NOMBRE.opt (tools/boot.py: -O2 for units with hot match functions).
  for c in build/boot/src/*.c; do
    o=build/boot/vita/$(basename "${c%.c}").o
    [ -f "$o.opt" ] && [ "$(cat "$o.opt")" = "$(cat "${c%.c}.opt")" ] || { echo "$c"; continue; }
    [ -f "$o" ] && [ "$o" -nt "$c" ] && [ "$o" -nt runtime/ee.h ] && [ "$o" -nt runtime/boot.h ] && [ "$o" -nt runtime/kernel.h ] && [ "$o" -nt vita/live/native.h ] && [ "$o" -nt vita/live/split.h ] && [ "$o" -nt vita/boot/boot_split.h ] && [ -z "$(find build/boot/src -name "*.h" -newer "$o" -print -quit)" ] || echo "$c"
  done | xargs -r -P "$BOOT_JOBS" -n1 sh -euc '\''o="build/boot/vita/$(basename "${0%.c}").o"; opt=$(cat "${0%.c}.opt"); $CC "$opt" -w -include runtime/boot.h -include vita/live/native.h -c "$0" -o "$o.tmp"; mv "$o.tmp" "$o"; printf "%s" "$opt" > "$o.opt"'\''
  # Explicit list from current sources (exclude removed module objects), hot units first (link.txt, tools/boot.py).
  OBJS=$(sed "s@^@build/boot/vita/@;s@\$@.o@" build/boot/src/link.txt)
  # vitaGL with vita/live/build.sh fast options if already built; otherwise use the container library.
  VGL_LDFLAGS=""
  [ -f build/vitagl/libvitaGL.a ] && VGL_LDFLAGS="-Lbuild/vitagl"
  link() {
  $CC -O2 -DGIT_HASH=\"$GIT_HASH\" -Wall -Wno-unused-function -Wl,-q "$@" vita/boot/main.c vita/boot/draw.c vita/boot/sound.c vita/audio/sfx.c vita/audio/voz.c vita/audio/adxt.c runtime/kernel.c runtime/os.c runtime/card.c runtime/boot.c vita/gfx/lists.c vita/live/copies.c vita/live/native.c vita/live/native_tex.c vita/live/native_stadium.c vita/live/native_logic.c vita/live/native_load.c runtime/native_inline_check.c runtime/ee_inflate.c vita/live/transition.c vita/live/detail.c vita/aspect.c vita/live/split.c vita/boot/boot_split.c $OBJS /opt/samples/debugScreen.c -o build/boot/pes6boot.elf \
    $VGL_LDFLAGS -lvitaGL -lvitashark -lSceShaccCgExt -lmathneon -ltaihen_stub -lSceShaccCg_stub -lSceGxm_stub -lSceDisplay_stub -lSceAppMgr_stub \
    -lSceCommonDialog_stub -lSceKernelDmacMgr_stub -lSceAudio_stub -lSceCtrl_stub -lSceTouch_stub -lScePower_stub -lSceSysmem_stub -lSceIofilemgr_stub -lSceKernelThreadMgr_stub -lSceFiber_stub -lSceSysmodule_stub -lstdc++ -lm
  }
  link
  # vita-elf-create needs a few free KB after code; data may follow immediately depending on size. Move it farther if needed.
  set -- $(arm-vita-eabi-readelf -lW build/boot/pes6boot.elf | awk "/LOAD/ {print \$3, \$5}")
  if [ $(($3 - $1 - $2)) -lt 8192 ]; then link -Wl,--section-start=.init_array=$(printf "0x%x" $((($1 + $2 + 8192 + 4095) / 4096 * 4096))); fi
  arm-vita-eabi-size build/boot/pes6boot.elf
  vita-elf-create build/boot/pes6boot.elf build/boot/pes6boot.velf
  vita-make-fself build/boot/pes6boot.velf build/boot/pes6boot.bin
  vita-mksfoex -s TITLE_ID=PESV00005 -s APP_VER=01.00 -d ATTRIBUTE2=12 "Pro Evolution Soccer 6" build/boot/pes6boot.sfo
  vita-pack-vpk -s build/boot/pes6boot.sfo -b build/boot/pes6boot.bin \
    -a build/livearea/icon0.png=sce_sys/icon0.png -a build/livearea/template.xml=sce_sys/livearea/contents/template.xml \
    -a build/livearea/bg.png=sce_sys/livearea/contents/bg.png -a build/livearea/startup.png=sce_sys/livearea/contents/startup.png \
    build/pes6boot.vpk
'
ls -l build/pes6boot.vpk
