#version 330
/*
   Reverse Antialiasing, single pass. Ported to plain GLSL for the Wii U present (point sampled source, neighbour
   fetches kept inside the picture) from libretro slang-shaders anti-aliasing/shaders/reverse-aa.slang.
   Adapted from the C source (see Copyright below) to shader cg language by Hyllian/Jararaca - sergiogdb@gmail.com

   Copyright (c) 2012, Christoph Feck <christoph@maxiom.de>
   All Rights reserved.

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are met:

     * Redistributions of source code must retain the above copyright notice,
       this list of conditions and the following disclaimer.

     * Redistributions in binary form must reproduce the above copyright
       notice, this list of conditions and the following disclaimer in the
       documentation and/or other materials provided with the distribution.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
   ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
   LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.
*/
in vec2 v_uv;
out vec4 color;
uniform sampler2D tex0;		// point sampled
uniform vec4 u_rect;		// texel-centre UVs of the picture: min xy, max zw
const vec2 TS = vec2(1024.0, 512.0);
const float SHARPNESS = 2.0;

vec3 P(vec2 coord, float x, float y)
{
    return texture(tex0, clamp(coord + vec2(x, y) / TS, u_rect.xy, u_rect.zw)).rgb;
}

vec3 res2x(vec3 pre2, vec3 pre1, vec3 px, vec3 pos1, vec3 pos2)
{
    vec3 df0 = pre1 - pre2, df1 = px - pre1, df2 = pos1 - px, df3 = pos2 - pos1;
    vec3 m = 0.5 - abs(px - 0.5);
    m = SHARPNESS * min(m, min(abs(df1), abs(df2)));
    vec3 t = (7.0 * (df1 + df2) - 3.0 * (df0 + df3)) / 16.0;
    return clamp(t, -m, m);
}

void main()
{
    vec2 pos = fract(v_uv * TS) - vec2(0.5, 0.5);
    vec2 coord = v_uv - pos / TS;
    vec3 E = P(coord, 0.0, 0.0);
    vec3 tx = res2x(P(coord, -2.0, 0.0), P(coord, -1.0, 0.0), E, P(coord, 1.0, 0.0), P(coord, 2.0, 0.0)) * pos.x;
    vec3 ty = res2x(P(coord, 0.0, -2.0), P(coord, 0.0, -1.0), E, P(coord, 0.0, 1.0), P(coord, 0.0, 2.0)) * pos.y;
    color = vec4(clamp(E + 2.0 * (tx + ty), 0.0, 1.0), 1.0);
}
