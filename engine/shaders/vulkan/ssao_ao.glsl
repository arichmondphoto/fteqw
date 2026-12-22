!!samps diffuse
!!cvari r_ssao=0
!!cvarf r_ssdo_radius=48
!!cvarf r_ssdo_strength=1
#include "sys/defs.h"

//screen-space ambient occlusion, computed from a depth-only prepass of the opaque scene.
//s_diffuse is the prepass depth.
//e_glowmod = (a, b, radius) where view distance = b/(depth-a)
//e_colourident = (1/proj[0], 1/proj[5], strength, 1/texturewidth)	(radius+strength are the plain occlusion's)
//m_model = the view's axes (right, up, forward), to turn bent normals into world space.
//output: r = plain occlusion.
//        gba = (r_ssao 3) world-space bent normal (the average unblocked direction) scaled by how much the directional
//              occlusion darkens, packed into 0-1. zero length = unoccluded.
//drawn as a clip-space quad with st matching, so no flipping is needed in either api.

layout(location=0) varying vec2 tc;

#ifdef VERTEX_SHADER
void main ()
{
	tc = v_texcoord;
	gl_Position = vec4(v_position.xy, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT_SHADER
#define NUMSAMPLES 12
#define NUMTURNS 5.0
#define SCALE (4.0 / float(NUMSAMPLES))
#define SSDO_RADIUS cvar_r_ssdo_radius
#define SSDO_STRENGTH cvar_r_ssdo_strength
#define YFLIP -1.0	//our vulkan projection flips y, so reconstructed 'up' points down here.

vec3 viewpos(vec2 t)
{
	float dist = e_glowmod.y / (texture2D(s_diffuse, t).r - e_glowmod.x);
	return vec3((t*2.0-1.0) * e_colourident.xy * dist, dist);
}

//x = summed occlusion, yzw = view-space direction towards the occluders (weighted)
vec4 occlusion(vec3 p, vec3 n, float radius, float ang0)
{
	float r2 = radius*radius;
	//how big the radius is on screen, capped so close-up surfaces don't thrash the texture cache.
	vec2 sr = (0.5*radius / p.z) / e_colourident.xy;
	//far away, the whole radius is only a pixel or so across and all we'd get is shimmer. fade out before then.
	float fade = clamp((sr.x / e_colourident.w - 1.5) / 2.5, 0.0, 1.0);
	if (fade <= 0.0)
		return vec4(0.0);
	sr *= min(1.0, 0.12 / max(sr.x, sr.y));

	//step round the spiral by rotating a direction, which is much cheaper than a sin+cos for every sample.
	const float stp = NUMTURNS * 6.2831853 / float(NUMSAMPLES);
	vec2 rot = vec2(cos(stp), sin(stp));
	vec2 dir = vec2(cos(ang0 + 0.5*stp), sin(ang0 + 0.5*stp));

	vec4 r = vec4(0.0);
	for (int i = 0; i < NUMSAMPLES; i++)
	{
		float alpha = (float(i) + 0.5) / float(NUMSAMPLES);
		vec3 v = viewpos(tc + dir * (alpha * sr)) - p;
		dir = vec2(dir.x*rot.x - dir.y*rot.y, dir.x*rot.y + dir.y*rot.x);
		float vv = dot(v, v);
		if (vv < r2)	//also rejects sky (infinite distance)
		{
			float il = inversesqrt(vv + 0.0001);
			float o = (1.0 - vv/r2) * max(dot(v, n) * il - 0.1, 0.0);
			r.x += o;
			r.yzw += v * (o * il);
		}
	}
	return r * fade;
}

void main ()
{
	float d = texture2D(s_diffuse, tc).r;
	if (d >= 0.99999)
	{	//nothing was drawn here (sky, or past the far plane)
		gl_FragColor = vec4(1.0, 0.5, 0.5, 0.5);
		return;
	}
	vec3 p = viewpos(tc);

	//reconstruct the surface normal from neighbouring depths, picking the side that's on the same surface.
	vec2 tx = vec2(e_colourident.w, 0.0);
	vec2 ty = vec2(0.0, e_colourident.w * e_colourident.x / e_colourident.y);	//square pixels
	vec3 px1 = viewpos(tc + tx), px0 = viewpos(tc - tx);
	vec3 py1 = viewpos(tc + ty), py0 = viewpos(tc - ty);
	vec3 ddx = (abs(px1.z-p.z) < abs(p.z-px0.z))?(px1-p):(p-px0);
	vec3 ddy = (abs(py1.z-p.z) < abs(p.z-py0.z))?(py1-p):(p-py0);
	vec3 n = normalize(cross(ddx, ddy));
	if (dot(n, p) > 0.0)
		n = -n;	//face the viewer, whichever way the axes ended up.

	//per-pixel rotation of the sampling spiral. the blur passes smooth out the noise.
	float ang0 = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));

	vec4 plain = occlusion(p, n, e_glowmod.z, ang0);
	float ao = clamp(1.0 - e_colourident.z * plain.x * SCALE, 0.0, 1.0);

	vec3 dirocc = vec3(0.0);
	if (cvar_r_ssao >= 3)
	{
		//directional occlusion, with its own radius+strength. share the samples when the radii match.
		vec4 dir = plain;
		if (abs(SSDO_RADIUS - e_glowmod.z) >= 0.5)
			dir = occlusion(p, n, SSDO_RADIUS, ang0);
		float dao = clamp(1.0 - SSDO_STRENGTH * dir.x * SCALE, 0.0, 1.0);

		//bent normal: lean away from the occluders, then rotate from view space to world space.
		vec3 bent = normalize(n - dir.yzw * SCALE + n * 0.0001);
		bent.y *= YFLIP;
		bent = normalize(m_model[0].xyz * bent.x + m_model[1].xyz * bent.y + m_model[2].xyz * bent.z);
		dirocc = bent * (1.0 - dao);
	}
	gl_FragColor = vec4(ao, dirocc * 0.5 + 0.5);
}
#endif
