#!/bin/sh
# Write THIRD-PARTY-NOTICES.txt into OUTDIR (wiiu/build-wiiu.sh runs this): the components in the app besides
# PCSX ReARMed itself (GPLv2, COPYING), each with its license text. Fails if any text is missing.
# usage: wiiu/make-notices.sh OUTDIR
set -e
OUT="${1:?usage: make-notices.sh OUTDIR}"
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
mkdir -p "$OUT"

N="$OUT/THIRD-PARTY-NOTICES.txt"
cat > "$N" <<'EOF'
PCSX ReARMed Upscaled (Wii U) - third-party notices

PCSX ReARMed itself, and the app as a whole, are covered by the GNU General Public
License version 2 (COPYING). The app also contains the following software and font,
each under its own license, reproduced below.

  Lightrec (MIPS recompiler) ........ GNU LGPL 2.1
  GNU lightning (code generator) .... GNU LGPL 3 (with the GNU GPL 3 it refers to)
  libchdr (CHD images) .............. BSD 3-clause
  LZMA SDK (in libchdr) ............. public domain
  zstd (in libchdr) ................. BSD or GPLv2, used under GPLv2 (COPYING)
  dr_flac (in libchdr) .............. public domain or MIT No Attribution
  miniz (in libchdr) ................ unlicense (public domain)
  libretro API and libretro-common .. MIT
  wut (Wii U toolchain) ............. zlib license
  xBR-lv2 shader (Hyllian) .......... MIT
  Reverse antialiasing shader ....... BSD 2-clause
  Roboto font ....................... SIL Open Font License 1.1

The GX2 shaders were compiled with CafeGLSL, a build tool; none of it is in the app.
EOF

add() {   # add NAME FILE
    [ -f "$2" ] || { echo "make-notices: missing license text for $1: $2" >&2; exit 1; }
    printf '\n\n==============================================================================\n%s\n==============================================================================\n\n' "$1" >> "$N"
    cat "$2" >> "$N"
}

add "Lightrec"                  "$ROOT/deps/lightrec/COPYING"
add "GNU lightning (LGPL 3)"    "$ROOT/deps/lightning/COPYING.LESSER"
add "GNU lightning (GPL 3)"     "$ROOT/deps/lightning/COPYING"
add "libchdr"                   "$ROOT/deps/libchdr/LICENSE.txt"
add "LZMA SDK"                  "$ROOT/deps/libchdr/deps/lzma-26.02/LICENSE"
add "dr_flac"                   "$HERE/licenses/dr_flac-license.txt"
add "miniz"                     "$HERE/licenses/miniz-unlicense.txt"
add "libretro-common"           "$HERE/licenses/libretro-MIT.txt"
add "wut"                       "$HERE/licenses/wut-LICENSE.txt"
add "xBR-lv2 shader"            "$HERE/licenses/xBR-MIT.txt"
add "Reverse antialiasing"      "$HERE/licenses/reverse-AA-BSD.txt"
add "Roboto font"               "$ROOT/frontend/wiiu_common/ui/Roboto-OFL.txt"

echo "notices: $N"
