!!cvarb r_fog_exp2=true
!!cvarb r_fog_linear=false
!!samps volfog
!!samps diffuse 2
!!argb linear=0			//textures and the screen are linear light, as with vid_srgb
!!argb opaque=0			//no see-through edges, for when the map or server doesn't allow it. doesn't need the images.
!!argb screen=0			//s_t0+s_t1 are a copy of the screen and its depth, so already have fog
!!permu FOG

#include "sys/defs.h"
#include "sys/fog.h"

layout(location=0) varying vec2 tc;
layout(location=1) varying vec4 tf;
layout(location=2) varying vec3 pos;
layout(location=3) varying vec3 eye;
#ifdef VERTEX_SHADER
void main (void)
{
	tc = v_texcoord.st;
	pos = v_position.xyz;
	eye = e_eyepos - v_position.xyz;
	tf = ftetransform();
	gl_Position = tf;
}
#endif
#ifdef FRAGMENT_SHADER
#define s_refract s_t0
#define s_refractdepth s_t1

//thick wet slime with low swells, for r_slimestyle 6.
//the swells are procedural, so they stay the same size no matter which texture is used. the texture gives them their colour.

#define SWELLS			(1.0/7.0)	//swells per unit, roughly. (the player is 32 units wide)
#define THICKNESS		26.0		//how far you can see into it, in units.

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
float slime(vec2 p)
{	//soft swells that drift across each other, bent a little by slower ones. they're all at different angles, to hide the noise's grid.
	float t = e_time*0.24;
	p += (vec2(noise(p*0.45+vec2(t*0.5,3.1)), noise(p*0.45+vec2(7.7,-t*0.5)))-0.5)*0.7;
	return	noise(mat2(0.80, 0.60,-0.60,0.80)*p      + vec2( t,    -t*0.4))*0.5 +
			noise(mat2(0.96,-0.28, 0.28,0.96)*p*1.37 + vec2(-t*0.7, t    ))*0.3 +
			noise(mat2(0.50,-0.87, 0.87,0.50)*p*0.71 + vec2( t*0.3, t*0.8))*0.2;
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
	vec3 v = normalize(eye);

	//most slime is flat, but some of it falls. (the mesh's normals aren't always available, so don't use them)
	vec3 facing = abs(cross(dFdx(pos), dFdy(pos)));
	vec3 up = vec3(0.0, 0.0, 1.0), side = vec3(1.0, 0.0, 0.0), along = vec3(0.0, 1.0, 0.0);
	if (facing.z < max(facing.x, facing.y))
	{
		up = (facing.x > facing.y)?vec3(1.0, 0.0, 0.0):vec3(0.0, 1.0, 0.0);
		side = up.yxz;
		along = vec3(0.0, 0.0, 1.0);
	}
	if (dot(up, eye) < 0.0)
		up = -up;	//seen from inside
	vec2 p = vec2(dot(pos,side), dot(pos,along))*SWELLS;

	//fade the swells out when they get too small to draw properly.
	vec2 size = fwidth(p);
	float fade = 1.0/(1.0 + 6.0*dot(size, size));
	float height = 0.5;
	vec2 slope = vec2(0.0);
	if (fade > 0.02)
	{
		height = slime(p);
		slope = vec2(slime(p+vec2(0.06,0.0)), slime(p+vec2(0.0,0.06))) - height;
		slope *= fade*0.32/0.06;
	}
	float raised = mix(0.55, smoothstep(0.2, 0.8, height), fade);
	vec3 n = normalize(up - side*slope.x - along*slope.y);

	//the texture, softened and carried along by the swells
	vec2 ntc = tc + sin(tc.ts + e_time*0.2)*0.12 - slope*0.0075;
	vec3 col = mix(tosrgb(texture2D(s_diffuse, ntc*0.5, 3.5).rgb), tosrgb(texture2D(s_diffuse, ntc, 1.2).rgb), 0.42);
	col *= vec3(0.72, 0.80, 0.52) * mix(0.72, 1.0, raised);
	col *= 1.0 - dot(slope, vec2(0.6, 0.5));			//a little shading, or they'd be hard to see
	col += vec3(0.010, 0.034, 0.002)*raised*raised*raised;	//faint glow from the raised parts

	if (!arg_opaque)
	{
		vec2 stc = (1.0 + (tf.xy / tf.w)) * 0.5;
		if (arg_screen)
			stc = gl_FragCoord.xy / vec2(textureSize(s_refract, 0));	//(it's of the whole window. and there aren't any gaps in it.)
		else
			stc.t -= 1.5*sign(eye.z)/float(textureSize(s_refract, 0).y);	//hides the gaps along the edges

		//how much slime there is between the surface and whatever's behind it. the near plane cancels out, and the far one is usually infinite.
		float scale = tf.w*(1.0-gl_FragCoord.z);
		float depth = length(eye)*max(scale/max(1.0-texture2D(s_refractdepth, stc).x, 0.00001)/tf.w - 1.0, 0.0);
		vec2 btc = stc - slope*0.02*min(depth/40.0, 1.0);
		float bdepth = length(eye)*(scale/max(1.0-texture2D(s_refractdepth, btc).x, 0.00001)/tf.w - 1.0);
		if (bdepth > 0.0)
			depth = bdepth;
		else
			btc = stc;	//don't bend things that are in front of it.
		if (eye.z < 0.0 && up.z < -0.5)
			depth = 10.0 + length(eye)*0.2;	//looking up from inside. its all between us and the surface.

		float clear = exp(-depth/THICKNESS);
		col *= mix(1.0, 1.25, clear);
		vec3 below = texture2D(s_refract, btc).rgb;
		if (arg_screen && FOG)
		{	//take its fog off again, as the surface's gets added at the end.
			vec3 f = fog3(vec3(0.0));
			below = max(below-f, 0.0)/max(fog3(vec3(1.0))-f, 0.01);
		}
		col = mix(col, tosrgb(below)*vec3(0.55, 0.75, 0.35), clear*0.8);
	}

	//soft wide highlights, rather than a mirror image.
	float shine =	pow(max(dot(n, normalize(v+vec3( 0.30, 0.20, 1.0))), 0.0),   45.0)*0.42 +
					pow(max(dot(n, normalize(v+vec3(-0.45, 0.40, 0.8))), 0.0), 110.0)*0.50;
	float rim = pow(1.0-max(dot(n, v), 0.0), 4.0);
	col += vec3(0.50, 0.56, 0.38) * (shine*0.36 + rim*0.07);

	gl_FragColor = vec4(fog3(fromsrgb(col)), 1.0);
}
#endif
