!!samps diffuse
!!samps				refract=0
!!samps				refractdepth=1
!!permu FOG

#ifdef GL_ES
#extension GL_OES_standard_derivatives : enable
#endif
#include "sys/defs.h"

//modifier: OPAQUE		(no see-through edges, for when the map or server doesn't allow it. doesn't need the images)

varying vec2 tc;
varying vec4 tf;
varying vec3 pos;
varying vec3 eye;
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
#include "sys/fog.h"

//thick wet slime, for r_slimestyle 6.
//the folds are procedural, so they stay the same size no matter which texture is used. the texture gives them their colour.

#define FOLDS			(1.0/4.0)	//folds per unit, roughly. (the player is 32 units wide)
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
{	//noise that gets pushed around by slower noise, so it folds over itself.
	float t = e_time*0.06;
	p += (vec2(noise(p*0.8+vec2(t,3.1)), noise(p*0.8+vec2(7.7,-t)))-0.5)*2.6;
	return noise(p*1.1+vec2(-t*0.7,t))*0.72 + noise(p*2.3+vec2(t,t*0.6))*0.28;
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
	vec2 p = vec2(dot(pos,side), dot(pos,along))*FOLDS;

	//fade the folds out when they get too small to draw properly.
	vec2 size = fwidth(p);
	float fade = 1.0/(1.0 + 6.0*dot(size, size));
	float height = 0.5;
	vec2 slope = vec2(0.0);
	if (fade > 0.02)
	{
		height = slime(p);
		slope = vec2(slime(p+vec2(0.06,0.0)), slime(p+vec2(0.0,0.06))) - height;
		slope *= fade*0.62/0.06;
	}
	float fold = mix(0.55, smoothstep(0.25, 0.75, height), fade);
	vec3 n = normalize(up - side*slope.x - along*slope.y);

	//the texture, softened and carried along by the folds
	vec2 ntc = tc + sin(tc.ts + e_time*0.2)*0.12 - slope*0.0075;
	vec3 col = mix(texture2D(s_diffuse, ntc*0.5, 3.5).rgb, texture2D(s_diffuse, ntc, 1.0).rgb, 0.55);
	col *= vec3(0.72, 0.80, 0.52) * mix(0.42, 1.0, fold);
	col += vec3(0.010, 0.034, 0.002)*fold*fold*fold;	//faint glow from the raised parts

#ifndef OPAQUE
	{
		vec2 stc = (1.0 + (tf.xy / tf.w)) * 0.5;
		stc.t -= 3.0*sign(eye.z)/1080.0;	//hides the gaps along the edges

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
		col = mix(col, texture2D(s_refract, btc).rgb*vec3(0.55, 0.75, 0.35), clear*0.8);
	}
#endif

	//soft wide highlights, rather than a mirror image.
	float shine =	pow(max(dot(n, normalize(v+vec3( 0.30, 0.20, 1.0))), 0.0),  90.0)*0.7 +
					pow(max(dot(n, normalize(v+vec3(-0.45, 0.40, 0.8))), 0.0), 160.0)*0.5;
	float rim = pow(1.0-max(dot(n, v), 0.0), 4.0);
	col += vec3(0.50, 0.56, 0.38) * (shine*0.55 + rim*0.07);

	gl_FragColor = vec4(fog3(col), 1.0);
}
#endif
