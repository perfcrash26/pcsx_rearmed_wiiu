#!/bin/sh
# Rebuild filters_gsh.c from the present filters (CafeGLSL's offline compiler, github.com/Exzap/CafeGLSL).
#   filters/build.sh <path to glslcompiler>     (run in frontend/wiiu_common)
# Pair order = the shader group index in present_gx2.c's filter table:
#   0 blit, 1 dedither, 2 xbr_lv2, 3 xbr_hi, 4 reverse_aa
set -e
GC=$1
$GC --uniform-mode register -vs blit.vert -ps blit.frag -vs blit.vert -ps filters/dedither.frag \
    -vs blit.vert -ps filters/xbr_lv2.frag -vs blit.vert -ps filters/xbr_hi.frag \
    -vs blit.vert -ps filters/reverse_aa.frag -o filters.gsh
{
  echo '/* filters.gsh as an array: the .frag files in filters/ with blit.vert, compiled by filters/build.sh (CafeGLSL) */'
  echo '#include <stdint.h>'
  echo 'const uint8_t filters_gsh[] __attribute__((aligned(256))) = {'
  od -An -v -tx1 filters.gsh | sed -e 's/ *$//' -e 's/^ *//' -e 's/\([0-9a-f][0-9a-f]\)/0x\1,/g'
  echo '};'
} > filters_gsh.c
rm -f filters.gsh
