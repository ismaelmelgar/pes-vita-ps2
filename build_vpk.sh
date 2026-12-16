#!/bin/sh
# Build the VPK from your own PES6 or PES5 disc, in one command (macOS and Linux; Windows through WSL).
# usage: ./build_vpk.sh [--with-live] [--clean] path/to/game.iso
# Steps: check prerequisites, recognise and verify the ISO (PES6 PAL SLES-54362 or PES5 PAL SLES-53544, original discs) and
# extract what the translator reads, translate the game code, compile it in Docker and leave out/pes6boot.vpk or
# out/pes5boot.vpk (PES5 builds under games/pes5/). Running it again reuses finished work. Nothing leaves your computer;
# the network is used only to build the SDK image and download vitaGL the first time.
set -eu
CALLER=$PWD
cd "$(dirname "$0")"

usage() {
  echo "usage: ./build_vpk.sh [--with-live] [--clean] path/to/game.iso   (PES6 or PES5 PAL, original disc)"
  echo "  --with-live  PES6 only: also build out/pes6live.vpk (a developer test app; not needed to play)"
  echo "  --clean      delete previous build files and start from scratch"
}
die() { printf '\nerror: %s\n' "$*" >&2; exit 1; }
step() { printf '\n== %s\n' "$*"; }

ISO="" LIVE=0 CLEAN=0
for a in "$@"; do
  case "$a" in
    --with-live) LIVE=1 ;;
    --clean) CLEAN=1 ;;
    -h|--help) usage; exit 0 ;;
    -*) usage >&2; die "unknown option $a" ;;
    *) [ -z "$ISO" ] || die "give only one ISO"; ISO=$a ;;
  esac
done
[ -n "$ISO" ] || { usage >&2; exit 2; }
case $ISO in
  /*) ;;
  *) ISO="$CALLER/$ISO" ;;
esac
[ -f "$ISO" ] || die "ISO not found: $ISO"
START=$(date +%s)

step "Checking prerequisites"
command -v python3 >/dev/null 2>&1 || die "Python 3 is not installed. Install Python 3.9 or newer (macOS: https://www.python.org or 'brew install python')."
python3 -c 'import sys; sys.exit(sys.version_info < (3, 9))' || die "Python 3.9 or newer is needed; found $(python3 --version 2>&1)."
command -v docker >/dev/null 2>&1 || die "Docker is not installed. Install Docker Desktop (macOS, Windows) or Docker Engine (Linux)."
docker info >/dev/null 2>&1 || die "Docker is installed but not running (or this user cannot use it). Start Docker Desktop, or on Linux run 'sudo systemctl start docker' and add yourself to the docker group."
# Measured from a clean clone on macOS: ~0.5 GB SDK image and ~0.6 GB of build files; the margin covers compiler temporaries.
NEED_GB=4
[ "$LIVE" = 1 ] && NEED_GB=6
FREE_GB=$(df -Pk . | awk 'NR == 2 {print int($4 / 1048576)}')
[ "$FREE_GB" -ge "$NEED_GB" ] || die "not enough free disk space here: ${FREE_GB} GB free, about ${NEED_GB} GB needed."
echo "python3 $(python3 -c 'import platform; print(platform.python_version())'), Docker running, ${FREE_GB} GB free"

step "Recognising and verifying the ISO"
GAME=$(python3 tools/disc_extract.py --identify "$ISO") || die "this ISO cannot be used (see the message above)."
case $GAME in
  pes6) NAME="Pro Evolution Soccer 6" ;;
  pes5) NAME="Pro Evolution Soccer 5"
    [ "$LIVE" = 0 ] || die "--with-live is for PES6 only; PES5's live test app is built by hand (games/pes5/docs/BOOT.md)." ;;
  *) die "unexpected game '$GAME'" ;;
esac
echo "$NAME"

if [ "$CLEAN" = 1 ]; then
  step "Cleaning previous build files"
  rm -rf build/boot build/live build/vitagl build/pes6boot.vpk build/pes6live.vpk out disc/SLES_543.62 disc/OVER.AFS \
    games/pes5/build/boot games/pes5/build/livearea games/pes5/build/pes5boot.vpk
fi

if [ "$GAME" = pes6 ]; then python3 tools/disc_extract.py "$ISO" disc
else python3 tools/disc_extract.py "$ISO" games/pes5/build/boot/disc; fi

step "Preparing the Vita SDK image (first time only: downloads ~500 MB, about 5-10 minutes)"
# Docker answers the inspect slowly while other builds run: retry before building the image.
for _ in 1 2 3 4 5 6 7 8 9 10; do docker image inspect pes6-vita-sdk >/dev/null 2>&1 && break; sleep 10; done
if docker image inspect pes6-vita-sdk >/dev/null 2>&1; then echo "pes6-vita-sdk image present"; else docker build -t pes6-vita-sdk vita; fi

echo "Compiler warnings and \"make: git: No such file\" messages below are normal."
step "Building vitaGL with the tuned options (first time only)"
VITAGL_FLAGS="NO_SPLASHSCREEN=1 USE_SCRATCH_MEMORY=1 DRAW_SPEEDHACK=1 NO_DEBUG=1"
docker run --rm -e VITAGL_FLAGS="$VITAGL_FLAGS" -v "$PWD:/src" -w /src pes6-vita-sdk sh vita/vitagl.sh

# At most 4 compilers at once: the largest units need over 1 GB each and Docker Desktop has little memory by default.
JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
[ "$JOBS" -le 4 ] || JOBS=4
step "Translating and compiling the game (about 20 minutes the first time, a few minutes after that)"
mkdir -p out
if [ "$GAME" = pes6 ]; then
  BOOT_JOBS=$JOBS vita/boot/build.sh
  cp build/pes6boot.vpk out/pes6boot.vpk
else
  ISO_PATH="$ISO" BOOT_JOBS=$JOBS games/pes5/vita/boot/build.sh
  cp games/pes5/build/pes5boot.vpk out/pes5boot.vpk
fi
if [ "$LIVE" = 1 ]; then
  step "Building the live test app"
  LIVE_JOBS=$JOBS VITAGL_FLAGS="$VITAGL_FLAGS" vita/live/build.sh
  cp build/pes6live.vpk out/pes6live.vpk
fi

step "Checking that the VPK holds no disc data"
if [ "$LIVE" = 1 ]; then python3 tools/release_check.py out/pes6boot.vpk out/pes6live.vpk --no-repo
else python3 tools/release_check.py "out/${GAME}boot.vpk" --no-repo; fi

MIN=$((($(date +%s) - START + 59) / 60))
cat <<EOF

Done in about $MIN min. Your VPK is out/${GAME}boot.vpk$([ "$LIVE" = 1 ] && echo " (and out/pes6live.vpk)").
It contains code translated from your disc: keep it for your own console, do not share it.

On the Vita (VitaShell, SELECT for FTP or USB):
  1. Copy out/${GAME}boot.vpk to ux0: and install it.
  2. Copy your ISO as ux0:data/${GAME}vita/${GAME}.iso (exactly that name).
  3. Make sure ur0:data/libshacccg.suprx exists (extracted from your own console).
Then start "$NAME". See $([ "$GAME" = pes6 ] && echo docs/INSTALL.md || echo games/pes5/docs/INSTALL_VITA.md) for options and troubleshooting.
EOF
