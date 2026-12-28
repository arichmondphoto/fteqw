!!ver 100 450
!!samps 1
#include "sys/defs.h"

//smaa, first pass: finds the edges.
//r = there's one to the left of this pixel, g = there's one above it.
//v_colour.r = 1 if the image reads as linear light (an srgb framebuffer).
//rewritten from SMAA (enhanced subpixel morphological antialiasing) 1x, https://github.com/iryoku/smaa
//
//Copyright (C) 2013 Jorge Jimenez (jorge@iryoku.com)
//Copyright (C) 2013 Jose I. Echevarria (joseignacioechevarria@gmail.com)
//Copyright (C) 2013 Belen Masia (bmasia@unizar.es)
//Copyright (C) 2013 Fernando Navarro (fernandn@microsoft.com)
//Copyright (C) 2013 Diego Gutierrez (diegog@unizar.es)
//
//Permission is hereby granted, free of charge, to any person obtaining a copy
//this software and associated documentation files (the "Software"), to deal in
//the Software without restriction, including without limitation the rights to
//use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
//the Software, and to permit persons to whom the Software is furnished to do so,
//subject to the following conditions:
//
//The above copyright notice and this permission notice shall be included in all
//copies or substantial portions of the Software. As clarification, there is no
//requirement that the copyright notice and permission be included in binary
//distributions of the Software.
//
//THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
//FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
//COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
//IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
//CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

varying vec4 vc;
#ifdef VERTEX_SHADER
void main ()
{
	vc = v_colour;
	gl_Position = ftetransform();
}
#endif
#ifdef FRAGMENT_SHADER
uniform vec2 e_sourcesize;
#define RT (1.0 / e_sourcesize)
#define TAP(t, c) texture2D(t, c)

vec3 tap(vec2 t)
{
	vec3 c = TAP(s_t0, t).rgb;
	return (vc.r > 0.5) ? sqrt(c) : c;	//edges are judged by how they look, so not in linear light.
}
float diff(vec3 a, vec3 b)
{
	vec3 d = abs(a - b);
	return max(max(d.r, d.g), d.b);
}
void main ()
{
	vec2 px = RT;
	vec2 tc = gl_FragCoord.xy * px;	//the output matches the input pixel for pixel, whichever way up they are.
	vec3 c = tap(tc);
	vec3 l = tap(tc - vec2(px.x, 0.0));
	vec3 t = tap(tc - vec2(0.0, px.y));
	vec2 d = vec2(diff(c, l), diff(c, t));
	//quake is dark, so judge the contrast by how bright it is here. smaa normally uses a fixed 0.1, which misses most edges in shadows.
	float b = max(max(max(c.r, c.g), c.b), max(max(max(l.r, l.g), l.b), max(max(t.r, t.g), t.b)));
	vec2 edges = step(vec2(clamp(b * 0.1, 0.012, 0.05)), d);
	if (edges.x + edges.y > 0.0)
	{	//what's either side of the edge
		vec2 o = vec2(
			max(diff(c, tap(tc + vec2(px.x, 0.0))), diff(l, tap(tc - vec2(2.0*px.x, 0.0)))),
			max(diff(c, tap(tc + vec2(0.0, px.y))), diff(t, tap(tc - vec2(0.0, 2.0*px.y)))));
		//ignore it if there's a much stronger edge next to it.
		edges *= step(vec2(max(max(d.x, d.y), max(o.x, o.y))), 2.0 * d);
		//faint edges have to be a single clean step, or most of the detail in high-definition textures would count (which is a lot slower, and blurs it).
		edges *= max(step(vec2(0.12), d), step(2.5 * o, d));
	}
	gl_FragColor = vec4(edges, 0.0, 1.0);
}
#endif
