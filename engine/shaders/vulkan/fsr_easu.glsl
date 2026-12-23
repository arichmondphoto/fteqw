!!samps 1
#include "sys/defs.h"

//fsr 1, first pass: scales up a lower-resolution image, following its edges so they stay sharp instead of turning into blurry steps.
//rewritten from the reference version of EASU (edge adaptive spatial upsampling) in AMD's FidelityFX Super Resolution 1.0.2, ffx_fsr1.h.
//v_colour.g = 1 if the image reads as linear light (an srgb framebuffer).
//
//Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
//
//Permission is hereby granted, free of charge, to any person obtaining a copy
//of this software and associated documentation files (the "Software"), to deal
//in the Software without restriction, including without limitation the rights
//to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//copies of the Software, and to permit persons to whom the Software is
//furnished to do so, subject to the following conditions:
//
//The above copyright notice and this permission notice shall be included in
//all copies or substantial portions of the Software.
//
//THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
//AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
//THE SOFTWARE.

layout(location=0) varying vec2 tc;
layout(location=1) varying vec4 vc;

#ifdef VERTEX_SHADER
void main ()
{
	tc = v_texcoord;
	vc = v_colour;
	gl_Position = ftetransform();
}
#endif
#ifdef FRAGMENT_SHADER
#define SOURCESIZE vec2(textureSize(s_t0, 0))

//works on gamma-encoded colours. (square roots are close enough)
vec3 tap(vec2 t)
{
	vec3 c = texture2D(s_t0, t).rgb;
	return (vc.g > 0.5) ? sqrt(c) : c;
}
float luma(vec3 c)
{	//times two
	return c.g + 0.5*(c.r + c.b);
}

//works out which way an edge runs through one of the four nearest texels, and how strong it is, from its neighbours (a above, b left, c itself, d right, e below).
void edge(inout vec2 dir, inout float len, float w, float a, float b, float c, float d, float e)
{
	vec2 across = vec2(d - b, e - a);
	vec2 steepest = max(abs(vec2(d - c, e - c)), abs(vec2(c - b, c - a)));
	vec2 l = clamp(abs(across) / max(steepest, vec2(0.00001)), 0.0, 1.0);
	dir += across * w;
	len += dot(l, l) * w;
}

//adds a texel, weighted by an approximate lanczos filter that's stretched along the edge.
void add(inout vec3 total, inout float weight, vec2 ofs, vec2 dir, vec2 len, float lobe, float clip, vec3 c)
{
	vec2 v = vec2(dot(ofs, dir), dot(ofs, vec2(-dir.y, dir.x))) * len;
	float d2 = min(dot(v, v), clip);
	float wb = 0.4*d2 - 1.0;
	float wa = lobe*d2 - 1.0;
	float w = (25.0/16.0*wb*wb - (25.0/16.0 - 1.0)) * (wa*wa);
	total += c * w;
	weight += w;
}

void main ()
{
	vec2 size = SOURCESIZE;
	vec2 px = 1.0 / size;
	vec2 pp = tc*size - 0.5;
	vec2 fp = floor(pp);
	pp -= fp;
	vec2 o = (fp + 0.5) * px;	//centre of texel f

	//   b c
	// e f g h
	// i j k l
	//   n o
	vec3 b = tap(o + px*vec2( 0.0,-1.0));
	vec3 c = tap(o + px*vec2( 1.0,-1.0));
	vec3 e = tap(o + px*vec2(-1.0, 0.0));
	vec3 f = tap(o);
	vec3 g = tap(o + px*vec2( 1.0, 0.0));
	vec3 h = tap(o + px*vec2( 2.0, 0.0));
	vec3 i = tap(o + px*vec2(-1.0, 1.0));
	vec3 j = tap(o + px*vec2( 0.0, 1.0));
	vec3 k = tap(o + px*vec2( 1.0, 1.0));
	vec3 l = tap(o + px*vec2( 2.0, 1.0));
	vec3 n = tap(o + px*vec2( 0.0, 2.0));
	vec3 q = tap(o + px*vec2( 1.0, 2.0));
	float bl = luma(b), cl = luma(c), el = luma(e), fl = luma(f), gl = luma(g), hl = luma(h);
	float il = luma(i), jl = luma(j), kl = luma(k), ll = luma(l), nl = luma(n), ql = luma(q);

	vec2 dir = vec2(0.0);
	float len = 0.0;
	edge(dir, len, (1.0-pp.x)*(1.0-pp.y), bl, el, fl, gl, jl);
	edge(dir, len,      pp.x *(1.0-pp.y), cl, fl, gl, hl, kl);
	edge(dir, len, (1.0-pp.x)*     pp.y , fl, il, jl, kl, nl);
	edge(dir, len,      pp.x *     pp.y , gl, jl, kl, ll, ql);

	float d2 = dot(dir, dir);
	dir = (d2 < 1.0/32768.0) ? vec2(1.0, 0.0) : dir * inversesqrt(d2);
	len *= 0.5;
	len *= len;
	float stretch = 1.0 / max(abs(dir.x), abs(dir.y));	//1 for horizontal and vertical edges, up to sqrt(2) for diagonals
	vec2 len2 = vec2(1.0 + (stretch - 1.0)*len, 1.0 - 0.5*len);
	float lobe = 0.5 + (0.25 - 0.04 - 0.5)*len;
	float clip = 1.0 / lobe;

	vec3 total = vec3(0.0);
	float weight = 0.0;
	add(total, weight, vec2( 0.0,-1.0)-pp, dir, len2, lobe, clip, b);
	add(total, weight, vec2( 1.0,-1.0)-pp, dir, len2, lobe, clip, c);
	add(total, weight, vec2(-1.0, 0.0)-pp, dir, len2, lobe, clip, e);
	add(total, weight, vec2( 0.0, 0.0)-pp, dir, len2, lobe, clip, f);
	add(total, weight, vec2( 1.0, 0.0)-pp, dir, len2, lobe, clip, g);
	add(total, weight, vec2( 2.0, 0.0)-pp, dir, len2, lobe, clip, h);
	add(total, weight, vec2(-1.0, 1.0)-pp, dir, len2, lobe, clip, i);
	add(total, weight, vec2( 0.0, 1.0)-pp, dir, len2, lobe, clip, j);
	add(total, weight, vec2( 1.0, 1.0)-pp, dir, len2, lobe, clip, k);
	add(total, weight, vec2( 2.0, 1.0)-pp, dir, len2, lobe, clip, l);
	add(total, weight, vec2( 0.0, 2.0)-pp, dir, len2, lobe, clip, n);
	add(total, weight, vec2( 1.0, 2.0)-pp, dir, len2, lobe, clip, q);

	//keep it between the four nearest texels, so edges don't get halos.
	vec3 col = clamp(total / weight, min(min(f, g), min(j, k)), max(max(f, g), max(j, k)));
	gl_FragColor = vec4((vc.g > 0.5) ? col*col : col, 1.0);
}
#endif
