!!samps 2
!!cvarf r_bloom=1
!!cvarf r_bloom_retain=1.0
#include "sys/defs.h"
//adds the bloom to the scene.

layout(location=0) varying vec2 tc;

#ifdef VERTEX_SHADER
void main ()
{
	tc = v_texcoord;
	gl_Position = ftetransform();
}
#endif
#ifdef FRAGMENT_SHADER
void main ()
{
	bool weighted = e_glowmod.b > 0.0;	//with vid_hdr_color_glow, bloom_filter already did r_bloom.
	vec3 glow = texture2D(s_t1, tc).rgb * (4.0 * (weighted?1.0:cvar_r_bloom));
	//a little noise in the faint parts, so wide glows don't show up as rings.
	float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5;
	glow *= 1.0 + 0.08 * noise * clamp(1.0 - 4.0*max(glow.r, max(glow.g, glow.b)), 0.0, 1.0);
	gl_FragColor = vec4(((weighted && cvar_r_bloom <= 0.0)?1.0:cvar_r_bloom_retain) * texture2D(s_t0, tc).rgb + glow, 1.0);
}
#endif
