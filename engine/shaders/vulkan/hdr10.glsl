!!samps 1

//the last step of every frame with vid_hdr: converts the finished picture (linear light, 1 is the white that menus etc use) to hdr10 (pq, bt.2020).
//v_colour.r is how bright white should be, v_colour.g is the brightest that the screen can manage. both in nits (cd/m2).
//v_colour.b is set if the desktop shows normal pictures with a plain 2.2 gamma, instead of the srgb curve that ours was converted to linear with.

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
	float white = vc.r, peak = vc.g;
	vec3 c = clamp(texture2D(s_t0, tc).rgb, vec3(0.0), vec3(1000.0));

	if (vc.b > 0.5)
	{	//srgb is lighter than that in the shadows, which looks washed out next to the same picture without hdr. they meet at white, and highlights are left alone.
		vec3 s = mix(1.055*pow(c, vec3(1.0/2.4)) - 0.055, c*12.92, lessThan(c, vec3(0.0031308)));
		c = mix(pow(s, vec3(2.2)), c, greaterThan(c, vec3(1.0)));
	}
	c *= white;

	//squeeze the brightest parts into what the screen can show, instead of losing their detail. nothing up to white changes (if there's room).
	//all three channels get scaled by the same amount, so that fire etc keeps its colour.
	float m = max(c.r, max(c.g, c.b));
	float knee = min(max(white, peak*0.5), peak*0.9);
	if (m > knee)
	{
		float range = peak-knee;
		c *= (knee + range*(1.0-exp((knee-m)/range))) / m;
	}

	//bt.709 to bt.2020 primaries
	c = vec3(dot(c, vec3(0.627404, 0.329283, 0.043313)),
			 dot(c, vec3(0.069097, 0.919540, 0.011362)),
			 dot(c, vec3(0.016391, 0.088013, 0.895595)));

	//the pq curve
	c = pow(c/10000.0, vec3(0.1593017578125));
	c = pow((0.8359375 + 18.8515625*c) / (1.0 + 18.6875*c), vec3(78.84375));

	//10 bits aren't quite enough for dark gradients, so hide the steps.
	c += (fract(52.9829189*fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))))-0.5) / 1023.0;
	gl_FragColor = vec4(c, 1.0);
}
#endif
