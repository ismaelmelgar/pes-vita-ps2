#!/bin/sh
# Build build/pes6audio.vpk (only eboot.bin and param.sfo; no game data).
# Omit -s in vita-make-fself to read ux0:data.
set -eu
cd "$(dirname "$0")/../.."
docker build -q -t pes6-vita-sdk vita >/dev/null
docker run --rm -v "$PWD:/src" -w /src pes6-vita-sdk sh -euc '
  arm-vita-eabi-gcc -std=gnu11 -O2 -Wall -mcpu=cortex-a9 -mfpu=neon -Wl,-q -I/opt/samples vita/audio/main.c vita/audio/adx.c /opt/samples/debugScreen.c -o build/pes6audio.elf \
    -lSceAudio_stub -lSceCtrl_stub -lSceDisplay_stub -lSceSysmem_stub -lm
  vita-elf-create build/pes6audio.elf build/pes6audio.velf
  vita-make-fself build/pes6audio.velf build/pes6audio.bin
  vita-mksfoex -s TITLE_ID=PESV00004 "pes6-vita audio" build/pes6audio.sfo
  vita-pack-vpk -s build/pes6audio.sfo -b build/pes6audio.bin build/pes6audio.vpk'
ls -l build/pes6audio.vpk
