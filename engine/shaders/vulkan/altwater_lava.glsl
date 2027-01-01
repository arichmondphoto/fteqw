!!cvarb r_fog_exp2=true
!!cvarb r_fog_linear=false
!!samps volfog
!!samps diffuse
!!argb linear=0			//textures and the screen are linear light, as with vid_srgb
!!permu FOG

#include "sys/defs.h"
#include "sys/fog.h"

layout(location=0) varying vec2 tc;
layout(location=1) varying vec3 pos;
#ifdef VERTEX_SHADER
void main (void)
{
	tc = v_texcoord.st;
	pos = v_position.xyz;
	gl_Position = ftetransform();
}
#endif
#ifdef FRAGMENT_SHADER

//lava for r_lavastyle 6: its crust drifts in slow currents, while the seams between it heat up and cool down.
//it's the original texture throughout, and about as bright, so that it still matches the light that it gives the fog.

float hash(vec2 p)
{
	p = fract(p*vec2(0.1031, 0.1030));
	p += dot(p, p.yx+33.33);
	return fract((p.x+p.y)*p.x);
}
float noise(vec2 p)
{
	vec2 i = floor(p), f = fract(p);
	f = f*f*f*(f*(f*6.0-15.0)+10.0);
	return mix(	mix(hash(i),				hash(i+vec2(1.0,0.0)), f.x),
				mix(hash(i+vec2(0.0,1.0)),	hash(i+vec2(1.0,1.0)), f.x), f.y);
}

//the colours below were chosen for ordinary gamma. working that way round makes it look the same with vid_srgb.
vec3 tosrgb(vec3 c)
{
	if (arg_linear)
		c = pow(max(c, 0.0), vec3(1.0/2.2));
	return c;
}
vec3 fromsrgb(vec3 c)
{
	if (arg_linear)
		c = pow(max(c, 0.0), vec3(2.2));
	return c;
}

void main (void)
{
	//some of it falls, rather than being flat. (the mesh's normals aren't always available, so don't use them)
	vec3 facing = abs(cross(dFdx(pos), dFdy(pos)));
	vec2 p = pos.xy;
	if (facing.z < max(facing.x, facing.y))
		p = (facing.x > facing.y)?pos.yz:pos.xz;

	//two copies of the crust take turns at drifting along with the current, so neither gets too stretched.
	vec2 current = vec2(noise(p/150.0+vec2(e_time*0.013,3.1)), noise(p/150.0+vec2(7.7,-e_time*0.016)))*1.8 - 0.9;
	float turn = fract(e_time*0.058);
	vec2 ntc = tc + sin(tc.ts*1.5 + e_time*0.42)*0.045;
	vec3 col = mix(	tosrgb(texture2D(s_diffuse, ntc + current*(turn-0.5)).rgb),
					tosrgb(texture2D(s_diffuse, ntc + current*(fract(turn+0.5)-0.5) + vec2(0.37,0.21)).rgb),
					smoothstep(0.0, 1.0, abs(1.0-2.0*turn)));

	//small patches of it get hotter for a while. (or all of it's lukewarm, where they're too small to see)
	vec2 size = fwidth(p)/15.0;
	float surge = noise(p/34.0 + vec2(e_time*0.065,-e_time*0.045))*0.65 + noise(p/15.0 - vec2(e_time*0.078,e_time*0.026))*0.35;
	surge = mix(0.5, smoothstep(0.2, 0.8, surge), 1.0/(1.0 + 4.0*dot(size, size)));

	float heat = clamp(col.r*0.75 + col.g*0.9, 0.0, 1.2);
	col *= mix(0.80, 1.12, surge);
	col += vec3(0.25, 0.09, 0.01)*(heat*heat*heat*heat*surge);

	col = fromsrgb(col);
	float hot = max(col.r, max(col.g, col.b));
	col *= 1.0 + e_hdrglow*sqrt(hot);	//there can be a whole lake of it, so this favours the seams more than other glowing things do.

	gl_FragColor = vec4(fog3(col), 1.0);
}
#endif
