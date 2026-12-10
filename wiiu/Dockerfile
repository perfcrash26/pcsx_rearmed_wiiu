# Build environment for PCSX ReARMed Upscaled (Wii U).
#
# devkitPro's devkitPPC image already ships the Wii U toolchain (devkitPPC, wut, wut-tools with wuhbtool); the build
# needs nothing else.
#
# From the repo root:
#   docker build -t pcsx-wiiu wiiu
#   docker run --rm -v "$PWD":/src pcsx-wiiu wiiu/build-wiiu.sh
# devkitPPC image of 2026-11-02, the toolchain r26-Exp1 and r26-Exp2 are built with (the disc reader depends on wut's
# internal struct layouts, so a newer wut needs a check before it is used)
FROM devkitpro/devkitppc@sha256:04bab308c032848c1ca5a09c02b4aaa4d505efd7996aab05b9a4eb15231b2868

WORKDIR /src
