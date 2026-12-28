!!ver 100 450
!!samps 2
#include "sys/defs.h"

//smaa, last pass: mixes each pixel with its neighbours along the edges.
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

varying vec2 tc;
#ifdef VERTEX_SHADER
void main ()
{
	tc = vec2(v_texcoord.x, 1.0 - v_texcoord.y);
	gl_Position = ftetransform();
}
#endif
#ifdef FRAGMENT_SHADER
uniform vec2 e_sourcesize;
#define RT (1.0 / e_sourcesize)
#define TAP(t, c) texture2D(t, c)

#define s_weights s_t1
void main ()
{
	vec2 px = RT;
	vec4 a;
	a.x = TAP(s_weights, tc + vec2(px.x, 0.0)).a;	//right
	a.y = TAP(s_weights, tc + vec2(0.0, px.y)).g;	//below
	a.wz = TAP(s_weights, tc).xz;	//above, left
	if (a.x + a.y + a.z + a.w < 0.00001)
		gl_FragColor = vec4(TAP(s_t0, tc).rgb, 1.0);
	else
	{
		vec4 ofs = vec4(0.0, a.y, 0.0, a.w);
		vec2 w = a.yw;
		if (max(a.x, a.z) > max(a.y, a.w))
		{
			ofs = vec4(a.x, 0.0, a.z, 0.0);
			w = a.xz;
		}
		w /= w.x + w.y;
		//reading between two pixels mixes them.
		gl_FragColor = vec4(w.x * TAP(s_t0, tc + ofs.xy*px).rgb + w.y * TAP(s_t0, tc - ofs.zw*px).rgb, 1.0);
	}
}
#endif
