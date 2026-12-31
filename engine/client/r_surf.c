/*
Copyright (C) 1996-1997 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// r_surf.c: surface-related refresh code

#include "quakedef.h"
#ifndef SERVERONLY
#include "glquake.h"
#include "shader.h"
#include "renderque.h"
#include "com_mesh.h"
#include <math.h>

#if (defined(GLQUAKE) || defined(VKQUAKE)) && defined(MULTITHREAD)
#define THREADEDWORLD
int webo_blocklightmapupdates;	//0 no webo, &1=using threadedworld, &2=already uploaded. so update when !=3
#else
#define webo_blocklightmapupdates 0
#endif
#ifdef BEF_PUSHDEPTH
qboolean r_pushdepth;
#endif
qboolean r_dlightlightmaps; //updated each frame, says whether to do lightmap hack dlights.

extern cvar_t		r_ambient;

model_t				*currentmodel;

static size_t		maxblocksize;
static vec3_t		*blocknormals;
static unsigned		*blocklights;

lightmapinfo_t **lightmap;
int numlightmaps;
extern const float rgb9e5tab[32];

extern cvar_t r_stains;
extern cvar_t r_loadlits;
extern cvar_t r_stainfadetime;
extern cvar_t r_stainfadeammount;
extern cvar_t r_lightmap_nearest;
extern cvar_t r_lightmap_format;

double r_loaderstalltime;

extern int r_dlightframecount;

static void Surf_FreeLightmap(lightmapinfo_t *lm);

static int lightmap_shift;
int Surf_LightmapShift (model_t *model)
{
	extern cvar_t gl_overbright_all, gl_overbright;

	if (gl_overbright_all.ival || (model->engineflags & MDLF_NEEDOVERBRIGHT))
		lightmap_shift = bound(0, gl_overbright.ival, 2);
	else
		lightmap_shift = 0;
	return lightmap_shift;
}

void QDECL Surf_RebuildLightmap_Callback (struct cvar_s *var, char *oldvalue)
{
	Mod_RebuildLightmaps();
}

//radius, x y z, r g b
void Surf_StainSurf (model_t *mod, msurface_t *surf, float *parms)
{
	int			sd, td;
	float		dist, rad, minlight;
	float change;
	vec3_t		impact, local;
	int			s, t;
	int			i;
	int			smax, tmax;
	float amm;
	int lim;
	vec4_t	*lmvecs;
	float	*lmvecscale;
	stmap *stainbase;
	lightmapinfo_t *lm;

	lim = 255 - (r_stains.value*255);

#define stain(x)							\
	change = stainbase[(s)*3+x] + amm*parms[4+x];	\
	stainbase[(s)*3+x] = bound(lim, change, 255);

	if (surf->lightmaptexturenums[0] < 0)
		return;
	lm = lightmap[surf->lightmaptexturenums[0]];

	smax = (surf->extents[0]>>surf->lmshift)+1;
	tmax = (surf->extents[1]>>surf->lmshift)+1;
	if (mod->facelmvecs)
		lmvecs = mod->facelmvecs[surf-mod->surfaces].lmvecs, lmvecscale = mod->facelmvecs[surf-mod->surfaces].lmvecscale;
	else
		lmvecs = surf->texinfo->vecs, lmvecscale = surf->texinfo->vecscale;

	stainbase = lm->stainmaps;
	stainbase += (surf->light_t[0] * lm->width + surf->light_s[0]) * 3;

	rad = *parms;
	dist = DotProduct ((parms+1), surf->plane->normal) - surf->plane->dist;
	rad -= fabs(dist);
	minlight = 0;
	if (rad < minlight)	//not hit
		return;
	minlight = rad - minlight;

	for (i=0 ; i<3 ; i++)
	{
		impact[i] = (parms+1)[i] - surf->plane->normal[i]*dist;
	}

	local[0] = DotProduct (impact, lmvecs[0]) + lmvecs[0][3];
	local[1] = DotProduct (impact, lmvecs[1]) + lmvecs[1][3];

	local[0] -= surf->texturemins[0];
	local[1] -= surf->texturemins[1];

	for (t = 0 ; t<tmax ; t++)
	{
		td = (local[1] - (t<<surf->lmshift))*lmvecscale[1];
		if (td < 0)
			td = -td;
		for (s=0 ; s<smax ; s++)
		{
			sd = (local[0] - (s<<surf->lmshift))*lmvecscale[0];
			if (sd < 0)
				sd = -sd;
			if (sd > td)
				dist = sd + (td>>1);
			else
				dist = td + (sd>>1);
			if (dist < minlight)
			{
				amm = (rad - dist);
				stain(0);
				stain(1);
				stain(2);

				surf->stained = true;
			}
		}
		stainbase += 3*lm->width;
	}

	if (surf->stained)
		surf->cached_dlight=-1;
}

//combination of R_AddDynamicLights and R_MarkLights
/*
static void Surf_StainNode (mnode_t *node, float *parms)
{
	mplane_t	*splitplane;
	float		dist;
	msurface_t	*surf;
	int			i;

	if (node->contents < 0)
		return;

	splitplane = node->plane;
	dist = DotProduct ((parms+1), splitplane->normal) - splitplane->dist;

	if (dist > (*parms))
	{
		Surf_StainNode (node->children[0], parms);
		return;
	}
	if (dist < (-*parms))
	{
		Surf_StainNode (node->children[1], parms);
		return;
	}

// mark the polygons
	surf = cl.worldmodel->surfaces + node->firstsurface;
	for (i=0 ; i<node->numsurfaces ; i++, surf++)
	{
		if (surf->flags&~(SURF_DONTWARP|SURF_PLANEBACK))
			continue;
		Surf_StainSurf(surf, parms);
	}

	Surf_StainNode (node->children[0], parms);
	Surf_StainNode (node->children[1], parms);
}
*/

void Surf_AddStain(vec3_t org, float red, float green, float blue, float radius)
{
	physent_t *pe;
	int i;

	float parms[7];
	if (!cl.worldmodel || cl.worldmodel->loadstate != MLS_LOADED || r_stains.value <= 0)
		return;
	parms[0] = radius;
	parms[1] = org[0];
	parms[2] = org[1];
	parms[3] = org[2];
	parms[4] = red;
	parms[5] = green;
	parms[6] = blue;


	cl.worldmodel->funcs.StainNode(cl.worldmodel, parms);

	//now stain inline bsp models other than world.

	for (i=1 ; i< pmove.numphysent ; i++)	//0 is world...
	{
		pe = &pmove.physents[i];
		if (pe->model && pe->model->surfaces == cl.worldmodel->surfaces && pe->model->loadstate == MLS_LOADED)
		{
			parms[1] = org[0] - pe->origin[0];
			parms[2] = org[1] - pe->origin[1];
			parms[3] = org[2] - pe->origin[2];

			if (pe->angles[0] || pe->angles[1] || pe->angles[2])
			{
				vec3_t f, r, u, temp;
				AngleVectors(pe->angles, f, r, u);
				VectorCopy((parms+1), temp);
				parms[1] = DotProduct(temp, f);
				parms[2] = -DotProduct(temp, r);
				parms[3] = DotProduct(temp, u);
			}


			pe->model->funcs.StainNode(pe->model, parms);
		}
	}
}

void Surf_WipeStains(void)
{
	int i;
	for (i = 0; i < numlightmaps; i++)
	{
		if (!lightmap[i])
			break;
		if (lightmap[i]->stainmaps)
			memset(lightmap[i]->stainmaps, 255, lightmap[i]->width*lightmap[i]->height*3*sizeof(stmap));
	}
}

void Surf_LessenStains(void)
{
	int i;
	msurface_t	*surf;

	int			smax, tmax;
	int			s, t;
	stmap *stain;
	int stride;
	int ammount;
	int limit;
	lightmapinfo_t *lm;

	static float time;

	if (!r_stains.value || !r_stainfadeammount.value)
		return;

	time += host_frametime;
	if (time < r_stainfadetime.value)
		return;
	time-=r_stainfadetime.value;

	ammount = r_stainfadeammount.value;
	limit = 255 - ammount;

	surf = cl.worldmodel->surfaces;
	for (i=0 ; i<cl.worldmodel->numsurfaces ; i++, surf++)
	{
		if (surf->stained)
		{
			lm = lightmap[surf->lightmaptexturenums[0]];

			surf->cached_dlight=-1;//nice hack here...

			smax = (surf->extents[0]>>surf->lmshift)+1;
			tmax = (surf->extents[1]>>surf->lmshift)+1;

			stain = lm->stainmaps;
			stain += (surf->light_t[0] * lm->width + surf->light_s[0]) * 3;

			stride = (lm->width-smax)*3;

			surf->stained = false;

			smax*=3;

			for (t = 0 ; t<tmax ; t++, stain+=stride)
			{
				for (s=0 ; s<smax ; s++)
				{
					if (*stain < limit)	//eventually decay to 255
					{
						*stain += ammount;
						surf->stained=true;
					}
					else	//reset to 255
						*stain = 255;

					stain++;
				}
			}
		}
	}
}

/*
===============
R_AddDynamicLights
===============
*/
static void Surf_AddDynamicLights_Lum (msurface_t *surf)
{
	size_t		lnum;
	int			sd, td;
	float		dist, rad, minlight;
	vec3_t		impact, local;
	int			s, t;
	int			i;
	int			smax, tmax;
	float l;
	unsigned	*bl;
	vec4_t		*lmvecs;
	float		*lmvecscale;

	smax = (surf->extents[0]>>surf->lmshift)+1;
	tmax = (surf->extents[1]>>surf->lmshift)+1;
	if (currentmodel->facelmvecs)
		lmvecs = currentmodel->facelmvecs[surf-currentmodel->surfaces].lmvecs, lmvecscale = currentmodel->facelmvecs[surf-currentmodel->surfaces].lmvecscale;
	else
		lmvecs = surf->texinfo->vecs, lmvecscale = surf->texinfo->vecscale;
	for (lnum=rtlights_first; lnum<RTL_FIRST; lnum++)
	{
		if ( !(surf->dlightbits & ((dlightbitmask_t)1u<<lnum) ) )
			continue;		// not lit by this light

		if (!(cl_dlights[lnum].flags & LFLAG_LIGHTMAP))
			continue;

		rad = cl_dlights[lnum].radius;
		dist = DotProduct (cl_dlights[lnum].origin, surf->plane->normal) -
				surf->plane->dist;
		rad -= fabs(dist);
		minlight = cl_dlights[lnum].minlight;
		if (rad < minlight)
			continue;
		minlight = rad - minlight;

		for (i=0 ; i<3 ; i++)
		{
			impact[i] = cl_dlights[lnum].origin[i] -
					surf->plane->normal[i]*dist;
		}

		local[0] = DotProduct (impact, lmvecs[0]) + lmvecs[0][3];
		local[1] = DotProduct (impact, lmvecs[1]) + lmvecs[1][3];

		local[0] -= surf->texturemins[0];
		local[1] -= surf->texturemins[1];

		l = 256*(cl_dlights[lnum].color[0]*NTSC_RED + cl_dlights[lnum].color[1]*NTSC_GREEN + cl_dlights[lnum].color[2]*NTSC_BLUE);

		bl = blocklights;
		for (t = 0 ; t<tmax ; t++)
		{
			td = (local[1] - (t<<surf->lmshift))*lmvecscale[1];
			if (td < 0)
				td = -td;
			for (s=0 ; s<smax ; s++)
			{
				sd = (local[0] - (s<<surf->lmshift))*lmvecscale[0];
				if (sd < 0)
					sd = -sd;
				if (sd > td)
					dist = sd + (td>>1);
				else
					dist = td + (sd>>1);
				if (dist < minlight)
					bl[0] += (rad - dist)*l;
				bl++;
			}
		}
	}
}

/*
static void Surf_AddDynamicLightNorms (msurface_t *surf)
{
	int			lnum;
	int			sd, td;
	float		dist, rad, minlight;
	vec3_t		impact, local;
	int			s, t;
	int			i;
	int			smax, tmax;
	vec4_t		*lmvecs;
	float		*lmvecscale;
	float a;

	smax = (surf->extents[0]>>4)+1;
	tmax = (surf->extents[1]>>4)+1;
	tex = surf->texinfo;

	for (lnum=rtlights_first; lnum<RTL_FIRST; lnum++)
	{
		if ( !(surf->dlightbits & ((dlightbitmask_t)1u<<lnum) ) )
			continue;		// not lit by this light

		if (!(cl_dlights[lnum].flags & LFLAG_ALLOW_LMHACK))
			continue;

		rad = cl_dlights[lnum].radius;
		dist = DotProduct (cl_dlights[lnum].origin, surf->plane->normal) -
				surf->plane->dist;
		rad -= fabs(dist);
		minlight = cl_dlights[lnum].minlight;
		if (rad < minlight)
			continue;
		minlight = rad - minlight;

		for (i=0 ; i<3 ; i++)
		{
			impact[i] = cl_dlights[lnum].origin[i] -
					surf->plane->normal[i]*dist;
		}

		local[0] = DotProduct (impact, lmvecs[0]) + lmvecs[0][3];
		local[1] = DotProduct (impact, lmvecs[1]) + lmvecs[1][3];

		local[0] -= surf->texturemins[0];
		local[1] -= surf->texturemins[1];

		a = 256*(cl_dlights[lnum].color[0]*NTSC_RED + cl_dlights[lnum].color[1]*NTSC_GREEN + cl_dlights[lnum].color[2]*NTSC_BLUE);

		for (t = 0 ; t<tmax ; t++)
		{
			td = (local[1] - t*surf->lmscale)*lmvecscale[1];
			if (td < 0)
				td = -td;
			for (s=0 ; s<smax ; s++)
			{
				sd = (local[0] - s*surf->lmscale)*lmvecscale[0];
				if (sd < 0)
					sd = -sd;
				if (sd > td)
					dist = sd + (td>>1);
				else
					dist = td + (sd>>1);
				if (dist < minlight)
				{
//					blocknormals[t*smax + s][0] -= (rad - dist)*(impact[0]-local[0])/8192.0;
//					blocknormals[t*smax + s][1] -= (rad - dist)*(impact[1]-local[1])/8192.0;
					blocknormals[t*smax + s][2] += 0.5*blocknormals[t*smax + s][2]*(rad - dist)/256;
				}
			}
		}
	}
}
*/

#ifdef PEXT_LIGHTSTYLECOL
static void Surf_AddDynamicLights_RGB (msurface_t *surf)
{
	int			lnum;
	float		sd, td;
	float		dist, rad, minlight;
	vec3_t		impact;
	vec2_t		local;
	int			s, t;
	int			i;
	int			smax, tmax;
	vec4_t		*lmvecs;
	float		*lmvecscale;
//	float temp;
	float r, g, b;
	unsigned	*bl;
	vec3_t lightofs;

	smax = (surf->extents[0]>>surf->lmshift)+1;
	tmax = (surf->extents[1]>>surf->lmshift)+1;
	if (currentmodel->facelmvecs)
		lmvecs = currentmodel->facelmvecs[surf-currentmodel->surfaces].lmvecs, lmvecscale = currentmodel->facelmvecs[surf-currentmodel->surfaces].lmvecscale;
	else
		lmvecs = surf->texinfo->vecs, lmvecscale = surf->texinfo->vecscale;

	for (lnum=rtlights_first; lnum<RTL_FIRST; lnum++)
	{
		if ( !(surf->dlightbits & ((dlightbitmask_t)1u<<lnum) ) )
			continue;		// not lit by this light

		rad = cl_dlights[lnum].radius;
		VectorSubtract(cl_dlights[lnum].origin, currententity->origin, lightofs);
		//FIXME: transform by currententity->axis
		dist = DotProduct (lightofs, surf->plane->normal) - surf->plane->dist;
		rad -= fabs(dist);
		minlight = cl_dlights[lnum].minlight;
		if (rad < minlight)
			continue;
		minlight = rad - minlight;

		for (i=0 ; i<3 ; i++)
		{
			impact[i] = lightofs[i] -
					surf->plane->normal[i]*dist;
		}

		local[0] = DotProduct (impact, lmvecs[0]) + lmvecs[0][3];
		local[1] = DotProduct (impact, lmvecs[1]) + lmvecs[1][3];

		local[0] -= surf->texturemins[0];
		local[1] -= surf->texturemins[1];


		if (r_dynamic.ival == 2)
			r = g = b = 256;
		else
		{
			r = cl_dlights[lnum].color[0]*128;
			g = cl_dlights[lnum].color[1]*128;
			b = cl_dlights[lnum].color[2]*128;
		}

		bl = blocklights;
		if (r < 0 || g < 0 || b < 0)
		{
			for (t = 0 ; t<tmax ; t++)
			{
				td = (local[1] - (t<<surf->lmshift))*lmvecscale[1];
				if (td < 0)
					td = -td;
				for (s=0 ; s<smax ; s++)
				{
					sd = (local[0] - (s<<surf->lmshift))*lmvecscale[0];
					if (sd < 0)
						sd = -sd;
					if (sd > td)
						dist = sd + td*0.5;
					else
						dist = td + sd*0.5;
					if (dist < minlight)
					{
						i = bl[0] + (rad - dist)*r;
						bl[0] = (i<0)?0:i;
						i = bl[1] + (rad - dist)*g;
						bl[1] = (i<0)?0:i;
						i = bl[2] + (rad - dist)*b;
						bl[2] = (i<0)?0:i;
					}
					bl += 3;
				}
			}
		}
		else
		{
			for (t = 0 ; t<tmax ; t++)
			{
				td = (local[1] - (t<<surf->lmshift))*lmvecscale[1];
				if (td < 0)
					td = -td;
				for (s=0 ; s<smax ; s++)
				{
					sd = (local[0] - (s<<surf->lmshift))*lmvecscale[0];
					if (sd < 0)
						sd = -sd;
					if (sd > td)
						dist = sd + td*0.5;
					else
						dist = td + sd*0.5;
					if (dist < minlight)
					{
						bl[0] += (rad - dist)*r;
						bl[1] += (rad - dist)*g;
						bl[2] += (rad - dist)*b;
					}
					bl += 3;
				}
			}
		}
	}
}
#endif



//says which bit of the lightmap needs uploading.
static void Surf_LightmapChanged(lightmapinfo_t *lm, int s, int t, int w, int h)
{
	glRect_t *r = &lm->rectchange;
	int x, y;
	r->l = min(r->l, s);
	r->t = min(r->t, t);
	r->r = max(r->r, s+w);
	r->b = max(r->b, t+h);
	if (s+w <= LMBLOCK_SIZE_MAX && t+h <= LMBLOCK_SIZE_MAX)
		for (y = t/LMDIRTY_SIZE; y <= (t+h-1)/LMDIRTY_SIZE; y++)
			for (x = s/LMDIRTY_SIZE; x <= (s+w-1)/LMDIRTY_SIZE; x++)
				lm->dirtyblocks[y][x>>5] |= 1u<<(x&31);
	lm->modified = true;
}
static void Surf_BuildDeluxMap (model_t *wmodel, msurface_t *surf, qbyte *dest, lightmapinfo_t *lm, vec3_t *blocknormals)
{
	int			smax, tmax;
	int			i, j, size;
	qbyte		*lightmap;
	qbyte		*deluxmap;
	unsigned	scale;
	int			maps;
	float intensity;
	vec_t		*bnorm;
	vec3_t temp;

	int stride;

	if (!dest)
		return;

	smax = (surf->extents[0]>>surf->lmshift)+1;
	tmax = (surf->extents[1]>>surf->lmshift)+1;
	size = smax*tmax;
	lightmap = surf->samples;

	// set to full bright if no light data
	if (!wmodel->deluxdata)
	{
		for (i=0 ; i<size ; i++)
		{
			blocknormals[i][0] = 0.9;//surf->orientation[2][0];
			blocknormals[i][1] = 0.8;//surf->orientation[2][1];
			blocknormals[i][2] = 1;//surf->orientation[2][2];
		}
		goto store;
	}

// clear to no light
	for (i=0 ; i<size ; i++)
	{
		blocknormals[i][0] = 0;
		blocknormals[i][1] = 0;
		blocknormals[i][2] = 0;
	}

// add all the lightmaps
	if (lightmap)
	{
		switch(wmodel->lightmaps.fmt)
		{
		case LM_E5BGR9:
			deluxmap = ((surf->samples - wmodel->lightdata)/4)*3 + wmodel->deluxdata;
			for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
			{
				scale = d_lightstylevalue[surf->styles[maps]];
				for (i=0 ; i<size ; i++)
				{
					unsigned lm = ((unsigned int*)lightmap)[i];
					intensity = max3(((lm>>0)&0x1ff),((lm>>9)&0x1ff),((lm>>18)&0x1ff)) * scale * (rgb9e5tab[lm>>27]*(1<<7));
					blocknormals[i][0] += intensity*(deluxmap[i*3+0]-127);
					blocknormals[i][1] += intensity*(deluxmap[i*3+1]-127);
					blocknormals[i][2] += intensity*(deluxmap[i*3+2]-127);
				}
				lightmap += size*4;	// skip to next lightmap
				deluxmap += size*3;
			}
			break;
		case LM_RGB8:
			deluxmap = surf->samples - wmodel->lightdata + wmodel->deluxdata;
			for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
			{
				scale = d_lightstylevalue[surf->styles[maps]];
				for (i=0 ; i<size ; i++)
				{
					intensity = (lightmap[i*3]+lightmap[i*3+1]+lightmap[i*3+2]) * scale;
					blocknormals[i][0] += intensity*(deluxmap[i*3+0]-127);
					blocknormals[i][1] += intensity*(deluxmap[i*3+1]-127);
					blocknormals[i][2] += intensity*(deluxmap[i*3+2]-127);
				}
				lightmap += size*3;	// skip to next lightmap
				deluxmap += size*3;
			}
			break;
		case LM_L8:
			deluxmap = (surf->samples - wmodel->lightdata)*3 + wmodel->deluxdata;
			for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
			{
				scale = d_lightstylevalue[surf->styles[maps]];
				for (i=0 ; i<size ; i++)
				{
					intensity = (lightmap[i]) * scale;
					blocknormals[i][0] += intensity*(deluxmap[i*3+0]-127);
					blocknormals[i][1] += intensity*(deluxmap[i*3+1]-127);
					blocknormals[i][2] += intensity*(deluxmap[i*3+2]-127);
				}
				lightmap += size;	// skip to next lightmap
				deluxmap += size*3;
			}
			break;
		}
	}

store:
	// add all the dynamic lights
//	if (surf->dlightframe == r_dlightframecount)
//		GLR_AddDynamicLightNorms (surf);

// bound, invert, and shift

	switch (lm->fmt)
	{
	default:
		Sys_Error("Bad deluxemap format\n");
		break;
	case PTI_A2BGR10:
		{
			unsigned int *destl = (void*)dest, r;

			stride = (lm->width-smax);
			bnorm = blocknormals[0];
			for (i=0 ; i<tmax ; i++, destl += stride)
			{
				for (j=0 ; j<smax ; j++)
				{
					temp[0] = bnorm[0];
					temp[1] = bnorm[1];
					temp[2] = bnorm[2];	//half the effect? so we emulate light's scalecos of 0.5
					bnorm+=3;
					VectorNormalize(temp);
					r  = (unsigned int)((temp[0]+1)/2*1023)<<0;
					r |= (unsigned int)((temp[1]+1)/2*1023)<<10;
					r |= (unsigned int)((temp[2]+1)/2*1023)<<20;
					*destl++ = r;
				}
			}
		}
		break;
	case PTI_BGRX8:
		stride = (lm->width-smax)*4;
		bnorm = blocknormals[0];
		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				temp[0] = bnorm[0];
				temp[1] = bnorm[1];
				temp[2] = bnorm[2];	//half the effect? so we emulate light's scalecos of 0.5
				VectorNormalize(temp);
				dest[2] = (temp[0]+1)/2*255;
				dest[1] = (temp[1]+1)/2*255;
				dest[0] = (temp[2]+1)/2*255;

				dest += 4;
				bnorm+=3;
			}
		}
		break;
	case PTI_RGBX8:
	case PTI_RGB8:
		stride = (lm->width-smax)*lm->pixbytes;
		bnorm = blocknormals[0];
		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				temp[0] = bnorm[0];
				temp[1] = bnorm[1];
				temp[2] = bnorm[2];	//half the effect? so we emulate light's scalecos of 0.5
				VectorNormalize(temp);
				dest[0] = (temp[0]+1)/2*255;
				dest[1] = (temp[1]+1)/2*255;
				dest[2] = (temp[2]+1)/2*255;

				dest += lm->pixbytes;
				bnorm+=3;
			}
		}
		break;
	}
}

static unsigned int Surf_PackE5BRG9(int r, int g, int b, int shift)
{	//5 bits exponent, 3*9 bits of mantissa. no sign bit.
	int e = 0;
	float m = max(max(r, g), b) / (float)(1u<<shift);
	float scale;

	if (m >= 0.5)
	{	//positive exponent
		while (m >= (1u<<(e)) && e < 30-15)	//don't do nans.
			e++;
	}
	else
	{	//negative exponent...
		while (m < 1/(1u<<-e) && e > -15)	//don't do denormals.
			e--;
	}

	scale = pow(2, e-9);
	scale *= (1u<<shift);

	r = bound(0, r/scale + 0.5, 0x1ff);
	g = bound(0, g/scale + 0.5, 0x1ff);
	b = bound(0, b/scale + 0.5, 0x1ff);

	return ((e+15)<<27) | (b<<18) | (g<<9) | r;
}

static unsigned short Surf_GenHalf(float val)
{	//1-bit sign (ignored here)
	//5-bit exponent (biased by 15)
	//10-bit mantissa (normalised, so effectively 11 bits when exponent!=0)
	union 
	{
		float f;
		unsigned int u;
	} u = {val};
	int e = 0;
	int m;

	e = ((u.u>>23)&0xff) - 127;
	if (e < -15)
		return 0; //too small exponent, treat it as a 0 denormal
	if (e > 15)
		m = 0; //infinity instead of a nan
	else
		m = (u.u&((1u<<23)-1))>>13;
	return ((e+15)<<10) | m;
}
static void Surf_PackRGB16F(void *result, int r, int g, int b, int one)
{
#if 0
	//bulldozer+ or skylake+ supposedly. which means I can't test it, which means I can't enable it.
	__v4sf rgba = (__v4sf){r, g, b, one} / (float)one;
	union
	{
		__v8hi v;
		__v4hi i;
	} tmp;
	//vcvtps2ph writes either a 64bit mem location, or the lower half of an xmm register. unfortunately ts still an xmm register, and that's 128bit.
	//the __vXhi weirdness is because half-floats just don't work anywhere but conversions so __vXhf would cause all sorts of compiler errors, is the theory
	tmp.v = __builtin_ia32_vcvtps2ph(rgba, 1);
	*(__v4hi*)result = tmp.i;
#else
	((unsigned short*)result)[0] = Surf_GenHalf(r / (float)one);
	((unsigned short*)result)[1] = Surf_GenHalf(g / (float)one);
	((unsigned short*)result)[2] = Surf_GenHalf(b / (float)one);
	((unsigned short*)result)[3] = /*Surf_GenHalf(1.0);*/0x0fu<<10; //a standard ieee float should have all but the lead bit set of its exponent, and its mantissa 0.
#endif
}
static void Surf_PackRGBX32F(void *result, int r, int g, int b, int one)
{
	((float*)result)[0] = r/(float)one;
	((float*)result)[1] = g/(float)one;
	((float*)result)[2] = b/(float)one;
	((float*)result)[3] = 1.0;
}

/*any sane compiler will inline and split this, removing the stainsrc stuff
just unpacks the internal lightmap block into texture info ready for upload
merges stains and oversaturates overbrights.
*/
static void Surf_StoreLightmap_RGB(qbyte *dest, unsigned int *bl, int smax, int tmax, unsigned int shift, stmap *stainsrc, lightmapinfo_t *lm)
{
	int r, g, b, m;
	unsigned int i, j;
	int stride;

	switch(lm->fmt)
	{
	default:
		Sys_Error("Surf_StoreLightmap_RGB: Bad format - %s\n", Image_FormatName(lm->fmt));
		break;
	case PTI_A2BGR10:
		stride = (lm->width-smax)<<2;

		shift -= 2;

		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++ >> shift;
				g = *bl++ >> shift;
				b = *bl++ >> shift;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				// quake 2 method, scale highest down to
				// maintain hue
				m = max(max(r, g), b);
				if (m > 1023)
				{
					r *= 1023.0/m;
					g *= 1023.0/m;
					b *= 1023.0/m;
				}

				*(unsigned int*)dest = (3u<<30) | ((b&0x3ff)<<20) | ((g&0x3ff)<<10) | (r&0x3ff);
				dest += 4;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	case PTI_E5BGR9:
		stride = (lm->width-smax)<<2;

		//5bit shared exponent, with bias of 15.
		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++;
				g = *bl++;
				b = *bl++;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				*(unsigned int*)dest = Surf_PackE5BRG9(r,g,b,shift+8);
				dest += 4;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	case PTI_RGBA16F:
		stride = (lm->width-smax)<<3;
		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++;
				g = *bl++;
				b = *bl++;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				Surf_PackRGB16F(dest, r,g,b,1<<(shift+8));
				dest += 8;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	case PTI_RGBA32F:
		shift = 1u<<(shift+8);
		stride = (lm->width-smax)<<4;
		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++;
				g = *bl++;
				b = *bl++;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				Surf_PackRGBX32F(dest, r,g,b,shift);
				dest += sizeof(float)*4;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	case PTI_RGBX8:
	case PTI_RGBA8:
		stride = (lm->width-smax)<<2;

		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++ >> shift;
				g = *bl++ >> shift;
				b = *bl++ >> shift;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				// quake 2 method, scale highest down to
				// maintain hue
				m = max(max(r, g), b);
				if (m > 255)
				{
					r *= 255.0/m;
					g *= 255.0/m;
					b *= 255.0/m;
				}

				dest[0] = r;
				dest[1] = g;
				dest[2] = b;
				dest[3] = 255;

				dest += 4;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	case PTI_BGRX8:
	case PTI_BGRA8:
		stride = (lm->width-smax)<<2;

		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++ >> shift;
				g = *bl++ >> shift;
				b = *bl++ >> shift;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				// quake 2 method, scale highest down to
				// maintain hue
				m = max(max(r, g), b);
				if (m > 255)
				{
					r *= 255.0/m;
					g *= 255.0/m;
					b *= 255.0/m;
				}

				dest[0] = b;
				dest[1] = g;
				dest[2] = r;
				dest[3] = 255;

				dest += 4;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
/*
	case PTI_BGRX8:
	case PTI_BGRA8:
		stride = (lm->width-smax)<<2;

		bl = blocklights;

		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++ >> shift;
				g = *bl++ >> shift;
				b = *bl++ >> shift;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				if (r > 255)
					dest[2] = 255;
				else if (r < 0)
					dest[2] = 0;
				else
					dest[2] = r;

				if (g > 255)
					dest[1] = 255;
				else if (g < 0)
					dest[1] = 0;
				else
					dest[1] = g;

				if (b > 255)
					dest[0] = 255;
				else if (b < 0)
					dest[0] = 0;
				else
					dest[0] = b;

				dest[3] = 255;
				dest += 4;
			}
			if (stainsrc)
				stainsrc += (lmwidth - smax)*3;
		}
		break;
*/
	case PTI_RGB565:
		stride = (lm->width-smax)<<1;

		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++ >> shift;
				g = *bl++ >> shift;
				b = *bl++ >> shift;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				// quake 2 method, scale highest down to
				// maintain hue
				m = max(max(r, g), b);
				if (m > 255)
				{
					r *= 255.0/m;
					g *= 255.0/m;
					b *= 255.0/m;
				}

				*(unsigned short*)dest = (b>>3) | ((g>>2)<<5) | ((r>>3)<<11);
				dest += 2;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	case PTI_RGBA4444:
		stride = (lm->width-smax)<<1;

		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++ >> shift;
				g = *bl++ >> shift;
				b = *bl++ >> shift;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				// quake 2 method, scale highest down to
				// maintain hue
				m = max(max(r, g), b);
				if (m > 255)
				{
					r *= 255.0/m;
					g *= 255.0/m;
					b *= 255.0/m;
				}

				*(unsigned short*)dest = ((r>>4)<<12) | ((g>>4)<<8) | ((b>>4)<<4) | 0x000f;
				dest += 2;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	case PTI_RGBA5551:
		stride = (lm->width-smax)<<1;

		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++ >> shift;
				g = *bl++ >> shift;
				b = *bl++ >> shift;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				// quake 2 method, scale highest down to
				// maintain hue
				m = max(max(r, g), b);
				if (m > 255)
				{
					r *= 255.0/m;
					g *= 255.0/m;
					b *= 255.0/m;
				}

				*(unsigned short*)dest = ((r>>3)<<11) | ((g>>3)<<6) | ((b>>3)<<1) | 0x0001;
				dest += 2;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	case PTI_ARGB4444:
		stride = (lm->width-smax)<<1;

		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++ >> shift;
				g = *bl++ >> shift;
				b = *bl++ >> shift;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				// quake 2 method, scale highest down to
				// maintain hue
				m = max(max(r, g), b);
				if (m > 255)
				{
					r *= 255.0/m;
					g *= 255.0/m;
					b *= 255.0/m;
				}

				*(unsigned short*)dest = 0xf000 | ((r>>4)<<8) | ((g>>4)<<4) | ((b>>4)<<0);
				dest += 2;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	case PTI_ARGB1555:
		stride = (lm->width-smax)<<1;

		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++ >> shift;
				g = *bl++ >> shift;
				b = *bl++ >> shift;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				// quake 2 method, scale highest down to
				// maintain hue
				m = max(max(r, g), b);
				if (m > 255)
				{
					r *= 255.0/m;
					g *= 255.0/m;
					b *= 255.0/m;
				}

				*(unsigned short*)dest = 0x8000 | ((r>>3)<<10) | ((g>>3)<<5) | ((b>>3)<<0);
				dest += 2;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	case PTI_RGB8:
		stride = lm->width*3 - (smax*3);

		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = *bl++ >> shift;
				g = *bl++ >> shift;
				b = *bl++ >> shift;

				if (stainsrc)	// merge in stain
				{
					r = (127+r*(*stainsrc++)) >> 8;
					g = (127+g*(*stainsrc++)) >> 8;
					b = (127+b*(*stainsrc++)) >> 8;
				}

				// quake 2 method, scale highest down to
				// maintain hue
				m = max(max(r, g), b);
				if (m > 255)
				{
					r *= 255.0/m;
					g *= 255.0/m;
					b *= 255.0/m;
				}

				dest[0] = r;
				dest[1] = g;
				dest[2] = b;
				dest += 3;
			}
			if (stainsrc)
				stainsrc += (lm->width - smax)*3;
		}
		break;
	}
}
static void Surf_StoreLightmap_Lum(qbyte *dest, unsigned int *bl, int smax, int tmax, unsigned int shift, stmap *stainsrc, unsigned int lmwidth)
{
	int t;
	unsigned int i, j;

	for (i=0 ; i<tmax ; i++, dest += lmwidth)
	{
		for (j=0 ; j<smax ; j++)
		{
			t = *bl++;
			t >>= shift;
			if (t > 255)
				t = 255;
			dest[j] = t;
		}
	}
}

/*
===============
R_BuildLightMap

Combine and scale multiple lightmaps into the 8.8 format in blocklights
===============
*/
static void Surf_BuildLightMap (model_t *model, msurface_t *surf, int map, int shift, int ambient, int *d_lightstylevalue)
{
	int			smax = (surf->extents[0]>>surf->lmshift)+1;
	int			tmax = (surf->extents[1]>>surf->lmshift)+1;
	int			t;
	int			i;
	size_t		size = (size_t)smax*tmax;
	unsigned	scalergb[3];
	unsigned	scale;
	int			maps;
	unsigned	*bl;
	void		*dest;
	void		*deluxedest;
	void		*stainsrc;
	lightmapinfo_t *lm = lightmap[surf->lightmaptexturenums[map]];
	qbyte		*src = surf->samples;

	shift += 7; // increase to base value
	surf->cached_dlight = (surf->dlightframe == r_dlightframecount);

	if (size > maxblocksize)
	{	//fixme: fill in?
		//Threading: this should not be a problem, all surfaces should have been built from the main thread at map load so it should have maxed it there.
		BZ_Free(blocklights);
		BZ_Free(blocknormals);

		maxblocksize = size;
		blocknormals = BZ_Malloc(maxblocksize * sizeof(*blocknormals));	//already a vector
		blocklights = BZ_Malloc(maxblocksize * 3*sizeof(*blocklights));
	}

	//make sure we flag the output rect properly.
	Surf_LightmapChanged(lm, surf->light_s[map], surf->light_t[map], smax, tmax);

	dest = lm->lightmaps + (surf->light_t[map] * lm->width + surf->light_s[map]) * lm->pixbytes;
	if (!r_stains.value || !surf->stained)
		stainsrc = NULL;
	else
		stainsrc = lm->stainmaps + (surf->light_t[map] * lm->width + surf->light_s[map]) * 3;

	if (lm->hasdeluxe && model->deluxdata)
	{
		lightmapinfo_t *dlm = lightmap[surf->lightmaptexturenums[map]+1];
		Surf_LightmapChanged(dlm, surf->light_s[map], surf->light_t[map], smax, tmax);

		deluxedest = dlm->lightmaps + (surf->light_t[map] * dlm->width + surf->light_s[map]) * dlm->pixbytes;

		Surf_BuildDeluxMap(model, surf, deluxedest, dlm, blocknormals);
	}

	if (lm->fmt != PTI_L8)
	{
		// set to full bright if no light data
		if (ambient < 0)
		{
			t = (-1-ambient)*255;
			for (i=0 ; i<size*3 ; i++)
				blocklights[i] = t;
			for (maps = 0 ; maps < MAXCPULIGHTMAPS ; maps++)
			{
				surf->cached_light[maps] = -1-ambient;
				surf->cached_colour[maps] = 0xff;
			}
		}
		else if (r_fullbright.value>0)	//not qw
		{
			for (i=0 ; i<size*3 ; i++)
				blocklights[i] = r_fullbright.value*255*256;
			if (!surf->samples)
			{
				surf->cached_light[0] = d_lightstylevalue[0];
				surf->cached_colour[0] = cl_lightstyle[0].colourkey;
			}
			else
			{
				for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
				{
					surf->cached_light[maps] = d_lightstylevalue[surf->styles[maps]];
					surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
				}
			}
		}
		else if (!model->lightdata)
		{
			/*fullbright if map is not lit. but not overbright*/
			for (i=0 ; i<size*3 ; i++)
				blocklights[i] = 128*256;
		}
		else if (!surf->samples)
		{
			/*no samples, but map is otherwise lit = pure black*/
			for (i=0 ; i<size*3 ; i++)
				blocklights[i] = 0;
			surf->cached_light[0] = d_lightstylevalue[0];
			surf->cached_colour[0] = cl_lightstyle[0].colourkey;
		}
		else
		{
// clear to no light
			t = ambient;
			if (t == 0)
				memset(blocklights, 0, size*3*sizeof(*bl));
			else
			{
				for (i=0 ; i<size*3 ; i++)
				{
					blocklights[i] = t;
				}
			}

// add all the lightmaps
			if (src)
			{
				if (model->lightmaps.prebaked)
					Sys_Error("Surf_BuildLightMap: q3bsp");
				switch(model->lightmaps.fmt)
				{
				case LM_E5BGR9:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
					{
						surf->cached_light[maps] = scale = d_lightstylevalue[surf->styles[maps]];	// 8.8 fraction
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						if (scale)
						{
							VectorScale(cl_lightstyle[surf->styles[maps]].colours, scale, scalergb);
							for (i=0 ; i<size ; i++)
							{
								unsigned int l = ((unsigned int*)src)[i];
								float e = rgb9e5tab[l>>27]*(1<<7);
								blocklights[i*3+0] += scalergb[0] * e * ((l>> 0)&0x1ff);
								blocklights[i*3+1] += scalergb[1] * e * ((l>> 9)&0x1ff);
								blocklights[i*3+2] += scalergb[2] * e * ((l>>18)&0x1ff);
							}
						}
						src += size*4;	// skip to next lightmap
					}
					break;
				case LM_RGB8:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
					{
						surf->cached_light[maps] = scale = d_lightstylevalue[surf->styles[maps]];
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						if (scale)
						{
							VectorScale(cl_lightstyle[surf->styles[maps]].colours, scale, scalergb);
							bl = blocklights;
							for (i=0 ; i<size ; i++)
							{
								*bl++		+=   *src++ * scalergb[0];
								*bl++		+=   *src++ * scalergb[1];
								*bl++		+=   *src++ * scalergb[2];
							}
						}
						else
							src += size*3;	// skip to next lightmap
					}
					break;

				case LM_L8:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ;
						 maps++)
					{
						surf->cached_light[maps] = scale = d_lightstylevalue[surf->styles[maps]];	// 8.8 fraction
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						if (scale)
						{
							VectorScale(cl_lightstyle[surf->styles[maps]].colours, scale, scalergb);
							bl = blocklights;
							for (i=0 ; i<size ; i++)
							{
								*bl++		+= *src * scalergb[0];
								*bl++		+= *src * scalergb[1];
								*bl++		+= *src * scalergb[2];
								src++;
							}
						}
						else
							src += size;	// skip to next lightmap
					}
					break;
				}
			}
		}

		// add all the dynamic lights
		if (surf->dlightframe == r_dlightframecount)
			Surf_AddDynamicLights_RGB (surf);

		Surf_StoreLightmap_RGB(dest, blocklights, smax, tmax, shift, stainsrc, lm);
	}
	else
	{
		// set to full bright if no light data
		if (ambient < 0)
		{
			t = (-1-ambient)*255;
			for (i=0 ; i<size ; i++)
				blocklights[i] = t;
			for (maps = 0 ; maps < MAXCPULIGHTMAPS ; maps++)
			{
				surf->cached_light[maps] = -1-ambient;
				surf->cached_colour[maps] = 0xff;
			}
		}
		else if (r_fullbright.value > 0)
		{	//r_fullbright is meant to be a scaler.
			for (i=0 ; i<size ; i++)
				blocklights[i] = r_fullbright.value*255*256;
			if (!surf->samples)
			{
				surf->cached_light[0] = d_lightstylevalue[0];
				surf->cached_colour[0] = cl_lightstyle[0].colourkey;
			}
			else
			{
				for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
				{
					surf->cached_light[maps] = d_lightstylevalue[surf->styles[maps]];
					surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
				}
			}
		}
		else if (!model->lightdata)
		{	//no scalers here.
			for (i=0 ; i<size ; i++)
				blocklights[i] = 255*256;
			surf->cached_light[0] = d_lightstylevalue[0];
			surf->cached_colour[0] = cl_lightstyle[0].colourkey;
		}
		//surfaces with no light data on lit maps are black
		else if (!surf->samples)
		{
			for (i=0 ; i<size*3 ; i++)
				blocklights[i] = 0;
			surf->cached_light[0] = d_lightstylevalue[0];
			surf->cached_colour[0] = cl_lightstyle[0].colourkey;
		}
		else
		{
// clear to no light
			for (i=0 ; i<size ; i++)
				blocklights[i] = 0;

// add all the lightmaps
			if (src)
			{
				switch(model->lightmaps.fmt)
				{
				case LM_E5BGR9:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
					{
						scale = d_lightstylevalue[surf->styles[maps]];
						surf->cached_light[maps] = scale;	// 8.8 fraction
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						for (i=0 ; i<size ; i++)
						{
							unsigned int lm = ((unsigned int *)src)[i];
							blocklights[i] += max3(((lm>>0)&0x1ff),((lm>>9)&0x1ff),((lm>>18)&0x1ff)) * scale * (rgb9e5tab[lm>>27]*(1<<7));
						}
						src += size*4;	// skip to next lightmap
					}
					break;
				case LM_RGB8:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
					{
						scale = d_lightstylevalue[surf->styles[maps]];
						surf->cached_light[maps] = scale;	// 8.8 fraction
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						for (i=0 ; i<size ; i++)
							blocklights[i] += max3(src[i*3],src[i*3+1],src[i*3+2]) * scale;
						src += size*3;	// skip to next lightmap
					}
					break;
				case LM_L8:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
					{
						scale = d_lightstylevalue[surf->styles[maps]];
						surf->cached_light[maps] = scale;	// 8.8 fraction
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						for (i=0 ; i<size ; i++)
							blocklights[i] += src[i] * scale;
						src += size;	// skip to next lightmap
					}
					break;
				}
			}
// add all the dynamic lights
			if (surf->dlightframe == r_dlightframecount)
				Surf_AddDynamicLights_Lum (surf);
		}

		Surf_StoreLightmap_Lum(dest, blocklights, smax, tmax, shift, stainsrc, lm->width);
	}
}

#if defined(THREADEDWORLD) && (defined(Q1BSPS)||defined(Q2BSPS))
static qboolean weborelighting;	//webogenerating is still usable, it's just having its lightmaps updated.
static volatile qboolean weborelightcancel;	//tells the worker to give up on that, as we want it for something else.
//the direction only changes when there's more than one lightstyle, or it was or will be entirely unlit.
static qboolean Surf_SameDeluxe(model_t *wmodel, msurface_t *surf, int *d_lightstylevalue)
{
	if (!wmodel->deluxdata)
		return true;
	return (MAXCPULIGHTMAPS < 2 || surf->styles[1] == INVALID_LIGHTSTYLE) && surf->cached_light[0] > 0 && d_lightstylevalue[surf->styles[0]] > 0;
}
static void Surf_BuildLightMap_Worker (model_t *wmodel, msurface_t *surf, int shift, int ambient, int *d_lightstylevalue)
{
	int			smax, tmax;
	int			t;
	int			i, j;
	size_t		size;
	lightmapinfo_t *lm = lightmap[surf->lightmaptexturenums[0]];
	qbyte		*src;
	unsigned	scalergb[3];
	unsigned	scale;
	int			maps;
	unsigned	*bl;
	qbyte		*dest;
	qbyte		*deluxedest;
	stmap		*stainsrc;

	static size_t maxblocksize;
	static vec3_t *blocknormals;
	static unsigned int *blocklights;

	shift += 7; // increase to base value
	surf->cached_dlight = false;

	smax = (surf->extents[0]>>surf->lmshift)+1;
	tmax = (surf->extents[1]>>surf->lmshift)+1;
	size = (size_t)smax*tmax;
	src = surf->samples;

	if (size > maxblocksize)
	{	//fixme: fill in?
		maxblocksize = size;
		blocknormals = BZ_Realloc(blocknormals, maxblocksize * sizeof(*blocknormals));	//already a vector
		blocklights = BZ_Realloc(blocklights, maxblocksize * 3*sizeof(*blocklights));
	}

	dest = lm->lightmaps + (surf->light_t[0] * lm->width + surf->light_s[0]) * lm->pixbytes;
	if (!r_stains.value || !surf->stained)
		stainsrc = NULL;
	else
		stainsrc = lm->stainmaps + (surf->light_t[0] * lm->width + surf->light_s[0]) * 3;

	deluxedest = NULL;
	if (lm->hasdeluxe && !(weborelighting && Surf_SameDeluxe(wmodel, surf, d_lightstylevalue)))
	{
		lightmapinfo_t *dlm = lightmap[surf->lightmaptexturenums[0]+1];
		deluxedest = dlm->lightmaps + (surf->light_t[0] * dlm->width + surf->light_s[0]) * dlm->pixbytes;

		Surf_BuildDeluxMap(wmodel, surf, deluxedest, dlm, blocknormals);
	}

	if (lm->fmt != PTI_L8)
	{
		// set to full bright if no light data
		if (ambient < 0)
		{	//abslight for hexen2
			t = (-1-ambient)*255;
			for (i=0 ; i<size*3 ; i++)
			{
				blocklights[i] = t;
			}

			for (maps = 0 ; maps < MAXCPULIGHTMAPS ; maps++)
			{
				surf->cached_light[maps] = -1-ambient;
				surf->cached_colour[maps] = 0xff;
			}
		}
		else if (r_fullbright.value>0)
		{	//fullbright cheat
			for (i=0 ; i<size*3 ; i++)
			{
				blocklights[i] = r_fullbright.value*255*256;
			}
		}
		else if (!wmodel->lightdata)
		{	/*fullbright if map is not lit. but not overbright*/
			for (i=0 ; i<size*3 ; i++)
			{
				blocklights[i] = 128*256;
			}
		}
		else
		{
// clear to no light
			t = ambient;
			if (t == 0)
				memset(blocklights, 0, size*3*sizeof(*bl));
			else
			{
				for (i=0 ; i<size*3 ; i++)
				{
					blocklights[i] = t;
				}
			}

// add all the lightmaps
			if (src)
			{
				if (wmodel->lightmaps.prebaked)	//rgb
				{
					/*q3 lightmaps are meant to be pre-built
					this code is misguided, and ought never be executed anyway.
					*/
					int pixbytes = lm->pixbytes;
					bl = blocklights;
					for (i = 0; i < tmax; i++)
					{
						for (j = 0; j < smax; j++)
						{
							bl[0]		= 255*src[(i*pixbytes+j)*3];
							bl[1]		= 255*src[(i*pixbytes+j)*3+1];
							bl[2]		= 255*src[(i*pixbytes+j)*3+2];
							bl+=3;
						}
					}
					Sys_Error("Surf_BuildLightMap_Worker: q3bsp");
				}
				else switch(wmodel->lightmaps.fmt)
				{
				case LM_E5BGR9:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
					{
						surf->cached_light[maps] = scale = d_lightstylevalue[surf->styles[maps]];	// 8.8 fraction
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						if (scale)
						{
							VectorScale(cl_lightstyle[surf->styles[maps]].colours, scale, scalergb);
							for (i=0 ; i<size ; i++)
							{
								unsigned int l = ((unsigned int*)src)[i];
								float e = rgb9e5tab[l>>27]*(1u<<7);
								blocklights[i*3+0] += scalergb[0] * e * ((l>> 0)&0x1ff);
								blocklights[i*3+1] += scalergb[1] * e * ((l>> 9)&0x1ff);
								blocklights[i*3+2] += scalergb[2] * e * ((l>>18)&0x1ff);
							}
						}
						src += size*4;	// skip to next lightmap
					}
					break;
				case LM_RGB8:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
					{
						surf->cached_light[maps] = scale = d_lightstylevalue[surf->styles[maps]];
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						if (scale)
						{
							VectorScale(cl_lightstyle[surf->styles[maps]].colours, scale, scalergb);
							bl = blocklights;
							for (i=0 ; i<size ; i++)
							{
								*bl++		+=   *src++ * scalergb[0];
								*bl++		+=   *src++ * scalergb[1];
								*bl++		+=   *src++ * scalergb[2];
							}
						}
						else
							src += size*3;	// skip to next lightmap
					}
					break;

				case LM_L8:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ;
						 maps++)
					{
						surf->cached_light[maps] = scale = d_lightstylevalue[surf->styles[maps]];	// 8.8 fraction
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						if (scale)
						{
							VectorScale(cl_lightstyle[surf->styles[maps]].colours, scale, scalergb);
							bl = blocklights;
							for (i=0 ; i<size ; i++)
							{
								*bl++		+= *src * scalergb[0];
								*bl++		+= *src * scalergb[1];
								*bl++		+= *src * scalergb[2];
								src++;
							}
						}
						else
							src += size;	// skip to next lightmap
					}
					break;
				}
			}
		}

		if (!r_stains.value || !surf->stained)
			stainsrc = NULL;

		Surf_StoreLightmap_RGB(dest, blocklights, smax, tmax, shift, stainsrc, lm);
	}
	else
	{
	// set to full bright if no light data
		if (r_fullbright.ival)
		{
			for (i=0 ; i<size ; i++)
				blocklights[i] = 255*256;
		}
		else if (!wmodel->lightdata)
		{
			for (i=0 ; i<size*3 ; i++)
			{
				blocklights[i] = 255*256;
			}
			surf->cached_light[0] = d_lightstylevalue[0];
			surf->cached_colour[0] = cl_lightstyle[0].colourkey;
		}
		else
		{
// clear to no light
			for (i=0 ; i<size ; i++)
				blocklights[i] = ambient;

// add all the lightmaps
			if (src)
			{
				switch(wmodel->lightmaps.fmt)
				{
				case LM_E5BGR9:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
					{
						scale = d_lightstylevalue[surf->styles[maps]];
						surf->cached_light[maps] = scale;	// 8.8 fraction
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						if (scale)
							for (i=0 ; i<size ; i++)
							{
								unsigned int lm = ((unsigned int *)lightmap)[i];
								blocklights[i] += max3(((lm>>0)&0x1ff),((lm>>9)&0x1ff),((lm>>18)&0x1ff)) * scale * (rgb9e5tab[lm>>27]*(1<<7));
							}
						lightmap += size*4;	// skip to next lightmap
					}
					break;
				case LM_RGB8:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
					{
						scale = d_lightstylevalue[surf->styles[maps]];
						surf->cached_light[maps] = scale;	// 8.8 fraction
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						if (scale)
							for (i=0 ; i<size ; i++)
								blocklights[i] += max3(src[i*3],src[i*3+1],src[i*3+2]) * scale;
						src += size*3;	// skip to next lightmap
					}
					break;
				case LM_L8:
					for (maps = 0 ; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE ; maps++)
					{
						scale = d_lightstylevalue[surf->styles[maps]];
						surf->cached_light[maps] = scale;	// 8.8 fraction
						surf->cached_colour[maps] = cl_lightstyle[surf->styles[maps]].colourkey;
						if (scale)
							for (i=0 ; i<size ; i++)
								blocklights[i] += src[i] * scale;
						src += size;	// skip to next lightmap
					}
					break;
				}
			}
		}

		Surf_StoreLightmap_Lum(dest, blocklights, smax, tmax, shift, stainsrc, lm->width);
	}

	//make sure we flag the output rect properly.
	Surf_LightmapChanged(lm, surf->light_s[0], surf->light_t[0], smax, tmax);
	if (deluxedest)
		Surf_LightmapChanged(lightmap[surf->lightmaptexturenums[0]+1], surf->light_s[0], surf->light_t[0], smax, tmax);
}
#endif

/*
=============================================================

	BRUSH MODELS

=============================================================
*/

/*
================
R_RenderDynamicLightmaps
Multitexture
================
*/
void Surf_RenderDynamicLightmaps (msurface_t *fa)
{
	int			maps;

	//surfaces without lightmaps
	if (fa->lightmaptexturenums[0]<0 || !lightmap)
		return;

	// check for lightmap modification
	if (!fa->samples)
	{
		if (fa->cached_light[0] != d_lightstylevalue[0]
			|| fa->cached_colour[0] != cl_lightstyle[0].colourkey)
			goto dynamic;
	}
	else
	{
		for (maps = 0 ; maps < MAXCPULIGHTMAPS && fa->styles[maps] != INVALID_LIGHTSTYLE ;
			 maps++)
			if (d_lightstylevalue[fa->styles[maps]] != fa->cached_light[maps]
				|| cl_lightstyle[fa->styles[maps]].colourkey != fa->cached_colour[maps])
				goto dynamic;
	}

	if (fa->dlightframe == r_dlightframecount	// dynamic this frame
		|| fa->cached_dlight)			// dynamic previously
	{
		RSpeedLocals();
dynamic:
		RSpeedRemark();

#ifdef _DEBUG
		if ((unsigned)fa->lightmaptexturenums[0] >= numlightmaps)
			Sys_Error("Invalid lightmap index\n");
#endif

		Surf_BuildLightMap (currentmodel, fa, 0, lightmap_shift, r_ambient.value*255, d_lightstylevalue);

		RSpeedEnd(RSPEED_DYNAMIC);
	}
}

#if defined(THREADEDWORLD) && (defined(Q1BSPS)||defined(Q2BSPS))
static void Surf_RenderDynamicLightmaps_Worker (model_t *wmodel, msurface_t *fa, int *d_lightstylevalue)
{
	int			maps;

	//surfaces without lightmaps
	if (fa->lightmaptexturenums[0]<0 || !lightmap)
		return;

	// check for lightmap modification
	if (!fa->samples)
	{
		if (fa->cached_light[0] != d_lightstylevalue[0]
			|| fa->cached_colour[0] != cl_lightstyle[0].colourkey)
			goto dynamic;
	}
	else
	{
		for (maps = 0 ; maps < MAXCPULIGHTMAPS && fa->styles[maps] != INVALID_LIGHTSTYLE ;
			 maps++)
			if (d_lightstylevalue[fa->styles[maps]] != fa->cached_light[maps]
				|| cl_lightstyle[fa->styles[maps]].colourkey != fa->cached_colour[maps])
				goto dynamic;
	}

	return;

dynamic:

#ifdef _DEBUG
	if ((unsigned)fa->lightmaptexturenums[0] >= numlightmaps)
	{
		static float throttle;
		Con_ThrottlePrintf(&throttle, 0, CON_WARNING"Invalid lightmap index\n");
		return;
	}
#endif


	Surf_BuildLightMap_Worker (wmodel, fa, lightmap_shift, r_ambient.value*255, d_lightstylevalue);
}
#endif //THREADEDWORLD

void Surf_RenderAmbientLightmaps (msurface_t *fa, int ambient)
{
	if (!fa->mesh)
		return;

	//surfaces without lightmaps
	if (fa->lightmaptexturenums[0]<0)
		return;

	if (fa->cached_light[0] != ambient || fa->cached_colour[0] != 0xff)
		goto dynamic;

	if (fa->dlightframe == r_dlightframecount	// dynamic this frame
		|| fa->cached_dlight)			// dynamic previously
	{
		RSpeedLocals();
dynamic:
		RSpeedRemark();

		Surf_BuildLightMap (currentmodel, fa, 0, lightmap_shift, -1-ambient, d_lightstylevalue);

		RSpeedEnd(RSPEED_DYNAMIC);
	}
}

/*
=============================================================

	WORLD MODEL

=============================================================
*/



static void Surf_PushChains(batch_t **batches)
{
	batch_t *batch;
	int i;

	if (r_refdef.recurse == R_MAX_RECURSE)
		Sys_Error("Recursed too deep\n");

	if (!r_refdef.recurse)
	{
		for (i = 0; i < SHADER_SORT_COUNT; i++)
		for (batch = batches[i]; batch; batch = batch->next)
		{
			batch->firstmesh = 0;
		}
	}
#if R_MAX_RECURSE > 2
	else if (r_refdef.recurse > 1)
	{
		for (i = 0; i < SHADER_SORT_COUNT; i++)
		for (batch = batches[i]; batch; batch = batch->next)
		{
			batch->recursefirst[r_refdef.recurse] = batch->firstmesh;
			batch->firstmesh = batch->meshes;
		}
	}
#endif
	else
	{
		for (i = 0; i < SHADER_SORT_COUNT; i++)
		for (batch = batches[i]; batch; batch = batch->next)
		{
			batch->firstmesh = batch->meshes;
		}
	}
}
static void Surf_PopChains(batch_t **batches)
{
	batch_t *batch;
	int i;

	if (!r_refdef.recurse)
	{
		for (i = 0; i < SHADER_SORT_COUNT; i++)
		for (batch = batches[i]; batch; batch = batch->next)
		{
			batch->meshes = 0;
		}
	}
#if R_MAX_RECURSE > 2
	else if (r_refdef.recurse > 1)
	{
		for (i = 0; i < SHADER_SORT_COUNT; i++)
		for (batch = batches[i]; batch; batch = batch->next)
		{
			batch->meshes = batch->firstmesh;
			batch->firstmesh = batch->recursefirst[r_refdef.recurse];
		}
	}
#endif
	else
	{
		for (i = 0; i < SHADER_SORT_COUNT; i++)
		for (batch = batches[i]; batch; batch = batch->next)
		{
			batch->meshes = batch->firstmesh;
			batch->firstmesh = 0;
		}
	}
}

//most of this is a direct copy from gl
void Surf_SetupFrame(void)
{
	vec3_t	pvsorg;
	int viewcontents;

	if (!cl.worldmodel || cl.worldmodel->loadstate!=MLS_LOADED)
		r_refdef.flags |= RDF_NOWORLDMODEL;

	R_AnimateLight();

	if (r_refdef.recurse)
	{
		VectorCopy(r_refdef.pvsorigin, pvsorg);
	}
	else
	{
		VectorCopy(r_refdef.vieworg, pvsorg);
		R_UpdateHDR(r_refdef.vieworg);
	}

	r_viewarea = 0;
	viewcontents = 0;
	if (r_refdef.flags & RDF_NOWORLDMODEL)
	{
	}
	else if (cl.worldmodel && cl.worldmodel->loadstate == MLS_LOADED && cl.worldmodel->funcs.InfoForPoint)
	{
		vec3_t	temp;
		unsigned int cont2;
		int area2;
		cl.worldmodel->funcs.InfoForPoint (cl.worldmodel, pvsorg, &r_viewarea, &r_viewcluster, &viewcontents);
		// check above and below so crossing solid water doesn't draw wrong
		if (!viewcontents)
		{	// look down a bit
			VectorCopy (pvsorg, temp);
			temp[2] -= 16;
			cl.worldmodel->funcs.InfoForPoint (cl.worldmodel, temp, &area2, &r_viewcluster2, &cont2);
			if (cont2 & FTECONTENTS_SOLID)
				r_viewcluster2 = r_viewcluster;
		}
		else
		{	// look up a bit
			VectorCopy (pvsorg, temp);
			temp[2] += 16;
			cl.worldmodel->funcs.InfoForPoint (cl.worldmodel, temp, &area2, &r_viewcluster2, &cont2);
			if (cont2 & FTECONTENTS_SOLID)
				r_viewcluster2 = r_viewcluster;
		}
	}
	else
	{
		r_viewcluster = -1;
		r_viewcluster2 = -1;
	}

#ifdef TERRAIN
	if (!(r_refdef.flags & RDF_NOWORLDMODEL) && cl.worldmodel && cl.worldmodel->terrain)
	{
		viewcontents |= Heightmap_PointContents(cl.worldmodel, NULL, pvsorg);
	}
#endif

	/*pick up any extra water entities*/
	{
		vec3_t t1,t2;
		VectorCopy(pmove.player_mins, t1);
		VectorCopy(pmove.player_maxs, t2);
		VectorClear(pmove.player_maxs);
		VectorClear(pmove.player_mins);
		viewcontents |= PM_ExtraBoxContents(pvsorg);
		VectorCopy(t1, pmove.player_mins);
		VectorCopy(t2, pmove.player_maxs);
	}
	if (!r_refdef.recurse)
	{
		r_viewcontents = viewcontents;
		if (!r_secondaryview)
			V_SetContentsColor (viewcontents);
	}


	if (r_refdef.playerview->audio.defaulted)
	{
		//first scene is the 'main' scene and audio defaults to that (unless overridden later in the frame)
		r_refdef.playerview->audio.defaulted = false;
		r_refdef.playerview->audio.entnum = r_refdef.playerview->viewentity;
		VectorCopy(r_refdef.vieworg, r_refdef.playerview->audio.origin);
		AngleVectors(r_refdef.viewangles, r_refdef.playerview->audio.forward,r_refdef.playerview->audio.right, r_refdef.playerview->audio.up);
//		I'm fed up of openal users getting audio bugs when underwater.
//		if (r_viewcontents & FTECONTENTS_FLUID)
//			r_refdef.playerview->audio.reverbtype = 1;
//		else
			r_refdef.playerview->audio.reverbtype = 0;
		VectorCopy(r_refdef.playerview->simvel, r_refdef.playerview->audio.velocity);
	}
}

/*
static mesh_t *surfbatchmeshes[256];
static void Surf_BuildBrushBatch(batch_t *batch)
{
	model_t *model = batch->ent->model;
	unsigned int i;
	batch->mesh = surfbatchmeshes;
	batch->meshes = batch->surf_count;
	for (i = 0; i < batch->surf_count; i++)
	{
		surfbatchmeshes[i] = model->surfaces[batch->surf_first + i].mesh;
	}
}
*/

void Surf_GenBrushBatches(batch_t **batches, entity_t *ent)
{
	int i;
	msurface_t *s;
	batch_t *ob;
	model_t *model;
	batch_t *b;
	unsigned int bef;

	model = ent->model;

	if (R_CullEntityBox (ent, model->mins, model->maxs))
		return;

#ifdef RTLIGHTS
	if (BE_LightCullModel(ent->origin, model))
		return;
#endif

// calculate dynamic lighting for bmodel if it's not an
// instanced model
	if (!model->lightmaps.prebaked && lightmap && !(webo_blocklightmapupdates&1))
	{
		int k;

		currententity = ent;
		currentmodel = ent->model;
		if (model->nummodelsurfaces != 0 && r_dlightlightmaps && model->funcs.MarkLights)
		{
			for (k=rtlights_first; k<RTL_FIRST; k++)
			{
				if (!cl_dlights[k].radius)
					continue;
				if (!(cl_dlights[k].flags & LFLAG_LIGHTMAP))
					continue;
				if ((cl_dlights[k].flags & LFLAG_NORMALMODE) && r_shadow_realtime_dlight.ival)
					continue;
				if ((cl_dlights[k].flags & LFLAG_REALTIMEMODE) && r_shadow_realtime_world.ival)
					continue;
				model->funcs.MarkLights (&cl_dlights[k], (dlightbitmask_t)1<<k, model->rootnode);
			}
		}

		Surf_LightmapShift(model);
#ifdef HEXEN2
		if ((ent->drawflags & MLS_MASK) == MLS_ABSLIGHT)
		{
			//update lightmaps.
			for (s = model->surfaces+model->firstmodelsurface,i = 0; i < model->nummodelsurfaces; i++, s++)
				Surf_RenderAmbientLightmaps (s, ent->abslight);
		}
		else if (ent->drawflags & DRF_TRANSLUCENT)
		{
			//update lightmaps.
			for (s = model->surfaces+model->firstmodelsurface,i = 0; i < model->nummodelsurfaces; i++, s++)
				Surf_RenderAmbientLightmaps (s, 255);
		}
		else
#endif
		{
			//update lightmaps.
			for (s = model->surfaces+model->firstmodelsurface,i = 0; i < model->nummodelsurfaces; i++, s++)
				Surf_RenderDynamicLightmaps (s);
		}
		currententity = NULL;
	}

#ifdef BEF_PUSHDEPTH
	if (r_pushdepth && model->submodelof == r_worldentity.model)
		bef = BEF_PUSHDEPTH;
	else
		bef = 0;
#else
	bef = 0;
#endif
	if (ent->flags & RF_ADDITIVE)
		bef |= BEF_FORCEADDITIVE;
#ifdef HEXEN2
	else if ((ent->drawflags & DRF_TRANSLUCENT) && r_wateralpha.value != 1)
	{
		bef |= BEF_FORCETRANSPARENT;
		ent->shaderRGBAf[3] = r_wateralpha.value;
	}
#endif
	else if ((ent->flags & RF_TRANSLUCENT) && cls.protocol != CP_QUAKE3)
		bef |= BEF_FORCETRANSPARENT;
	if (ent->flags & RF_NODEPTHTEST)
		bef |= BEF_FORCENODEPTH;
	if (ent->flags & RF_NOSHADOW)
		bef |= BEF_NOSHADOWS;

	for (i = 0; i < SHADER_SORT_COUNT; i++)
	for (ob = model->batches[i]; ob; ob = ob->next)
	{
		b = BE_GetTempBatch();
		if (!b)
			continue;
		*b = *ob;
		if (b->vbo && b->maxmeshes)
		{
			b->user.meshbuf = *b->mesh[0];
			b->user.meshbuf.numindexes = b->mesh[b->maxmeshes-1]->indexes+b->mesh[b->maxmeshes-1]->numindexes-b->mesh[0]->indexes;
			b->user.meshbuf.numvertexes = b->mesh[b->maxmeshes-1]->xyz_array+b->mesh[b->maxmeshes-1]->numvertexes-b->mesh[0]->xyz_array;

			b->mesh = &b->user.meshptr;
			b->user.meshptr = &b->user.meshbuf;
			b->meshes = b->maxmeshes = 1;
		}
		else
		{
//		if (b->texture)
//			b->shader = R_TextureAnimation(ent->framestate.g[FS_REG].frame[0], b->texture)->shader;
			b->meshes = b->maxmeshes;
		}
		b->ent = ent;
		b->flags = bef;

		if (b->buildmeshes)
			b->buildmeshes(b);

		if (!b->shader)
			b->shader = R_TextureAnimation(ent->framestate.g[FS_REG].frame[0], b->texture)->shader;

		if (bef & BEF_FORCEADDITIVE && b->shader->sort==SHADER_SORT_OPAQUE)
		{
			b->next = batches[SHADER_SORT_ADDITIVE];
			batches[SHADER_SORT_ADDITIVE] = b;
		}
		else if (bef & BEF_FORCETRANSPARENT && b->shader->sort==SHADER_SORT_OPAQUE)
		{
			b->next = batches[SHADER_SORT_BLEND];
			batches[SHADER_SORT_BLEND] = b;
		}
		else
		{
			b->next = batches[b->shader->sort];
			batches[b->shader->sort] = b;
		}
	}
}

#ifdef THREADEDWORLD
struct webostate_s
{
	char dbgid[12];
	struct webostate_s *next;
	int lastvalid;	//keyed to cls.framecount, for cleaning up.
	model_t *wmodel;
	int framecount;
	int cluster[2];
	qboolean generating;
	pvsbuffer_t pvs;
	vboarray_t ebo;
	vboarray_t vbo;
	void *ebomem;
	size_t idxcount;
	int numbatches;
	qbyte areamask[MAX_Q2MAP_AREAS/8];
	int lightstylevalues[MAX_NET_LIGHTSTYLES];	//when using workers that only reprocessing lighting at 10fps, things get too ugly when things go out of sync
	qbyte usesstyle[MAX_NET_LIGHTSTYLES];	//whether any of our surfaces are lit by it. changes to any others don't matter.
	msurface_t **litsurfs;	//the surfaces that have a lightstyle other than 0, so these can be relit without generating everything again.
	int numlitsurfs, maxlitsurfs;
	void *ebomap;	//vulkan: the index buffer's memory, when the cpu can write to it directly
	size_t ebosize;

//TODO	qbyte *bakedsubmodels;	//flags saying whether each submodel was baked or not. baked submodels need to be untinted uncaled unrotated at origin etc

	vec3_t lastpos;	//for better stale ebo selection when we're generating a new position.

	batch_t *rbatches[SHADER_SORT_COUNT];

	struct wesbatch_s
	{
		qboolean inefficient;	//this batch's shader needs special care with vertex data too
		size_t numidx;
		size_t maxidx;
		size_t firstidx;	//offset into the final ebo
		index_t *idxbuffer;
		batch_t b;
		mesh_t m;
		mesh_t *pm;
		vbo_t vbo;

		size_t maxverts;

		//skies, and liquids that reflect or refract, keep their surfaces separate because drawing them needs their vertices.
		qboolean aslist;
		mesh_t **list;		//everything in the pvs
		mesh_t **shown;		//just the ones on screen (the second half of the same memory)
		int numlist, maxlist;
	} batches[1];
};
#define WEBO_ASLIST (SHADER_SKY|SHADER_NEEDSARRAYS|SHADER_HASREFLECT|SHADER_HASREFRACT|SHADER_HASREFRACTDEPTH|SHADER_HASRIPPLEMAP)
#ifdef VKQUAKE
void *VKBE_EBO_CreateMapped(size_t size, vboarray_t *earray, void **ebomem);
#endif
static struct webostate_s *webostates;
static struct webostate_s *webogenerating;
static int webogeneratingstate;	//1 if generating, 0 if not, for waiting for sync.
static void R_DestroyWorldEBO(struct webostate_s *es)
{
	int i;
	if (!es)
		return;

	for (i = 0; i < es->numbatches; i++)
	{
		if (es->batches[i].inefficient)
		{
			BZ_Free(es->batches[i].m.xyz_array);
			BZ_Free(es->batches[i].m.st_array);
			BZ_Free(es->batches[i].m.lmst_array[0]);
			BZ_Free(es->batches[i].m.normals_array);
			BZ_Free(es->batches[i].m.snormals_array);
			BZ_Free(es->batches[i].m.tnormals_array);
		}
		BZ_Free(es->batches[i].idxbuffer);
		BZ_Free(es->batches[i].list);
	}
	BZ_Free(es->litsurfs);

#ifdef GLQUAKE
	if (qrenderer == QR_OPENGL)
	{
		if (es->ebo.gl.vbo)
			qglDeleteBuffersARB(1, &es->ebo.gl.vbo);
		if (es->vbo.gl.vbo)
			qglDeleteBuffersARB(1, &es->vbo.gl.vbo);
	}
#endif
#ifdef VKQUAKE
	if (qrenderer == QR_VULKAN)
		BE_VBO_Destroy(&es->ebo, es->ebomem);
#endif
	BZ_Free(es);
}
void R_GeneratedWorldEBO(void *ctx, void *data, size_t a_, size_t b_)
{
	double starttime = Sys_DoubleTime();
	size_t idxcount, vertcount;
	unsigned int i;
	model_t *mod;
	batch_t *b, *batch;
	mesh_t *m;
	int sortid;
	struct webostate_s *webostate = ctx;
	webostate->next = webostates;
	webostates = webostate;
	webogenerating = NULL;
	webogeneratingstate = 0;
	weborelighting = false;
	webo_blocklightmapupdates = 1;
	mod = webostate->wmodel;

	webostate->lastvalid = cls.framecount;

	for (i = 0, idxcount = 0, vertcount = 0; i < webostate->numbatches; i++)
	{
		idxcount += webostate->batches[i].numidx;
		vertcount += webostate->batches[i].m.numvertexes;
	}
#ifdef GLQUAKE
	if (qrenderer == QR_OPENGL)
	{
		GL_DeselectVAO();

		if (vertcount)
		{
			size_t vc;
			vbo_t *vbo;
			size_t v_coord	= 0;
			size_t v_tc		= v_coord	+ sizeof(vecV_t)*vertcount;
			size_t v_lmtc	= v_tc		+ sizeof(vec2_t)*vertcount;
			size_t v_norm	= v_lmtc	+ sizeof(vec2_t)*vertcount;
			size_t v_snorm	= v_norm	+ sizeof(vec3_t)*vertcount;
			size_t v_tnorm	= v_snorm	+ sizeof(vec3_t)*vertcount;
			size_t v_colour	= v_tnorm	+ sizeof(vec3_t)*vertcount;
			size_t vbosize	= v_colour	+ sizeof(vec4_t)*vertcount;

			if (!webostate->vbo.gl.vbo)
				qglGenBuffersARB(1, &webostate->vbo.gl.vbo);
			GL_SelectVBO(webostate->vbo.gl.vbo);
			qglBufferDataARB(GL_ARRAY_BUFFER_ARB, vbosize, NULL, GL_STATIC_DRAW_ARB);
			for (i = 0, vertcount = 0; i < webostate->numbatches; i++)
			{
				if (webostate->batches[i].inefficient)
				{
					vc = webostate->batches[i].m.numvertexes;

					vbo = &webostate->batches[i].vbo;
					vbo->coord.gl.vbo		= webostate->vbo.gl.vbo;	vbo->coord.gl.addr		= (char*)v_coord	+ sizeof(vecV_t)*vertcount;
					vbo->texcoord.gl.vbo	= webostate->vbo.gl.vbo;	vbo->texcoord.gl.addr	= (char*)v_tc		+ sizeof(vec2_t)*vertcount;
					vbo->lmcoord[0].gl.vbo	= webostate->vbo.gl.vbo;	vbo->lmcoord[0].gl.addr = (char*)v_lmtc		+ sizeof(vec2_t)*vertcount;
					vbo->normals.gl.vbo		= webostate->vbo.gl.vbo;	vbo->normals.gl.addr	= (char*)v_norm		+ sizeof(vec3_t)*vertcount;
					vbo->svector.gl.vbo		= webostate->vbo.gl.vbo;	vbo->svector.gl.addr	= (char*)v_snorm	+ sizeof(vec3_t)*vertcount;
					vbo->tvector.gl.vbo		= webostate->vbo.gl.vbo;	vbo->tvector.gl.addr	= (char*)v_tnorm	+ sizeof(vec3_t)*vertcount;
					vbo->colours[0].gl.vbo	= webostate->vbo.gl.vbo;	vbo->colours[0].gl.addr	= (char*)v_colour	+ sizeof(vec4_t)*vertcount;

					qglBufferSubDataARB(GL_ARRAY_BUFFER_ARB,(qintptr_t)vbo->coord.gl.addr,		vc*sizeof(vecV_t), webostate->batches[i].m.xyz_array);
					qglBufferSubDataARB(GL_ARRAY_BUFFER_ARB,(qintptr_t)vbo->texcoord.gl.addr,	vc*sizeof(vec2_t), webostate->batches[i].m.st_array);
					qglBufferSubDataARB(GL_ARRAY_BUFFER_ARB,(qintptr_t)vbo->lmcoord[0].gl.addr,	vc*sizeof(vec2_t), webostate->batches[i].m.lmst_array[0]);
					qglBufferSubDataARB(GL_ARRAY_BUFFER_ARB,(qintptr_t)vbo->normals.gl.addr,	vc*sizeof(vec3_t), webostate->batches[i].m.normals_array);
					qglBufferSubDataARB(GL_ARRAY_BUFFER_ARB,(qintptr_t)vbo->svector.gl.addr,	vc*sizeof(vec3_t), webostate->batches[i].m.snormals_array);
					qglBufferSubDataARB(GL_ARRAY_BUFFER_ARB,(qintptr_t)vbo->tvector.gl.addr,	vc*sizeof(vec3_t), webostate->batches[i].m.tnormals_array);
					qglBufferSubDataARB(GL_ARRAY_BUFFER_ARB,(qintptr_t)vbo->colours[0].gl.addr,	vc*sizeof(vec4_t), webostate->batches[i].m.colors4f_array[0]);
					webostate->batches[i].m.vbofirstvert = 0;
					vertcount += vc;
				}
			}
		}

		webostate->ebo.gl.addr = NULL;
		if (!webostate->ebo.gl.vbo)
			qglGenBuffersARB(1, &webostate->ebo.gl.vbo);
		GL_SelectEBO(webostate->ebo.gl.vbo);
		qglBufferDataARB(GL_ELEMENT_ARRAY_BUFFER_ARB, idxcount*sizeof(index_t), NULL, GL_STATIC_DRAW_ARB);
		for (i = 0, idxcount = 0; i < webostate->numbatches; i++)
		{
			qglBufferSubDataARB(GL_ELEMENT_ARRAY_BUFFER_ARB, idxcount*sizeof(index_t), webostate->batches[i].numidx*sizeof(index_t), webostate->batches[i].idxbuffer);
//			BZ_Free(webostate->batches[i].idxbuffer);
//			webostate->batches[i].idxbuffer = NULL;
			webostate->batches[i].firstidx = idxcount;
			idxcount += webostate->batches[i].numidx;
		}
	}
#endif
#ifdef VKQUAKE
	if (qrenderer == QR_VULKAN)
	{	//this malloc is stupid.
		//with vulkan we really should be doing this on the worker instead, at least the staging part.
		index_t *indexes;
		if (webostate->ebomap && webostate->ebosize >= sizeof(*indexes) * idxcount)
			;	//can reuse it. it's not been drawn for several frames, so the gpu's done with it.
		else
		{
			BE_VBO_Destroy(&webostate->ebo, webostate->ebomem);
			memset(&webostate->ebo, 0, sizeof(webostate->ebo));
			webostate->ebomem = NULL;
			webostate->ebosize = sizeof(*indexes) * (idxcount + idxcount/4 + 4096);	//with some spare, so that it can be reused elsewhere.
			webostate->ebomap = idxcount?VKBE_EBO_CreateMapped(webostate->ebosize, &webostate->ebo, &webostate->ebomem):NULL;
		}
		if (webostate->ebomap)
			indexes = webostate->ebomap;
		else
			indexes = malloc(sizeof(*indexes) * idxcount);
		for (i = 0, idxcount = 0; i < webostate->numbatches; i++)
		{
			memcpy(indexes + idxcount, webostate->batches[i].idxbuffer, webostate->batches[i].numidx*sizeof(index_t));
//			BZ_Free(webostate->batches[i].idxbuffer);
//			webostate->batches[i].idxbuffer = NULL;
			webostate->batches[i].firstidx = idxcount;
			idxcount += webostate->batches[i].numidx;
		}
		if (webostate->ebomap)
			;
		else if (idxcount)
			BE_VBO_Finish(NULL, indexes, sizeof(*indexes) * idxcount, &webostate->ebo, NULL, &webostate->ebomem);
		else
		{
			memset(&webostate->ebo, 0, sizeof(webostate->ebo));
			webostate->ebomem = NULL;
		}
		if (!webostate->ebomap)
			free(indexes);

		vertcount = 0; //unsupported for now.
	}
#endif

	//should be doing this on the worker, but whatever
	for (i = 0, sortid = 0; sortid < SHADER_SORT_COUNT; sortid++)
	{
		webostate->rbatches[sortid] = NULL;
		for (batch = mod->batches[sortid]; batch != NULL; batch = batch->next, i++)
		{
			if (batch->shader->flags & SHADER_NODRAW)
				continue;

			if (webostate->batches[i].numlist)
			{	//drawn from the model's own vertices+indexes, as normal.
				webostate->batches[i].shown = webostate->batches[i].list + webostate->batches[i].maxlist;
				b = &webostate->batches[i].b;
				memcpy(b, batch, sizeof(*b));
				b->mesh = webostate->batches[i].shown;
				b->firstmesh = b->meshes = 0;	//see Surf_CullWorldEBO
				b->next = webostate->rbatches[sortid];
				webostate->rbatches[sortid] = b;
				continue;
			}

			if (!webostate->batches[i].numidx)
				continue;

			m = &webostate->batches[i].m;
			webostate->batches[i].pm = m;
			b = &webostate->batches[i].b;
			memcpy(b, batch, sizeof(*b));

			b->mesh = &webostate->batches[i].pm;
			b->meshes = 1;
			b->vbo = &webostate->batches[i].vbo;
			if (webostate->batches[i].inefficient)
			{	//we had to generate new buffers because there's something evil in the shader..
				m->indexes = webostate->batches[i].idxbuffer;
				b->vbo->vao = 0;
			}
			else
			{
				*b->vbo = *batch->vbo;
				if (b->shader->flags & SHADER_NEEDSARRAYS)
				{	//this ebo cache stuff tracks only indexes, we don't know the actual surfs any more.
					//if NEEDSARRAYS is flagged then the cpu will need access to the mesh data - which it doesn't have.
					//while we could figure out this info, there would be a lot of vertexes that are not referenced, which would be horrendously slow.
					if (b->shader->flags & SHADER_SKY)
						continue;
					b->shader = R_RegisterShader_Vertex(mod, "unsupported");
				}
				m->numvertexes = webostate->batches[i].b.vbo->vertcount;
			}
			b->vbo->indicies = webostate->ebo;
			b->vbo->vao = 0;
			m->numindexes = webostate->batches[i].numidx;
			m->vbofirstelement = webostate->batches[i].firstidx;


			b->next = webostate->rbatches[sortid];
			webostate->rbatches[sortid] = b;
		}
	}

	r_loaderstalltime += Sys_DoubleTime() - starttime;
}
//works out which of the separate surfaces are on screen. returns false if the shaders have changed enough that it needs rebuilding.
static qboolean Surf_CullWorldEBO(struct webostate_s *es)
{
	int i, j, p, v;
	batch_t *batch;
	mesh_t *mesh;
	struct wesbatch_s *eb;
	int sortid;

	if (es->wmodel->fromgame == fg_quake || es->wmodel->fromgame == fg_halflife)
		for (sortid = 0; sortid < SHADER_SORT_COUNT; sortid++)
			for (batch = es->wmodel->batches[sortid]; batch != NULL; batch = batch->next)
				if (batch->shader && es->batches[batch->user.bmodel.ebobatch].aslist != !!(batch->shader->flags & WEBO_ASLIST))
					return false;

	for (i = 0; i < es->numbatches; i++)
	{
		eb = &es->batches[i];
		if (!eb->numlist || !eb->shown)
			continue;
		eb->b.firstmesh = eb->b.meshes = 0;
		for (j = 0; j < eb->numlist; j++)
		{
			mesh = eb->list[j];
			for (p = 0; p < r_refdef.frustum_numplanes; p++)
			{
				for (v = 0; v < mesh->numvertexes; v++)
					if (DotProduct(mesh->xyz_array[v], r_refdef.frustum[p].normal) >= r_refdef.frustum[p].dist)
						break;
				if (v == mesh->numvertexes)
					break;	//all of it's outside
			}
			if (p == r_refdef.frustum_numplanes)
				eb->shown[eb->b.meshes++] = mesh;
		}
	}
	return true;
}
#ifdef Q1BSPS
//remembers which surfaces' lightmaps can change, for R_RelightWorldEBO
static void Surf_NoteLitSurface(struct webostate_s *es, msurface_t *surf)
{
	int maps;
	qboolean flickers = false;
	if (surf->lightmaptexturenums[0]<0 || !surf->samples)
		return;	//(style 0 is always noticed)
	for (maps = 0; maps < MAXCPULIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE; maps++)
	{
		es->usesstyle[surf->styles[maps]] = true;
		if (surf->styles[maps])
			flickers = true;
	}
	if (!flickers)
		return;
	if (es->numlitsurfs == es->maxlitsurfs)
	{
		es->maxlitsurfs = es->maxlitsurfs*2 + 256;
		es->litsurfs = BZ_Realloc(es->litsurfs, es->maxlitsurfs*sizeof(*es->litsurfs));
	}
	es->litsurfs[es->numlitsurfs++] = surf;
}
static void Surf_SimpleWorld_Q1BSP(struct webostate_s *es, qbyte *pvs)
{
	mleaf_t		*leaf;
	msurface_t	*surf, **mark, **end;
	mesh_t		*mesh;
	model_t *wmodel = es->wmodel;
	int l = wmodel->numclusters;
	int fc = es->framecount;
	int i;
	int s, f, lastface;
	struct wesbatch_s *eb;
	for (leaf = wmodel->leafs+l; l-- > 0; leaf--)
	{
		if ((pvs[l>>3] & (1u<<(l&7))) && leaf->nummarksurfaces)
		{
			mark = leaf->firstmarksurface;
			end = mark+leaf->nummarksurfaces;
			while(mark < end)
			{
				surf = *mark++;
				if (surf->webovisframe != fc)	//(not visframe, as the main thread might be drawing a reflection at the same time)
				{
					surf->webovisframe = fc;
					Surf_RenderDynamicLightmaps_Worker (wmodel, surf, es->lightstylevalues);
					Surf_NoteLitSurface(es, surf);

					mesh = surf->mesh;
					eb = &es->batches[surf->sbatch->user.bmodel.ebobatch];
					if (eb->aslist)
					{
						if (eb->numlist == eb->maxlist)
						{
							eb->maxlist = eb->maxlist*2 + 32;
							eb->list = BZ_Realloc(eb->list, eb->maxlist*2 * sizeof(*eb->list));
						}
						eb->list[eb->numlist++] = mesh;
						continue;
					}
					if (eb->maxidx < eb->numidx + mesh->numindexes)
					{
						//FIXME: pre-allocate
						eb->maxidx = eb->numidx + mesh->numindexes + 512;
						eb->idxbuffer = BZ_Realloc(eb->idxbuffer, eb->maxidx * sizeof(index_t));
					}

					if (eb->inefficient)
					{	//slow path that needs to create new VBOs on the fly too.
						if (eb->maxverts < eb->m.numvertexes + mesh->numvertexes)
						{
							//FIXME: pre-allocate
							eb->maxverts = eb->m.numvertexes + mesh->numvertexes + 512;
							eb->m.xyz_array			= BZ_Realloc(eb->m.xyz_array,			eb->maxverts * sizeof(*eb->m.xyz_array));
							eb->m.st_array			= BZ_Realloc(eb->m.st_array,			eb->maxverts * sizeof(*eb->m.st_array));
							eb->m.lmst_array[0]		= BZ_Realloc(eb->m.lmst_array[0],		eb->maxverts * sizeof(*eb->m.lmst_array[0]));
							eb->m.normals_array		= BZ_Realloc(eb->m.normals_array,		eb->maxverts * sizeof(*eb->m.normals_array));
							eb->m.snormals_array	= BZ_Realloc(eb->m.snormals_array,		eb->maxverts * sizeof(*eb->m.snormals_array));
							eb->m.tnormals_array	= BZ_Realloc(eb->m.tnormals_array,		eb->maxverts * sizeof(*eb->m.tnormals_array));
							eb->m.colors4f_array[0]	= BZ_Realloc(eb->m.colors4f_array[0],	eb->maxverts * sizeof(*eb->m.colors4f_array[0]));
						}

						memcpy(eb->m.xyz_array+eb->m.numvertexes,		mesh->xyz_array,		sizeof(*eb->m.xyz_array)*mesh->numvertexes);
						memcpy(eb->m.st_array+eb->m.numvertexes,		mesh->st_array,			sizeof(*eb->m.st_array)*mesh->numvertexes);
						memcpy(eb->m.lmst_array[0]+eb->m.numvertexes,	mesh->lmst_array[0],	sizeof(*eb->m.lmst_array[0])*mesh->numvertexes);
						memcpy(eb->m.normals_array+eb->m.numvertexes,	mesh->normals_array,	sizeof(*eb->m.normals_array)*mesh->numvertexes);
						memcpy(eb->m.snormals_array+eb->m.numvertexes,	mesh->snormals_array,	sizeof(*eb->m.snormals_array)*mesh->numvertexes);
						memcpy(eb->m.tnormals_array+eb->m.numvertexes,	mesh->tnormals_array,	sizeof(*eb->m.tnormals_array)*mesh->numvertexes);
						memcpy(eb->m.colors4f_array[0]+eb->m.numvertexes,mesh->colors4f_array[0],sizeof(*eb->m.colors4f_array[0])*mesh->numvertexes);

						for (i = 0; i < mesh->numindexes; i++)
							eb->idxbuffer[eb->numidx+i] = mesh->indexes[i] + eb->m.numvertexes;
						eb->m.numvertexes+=mesh->numvertexes;
					}
					else
					{
						for (i = 0; i < mesh->numindexes; i++)
							eb->idxbuffer[eb->numidx+i] = mesh->indexes[i] + mesh->vbofirstvert;
					}
					eb->numidx += mesh->numindexes;
				}
			}
		}
	}

	for (s = 1; s < wmodel->numsubmodels; s++)
	{
//		if (!es->bakedsubmodels[s])
//			continue;	//not baking this one (not currently visible or something)
		//FIXME: pvscull it here?
		lastface = wmodel->submodels[s].firstface + wmodel->submodels[s].numfaces;
		for (f = wmodel->submodels[s].firstface; f < lastface; f++)
		{
			surf = wmodel->surfaces+f;

			Surf_RenderDynamicLightmaps_Worker (wmodel, surf, es->lightstylevalues);
			Surf_NoteLitSurface(es, surf);
/*
			mesh = surf->mesh;
			eb = &es->batches[surf->sbatch->webobatch];
			if (eb->maxidx < eb->numidx + mesh->numindexes)
			{
				//FIXME: pre-allocate
				eb->maxidx = eb->numidx + surf->mesh->numindexes + 512;
				eb->idxbuffer = BZ_Realloc(eb->idxbuffer, eb->maxidx * sizeof(index_t));
			}
			for (i = 0; i < mesh->numindexes; i++)
				eb->idxbuffer[eb->numidx+i] = mesh->indexes[i] + mesh->vbofirstvert;
			eb->numidx += mesh->numindexes;*/
		}
	}
}
#endif
#if defined(Q2BSPS) || defined(Q3BSPS)
static void Surf_SimpleWorld_Q3BSP(struct webostate_s *es, qbyte *pvs)
{
	mleaf_t		*leaf;
	msurface_t	*surf, **mark, **end;
	mesh_t		*mesh;
	model_t *wmodel = es->wmodel;
	int l = wmodel->numleafs;	//is this doing submodels too?
	int c;
	int fc = es->framecount;
	for (leaf = wmodel->leafs; l --> 0; leaf++)
	{
		c = leaf->cluster;
		if (c < 0 || !leaf->parent)
			continue;	//o.O
		if ((pvs[c>>3] & (1u<<(c&7))) && leaf->nummarksurfaces && (((unsigned)leaf->area>=MAX_Q2MAP_AREAS)||es->areamask[leaf->area>>3]&1<<(leaf->area&7)))
		{
			mark = leaf->firstmarksurface;
			end = mark+leaf->nummarksurfaces;
			while(mark < end)
			{
				surf = *mark++;
				if (surf->visframe != fc)
				{
					int i;
					struct wesbatch_s *eb;
					surf->visframe = fc;

					mesh = surf->mesh;
					eb = &es->batches[surf->sbatch->user.bmodel.ebobatch];
					if (eb->maxidx < eb->numidx + mesh->numindexes)
					{
						//FIXME: pre-allocate
						eb->maxidx = eb->numidx + mesh->numindexes + 512;
						eb->idxbuffer = BZ_Realloc(eb->idxbuffer, eb->maxidx * sizeof(index_t));
					}
					if (eb->inefficient)
					{	//slow path that needs to create a single ram-backed mesh

						//FIXME: for portal/refract surfaces, track surfaces for refract pvs info
						if (eb->maxverts < eb->m.numvertexes + mesh->numvertexes)
						{
							//FIXME: pre-allocate
							eb->maxverts = eb->m.numvertexes + mesh->numvertexes + 512;
							eb->m.xyz_array		= BZ_Realloc(eb->m.xyz_array,		eb->maxverts * sizeof(*eb->m.xyz_array));
							eb->m.st_array		= BZ_Realloc(eb->m.st_array,		eb->maxverts * sizeof(*eb->m.st_array));
							eb->m.lmst_array[0]	= BZ_Realloc(eb->m.lmst_array[0],	eb->maxverts * sizeof(*eb->m.lmst_array[0]));
							eb->m.normals_array	= BZ_Realloc(eb->m.normals_array,	eb->maxverts * sizeof(*eb->m.normals_array));
							eb->m.snormals_array= BZ_Realloc(eb->m.snormals_array,	eb->maxverts * sizeof(*eb->m.snormals_array));
							eb->m.tnormals_array= BZ_Realloc(eb->m.tnormals_array,	eb->maxverts * sizeof(*eb->m.tnormals_array));
							eb->m.colors4f_array[0]= BZ_Realloc(eb->m.colors4f_array[0],eb->maxverts * sizeof(*eb->m.colors4f_array[0]));
						}
						memcpy(eb->m.numvertexes+eb->m.xyz_array,		mesh->xyz_array,		sizeof(*eb->m.xyz_array)*mesh->numvertexes);
						memcpy(eb->m.numvertexes+eb->m.st_array,		mesh->st_array,			sizeof(*eb->m.st_array)*mesh->numvertexes);
						memcpy(eb->m.numvertexes+eb->m.lmst_array[0],	mesh->lmst_array[0],	sizeof(*eb->m.lmst_array[0])*mesh->numvertexes);
						memcpy(eb->m.numvertexes+eb->m.normals_array,	mesh->normals_array,	sizeof(*eb->m.normals_array)*mesh->numvertexes);
						memcpy(eb->m.numvertexes+eb->m.snormals_array,	mesh->snormals_array,	sizeof(*eb->m.snormals_array)*mesh->numvertexes);
						memcpy(eb->m.numvertexes+eb->m.tnormals_array,	mesh->tnormals_array,	sizeof(*eb->m.tnormals_array)*mesh->numvertexes);
						memcpy(eb->m.numvertexes+eb->m.colors4f_array[0],mesh->colors4f_array[0],sizeof(*eb->m.colors4f_array[0])*mesh->numvertexes);

						for (i = 0; i < mesh->numindexes; i++)
							eb->idxbuffer[eb->numidx+i] = mesh->indexes[i] + eb->m.numvertexes;
						eb->m.numvertexes+=mesh->numvertexes;
					}
					else
					{	//using the general prebaked entire-batch vbos
						for (i = 0; i < mesh->numindexes; i++)
							eb->idxbuffer[eb->numidx+i] = mesh->indexes[i] + mesh->vbofirstvert;
					}
					eb->numidx += mesh->numindexes;
				}
			}
		}
	}
}
#endif
void R_GenWorldEBO(void *ctx, void *data, size_t a, size_t b)
{
	int i;
	struct webostate_s *es = ctx;
	qbyte *pvs;

	int sortid;
	batch_t *batch;
	qboolean inefficient;

	memset(es->usesstyle, 0, sizeof(es->usesstyle));
	es->usesstyle[0] = true;
	es->numlitsurfs = 0;

	if (!es->numbatches)
	{
		es->numbatches = es->wmodel->numbatches;

		for (i = 0; i < es->numbatches; i++)
		{
			es->batches[i].firstidx = 0;
			es->batches[i].numidx = 0;
			es->batches[i].maxidx = 0;
			es->batches[i].idxbuffer = NULL;
			es->batches[i].inefficient = false;
			es->batches[i].aslist = false;
			es->batches[i].list = es->batches[i].shown = NULL;
			es->batches[i].numlist = es->batches[i].maxlist = 0;

			es->batches[i].maxverts = 0;
			memset(&es->batches[i].m, 0, sizeof(es->batches[i].m));
			memset(&es->batches[i].vbo, 0, sizeof(es->batches[i].vbo));
		}
	}
	else
	{
		for (i = 0; i < es->numbatches; i++)
		{
			es->batches[i].firstidx = 0;
			es->batches[i].numidx = 0;
			es->batches[i].numlist = 0;
			es->batches[i].m.numvertexes = 0;
		}
	}

	//set to 2 to reveal the inefficient surfaces...
	for (sortid = 0; sortid < SHADER_SORT_COUNT; sortid++)
		for (batch = es->wmodel->batches[sortid]; batch != NULL; batch = batch->next)
		{
			inefficient = false;
			es->batches[batch->user.bmodel.ebobatch].aslist = batch->shader && (batch->shader->flags & WEBO_ASLIST) && (es->wmodel->fromgame == fg_quake || es->wmodel->fromgame == fg_halflife);
			if (r_temporalscenecache.ival < 2)
			{
#if MAXRLIGHTMAPS > 1
				if (batch->lmlightstyle[1] != INVALID_LIGHTSTYLE || batch->vtlightstyle[1] != INVALID_VLIGHTSTYLE)
					continue;	//not supported here, show fallback shader instead (would work but with screwed lighting, we prefer a better-defined result).
#endif
				if (!batch->shader)
					inefficient = true;
				else if ((batch->shader->flags & SHADER_NEEDSARRAYS) && !es->batches[batch->user.bmodel.ebobatch].aslist)
					inefficient = true;
			}
			if (es->batches[batch->user.bmodel.ebobatch].inefficient != inefficient)
			{
				es->batches[batch->user.bmodel.ebobatch].inefficient = inefficient;
				if (!inefficient)
				{
					if (es->batches[i].inefficient)
					{
						BZ_Free(es->batches[i].m.xyz_array);
						BZ_Free(es->batches[i].m.st_array);
						BZ_Free(es->batches[i].m.lmst_array[0]);
						BZ_Free(es->batches[i].m.normals_array);
						BZ_Free(es->batches[i].m.snormals_array);
						BZ_Free(es->batches[i].m.tnormals_array);
					}
					BZ_Free(es->batches[i].idxbuffer);

					memset(&es->batches[i], 0, sizeof(es->batches[i]));
				}
			}
		}

	//maybe we should just use fatpvs instead, and wait for completion when outside?
	if (r_novis.ival)
	{
		if (es->pvs.buffersize < es->wmodel->pvsbytes)
			es->pvs.buffer = BZ_Realloc(es->pvs.buffer, es->pvs.buffersize=es->wmodel->pvsbytes);
		memset(es->pvs.buffer, 0xff, es->pvs.buffersize);
		pvs = es->pvs.buffer;
	}
	else if (es->cluster[1] != -1 && es->cluster[0] != es->cluster[1])
	{	//view is near to a water boundary. this implies the water crosses the near clip plane. we need both leafs.
		pvs = es->wmodel->funcs.ClusterPVS(es->wmodel, es->cluster[0], &es->pvs, PVM_REPLACE);
		pvs = es->wmodel->funcs.ClusterPVS(es->wmodel, es->cluster[1], &es->pvs, PVM_MERGE);
	}
	else
		pvs = es->wmodel->funcs.ClusterPVS(es->wmodel, es->cluster[0], &es->pvs, PVM_REPLACE);

#if defined(Q2BSPS) || defined(Q3BSPS)
	if (es->wmodel->fromgame == fg_quake2 || es->wmodel->fromgame == fg_quake3)
		Surf_SimpleWorld_Q3BSP(es, pvs);
	else
#endif
#ifdef Q1BSPS
	if (es->wmodel->fromgame == fg_quake || es->wmodel->fromgame == fg_halflife)
		Surf_SimpleWorld_Q1BSP(es, pvs);
	else
#endif
	{
		//panic
	}

	COM_AddWork(WG_MAIN, R_GeneratedWorldEBO, es, NULL, 0, 0);
}
//for when only the lightstyles changed. most maps have lights that flicker 10 times a second, so this avoids sorting and uploading everything each time.
static void R_RelitWorldEBO(void *ctx, void *data, size_t a, size_t b)
{
	webogenerating = NULL;
	webogeneratingstate = 0;
	weborelighting = false;
	if (a)
	{	//gave up part way. it needs doing again if we come back to it. don't upload anything until something's finished.
		struct webostate_s *es = ctx;
		int i;
		for (i = 1; i < cl_max_lightstyles; i++)
			es->lightstylevalues[i] = -1;
	}
	else
		webo_blocklightmapupdates = 1;
}
static void R_RelightWorldEBO(void *ctx, void *data, size_t a, size_t b)
{
	struct webostate_s *es = ctx;
	int i;
	for (i = 0; i < es->numlitsurfs && !weborelightcancel; i++)
		Surf_RenderDynamicLightmaps_Worker (es->wmodel, es->litsurfs[i], es->lightstylevalues);
	COM_AddWork(WG_MAIN, R_RelitWorldEBO, es, NULL, i < es->numlitsurfs, 0);
}
cvar_t r_temporalscenecache					= CVARAFD ("r_temporalscenecache", "", "r_scenecache", CVAR_ARCHIVE, "Controls whether to generate+reuse a scene cache over multiple frames. This is generated on a separate thread to avoid any associated costs. This can significantly boost framerates on complex maps, but can also stress the gpu more (performance tradeoff that varies per map). An outdated cache may be used if the cache takes too long to build (eg: lightmap animations), which could cause the odd glitch when moving fast (but retain more consistent framerates - another tradeoff).\n0: Tranditional quake rendering.\n1: Generate+Use the scene cache.");
#else
cvar_t r_temporalscenecache					= CVARAFD ("r_temporalscenecache", "", "r_scenecache", CVAR_NOSET, "Controls whether to generate+reuse a scene cache over multiple frames. This is generated on a separate thread to avoid any associated costs. This can significantly boost framerates on complex maps, but can also stress the gpu more (performance tradeoff that varies per map). An outdated cache may be used if the cache takes too long to build (eg: lightmap animations), which could cause the odd glitch when moving fast (but retain more consistent framerates - another tradeoff).\n0: Tranditional quake rendering.\n1: Generate+Use the scene cache.");
#endif

#if defined(GLQUAKE) || defined(VKQUAKE)
/*
reflective (and see-through) water. each reflection draws the whole scene again, which is far too slow for maps with lots of pools and waterfalls. so:
batches of water at the same height and angle share a reflection, water that can't be seen from here doesn't get one, and only the most noticeable few do otherwise.
what's below the surface has (usually) been drawn already, so it can come from a copy of the screen.
*/
r_water_t r_water;

#define WATERSTATES 256
#define WATERSPOTS 4
static struct
{	//whether each batch can be seen. a few random spots get checked each frame, so this has to remember what they found or it'd flicker.
	const void *key1, *key2;
	double time;	//last updated
	double seen;	//last time that any of it was in sight
	vec3_t spot[WATERSPOTS];	//where. these get checked again each frame, as a small bit of water is hard to find at random.
	int numspots;
	float score;	//how much of the screen it takes up, and how reflective it is from here.
} r_waterstate[WATERSTATES];
static plane_t r_waterlast[WATERREFLECTIONS];	//what got reflections last frame.
static int r_numwaterlast;

static void R_Water_ToWorld(const entity_t *ent, const vec3_t in, vec3_t out, qboolean direction)
{
	int i;
	if (ent == &r_worldentity)
		VectorCopy(in, out);
	else for (i = 0; i < 3; i++)
		out[i] = in[0]*ent->axis[0][i] + in[1]*ent->axis[1][i] + in[2]*ent->axis[2][i] + (direction?0:ent->origin[i]);
}
static float R_Water_Random(void)
{
	return (rand()&0x7fff) * (1.0f/0x7fff);
}
static qboolean R_Water_MeshCentre(const batch_t *b, const mesh_t *mesh, float ofs, vec3_t out)
{
	int i;
	vec3_t c, n = {0,0,1};
	if (!mesh->xyz_array || !mesh->numvertexes)
		return false;
	VectorClear(c);
	for (i = 0; i < mesh->numvertexes; i++)
		VectorAdd(c, mesh->xyz_array[i], c);
	VectorScale(c, 1.0f/mesh->numvertexes, c);
	if (mesh->normals_array)
		VectorCopy(mesh->normals_array[0], n);
	VectorMA(c, ofs, n, c);
	R_Water_ToWorld(b->ent, c, out, false);
	return true;
}
//picks some random spot on the surface. returns the area that it stands for.
static float R_Water_Spot(const batch_t *b, vec3_t out)
{
	int nummeshes = b->meshes - b->firstmesh, i;
	const mesh_t *mesh = b->mesh[b->firstmesh + (rand() % nummeshes)];
	vec3_t e1, e2, n, p;
	float s, t, scale;
	const float *v0, *v1, *v2;
	if (!mesh->xyz_array || mesh->numvertexes < 3)
		return 0;
	i = rand() % (mesh->numvertexes-2);
	if (b->ent == &r_worldentity)
		v0 = mesh->xyz_array[0];	//each mesh is one convex polygon
	else
		v0 = mesh->xyz_array[i];	//lots of polygons merged into one, but most neighbouring verts are part of the same one.
	v1 = mesh->xyz_array[i+1];
	v2 = mesh->xyz_array[i+2];
	s = R_Water_Random();
	t = R_Water_Random();
	if (s + t > 1)
	{
		s = 1-s;
		t = 1-t;
	}
	VectorSubtract(v1, v0, e1);
	VectorSubtract(v2, v0, e2);
	CrossProduct(e1, e2, n);
	scale = 0.5f * (mesh->numvertexes-2) * nummeshes;
	VectorMA(v0, s, e1, p);
	VectorMA(p, t, e2, p);
	R_Water_ToWorld(b->ent, p, out, false);
	return VectorLength(n) * scale;
}

static float R_Water_Reflectivity(float c)
{	//(more at low angles)
	return 0.05 + 0.9*(1-c)*(1-c)*(1-c);
}
//looks in a random direction. if the water's plane is there, returns whether the batch covers it.
static qboolean R_Water_Look(const batch_t *b, const plane_t *plane, vec3_t out, float *c)
{
	vec3_t dir, e, d, x;
	float sx = (R_Water_Random()*2-1) / r_refdef.m_projection_std[0];
	float sy = (R_Water_Random()*2-1) / r_refdef.m_projection_std[5];
	float t, s;
	unsigned int m;
	int i, sides;
	VectorMA(vpn, sx, vright, dir);
	VectorMA(dir, sy, vup, dir);
	VectorNormalize(dir);
	t = DotProduct(dir, plane->normal);
	if (fabs(t) < 0.0001)
		return false;
	*c = fabs(t);
	t = (plane->dist - DotProduct(r_refdef.vieworg, plane->normal)) / t;
	if (t <= 0)
		return false;
	VectorMA(r_refdef.vieworg, t, dir, out);
	if (b->ent != &r_worldentity)
	{	//its polygons are all merged together, so its bounds will have to do.
		VectorSubtract(out, b->ent->origin, d);
		x[0] = DotProduct(d, b->ent->axis[0]);
		x[1] = DotProduct(d, b->ent->axis[1]);
		x[2] = DotProduct(d, b->ent->axis[2]);
		for (i = 0; i < 3; i++)
			if (x[i] < b->ent->model->mins[i]-1 || x[i] > b->ent->model->maxs[i]+1)
				return false;
		return true;
	}
	for (m = b->firstmesh; m < b->meshes; m++)
	{
		const mesh_t *mesh = b->mesh[m];
		if (!mesh->xyz_array)
			continue;
		for (i = 0, sides = 0; i < mesh->numvertexes && sides != 3; i++)
		{
			const float *v0 = mesh->xyz_array[i], *v1 = mesh->xyz_array[(i+1)%mesh->numvertexes];
			VectorSubtract(v1, v0, e);
			VectorSubtract(out, v0, d);
			CrossProduct(e, d, x);
			s = DotProduct(x, plane->normal);
			sides |= (s > 0)?1:((s < 0)?2:0);
		}
		if (sides != 3)
			return true;	//inside all of its edges
	}
	return false;
}
static qboolean R_Water_OnScreen(const vec3_t point)
{
	int i;
	for (i = 0; i < r_refdef.frustum_numplanes; i++)
		if (DotProduct(point, r_refdef.frustum[i].normal) < r_refdef.frustum[i].dist)
			return false;
	return true;
}
static qboolean R_Water_InSight(const vec3_t point, const vec3_t norm)
{
	vec3_t p;
	trace_t tr;
	if (!cl.worldmodel->funcs.NativeTrace)
		return true;
	VectorMA(point, 1, norm, p);
	cl.worldmodel->funcs.NativeTrace(cl.worldmodel, 0, NULLFRAMESTATE, NULL, r_refdef.vieworg, p, vec3_origin, vec3_origin, false, MASK_WORLDSOLID, &tr);
	return tr.fraction == 1 || tr.startsolid;
}
//expands the bounds to include this batch.
static void R_Water_AddBounds(const batch_t *b, const float *mvp, float *mins, float *maxs)
{
	unsigned int m;
	int i, j, last;
	vec4_t p, l, c;
	vec3_t v;
	float f;
	for (m = b->firstmesh; m < b->meshes; m++)
	{
		const mesh_t *mesh = b->mesh[m];
		if (!mesh->xyz_array)
			continue;
		for (i = -1; i < mesh->numvertexes; i++)
		{
			last = (i < 0)?mesh->numvertexes-1:i;
			R_Water_ToWorld(b->ent, mesh->xyz_array[last], v, false);
			for (j = 0; j < 4; j++)
				p[j] = mvp[0+j]*v[0] + mvp[4+j]*v[1] + mvp[8+j]*v[2] + mvp[12+j];
			if (p[3] < 1 && b->ent != &r_worldentity)
			{	//partly behind us, and we can't tell where its polygons start and end.
				Vector2Set(mins, -1, -1);
				Vector2Set(maxs, 1, 1);
				return;
			}
			if (i >= 0 && (p[3] < 1) != (l[3] < 1))
			{	//this edge goes behind us, so stop just in front.
				f = (1 - l[3]) / (p[3] - l[3]);
				for (j = 0; j < 2; j++)
				{
					c[j] = l[j] + (p[j]-l[j])*f;
					mins[j] = min(mins[j], c[j]);
					maxs[j] = max(maxs[j], c[j]);
				}
			}
			if (p[3] >= 1)
				for (j = 0; j < 2; j++)
				{
					mins[j] = min(mins[j], p[j]/p[3]);
					maxs[j] = max(maxs[j], p[j]/p[3]);
				}
			Vector4Copy(p, l);
		}
	}
}
//narrows the frustum's sides to only include part of the screen.
void R_Water_Frustum(const float *proj, const float *view, const float *mins, const float *maxs)
{
	extern int SignbitsForPlane (mplane_t *out);
	float mvp[16], scale;
	int i, axis;
	mplane_t *p;
	if (r_refdef.frustum_numplanes < 4)
		return;
	Matrix4_Multiply(proj, view, mvp);
	for (i = 0; i < 4; i++)
	{
		p = &r_refdef.frustum[i];
		axis = i>>1;
		if (i & 1)
		{	//x <= max*w
			p->normal[0] = maxs[axis]*mvp[3] - mvp[axis];
			p->normal[1] = maxs[axis]*mvp[7] - mvp[4+axis];
			p->normal[2] = maxs[axis]*mvp[11] - mvp[8+axis];
			p->dist = -(maxs[axis]*mvp[15] - mvp[12+axis]);
		}
		else
		{	//x >= min*w
			p->normal[0] = mvp[axis] - mins[axis]*mvp[3];
			p->normal[1] = mvp[4+axis] - mins[axis]*mvp[7];
			p->normal[2] = mvp[8+axis] - mins[axis]*mvp[11];
			p->dist = -(mvp[12+axis] - mins[axis]*mvp[15]);
		}
		scale = 1/sqrt(DotProduct(p->normal, p->normal));
		VectorScale(p->normal, scale, p->normal);
		p->dist *= scale;
		p->type = PLANE_ANYZ;
		p->signbits = SignbitsForPlane(p);
	}
}

//some maps' visibility was built with solid-looking water, so whatever's on the other side doesn't get drawn.
//this has to be the same for the whole map: if it depended upon what's in view, the water would change as you look around.
static qboolean R_Water_IsSolid(const batch_t *b)
{
	static struct
	{
		const texture_t *texture;
		qboolean solid;
	} cache[32];
	static int numcache;
	static const void *cachekey[2];
	static int cacheserver;
	model_t *mod = cl.worldmodel;
	msurface_t *surf;
	const qbyte *vis;
	vec3_t front, back;
	int i, n, step, c1, c2, blocked = 0, total = 0;

	if (b->ent != &r_worldentity || !b->texture || !mod->surfaces || !mod->funcs.ClusterForPoint || !mod->funcs.ClusterPVS)
		return false;
	if (cachekey[0] != mod || cachekey[1] != mod->surfaces || cacheserver != cl.servercount)
	{
		cachekey[0] = mod;
		cachekey[1] = mod->surfaces;
		cacheserver = cl.servercount;
		numcache = 0;
	}
	for (i = 0; i < numcache; i++)
		if (cache[i].texture == b->texture)
			return cache[i].solid;

	for (i = 0, step = 0; i < mod->nummodelsurfaces; i++)
	{
		surf = mod->surfaces + mod->firstmodelsurface + i;
		if (surf->texinfo && surf->texinfo->texture == b->texture)
			step++;
	}
	step = 1 + step/64;	//no need to check all of them
	for (i = 0, n = 0; i < mod->nummodelsurfaces; i++)
	{
		surf = mod->surfaces + mod->firstmodelsurface + i;
		if (!surf->texinfo || surf->texinfo->texture != b->texture || !surf->mesh || (n++ % step))
			continue;
		if (!R_Water_MeshCentre(b, surf->mesh, 1, front) || !R_Water_MeshCentre(b, surf->mesh, -1, back))
			continue;
		c1 = mod->funcs.ClusterForPoint(mod, front, NULL);
		c2 = mod->funcs.ClusterForPoint(mod, back, NULL);
		if (c1 < 0 || c2 < 0)
			continue;
		vis = mod->funcs.ClusterPVS(mod, c1, NULL, PVM_FAST);
		total++;
		if (vis && !(vis[c2>>3] & (1<<(c2&7))))
			blocked++;
	}
	if (numcache == countof(cache))
		numcache = 0;
	cache[numcache].texture = b->texture;
	cache[numcache].solid = blocked*2 > total;
	return cache[numcache++].solid;
}
static void R_Water_Seen(int state, const vec3_t point)
{
	int i = r_waterstate[state].numspots;
	if (i < WATERSPOTS)
		r_waterstate[state].numspots++;
	else
		i = rand() % WATERSPOTS;
	VectorCopy(point, r_waterstate[state].spot[i]);
	r_waterstate[state].seen = realtime;
}
static void R_Water_AddBatches(batch_t **batches)
{
	batch_t *b;
	int s, i, j, samples;
	mesh_t *mesh;
	vec3_t norm, p, d;
	float dist, area, score, lookscore, k, c;
	const void *key1, *key2;
	r_waterplane_t *plane;

	for (s = SHADER_SORT_PORTAL; s < SHADER_SORT_COUNT; s++)
		for (b = batches[s]; b; b = b->next)
		{
			if (b->meshes == b->firstmesh)
				continue;
			if (b->buildmeshes)
				b->buildmeshes(b);
			if (!b->shader || !(b->shader->flags & (SHADER_HASREFLECT|SHADER_HASREFRACT|SHADER_HASREFRACTDEPTH)) || !Shader_IsReflectiveWater(b->shader))
				continue;
			mesh = b->mesh[b->firstmesh];
			if (!mesh->xyz_array || r_water.numbatches == countof(r_water.batch))
				continue;
			if (mesh->normals_array)
				R_Water_ToWorld(b->ent, mesh->normals_array[0], norm, true);
			else
				VectorSet(norm, 0, 0, 1);
			R_Water_ToWorld(b->ent, mesh->xyz_array[0], p, false);
			dist = DotProduct(p, norm);
			if (DotProduct(r_refdef.vieworg, norm) - dist < -r_refdef.mindist)
				continue;	//facing away, so it'll get culled.

			for (i = 0; i < r_water.numplanes; i++)
				if (fabs(r_water.plane[i].plane.dist - dist) < 0.25 && DotProduct(r_water.plane[i].plane.normal, norm) > 0.9999)
					break;
			if (i == countof(r_water.plane))
				continue;
			plane = &r_water.plane[i];
			if (i == r_water.numplanes)
			{
				memset(plane, 0, sizeof(*plane));
				VectorCopy(norm, plane->plane.normal);
				plane->plane.dist = dist;
				plane->view = -1;
				plane->screen = true;
				r_water.numplanes++;
			}
			if (b->shader->flags & SHADER_HASREFLECT)
				plane->canreflect = true;
			if (R_Water_IsSolid(b))
				plane->screen = false;
			r_water.batch[r_water.numbatches].batch = b;
			r_water.batch[r_water.numbatches].plane = i;
			r_water.numbatches++;

			//see how much of it is visible.
			key1 = (b->ent == &r_worldentity)?(const void*)b:(const void*)b->ent->model;
			key2 = b->texture;
			i = (((size_t)key1>>4) ^ ((size_t)key2>>6)) % WATERSTATES;
			for (j = 0; j < 8; j++, i = (i+1)%WATERSTATES)
				if ((r_waterstate[i].key1 == key1 && r_waterstate[i].key2 == key2) || realtime - r_waterstate[i].time > 1 || realtime < r_waterstate[i].time)
					break;
			if (r_waterstate[i].key1 != key1 || r_waterstate[i].key2 != key2 || realtime - r_waterstate[i].time > 0.25 || realtime < r_waterstate[i].time)
			{	//not seen recently, so there's no average yet.
				r_waterstate[i].key1 = key1;
				r_waterstate[i].key2 = key2;
				r_waterstate[i].seen = realtime - 60;
				r_waterstate[i].numspots = 0;
				samples = 32;
				k = 1;
			}
			else
			{
				samples = 4;
				k = 1 - exp(-2*(realtime - r_waterstate[i].time));
			}
			r_waterstate[i].time = realtime;
			for (j = 0; j < r_waterstate[i].numspots; )
			{
				if (R_Water_OnScreen(r_waterstate[i].spot[j]) && R_Water_InSight(r_waterstate[i].spot[j], norm))
				{
					r_waterstate[i].seen = realtime;
					j++;
				}
				else
				{	//forget it.
					r_waterstate[i].numspots--;
					VectorCopy(r_waterstate[i].spot[r_waterstate[i].numspots], r_waterstate[i].spot[j]);
				}
			}
			for (j = 0, score = 0; j < samples; j++)
			{
				area = R_Water_Spot(b, p);
				if (area <= 0)
					continue;
				if (!R_Water_OnScreen(p))
					continue;
				if (!R_Water_InSight(p, norm))
					continue;	//behind something
				R_Water_Seen(i, p);
				VectorSubtract(r_refdef.vieworg, p, d);
				dist = max(64, VectorLength(d));	//(not too close, as a few huge samples make for a poor average)
				c = fabs(DotProduct(d, norm)) / dist;
				score += area * c / (dist*dist) * R_Water_Reflectivity(c);
			}
			//that finds small far-away pools, but can miss a bit of a huge one that's right in front of us. so look in some random directions too.
			for (j = 0, lookscore = 0; j < samples*2; j++)
				if (R_Water_Look(b, &plane->plane, p, &c) && R_Water_InSight(p, norm))
				{
					R_Water_Seen(i, p);
					lookscore += R_Water_Reflectivity(c);
				}
			score = max(score*0.5f/samples, lookscore/(samples*2));	//(both are roughly the fraction of the screen that it covers)
			r_waterstate[i].score += (score - r_waterstate[i].score) * k;
			plane->score += r_waterstate[i].score;
			if (realtime - r_waterstate[i].seen < 1)
				plane->visible = true;
		}
}

//call this once per (non-recursive) view, after its batches are known.

r_waterprobe_t r_waterprobe[WATERPROBES];
static struct
{
	model_t *world;
	int servercount;
	double started;		//when we first needed any on this map
	int wanted;			//the one that's being drawn, or -1
	int frame;			//cls.framecount
	int done;			//how many sides were drawn this frame
} r_waterprobes = {NULL, 0, 0, -1};
typedef struct
{	//which picture a surface is using
	const shader_t *shader;
	const entity_t *ent;
	int lightmap;
	vec4_t plane;
	int cur, from;
	double start, seen;
} r_waterfade_t;
static r_waterfade_t r_waterfade[32];
void R_Water_ForgetProbes(void)
{
	memset(r_waterprobe, 0, sizeof(r_waterprobe));
	r_waterprobes.world = NULL;
	memset(r_waterfade, 0, sizeof(r_waterfade));
	r_waterprobes.wanted = -1;
}
static void R_Water_CheckProbes(void)
{
	if (r_waterprobes.world != cl.worldmodel || r_waterprobes.servercount != cl.servercount)
	{
		R_Water_ForgetProbes();
		r_waterprobes.world = cl.worldmodel;
		r_waterprobes.servercount = cl.servercount;
		r_waterprobes.started = 0;
	}
}
static void R_Water_NearestPoint(const vec3_t p, const vec3_t a, const vec3_t b, const vec3_t c, vec3_t out)
{	//the nearest bit of a triangle
	vec3_t ab, ac, ap, bp, cp;
	float d1, d2, d3, d4, d5, d6, va, vb, vc, s;
	VectorSubtract(b, a, ab);	VectorSubtract(c, a, ac);	VectorSubtract(p, a, ap);
	d1 = DotProduct(ab, ap);	d2 = DotProduct(ac, ap);
	if (d1 <= 0 && d2 <= 0)		{VectorCopy(a, out); return;}
	VectorSubtract(p, b, bp);
	d3 = DotProduct(ab, bp);	d4 = DotProduct(ac, bp);
	if (d3 >= 0 && d4 <= d3)	{VectorCopy(b, out); return;}
	vc = d1*d4 - d3*d2;
	if (vc <= 0 && d1 >= 0 && d3 <= 0)	{s = d1/(d1-d3); VectorMA(a, s, ab, out); return;}
	VectorSubtract(p, c, cp);
	d5 = DotProduct(ab, cp);	d6 = DotProduct(ac, cp);
	if (d6 >= 0 && d5 <= d6)	{VectorCopy(c, out); return;}
	vb = d5*d2 - d1*d6;
	if (vb <= 0 && d2 >= 0 && d6 <= 0)	{s = d2/(d2-d6); VectorMA(a, s, ac, out); return;}
	va = d3*d6 - d5*d4;
	if (va <= 0 && (d4-d3) >= 0 && (d5-d6) >= 0)
	{
		s = (d4-d3)/((d4-d3)+(d5-d6));
		VectorSubtract(c, b, bp);
		VectorMA(b, s, bp, out);
		return;
	}
	s = va+vb+vc;
	if (!s)						{VectorCopy(a, out); return;}
	VectorMA(a, vb/s, ab, out);
	VectorMA(out, vc/s, ac, out);
}
//for when drawing just the models that some water reflects. the view's been set up for that already.
static plane_t r_watermodelplane;
void R_Water_ModelView(const plane_t *plane)
{
	const float *m = r_refdef.m_projection_std;
	r_watermodelplane = *plane;
	//the near plane is the surface of the water, so depth depends on the screen position too. for x and y from -1 to 1:
	//distance = [3] / (z - ([0]*x + [1]*y + [2]))
	r_water.modelproj[0] = m[2]/m[0];
	r_water.modelproj[1] = m[6]/m[5];
	r_water.modelproj[2] = m[2]*m[8]/m[0] + m[6]*m[9]/m[5] - m[10];
	r_water.modelproj[3] = m[14];
}
//whether any of the reflected ray gets to it. only for things that are entirely hidden, the glsl handles the rest.
qboolean R_Water_ModelVisible(entity_t *ent)
{
	const float *norm = r_watermodelplane.normal;
	float dist = r_watermodelplane.dist, eye, d, r;
	vec3_t p, s, mins, maxs;
	trace_t tr;
	int i;
	qboolean unknown = true;
	if (ent->rtype != RT_MODEL || !ent->model || ent->model->type == mod_brush || !cl.worldmodel->funcs.NativeTrace)
		return true;
	eye = DotProduct(r_refdef.vieworg, norm) - dist;	//(this is the mirrored one, so it's on the far side)
	if (eye > -0.1)
		return true;
	r = ent->scale?ent->scale:1;
	if (ent->axis[2][2] > 0.9)
	{	//upright
		d = max(max(-ent->model->mins[0], ent->model->maxs[0]), max(-ent->model->mins[1], ent->model->maxs[1]));
		VectorSet(mins, -d*0.7*r, -d*0.7*r, ent->model->mins[2]*r);
		VectorSet(maxs,  d*0.7*r,  d*0.7*r, ent->model->maxs[2]*r);
	}
	else
	{
		d = ent->model->radius*r;
		VectorSet(mins, -d, -d, -d);
		VectorSet(maxs, d, d, d);
	}
	for (i = 0; i < 9; i++)
	{
		if (!i)
			VectorAvg(mins, maxs, p);
		else
			VectorSet(p, (i&1)?mins[0]:maxs[0], (i&2)?mins[1]:maxs[1], (i&4)?mins[2]:maxs[2]);
		VectorAdd(p, ent->origin, p);
		d = DotProduct(p, norm) - dist;
		if (d < 1)
			continue;	//under the surface
		VectorInterpolate(r_refdef.vieworg, (1-eye)/(d-eye), p, s);	//just above the surface
		if (cl.worldmodel->funcs.PointContents(cl.worldmodel, NULL, s) & MASK_WORLDSOLID)
			continue;	//there's no water there, so that doesn't say much.
		cl.worldmodel->funcs.NativeTrace(cl.worldmodel, 0, NULLFRAMESTATE, NULL, s, p, vec3_origin, vec3_origin, false, MASK_WORLDSOLID, &tr);
		if (tr.fraction == 1)
			return true;
		unknown = false;
	}
	return unknown;
}
//after R_Water_SetupTrace, when there's models to mix in
void R_Water_SetupModels(const r_waterplane_t *plane, int width, int height, qboolean topdown)
{
	Vector4Copy(plane->modelproj, r_water.trace[6]);
	if (topdown)
		r_water.trace[6][1] *= -1;
	Vector4Set(r_water.trace[7], width, height, 0, 0);
}
//picks the picture to use for some water, or -1 if there isn't one yet (which gets one started).
static int R_Water_NearestProbe(const batch_t *batch, const r_waterplane_t *plane)
{
	const float *norm = plane->plane.normal;
	int i, j, best = -1, partial = -1, old;
	unsigned int m;
	vec3_t v[3], p, spot, centre, t;
	float d, bestd = FLT_MAX, bestp = FLT_MAX;
	qboolean okay = false;
	trace_t tr;
	mesh_t *mesh, *nearest = NULL;
	r_waterprobe_t *probe;

	if (!cl.worldmodel->funcs.NativeTrace)
		return -1;
	//where's the nearest bit of it?
	for (m = batch->firstmesh; m < batch->meshes; m++)
	{
		mesh = batch->mesh[m];
		if (!mesh->xyz_array)
			continue;
		for (i = 0; i+2 < mesh->numindexes; i += 3)
		{
			for (j = 0; j < 3; j++)
				R_Water_ToWorld(batch->ent, mesh->xyz_array[mesh->indexes[i+j]], v[j], false);
			R_Water_NearestPoint(r_refdef.vieworg, v[0], v[1], v[2], p);
			VectorSubtract(p, r_refdef.vieworg, t);
			d = DotProduct(t, t);
			if (d < bestd)
			{
				bestd = d;
				VectorCopy(p, spot);
				nearest = mesh;
			}
		}
	}
	if (!nearest)
		return -1;
	if (R_Water_MeshCentre(batch, nearest, 0, centre))
	{	//away from the edge, if we can
		VectorSubtract(centre, spot, t);
		d = VectorLength(t);
		VectorMA(spot, (d > 256)?256/d:1, t, spot);
	}
	VectorMA(spot, 1, norm, spot);

	//any that can see it will do, whichever surface they were for.
	for (i = 0, bestd = FLT_MAX; i < WATERPROBES; i++)
	{
		probe = &r_waterprobe[i];
		if (!probe->used || DotProduct(probe->org, norm) - plane->plane.dist < 2)
			continue;
		VectorSubtract(probe->org, spot, t);
		d = DotProduct(t, t);
		if (d > 1024*1024)
			continue;
		if (realtime - probe->used < 0.25)
			d *= 0.5;	//don't keep swapping between them
		if (d >= ((probe->faces==6)?bestd:bestp))
			continue;
		cl.worldmodel->funcs.NativeTrace(cl.worldmodel, 0, NULLFRAMESTATE, NULL, spot, probe->org, vec3_origin, vec3_origin, false, MASK_WORLDSOLID, &tr);
		if (tr.fraction != 1 && !tr.startsolid)
			continue;	//in some other room
		if (probe->faces == 6)
		{
			best = i;
			bestd = d;
		}
		else
		{
			partial = i;
			bestp = d;
		}
	}
	if (best >= 0)
		r_waterprobe[best].used = realtime;
	if (partial >= 0)
		r_waterprobe[partial].used = realtime;
	else if ((best < 0 || bestd > 512*512) && r_waterprobes.wanted < 0)
	{	//start a new one, replacing whichever's been unused for longest.
		for (i = 1, old = 0; i < WATERPROBES; i++)
			if (r_waterprobe[i].used < r_waterprobe[old].used)
				old = i;
		if (old != best && (!r_waterprobe[old].used || realtime - r_waterprobe[old].used > 1))
		{
			//a little way from the surface, but not too close to whatever's above it.
			VectorMA(spot, 8192, norm, p);
			cl.worldmodel->funcs.NativeTrace(cl.worldmodel, 0, NULLFRAMESTATE, NULL, spot, p, vec3_origin, vec3_origin, false, MASK_WORLDSOLID, &tr);
			okay = !tr.startsolid && !tr.allsolid && tr.fraction*8192 >= 8;	//(can't be seen, if there's hardly any space)
			if (okay)
			{
				probe = &r_waterprobe[old];
				VectorMA(spot, bound(4, tr.fraction*8192*0.5, 64), norm, probe->org);
				probe->faces = 0;
				probe->used = realtime;
				r_waterprobes.wanted = old;
				if (!r_waterprobes.started)
					r_waterprobes.started = realtime;
			}
		}
	}
	return best;
}
//returns the next picture that needs drawing. it's only one side per frame, except when we've only just joined the map.
qboolean R_Water_NextProbeFace(int *probe, int *face)
{
	r_waterprobe_t *p;
	if (r_waterprobes.wanted < 0)
		return false;
	if (r_waterprobes.frame != cls.framecount)
	{
		r_waterprobes.frame = cls.framecount;
		r_waterprobes.done = 0;
	}
	if (r_waterprobes.done >= ((realtime - r_waterprobes.started < 1)?6:1))
		return false;
	r_waterprobes.done++;
	p = &r_waterprobe[r_waterprobes.wanted];
	*probe = r_waterprobes.wanted;
	*face = p->faces++;
	if (p->faces == 6)
	{
		p->ready = (realtime - r_waterprobes.started < 1)?0:realtime;
		r_waterprobes.wanted = -1;
	}
	return true;
}
//sets up r_refdef to look out of one side of the cube. the caller needs to put it all back afterwards.
void R_Water_ProbeView(int probe, int face, qboolean bottomup)
{
	static const vec3_t axis[6][3] = {	//forward, right, up. these are whatever makes textureCube(s, worlddirection) work.
		{{ 1,0,0},{0,0,-1},{0,1,0}},	{{-1, 0,0},{0,0,1},{0,1,0}},
		{{ 0,1,0},{1,0,0},{0,0,-1}},	{{ 0,-1,0},{1,0,0},{0,0,1}},
		{{ 0,0,1},{1,0,0},{0,1,0}},		{{0,0,-1},{-1,0,0},{0,1,0}}
	};
	static pvsbuffer_t vis;
	r_waterprobe_t *p = &r_waterprobe[probe];
	float vmat[16];
	vec3_t r;
	int clust;

	r_refdef.recurse += 1;
	r_refdef.externalview = true;
	r_refdef.flags |= RDF_FIXTURESONLY;
	VectorCopy(p->org, r_refdef.vieworg);
	VectorCopy(p->org, r_refdef.pvsorigin);
	VectorCopy(p->org, r_origin);
	VectorCopy(axis[face][0], vpn);
	VectorCopy(axis[face][1], vright);
	VectorCopy(axis[face][2], vup);
	if (bottomup)
		VectorNegate(vup, vup);
	Matrix4x4_CM_ModelViewMatrixFromAxis(vmat, vpn, vright, vup, r_refdef.vieworg);
	r_refdef.fov_x = r_refdef.fov_y = 90;
	Matrix4x4_CM_Projection_Offset(r_refdef.m_projection_std, -45, 45, -45, 45, WATERPROBE_NEAR, WATERPROBE_FAR, false);

	r_refdef.forcevis = false;
	r_refdef.forcedvis = NULL;
	clust = cl.worldmodel->funcs.ClusterForPoint(cl.worldmodel, p->org, NULL);
	if (clust >= 0 && !r_novis.ival)
	{
		r_refdef.forcedvis = cl.worldmodel->funcs.ClusterPVS(cl.worldmodel, clust, &vis, PVM_REPLACE);
		r_refdef.forcevis = !!r_refdef.forcedvis;
	}

	R_SetFrustum(r_refdef.m_projection_std, vmat);
	memcpy(r_refdef.m_view, vmat, sizeof(r_refdef.m_view));
	VectorAngles(vpn, vup, r_refdef.viewangles, false);
	CrossProduct(vpn, vup, r);
	if (DotProduct(r, vright) < 0)
		r_refdef.flipcull |= SHADER_CULL_FLIP;
	else
		r_refdef.flipcull &= ~SHADER_CULL_FLIP;
	currententity = NULL;
}
//x,y,w,h is where the view is within the copy of the screen, 0-1
//which picture(s) of the surroundings to use. crossfades from one to the next, so that nothing pops.
//returns -1 if there's none yet. *from is what it's fading from, if anything.
int R_Water_FindProbe(const batch_t *batch, const r_waterplane_t *plane, int *from, float *fade)
{
	int best = R_Water_NearestProbe(batch, plane), i;
	r_waterfade_t *f = NULL, *old = &r_waterfade[0];

	*from = -1;
	*fade = 1;
	for (i = 0; i < countof(r_waterfade); i++)
	{
		f = &r_waterfade[i];
		if (f->shader == batch->shader && f->ent == batch->ent && f->lightmap == batch->lightmap[0] && DotProduct(f->plane, plane->plane.normal) > 0.999 && fabs(f->plane[3] - plane->plane.dist) < 1)
			break;
		if (f->seen < old->seen)
			old = f;
	}
	if (i == countof(r_waterfade) || realtime - f->seen > 0.5 || realtime < f->seen)
	{	//wasn't visible, so it can just use whichever's best.
		if (i == countof(r_waterfade))
			f = old;
		f->shader = batch->shader;
		f->ent = batch->ent;
		f->lightmap = batch->lightmap[0];
		VectorCopy(plane->plane.normal, f->plane);
		f->plane[3] = plane->plane.dist;
		f->cur = best;
		f->from = -1;
		f->start = (best >= 0)?r_waterprobe[best].ready:0;
	}
	f->seen = realtime;
	if (f->from >= 0 && realtime - f->start > 0.5)
		f->from = -1;
	if (best >= 0 && best != f->cur && (f->cur < 0 || realtime - f->start > 0.5))
	{
		f->from = f->cur;
		f->start = realtime;
		if (f->cur < 0 && !r_waterprobe[best].ready)
			f->start = 0;	//map's only just started
		f->cur = best;
	}
	if (f->cur >= 0)
	{
		r_waterprobe[f->cur].used = realtime;	//(so it doesn't get replaced)
		*fade = bound(0, (realtime - f->start)*2, 1);
	}
	if (f->from >= 0)
	{
		r_waterprobe[f->from].used = realtime;
		*from = f->from;
	}
	return f->cur;
}
void R_Water_SetupTrace(const r_waterplane_t *plane, int probe, int from, float fade, float x, float y, float w, float h)
{
	double f = WATERPROBE_FAR, n = WATERPROBE_NEAR;
	VectorCopy(plane->plane.normal, r_water.trace[0]);
	r_water.trace[0][3] = plane->plane.dist;
	Vector4Set(r_water.trace[1], x, y, w, h);
	Vector4Set(r_water.trace[2], r_refdef.m_projection_std[10], r_refdef.m_projection_std[14], r_water.depthokay, 0);
	Vector4Set(r_water.trace[3], 0, 0, 0, WATERPROBE_SIZE);
	Vector4Set(r_water.trace[4], -(f+n)/(f-n), -2*f*n/(f-n), WATERPROBE_FAR, 0);
	Vector4Set(r_water.trace[5], 0, 0, 0, 1);
	Vector4Set(r_water.trace[6], 0, 0, 0, 0);
	Vector4Set(r_water.trace[7], 0, 0, 0, 0);
	if (probe >= 0)
	{
		VectorCopy(r_waterprobe[probe].org, r_water.trace[3]);
		r_water.trace[2][3] = (from >= 0)?1:fade;
		if (from >= 0)
		{
			VectorCopy(r_waterprobe[from].org, r_water.trace[5]);
			r_water.trace[5][3] = fade;
		}
	}
}
void R_Water_Begin(batch_t **world, batch_t **ents)
{
	int i, j, best;
	unsigned int m;
	float bestscore, score;
	float mvp[16];
	r_water.numplanes = r_water.numbatches = 0;
	r_water.visible = false;
	r_water.refractview = -1;
	r_water.numviews = 0;
	r_water.grabbed = r_water.grabbeddepth = r_water.depthokay = r_water.usedepth = false;
	R_Water_CheckProbes();
	if (!cl.worldmodel || cl.worldmodel->loadstate != MLS_LOADED)
		return;
	if (world)
		R_Water_AddBatches(world);
	if (ents)
		R_Water_AddBatches(ents);

	for (j = 0; j < WATERREFLECTIONS; j++)
	{
		for (i = 0, best = -1, bestscore = 0; i < r_water.numplanes; i++)
		{
			if (!r_water.plane[i].canreflect || !r_water.plane[i].visible || r_water.plane[i].reflect)
				continue;
			for (m = 0; m < r_numwaterlast; m++)
				if (fabs(r_waterlast[m].dist - r_water.plane[i].plane.dist) < 4 && DotProduct(r_waterlast[m].normal, r_water.plane[i].plane.normal) > 0.9999)
					break;
			score = r_water.plane[i].score;
			if (m < r_numwaterlast)
				score *= 3;	//don't keep swapping between similar ones.
			else if (score < 0.0002)
				continue;	//don't bother with specks (but once it has one, it keeps it until it's out of sight)
			if (best < 0 || score > bestscore)
			{
				best = i;
				bestscore = score;
			}
		}
		if (best < 0)
			break;
		r_water.plane[best].reflect = true;
	}
	r_numwaterlast = 0;
	for (i = 0; i < r_water.numplanes; i++)
		if (r_water.plane[i].reflect)
			r_waterlast[r_numwaterlast++] = r_water.plane[i].plane;

	//see how much of the screen it covers.
	Matrix4_Multiply(r_refdef.m_projection_std, r_refdef.m_view, mvp);
	for (i = 0; i < r_water.numplanes; i++)
	{
		Vector2Set(r_water.plane[i].mins, 9, 9);
		Vector2Set(r_water.plane[i].maxs, -9, -9);
	}
	for (i = 0; i < r_water.numbatches; i++)
		if (r_water.plane[r_water.batch[i].plane].visible)
			R_Water_AddBounds(r_water.batch[i].batch, mvp, r_water.plane[r_water.batch[i].plane].mins, r_water.plane[r_water.batch[i].plane].maxs);
	Vector2Set(r_water.mins, 1, 1);
	Vector2Set(r_water.maxs, -1, -1);
	for (i = 0; i < r_water.numplanes; i++)
	{
		if (!r_water.plane[i].visible)
			continue;
		r_water.visible = true;
		for (j = 0; j < 2; j++)
		{	//(with a little extra, for the ripples)
			r_water.plane[i].mins[j] = bound(-1, r_water.plane[i].mins[j]-0.1, 1);
			r_water.plane[i].maxs[j] = bound(-1, r_water.plane[i].maxs[j]+0.1, 1);
			r_water.mins[j] = min(r_water.mins[j], r_water.plane[i].mins[j]);
			r_water.maxs[j] = max(r_water.maxs[j], r_water.plane[i].maxs[j]);
		}
	}
}
r_waterplane_t *R_Water_Find(const batch_t *batch)
{
	int i;
	for (i = 0; i < r_water.numbatches; i++)
		if (r_water.batch[i].batch == batch)
			return &r_water.plane[r_water.batch[i].plane];
	return NULL;
}
//everything that's visible from the viewer, and from just above (or below, if ofs is negative) each part of the water on that plane (or all of them).
//buf needs to be big enough already.
qbyte *R_Water_Vis(const vec3_t vieworg, const r_waterplane_t *plane, float ofs, pvsbuffer_t *buf)
{
	int i, clust;
	unsigned int m;
	vec3_t p;
	batch_t *b;
	qbyte *vis, *done;
	size_t donesize = (cl.worldmodel->numclusters+7)>>3;

	clust = cl.worldmodel->funcs.ClusterForPoint(cl.worldmodel, vieworg, NULL);
	if (clust < 0)
		return NULL;
	done = alloca(donesize);
	memset(done, 0, donesize);
	done[clust>>3] |= 1<<(clust&7);
	vis = cl.worldmodel->funcs.ClusterPVS(cl.worldmodel, clust, buf, PVM_REPLACE);
	for (i = 0; i < r_water.numbatches; i++)
	{
		if (plane && &r_water.plane[r_water.batch[i].plane] != plane)
			continue;
		if (!plane && !r_water.plane[r_water.batch[i].plane].visible)
			continue;
		b = r_water.batch[i].batch;
		for (m = b->firstmesh; m < b->meshes; m++)
		{
			if (!R_Water_MeshCentre(b, b->mesh[m], ofs, p))
				continue;
			clust = cl.worldmodel->funcs.ClusterForPoint(cl.worldmodel, p, NULL);
			if (clust < 0 || (done[clust>>3] & (1<<(clust&7))))
				continue;
			done[clust>>3] |= 1<<(clust&7);
			vis = cl.worldmodel->funcs.ClusterPVS(cl.worldmodel, clust, buf, PVM_MERGE);
		}
	}
	return vis;
}
#endif

/*
=============
R_DrawWorld
=============
*/

static pvsbuffer_t surf_frustumvis[R_MAX_RECURSE];
void Surf_DrawWorld (void)
{
	//surfvis vs entvis - the key difference is that surfvis is surfaces while entvis is volume. though surfvis should be frustum culled also for lighting. entvis doesn't care.
	qbyte *surfvis, *entvis;
	static int prof_vis = -1;
	int areas[2];
	RSpeedLocals();

	if (r_refdef.flags & RDF_NOWORLDMODEL)
	{
		r_refdef.flags |= RDF_NOWORLDMODEL;
		r_refdef.scenevis = NULL;
		BE_DrawWorld(NULL);
		return;
	}
	if (!cl.worldmodel || cl.worldmodel->loadstate != MLS_LOADED)
	{
		/*Don't act as a wallhack*/
		return;
	}

	if (!r_refdef.areabitsknown && cl.worldmodel->funcs.WriteAreaBits)
	{	//generate the info each frame, as the gamecode didn't tell us what to use.
		cl.worldmodel->funcs.WriteAreaBits(cl.worldmodel, r_refdef.areabits, sizeof(r_refdef.areabits), r_viewarea, false);
		r_refdef.areabitsknown = true;
	}

	R_PROF_MARK(prof_vis, "world visibility");
	currentmodel = cl.worldmodel;
	currententity = &r_worldentity;

	r_dlightlightmaps = !!r_dynamic.ival;

	{
#ifdef THREADEDWORLD
		int sc = r_temporalscenecache.ival;
#endif
		RSpeedRemark();

		Surf_LightmapShift(currentmodel);

#ifdef THREADEDWORLD
		if (!*r_temporalscenecache.string && cl.worldmodel && cl.worldmodel->loadstate == MLS_LOADED && (cl.worldmodel->fromgame == fg_quake || cl.worldmodel->fromgame == fg_halflife))
		{	//when empty, pick a suitable default.
			//at what point is it a win? should we consider batch counts? probability of offscreen-only surfaces?
			if (cl.worldmodel->fromgame == fg_quake || cl.worldmodel->fromgame == fg_halflife)
				sc = ((r_novis.ival==1)||(cl.worldmodel->numleafs > 6000)) && Media_Capturing()<2;
		}
		if (sc != r_temporalscenecache.ival)
		{
			r_temporalscenecache.ival = sc;
			r_temporalscenecache.modified = true;
		}

		if (r_temporalscenecache.modified || r_dynamic.modified)
		{
			r_dynamic.modified = false;
			r_temporalscenecache.modified = false;
#ifdef RTLIGHTS
//			Sh_CheckSettings(); //fiddle with r_dynamic vs r_shadow_realtime_dlight.
#endif
			COM_WorkerPartialSync(webogenerating, &webogeneratingstate, true);
			while (webostates)
			{
				void *webostate = webostates;
				webostates = webostates->next;
				R_DestroyWorldEBO(webostate);
			}
			webo_blocklightmapupdates = false;
		}

		if (!r_temporalscenecache.ival)
			;
		else if (!r_refdef.recurse && currentmodel->type == mod_brush)
		{
			struct webostate_s *webostate, *best = NULL, *kill, **link;
			static vec3_t webolastview;	//last frame's
			static qboolean webteleported;
			vec_t bestdist = FLT_MAX;
			VectorSubtract(webolastview, r_refdef.vieworg, webolastview);
			if (DotProduct(webolastview, webolastview) > 40*40)
				webteleported = true;
			VectorCopy(r_refdef.vieworg, webolastview);
			for (webostate = webostates; webostate; webostate = webostate->next)
			{
				if (webostate->wmodel != currentmodel)
					continue;

//				kill = webostate->next;
//				if (kill && kill->lastvalid < cls.framecount-5)
//				{
//					webostate->next = kill->next;
//					R_DestroyWorldEBO(kill);
//				}

				if (webostate->cluster[0] == r_viewcluster && webostate->cluster[1] == r_viewcluster2)
				{
					VectorCopy(r_refdef.vieworg, webostate->lastpos);
					if (!r_refdef.areabitsknown || !memcmp(webostate->areamask, r_refdef.areabits, MAX_MAP_AREA_BYTES))
					{
						best = webostate;
						bestdist = 0;
						break;
					}
					else if (bestdist)
					{
						best = webostate;
						bestdist = 0;
					}
				}
				else
				{
					vec3_t m;
					float d;
					VectorSubtract(webostate->lastpos, r_refdef.vieworg, m);
					d = DotProduct(m,m);
					if (bestdist > d)
					{
						bestdist = d;
						best = webostate;
					}
				}
			}
			webostate = best;

			if (qrenderer != QR_OPENGL && qrenderer != QR_VULKAN)
				;
#ifdef Q1BSPS
			else if (currentmodel->fromgame == fg_quake || currentmodel->fromgame == fg_halflife || currentmodel->fromgame == fg_quake3)
			{
				if (webogenerating && weborelighting && (webostate != webogenerating || webostate->cluster[0] != r_viewcluster || webostate->cluster[1] != r_viewcluster2))
					weborelightcancel = true;	//we've moved, so want a new one as soon as possible. that'll relight everything too. (don't wait for it: relighting can take 20ms on big maps)

				if (!webogenerating)
				{
					qboolean gennew = false, relight = false;
					if (!webostate)
						gennew = true;	//generate an initial one, if we can.
					else
					{
						if (!gennew && !currentmodel->lightmaps.prebaked)
						{
							int i = cl_max_lightstyles;
							for (i = 0; i < cl_max_lightstyles; i++)
							{
								if (webostate->lightstylevalues[i] != d_lightstylevalue[i] && webostate->usesstyle[i])
								{	//a lightstyle changed, and some of our surfaces use it.
									if (!i)
										gennew = true;	//that's pretty much everything
									else
										relight = true;
									break;
								}
							}
						}

						if (!gennew && r_refdef.areabitsknown && memcmp(webostate->areamask, r_refdef.areabits, MAX_MAP_AREA_BYTES))
							gennew = true;

						if (!gennew && (webostate->cluster[0] != r_viewcluster || webostate->cluster[1] != r_viewcluster2))
						{
							if (webostate->pvs.buffersize != currentmodel->pvsbytes || r_viewcluster2 < 0)
								gennew = true;	//o.O
							else if (memcmp(webostate->pvs.buffer, webostate->wmodel->funcs.ClusterPVS(webostate->wmodel, r_viewcluster, NULL, PVM_FAST), currentmodel->pvsbytes))
								gennew = true;
							else
							{	//okay, so the pvs didn't change despite the clusters changing. this happens when using unvised maps or lots of func_detail
								//just hack the cluster numbers so we don't have to do the memcmp above repeatedly for no reason.
								webostate->cluster[0] = r_viewcluster;
								webostate->cluster[1] = r_viewcluster2;
							}
						}
					}

					if (gennew)
					{
						int i;
						static int ebogensequence;
						if (!currentmodel->numbatches)
						{
							int sortid;
							batch_t *batch;
							currentmodel->numbatches = 0;
							for (sortid = 0; sortid < SHADER_SORT_COUNT; sortid++)
								for (batch = currentmodel->batches[sortid]; batch != NULL; batch = batch->next)
								{
									batch->user.bmodel.ebobatch = currentmodel->numbatches;
									currentmodel->numbatches++;
								}
							/*TODO submodels too*/
						}

						webogeneratingstate = true;

						webogenerating = NULL;
						if (webostate)
							webostate->lastvalid = cls.framecount;
						for (link = &webostates; (kill=*link); )
						{
							if (kill->lastvalid < cls.framecount-5 && kill->wmodel == currentmodel && kill != webostate)
							{	//this one looks old... kill it.
								if (webogenerating)
									R_DestroyWorldEBO(webogenerating);	//can't use more than one, tidy up stale ones
								webogenerating = kill;
								*link = kill->next;
							}
							else
								link = &(*link)->next;
						}
						if (!webogenerating)
						{
							webogenerating = BZ_Malloc(sizeof(*webogenerating) + sizeof(webogenerating->batches[0]) * (currentmodel->numbatches-1) + currentmodel->pvsbytes);
							memset(&webogenerating->vbo, 0, sizeof(webogenerating->vbo));
							memset(&webogenerating->ebo, 0, sizeof(webogenerating->ebo));
							webogenerating->ebomem = NULL;
							webogenerating->ebomap = NULL;
							webogenerating->ebosize = 0;
							webogenerating->litsurfs = NULL;
							webogenerating->numlitsurfs = webogenerating->maxlitsurfs = 0;
							webogenerating->numbatches = 0;
						}
						VectorCopy(r_refdef.vieworg, webogenerating->lastpos);
						webogenerating->wmodel = currentmodel;
						webogenerating->framecount = --ebogensequence;
						webogenerating->cluster[0] = r_viewcluster;
						webogenerating->cluster[1] = r_viewcluster2;
						webogenerating->pvs.buffer = (qbyte*)(webogenerating+1) + sizeof(webogenerating->batches[0])*(currentmodel->numbatches-1);
						webogenerating->pvs.buffersize = currentmodel->pvsbytes;
						memcpy(webogenerating->areamask, r_refdef.areabits, MAX_MAP_AREA_BYTES);
						for (i = 0; i < cl_max_lightstyles; i++)
							webogenerating->lightstylevalues[i] = d_lightstylevalue[i];
						Q_strncpyz(webogenerating->dbgid, "webostate", sizeof(webogenerating->dbgid));
						COM_AddWork(WG_LOADER, R_GenWorldEBO, webogenerating, NULL, 0, 0);
					}
					else if (relight && webo_blocklightmapupdates != 1)	//(1 means that the last one hasn't been uploaded yet. if we started again now then it might never be.)
					{
						memcpy(webostate->lightstylevalues, d_lightstylevalue, sizeof(webostate->lightstylevalues[0])*cl_max_lightstyles);
						webogenerating = webostate;
						webogeneratingstate = true;
						weborelighting = true;
						weborelightcancel = false;
						webo_blocklightmapupdates |= 2;	//don't upload anything half-done
						COM_AddWork(WG_LOADER, R_RelightWorldEBO, webogenerating, NULL, 0, 0);
					}
				}
			}
#endif

			//if they teleported, don't show something ugly - like obvious wallhacks.
			//(but not if they're just running, as the wait's far more obvious than what little might be missing from where they were a moment ago)
			if (webogenerating && !weborelighting && !r_novis.ival && cl.splitclients<=1 && webostate && (webostate->cluster[0] != r_viewcluster || webostate->cluster[1] != r_viewcluster2))
			{
				vec3_t m;
				float d;
				VectorSubtract(webostate->lastpos, r_refdef.vieworg, m);
				d = sqrt(DotProduct(m,m));
				if (d > (webteleported?40:256) && memcmp(webostate->pvs.buffer, webogenerating->wmodel->funcs.ClusterPVS(webogenerating->wmodel, webogenerating->cluster[0], NULL, PVM_FAST), webostate->pvs.buffersize))
				{
					Con_DLPrintf(2, "Blocking for scenecache generation (distance = %g)\n", d);
					webostate = webogenerating;
					COM_WorkerPartialSync(webogenerating, &webogeneratingstate, true);
				}
			}
			else if (webogenerating && !webostate)
			{	//block the first time around to avoid possible race conditions.
				webostate = webogenerating;
				COM_WorkerPartialSync(webogenerating, &webogeneratingstate, true);
			}

			if (webostate && !Surf_CullWorldEBO(webostate))
			{
				r_temporalscenecache.modified = true;	//start again next frame, and do without it for this one.
				webostate = NULL;
			}

			if (webostate)
			{
				entvis = surfvis = webostate->pvs.buffer;

				webostate->lastvalid = cls.framecount;

				if (webostate->cluster[0] == r_viewcluster && webostate->cluster[1] == r_viewcluster2)
				{
					VectorCopy(r_refdef.vieworg, webostate->lastpos);
					webteleported = false;
				}

				r_dlightlightmaps = false;	//don't waste time on dlighting bmodels.

				RSpeedEnd(RSPEED_WORLDNODE);

				areas[0] = 1;
				areas[1] = r_viewarea;
				CL_LinkStaticEntities(entvis, areas);
				TRACE(("dbg: calling R_DrawParticles\n"));
				if (!r_refdef.recurse && !(r_refdef.flags & RDF_DISABLEPARTICLES))
					P_DrawParticles ();

				TRACE(("dbg: calling BE_DrawWorld\n"));
				r_refdef.scenevis = surfvis;
				R_PROF_END(prof_vis);
				BE_DrawWorld(webostate->rbatches);

				/*FIXME: move this away*/
				if (currentmodel->fromgame == fg_quake || currentmodel->fromgame == fg_halflife)
					Surf_LessenStains();
				return;
			}
		}
#endif

#ifdef RTLIGHTS
		if (r_shadow_realtime_dlight.ival || currentmodel->type != mod_brush || !(currentmodel->fromgame == fg_quake || currentmodel->fromgame == fg_halflife) || !currentmodel->funcs.MarkLights)
			r_dlightlightmaps = false; //don't do double lighting.
#endif

		if (r_refdef.flags & RDF_MODELSONLY)
		{	//no need to look for any surfaces. (static entities were already added for the main view)
			static batch_t *nobatches[SHADER_SORT_COUNT];
			static pvsbuffer_t allvis;
			surfvis = r_refdef.forcevis?r_refdef.forcedvis:NULL;
			if (!surfvis)
			{
				if (allvis.buffersize < currentmodel->pvsbytes)
					allvis.buffer = BZ_Realloc(allvis.buffer, allvis.buffersize=currentmodel->pvsbytes);
				memset(allvis.buffer, 0xff, allvis.buffersize);
				surfvis = allvis.buffer;
			}
			areas[0] = 1;
			areas[1] = r_viewarea;
			r_refdef.sceneareas = areas;
			r_refdef.scenevis = surfvis;
			R_PROF_END(prof_vis);
			BE_DrawWorld(nobatches);
			r_refdef.sceneareas = NULL;
			return;
		}

		Surf_PushChains(currentmodel->batches);

		if (currentmodel->funcs.PrepareFrame)
		{
			int clusters[2] = {r_viewcluster, r_viewcluster2};
			currentmodel->funcs.PrepareFrame(currentmodel, &r_refdef, r_viewarea, clusters, &surf_frustumvis[r_refdef.recurse], &entvis, &surfvis);
		}
		else if (currentmodel->type != mod_brush)
			entvis = surfvis = NULL;
#ifdef MAP_DOOM
		else if (currentmodel->fromgame == fg_doom)
		{
			entvis = surfvis = NULL;
			R_DoomWorld();
		}
#endif
		else
			entvis = surfvis = NULL;

		RSpeedEnd(RSPEED_WORLDNODE);

		areas[0] = 1;
		areas[1] = r_viewarea;
		r_refdef.sceneareas = areas;
		if (!(r_refdef.flags & RDF_NOWORLDMODEL))
		{
			CL_LinkStaticEntities(entvis, r_refdef.sceneareas);
			TRACE(("dbg: calling R_DrawParticles\n"));
			if (!r_refdef.recurse && !(r_refdef.flags & RDF_DISABLEPARTICLES))
				P_DrawParticles ();
		}

		TRACE(("dbg: calling BE_DrawWorld\n"));
		r_refdef.scenevis = surfvis;
		R_PROF_END(prof_vis);
		BE_DrawWorld(cl.worldmodel->batches);

		Surf_PopChains(cl.worldmodel->batches);

		/*FIXME: move this away*/
		if (cl.worldmodel->fromgame == fg_quake || cl.worldmodel->fromgame == fg_halflife)
			Surf_LessenStains();

		r_refdef.sceneareas = NULL;
	}
}

unsigned int Surf_CalcMemSize(msurface_t *surf)
{
	if (surf->mesh)
		return 0;

	if (!surf->numedges)
		return 0;

	//figure out how much space this surface needs
	return sizeof(mesh_t) + 
	sizeof(index_t)*(surf->numedges-2)*3 +
	(sizeof(vecV_t)+sizeof(vec2_t)*2+sizeof(vec3_t)*3+sizeof(vec4_t))*surf->numedges;
}

void Surf_DeInit(void)
{
	int i;

#ifdef THREADEDWORLD
	webo_blocklightmapupdates = 0;
	while(webogenerating)
		COM_WorkerPartialSync(webogenerating, &webogeneratingstate, true);
	while (webostates)
	{
		void *webostate = webostates;
		webostates = webostates->next;
		R_DestroyWorldEBO(webostate);
	}
#endif

	for (i = 0; i < numlightmaps; i++)
	{
		Surf_FreeLightmap(lightmap[i]);
		lightmap[i] = NULL;
	}

	if (lightmap)
		BZ_Free(lightmap);

	for (i = 0; i < R_MAX_RECURSE; i++)
		Z_Free(surf_frustumvis[i].buffer);
	memset(surf_frustumvis, 0, sizeof(surf_frustumvis));

	CL_FreeDlights();

	lightmap=NULL;
	numlightmaps=0;

	Alias_Shutdown();
	Shader_ResetRemaps();
}

void Surf_Clear(model_t *mod)
{
	int i;
	vbo_t *vbo;
//	if (mod->fromgame == fg_doom3)
//		return;/*they're on the hunk*/

#ifdef THREADEDWORLD
	struct webostate_s **link, *t;
	while(webogenerating)
		COM_WorkerPartialSync(webogenerating, &webogeneratingstate, true);

	for (link = &webostates; (t=*link); )
	{
		if (t->wmodel == mod)
		{
			*link = t->next;
			R_DestroyWorldEBO(t);
		}
		else
			link = &(*link)->next;
	}
#endif

	while(mod->vbos)
	{
		vbo = mod->vbos;
		mod->vbos = vbo->next;
		BE_ClearVBO(vbo, false);
	}

	if (!mod->submodelof)
	{
		for (i = 0; i < mod->numtextures; i++)
		{
			R_UnloadShader(mod->textures[i]->shader);
			mod->textures[i]->shader = NULL;
		}
	}
	mod->numtextures = 0;

	BZ_Free(mod->shadowbatches);
	mod->numshadowbatches = 0;
	mod->shadowbatches = NULL;
#ifdef RTLIGHTS
	Sh_PurgeShadowMeshes();
#endif

	BZ_Free(blocklights);
	BZ_Free(blocknormals);
	blocklights = NULL;
	blocknormals = NULL;
	maxblocksize = 0;
}

uploadfmt_t Surf_NameToFormat(const char *nam)
{
	static uploadfmt_t tab[] = {PTI_L8, PTI_RGB8, PTI_BGRA8, PTI_A2BGR10, PTI_E5BGR9, PTI_RGBA16F, PTI_RGBA32F, PTI_RGB565, PTI_RGBA4444, PTI_RGBA5551};
	int idx = atoi(nam)-1;
	if (idx>=0 && idx < countof(tab))
		return tab[idx];

	if (!Q_strcasecmp(nam, "e5bgr9") || !Q_strcasecmp(nam, "rgb9e5"))
		return PTI_E5BGR9;	//prefered hdr format, for some reason.
	if (!Q_strcasecmp(nam, "a2bgr10") || !Q_strcasecmp(nam, "rgb10a2") || !Q_strcasecmp(nam, "rgb10"))
		return PTI_A2BGR10;	//prefered ldr format. hurrah for 10 bits.
	if (!Q_strcasecmp(nam, "rgba32f"))
		return PTI_RGBA32F;	//big bulky hdr format
	if (!Q_strcasecmp(nam, "rgba16f"))
		return PTI_RGBA16F;	//tolerable hdr format
//	if (!Q_strcasecmp(nam, "rgba8s"))
//		return PTI_RGBA8_SIGNED;
	if (!Q_strcasecmp(nam, "rgb565") || !Q_strcasecmp(nam, "rgb5"))
		return PTI_RGB565;	//boo hiss
	if (!Q_strcasecmp(nam, "rgba4444") || !Q_strcasecmp(nam, "rgba4"))
		return PTI_RGBA4444;	//erk
	if (!Q_strcasecmp(nam, "rgba5551") || !Q_strcasecmp(nam, "rgba51") || !Q_strcasecmp(nam, "rgb5a1"))
		return PTI_RGBA5551;
	if (!Q_strcasecmp(nam, "argb4444"))
		return PTI_ARGB4444;
	if (!Q_strcasecmp(nam, "argb1555"))
		return PTI_ARGB1555;
	if (!Q_strcasecmp(nam, "rgbx8") || !Q_strcasecmp(nam, "bgrx8") || !Q_strcasecmp(nam, "rgba8") || !Q_strcasecmp(nam, "bgra8"))
	{	//most common format(s) for lightmaps in various engines...
		if (sh_config.texfmt[PTI_BGRX8])
			return PTI_BGRX8;	//probably fastest
		if (sh_config.texfmt[PTI_RGBX8])
			return PTI_RGBX8;	//no bgr? odd...
		if (sh_config.texfmt[PTI_BGRA8])
			return PTI_BGRA8;	//no padded formats at all? erk!
		return PTI_RGBA8;	//probably the slowest for pc hardware.
	}
	if (!Q_strcasecmp(nam, "rgb8") || !Q_strcasecmp(nam, "bgr8"))
		return PTI_RGB8;	//generally not recommended (misaligned so the gpu has to compensate)
	if (!Q_strcasecmp(nam, "l8"))
		return PTI_L8;
	if (*nam)
		Con_Printf("Unknown lightmap format: %s\n", nam);
	return PTI_INVALID;
}

//pick fastest mode for lightmap data
uploadfmt_t Surf_LightmapMode(model_t *model)
{
	uploadfmt_t fmt = Surf_NameToFormat(r_lightmap_format.string);
	if (model && model->lightmaps.prebaked && model->lightmaps.fmt!=LM_RGB8)
		fmt = PTI_INVALID;	//don't let them force it away if we can't support it. this sucks.
	if (!sh_config.texfmt[fmt])
	{
		qboolean hdr = (vid.flags&VID_SRGBAWARE), rgb = false;

		if (fmt != PTI_INVALID)
			Con_Printf("lightmap format %s not supported by renderer\n", r_lightmap_format.string);

		if (model)
		{
			switch (model->lightmaps.fmt)
			{
			case LM_E5BGR9:
				hdr = rgb = true;
				break;
			case LM_RGB8:
				rgb = true;
				break;
			case LM_L8:
				break;
			}
			if (model->deluxdata)
				rgb = true;

			if (model->terrain)	//the terrain code requires rgba8.
				hdr = false;
		}

		if (sh_config.texfmt[PTI_E5BGR9] && hdr)
			fmt = PTI_E5BGR9;
		else if (sh_config.texfmt[PTI_RGBA16F] && hdr)
			fmt = PTI_RGBA16F;
		else if (sh_config.texfmt[PTI_RGBA32F] && hdr)
			fmt = PTI_RGBA32F;
		else if (sh_config.texfmt[PTI_A2BGR10] && rgb)
			fmt = PTI_A2BGR10;
		else if (sh_config.texfmt[PTI_L8] && !rgb && !r_deluxemapping && r_dynamic.ival<=0)
			fmt = PTI_L8;
		else if (sh_config.texfmt[PTI_BGRX8])
			fmt = PTI_BGRX8;
		else if (sh_config.texfmt[PTI_RGB8])
			fmt = PTI_RGB8;
		else
			fmt = PTI_RGBX8;

	}

	if (!model->submodelof)
		Con_DPrintf("%s: Using lightmap format %s\n", model->name, Image_FormatName(fmt));

	return fmt;
}

static void Surf_FreeLightmap(lightmapinfo_t *lm)
{
	if (lm)
	{
#ifdef GLQUAKE
		if (lm->pbo_handle)
		{
			qglBindBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, lm->pbo_handle);
			qglUnmapBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB);
			qglBindBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, 0);
			qglDeleteBuffersARB(1, &lm->pbo_handle);
		}
#endif
		if (!lm->external)
			Image_DestroyTexture(lm->lightmap_texture);
		BZ_Free(lm);
	}
}

//needs to be followed by a BE_UploadAllLightmaps at some point
int Surf_NewLightmaps(int count, int width, int height, uploadfmt_t fmt, qboolean deluxe)
{
	int first = numlightmaps;
	int i;

	unsigned int pixbytes, pixw, pixh, pixd;
	unsigned int dpixbytes, dpixw, dpixh, dpixd;
	uploadfmt_t dfmt;
#ifdef THREADEDWORLD
	extern int webo_blocklightmapupdates;
	webo_blocklightmapupdates = 0;
#endif

	if (!count)
		return -1;

	if (deluxe && (count & 1))
	{
		deluxe = false;
//		count+=1;
		Con_Print("WARNING: Deluxemapping with odd number of lightmaps\n");
	}

	Image_BlockSizeForEncoding(fmt, &pixbytes, &pixw, &pixh, &pixd);
	if (pixw != 1 || pixh != 1 || pixd != 1)
		return -1;	//compressed formats are unsupported
	dfmt = PTI_A2BGR10;	//favour this one, because it tends to be slightly faster.
	if (!sh_config.texfmt[dfmt])
		dfmt = PTI_BGRX8;
	if (!sh_config.texfmt[dfmt])
		dfmt = PTI_RGBX8;
	if (!sh_config.texfmt[dfmt])
		dfmt = PTI_RGB8;
	Image_BlockSizeForEncoding(dfmt, &dpixbytes, &dpixw, &dpixh, &dpixd);
	if (dpixw != 1 || dpixh != 1 || dpixd != 1)
		return -1;	//compressed formats are unsupported

	Sys_LockMutex(com_resourcemutex);

	i = numlightmaps + count;
	lightmap = BZ_Realloc(lightmap, sizeof(*lightmap)*(i));
	while(i --> first)
	{
#ifdef GLQUAKE
		extern cvar_t gl_pbolightmaps;
		//we might as well use a pbo for our staging memory.
		if (qrenderer == QR_OPENGL && qglBufferStorage && qglMapBufferRange && gl_pbolightmaps.ival && Sys_IsMainThread())
		{	//glBufferStorage and GL_MAP_PERSISTENT_BIT generally means gl4.4+ (we need persistent for scenecache)
			//pbos are 2.1
			if (deluxe && ((i - numlightmaps)&1))
			{
				lightmap[i] = Z_Malloc(sizeof(*lightmap[i]));
				lightmap[i]->width = width;
				lightmap[i]->height = height;
				lightmap[i]->lightmaps = NULL;
				lightmap[i]->stainmaps = NULL;
				lightmap[i]->hasdeluxe = false;
				lightmap[i]->pixbytes = dpixbytes;
				lightmap[i]->fmt = dfmt;
			}
			else
			{
				lightmap[i] = Z_Malloc(sizeof(*lightmap[i]) + (sizeof(stmap)*3)*width*height);
				lightmap[i]->width = width;
				lightmap[i]->height = height;
				lightmap[i]->lightmaps = NULL;
				lightmap[i]->stainmaps = (qbyte*)(lightmap[i]+1);
				lightmap[i]->hasdeluxe = deluxe;
				lightmap[i]->pixbytes = pixbytes;
				lightmap[i]->fmt = fmt;
			}

			qglGenBuffersARB(1, &lightmap[i]->pbo_handle);
			qglBindBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, lightmap[i]->pbo_handle);
			//note: we only write the memory. the pbo would normally be in system memory anyway so there shouldn't be too much cost from coherent mappings.
			qglBufferStorage(GL_PIXEL_UNPACK_BUFFER_ARB, lightmap[i]->pixbytes*width*height, NULL, GL_MAP_WRITE_BIT|GL_MAP_PERSISTENT_BIT|GL_MAP_COHERENT_BIT);
			lightmap[i]->lightmaps = qglMapBufferRange(GL_PIXEL_UNPACK_BUFFER_ARB, 0, lightmap[i]->pixbytes*width*height, GL_MAP_WRITE_BIT|GL_MAP_PERSISTENT_BIT|GL_MAP_COHERENT_BIT);
			qglBindBufferARB(GL_PIXEL_UNPACK_BUFFER_ARB, 0);
		}
		else
#endif
		{
			if (deluxe && ((i - numlightmaps)&1))
			{	//deluxemaps always use a specific format.
				lightmap[i] = Z_Malloc(sizeof(*lightmap[i]) + (sizeof(qbyte)*dpixbytes)*width*height);
				lightmap[i]->width = width;
				lightmap[i]->height = height;
				lightmap[i]->lightmaps = (qbyte*)(lightmap[i]+1);
				lightmap[i]->stainmaps = NULL;
				lightmap[i]->hasdeluxe = false;
				lightmap[i]->pixbytes = dpixbytes;
				lightmap[i]->fmt = dfmt;
			}
			else
			{
				lightmap[i] = Z_Malloc(sizeof(*lightmap[i]) + (sizeof(qbyte)*pixbytes + sizeof(stmap)*3)*width*height);
				lightmap[i]->width = width;
				lightmap[i]->height = height;
				lightmap[i]->lightmaps = (qbyte*)(lightmap[i]+1);
				lightmap[i]->stainmaps = (stmap*)(lightmap[i]->lightmaps+pixbytes*width*height);
				lightmap[i]->hasdeluxe = deluxe;
				lightmap[i]->pixbytes = pixbytes;
				lightmap[i]->fmt = fmt;
			}
		}

		lightmap[i]->rectchange.l = 0;
		lightmap[i]->rectchange.t = 0;
		lightmap[i]->rectchange.b = lightmap[i]->height;
		lightmap[i]->rectchange.r = lightmap[i]->width;


		lightmap[i]->lightmap_texture = r_nulltex;
		lightmap[i]->modified = true;
//			lightmap[i]->shader = NULL;
		lightmap[i]->external = false;
		// reset stainmap since it now starts at 255
		if (lightmap[i]->stainmaps)
			memset(lightmap[i]->stainmaps, 255, width*height*3*sizeof(stmap));
	}

	numlightmaps += count;

	Sys_UnlockMutex(com_resourcemutex);

	return first;
}
int Surf_NewExternalLightmaps(int count, char *filepattern, qboolean deluxe)
{
	unsigned int nulllight = 0xffffffff;
	unsigned int nulldeluxe = 0xffff7f7f;
	int first = numlightmaps;
	int i;
	char nname[MAX_QPATH];
	qboolean odd = (count & 1) && deluxe;

#ifdef THREADEDWORLD
	extern int webo_blocklightmapupdates;
	webo_blocklightmapupdates = 0;
#endif

	if (!count)
		return -1;

	if (odd)
		count++;

	i = numlightmaps + count;
	lightmap = BZ_Realloc(lightmap, sizeof(*lightmap)*(i));
	while(i > first)
	{
		i--;

		lightmap[i] = Z_Malloc(sizeof(*lightmap[i]));
		lightmap[i]->width = 0;
		lightmap[i]->height = 0;
		lightmap[i]->lightmaps = NULL;
		lightmap[i]->stainmaps = NULL;

		lightmap[i]->modified = false;
		lightmap[i]->external = true;
		lightmap[i]->hasdeluxe = (deluxe && !((i - numlightmaps)&1));

		Q_snprintfz(nname, sizeof(nname), filepattern, i - numlightmaps);

		TEXASSIGN(lightmap[i]->lightmap_texture, R_LoadHiResTexture(nname, NULL, (r_lightmap_nearest.ival?IF_NEAREST:IF_LINEAR)|IF_NOMIPMAP));
		if (lightmap[i]->lightmap_texture->status == TEX_LOADING)
			COM_WorkerPartialSync(lightmap[i]->lightmap_texture, &lightmap[i]->lightmap_texture->status, TEX_LOADING);
		if (lightmap[i]->lightmap_texture->status == TEX_FAILED)
		{
			if ((i&1) && deluxe)
				lightmap[i]->lightmap_texture = R_LoadReplacementTexture("*nulldeluxe", NULL, IF_LOADNOW, &nulldeluxe, 1, 1, TF_RGBX32);
			else
				lightmap[i]->lightmap_texture = R_LoadReplacementTexture("*nulllight", NULL, IF_LOADNOW, &nulllight, 1, 1, TF_RGBX32);
		}
		lightmap[i]->width = lightmap[i]->lightmap_texture->width;
		lightmap[i]->height = lightmap[i]->lightmap_texture->height;
		lightmap[i]->fmt = lightmap[i]->lightmap_texture->format;
	}

	if (odd)
	{
		i = numlightmaps+count-1;
		if (!TEXVALID(lightmap[i]->lightmap_texture))
		{	//FIXME: no deluxemaps after all...
			Z_Free(lightmap[i]);
			lightmap[i] = NULL;
			count--;
		}
	}

	numlightmaps += count;

	return first;
}

void Surf_BuildModelLightmaps (model_t *m)
{
	int		i;
	int shift;
	msurface_t *surf;
	batch_t *batch;
	int sortid;
	int newfirst;
	uploadfmt_t fmt;

	if (m->loadstate != MLS_LOADED)
		return;

#ifdef TERRAIN
	//easiest way to deal with heightmap lightmaps is to just purge the entire thing.
	if (m->terrain)
		Terr_PurgeTerrainModel(m, false, false);	//FIXME: cop out. middle arg should be 'true'.
#endif

	if (m->type != mod_brush)
		return;

	if (!m->lightmaps.count)
		return;

	currentmodel = m;
	shift = Surf_LightmapShift(currentmodel);

	fmt = Surf_LightmapMode(m);

#ifdef THREADEDWORLD
	//make sure nothing is poking the lightmaps while we're rewriting them
	while(webogenerating)
		COM_WorkerPartialSync(webogenerating, &webogeneratingstate, true);
#endif

	R_BumpLightstyles(m->lightmaps.maxstyle);	//should only really happen with lazy loading

	if (m->submodelof && m->lightmaps.prebaked)	//FIXME: should be all bsp formats
	{
		if (m->submodelof->loadstate != MLS_LOADED)
			return;
		newfirst = m->submodelof->lightmaps.first;
	}
	else
	{
		if (!m->lightdata && m->lightmaps.count && m->lightmaps.prebaked)
		{
			char pattern[MAX_QPATH];
			COM_StripAllExtensions(m->name, pattern, sizeof(pattern));
			Q_strncatz(pattern, "/lm_%04u.tga", sizeof(pattern));
			newfirst = Surf_NewExternalLightmaps(m->lightmaps.count, pattern, m->lightmaps.deluxemapping);
			m->lightmaps.count = numlightmaps - newfirst;
		}
		else
			newfirst = Surf_NewLightmaps(m->lightmaps.count, m->lightmaps.width, m->lightmaps.height, fmt, m->lightmaps.deluxemapping);
	}

	//fixup batch lightmaps
	for (sortid = 0; sortid < SHADER_SORT_COUNT; sortid++)
	for (batch = m->batches[sortid]; batch != NULL; batch = batch->next)
	{
		for (i = 0; i < MAXRLIGHTMAPS; i++)
		{
			if (batch->lightmap[i] < 0)
				continue;
			batch->lightmap[i] = batch->lightmap[i] - m->lightmaps.first + newfirst;
		}
	}

	if (m->lightmaps.prebaked)
	{
		int j;
		unsigned char *src, *stop;
		unsigned char *dst;


		//fixup surface lightmaps, and paint
		for (i=0; i<m->nummodelsurfaces; i++)
		{
			surf = m->surfaces + i + m->firstmodelsurface;
			for (j = 0; j < MAXRLIGHTMAPS; j++)
			{
				if (surf->lightmaptexturenums[j] < m->lightmaps.first)
				{
					surf->lightmaptexturenums[j] = -1;
					continue;
				}
				if (surf->lightmaptexturenums[j] >= m->lightmaps.first+m->lightmaps.count)
				{
					surf->lightmaptexturenums[j] = -1;
					continue;
				}
				surf->lightmaptexturenums[j] = surf->lightmaptexturenums[0] - m->lightmaps.first + newfirst;
			}
		}

		if (!m->submodelof)
		for (i = 0; i < m->lightmaps.count; i++)
		{
			if (lightmap[newfirst+i]->external || !m->lightdata)
				continue;

			if (lightmap[newfirst+i]->fmt == m->lightmaps.prebaked)
			{
				unsigned int bb,bw,bh,bd;
				Image_BlockSizeForEncoding(m->lightmaps.prebaked, &bb,&bw,&bh,&bd);

				dst = lightmap[newfirst+i]->lightmaps;
				src = m->lightdata + i*m->lightmaps.width*m->lightmaps.height*bb;
				stop = m->lightdata + (i+1)*m->lightmaps.width*m->lightmaps.height*bb;
				if (stop-m->lightdata > m->lightdatasize)
					stop = m->lightdata + m->lightdatasize;
				memcpy(dst, src, stop-src);
			}
			//FIXME: replace with Image_ChangeFormat here. but the data may be partial for the last mip.
			else switch(m->lightmaps.fmt)
			{
			case LM_RGB8:
				dst = lightmap[newfirst+i]->lightmaps;
				src = m->lightdata + i*m->lightmaps.width*m->lightmaps.height*3;
				stop = m->lightdata + (i+1)*m->lightmaps.width*m->lightmaps.height*3;
				if (stop-m->lightdata > m->lightdatasize)
					stop = m->lightdata + m->lightdatasize;
				switch(lightmap[newfirst+i]->fmt)
				{
				default:
					Sys_Error("Surf_BuildModelLightmaps: Bad format - %s\n", Image_FormatName(lightmap[newfirst+i]->fmt));
					break;
				case PTI_A2BGR10:
					for (; src < stop; dst += 4, src += 3)
						*(unsigned int*)dst = (0x3u<<30) | (src[2]<<22) | (src[1]<<12) | (src[0]<<2);
					break;
				case PTI_E5BGR9:
					for (; src < stop; dst += 4, src += 3)
						*(unsigned int*)dst = Surf_PackE5BRG9(src[0], src[1], src[2], 8);
					break;
				case PTI_BGRA8:
				case PTI_BGRX8:
					for (; src < stop; dst += 4, src += 3)
					{
						dst[0] = src[2];
						dst[1] = src[1];
						dst[2] = src[0];
						dst[3] = 255;
					}
					break;
				case PTI_RGBA8:
				case PTI_RGBX8:
					for (; src < stop; dst += 4, src += 3)
					{
						dst[0] = src[0];
						dst[1] = src[1];
						dst[2] = src[2];
						dst[3] = 255;
					}
					break;
				case PTI_BGR8:
					for (; src < stop; dst += 3, src += 3)
					{
						dst[0] = src[2];
						dst[1] = src[1];
						dst[2] = src[0];
					}
					break;
				case PTI_RGB8:
					for (; src < stop; dst += 3, src += 3)
					{
						dst[0] = src[0];
						dst[1] = src[1];
						dst[2] = src[2];
					}
					break;
				case PTI_RGB565:
					for (; src < stop; dst += 2, src += 3)
						*(unsigned short*)dst = ((src[0]>>3)<<11)|((src[1]>>2)<<5)|((src[2]>>3)<<0);
					break;
				case PTI_L8:
					for (; src < stop; dst += 1, src += 3)
					{
						dst[0] = max(max(src[0], src[1]), src[2]);
					}
					break;
				}
				break;

			case LM_E5BGR9:
				dst = lightmap[newfirst+i]->lightmaps;
				src = m->lightdata + i*m->lightmaps.width*m->lightmaps.height*4;
				stop = m->lightdata + (i+1)*m->lightmaps.width*m->lightmaps.height*4;
				if (stop-m->lightdata > m->lightdatasize)
					stop = m->lightdata + m->lightdatasize;

				if (lightmap[newfirst+i]->fmt == PTI_E5BGR9)
					memcpy(dst, src, stop-src);
				else	//this can happen on older gpus...
					Con_Printf(CON_WARNING"Unsupported lightmap format. set ^[/r_lightmap_format e5bgr9^]\n");
				break;
			default:
				Con_Printf(CON_WARNING"Unsupported input lightmap format\n");
				break;
			}
		}
	}
	else
	{
		int j;

//		if (*m->name == '*')
//		{
//			if (!cl.worldmodel || cl.worldmodel->loadstate != MLS_LOADED)
//				return;
//		}
		//fixup surface lightmaps, and paint
		for (i=0; i<m->nummodelsurfaces; i++)
		{
			surf = m->surfaces + i + m->firstmodelsurface;
			for (j = 0; j < MAXRLIGHTMAPS; j++)
			{
				if (surf->lightmaptexturenums[j] < m->lightmaps.first)
				{
					surf->lightmaptexturenums[j] = -1;
					continue;
				}
				if (surf->lightmaptexturenums[j] >= m->lightmaps.first+m->lightmaps.count)
				{
					surf->lightmaptexturenums[j] = -1;
					continue;
				}
				surf->lightmaptexturenums[j] = surf->lightmaptexturenums[j] - m->lightmaps.first + newfirst;

				Surf_BuildLightMap (m, surf, j, shift, r_ambient.value*255, d_lightstylevalue);
			}
		}
	}
	m->lightmaps.first = newfirst;
}

void Surf_ClearSceneCache(void)
{
#ifdef THREADEDWORLD
	while(webogenerating)
		COM_WorkerPartialSync(webogenerating, &webogeneratingstate, true);
	while (webostates)
	{
		void *webostate = webostates;
		webostates = webostates->next;
		R_DestroyWorldEBO(webostate);
	}
#endif
}

/*
==================
GL_BuildLightmaps

Builds the lightmap texture
with all the surfaces from all brush models
Groups surfaces into their respective batches (based on the lightmap number).
==================
*/
void Surf_BuildLightmaps (void)
{
	unsigned int		i, j;
	model_t	*m;

	extern model_t	*mod_known;
	extern int		mod_numknown;

	int maxstyle;

	//make sure the lightstyle values are correct (and be sure that the sizes cover all models).
	for (i = 0, maxstyle=0; i < mod_numknown; i++)
	{
		m = &mod_known[i];
		if (m->loadstate == MLS_LOADED)
			if (maxstyle < m->lightmaps.maxstyle)
				maxstyle = m->lightmaps.maxstyle;
	}
	R_BumpLightstyles(maxstyle);	//should only really happen with lazy loading
	R_AnimateLight();

	while(numlightmaps > 0)
	{
		numlightmaps--;
		Surf_FreeLightmap(lightmap[numlightmaps]);
		lightmap[numlightmaps] = NULL;
	}

	//FIXME: unload stuff that's no longer relevant somehow.
	for (i = 0; i < mod_numknown; i++)
	{
		m = &mod_known[i];
		if (m->loadstate != MLS_LOADED)
			continue;
		Surf_BuildModelLightmaps(m);

		for (j = 0; j < m->numenvmaps; j++)
			if (m->envmaps[j].image)
				m->envmaps[j].image->regsequence = r_regsequence;
	}
	BE_UploadAllLightmaps();
}



/*
===============
Surf_NewMap
===============
*/
void Surf_NewMap (model_t *worldmodel)
{
	char namebuf[MAX_QPATH];
	extern cvar_t host_mapname;
#ifdef BEF_PUSHDEPTH
	extern cvar_t r_polygonoffset_submodel_maps;
	char *s;
#endif
	int		i;

	cl.worldmodel = worldmodel;

	//evil haxx
	r_dynamic.ival = r_dynamic.value;
	if (r_dynamic.ival > 0 && (!cl.worldmodel || cl.worldmodel->lightmaps.prebaked)) //quake3 has no lightmaps, disable r_dynamic
		r_dynamic.ival = 0;

	memset (&r_worldentity, 0, sizeof(r_worldentity));
	AngleVectors(r_worldentity.angles, r_worldentity.axis[0], r_worldentity.axis[1], r_worldentity.axis[2]);
	VectorInverse(r_worldentity.axis[1]);
	r_worldentity.model = cl.worldmodel;
	Vector4Set(r_worldentity.shaderRGBAf, 1, 1, 1, 1);
	VectorSet(r_worldentity.light_avg, 1, 1, 1);


	if (cl.worldmodel)
		COM_FileBase(cl.worldmodel->name, namebuf, sizeof(namebuf));
	else
		*namebuf = '\0';
	Cvar_Set(&host_mapname, namebuf);

	Surf_DeInit();

	r_viewcluster = -1;
	r_viewcluster2 = -1;
#ifdef BEF_PUSHDEPTH
	r_pushdepth = false;
	for (s = r_polygonoffset_submodel_maps.string; s && *s; )
	{
		s = COM_Parse(s);
		if (*com_token)
			if (wildcmp(com_token, namebuf))
			{
				r_pushdepth = true;
				break;
			}
	}
#endif

	TRACE(("dbg: Surf_NewMap: clear particles\n"));
	P_ClearParticles ();
	CL_RegisterParticles();

	Shader_DoReload();
	if (cl.worldmodel)
	{
		if (cl.worldmodel->loadstate == MLS_LOADING)
			COM_WorkerPartialSync(cl.worldmodel, &cl.worldmodel->loadstate, MLS_LOADING);
		Mod_ParseInfoFromEntityLump(cl.worldmodel);
	}
	Shader_DoReload();

#ifdef THREADEDWORLD
	Cvar_ForceCallback(&r_temporalscenecache);
#endif

	if (!pe)
		Cvar_ForceCallback(&r_particlesystem);
	R_Clutter_Purge();
TRACE(("dbg: Surf_NewMap: wiping them stains (getting the cloth out)\n"));
	Surf_WipeStains();
TRACE(("dbg: Surf_NewMap: building lightmaps\n"));
	Surf_BuildLightmaps ();


TRACE(("dbg: Surf_NewMap: ui\n"));
#ifdef VM_UI
	if (q3)
		q3->ui.Reset();
#endif
TRACE(("dbg: Surf_NewMap: tp\n"));
	TP_NewMap();

	for (i = 0; i < cl.num_statics; i++)
	{
		vec3_t mins, maxs;
		//fixme: no rotation
		if (!cl_static_entities[i].ent.model && cl_static_entities[i].mdlidx > 0 && cl_static_entities[i].mdlidx < countof(cl.model_precache))
			cl_static_entities[i].ent.model = cl.model_precache[cl_static_entities[i].mdlidx];
		else if (!cl_static_entities[i].ent.model && cl_static_entities[i].mdlidx < 0 && (-cl_static_entities[i].mdlidx) < countof(cl.model_csqcprecache))
			cl_static_entities[i].ent.model = cl.model_csqcprecache[-cl_static_entities[i].mdlidx];
		if (cl_static_entities[i].ent.model)
		{
			//unfortunately, we need to know the actual size so that we can get this right. bum.
			if (cl_static_entities[i].ent.model->loadstate == MLS_NOTLOADED)
				Mod_LoadModel(cl_static_entities[i].ent.model, MLV_WARNSYNC);
			if (cl_static_entities[i].ent.model->loadstate == MLS_LOADING)
				COM_WorkerPartialSync(cl_static_entities[i].ent.model, &cl_static_entities[i].ent.model->loadstate, MLS_LOADING);
			VectorAdd(cl_static_entities[i].ent.origin, cl_static_entities[i].ent.model->mins, mins);
			VectorAdd(cl_static_entities[i].ent.origin, cl_static_entities[i].ent.model->maxs, maxs);
		}
		else
		{
			VectorCopy(mins, cl_static_entities[i].ent.origin);
			VectorCopy(maxs, cl_static_entities[i].ent.origin);
		}
		if (cl.worldmodel && cl.worldmodel->loadstate == MLS_LOADED)
			cl.worldmodel->funcs.FindTouchedLeafs(cl.worldmodel, &cl_static_entities[i].ent.pvscache, mins, maxs);
		cl_static_entities[i].emit = trailkey_null;
	}

	CL_InitDlights();
#ifdef RTLIGHTS
	Sh_PreGenerateLights();
#endif

	Shader_Precompile();
}

void Surf_PreNewMap(void)
{
	extern cvar_t gl_specular;

	r_loadbumpmapping = r_deluxemapping || r_glsl_offsetmapping.ival;
	r_loadbumpmapping |= gl_specular.value>0;
#ifdef RTLIGHTS
	r_loadbumpmapping |= r_shadow_realtime_world.ival || r_shadow_realtime_dlight.ival;
#endif
	r_viewcluster = -1;
	r_viewcluster2 = -1;

	Shader_DoReload();
}



static float sgn(float a)
{
    if (a > 0.0F) return (1.0F);
    if (a < 0.0F) return (-1.0F);
    return (0.0F);
}
void R_ObliqueNearClip(float *viewmat, mplane_t *wplane)
{
	float f;
	vec4_t q, c;
	vec3_t ping, pong;
	vec4_t vplane;

	//convert world plane into view space
	Matrix4x4_CM_Transform3x3(viewmat, wplane->normal, vplane);
	VectorScale(wplane->normal, wplane->dist, ping);
	Matrix4x4_CM_Transform3(viewmat, ping, pong);
	vplane[3] = -DotProduct(pong, vplane);

	// Calculate the clip-space corner point opposite the clipping plane
	// as (sgn(clipPlane.x), sgn(clipPlane.y), 1, 1) and
	// transform it into camera space by multiplying it
	// by the inverse of the projection matrix

	q[0] = (sgn(vplane[0]) + r_refdef.m_projection_std[8]) / r_refdef.m_projection_std[0];
	q[1] = (sgn(vplane[1]) + fabs(r_refdef.m_projection_std[9])) / fabs(r_refdef.m_projection_std[5]);
	q[2] = -1.0F;
	q[3] = (1.0F + r_refdef.m_projection_std[10]) / r_refdef.m_projection_std[14];

	// Calculate the scaled plane vector
	f = 2.0F / DotProduct4(vplane, q);
	Vector4Scale(vplane, f, c);

	// Replace the third row of the projection matrix
	r_refdef.m_projection_std[2] = c[0];
	r_refdef.m_projection_std[6] = c[1];
	r_refdef.m_projection_std[10] = c[2] + 1.0F;
	r_refdef.m_projection_std[14] = c[3];
}


#endif
