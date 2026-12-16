#!/bin/sh
# Build private build/pes5boot.vpk (TITLE_ID PESV00105, name "Pro Evolution Soccer 5", data in ux0:data/pes5vita/).
# Reuses the shared core at the repository root (PES6) read-only inside the pes6-vita-sdk Docker image; never embeds game data.
# Environment variables:
#   BOOT_JOBS=2                  Max parallel arm-vita-eabi-gcc jobs (capped at 2).
#   BOOT_REUSE=1                 Reuse build/boot/gen/ without re-translating.
#   BOOT_MODULES=...             Optional overlay set override (default: profile default_boot_modules).
#   PES6_VITA=../..              Path to the read-only shared core (default: the repository root).
#   ISO_PATH=...                 ISO used to extract SLES_535.44 and OVER.AFS on first build.
set -eu
cd "$(dirname "$0")/../.."

CORE="$(cd "${PES6_VITA:-../..}" && pwd)"
JOBS="${BOOT_JOBS:-2}"
if [ "$JOBS" -gt 2 ]; then JOBS=2; fi
ISO="${ISO_PATH:-$CORE/ps2-rom/PES 5 (Europe) (En,Fr,De,Es).iso}"

# At most two pes6-vita-sdk containers at once on this machine: wait while two run.
while [ "$(docker ps -q --filter ancestor=pes6-vita-sdk | wc -l)" -ge 2 ]; do sleep 20; done
docker image inspect pes6-vita-sdk >/dev/null 2>&1 || {
  echo "error: Docker image pes6-vita-sdk not found" >&2
  exit 1
}

if [ "${BOOT_REUSE:-0}" = 1 ]; then
  python3 tools/boot.py --core "$CORE" ${BOOT_MODULES:+--modules "$BOOT_MODULES"} --code-only --reuse
else
  python3 tools/boot.py --core "$CORE" --iso "$ISO" ${BOOT_MODULES:+--modules "$BOOT_MODULES"} --code-only
fi

# LiveArea images: pes6-vita's drawing of a pitch (no game art) in the PES5 colours, byte for byte (tools/livearea.py)
PES6_VITA="$CORE" python3 tools/livearea.py build/livearea
GIT_HASH=$(git rev-parse --short HEAD 2>/dev/null || echo unknown)

docker run --rm \
  -e GIT_HASH="$GIT_HASH" \
  -e BOOT_JOBS="$JOBS" \
  -v "$PWD:/src" \
  -v "$CORE:/core:ro" \
  -w /src \
  pes6-vita-sdk sh -euc '
    mkdir -p build/boot/vita
    CC="arm-vita-eabi-gcc -std=gnu11 -mcpu=cortex-a9 -mthumb -mfpu=neon -DEE_HOST -DEE_FAST_FPU -DBOOT_GFX -DEE_CLOCK_REG -ffixed-r10 -fno-math-errno -ffp-contract=off -frounding-math -fno-strict-aliasing -Ibuild/boot/patched -Ibuild/boot -I/core/runtime -I/core/vita/boot -I/core/vita/live -I/core/vita/gfx -I/core/vita/audio -I/core/vita -Ibuild/boot/src -I/opt/samples"
    export CC

    for c in build/boot/src/*.c; do
      o=build/boot/vita/$(basename "${c%.c}").o
      [ -f "$o.opt" ] && [ "$(cat "$o.opt")" = "$(cat "${c%.c}.opt")" ] || { echo "$c"; continue; }
      [ -f "$o" ] && [ "$o" -nt "$c" ] && [ "$o" -nt /core/runtime/ee.h ] && [ "$o" -nt /core/runtime/boot.h ] && [ "$o" -nt /core/runtime/kernel.h ] && [ "$o" -nt /core/vita/live/split.h ] && [ "$o" -nt /core/vita/boot/boot_split.h ] && [ "$o" -nt /core/vita/live/native.h ] && [ -z "$(find build/boot/src -name "*.h" -newer "$o" -print -quit)" ] || echo "$c"
    done | xargs -r -P "$BOOT_JOBS" -n1 sh -euc '\''o="build/boot/vita/$(basename "${0%.c}").o"; opt=$(cat "${0%.c}.opt"); $CC "$opt" -w -include /core/runtime/boot.h -include /core/vita/live/native.h -c "$0" -o "$o.tmp"; mv "$o.tmp" "$o"; printf "%s" "$opt" > "$o.opt"'\''

    # The hot units first (link.txt, tools/boot.py compilation_plan), as pes6-vita.
    OBJS=$(sed "s@^@build/boot/vita/@;s@\$@.o@" build/boot/src/link.txt)

    VGL_LDFLAGS=""
    [ -f /core/build/vitagl/libvitaGL.a ] && VGL_LDFLAGS="-L/core/build/vitagl"

    link() {
      $CC -O2 -DGIT_HASH=\"$GIT_HASH\" -Wall -Wno-unused-function -Wl,-q "$@" \
        vita/boot/main.c \
        build/boot/patched/draw.c /core/vita/boot/sound.c \
        /core/vita/audio/sfx.c /core/vita/audio/voz.c build/boot/patched/adxt.c \
        build/boot/patched/kernel.c /core/runtime/os.c /core/runtime/card.c runtime/boot.c \
        build/boot/patched/lists.c /core/vita/aspect.c build/boot/patched/copies.c build/boot/patched/detail.c /core/vita/live/transition.c build/boot/patched/split.c build/boot/patched/boot_split.c \
        build/boot/patched/native.c build/boot/patched/native_tex.c build/boot/patched/native_stadium.c build/boot/patched/native_logic.c runtime/native_pes5.c runtime/native_step.c /core/runtime/ee_inflate.c \
        $OBJS /opt/samples/debugScreen.c \
        -o build/boot/pes5boot.elf \
        $VGL_LDFLAGS -lvitaGL -lvitashark -lSceShaccCgExt -lmathneon -ltaihen_stub -lSceShaccCg_stub \
        -lSceGxm_stub -lSceDisplay_stub -lSceAppMgr_stub -lSceCommonDialog_stub -lSceKernelDmacMgr_stub \
        -lSceAudio_stub -lSceCtrl_stub -lSceTouch_stub -lScePower_stub -lSceSysmem_stub \
        -lSceIofilemgr_stub -lSceKernelThreadMgr_stub -lSceFiber_stub -lSceSysmodule_stub -lstdc++ -lm
    }
    link
    set -- $(arm-vita-eabi-readelf -lW build/boot/pes5boot.elf | awk "/LOAD/ {print \$3, \$5}")
    if [ $(($3 - $1 - $2)) -lt 8192 ]; then
      link -Wl,--section-start=.init_array=$(printf "0x%x" $((($1 + $2 + 8192 + 4095) / 4096 * 4096)))
    fi
    arm-vita-eabi-size build/boot/pes5boot.elf
    vita-elf-create build/boot/pes5boot.elf build/boot/pes5boot.velf
    vita-make-fself build/boot/pes5boot.velf build/boot/pes5boot.bin
    vita-mksfoex -s TITLE_ID=PESV00105 -s APP_VER=01.00 -d ATTRIBUTE2=12 "Pro Evolution Soccer 5" build/boot/pes5boot.sfo
    vita-pack-vpk -s build/boot/pes5boot.sfo -b build/boot/pes5boot.bin \
      -a build/livearea/icon0.png=sce_sys/icon0.png -a build/livearea/template.xml=sce_sys/livearea/contents/template.xml \
      -a build/livearea/bg.png=sce_sys/livearea/contents/bg.png -a build/livearea/startup.png=sce_sys/livearea/contents/startup.png \
      build/pes5boot.vpk
  '
ls -l build/pes5boot.vpk
