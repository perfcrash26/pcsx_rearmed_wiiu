#!/bin/sh
# Build PCSX ReARMed Upscaled (Wii U). From the repo root, inside the Docker image from wiiu/Dockerfile:
#   docker build -t pcsx-wiiu wiiu
#   docker run --rm -v "$PWD":/src pcsx-wiiu wiiu/build-wiiu.sh            (the "Exp#" build)
#   docker run --rm -e DIAG=1 -v "$PWD":/src pcsx-wiiu wiiu/build-wiiu.sh   (the "Exp# diag" build)
# DIAG=1 builds with WIIU_DIAG=1: UDP log, test keys, profiler and the bench's hooks, and " diag" in the app's
# name; the plain build has no instrumentation or logging beyond the system log.
# Output: frontend/wiiu_player/pcsx_player.wuhb, plus wiiu/dist/ = the files to publish
# (pcsx_player.wuhb + COPYING + THIRD-PARTY-NOTICES.txt + SHA256SUMS).
set -e
cd "$(dirname "$0")/.."
DIAG=${DIAG:-0}
VERSION=${VERSION:-r26-Exp2}
BUILD_ID=$(git rev-parse --short HEAD 2>/dev/null || echo unknown)
NAME="PCSX ReARMed Upscaled"
SHORT="PCSX Upscaled"
if [ "$DIAG" = 1 ]; then NAME="$NAME diag"; SHORT="$SHORT diag"; fi

# one object dir per flag: make doesn't see a flag change, so a plain build in a tree that held a diag build would
# otherwise link the diag objects
OBJDIR=obj/libretro-wiiu; [ "$DIAG" = 1 ] && OBJDIR=obj/libretro-wiiu-diag
echo ">> building the emulator core (WIIU_DIAG=$DIAG, objects in $OBJDIR)"
make -f Makefile.libretro platform=wiiu WIIU_DIAG="$DIAG" OBJDIR="$OBJDIR" -j"$(nproc)"

echo ">> building pcsx_player.wuhb ($NAME $VERSION)"
make -C frontend/wiiu_player player CORE_A=../../pcsx_rearmed_libretro_wiiu.a WIIU_DIAG="$DIAG" VERSION="$VERSION" \
	BUILD_ID="$BUILD_ID"
( cd frontend/wiiu_player && wuhbtool pcsx_player.rpx pcsx_player.wuhb --name="$NAME" --short-name="$SHORT" \
	--icon=icon.png )

echo ">> assembling wiiu/dist/"
rm -rf wiiu/dist && mkdir wiiu/dist
cp frontend/wiiu_player/pcsx_player.wuhb COPYING wiiu/dist/
wiiu/make-notices.sh wiiu/dist
( cd wiiu/dist && sha256sum pcsx_player.wuhb COPYING THIRD-PARTY-NOTICES.txt > SHA256SUMS )

echo "built: frontend/wiiu_player/pcsx_player.wuhb"
cat wiiu/dist/SHA256SUMS
