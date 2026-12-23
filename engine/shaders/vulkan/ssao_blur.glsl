!!samps diffuse upper
#include "sys/defs.h"

//depth-aware blur for ssao, one axis per pass.
//s_diffuse is the occlusion (r) and bent normal (gba), s_upper is the prepass depth (same size).
//e_glowmod.xy = one texel along the blur axis
//e_colourident.xy = (a, b) where view distance = b/(depth-a)

layout(location=0) varying vec2 tc;

#ifdef VERTEX_SHADER
void main ()
{
	tc = v_texcoord;
	gl_Position = vec4(v_position.xy, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT_SHADER
float viewdist(vec2 t)
{
	return e_colourident.y / (texture2D(s_upper, t).r - e_colourident.x);
}
void main ()
{
	if (texture2D(s_upper, tc).r >= 0.99999)
	{	//sky has no occlusion, and its infinite distance would poison the weights
		gl_FragColor = vec4(1.0, 0.5, 0.5, 1.0);
		return;
	}
	float cd = viewdist(tc);
	vec4 sum = texture2D(s_diffuse, tc);
	float wsum = 1.0;
	//two texels per tap: the occlusion is linearly filtered, so sampling between a pair of texels (nearer the heavier one) reads both.
	for (int i = 0; i < 2; i++)
	{
		//gaussian weights exp(-x*x/8) of texels 1+2 and 3+4, combined.
		float g = (i==0)?1.489028:0.459988;
		vec2 o = e_glowmod.xy * ((i==0)?1.407333:3.294215);
		float w;

		w = g / (1.0 + 20.0*abs(viewdist(tc+o) - cd)/cd);
		sum += texture2D(s_diffuse, tc+o) * w;
		wsum += w;

		w = g / (1.0 + 20.0*abs(viewdist(tc-o) - cd)/cd);
		sum += texture2D(s_diffuse, tc-o) * w;
		wsum += w;
	}
	gl_FragColor = sum / wsum;	//the bent normal gets renormalised when it's used.
}
#endif
