!!samps 1
#include "sys/defs.h"

//fsr 1, second pass: sharpens the scaled-up image.
//rewritten from the reference version of RCAS (robust contrast adaptive sharpening) in AMD's FidelityFX Super Resolution 1.0.2, ffx_fsr1.h.
//v_colour.r = how much (0-1), v_colour.g = 1 if the image reads as linear light (an srgb framebuffer).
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

vec3 tap(vec2 t)
{
	vec3 c = texture2D(s_t0, t).rgb;
	return (vc.g > 0.5) ? sqrt(c) : c;
}

void main ()
{
	vec2 px = 1.0 / SOURCESIZE;
	vec3 b = tap(tc - vec2(0.0, px.y));
	vec3 d = tap(tc - vec2(px.x, 0.0));
	vec3 e = tap(tc);
	vec3 f = tap(tc + vec2(px.x, 0.0));
	vec3 h = tap(tc + vec2(0.0, px.y));

	//sharpen as much as possible without pushing any channel past black or white, up to a limit.
	vec3 mn = min(min(b, d), min(f, h));
	vec3 mx = max(max(b, d), max(f, h));
	vec3 hitmin = min(mn, e) / max(4.0*mx, vec3(0.0001));
	vec3 hitmax = (1.0 - max(mx, e)) / min(4.0*mn - 4.0, vec3(-0.0001));
	vec3 lobes = max(-hitmin, hitmax);
	float lobe = max(-(0.25 - 1.0/16.0), min(max(lobes.r, max(lobes.g, lobes.b)), 0.0)) * vc.r;

	vec3 col = max((lobe*(b + d + f + h) + e) / (4.0*lobe + 1.0), vec3(0.0));
	gl_FragColor = vec4((vc.g > 0.5) ? col*col : col, 1.0);
}
#endif
