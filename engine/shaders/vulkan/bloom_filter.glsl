!!samps 1
!!cvar3f r_bloom_filter=.7,.7,.7
!!cvarf r_bloom=1
#include "sys/defs.h"
//the start of the bloom: picks out what's bright enough to glow, and quarters the size (these reads cover 6*6 pixels, so nothing's missed).
//(e_glowmod.st is the size of one of the source's pixels. if e_glowmod.b is set, the source's alpha says how much vid_hdr_color_glow added: see sys/glow.h)

layout(location=0) varying vec2 tc;

#ifdef VERTEX_SHADER
void main ()
{
	tc = v_texcoord;
	gl_Position = ftetransform();
}
#endif
#ifdef FRAGMENT_SHADER
vec3 bright(vec3 c)
{
	c = min(c, 1.0);	//some modes keep brightness above white and some don't. this way the glow's the same size in all of them.
	//how far the brightest channel is over the limit decides how much of the whole colour glows, so the glow is the same colour as whatever's glowing.
	//(taking the limit off each channel instead turned orange flames' glows yellow-green.) it eases in around the limit, so things don't pop as they get brighter.
	vec3 over = c - cvar_r_bloom_filter;
	float most = max(c.r, max(c.g, c.b));
	float o = max(over.r, max(over.g, over.b));
	float room = max(1.0 - min(cvar_r_bloom_filter.r, min(cvar_r_bloom_filter.g, cvar_r_bloom_filter.b)), 0.001);
	float knee = 0.5 * room;
	float s = clamp(o + knee, 0.0, 2.0*knee);
	return c * (max(o, s*s / (4.0*knee)) / (room * max(most, 0.001)));
}
vec3 bright(vec4 source)
{
	if (e_glowmod.b > 0.0)
	{	//vid_hdr_color_glow has a halo of its own, and bloom has to look the same with or without it. so split them up again.
		vec3 added = source.rgb * clamp((source.a - 1.0) / max(max(source.r, max(source.g, source.b)), 0.001), 0.0, 1.0);
		vec3 c = source.rgb - added;
		//at the same strength, white things' halos are a bit stronger than bloom's. less for darker ones, or a lake of lava would fog up the whole room.
		added *= 0.75 * min(max(c.r, max(c.g, c.b)), 1.0);
		return bright(c) * cvar_r_bloom + added;
	}
	return bright(source.rgb);
}
void main ()
{
	//13 reads in five overlapping 2*2 boxes. spreading them out like this stops small bright things from shimmering as they move.
	vec2 p = e_glowmod.st;
	vec3 a = bright(texture2D(s_t0, tc + p*vec2(-2.0,-2.0)));
	vec3 b = bright(texture2D(s_t0, tc + p*vec2( 0.0,-2.0)));
	vec3 c = bright(texture2D(s_t0, tc + p*vec2( 2.0,-2.0)));
	vec3 d = bright(texture2D(s_t0, tc + p*vec2(-2.0, 0.0)));
	vec3 e = bright(texture2D(s_t0, tc));
	vec3 f = bright(texture2D(s_t0, tc + p*vec2( 2.0, 0.0)));
	vec3 g = bright(texture2D(s_t0, tc + p*vec2(-2.0, 2.0)));
	vec3 h = bright(texture2D(s_t0, tc + p*vec2( 0.0, 2.0)));
	vec3 i = bright(texture2D(s_t0, tc + p*vec2( 2.0, 2.0)));
	vec3 j = bright(texture2D(s_t0, tc + p*vec2(-1.0,-1.0)));
	vec3 k = bright(texture2D(s_t0, tc + p*vec2( 1.0,-1.0)));
	vec3 l = bright(texture2D(s_t0, tc + p*vec2(-1.0, 1.0)));
	vec3 m = bright(texture2D(s_t0, tc + p*vec2( 1.0, 1.0)));
	gl_FragColor = vec4(e*0.125 + (a+c+g+i)*0.03125 + (b+d+f+h)*0.0625 + (j+k+l+m)*0.125, 1.0);
}
#endif
