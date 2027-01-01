/*
Copyright (C) 1997-2001 Id Software, Inc.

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
// gl_bloom.c: 2D lighting post process effect


/*
info about bloom algo:
the parts of the screen that are bright enough to glow are picked out (keeping their colour) into a quarter-sized image.
that's repeatedly halved in size, giving images that cover more and more of the screen per pixel.
then, starting with the smallest, each is blurred as it's enlarged and mixed into the next size up. that gives a glow which is strong
in the middle and fades out smoothly, however wide it is.
the result is added to the scene.

it all depends on the size of the scene's image, not the window's, so it looks the same with any renderer, resolution or render scale.
most of the work is on tiny images, so wide glows cost hardly any more than small ones.
*/

#include "quakedef.h"

#if defined(GLQUAKE) || defined(VKQUAKE)
#include "shader.h"
#include "glquake.h"
#include "gl_draw.h"

cvar_t		r_bloom = CVARAFD("r_bloom", "0", "gl_bloom", CVAR_ARCHIVE, "Enables bloom (light bleeding from bright objects). Fractional values reduce the amount shown.");
cvar_t		r_bloom_retain = CVARD("r_bloom_retain", "1", "How much of the regular scene to retain when bloom is active.");
cvar_t		r_bloom_filter = CVARD("r_bloom_filter", "0.7 0.7 0.7", "Controls how bright the image must get before it will bloom (3 separate values, in RGB order).");
cvar_t		r_bloom_size = CVARFD("r_bloom_size", "4", CVAR_ARCHIVE, "How far bloom's glow spreads (assuming a video width of 320).");

static shader_t *bloomfilter;
static shader_t *bloomdown;
static shader_t *bloomup;
static shader_t *bloomfinal;

#define MAXLEVELS 10

void R_BloomRegister(void)
{
	Cvar_Register (&r_bloom, "bloom");
	Cvar_Register (&r_bloom_retain, "bloom");
	Cvar_Register (&r_bloom_filter, "bloom");
	Cvar_Register (&r_bloom_size, "bloom");
}
static void R_BloomShaders(void)
{	//looked up every time: it's a cheap hash lookup, and cached pointers go stale whenever the shader system is flushed.
	bloomfilter = R_RegisterShader("bloom_filter", SUF_NONE,
		"{\n"
			"cull none\n"
			"program bloom_filter\n"
			"{\n"
				"map $sourcecolour\n"
			"}\n"
		"}\n");
	bloomdown = R_RegisterShader("bloom_down", SUF_NONE,
		"{\n"
			"cull none\n"
			"program bloom_down\n"
			"{\n"
				"map $sourcecolour\n"
			"}\n"
		"}\n");
	bloomup = R_RegisterShader("bloom_up", SUF_NONE,
		"{\n"
			"cull none\n"
			"program bloom_up\n"
			"{\n"
				"map $sourcecolour\n"
			"}\n"
			"{\n"
				"map $diffuse\n"
			"}\n"
		"}\n");
	bloomfinal = R_RegisterShader("bloom_final", SUF_NONE,
		"{\n"
			"cull none\n"
			"program bloom_final\n"
			"{\n"
				"map $sourcecolour\n"
			"}\n"
			"{\n"
				"map $diffuse\n"
			"}\n"
		"}\n");
}
//works out how many sizes are needed to spread the glow far enough. the last one may only be partly used, so the size can be changed smoothly.
static int R_BloomLevels(int srcwidth, int srcheight, int *w, int *h, float *last)
{
	float want = log(max(4, r_bloom_size.value * srcwidth / 320.0)) / log(2) - 1;	//(-1: the first is a quarter of the size)
	int i, n = ceil(want);
	n = bound(1, n, MAXLEVELS);
	*last = (n > 1)?1 - (n - want):1;
	srcwidth /= 2;
	srcheight /= 2;
	for (i = 0; i < n; i++)
	{
		srcwidth = max(1, srcwidth/2);
		srcheight = max(1, srcheight/2);
		if (i && min(srcwidth, srcheight) < 4)
		{
			*last = 1;
			return i;
		}
		w[i] = srcwidth;
		h[i] = srcheight;
	}
	*last = bound(0.01, *last, 1);
	return n;
}
//how much of level i's result is its own image rather than the wider ones', so that every size ends up counting equally.
static float R_BloomWeight(int i, int levels, float last)
{
	return 1.0 / (1 + (levels-2-i) + last);
}
static void R_BloomSource(texid_t tex, float weight)
{
	r_worldentity.glowmod[0] = 1.0 / tex->width;
	r_worldentity.glowmod[1] = 1.0 / tex->height;
	r_worldentity.glowmod[2] = weight;
	BE_SelectEntity(&r_worldentity);
}
qboolean R_CanBloom(void)
{
	if (!r_bloom.value)
		return false;
	switch(qrenderer)
	{
#ifdef GLQUAKE
	case QR_OPENGL:
		if (!gl_config.ext_framebuffer_objects)
			return false;
		if (!gl_config.arb_shader_objects)
			return false;
		if (!sh_config.texture_non_power_of_two_pic)
			return false;
		break;
#endif
#ifdef VKQUAKE
	case QR_VULKAN:
		break;
#endif
	default:
		return false;
	}

	return true;
}

#ifdef VKQUAKE
#include "../vk/vkrenderer.h"
static struct vk_rendertarg vk_rt_bloomdown[MAXLEVELS], vk_rt_bloomup[MAXLEVELS];
static texid_t vk_bloomtex;
static void VK_R_BloomPass(struct vk_rendertarg *targ, int w, int h, texid_t source, float weight, shader_t *shader)
{
	targ->rpassflags = RP_FP16|RP_NODEPTH;	//8 bits aren't enough for wide faint glows.
	VKBE_RT_Gen(targ, NULL, w, h, false, RT_IMAGEFLAGS);
	VKBE_RT_Begin(targ);
	vk.sourcecolour = source;
	R_BloomSource(source, weight);
	R2D_ScalePic(0, 0, vid.width, vid.height, shader);
	VKBE_RT_End(targ);
}
//works out the glow. do this before starting whatever target it'll be drawn to.
void VK_R_BloomMake (texid_t source, qboolean glowmask)
{
	int i, levels;
	int w[MAXLEVELS], h[MAXLEVELS];
	float last;
	vec3_t oldglowmod;
	VectorCopy(r_worldentity.glowmod, oldglowmod);

	if (R2D_Flush)
		R2D_Flush();
	R_BloomShaders();
	levels = R_BloomLevels(source->width, source->height, w, h, &last);

	VK_R_BloomPass(&vk_rt_bloomdown[0], w[0], h[0], source, glowmask?1:0, bloomfilter);	//(glowmask: see vk_rendertarg)
	for (i = 1; i < levels; i++)
		VK_R_BloomPass(&vk_rt_bloomdown[i], w[i], h[i], &vk_rt_bloomdown[i-1].q_colour, 0, bloomdown);
	vk_bloomtex = &vk_rt_bloomdown[levels-1].q_colour;
	for (i = levels-2; i >= 0; i--)
	{
		bloomup->defaulttextures->base = &vk_rt_bloomdown[i].q_colour;
		VK_R_BloomPass(&vk_rt_bloomup[i], w[i], h[i], vk_bloomtex, R_BloomWeight(i, levels, last), bloomup);
		vk_bloomtex = &vk_rt_bloomup[i].q_colour;
	}
	VectorCopy(oldglowmod, r_worldentity.glowmod);
}
void VK_R_BloomCombine (texid_t source, qboolean glowmask, int x, int y, int w, int h)
{
	vec3_t oldglowmod;
	VectorCopy(r_worldentity.glowmod, oldglowmod);
	/*combine them onto the screen*/
	bloomfinal->defaulttextures->base = vk_bloomtex;
	vk.sourcecolour = source;
	R_BloomSource(source, glowmask?1:0);
	R2D_ScalePic(x, y, w, h, bloomfinal);
	if (R2D_Flush)
		R2D_Flush();
	VectorCopy(oldglowmod, r_worldentity.glowmod);
}
void VK_R_BloomShutdown(void)
{
	int i;
	for (i = 0; i < MAXLEVELS; i++)
	{
		VKBE_RT_Gen(&vk_rt_bloomdown[i], NULL, 0, 0, false, RT_IMAGEFLAGS);
		VKBE_RT_Gen(&vk_rt_bloomup[i], NULL, 0, 0, false, RT_IMAGEFLAGS);
	}
}
#endif
#ifdef GLQUAKE
static fbostate_t fbo_bloom;
static texid_t R_BloomPass(const char *name, int w, int h, texid_t source, float weight, shader_t *shader)
{
	uploadfmt_t fmt;
	texid_t targ;
	if (sh_config.texfmt[PTI_B10G11R11F])	//8 bits aren't enough for wide faint glows.
		fmt = PTI_B10G11R11F;
	else if (sh_config.texfmt[PTI_RGBA16F])
		fmt = PTI_RGBA16F;
	else
		fmt = PTI_RGBA8;
	targ = R2D_RT_Configure(name, w, h, fmt, RT_IMAGEFLAGS|((fmt == PTI_RGBA8)?0:IF_NOSRGB));	//(float formats are always linear. asking for srgb ones fails)
	GLBE_FBO_Update(&fbo_bloom, 0, &targ, 1, r_nulltex, 0, 0, 0);
	GLBE_FBO_Sources(source, r_nulltex);
	qglViewport (0, 0, w, h);
	R_BloomSource(source, weight);
	R2D_ScalePic(0, vid.height, vid.width, -(int)vid.height, shader);
	if (R2D_Flush)
		R2D_Flush();
	return targ;
}
//tofbo+totex: draw the result into that texture instead of the screen. the caller puts the framebuffer back.
void R_BloomBlend (texid_t source, int x, int y, int w, int h, fbostate_t *tofbo, texid_t totex)
{
	int i, levels, oldfbo;
	int lw[MAXLEVELS], lh[MAXLEVELS];
	texid_t down[MAXLEVELS], glow;
	float last;
	vec3_t oldglowmod;
	VectorCopy(r_worldentity.glowmod, oldglowmod);

	/*whu?*/
	if (!w || !h)
		return;

	if (R2D_Flush)
		R2D_Flush();
	R_BloomShaders();
	levels = R_BloomLevels(source->width, source->height, lw, lh, &last);

	oldfbo = GLBE_FBO_Push(&fbo_bloom);
	down[0] = R_BloomPass("rt/$bloomdown0", lw[0], lh[0], source, 0, bloomfilter);
	for (i = 1; i < levels; i++)
		down[i] = R_BloomPass(va("rt/$bloomdown%i", i), lw[i], lh[i], down[i-1], 0, bloomdown);
	glow = down[levels-1];
	for (i = levels-2; i >= 0; i--)
	{
		bloomup->defaulttextures->base = down[i];
		glow = R_BloomPass(va("rt/$bloomup%i", i), lw[i], lh[i], glow, R_BloomWeight(i, levels, last), bloomup);
	}
	VectorCopy(oldglowmod, r_worldentity.glowmod);

	/*combine them onto the screen*/
	bloomfinal->defaulttextures->base = glow;
	GLBE_FBO_Pop(oldfbo);
	if (tofbo)
	{
		GLBE_FBO_Update(tofbo, 0, &totex, 1, r_nulltex, totex->width, totex->height, 0);
		GLBE_FBO_Sources(source, r_nulltex);
		qglViewport (0, 0, totex->width, totex->height);
		R2D_ScalePic(0, vid.height, vid.width, -(int)vid.height, bloomfinal);
		if (R2D_Flush)
			R2D_Flush();
		return;
	}
	GLBE_FBO_Sources(source, r_nulltex);
	GL_Set2D(false);
	R2D_ScalePic(x, y + h, w, -h, bloomfinal);
}
void R_BloomShutdown(void)
{
	GLBE_FBO_Destroy(&fbo_bloom);
}
#endif

/*
smaa (r_fxaa 2):
one pass finds the edges, and a second follows each of them to see what shape it is, which says how much each pixel should be mixed with its neighbours.
the pass that then does that is an ordinary post-processing step, in the same place as fxaa.
*/
#include "gl_smaa.h"
extern texid_t r_smaaareaimage, r_smaasearchimage;
void R_SMAA_LoadImages(void)
{
	static const unsigned int flags = IF_NOSRGB|IF_NOMIPMAP|IF_NOPICMIP|IF_NOGAMMA|IF_NOPURGE|IF_CLAMP;
	qbyte *rgba = Z_Malloc(160*80*4);
	int i;
	for (i = 0; i < 160*80; i++)
	{
		rgba[i*4+0] = smaa_area[i*2+0];
		rgba[i*4+1] = smaa_area[i*2+1];
		rgba[i*4+3] = 255;
	}
	r_smaaareaimage = R_LoadTexture("$smaaarea", 160, 80, TF_RGBA32, rgba, flags|IF_LINEAR);
	for (i = 0; i < 64*16; i++)
	{
		rgba[i*4+0] = rgba[i*4+1] = rgba[i*4+2] = smaa_search[i];
		rgba[i*4+3] = 255;
	}
	r_smaasearchimage = R_LoadTexture("$smaasearch", 64, 16, TF_RGBA32, rgba, flags|IF_NEAREST);
	Z_Free(rgba);
}
static shader_t *R_SMAA_EdgeShader(void)
{
	return R_RegisterShader("fte_smaa_edge", SUF_NONE,
		"{\n"
			"cull none\n"
			"program smaa_edge\n"
			"{\n"
				"map $sourcecolour\n"
				"nodepthtest\n"
			"}\n"
		"}\n");
}
static shader_t *R_SMAA_WeightShader(void)
{
	shader_t *s = R_RegisterShader("fte_smaa_weights", SUF_NONE,
		"{\n"
			"cull none\n"
			"program smaa_weights\n"
			"{\n"
				"map $sourcecolour\n"
				"nodepthtest\n"
			"}\n"
			"{\n"
				"map $upperoverlay\n"
				"nodepthtest\n"
			"}\n"
			"{\n"
				"map $loweroverlay\n"
				"nodepthtest\n"
			"}\n"
		"}\n");
	s->defaulttextures->upperoverlay = r_smaaareaimage;
	s->defaulttextures->loweroverlay = r_smaasearchimage;
	return s;
}
//for the final pass. its source is the scene.
shader_t *R_SMAA_BlendShader(texid_t weights)
{
	shader_t *s = R_RegisterShader("fte_smaa_blend", SUF_NONE,
		"{\n"
			"affine\n"
			"program smaa_blend\n"
			"{\n"
				"map $sourcecolour\n"
				"nodepthtest\n"
			"}\n"
			"{\n"
				"map $upperoverlay\n"
				"nodepthtest\n"
			"}\n"
		"}\n");
	s->defaulttextures->upperoverlay = weights;
	return s;
}
#ifdef VKQUAKE
static struct vk_rendertarg vk_rt_smaa[2];
//works out the blending weights. do this before starting whatever target the result will be drawn to.
texid_t VK_R_SMAAWeights(texid_t source)
{
	int i;
	if (R2D_Flush)
		R2D_Flush();
	for (i = 0; i < 2; i++)
	{
		vk_rt_smaa[i].rpassflags = RP_NODEPTH;
		if (i && vk.backbufformat != VK_FORMAT_B8G8R8A8_SRGB && vk.backbufformat != VK_FORMAT_B8G8R8A8_UNORM && vk.backbufformat != VK_FORMAT_R8G8B8A8_SRGB && vk.backbufformat != VK_FORMAT_R8G8B8A8_UNORM)
			vk_rt_smaa[i].rpassflags |= RP_FP16;	//the weights need a proper alpha channel.
		VKBE_RT_Gen(&vk_rt_smaa[i], NULL, source->width, source->height, false, RT_IMAGEFLAGS);
		VKBE_RT_Begin(&vk_rt_smaa[i]);
		vk.sourcecolour = i?&vk_rt_smaa[0].q_colour:source;
		R2D_ImageColours((vid.flags & VID_SRGB_FB_LINEAR)?1:0, 0, 0, 1);
		R2D_ScalePic(0, 0, vid.width, vid.height, i?R_SMAA_WeightShader():R_SMAA_EdgeShader());
		if (R2D_Flush)
			R2D_Flush();
		VKBE_RT_End(&vk_rt_smaa[i]);
	}
	R2D_ImageColours(1, 1, 1, 1);
	return &vk_rt_smaa[1].q_colour;
}
void VK_R_SMAAShutdown(void)
{
	int i;
	for (i = 0; i < 2; i++)
		VKBE_RT_Gen(&vk_rt_smaa[i], NULL, 0, 0, false, RT_IMAGEFLAGS);
}
#endif
#ifdef GLQUAKE
//works out the blending weights. the caller puts the framebuffer back.
texid_t R_SMAAWeights(texid_t source, fbostate_t *fbo)
{
	static const char *names[] = {"rt/$smaaedges", "rt/$smaaweights"};
	texid_t targ = source;
	int i;
	if (R2D_Flush)
		R2D_Flush();
	for (i = 0; i < 2; i++)
	{
		source = targ;
		targ = R2D_RT_Configure(names[i], source->width, source->height, PTI_RGBA8, RT_IMAGEFLAGS|IF_NOSRGB);
		GLBE_FBO_Update(fbo, 0, &targ, 1, r_nulltex, targ->width, targ->height, 0);
		GLBE_FBO_Sources(source, r_nulltex);
		qglViewport(0, 0, targ->width, targ->height);
		R2D_ImageColours((vid.flags & VID_SRGB_FB_LINEAR)?1:0, 0, 0, 1);
		R2D_ScalePic(0, 0, vid.fbvwidth, vid.fbvheight, i?R_SMAA_WeightShader():R_SMAA_EdgeShader());
		if (R2D_Flush)
			R2D_Flush();
	}
	R2D_ImageColours(1, 1, 1, 1);
	return targ;
}
#endif

#endif
