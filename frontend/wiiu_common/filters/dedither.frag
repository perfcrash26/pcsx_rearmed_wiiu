#version 330
// De-dither: smooths the PS1's 4x4 ordered dither (and 1-step banding) without blurring edges.
// Each source texel is replaced by the average of its 3x3 neighbours that are within about two 5-bit steps of it
// (dither changes a channel by at most one step; real edges differ by more), then the four nearest filtered texels
// are blended bilinearly. One 4x4 fetch per pixel, shared by the four filtered texels.
in vec2 v_uv;
out vec4 color;
uniform sampler2D tex0;		// point sampled
uniform vec4 u_rect;		// texel-centre UVs of the picture: min xy, max zw (neighbour fetches stay inside)
const vec2 TS = vec2(1024.0, 512.0);

vec3 px(vec2 t)
{
    return texture(tex0, clamp((t + 0.5) / TS, u_rect.xy, u_rect.zw)).rgb;
}

vec3 filt(vec3 c, vec3 n0, vec3 n1, vec3 n2, vec3 n3, vec3 n4, vec3 n5, vec3 n6, vec3 n7)
{
    vec3 sum = c;
    float wsum = 1.0, w;
    vec3 d;
#define TAP(n) d = abs(n - c); w = 1.0 - smoothstep(0.045, 0.09, max(d.r, max(d.g, d.b))); sum += n * w; wsum += w;
    TAP(n0) TAP(n1) TAP(n2) TAP(n3) TAP(n4) TAP(n5) TAP(n6) TAP(n7)
    return sum / wsum;
}

void main()
{
    vec2 p = v_uv * TS - 0.5;
    vec2 i0 = floor(p), f = p - i0;
    // 4x4 block, rows y = -1..2, columns x = -1..2 around i0
    vec3 a0 = px(i0 + vec2(-1.0, -1.0)), a1 = px(i0 + vec2(0.0, -1.0)), a2 = px(i0 + vec2(1.0, -1.0)), a3 = px(i0 + vec2(2.0, -1.0));
    vec3 b0 = px(i0 + vec2(-1.0, 0.0)), b1 = px(i0 + vec2(0.0, 0.0)), b2 = px(i0 + vec2(1.0, 0.0)), b3 = px(i0 + vec2(2.0, 0.0));
    vec3 c0 = px(i0 + vec2(-1.0, 1.0)), c1 = px(i0 + vec2(0.0, 1.0)), c2 = px(i0 + vec2(1.0, 1.0)), c3 = px(i0 + vec2(2.0, 1.0));
    vec3 d0 = px(i0 + vec2(-1.0, 2.0)), d1 = px(i0 + vec2(0.0, 2.0)), d2 = px(i0 + vec2(1.0, 2.0)), d3 = px(i0 + vec2(2.0, 2.0));
    vec3 f00 = filt(b1, a0, a1, a2, b0, b2, c0, c1, c2);
    vec3 f10 = filt(b2, a1, a2, a3, b1, b3, c1, c2, c3);
    vec3 f01 = filt(c1, b0, b1, b2, c0, c2, d0, d1, d2);
    vec3 f11 = filt(c2, b1, b2, b3, c1, c3, d1, d2, d3);
    color = vec4(mix(mix(f00, f10, f.x), mix(f01, f11, f.x), f.y), 1.0);
}
