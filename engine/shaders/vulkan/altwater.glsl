!!permu FOG
!!cvarb r_fog_exp2=true
!!cvarb r_fog_linear=false
!!cvarf r_glsl_turbscale_reflect=1
!!cvarf r_glsl_turbscale_refract=1
!!cvarf gl_maxdist=8192
!!cvarf gl_mindist=4
!!samps volfog
!!samps normalmap diffuse specular upper lower 4
!!argb reflect=0		//s_t1 is a reflection instead of diffusemap
!!argf strength_refl=0.1	//0.1 = fairly gentle, 0.2 = big waves
!!argf strength_refr=0.1	//0.1 = fairly gentle, 0.2 = big waves
!!argf fresnel_exp=5.0	//water should be around 5
!!argf fresnel_range=1.0
!!argf fresnel_min=0.0
!!argf txscale1=0.2		//wave strength
!!argf txscale2=0.2		//wave strength
!!argb ripplemap=0		//s_t2 contains a ripplemap
!!arg3f tint_refr=0.7 0.8 0.7	//some colour value
!!arg3f tint_refl=1.0 1.0 1.0	//some colour value
!!argb depth=0			//s_t3 is a depth image
!!argb screen=0			//s_t0 is a copy of the screen, so already has fog
!!argb trace=0			//s_t1 and s_t3 are always a copy of the screen and its depth, s_specular is the surroundings and s_t2 their depth, s_upper+s_lower the previous ones
!!argb traced=0			//(just for the engine to know which one it is)
!!argf alpha=0			//blend in the alpha channel
!!arg3f fogtint=0.2 0.3 0.2 //tints as it gets deeper


#include "sys/defs.h"
#include "sys/fog.h"

layout(location=0) varying vec2 tc;
layout(location=1) varying vec4 tf;
layout(location=2) varying vec3 norm;
layout(location=3) varying vec3 eye;
#ifdef VERTEX_SHADER
void main (void)
{
	tc = v_texcoord.st;
	tf = ftetransform();
	norm = v_normal;
	eye = e_eyepos - v_position.xyz;
	gl_Position = tf;
	gl_Position.z += 0.004;	//a tiny bit further away (0.1% at any distance), so that see-through surfaces that are level with the water draw over it instead of fighting with it.
}
#endif
#ifdef FRAGMENT_SHADER
#define s_refract s_t0
#define s_reflect s_t1
#define s_ripplemap s_t2
#define s_refractdepth s_t3
#define s_scene s_t1
#define s_sidesdepth s_t2
#define s_scenedepth s_t3

//r_waterstyle 7: follows the reflected ray across the screen to see what it hits, instead of drawing the scene again.
float screendist(vec2 uv)
{	//how far away the scene is
	return w_water[2].y / (2.0*texture2D(s_scenedepth, uv).x - 1.0 + w_water[2].x);
}
vec2 screenpos(vec4 c)
{
	return w_water[1].xy + (c.xy/c.w*0.5+0.5)*w_water[1].zw;
}
vec4 toclip(vec4 p)
{
	vec4 c = m_modelviewproj * p;
	c.y *= -1.0;	//as ftetransform does
	return c;
}
//rgb, and how much to believe it
vec4 tracescreen(vec3 p, vec3 dir, vec2 wobble)
{
	const int STEPS = 32;
	vec4 a = toclip(vec4(p, 1.0)), d = toclip(vec4(dir, 0.0)), b;
	vec2 lo = w_water[1].xy, hi = w_water[1].xy+w_water[1].zw;
	vec2 uva, uvb, uvd, uv, hit = vec2(0.0), e;
	float len = 6000.0, end = 1.0, ia, ib, jitter, ps = 0.0, pw = a.w, s, w, sw, conf = 0.0, l, h, m, thick;
	bool found = false;
	if (d.w < 0.0)
		len = min(len, (a.w-4.0) / -d.w);	//don't go behind the viewer
	if (len <= 0.0)
		return vec4(0.0);
	b = a + d*len;
	uva = screenpos(a);
	uvb = screenpos(b);
	uvd = uvb - uva;
	//stop at the edges of the screen
	if (uvd.x > 0.0) end = min(end, (hi.x-uva.x)/uvd.x); else if (uvd.x < 0.0) end = min(end, (lo.x-uva.x)/uvd.x);
	if (uvd.y > 0.0) end = min(end, (hi.y-uva.y)/uvd.y); else if (uvd.y < 0.0) end = min(end, (lo.y-uva.y)/uvd.y);
	end = max(end, 0.0);
	ia = 1.0/a.w;
	ib = 1.0/b.w;
	jitter = 0.3 + 0.7*fract(52.9829189*fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
	for (int i = 0; i < STEPS; i++)
	{
		s = end*(float(i)+jitter)/float(STEPS);
		uv = mix(uva, uvb, s);
		w = 1.0/mix(ia, ib, s);
		sw = screendist(uv);
		if (w > sw && texture2D(s_scenedepth, uv).x < 0.999999)
		{	//it's gone behind something.
			thick = 24.0 + abs(w-pw)*1.5;
			if (w - sw < thick || min(w, pw) - sw < 16.0)
			{	//find where
				l = ps;
				h = s;
				for (int j = 0; j < 5; j++)
				{
					m = (l+h)*0.5;
					if (1.0/mix(ia, ib, m) > screendist(mix(uva, uvb, m)))
						h = m;
					else
						l = m;
				}
				uv = mix(uva, uvb, h);
				w = 1.0/mix(ia, ib, h);
				if (abs(w - screendist(uv)) < 16.0 + w*0.02)
				{
					hit = uv;
					found = true;
					break;
				}
			}
		}
		ps = s;
		pw = w;
	}
	if (!found && d.w > 0.0)
	{	//did it get all the way to the sky?
		uv = screenpos(d);
		if (uv.x > lo.x && uv.y > lo.y && uv.x < hi.x && uv.y < hi.y && texture2D(s_scenedepth, uv).x >= 0.999999)
		{
			hit = uv;
			found = true;
		}
	}
	if (found)
	{	//fade out towards the edges, so that things don't pop in and out.
		hit += wobble;
		e = (hit-lo)/w_water[1].zw;
		e = smoothstep(vec2(0.0), vec2(0.12), min(e, 1.0-e));
		conf = e.x*e.y;
	}
	return vec4(texture2D(s_scene, clamp(hit, lo, hi)).rgb, conf);
}
//where that direction is in a picture of the surroundings, and the depth of that side.
vec3 sidepos(vec3 v)
{
	vec3 a = abs(v);
	float side, m;
	vec2 t;
	if (a.x >= a.y && a.x >= a.z)	{m = a.x; side = (v.x>0.0)?0.0:1.0; t = vec2((v.x>0.0)?-v.z:v.z, -v.y);}
	else if (a.y >= a.z)			{m = a.y; side = (v.y>0.0)?2.0:3.0; t = vec2(v.x, (v.y>0.0)?v.z:-v.z);}
	else							{m = a.z; side = (v.z>0.0)?4.0:5.0; t = vec2((v.z>0.0)?v.x:-v.x, -v.y);}
	t = clamp(t/m*0.5+0.5, 0.5/w_water[3].w, 1.0-0.5/w_water[3].w);
	return vec3((vec2(mod(side, 3.0), floor(side/3.0)) + t) / vec2(3.0, 2.0), m);
}
vec3 surroundings(sampler2D pic, sampler2D depth, vec3 org, vec3 p, vec3 dir)
{
	//the picture's from somewhere else, so work out which bit of it the ray hits.
	vec3 o = p - org, v, s;
	float t = 256.0;
	for (int i = 0; i < 5; i++)
	{
		v = normalize(o + dir*t);
		s = sidepos(v);
		t = clamp(dot(v*min(w_water[4].y / (2.0*texture2D(depth, s.xy).x - 1.0 + w_water[4].x) / s.z, w_water[4].z) - o, dir), 1.0, w_water[4].z);
	}
	return texture2D(pic, sidepos(o + dir*t).xy).rgb;
}

void main (void)
{
	vec2 stc, ntc, vtc;
	vec3 n, refr, refl;
	float fres;
	float depth;
	stc = vtc = (1.0 + (tf.xy / tf.w)) * 0.5;
	//hack the texture coords slightly so that there are no obvious gaps
	float inwards = 1.5*sign(eye.z);	//in texels, towards the bottom of the screen for water seen from above. (the normals aren't always available)

	//apply q1-style warp, just for kicks
	ntc.s = tc.s + sin(tc.t+e_time)*0.125;
	ntc.t = tc.t + sin(tc.s+e_time)*0.125;

	//generate the two wave patterns from the normalmap
	n = (texture2D(s_normalmap, arg_txscale1*tc + vec2(e_time*0.1, 0.0)).xyz);
	n += (texture2D(s_normalmap, arg_txscale2*tc - vec2(0, e_time*0.097)).xyz);
	n -= 1.0 - 4.0/256.0;

	if (arg_ripplemap)
		n += texture2D(s_ripplemap, stc).rgb*3.0;
	n = normalize(n);

	//the fresnel term decides how transparent the water should be
	fres = pow(1.0-abs(dot(n, normalize(eye))), arg_fresnel_exp) * arg_fresnel_range + arg_fresnel_min;

	if (arg_depth)
	{
		float far = cvar_gl_maxdist;
		float near = cvar_gl_mindist;
		//get depth value at the surface
		float sdepth = gl_FragCoord.z;
		sdepth = (2.0*near) / (far + near - sdepth * (far - near));
		sdepth = mix(near, far, sdepth);

		//get depth value at the ground beyond the surface.
		float gdepth = texture2D(s_refractdepth, stc).x;
		gdepth = (2.0*near) / (far + near - gdepth * (far - near));
		if (gdepth >= 0.5)
		{
			gdepth = sdepth;
			depth = 0.0;
		}
		else
		{
			gdepth = mix(near, far, gdepth);
			depth = gdepth - sdepth;
		}

		//reduce the normals in shallow water (near walls, reduces the pain of linear sampling)
		if (depth < 100.0)
			n *= depth/100.0;
	}
	else
		depth = 1.0; 


	//refraction image (and water fog, if possible)
	if (arg_screen)
		stc = gl_FragCoord.xy / vec2(textureSize(s_refract, 0)) - vec2(0.0, inwards/float(textureSize(s_refract, 0).y));	//(it's of the whole window. and there aren't any gaps in it.)
	refr = texture2D(s_refract, stc + vec2(0.0, inwards/float(textureSize(s_refract, 0).y)) + n.st*arg_strength_refr*cvar_r_glsl_turbscale_refract).rgb * arg_tint_refr;
	if (arg_depth)
		refr = mix(refr, arg_fogtint, min(depth/4096.0, 1.0));

	//what's underwater is drawn without any fog, so give it the surface's. (this handles lit fog too)
	if (!arg_screen)
		refr = fog3(refr);

	//reflection/diffuse
	if (arg_trace)
	{
		vec3 p = e_eyepos - eye, wn = w_water[0].xyz;
		vec3 dir = reflect(-normalize(eye), wn);
		vec2 wobble = n.st*arg_strength_refl*cvar_r_glsl_turbscale_reflect;
		vec4 hit = vec4(0.0);
		vec3 bent = normalize(dir + ((abs(wn.z) > 0.7)?vec3(wobble, 0.0):vec3(0.0, wobble))*2.0);
		float worthit = w_water[2].z * smoothstep(0.06, 0.12, fres);	//looking straight down, there's hardly any reflection.
		if (worthit > 0.0)
			hit = tracescreen(p + wn*0.5, dir, -wobble);
		refl = fog3(texture2D(s_diffuse, ntc).xyz);
		if (w_water[2].w > 0.0)
		{
			vec3 wp = (m_model*vec4(p, 1.0)).xyz;
			vec3 around = surroundings(s_specular, s_sidesdepth, w_water[3].xyz, wp, bent);
			if (w_water[5].w < 1.0)	//fading from one to another
				around = mix(surroundings(s_upper, s_lower, w_water[5].xyz, wp, bent), around, w_water[5].w);
			refl = mix(refl, around, w_water[2].w);
		}
		refl = mix(refl, hit.rgb, hit.a*worthit) * arg_tint_refl;
	}
	else if (arg_reflect)	//(this has its own fog already)
		refl = texture2D(s_reflect, vtc + vec2(0.0, inwards/float(textureSize(s_reflect, 0).y)) - n.st*arg_strength_refl*cvar_r_glsl_turbscale_reflect).rgb * arg_tint_refl;
	else
		refl = fog3(texture2D(s_diffuse, ntc).xyz);

	//FIXME: add specular tints

	//interplate by fresnel
	refr = mix(refr, refl, fres);

	if (arg_alpha != 0)
	{
		vec4 ts = texture2D(s_diffuse, ntc);
		refr = mix(refr, fog3(ts.rgb), arg_alpha*ts.a);
	}

	//done
	gl_FragColor = vec4(refr, 1.0);
}
#endif
