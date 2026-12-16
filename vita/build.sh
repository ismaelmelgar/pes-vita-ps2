#!/bin/sh
# Build the complete frame; export data separately with tools/export_frame.py.
set -eu
cd "$(dirname "$0")/.."
start=$(date +%s)
python3 tools/export_frame.py --code-only
docker build -q -t pes6-vita-sdk vita >/dev/null
docker run --rm -e FRAME_JOBS="${FRAME_JOBS:-4}" -v "$PWD:/src" -w /src pes6-vita-sdk sh -euc '
  BASE="arm-vita-eabi-gcc -std=gnu11 -mcpu=cortex-a9 -mthumb -DEE_HOST -DEE_FAST_FPU -fno-math-errno -ffp-contract=off -frounding-math -fno-strict-aliasing -Wl,-q -Iruntime -I/opt/samples"
  export BASE
  # Hot match units (dispatch and 0..10, 1375 functions) at -O2; the rest at -Os.
  find build/vita-frame -name "*.c" | xargs -P "$FRAME_JOBS" -n1 sh -euc '\''
    base=$(basename "$0" .c)
    case "$base" in
      dispatch|[0-9]|10) opt="-O2" ;;
      *) opt="-Os" ;;
    esac
    $BASE $opt -w -c "$0" -o "${0%.c}.o"
  '\''
  # Link in numeric order to preserve frequency order in .text.hot.
  OBJS="build/vita-frame/dispatch.o $(find build/vita-frame -name "[0-9]*.o" | sort -V)"
  $BASE -O2 -DBUILD_ID=\"'"$(git describe --always --dirty)"'\" vita/main.c $OBJS /opt/samples/debugScreen.c -o build/pes6vita.elf \
    -lSceDisplay_stub -lSceCtrl_stub -lScePower_stub -lSceSysmem_stub -lm
  arm-vita-eabi-size build/pes6vita.elf
  vita-elf-create build/pes6vita.elf build/pes6vita.velf
  vita-make-fself -s build/pes6vita.velf build/eboot.bin
  vita-mksfoex -s TITLE_ID=PESV00001 -d ATTRIBUTE2=12 "pes6-vita" build/param.sfo
  vita-pack-vpk -s build/param.sfo -b build/eboot.bin build/pes6vita.vpk'
ls -l build/pes6vita.vpk
echo "Build: $(($(date +%s) - start)) seconds"
