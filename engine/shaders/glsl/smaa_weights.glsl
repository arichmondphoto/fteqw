!!ver 100 450
!!samps 3
#include "sys/defs.h"

//smaa, second pass: follows each edge to both of its ends to see what shape it is, and works out how much to mix in from each neighbour.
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

#ifdef VERTEX_SHADER
void main ()
{
	gl_Position = ftetransform();
}
#endif
#ifdef FRAGMENT_SHADER
uniform vec2 e_sourcesize;
#define RT (1.0 / e_sourcesize)
#define TAP(t, c) texture2D(t, c)

#define s_edges s_t0
#define s_area s_t1		//how much of a pixel is covered, for each kind of edge and distances to its ends
#define s_search s_t2	//how far to go on the last step of a search
#define STEPS 16
#define STEPS_DIAG 8
#define CORNER 0.25
#define AREAPX vec2(1.0/160.0, 1.0/80.0)

#define EDGE(c) TAP(s_edges, c).rg
vec2 px;

vec2 rnd(vec2 v) {return floor(v + 0.5);}
vec2 decodediag(vec2 e)
{	//gets two edges from one filtered sample
	e.r = e.r * abs(5.0*e.r - 5.0*0.75);
	return rnd(e);
}
vec3 searchdiag1(vec2 tc, vec2 dir)
{	//distance, whether it's still going, and the last edge's g
	vec2 e = vec2(0.0);
	float d = -1.0, w = 1.0;
	for (int i = 0; i < STEPS_DIAG; i++)
	{
		if (d >= float(STEPS_DIAG-1) || w <= 0.9)
			break;
		tc += dir * px;
		d += 1.0;
		e = EDGE(tc);
		w = dot(e, vec2(0.5));
	}
	return vec3(d, w, e.g);
}
vec3 searchdiag2(vec2 tc, vec2 dir)
{
	vec2 e = vec2(0.0);
	float d = -1.0, w = 1.0;
	tc.x += 0.25 * px.x;
	for (int i = 0; i < STEPS_DIAG; i++)
	{
		if (d >= float(STEPS_DIAG-1) || w <= 0.9)
			break;
		tc += dir * px;
		d += 1.0;
		e = decodediag(EDGE(tc));
		w = dot(e, vec2(0.5));
	}
	return vec3(d, w, e.g);
}
vec2 areadiag(vec2 dist, vec2 e)
{
	vec2 t = (vec2(20.0) * e + dist + 0.5) * AREAPX;
	t.x += 0.5;
	return TAP(s_area, t).rg;
}
vec2 diagweights(vec2 tc, vec2 e)
{
	vec2 weights = vec2(0.0);
	vec4 d = vec4(0.0);
	vec3 s;
	if (e.r > 0.0)
	{
		s = searchdiag1(tc, vec2(-1.0, 1.0));
		d.xz = s.xy;
		d.x += (s.z > 0.9) ? 1.0 : 0.0;
	}
	d.yw = searchdiag1(tc, vec2(1.0, -1.0)).xy;
	if (d.x + d.y > 2.0)
	{
		vec4 co = vec4(-d.x + 0.25, d.x, d.y, -d.y - 0.25) * px.xyxy + tc.xyxy;
		vec2 a = decodediag(EDGE(co.xy + vec2(-px.x, 0.0)));
		vec2 b = decodediag(EDGE(co.zw + vec2( px.x, 0.0)));
		vec2 cc = 2.0 * vec2(a.g, b.g) + vec2(a.r, b.r);
		cc *= vec2(1.0) - step(vec2(0.9), d.zw);
		weights += areadiag(d.xy, cc);
	}

	d.xz = searchdiag2(tc, vec2(-1.0, -1.0)).xy;
	d.yw = vec2(0.0);
	if (EDGE(tc + vec2(px.x, 0.0)).r > 0.0)
	{
		s = searchdiag2(tc, vec2(1.0, 1.0));
		d.yw = s.xy;
		d.y += (s.z > 0.9) ? 1.0 : 0.0;
	}
	if (d.x + d.y > 2.0)
	{
		vec4 co = vec4(-d.x, -d.x, d.y, d.y) * px.xyxy + tc.xyxy;
		float c1 = EDGE(co.xy + vec2(-px.x, 0.0)).g;
		float c2 = EDGE(co.xy + vec2(0.0, -px.y)).r;
		vec2 c34 = EDGE(co.zw + vec2(px.x, 0.0)).gr;
		vec2 cc = 2.0 * vec2(c1, c34.x) + vec2(c2, c34.y);
		cc *= vec2(1.0) - step(vec2(0.9), d.zw);
		weights += areadiag(d.xy, cc).gr;
	}
	return weights;
}

float searchlength(vec2 e, float ofs)
{
	vec2 scale = vec2(66.0*0.5 - 1.0, -33.0 + 1.0) / vec2(64.0, 16.0);
	vec2 bias = vec2(66.0*ofs + 0.5, 33.0 - 0.5) / vec2(64.0, 16.0);
	return 3.25 - (255.0/127.0) * TAP(s_search, scale*e + bias).r;
}
float searchx(vec2 tc, float dir, float ofs)
{
	vec2 e = vec2(0.0, 1.0);
	for (int i = 0; i < STEPS; i++)
	{
		if (e.g <= 0.8281 || e.r != 0.0)
			break;
		e = EDGE(tc);
		tc.x += dir * 2.0 * px.x;
	}
	return tc.x - dir * px.x * searchlength(e, ofs);
}
float searchy(vec2 tc, float dir, float ofs)
{
	vec2 e = vec2(1.0, 0.0);
	for (int i = 0; i < STEPS; i++)
	{
		if (e.r <= 0.8281 || e.g != 0.0)
			break;
		e = EDGE(tc);
		tc.y += dir * 2.0 * px.y;
	}
	return tc.y - dir * px.y * searchlength(e.gr, ofs);
}
vec2 area(vec2 dist, float e1, float e2)
{
	vec2 t = (vec2(16.0) * rnd(4.0 * vec2(e1, e2)) + dist + 0.5) * AREAPX;
	return TAP(s_area, t).rg;
}
void main ()
{
	px = RT;
	vec2 tc = gl_FragCoord.xy * px;
	vec4 weights = vec4(0.0);
	vec2 e = EDGE(tc);
	vec2 d, p, r;
	float e1, e2;

	if (e.g > 0.0)
	{	//there's an edge above
		weights.rg = diagweights(tc, e);
		if (weights.r + weights.g == 0.0)
		{
			p.x = searchx(tc + px*vec2(-0.25, -0.125), -1.0, 0.0);
			p.y = searchx(tc + px*vec2( 1.25, -0.125),  1.0, 0.5);
			e1 = EDGE(vec2(p.x, tc.y - 0.25*px.y)).r;
			e2 = EDGE(vec2(p.y + px.x, tc.y - 0.25*px.y)).r;
			d = abs(rnd((p - tc.x) / px.x));
			weights.rg = area(sqrt(d), e1, e2);

			//keep corners sharp
			r = step(d.xy, d.yx);
			r *= (1.0 - CORNER) / (r.x + r.y);
			weights.r *= clamp(1.0 - r.x*EDGE(vec2(p.x, tc.y + px.y)).r - r.y*EDGE(vec2(p.y + px.x, tc.y + px.y)).r, 0.0, 1.0);
			weights.g *= clamp(1.0 - r.x*EDGE(vec2(p.x, tc.y - 2.0*px.y)).r - r.y*EDGE(vec2(p.y + px.x, tc.y - 2.0*px.y)).r, 0.0, 1.0);
		}
		else
			e.r = 0.0;	//diagonals cover both
	}
	if (e.r > 0.0)
	{	//there's an edge to the left
		p.x = searchy(tc + px*vec2(-0.125, -0.25), -1.0, 0.0);
		p.y = searchy(tc + px*vec2(-0.125,  1.25),  1.0, 0.5);
		e1 = EDGE(vec2(tc.x - 0.25*px.x, p.x)).g;
		e2 = EDGE(vec2(tc.x - 0.25*px.x, p.y + px.y)).g;
		d = abs(rnd((p - tc.y) / px.y));
		weights.ba = area(sqrt(d), e1, e2);

		r = step(d.xy, d.yx);
		r *= (1.0 - CORNER) / (r.x + r.y);
		weights.b *= clamp(1.0 - r.x*EDGE(vec2(tc.x + px.x, p.x)).g - r.y*EDGE(vec2(tc.x + px.x, p.y + px.y)).g, 0.0, 1.0);
		weights.a *= clamp(1.0 - r.x*EDGE(vec2(tc.x - 2.0*px.x, p.x)).g - r.y*EDGE(vec2(tc.x - 2.0*px.x, p.y + px.y)).g, 0.0, 1.0);
	}
	gl_FragColor = weights;
}
#endif
