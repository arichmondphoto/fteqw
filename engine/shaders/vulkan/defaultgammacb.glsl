!!samps 1

//this shader is applies gamma/contrast/brightness to the source image, and dumps it out.

#include "sys/defs.h"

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
void main ()
{
	vec4 c = texture2D(s_t0, tc);
	gl_FragColor = pow(c * vc.g, vec4(vc.r)) + vc.b;
	if (c.a > 1.0)
	{	//says how much vid_hdr_color_glow added (see sys/glow.h), so that needs to match.
		float most = max(c.r, max(c.g, c.b));
		float plain = max(most - (c.a - 1.0), 0.0);
		gl_FragColor.a = 1.0 + max(pow(most * vc.g, vc.r) - pow(plain * vc.g, vc.r), 0.0);
	}
}
#endif
