!!cvardf r_glsl_turbscale_reflect=1	//simpler scaler
!!cvardf r_glsl_turbscale_refract=1	//simpler scaler
!!samps diffuse normalmap
!!samps				refract=0	//always present
!!samps =REFLECT	reflect=1
!!samps =RIPPLEMAP	ripplemap=2
!!samps =DEPTH 		refractdepth=3
!!samps =TRACE		specular upper lower scene=1 sidesdepth=2 scenedepth=3
!!samps =MODELS		fullbright reflectmask
!!permu FOG

#include "sys/defs.h"

//modifier: REFLECT		(s_t2 is a reflection instead of diffusemap)
//modifier: STRENGTH_REFL	(distortion strength - 0.1 = fairly gentle, 0.2 = big waves)
//modifier: STRENGTH_REFL	(distortion strength - 0.1 = fairly gentle, 0.2 = big waves)
//modifier: FRESNEL_EXP	(5=water)
//modifier: TXSCALE		(wave size - 0.2)
//modifier: RIPPLEMAP		(s_t3 contains a ripplemap
//modifier: TINT_REFR		(some colour value)
//modifier: TINT_REFL		(some colour value)
//modifier: ALPHA		(mix in the normal water texture over the top)
//modifier: USEMODS		(use single-texture scrolling via tcmods - note, also forces the engine to actually use tcmod etc)

//a few notes on DP compat:
//'dpwater' makes numerous assumptions about DP internals
//by default there is a single pass that uses the pass's normal tcmods
//the fresnel has a user-supplied min+max rather than an exponent
//both parts are tinted individually
//if alpha is enabled, the regular water texture is blended over the top, again using the same crappy tcmods...

//legacy crap
#ifndef FRESNEL
#define FRESNEL 5.0
#endif
#ifndef TINT
#define TINT 0.7,0.8,0.7
#endif
#ifndef STRENGTH
#define STRENGTH 0.1
#endif
#ifndef TXSCALE
#define TXSCALE 0.2
#endif

//current values (referring to legacy defaults where needed)
#ifndef FRESNEL_EXP
#define FRESNEL_EXP 5.0
#endif
#ifndef FRESNEL_MIN
#define FRESNEL_MIN 0.0
#endif
#ifndef FRESNEL_RANGE
#define FRESNEL_RANGE 1.0
#endif
#ifndef STRENGTH_REFL
#define STRENGTH_REFL STRENGTH
#endif
#ifndef STRENGTH_REFR
#define STRENGTH_REFR STRENGTH
#endif
#ifndef TXSCALE1
#define TXSCALE1 TXSCALE
#endif
#ifndef TXSCALE2
#define TXSCALE2 TXSCALE
#endif
#ifndef TINT_REFR
#define TINT_REFR TINT
#endif
#ifndef TINT_REFL
#define TINT_REFL 1.0,1.0,1.0
#endif
#ifndef FOGTINT
#define FOGTINT 0.2,0.3,0.2
#endif

varying vec2 tc;
varying vec4 tf;
varying vec3 norm;
varying vec3 eye;
#ifdef VERTEX_SHADER
void main (void)
{
	tc = v_texcoord.st;
	tf = ftetransform();
	norm = v_normal;
	eye = e_eyepos - v_position.xyz;
	gl_Position = ftetransform();
	gl_Position.z += 0.004;	//a tiny bit further away (0.1% at any distance), so that see-through surfaces that are level with the water draw over it instead of fighting with it.
}
#endif
#ifdef FRAGMENT_SHADER
#include "sys/fog.h"

#ifdef TRACE
uniform vec4 w_water[8];	//the surface's plane; where the view is in the copy of the screen; projection z scale+bias, whether there's depth, strength of the surroundings;
							//where they're from, size of each side; their projection z scale+bias, far; where the ones it's fading from are from, how much of the new ones;
							//for getting distances from the reflected models' depth; size of that image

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
	vec4 c = m_modelviewprojection * p;
	return c;
}
//rgb, and how much to believe it
float hitdist = 1.0e6;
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
					hitdist = len * h*ib/mix(ia, ib, h);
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
//rgb, and how far away it is
vec4 surroundings(sampler2D pic, sampler2D depth, vec3 org, vec3 p, vec3 dir)
{
	//the picture's from somewhere else, so follow the ray to see which bit of it gets hit.
	vec3 o = p - org, s;
	float l = 0.0, h = w_water[4].z, t = 8.0, m, behind;
	for (int i = 0; i < 14; i++)
	{
		s = sidepos(o + dir*t);
		behind = s.z - w_water[4].y / (2.0*texture2D(depth, s.xy).x - 1.0 + w_water[4].x);
		if (behind > 0.0 && behind < 32.0+(t-l)*1.5)
		{	//gone past something. (not just hidden by something nearer)
			h = t;
			break;
		}
		l = t;
		t *= 1.6;
	}
	if (h < w_water[4].z)
	{
		for (int i = 0; i < 5; i++)
		{
			m = (l+h)*0.5;
			s = sidepos(o + dir*m);
			if (s.z > w_water[4].y / (2.0*texture2D(depth, s.xy).x - 1.0 + w_water[4].x))
				h = m;
			else
				l = m;
		}
	}
	return vec4(texture2D(pic, sidepos(o + dir*h).xy).rgb, h);
}
#ifdef MODELS
//the models that are reflected, which get drawn separately. mixes them into some of the reflection, dist is how far away that part of it is.
vec3 modelcolor;
float modelcover, modeldist;
void findmodels(vec2 uv, float surfacedist, float eyedist)
{
	vec2 size = w_water[7].xy, t = uv*size - 0.5, f = fract(t), ndc = uv*2.0-1.0;
	vec4 d, m;
	float a = dot(w_water[6].xyz, vec3(ndc, 1.0)), z;
	t = (floor(t)+0.5)/size;
	d.x = texture2D(s_reflectmask, t).x;
	d.y = texture2D(s_reflectmask, t + vec2(1.0/size.x, 0.0)).x;
	d.z = texture2D(s_reflectmask, t + vec2(0.0, 1.0/size.y)).x;
	d.w = texture2D(s_reflectmask, t + vec2(1.0, 1.0)/size).x;
	//there's something wherever the depth isn't still clear. this matches how the color gets filtered.
	m = vec4(lessThan(d, vec4(1.0)));
	m *= vec4((1.0-f.x)*(1.0-f.y), f.x*(1.0-f.y), (1.0-f.x)*f.y, f.x*f.y);
	modelcover = m.x+m.y+m.z+m.w;
	modelcolor = (modelcover > 0.0)?texture2D(s_fullbright, uv).rgb:vec3(0.0);
	z = min(min(d.x, d.y), min(d.z, d.w));
	modeldist = w_water[6].w / (2.0*z - 1.0 - a);	//from the reflected eye
	modeldist = eyedist * (modeldist/surfacedist - 1.0);	//from the surface
}
vec3 addmodels(vec3 c, float dist)
{	//neither distance is exact, so be a little generous.
	float slack = 24.0 + dist*0.1;
	float see = 1.0 - smoothstep(dist+slack, dist+slack*1.5, modeldist);
	return c*(1.0 - modelcover*see) + modelcolor*see;
}
#endif
#endif


void main (void)
{
	vec2 stc;	//screen tex coords
	vec2 ntc;	//normalmap/diffuse tex coords
	vec3 n, refr, refl;
	float fres;
	float depth;
	stc = (1.0 + (tf.xy / tf.w)) * 0.5;
	//hack the texture coords slightly so that there are less obvious gaps
	stc.t -= 3.0*sign(eye.z)/1080.0;	//(towards the bottom of the screen for water seen from above. the normals aren't always available)

#if 0//def USEMODS
	ntc = tc;
	n = texture2D(s_normalmap, ntc).xyz - 0.5;
#else
	//apply q1-style warp, just for kicks
	ntc = tc + sin(tc.ts+e_time)*0.125;

	//generate the two wave patterns from the normalmap
	n = (texture2D(s_normalmap, vec2(TXSCALE1)*tc + vec2(e_time*0.1, 0.0)).xyz);
	n += (texture2D(s_normalmap, vec2(TXSCALE2)*tc - vec2(0, e_time*0.097)).xyz);
	n -= 1.0 - 4.0/256.0;
#endif

#ifdef RIPPLEMAP
	n += texture2D(s_ripplemap, stc).rgb*3.0;
#endif
	n = normalize(n);

	//the fresnel term decides how transparent the water should be
	fres = pow(1.0-abs(dot(n, normalize(eye))), float(FRESNEL_EXP)) * float(FRESNEL_RANGE) + float(FRESNEL_MIN);

#ifdef DEPTH
	float far = #include "cvar/gl_maxdist";
	float near = #include "cvar/gl_mindist";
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
#else
	depth = 1.0;
#endif 


	//refraction image (and water fog, if possible)
	refr = texture2D(s_refract, stc + n.st*float(STRENGTH_REFR)*float(r_glsl_turbscale_refract)).rgb * vec3(TINT_REFR);
#ifdef DEPTH
	refr = mix(refr, vec3(FOGTINT), min(depth/4096.0, 1.0));
#endif

	//what's underwater is drawn without any fog, so give it the surface's.
#ifndef SCREEN	//(unless it's a copy of the screen, which already has fog)
	refr = fog3(refr);
#endif

	//reflection/diffuse
#ifdef TRACE
	{
		vec3 p = e_eyepos - eye, wn = w_water[0].xyz;
		vec3 dir = reflect(-normalize(eye), wn);
		vec2 wobble = n.st*float(STRENGTH_REFL)*float(r_glsl_turbscale_reflect);
		vec4 hit = vec4(0.0);
		vec3 bent = normalize(dir + ((abs(wn.z) > 0.7)?vec3(wobble, 0.0):vec3(0.0, wobble))*2.0);
		float worthit = w_water[2].z * smoothstep(0.06, 0.12, fres);	//looking straight down, there's hardly any reflection.
		if (worthit > 0.0)
			hit = tracescreen(p + wn*0.5, dir, -wobble);
		refl = fog3(texture2D(s_diffuse, ntc).xyz);
#ifdef MODELS
		findmodels(stc - wobble, tf.w, length(eye));
#endif
#ifdef MODELS
		refl = addmodels(refl, 1.0e6);
#endif
		if (w_water[2].w > 0.0 && hit.a*worthit < 0.99)
		{
			vec3 wp = (m_model*vec4(p, 1.0)).xyz;
			vec4 around = surroundings(s_specular, s_sidesdepth, w_water[3].xyz, wp, bent);
#ifdef MODELS
			around.rgb = addmodels(around.rgb, around.a);
#endif
			if (w_water[5].w < 1.0)	//fading from one to another
			{
				vec4 old = surroundings(s_upper, s_lower, w_water[5].xyz, wp, bent);
#ifdef MODELS
				old.rgb = addmodels(old.rgb, old.a);
#endif
				around = mix(old, around, w_water[5].w);
			}
			refl = mix(refl, around.rgb, w_water[2].w);
		}
#ifdef MODELS
		hit.rgb = addmodels(hit.rgb, hitdist);
#endif
		refl = mix(refl, hit.rgb, hit.a*worthit) * vec3(TINT_REFL);
	}
#elif defined(REFLECT)	//(this has its own fog already)
	refl = texture2D(s_reflect, stc - n.st*float(STRENGTH_REFL)*float(r_glsl_turbscale_reflect)).rgb * vec3(TINT_REFL);
#else
	refl = fog3(texture2D(s_diffuse, ntc).xyz * vec3(TINT_REFL));
#endif
	//interplate by fresnel
	refr = mix(refr, refl, fres);





#ifdef ALPHA
	vec4 ts = texture2D(s_diffuse, ntc);
	refr = mix(refr, fog3(ts.rgb), float(ALPHA)*ts.a);
#endif

	//done
	gl_FragColor = vec4(refr, 1.0);
}
#endif
