!!samps diffuse
#include "sys/defs.h"

//screen-space ambient occlusion, computed from a depth-only prepass of the opaque scene.
//s_diffuse is the prepass depth.
//e_glowmod = (a, b, radius) where view distance = b/(depth-a)
//e_colourident = (1/proj[0], 1/proj[5], strength, 1/texturewidth)
//m_model = the view's axes (right, up, forward), to turn bent normals into world space.
//output: r = occlusion, gba = world-space bent normal (the average unblocked direction) packed into 0-1, for directional occlusion.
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
#define YFLIP -1.0	//our vulkan projection flips y, so reconstructed 'up' points down there.

vec3 viewpos(vec2 t)
{
	float dist = e_glowmod.y / (texture2D(s_diffuse, t).r - e_glowmod.x);
	return vec3((t*2.0-1.0) * e_colourident.xy * dist, dist);
}

void main ()
{
	float d = texture2D(s_diffuse, tc).r;
	if (d >= 0.99999)
	{	//nothing was drawn here (sky, or past the far plane)
		gl_FragColor = vec4(1.0, 0.5, 0.5, 1.0);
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

	float radius = e_glowmod.z;
	float r2 = radius*radius;
	//how big the radius is on screen, capped so close-up surfaces don't thrash the texture cache.
	vec2 sr = (0.5*radius / p.z) / e_colourident.xy;
	sr *= min(1.0, 0.12 / max(sr.x, sr.y));

	//per-pixel rotation of the sampling spiral. the blur passes smooth out the noise.
	float ang0 = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));

	float occ = 0.0;
	vec3 blocked = vec3(0.0);
	for (int i = 0; i < NUMSAMPLES; i++)
	{
		float alpha = (float(i) + 0.5) / float(NUMSAMPLES);
		float ang = ang0 + alpha * (NUMTURNS * 6.2831853);
		vec3 v = viewpos(tc + vec2(cos(ang), sin(ang)) * (alpha * sr)) - p;
		float vv = dot(v, v);
		if (vv < r2)	//also rejects sky (infinite distance)
		{
			float il = inversesqrt(vv + 0.0001);
			float o = (1.0 - vv/r2) * max(dot(v, n) * il - 0.1, 0.0);
			occ += o;
			blocked += v * (o * il);	//which way the occluders are
		}
	}
	float ao = clamp(1.0 - e_colourident.z * occ * (4.0 / float(NUMSAMPLES)), 0.0, 1.0);

	//bent normal: lean away from the occluders, then rotate from view space to world space.
	vec3 bent = normalize(n - blocked * (4.0 / float(NUMSAMPLES)) + n * 0.0001);
	bent.y *= YFLIP;
	bent = normalize(m_model[0].xyz * bent.x + m_model[1].xyz * bent.y + m_model[2].xyz * bent.z);
	gl_FragColor = vec4(ao, bent * 0.5 + 0.5);
}
#endif
