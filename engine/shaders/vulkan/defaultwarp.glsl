!!permu FOG
!!cvarf r_wateralpha=1
!!cvarb r_fog_exp2=true
!!cvarb r_fog_linear=false
!!argf alpha=0
!!argb lit=false
!!argb glow=false			//lava
!!samps volfog
!!samps diffuse lightmap

#include "sys/defs.h"

//this is the shader that's responsible for drawing default q1 turbulant water surfaces
//this is expected to be moderately fast.

#include "sys/fog.h"
#include "sys/glow.h"
layout(location=0) varying vec2 tc;
layout(location=1) varying vec2 lmtc;

#ifdef VERTEX_SHADER
void main ()
{
	tc = v_texcoord.st;
	#ifdef FLOW
	tc.s += e_time * -0.5;
	#endif
	lmtc = v_lmcoord.st;
	gl_Position = ftetransform();
}
#endif
#ifdef FRAGMENT_SHADER
void main ()
{
	vec2 ntc = tc + sin(tc.ts+e_time)*0.125;
	vec3 ts = vec3(texture2D(s_diffuse, ntc));

	if (arg_lit)
		ts *= (texture2D(s_lightmap, lmtc) * e_lmscale).rgb;
	vec3 glow = vec3(0.0);
	if (arg_glow)
		glow = hdrglow(ts);
	ts += glow;

	//(fog tints the surface but leaves its transparency alone: whatever's behind it has its own fog.)
	gl_FragColor = vec4(fog3(ts), (arg_alpha != 0.0) ? arg_alpha : cvar_r_wateralpha);
	if (arg_glow)
		markglow(gl_FragColor, fog3additive(glow));
}
#endif
