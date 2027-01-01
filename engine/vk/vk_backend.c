#include "quakedef.h"
#ifdef VKQUAKE
#include "vkrenderer.h"
#include "glquake.h"
#include "gl_draw.h"
#include "shader.h"
#include "renderque.h"
#include "vk_volfog_spv.h"

static texid_t VKBE_VolFog_Texture(void);

//FIXME: instead of switching rendertargets and back, we should be using an alternative queue.

#define PERMUTATION_BEM_VR (1u<<11)
#define PERMUTATION_BEM_FP16 (1u<<12)
#define PERMUTATION_BEM_MULTISAMPLE (1u<<13)
#define PERMUTATION_BEM_DEPTHONLY (1u<<14)
#define PERMUTATION_BEM_WIREFRAME (1u<<15)
#define PERMUTATION_BEM_MRT_SHIFT 16	//3 bits: number of extra colour attachments (matches RP_MRTCOUNT)
#define PERMUTATION_BEM_MRT_MASK (7u<<PERMUTATION_BEM_MRT_SHIFT)
#define PERMUTATION_BEM_OUTPUT (1u<<19)	//RP_OUTPUT
#define PERMUTATION_BEM_8BIT (1u<<20)	//RP_8BIT
#define PERMUTATION_BEM_GLOWMASK (1u<<21)	//the target's alpha says how much vid_hdr_color_glow added, for bloom
#define PERMUTATION_BEM_GLOWNONE (1u<<22)	//drawing something see-through without its glow.
#define PERMUTATION_BEM_GLOWONLY (1u<<23)	//then adding just the glow. see sys/glow.h

#undef BE_Init
#undef BE_SelectMode
#undef BE_GenBrushModelVBO
#undef BE_ClearVBO
#undef BE_UploadAllLightmaps
#undef BE_LightCullModel
#undef BE_SelectEntity
#undef BE_SelectDLight
#undef BE_GetTempBatch
#undef BE_SubmitBatch
#undef BE_DrawMesh_List
#undef BE_DrawMesh_Single
#undef BE_SubmitMeshes
#undef BE_DrawWorld
#undef BE_VBO_Begin
#undef BE_VBO_Data
#undef BE_VBO_Finish
#undef BE_VBO_Destroy
#undef BE_Scissor

#undef BE_RenderToTextureUpdate2d

extern cvar_t r_shadow_realtime_world_lightmaps;
extern cvar_t gl_overbright;
extern cvar_t r_portalrecursion;

extern cvar_t r_polygonoffset_shadowmap_offset, r_polygonoffset_shadowmap_factor;
extern cvar_t r_wireframe;
extern cvar_t vk_stagingbuffers;

static unsigned int vk_usedynamicstaging;

#ifdef RTLIGHTS
static void VK_TerminateShadowMap(void);
#endif
void VKBE_BeginShadowmapFace(void);

static void R_DrawPortal(batch_t *batch, batch_t **blist, batch_t *depthmasklist[2], int portaltype);

#define MAX_TMUS 32

extern texid_t r_whiteimage, r_nossaoimage, missing_texture_gloss, missing_texture_normal;
extern texid_t r_blackimage, r_blackcubeimage, r_whitecubeimage;

static void BE_RotateForEntity (const entity_t *fte_restrict e, const model_t *fte_restrict mod);
static void VKBE_SetupLightCBuffer(dlight_t *l, vec3_t colour, vec3_t axis[3]);

#ifdef VK_EXT_debug_utils
static void DebugSetName(VkObjectType objtype, uint64_t handle, const char *name)
{
	if (vkSetDebugUtilsObjectNameEXT)
	{
		VkDebugUtilsObjectNameInfoEXT info =
		{
			VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
			NULL,
			objtype,
			handle,
			name?name:"UNNAMED"
		};
		vkSetDebugUtilsObjectNameEXT(vk.device, &info);
	}
}
#else
#define DebugSetName(t,h,n)
#endif

/*========================================== tables for deforms =====================================*/
#define frand() (rand()*(1.0/RAND_MAX))
#define FTABLE_SIZE		1024
#define FTABLE_CLAMP(x)	(((int)((x)*FTABLE_SIZE) & (FTABLE_SIZE-1)))
#define FTABLE_EVALUATE(table,x) (table ? table[FTABLE_CLAMP(x)] : frand()*((x)-floor(x)))
#define R_FastSin(x) r_sintable[FTABLE_CLAMP(x)]

static	float	r_sintable[FTABLE_SIZE];
static	float	r_triangletable[FTABLE_SIZE];
static	float	r_squaretable[FTABLE_SIZE];
static	float	r_sawtoothtable[FTABLE_SIZE];
static	float	r_inversesawtoothtable[FTABLE_SIZE];

static float *FTableForFunc ( unsigned int func )
{
	switch (func)
	{
		case SHADER_FUNC_SIN:
			return r_sintable;

		case SHADER_FUNC_TRIANGLE:
			return r_triangletable;

		case SHADER_FUNC_SQUARE:
			return r_squaretable;

		case SHADER_FUNC_SAWTOOTH:
			return r_sawtoothtable;

		case SHADER_FUNC_INVERSESAWTOOTH:
			return r_inversesawtoothtable;
	}

	//bad values allow us to crash (so I can debug em)
	return NULL;
}

static void FTable_Init(void)
{
	unsigned int i;
	double t;
	for (i = 0; i < FTABLE_SIZE; i++)
	{
		t = (double)i / (double)FTABLE_SIZE;

		r_sintable[i] = sin(t * 2*M_PI);

		if (t < 0.25)
			r_triangletable[i] = t * 4.0;
		else if (t < 0.75)
			r_triangletable[i] = 2 - 4.0 * t;
		else
			r_triangletable[i] = (t - 0.75) * 4.0 - 1.0;

		if (t < 0.5)
			r_squaretable[i] = 1.0f;
		else
			r_squaretable[i] = -1.0f;

		r_sawtoothtable[i] = t;
		r_inversesawtoothtable[i] = 1.0 - t;
	}
}

typedef vec3_t mat3_t[3];
static mat3_t axisDefault={{1, 0, 0},
					{0, 1, 0},
					{0, 0, 1}};

static void Matrix3_Transpose (mat3_t in, mat3_t out)
{
	out[0][0] = in[0][0];
	out[1][1] = in[1][1];
	out[2][2] = in[2][2];

	out[0][1] = in[1][0];
	out[0][2] = in[2][0];
	out[1][0] = in[0][1];
	out[1][2] = in[2][1];
	out[2][0] = in[0][2];
	out[2][1] = in[1][2];
}
static void Matrix3_Multiply_Vec3 (const mat3_t a, const vec3_t b, vec3_t product)
{
	product[0] = a[0][0]*b[0] + a[0][1]*b[1] + a[0][2]*b[2];
	product[1] = a[1][0]*b[0] + a[1][1]*b[1] + a[1][2]*b[2];
	product[2] = a[2][0]*b[0] + a[2][1]*b[1] + a[2][2]*b[2];
}

static int Matrix3_Compare(const mat3_t in, const mat3_t out)
{
	return !memcmp(in, out, sizeof(mat3_t));
}

/*================================================*/

//dlight-specific constant-buffer
typedef struct
{
	float l_cubematrix[16];
	vec3_t l_lightposition; float padl1;
	vec3_t l_colour; float pad2;
	vec3_t l_lightcolourscale; float l_lightradius;
	vec4_t l_shadowmapproj;
	vec2_t l_shadowmapscale; vec2_t pad3;
} vkcbuf_light_t;

//entity-specific constant-buffer
typedef struct
{
	float m_modelviewproj[16];
	float m_model[16];
	float m_modelinv[16];
	vec3_t e_eyepos;
	float e_time;
	vec3_t e_light_ambient; float pad1;
	vec3_t e_light_dir;		float pad2;
	vec3_t e_light_mul;		float pad3;
	vec4_t e_lmscale[4];
	vec3_t e_uppercolour;	float pad4;
	vec3_t e_lowercolour;	float pad5;
	vec3_t e_glowmod;		float e_hdrglow;
	vec4_t e_colourident;
	vec4_t w_fogcolours;
	float w_fogdensity;		float w_fogdepthbias;	vec2_t pad7;	//pad7[0] = fog grid active (w_volfogactive)
	vec4_t w_volfogrect;
	vec4_t w_volfogslice;
	vec4_t w_water[8];	//r_water.trace
} vkcbuf_entity_t;

enum 
{
	VK_BUFF_POS,
	VK_BUFF_TC,
	VK_BUFF_COL,
	VK_BUFF_LMTC,
	VK_BUFF_NORM,
	VK_BUFF_SDIR,
	VK_BUFF_TDIR,
	VK_BUFF_MAX
};

typedef struct
{	//there should be only one copy of this struct for each thread that renders anything in vulkan.

	//descriptor sets are: 0) entity+light 1) batch textures + pass textures
	VkDescriptorSet descriptorsets[1];

	//commandbuffer state, to avoid redundant state changes.
	VkPipeline activepipeline;

	float depthrange;

} vkrendercontext_t;

typedef struct
{
	unsigned int inited;

	backendmode_t mode;
	unsigned int modepermutation;
	unsigned int meshpermutation;	//what BE_SetupMeshProgram last used.
	unsigned int flags;
	unsigned int forcebeflags;

	float	identitylighting;
	float	identitylightmap;
	float		curtime;
	const entity_t	*curentity;
	const dlight_t	*curdlight;
	shader_t	*curshader;
	shader_t	*depthonly;
	texnums_t	*curtexnums;
	vbo_t *batchvbo;
	batch_t *curbatch;
	batch_t dummybatch;
	vec4_t lightshadowmapproj;
	vec2_t lightshadowmapscale;

	unsigned int curlmode;
	shader_t	*shader_rtlight[LSHADER_MODES];

	program_t			*programfixedemu[2];

	mesh_t		**meshlist;
	unsigned int nummeshes;

	unsigned int wbatch;
	unsigned int maxwbatches;
	batch_t *wbatches;

	VkDescriptorBufferInfo ubo_entity;
	vkcbuf_entity_t ubo_entity_cpu;	//cpu-side copy of what's in ubo_entity, so per-batch tweaks (lightstyles) can make a modified copy without reading back from mapped memory.
	float ubo_entity_lmbase;		//lightmap scale for the current entity, before any lightstyle scaling.
	VkDescriptorBufferInfo ubo_light;
	vec4_t lightinfo;	//org+radius

	VkBuffer staticbuf;	//holds fallback vertex info so we don't crash from it
	vk_poolmem_t staticbufmem;

	texid_t tex_currentrender;
	int currentrenderfmt;

	//r_waterstyle 7
	texid_t tex_currentdepth;
	struct vk_rendertarg rt_waterprobe;
	texid_t tex_waterprobe[WATERPROBES];		//pictures of the surroundings, 3 sides across and 2 down
	texid_t tex_waterprobedepth[WATERPROBES];	//and their depth
	texid_t tex_watersides;						//the one that's in use
	qboolean watertrace;						//$reflection etc have other meanings. see Shader_WaterVariant

	struct vk_rendertarg rt_reflection[8];	//these all get drawn before anything that uses them, so each surface needs its own.
	struct vk_rendertarg rt_refraction[8];
	unsigned int waterview;		//the ones that the current surface uses.
	unsigned int numwaterviews;	//how many have been used so far this frame.
	unsigned int refractview;	//as waterview, but for what's below the surface.
	texid_t tex_refraction;	//separate from rt_reflection, because $reasons
	texid_t tex_ssao;		//current view's ambient occlusion (NULL when inactive, which gives r_nossaoimage)
	qboolean volfog_active;	//current view's fog goes through the froxel grid (lit/volumetric fog)
	vec4_t volfog_rect;		//gl_FragCoord -> grid uv
	vec4_t volfog_slice;	//near, 1/log2(far/near), far, slices
	texid_t tex_ripplemap;

	vkrendercontext_t rc;

	struct shadowmaps_s
	{
		uint32_t width;
		uint32_t height;
		VkImage image;	//array. multiple allows for things to happen out of order, which should help to avoid barrier stalls.
		VkDeviceMemory memory;

		uint32_t seq;
		struct
		{
			VkFramebuffer framebuffer;
			image_t qimage;		//this is silly, but whatever.
			vk_image_t vimage;
		} buf[8];
	} shadow[2]; //omni, spot
	texid_t currentshadowmap;

	VkDescriptorSetLayout textureLayout;

#ifdef VK_KHR_acceleration_structure
	qboolean needtlas;	//frame delay, urgh...
	VkAccelerationStructureKHR tlas;
#endif
} vkbackend_t;

#define VERTEXSTREAMSIZE (1024*1024*2)	//2mb = 1 PAE jumbo page

#define DYNVBUFFSIZE 65536
#define DYNIBUFFSIZE 65536

static vecV_t tmpbuf[65536];	//max verts per mesh

static vkbackend_t shaderstate;

extern int be_maxpasses;

struct blobheader
{
	unsigned char blobmagic[4];
	unsigned int blobversion;
	unsigned int defaulttextures;	//s_diffuse etc flags
	unsigned int numtextures;		//s_t0 count
	unsigned int permutations;		//

	unsigned int cvarsoffset;
	unsigned int cvarslength;

	unsigned int vertoffset;
	unsigned int vertlength;
	unsigned int fragoffset;
	unsigned int fraglength;
};

static float VK_ShaderReadArgument(const char *arglist, const char *arg, char type, qbyte size, void *out)
{
	qbyte i;
	const char *var;
	int arglen = strlen(arg);

	//grab an argument instead, otherwise 0
	var = arglist;
	while((var = strchr(var, '#')))
	{
		if (!Q_strncasecmp(var+1, arg, arglen))
		{
			if (var[1+arglen] == '=')
			{
				var = var+arglen+2;
				for (i = 0; i < size; i++)
				{
					while (*var == ' ' || *var == '\t' || *var == ',')
						var++;

					if (type == 'F')
						((float*)out)[i] = BigFloat(strtod(var, (char**)&var));
					else
						((int*)out)[i] = BigLong(strtol(var, (char**)&var, 0));
					if (!var)
						break;
				}
				return 1;
			}
			if (var[1+arglen] == '#' || !var[1+arglen])
			{
				for (i = 0; i < size; i++)
				{
					if (type == 'F')
						((float*)out)[i] = BigFloat(1);
					else
						((int*)out)[i] = BigLong(1);
				}
				return 1;	//present, but no value
			}
		}
		var++;
	}
	return 0;	//not present.
}

#if 0
//this should use shader pass flags, but those are specific to the shader, not the program, which makes this awkward.
static VkSampler VK_GetSampler(unsigned int flags)
{
	static VkSampler ret;
	qboolean clamptoedge = flags & IF_CLAMP;
	VkSamplerCreateInfo lmsampinfo = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	if (ret)
		return ret;

	if (flags & IF_LINEAR)
	{
		lmsampinfo.minFilter = lmsampinfo.magFilter = VK_FILTER_LINEAR;
		lmsampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	}
	else if (flags & IF_NEAREST)
	{
		lmsampinfo.minFilter = lmsampinfo.magFilter = VK_FILTER_NEAREST;
		lmsampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	}
	else
	{
		int *filter = (flags & IF_UIPIC)?vk.filterpic:vk.filtermip;
		if (filter[0])
			lmsampinfo.minFilter = VK_FILTER_LINEAR;
		else
			lmsampinfo.minFilter = VK_FILTER_NEAREST;
		if (filter[1])
			lmsampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
		else
			lmsampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		if (filter[2])
			lmsampinfo.magFilter = VK_FILTER_LINEAR;
		else
			lmsampinfo.magFilter = VK_FILTER_NEAREST;
	}

	lmsampinfo.addressModeU = clamptoedge?VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE:VK_SAMPLER_ADDRESS_MODE_REPEAT;
	lmsampinfo.addressModeV = clamptoedge?VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE:VK_SAMPLER_ADDRESS_MODE_REPEAT;
	lmsampinfo.addressModeW = clamptoedge?VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE:VK_SAMPLER_ADDRESS_MODE_REPEAT;
	lmsampinfo.mipLodBias = 0.0;
	lmsampinfo.anisotropyEnable = (flags & IF_NEAREST)?false:(vk.max_anistophy > 1);
	lmsampinfo.maxAnisotropy = vk.max_anistophy;
	lmsampinfo.compareEnable = VK_FALSE;
	lmsampinfo.compareOp = VK_COMPARE_OP_NEVER;
	lmsampinfo.minLod = vk.mipcap[0];	//this isn't quite right
	lmsampinfo.maxLod = vk.mipcap[1];
	lmsampinfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
	lmsampinfo.unnormalizedCoordinates = VK_FALSE;
	VkAssert(vkCreateSampler(vk.device, &lmsampinfo, NULL, &ret));

	return ret;
}
#endif

//creates the layout stuff for the prog.
static void VK_FinishProg(program_t *prog, const char *name)
{
	{
		VkDescriptorSetLayout desclayout;
		VkDescriptorSetLayoutCreateInfo descSetLayoutCreateInfo = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
		VkDescriptorSetLayoutBinding dbs[3+MAX_TMUS], *db = dbs;
		uint32_t i;
		//VkSampler samp = VK_GetSampler(0);

		db->binding = db-dbs;
		db->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		db->descriptorCount = 1;
		db->stageFlags = VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT;
		db->pImmutableSamplers = NULL;
		db++;

		db->binding = db-dbs;
		db->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		db->descriptorCount = 1;
		db->stageFlags = VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT;
		db->pImmutableSamplers = NULL;
		db++;

#ifdef VK_KHR_acceleration_structure
		if (prog->rayquery)
		{
			db->binding = db-dbs;
			db->descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
			db->descriptorCount = 1;
			db->stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			db->pImmutableSamplers = NULL;
			db++;
		}
#endif

		for (i = 0; i < 32; i++)
		{
			if (!(prog->defaulttextures & (1u<<i)))
				continue;
			db->binding = db-dbs;
			db->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			db->descriptorCount = 1;
			db->stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			db->pImmutableSamplers = NULL;//&samp;
			db++;
		}

		for (i = 0; i < prog->numsamplers; i++)
		{
			db->binding = db-dbs;
			db->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			db->descriptorCount = 1;
			db->stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			db->pImmutableSamplers = NULL;//&samp;
			db++;
		}

		descSetLayoutCreateInfo.bindingCount = db-dbs;
		descSetLayoutCreateInfo.pBindings = dbs;
		if (vk.khr_push_descriptor)
			descSetLayoutCreateInfo.flags |= VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
		VkAssert(vkCreateDescriptorSetLayout(vk.device, &descSetLayoutCreateInfo, NULL, &desclayout));
		prog->desclayout = desclayout;
	}

	{
		VkDescriptorSetLayout sets[1] = {prog->desclayout};
		VkPipelineLayout layout;
		VkPushConstantRange push[1];
		VkPipelineLayoutCreateInfo pipeLayoutCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
		push[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		push[0].offset = 0;
		push[0].size = sizeof(vec4_t);

		pipeLayoutCreateInfo.flags = 0;
		pipeLayoutCreateInfo.setLayoutCount = countof(sets);
		pipeLayoutCreateInfo.pSetLayouts = sets;
		pipeLayoutCreateInfo.pushConstantRangeCount = !strcmp(name, "fixedemu_flat");
		pipeLayoutCreateInfo.pPushConstantRanges = push;
		VkAssert(vkCreatePipelineLayout(vk.device, &pipeLayoutCreateInfo, vkallocationcb, &layout));
		prog->layout = layout;
	}
}

//VKSPIRV_OUTPUTS_BEGIN
//scans a fragment shader's spir-v for Output variables with explicit locations, returning a bitmask of the colour locations it writes.
//used so that pipelines for multiple render targets don't stomp on targets that a shader never writes (which would otherwise be undefined).
static unsigned int VK_SPIRV_FragOutputMask(const uint32_t *code, size_t bytes)
{
	enum {OpDecorate=71, OpVariable=59, DecorationLocation=30, StorageClassOutput=3};
	size_t words = bytes/4, i, j, len;
	unsigned int mask = 0;
	if (words < 5 || code[0] != 0x07230203)
		return 1;	//not spir-v we understand. assume the usual single output.
	for (i = 5; i < words; i += len)
	{
		len = code[i]>>16;
		if (!len || i+len > words)
			break;
		if ((code[i]&0xffff) == OpVariable && len >= 4 && code[i+3] == StorageClassOutput)
		{	//find this variable's location (if it has one. builtins like gl_FragDepth don't)
			uint32_t id = code[i+2];
			size_t dlen;
			for (j = 5; j < words; j += dlen)
			{
				dlen = code[j]>>16;
				if (!dlen || j+dlen > words)
					break;
				if ((code[j]&0xffff) == OpDecorate && dlen >= 4 && code[j+1] == id && code[j+2] == DecorationLocation)
				{
					if (code[j+3] < 8)
						mask |= 1u<<code[j+3];
					break;
				}
			}
		}
	}
	return mask;
}
//VKSPIRV_OUTPUTS_END
//does it have a 'layout(constant_id=specid) const'?
static qboolean VK_SPIRV_HasSpecConstant(const uint32_t *code, size_t bytes, uint32_t specid)
{
	enum {OpDecorate=71, DecorationSpecId=1};
	size_t words = bytes/4, i, len;
	if (words < 5 || code[0] != 0x07230203)
		return false;
	for (i = 5; i < words; i += len)
	{
		len = code[i]>>16;
		if (!len || i+len > words)
			break;
		if ((code[i]&0xffff) == OpDecorate && len >= 4 && code[i+2] == DecorationSpecId && code[i+3] == specid)
			return true;
	}
	return false;
}

qboolean VK_LoadBlob(program_t *prog, void *blobdata, const char *name)
{
	//fixme: should validate that the offset+lengths are within the blobdata.
	struct blobheader *blob = blobdata;
	VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	VkShaderModule vert, frag;
	unsigned char *cvardata;

	if (blob->blobmagic[0] != 0xff || blob->blobmagic[1] != 'S' || blob->blobmagic[2] != 'P' || blob->blobmagic[3] != 'V')
	{
		Con_Printf(CON_ERROR"Blob %s is outdated\n", name);
		return false;	//bad magic.
	}
	if (blob->blobversion != 1)
	{
		Con_Printf(CON_ERROR"Blob %s is outdated\n", name);
		return false;
	}

	prog->supportedpermutations = blob->permutations;
#define VKPERMUTATION_RAYQUERY			(1u<<31)
	if (blob->permutations&~((PERMUTATIONS-1)|VKPERMUTATION_RAYQUERY))
	{
		Con_Printf("Blob %s has unknown permutations\n", name);
		return false;
	}
	if (prog->supportedpermutations&VKPERMUTATION_RAYQUERY)
	{	//not really a permutation.
#ifndef VK_KHR_ray_query
		Con_Printf(CON_ERROR"Blob %s requires vk_khr_ray_query\n", name);
		return false;
#else
		if (!vk.khr_ray_query)
		{	//the actual spv extension. let compiling catch it?
			Con_Printf(CON_ERROR"Blob %s requires vk_khr_ray_query\n", name);
			return false;
		}
		if (!vk.khr_acceleration_structure)
		{	//what we're meant to be using to feed it... *sigh*
			Con_Printf(CON_ERROR"Blob %s requires vk_khr_acceleration_structure\n", name);
			return false;
		}
		prog->supportedpermutations&=~VKPERMUTATION_RAYQUERY;
		prog->rayquery = true;
#endif
	}
	else
		prog->rayquery = false;

	info.flags = 0;
	info.codeSize = blob->vertlength;
	info.pCode = (uint32_t*)((char*)blob+blob->vertoffset);
	VkAssert(vkCreateShaderModule(vk.device, &info, vkallocationcb, &vert));
	DebugSetName(VK_OBJECT_TYPE_SHADER_MODULE, (uint64_t)vert, name);

	info.flags = 0;
	info.codeSize = blob->fraglength;
	info.pCode = (uint32_t*)((char*)blob+blob->fragoffset);
	VkAssert(vkCreateShaderModule(vk.device, &info, vkallocationcb, &frag));
	DebugSetName(VK_OBJECT_TYPE_SHADER_MODULE, (uint64_t)frag, name);

	prog->vert = vert;
	prog->frag = frag;
	prog->fragoutputs = VK_SPIRV_FragOutputMask((const uint32_t*)((char*)blob+blob->fragoffset), blob->fraglength);
	prog->hdrglow = VK_SPIRV_HasSpecConstant((const uint32_t*)((char*)blob+blob->fragoffset), blob->fraglength, 1) && ((blob->permutations & PERMUTATION_FULLBRIGHT) || !strncmp(name, "altwater_lava", 13) || strstr(name, "#GLOW=1"));
	prog->numsamplers = blob->numtextures;
	prog->defaulttextures = blob->defaulttextures;

	if (blob->cvarslength)
	{
		prog->cvardata = BZ_Malloc(blob->cvarslength);
		prog->cvardatasize = blob->cvarslength;
		memcpy(prog->cvardata, (char*)blob+blob->cvarsoffset, blob->cvarslength);
	}
	else
	{
		prog->cvardata = NULL;
		prog->cvardatasize = 0;
	}

	//go through the cvars and a) validate them. b) create them with the right defaults.
	//FIXME: validate
	for (cvardata = prog->cvardata; cvardata < prog->cvardata + prog->cvardatasize; )
	{
		unsigned char type = cvardata[2], size = cvardata[3]-'0';
		const char *cvarname;
		cvar_t *var;

		cvardata += 4;
		cvarname = cvardata;
		cvardata += strlen(cvarname)+1;

		if (type >= 'A' && type <= 'Z')
		{	//args will be handled by the blob loader.
			//the blob contains default values, overwrite them with the user's preferences...
			VK_ShaderReadArgument(name, cvarname, type, size, cvardata);
		}
		else
		{
			var = Cvar_FindVar(cvarname);
			if (var)
				var->flags |= CVAR_SHADERSYSTEM;	//just in case
			else
			{
				union
				{
					int i;
					float f;
				} u;
				char value[128];
				uint32_t i;
				*value = 0;
				for (i = 0; i < size; i++)
				{
					u.i = (cvardata[i*4+0]<<24)|(cvardata[i*4+1]<<16)|(cvardata[i*4+2]<<8)|(cvardata[i*4+3]<<0);
					if (i)
						Q_strncatz(value, " ", sizeof(value));
					if (type == 'i' || type == 'b')
						Q_strncatz(value, va("%i", u.i), sizeof(value));
					else
						Q_strncatz(value, va("%f", u.f), sizeof(value));
				}
				Cvar_Get(cvarname, value, CVAR_SHADERSYSTEM, "GLSL Settings");
			}
		}
		cvardata += 4*size;
	}

	VK_FinishProg(prog, name);

	prog->pipelines = NULL;	//generated as needed, depending on blend states etc.
	return true;
}
static void VKBE_ReallyDeleteProg(void *vprog)
{	//nothing else is refering to this data any more, its safe to obliterate it.
	program_t *prog = vprog;
	struct pipeline_s *pipe;
	while(prog->pipelines)
	{
		pipe = prog->pipelines;
		prog->pipelines = pipe->next;

		if (pipe->pipeline)
			vkDestroyPipeline(vk.device, pipe->pipeline, vkallocationcb);
		Z_Free(pipe);
	}
	if (prog->layout)
		vkDestroyPipelineLayout(vk.device, prog->layout, vkallocationcb);
	if (prog->desclayout)
		vkDestroyDescriptorSetLayout(vk.device, prog->desclayout, vkallocationcb);
	if (prog->vert)
		vkDestroyShaderModule(vk.device, prog->vert, vkallocationcb);
	if (prog->frag)
		vkDestroyShaderModule(vk.device, prog->frag, vkallocationcb);
}

void VKBE_DeleteProg(program_t *prog)
{
	//schedule the deletes when its safe to do so.
	VK_AtFrameEnd(VKBE_ReallyDeleteProg, prog, sizeof(*prog));

	//clear stuff out so that the caller doesn't get confused.
	Z_Free(prog->cvardata);
	prog->cvardata = NULL;
	prog->pipelines = NULL;
	prog->layout = VK_NULL_HANDLE;
	prog->desclayout = VK_NULL_HANDLE;
	prog->vert = VK_NULL_HANDLE;
	prog->frag = VK_NULL_HANDLE;
}

static unsigned int VKBE_ApplyShaderBits(unsigned int bits)
{
	if (shaderstate.flags & (BEF_FORCEADDITIVE|BEF_FORCETRANSPARENT|BEF_FORCENODEPTH|BEF_FORCEDEPTHTEST|BEF_FORCEDEPTHWRITE|BEF_LINES))
	{
		if (shaderstate.flags & BEF_FORCEADDITIVE)
			bits = (bits & ~(SBITS_MISC_DEPTHWRITE|SBITS_BLEND_BITS|SBITS_ATEST_BITS))
						| (SBITS_SRCBLEND_SRC_ALPHA | SBITS_DSTBLEND_ONE);
		else if (shaderstate.flags & BEF_FORCETRANSPARENT)
		{
			if ((bits & SBITS_BLEND_BITS) == (SBITS_SRCBLEND_ONE|SBITS_DSTBLEND_ZERO) || !(bits & SBITS_BLEND_BITS) || (bits&SBITS_ATEST_GE128)) 	/*if transparency is forced, clear alpha test bits*/
				bits = (bits & ~(SBITS_MISC_DEPTHWRITE|SBITS_BLEND_BITS|SBITS_ATEST_BITS))
							| (SBITS_SRCBLEND_SRC_ALPHA | SBITS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
		}

		if (shaderstate.flags & BEF_FORCENODEPTH) 	/*EF_NODEPTHTEST dp extension*/
			bits |= SBITS_MISC_NODEPTHTEST;
		else
		{
			if (shaderstate.flags & BEF_FORCEDEPTHTEST)
				bits &= ~SBITS_MISC_NODEPTHTEST;
			if (shaderstate.flags & BEF_FORCEDEPTHWRITE)
				bits |= SBITS_MISC_DEPTHWRITE;
		}

		if (shaderstate.flags & BEF_LINES)
			bits |= SBITS_LINES;
	}
	return bits;
}

static const char LIGHTPASS_SHADER[] = "\
{\n\
	program rtlight\n\
	{\n\
		nodepth\n\
		blendfunc add\n\
	}\n\
}";
static const char LIGHTPASS_SHADER_RQ[] = "\
{\n\
	program rq_rtlight\n\
	{\n\
		nodepth\n\
		blendfunc add\n\
	}\n\
}";

static void VKBE_Precompile(void);
void VKBE_Init(void)
{
	int i;
	char *c;

	sh_config.pDeleteProg = VKBE_DeleteProg;
	sh_config.pPrecompile = VKBE_Precompile;

	be_maxpasses = 1;
	memset(&shaderstate, 0, sizeof(shaderstate));
	shaderstate.inited = true;
	for (i = 0; i < MAXRLIGHTMAPS; i++)
	{
		shaderstate.dummybatch.lightmap[i] = -1;
		shaderstate.dummybatch.lmlightstyle[i] = INVALID_LIGHTSTYLE;
	}

	shaderstate.identitylighting = 1;
	shaderstate.identitylightmap = 1;

	//make sure the world draws correctly
	r_worldentity.shaderRGBAf[0] = 1;
	r_worldentity.shaderRGBAf[1] = 1;
	r_worldentity.shaderRGBAf[2] = 1;
	r_worldentity.shaderRGBAf[3] = 1;
	r_worldentity.axis[0][0] = 1;
	r_worldentity.axis[1][1] = 1;
	r_worldentity.axis[2][2] = 1;
	r_worldentity.light_avg[0] = 1;
	r_worldentity.light_avg[1] = 1;
	r_worldentity.light_avg[2] = 1;

	FTable_Init();

	shaderstate.depthonly = R_RegisterShader("depthonly", SUF_NONE, 
				"{\n"
					"program depthonly\n"
					"{\n"
						"depthwrite\n"
						"maskcolor\n"
					"}\n"
				"}\n");


	shaderstate.programfixedemu[0] = Shader_FindGeneric("fixedemu", QR_VULKAN);
	shaderstate.programfixedemu[1] = Shader_FindGeneric("fixedemu_flat", QR_VULKAN);

	R_InitFlashblends();

/*
	{
		VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
		VkDescriptorPoolSize dpisz[2];
		dpi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
		dpi.maxSets = 512;
		dpi.poolSizeCount = countof(dpisz);
		dpi.pPoolSizes = dpisz;

		dpisz[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		dpisz[0].descriptorCount = 2;

		dpisz[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		dpisz[1].descriptorCount = MAX_TMUS;

		VkAssert(vkCreateDescriptorPool(vk.device, &dpi, NULL, &shaderstate.texturedescpool));
	}
*/
	{
		struct stagingbuf lazybuf;
		void *buffer = VKBE_CreateStagingBuffer(&lazybuf, sizeof(vec4_t)*65536+sizeof(vec3_t)*3*65536, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
		vec4_t *col = buffer;
		vec3_t *norm = (vec3_t*)(col+65536);
		vec3_t *sdir = norm+65536;
		vec3_t *tdir = sdir+65536;
		for (i = 0; i < 65536; i++)
		{
			Vector4Set(col[i], 1, 1, 1, 1);
			VectorSet(norm[i], 1, 0, 0);
			VectorSet(sdir[i], 0, 1, 0);
			VectorSet(tdir[i], 0, 0, 1);
		}
		shaderstate.staticbuf = VKBE_FinishStaging(&lazybuf, &shaderstate.staticbufmem);
	}


	c = vk_stagingbuffers.string;
	if (*c)
	{
		vk_usedynamicstaging = 0;
		while (*c)
		{
			if (*c == 'u')
				vk_usedynamicstaging |= 1u<<DB_UBO;
			else if (*c == 'e' || *c == 'i')
				vk_usedynamicstaging |= 1u<<DB_EBO;
			else if (*c == 'v')
				vk_usedynamicstaging |= 1u<<DB_VBO;
			else if (*c == '0')
				vk_usedynamicstaging |= 0;	//for explicly none.
			else
				Con_Printf("%s: unknown char %c\n", vk_stagingbuffers.string, *c);
			c++;
		}
	}
	else
		vk_usedynamicstaging = 0u;
}

static struct descpool *VKBE_CreateDescriptorPool(void)
{
	struct descpool *np = Z_Malloc(sizeof(*np));
	
	VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	VkDescriptorPoolSize dpisz[3];
	dpi.flags = 0;
	dpi.maxSets = np->totalsets = 512;
	dpi.poolSizeCount = 0;
	dpi.pPoolSizes = dpisz;

	dpisz[dpi.poolSizeCount].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	dpisz[dpi.poolSizeCount].descriptorCount = 2*dpi.maxSets;
	dpi.poolSizeCount++;

	dpisz[dpi.poolSizeCount].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	dpisz[dpi.poolSizeCount].descriptorCount = MAX_TMUS*dpi.maxSets;
	dpi.poolSizeCount++;

#ifdef VK_KHR_acceleration_structure
	if (vk.khr_acceleration_structure)
	{
		dpisz[dpi.poolSizeCount].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		dpisz[dpi.poolSizeCount].descriptorCount = dpi.maxSets;
		dpi.poolSizeCount++;
	}
#endif

	VkAssert(vkCreateDescriptorPool(vk.device, &dpi, NULL, &np->pool));

	return np;
}
static VkDescriptorSet VKBE_TempDescriptorSet(VkDescriptorSetLayout layout)
{
	VkDescriptorSet ret;
	VkDescriptorSetAllocateInfo setinfo = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};

	if (vk.descpool->availsets == 0)
	{
		if (vk.descpool->next)
			vk.descpool = vk.descpool->next;
		else
			vk.descpool = vk.descpool->next = VKBE_CreateDescriptorPool();
		vkResetDescriptorPool(vk.device, vk.descpool->pool, 0);
		vk.descpool->availsets = vk.descpool->totalsets;
	}
	vk.descpool->availsets--;

	setinfo.descriptorPool = vk.descpool->pool;
	setinfo.descriptorSetCount = 1;
	setinfo.pSetLayouts = &layout;
	vkAllocateDescriptorSets(vk.device, &setinfo, &ret);

	return ret;
}

static const struct
{
	const char *name;
	VkBufferUsageFlags usage;
	qboolean nomap;
	VkDeviceSize align;
} dynbuf_info[DB_MAX] =
{	//FIXME: set alignment properly.
	{"DB_VBO",	VK_BUFFER_USAGE_VERTEX_BUFFER_BIT},
	{"DB_EBO",	VK_BUFFER_USAGE_INDEX_BUFFER_BIT},
	{"DB_UBO",	VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT},
	{"DB_STAGING",	VK_BUFFER_USAGE_TRANSFER_SRC_BIT},
#ifdef VK_KHR_acceleration_structure
	{"DB_ACCELERATIONSTRUCT",	VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR|VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, true, 256},
	{"DB_ACCELERATIONSCRATCH",	VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true},
	{"DB_ACCELERATIONMESHDATA",	VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT},
	{"DB_ACCELERATIONINSTANCE",	VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT},
#endif
};
//creates a new dynamic buffer for us to use while streaming. because spoons.
static struct dynbuffer *VKBE_AllocNewStreamingBuffer(struct dynbuffer **link, enum dynbuf_e type, VkDeviceSize minsize)
{
	VkBufferCreateInfo bufinf = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	VkMemoryRequirements mem_reqs;
	VkMemoryAllocateInfo memAllocInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	VkMemoryAllocateFlagsInfo memAllocFlagsInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
	struct dynbuffer *n = Z_Malloc(sizeof(*n));
	qboolean usestaging = (vk_usedynamicstaging & (1u<<type))!=0;

	while(1)
	{
		bufinf.flags = 0;
		bufinf.size = n->size = (1u<<20);
		bufinf.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		bufinf.queueFamilyIndexCount = 0;
		bufinf.pQueueFamilyIndices = NULL;

		while (bufinf.size < minsize)
			bufinf.size *= 2;

		n->size = bufinf.size;

		bufinf.usage = dynbuf_info[type].usage;
		if (type != DB_STAGING && usestaging)
		{
			//create two buffers, one staging/host buffer and one device buffer
			bufinf.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
			vkCreateBuffer(vk.device, &bufinf, vkallocationcb, &n->devicebuf);
			DebugSetName(VK_OBJECT_TYPE_BUFFER, (uint64_t)n->devicebuf, dynbuf_info[type].name);
			bufinf.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
			vkCreateBuffer(vk.device, &bufinf, vkallocationcb, &n->stagingbuf);
			DebugSetName(VK_OBJECT_TYPE_BUFFER, (uint64_t)n->devicebuf, "DB_AUTOSTAGING");

			vkGetBufferMemoryRequirements(vk.device, n->devicebuf, &mem_reqs);
			n->align = mem_reqs.alignment-1;
			memAllocInfo.allocationSize = mem_reqs.size;
			memAllocInfo.memoryTypeIndex = vk_find_memory_require(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
			VkAssert(vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &n->devicememory));
			DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)n->devicememory, "DB_AUTOSTAGING");
			VkAssert(vkBindBufferMemory(vk.device, n->devicebuf, n->devicememory, 0));

			n->renderbuf = n->devicebuf;
		}
		else
		{	//single buffer. we'll write directly to the buffer.
			vkCreateBuffer(vk.device, &bufinf, vkallocationcb, &n->stagingbuf);
			DebugSetName(VK_OBJECT_TYPE_BUFFER, (uint64_t)n->stagingbuf, dynbuf_info[type].name);

			n->renderbuf = n->stagingbuf;
		}

		//now allocate some host-visible memory for the buffer that we're going to map.
		vkGetBufferMemoryRequirements(vk.device, n->stagingbuf, &mem_reqs);
		n->align = mem_reqs.alignment-1;
		memAllocInfo.allocationSize = mem_reqs.size;
		memAllocInfo.memoryTypeIndex = ~0;
		if (memAllocInfo.memoryTypeIndex == ~0 && dynbuf_info[type].nomap)
			memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	//	if (memAllocInfo.memoryTypeIndex == ~0)
	//		memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
		if (memAllocInfo.memoryTypeIndex == ~0 && n->renderbuf == n->stagingbuf)	//probably won't get anything, but whatever.
			memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (memAllocInfo.memoryTypeIndex == ~0)
			memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
		if (memAllocInfo.memoryTypeIndex == ~0)
		{	//if we can't find any usable memory, force staging instead.
			vkDestroyBuffer(vk.device, n->stagingbuf, vkallocationcb);
			if (usestaging)
				Sys_Error("Unable to allocate buffer memory");
			usestaging = true;
			continue;
		}
		memAllocFlagsInfo.flags = 0;
		if (bufinf.usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
			memAllocFlagsInfo.flags |= VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
		if (memAllocFlagsInfo.flags)
			memAllocInfo.pNext = &memAllocFlagsInfo;
		VkAssert(vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &n->stagingmemory));
		DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)n->stagingmemory, dynbuf_info[type].name);
		VkAssert(vkBindBufferMemory(vk.device, n->stagingbuf, n->stagingmemory, 0));

		if (dynbuf_info[type].nomap)
		{
			n->ptr = NULL;	//don't want to map this.
			n->stagingcoherent = true;
		}
		else
		{
			VkAssert(vkMapMemory(vk.device, n->stagingmemory, 0, n->size, 0, &n->ptr));	//persistent-mapped.

			n->stagingcoherent = !!(vk.memory_properties.memoryTypes[memAllocInfo.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
		}
		n->next = *link;
		*link = n;
		return n;
	}
}
static void *fte_restrict VKBE_AllocateStreamingSpace(enum dynbuf_e type, size_t datasize, VkBuffer *buf, VkDeviceSize *offset)
{	//FIXME: ubos need alignment
	struct dynbuffer *b = vk.dynbuf[type];
	void *ret;
	if (!b)
	{
		if (!vk.frame->dynbufs[type])
			VKBE_AllocNewStreamingBuffer(&vk.frame->dynbufs[type], type, datasize);
		b = vk.dynbuf[type] = vk.frame->dynbufs[type];
		b->offset = b->flushed = 0;
	}

	if (offset?	//urgh...
		b->offset + datasize > b->size:		//regular offsetable buffer...
		(b->offset || datasize > b->size))	//stoopid buffer space that must have the whole buffer to itself for some reason.
	{
		//flush the old one, just in case.
		if (!b->stagingcoherent)
		{
			VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
			range.offset = b->flushed;
			range.size = b->offset-b->flushed;
			range.memory = b->stagingmemory;
			vkFlushMappedMemoryRanges(vk.device, 1, &range);
		}

		if (b->devicebuf != VK_NULL_HANDLE)
		{
			struct vk_fencework *fence = VK_FencedBegin(NULL, 0);
			VkBufferCopy bcr = {0};
			bcr.srcOffset = b->flushed;
			bcr.dstOffset = b->flushed;
			bcr.size = b->offset-b->flushed;
			vkCmdCopyBuffer(fence->cbuf, b->stagingbuf, b->devicebuf, 1, &bcr);
			VK_FencedSubmit(fence);
		}

		if (!b->next || b->next->size < datasize)	//the next one might be from an earlier frame that didn't need as much. a bigger one goes in front of it.
			VKBE_AllocNewStreamingBuffer(&b->next, type, datasize);
		b = vk.dynbuf[type] = b->next;
		b->offset = 0;
		b->flushed = 0;
	}

	*buf = b->renderbuf;
	if (offset)
		*offset = b->offset;

	ret = (qbyte*)b->ptr + b->offset;
	b->offset += datasize;	//FIXME: alignment
	if (dynbuf_info[type].align)
	{
		b->offset += dynbuf_info[type].align;
		b->offset &= ~(dynbuf_info[type].align-1);
	}
	return ret;
}

//called when a new swapchain has been created.
//makes sure there's no nulls or anything.
void VKBE_InitFramePools(struct vkframe *frame)
{
	uint32_t i;
	for (i = 0; i < DB_MAX; i++)
		frame->dynbufs[i] = NULL;
	frame->descpools = vk.khr_push_descriptor?NULL:VKBE_CreateDescriptorPool();


	frame->numcbufs = 0;
	frame->maxcbufs = 0;
	frame->cbufs = NULL;
	/*{
		VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
		cbai.commandPool = vk.cmdpool;
		cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		cbai.commandBufferCount = frame->maxcbufs;
		VkAssert(vkAllocateCommandBuffers(vk.device, &cbai, frame->cbufs));
	}*/

	{
		VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
		fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
		VkAssert(vkCreateFence(vk.device,&fci,vkallocationcb,&frame->finishedfence));
	}
}

//called just before submits
//makes sure that our persistent-mapped memory writes can actually be seen by the hardware.
void VKBE_FlushDynamicBuffers(void)
{
	struct vk_fencework *fence = NULL;
	uint32_t i;
	struct dynbuffer *d;
	VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};

	for (i = 0; i < DB_MAX; i++)
	{
		d = vk.dynbuf[i];
		if (!d || d->flushed == d->offset)
			continue;

		if (!d->stagingcoherent)
		{
			range.offset = d->flushed;
			range.size = d->offset - d->flushed;
			range.memory = d->stagingmemory;
			vkFlushMappedMemoryRanges(vk.device, 1, &range);
		}

		if (d->devicebuf != VK_NULL_HANDLE)
		{	
			VkBufferCopy bcr = {0};
			bcr.srcOffset = d->flushed;
			bcr.dstOffset = d->flushed;
			bcr.size = d->offset - d->flushed;
			if (!fence)
				fence = VK_FencedBegin(NULL, 0);
			vkCmdCopyBuffer(fence->cbuf, d->stagingbuf, d->devicebuf, 1, &bcr);
		}
		d->flushed = d->offset;
	}

	if (fence)
		VK_FencedSubmit(fence);
}

void VKBE_Set2D(qboolean twodee)
{
	if (twodee)
		shaderstate.forcebeflags = BEF_FORCENODEPTH;
	else
		shaderstate.forcebeflags = 0;
	shaderstate.curtime = realtime;
}

#ifdef VK_KHR_acceleration_structure
static void VKBE_DestroyTLAS(void *ctx)
{
	VkAccelerationStructureKHR *tlas = ctx;
	vkDestroyAccelerationStructureKHR(vk.device, *tlas, vkallocationcb);
}
static VkDeviceAddress VKBE_GetBufferDeviceAddress(VkBuffer buf)
{
	VkBufferDeviceAddressInfo info = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, buf};
	return vkGetBufferDeviceAddress(vk.device, &info);
}

struct blasgeom_s
{
	VkBuffer vertbuf;
	VkBuffer idxbuf;
	VkDeviceSize vertoffset;
	VkDeviceSize idxoffset;
	size_t numverts;
	size_t numtris;
};
static qboolean VKBE_GenerateAccelerationMesh_BSP(model_t *mod, struct blasgeom_s *geom)
{
	unsigned int sno;
	msurface_t *surf;
	mesh_t *mesh;
	unsigned int numverts;
	unsigned int numindexes,i;
	unsigned int *ptr_elements;
	vec3_t *ptr_verts;

	numverts = 0;
	numindexes = 0;
	for (sno = 0; sno < mod->nummodelsurfaces; sno++)
	{
		surf = &mod->surfaces[sno+mod->firstmodelsurface];
		if (surf->flags & (SURF_DRAWSKY|SURF_DRAWTURB))
			continue;

		if (surf->mesh)
		{
			mesh = surf->mesh;
			numverts += mesh->numvertexes;
			numindexes += mesh->numindexes;
		}
		else if (surf->numedges > 2)
		{
			numverts += surf->numedges;
			numindexes += (surf->numedges-2) * 3;
		}
	}
	if (!numindexes)
		return false;

geom->idxoffset = geom->vertoffset = 0;
	ptr_elements = VKBE_AllocateStreamingSpace(DB_ACCELERATIONMESHDATA, sizeof(*ptr_elements)*numindexes, &geom->idxbuf, &geom->idxoffset);
	ptr_verts = VKBE_AllocateStreamingSpace(DB_ACCELERATIONMESHDATA, sizeof(*ptr_verts)*numverts, &geom->vertbuf, &geom->vertoffset);

	numverts = 0;
	numindexes = 0;

	for (sno = 0; sno < mod->nummodelsurfaces; sno++)
	{
		surf = &mod->surfaces[sno+mod->firstmodelsurface];
		if (surf->flags & (SURF_DRAWSKY|SURF_DRAWTURB))
			continue;

		if (surf->mesh)
		{
			mesh = surf->mesh;
			for (i = 0; i < mesh->numvertexes; i++)
				VectorCopy(mesh->xyz_array[i], ptr_verts[numverts+i]);
			for (i = 0; i < mesh->numindexes; i+=3)
			{
				//flip the triangles as we go
				ptr_elements[numindexes+i+0] = numverts+mesh->indexes[i+2];
				ptr_elements[numindexes+i+1] = numverts+mesh->indexes[i+1];
				ptr_elements[numindexes+i+2] = numverts+mesh->indexes[i+0];
			}
			numverts += mesh->numvertexes;
			numindexes += i;
		}
		else if (surf->numedges > 2)
		{
			float *vec;
			medge_t *edge;
			int lindex;
			for (i = 0; i < surf->numedges; i++)
			{
				lindex = mod->surfedges[surf->firstedge + i];

				if (lindex > 0)
				{
					edge = &mod->edges[lindex];
					vec = mod->vertexes[edge->v[0]].position;
				}
				else
				{
					edge = &mod->edges[-lindex];
					vec = mod->vertexes[edge->v[1]].position;
				}

				VectorCopy(vec, ptr_verts[numverts+i]);
			}
			for (i = 2; i < surf->numedges; i++)
			{
				//quake is backwards, not ode
				ptr_elements[numindexes++] = numverts+i;
				ptr_elements[numindexes++] = numverts+i-1;
				ptr_elements[numindexes++] = numverts;
			}
			numverts += surf->numedges;
		}
	}

	geom->numverts = numverts;
	geom->numtris = numindexes/3;
	return true;
}
static VkAccelerationStructureKHR VKBE_GenerateBLAS(model_t *mod)
{
	struct blasgeom_s geom = {VK_NULL_HANDLE,VK_NULL_HANDLE,0,0};
	VkAccelerationStructureCreateInfoKHR asci = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
	VkAccelerationStructureBuildGeometryInfoKHR asbgi = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
	uint32_t maxPrimitiveCounts[1] = {0};
	VkAccelerationStructureGeometryKHR asg[1];
	VkAccelerationStructureBuildRangeInfoKHR asbri[1];
	VkAccelerationStructureBuildRangeInfoKHR const *const asbrip = {asbri};

	VkAccelerationStructureBuildSizesInfoKHR asbsi = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};

	VkBuffer transformbuf, scratchbuf;
	VkDeviceSize transformoffset = 0;

	//this is stupid. oh well.
	VkTransformMatrixKHR *transform;
	transform = VKBE_AllocateStreamingSpace(DB_ACCELERATIONINSTANCE, sizeof(*transform), &transformbuf, &transformoffset);
	Vector4Set(transform->matrix[0], 1,0,0,0);
	Vector4Set(transform->matrix[1], 0,1,0,0);
	Vector4Set(transform->matrix[2], 0,0,1,0);

	//FIXME: use of VKBE_AllocateStreamingSpace on the geomdata, transform, and blas storage itself mean we can only use this for a single frame, regenerating each time. which is wasteful for a blas that contains the entire worldmodel.
	VKBE_GenerateAccelerationMesh_BSP(mod, &geom);

	asg[0].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	asg[0].pNext = NULL;
	asg[0].flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
	asg[0].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
	asg[0].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
	asg[0].geometry.triangles.pNext = NULL;
	asg[0].geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
	asg[0].geometry.triangles.vertexData.deviceAddress = VKBE_GetBufferDeviceAddress(geom.vertbuf);
	asg[0].geometry.triangles.vertexStride = sizeof(vec3_t);
	asg[0].geometry.triangles.maxVertex = geom.numverts;
	asg[0].geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
	asg[0].geometry.triangles.indexData.deviceAddress = VKBE_GetBufferDeviceAddress(geom.idxbuf);
	asg[0].geometry.triangles.transformData.deviceAddress = VKBE_GetBufferDeviceAddress(transformbuf);

	asbri[0].firstVertex = geom.vertoffset/sizeof(vec3_t);
	asbri[0].primitiveCount = maxPrimitiveCounts[0] = geom.numtris;
	asbri[0].primitiveOffset = geom.idxoffset;
	asbri[0].transformOffset = transformoffset;

	asci.createFlags = 0;
	asci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	asci.deviceAddress = 0;	//no overriding here.

	asbgi.type = asci.type;
	asbgi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR /* | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR*/;
	asbgi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	asbgi.srcAccelerationStructure = VK_NULL_HANDLE; //ignored here
	asbgi.dstAccelerationStructure = VK_NULL_HANDLE; //filled in later
	asbgi.geometryCount = countof(asg);
	asbgi.pGeometries = asg;
	asbgi.ppGeometries = NULL;	//too much indirection! oh noes!

	VKBE_FlushDynamicBuffers();

	vkGetAccelerationStructureBuildSizesKHR(vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &asbgi, maxPrimitiveCounts, &asbsi);
	VKBE_AllocateStreamingSpace(DB_ACCELERATIONSTRUCT, asci.size = asbsi.accelerationStructureSize, &asci.buffer, &asci.offset);
	VKBE_AllocateStreamingSpace(DB_ACCELERATIONSCRATCH, asbsi.buildScratchSize, &scratchbuf, NULL);
	asbgi.scratchData.deviceAddress = VKBE_GetBufferDeviceAddress(scratchbuf);

	vkCreateAccelerationStructureKHR(vk.device, &asci, vkallocationcb, &asbgi.dstAccelerationStructure);
	DebugSetName(VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, (uint64_t)asbgi.dstAccelerationStructure, "ShadowBLAS");
	vkCmdBuildAccelerationStructuresKHR(vk.rendertarg->cbuf, 1, &asbgi, &asbrip);

	{
		VkMemoryBarrier membarrier	= {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
		membarrier.srcAccessMask	= VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		membarrier.dstAccessMask	= VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
		vkCmdPipelineBarrier(vk.rendertarg->cbuf, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &membarrier, 0, NULL, 0, NULL);
	}
	return asbgi.dstAccelerationStructure;
}
static VkAccelerationStructureKHR VKBE_GenerateTLAS(void)
{
	VkAccelerationStructureKHR blas = VKBE_GenerateBLAS(r_worldentity.model);
	VkAccelerationStructureDeviceAddressInfoKHR blasinfo = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, NULL, blas};
	VkAccelerationStructureCreateInfoKHR asci = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
	VkAccelerationStructureBuildGeometryInfoKHR asbgi = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
	uint32_t maxPrimitiveCounts[1] = {0};
	VkAccelerationStructureGeometryKHR asg[1];
	VkAccelerationStructureBuildRangeInfoKHR asbri[1];
	VkAccelerationStructureBuildRangeInfoKHR const *const asbrip = {asbri};

	VkAccelerationStructureBuildSizesInfoKHR asbsi = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};

	VkBuffer instancesbuf, scratchbuf;
	VkDeviceSize instancesofs = 0;
	size_t numinstances = 1;
	VkAccelerationStructureInstanceKHR *instances = VKBE_AllocateStreamingSpace(DB_ACCELERATIONINSTANCE, sizeof(*instances)*numinstances, &instancesbuf, &instancesofs);

#if 0
	batch_t **worldbatches = r_worldentity.model->batches; //FIXME
	batch_t *batch;
	int i, id = 0;
	for (i = 0; i < SHADER_SORT_COUNT; i++)
	{
		if (worldbatches)
		{
			for (batch = worldbatches[i]; batch; batch = batch->next)
			{
				if (batch->meshes == batch->firstmesh)
					continue;	//nothing to do...

				if (batch->buildmeshes)
					batch->buildmeshes(batch);

				{
					shader_t *shader = batch->shader;
					unsigned int bf;
					unsigned int nummeshes = batch->meshes - batch->firstmesh;
					if (!nummeshes)
						continue;

					//ubo[id].stuff = ...;

					VectorCopy(batch->ent->axis[0], instances->transform.matrix[0]);	instances->transform.matrix[0][3] = batch->ent->origin[0];
					VectorCopy(batch->ent->axis[1], instances->transform.matrix[1]);	instances->transform.matrix[1][3] = batch->ent->origin[1];
					VectorCopy(batch->ent->axis[2], instances->transform.matrix[2]);	instances->transform.matrix[2][3] = batch->ent->origin[2];
					instances->instanceCustomIndex = id++;	//extra info
					if (batch->shader->flags & SHADER_SKY)
						instances->mask = 0x2;
					else if (batch->shader->sort > SHADER_SORT_OPAQUE)
						instances->mask = 0x4;
					else
						instances->mask = 0x1;
					instances->instanceShaderBindingTableRecordOffset = shader->id;	//material id
					if (shader->flags & SHADER_CULL_FRONT)
						instances->flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE_BIT_KHR;
					else if (shader->flags & SHADER_CULL_BACK)
						instances->flags = 0;
					else
						instances->flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
					instances->accelerationStructureReference = batch->blas;	//no half measures
				}
			}
		}
		//and non-world too... may require temporary blas for lerping/skeletal models.
	}
#else
	Vector4Set(instances->transform.matrix[0], 1,0,0,0);
	Vector4Set(instances->transform.matrix[1], 0,1,0,0);
	Vector4Set(instances->transform.matrix[2], 0,0,1,0);
	instances->instanceCustomIndex = 0; //index into our ssbo... if we had one...
	instances->mask = 0x01;
	instances->instanceShaderBindingTableRecordOffset = 0;	//FIXME: alphamasked stuff needs a texture somehow
	instances->flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR; //FIXME: optimise
	instances->accelerationStructureReference = vkGetAccelerationStructureDeviceAddressKHR(vk.device, &blasinfo);
#endif
	asg[0].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	asg[0].pNext = NULL;
	asg[0].flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
	asg[0].geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	asg[0].geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	asg[0].geometry.instances.pNext = NULL;
	asg[0].geometry.instances.arrayOfPointers = false;
	asg[0].geometry.instances.data.deviceAddress = VKBE_GetBufferDeviceAddress(instancesbuf);

	asbri[0].firstVertex = 0;
	asbri[0].primitiveCount = maxPrimitiveCounts[0] = numinstances;
	asbri[0].primitiveOffset = instancesofs;
	asbri[0].transformOffset = 0;

	asci.createFlags = 0;
	asci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	asci.deviceAddress = 0;	//no overriding here.

	asbgi.type = asci.type;
	asbgi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR /* | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR*/;
	asbgi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	asbgi.srcAccelerationStructure = VK_NULL_HANDLE; //ignored here
	asbgi.dstAccelerationStructure = VK_NULL_HANDLE; //filled in later
	asbgi.geometryCount = countof(asg);
	asbgi.pGeometries = asg;
	asbgi.ppGeometries = NULL;	//too much indirection! oh noes!

	VKBE_FlushDynamicBuffers();
	vkGetAccelerationStructureBuildSizesKHR(vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &asbgi, maxPrimitiveCounts, &asbsi);
	VKBE_AllocateStreamingSpace(DB_ACCELERATIONSTRUCT, asci.size = asbsi.accelerationStructureSize, &asci.buffer, &asci.offset);
	VKBE_AllocateStreamingSpace(DB_ACCELERATIONSCRATCH, asbsi.buildScratchSize, &scratchbuf, NULL);
	asbgi.scratchData.deviceAddress = VKBE_GetBufferDeviceAddress(scratchbuf);

	vkCreateAccelerationStructureKHR(vk.device, &asci, vkallocationcb, &asbgi.dstAccelerationStructure);
	DebugSetName(VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, (uint64_t)asbgi.dstAccelerationStructure, "ShadowTLAS");
	vkCmdBuildAccelerationStructuresKHR(vk.rendertarg->cbuf, 1, &asbgi, &asbrip);
	VK_AtFrameEnd(VKBE_DestroyTLAS, &asbgi.dstAccelerationStructure, sizeof(asbgi.dstAccelerationStructure));	//clean up the tlas, each frame gets a new one.
	VK_AtFrameEnd(VKBE_DestroyTLAS, &blas, sizeof(blas));	//clean up the tlas, each frame gets a new one.

	{
		VkMemoryBarrier membarrier	= {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
		membarrier.srcAccessMask	= VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		membarrier.dstAccessMask	= VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
		vkCmdPipelineBarrier(vk.rendertarg->cbuf, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &membarrier, 0, NULL, 0, NULL);
	}
	//FIXME: use a compute cbuf, add a fence to block the rtlight queries until this BVH is done.
	//vkResetEvent
	//vkCmdSetEvent
	//vkCmdPipelineBarrier
	return asbgi.dstAccelerationStructure;
}
#endif

//called at the start of each frame
//resets the working dynamic buffers to this frame's storage, to avoid stepping on frames owned by the gpu
//call this when starting a render pass without VKBE_RT_Begin
void VKBE_ForgetPipeline(void)
{
	shaderstate.rc.activepipeline = VK_NULL_HANDLE;
}
void VKBE_RestartFrame(void)
{
	uint32_t i;
	shaderstate.numwaterviews = 0;
	for (i = 0; i < DB_MAX; i++)
		vk.dynbuf[i] = NULL;

	shaderstate.rc.activepipeline = VK_NULL_HANDLE;
	vk.descpool = vk.frame->descpools;
	if (vk.descpool)
	{
		vkResetDescriptorPool(vk.device, vk.descpool->pool, 0);
		vk.descpool->availsets = vk.descpool->totalsets;
	}

#ifdef VK_KHR_acceleration_structure
	if (vk.khr_ray_query && r_worldentity.model && shaderstate.needtlas)
		shaderstate.tlas = VKBE_GenerateTLAS();
	else
		shaderstate.tlas = VK_NULL_HANDLE;
	shaderstate.needtlas = false;
#endif
}

void VKBE_ShutdownFramePools(struct vkframe *frame)
{
	struct dynbuffer *db;
	struct descpool *dp;
	uint32_t i;

	for (i = 0; i < DB_MAX; i++)
	{
		while(frame->dynbufs[i])
		{
			db = frame->dynbufs[i];
			vkDestroyBuffer(vk.device, db->stagingbuf, vkallocationcb);
			vkFreeMemory(vk.device, db->stagingmemory, vkallocationcb);
			if (db->devicebuf != VK_NULL_HANDLE)
			{
				vkDestroyBuffer(vk.device, db->devicebuf, vkallocationcb);
				vkFreeMemory(vk.device, db->devicememory, vkallocationcb);
			}
			frame->dynbufs[i] = db->next;
			Z_Free(db);
		}
	}

	while(frame->descpools)
	{
		dp = frame->descpools;
		vkDestroyDescriptorPool(vk.device, dp->pool, vkallocationcb);
		frame->descpools = dp->next;
		Z_Free(dp);
	}
}

static void T_Gen_DestroyTexture(texid_t *tex)
{
	if (*tex && (*tex)->vkimage)
		VK_DestroyTexture(*tex);	//(once it's not being used any more)
	*tex = NULL;	//the images themselves are about to go too
}
void VKBE_WaterShutdown(void)
{
	unsigned int i;
	for (i = 0; i < countof(shaderstate.rt_refraction); i++)
	{
		VKBE_RT_Gen(&shaderstate.rt_reflection[i], NULL, 0, 0, false, RT_IMAGEFLAGS);
		VKBE_RT_Gen(&shaderstate.rt_refraction[i], NULL, 0, 0, false, RT_IMAGEFLAGS);
	}
	shaderstate.tex_refraction = NULL;
	VKBE_RT_Gen(&shaderstate.rt_waterprobe, NULL, 0, 0, false, RT_IMAGEFLAGS);
	for (i = 0; i < WATERPROBES; i++)
	{
		T_Gen_DestroyTexture(&shaderstate.tex_waterprobe[i]);
		T_Gen_DestroyTexture(&shaderstate.tex_waterprobedepth[i]);
	}
	T_Gen_DestroyTexture(&shaderstate.tex_currentdepth);
	R_Water_ForgetProbes();
}

void VKBE_Shutdown(void)
{
	if (!shaderstate.inited)
		return;

	//runs after the swapchain's gone, so nothing in flight still uses the fog's images, buffers or the shadow meshes of its private lights.
	VKBE_VolFog_Shutdown();

#ifdef RTLIGHTS
	Sh_Shutdown();
#endif

	Shader_ReleaseGeneric(shaderstate.programfixedemu[0]);
	Shader_ReleaseGeneric(shaderstate.programfixedemu[1]);

	shaderstate.inited = false;
#ifdef RTLIGHTS
	VK_TerminateShadowMap();
#endif
	Z_Free(shaderstate.wbatches);
	shaderstate.wbatches = NULL;

	vkDestroyBuffer(vk.device, shaderstate.staticbuf, vkallocationcb);
	VK_ReleasePoolMemory(&shaderstate.staticbufmem);
}

static texid_t SelectPassTexture(const shaderpass_t *pass)
{
	safeswitch(pass->texgen)
	{
	case T_GEN_DIFFUSE:
		return shaderstate.curtexnums->base;
	case T_GEN_NORMALMAP:
		if (TEXLOADED(shaderstate.curtexnums->bump))
			return shaderstate.curtexnums->bump;
		else
			return missing_texture_normal;
	case T_GEN_SPECULAR:
		if (TEXLOADED(shaderstate.curtexnums->specular))
			return shaderstate.curtexnums->specular;
		else
			return missing_texture_gloss;
	case T_GEN_UPPEROVERLAY:
		return shaderstate.curtexnums->upperoverlay;
	case T_GEN_LOWEROVERLAY:
		return shaderstate.curtexnums->loweroverlay;
	case T_GEN_FULLBRIGHT:
		return shaderstate.curtexnums->fullbright;
	case T_GEN_PALETTED:
		return shaderstate.curtexnums->paletted;
	case T_GEN_REFLECTCUBE:
		if (TEXLOADED(shaderstate.curtexnums->reflectcube))
			return shaderstate.curtexnums->reflectcube;
		else if (shaderstate.curbatch->envmap)
			return shaderstate.curbatch->envmap;
		else
			return r_blackcubeimage;	//FIXME
	case T_GEN_REFLECTMASK:
		return shaderstate.curtexnums->reflectmask;
	case T_GEN_DISPLACEMENT:
		return shaderstate.curtexnums->displacement;
	case T_GEN_OCCLUSION:
		return shaderstate.curtexnums->occlusion;
	case T_GEN_TRANSMISSION:
		return shaderstate.curtexnums->transmission;
	case T_GEN_THICKNESS:
		return shaderstate.curtexnums->thickness;

	case T_GEN_ANIMMAP:
		return pass->anim_frames[(int)(pass->anim_fps * shaderstate.curtime) % pass->anim_numframes];
	case T_GEN_SINGLEMAP:
		return pass->anim_frames[0];
	case T_GEN_DELUXMAP:
		{
			int lmi = shaderstate.curbatch->lightmap[0];
			if (lmi < 0 || !lightmap[lmi]->hasdeluxe)
				return r_nulltex;
			else
			{
				lmi+=1;
				return lightmap[lmi]->lightmap_texture;
			}
		}
	case T_GEN_LIGHTMAP:
		{
			int lmi = shaderstate.curbatch->lightmap[0];
			if (lmi < 0)
				return r_whiteimage;
			else
				return lightmap[lmi]->lightmap_texture;
		}

	case T_GEN_CURRENTRENDER:
		return shaderstate.tex_currentrender;
#ifdef HAVE_MEDIA_DECODER
	case T_GEN_VIDEOMAP:
		if (pass->cin)
			return Media_UpdateForShader(pass->cin);
		return r_nulltex;
#endif

	case T_GEN_LIGHTCUBEMAP:	//light's projected cubemap
		if (shaderstate.curdlight)
			return shaderstate.curdlight->cubetexture;
		else
			return r_blackcubeimage;

	case T_GEN_SHADOWMAP:	//light's depth values.
		return shaderstate.currentshadowmap;

	case T_GEN_REFLECTION:	//reflection image (mirror-as-fbo)
		if (shaderstate.watertrace)
			return shaderstate.tex_currentrender;
		return &shaderstate.rt_reflection[shaderstate.waterview].q_colour;
	case T_GEN_REFRACTION:	//refraction image (portal-as-fbo)
		return shaderstate.tex_refraction;
	case T_GEN_REFRACTIONDEPTH:	//refraction image (portal-as-fbo)
		if (shaderstate.watertrace || r_water.usedepth)
			return r_water.depthokay?shaderstate.tex_currentdepth:r_whiteimage;
		return &shaderstate.rt_refraction[shaderstate.refractview].q_depth;
	case T_GEN_RIPPLEMAP:	//ripplemap image (water surface distortions-as-fbo)
		if (shaderstate.watertrace)
			return shaderstate.tex_watersides;
		return shaderstate.tex_ripplemap;

	case T_GEN_SOURCECOLOUR: //used for render-to-texture targets
		return vk.sourcecolour;
	case T_GEN_SOURCEDEPTH:	//used for render-to-texture targets
		return vk.sourcedepth;

	case T_GEN_SOURCECUBE:	//used for render-to-texture targets
		return r_blackcubeimage;

	case T_GEN_GBUFFER0:
	case T_GEN_GBUFFER1:
	case T_GEN_GBUFFER2:
	case T_GEN_GBUFFER3:
	case T_GEN_GBUFFER4:
	case T_GEN_GBUFFER5:
	case T_GEN_GBUFFER6:
	case T_GEN_GBUFFER7:
	safedefault:
		return r_nulltex;
	}
	return r_nulltex;
}

static qboolean VKBE_RT_DepthFormatHasStencil(VkFormat fmt);
static qboolean VKBE_RT_CopyDepth(VkCommandBuffer cbuf, struct vk_rendertarg *targ, vk_image_t *tex);
static void T_Gen_CurrentRender(qboolean withdepth)
{
	//copies what's been drawn so far into $currentrender.
	//this used to always copy from the swapchain's backbuffer, even when we were rendering into an offscreen target
	//(render scaling, post-processing, script targets...). that read the wrong image in the wrong layout, and on
	//MoltenVK with asynchronous submits it crashed, as the swapchain image's drawable wasn't valid any more.
	struct vk_rendertarg *rt = vk.rendertarg;
	vk_image_t *img;
	VkImage src = rt->colour.image;
	VkImageLayout srclayout;
	VkAccessFlags srcaccess;
	VkPipelineStageFlags srcstage;
	uint32_t w = rt->width?rt->width:vid.fbpwidth, h = rt->height?rt->height:vid.fbpheight;
	int fmt = VK_RenderTargetFormat(rt->rpassflags);
	/*gah... I pitty the gl drivers*/
	if (!shaderstate.tex_currentrender)
		shaderstate.tex_currentrender = Image_CreateTexture("***$currentrender***", NULL, IF_CLAMP);
	if (shaderstate.tex_currentrender->vkimage && (shaderstate.tex_currentrender->vkimage->width != w || shaderstate.tex_currentrender->vkimage->height != h || shaderstate.currentrenderfmt != fmt))
		VK_DestroyTexture(shaderstate.tex_currentrender);	//(once it's not being used any more)
	if (!shaderstate.tex_currentrender->vkimage)
	{
		shaderstate.currentrenderfmt = fmt;
		shaderstate.tex_currentrender->vkimage = Z_Malloc(sizeof(*shaderstate.tex_currentrender->vkimage));
	}
	img = shaderstate.tex_currentrender->vkimage;
	if (img->width != w || img->height != h)
	{
		*img = VK_CreateTexture2DArray(w, h, 1, 1, -fmt, PTI_2D, false, shaderstate.tex_currentrender->ident);

		if (!img->sampler)
			VK_CreateSampler(shaderstate.tex_currentrender->flags, img);
	}
	if (!src)
		return;

	vkCmdEndRenderPass(rt->cbuf);

	//the layout rt->colour is left in by the pass we just ended (see VK_GetRenderPass). the resume pass expects the same.
	if (rt->rpassflags & RP_MULTISAMPLE)
	{	//colour is the resolve target.
		srclayout = (rt->rpassflags & RP_PRESENTABLE)?VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		srcaccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		srcstage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	}
	else if (rt->rpassflags & RP_SAMPLED)
	{
		srclayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		srcaccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		srcstage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	}
	else
	{
		srclayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		srcaccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		srcstage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	}

	//copy the current target to our image
	{
		VkImageCopy region;
		region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.srcSubresource.mipLevel = 0;
		region.srcSubresource.baseArrayLayer = 0;
		region.srcSubresource.layerCount = 1;
		region.srcOffset.x = 0;
		region.srcOffset.y = 0;
		region.srcOffset.z = 0;
		region.dstSubresource = region.srcSubresource;
		region.dstOffset = region.srcOffset;
		region.extent.width = w;
		region.extent.height = h;
		region.extent.depth = 1;

		set_image_layout(rt->cbuf, src, VK_IMAGE_ASPECT_COLOR_BIT,
				srclayout,					srcaccess,					srcstage,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,		VK_ACCESS_TRANSFER_READ_BIT,		VK_PIPELINE_STAGE_TRANSFER_BIT);
		set_image_layout(rt->cbuf, img->image, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_UNDEFINED,			0,					VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,		VK_ACCESS_TRANSFER_WRITE_BIT,		VK_PIPELINE_STAGE_TRANSFER_BIT);
		vkCmdCopyImage(rt->cbuf, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
		set_image_layout(rt->cbuf, img->image, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,		VK_ACCESS_TRANSFER_WRITE_BIT,		VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,	VK_ACCESS_SHADER_READ_BIT,		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
		set_image_layout(rt->cbuf, src, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,		VK_ACCESS_TRANSFER_READ_BIT,		VK_PIPELINE_STAGE_TRANSFER_BIT,
				srclayout,					VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,	VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

		img->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	}

	if (withdepth && !(rt->rpassflags & RP_MULTISAMPLE) && rt->depth.image)
	{
		if (!shaderstate.tex_currentdepth)
			shaderstate.tex_currentdepth = Image_CreateTexture("***$currentdepth***", NULL, IF_CLAMP|IF_NEAREST|IF_NOMIPMAP);
		if (shaderstate.tex_currentdepth->vkimage && (shaderstate.tex_currentdepth->vkimage->width != w || shaderstate.tex_currentdepth->vkimage->height != h))
			VK_DestroyTexture(shaderstate.tex_currentdepth);
		if (!shaderstate.tex_currentdepth->vkimage)
		{
			img = shaderstate.tex_currentdepth->vkimage = Z_Malloc(sizeof(*img));
			*img = VK_CreateTexture2DArray(w, h, 1, 1, PTI_DEPTH24, PTI_2D, true, shaderstate.tex_currentdepth->ident);
			VK_CreateSampler(shaderstate.tex_currentdepth->flags, img);
			shaderstate.tex_currentdepth->status = TEX_LOADED;
		}
		r_water.depthokay = VKBE_RT_CopyDepth(rt->cbuf, rt, shaderstate.tex_currentdepth->vkimage);
	}

	vkCmdBeginRenderPass(rt->cbuf, &rt->restartinfo, VK_SUBPASS_CONTENTS_INLINE);
	//fixme: viewport+scissor?
}

static void R_FetchPlayerColour(unsigned int cv, vec3_t rgb)
{
	int i;

	if (cv >= 16)
	{
		rgb[0] = (((cv&0xff0000)>>16)**((unsigned char*)&d_8to24rgbtable[15]+0)) / (256.0*256);
		rgb[1] = (((cv&0x00ff00)>>8)**((unsigned char*)&d_8to24rgbtable[15]+1)) / (256.0*256);
		rgb[2] = (((cv&0x0000ff)>>0)**((unsigned char*)&d_8to24rgbtable[15]+2)) / (256.0*256);
		return;
	}
	i = cv;
	if (i >= 8)
	{
		i<<=4;
	}
	else
	{
		i<<=4;
		i+=15;
	}
	i*=3;
	rgb[0] = host_basepal[i+0] / 255.0;
	rgb[1] = host_basepal[i+1] / 255.0;
	rgb[2] = host_basepal[i+2] / 255.0;
/*	if (!gammaworks)
	{
		*retred = gammatable[*retred];
		*retgreen = gammatable[*retgreen];
		*retblue = gammatable[*retblue];
	}*/
}

//source is always packed
//dest is packed too
static void colourgen(const shaderpass_t *pass, int cnt, byte_vec4_t *srcb, avec4_t *srcf, vec4_t *dst, const mesh_t *mesh)
{
	switch (pass->rgbgen)
	{
	case RGB_GEN_ENTITY:
		while((cnt)--)
		{
			dst[cnt][0] = shaderstate.curentity->shaderRGBAf[0];
			dst[cnt][1] = shaderstate.curentity->shaderRGBAf[1];
			dst[cnt][2] = shaderstate.curentity->shaderRGBAf[2];
		}
		break;
	case RGB_GEN_ONE_MINUS_ENTITY:
		while((cnt)--)
		{
			dst[cnt][0] = 1-shaderstate.curentity->shaderRGBAf[0];
			dst[cnt][1] = 1-shaderstate.curentity->shaderRGBAf[1];
			dst[cnt][2] = 1-shaderstate.curentity->shaderRGBAf[2];
		}
		break;
	case RGB_GEN_VERTEX_LIGHTING:
#if MAXRLIGHTMAPS > 1
		if (mesh->colors4f_array[1])
		{
			float lm[MAXRLIGHTMAPS];
			lm[0] = d_lightstylevalue[shaderstate.curbatch->vtlightstyle[0]]/256.0f*shaderstate.identitylighting;
			lm[1] = d_lightstylevalue[shaderstate.curbatch->vtlightstyle[1]]/256.0f*shaderstate.identitylighting;
			lm[2] = d_lightstylevalue[shaderstate.curbatch->vtlightstyle[2]]/256.0f*shaderstate.identitylighting;
			lm[3] = d_lightstylevalue[shaderstate.curbatch->vtlightstyle[3]]/256.0f*shaderstate.identitylighting;
			while((cnt)--)
			{
				VectorScale(		mesh->colors4f_array[0][cnt], lm[0], dst[cnt]);
				VectorMA(dst[cnt],	lm[1], mesh->colors4f_array[1][cnt], dst[cnt]);
				VectorMA(dst[cnt],	lm[2], mesh->colors4f_array[2][cnt], dst[cnt]);
				VectorMA(dst[cnt],	lm[3], mesh->colors4f_array[3][cnt], dst[cnt]);
			}
			break;
		}
#endif

		if (shaderstate.identitylighting != 1)
		{
			if (srcf)
			{
				while((cnt)--)
				{
					dst[cnt][0] = srcf[cnt][0]*shaderstate.identitylighting;
					dst[cnt][1] = srcf[cnt][1]*shaderstate.identitylighting;
					dst[cnt][2] = srcf[cnt][2]*shaderstate.identitylighting;
				}
			}
			else if (srcb)
			{
				float t = shaderstate.identitylighting * (1/255.0);
				while((cnt)--)
				{
					dst[cnt][0] = srcb[cnt][0]*t;
					dst[cnt][1] = srcb[cnt][1]*t;
					dst[cnt][2] = srcb[cnt][2]*t;
				}
			}
			else
			{
				while((cnt)--)
				{
					dst[cnt][0] = shaderstate.identitylighting;
					dst[cnt][1] = shaderstate.identitylighting;
					dst[cnt][2] = shaderstate.identitylighting;
				}
			}
			break;
		}
	case RGB_GEN_VERTEX_EXACT:
		if (srcf)
		{
			while((cnt)--)
			{
				dst[cnt][0] = srcf[cnt][0];
				dst[cnt][1] = srcf[cnt][1];
				dst[cnt][2] = srcf[cnt][2];
			}
		}
		else if (srcb)
		{
			float t = 1/255.0;
			while((cnt)--)
			{
				dst[cnt][0] = srcb[cnt][0]*t;
				dst[cnt][1] = srcb[cnt][1]*t;
				dst[cnt][2] = srcb[cnt][2]*t;
			}
		}
		else
		{
			while((cnt)--)
			{
				dst[cnt][0] = 1;
				dst[cnt][1] = 1;
				dst[cnt][2] = 1;
			}
			break;
		}
		break;
	case RGB_GEN_ONE_MINUS_VERTEX:
		if (srcf)
		{
			while((cnt)--)
			{
				dst[cnt][0] = 1-srcf[cnt][0];
				dst[cnt][1] = 1-srcf[cnt][1];
				dst[cnt][2] = 1-srcf[cnt][2];
			}
		}
		break;
	case RGB_GEN_IDENTITY_LIGHTING:
		if (shaderstate.curbatch->vtlightstyle[0] != 255 && d_lightstylevalue[shaderstate.curbatch->vtlightstyle[0]] != 256)
		{
			vec_t val = shaderstate.identitylighting * d_lightstylevalue[shaderstate.curbatch->vtlightstyle[0]]/256.0f;
			while((cnt)--)
			{
				dst[cnt][0] = val;
				dst[cnt][1] = val;
				dst[cnt][2] = val;
			}
		}
		else
		{
			//compensate for overbrights
			while((cnt)--)
			{
				dst[cnt][0] = shaderstate.identitylighting;
				dst[cnt][1] = shaderstate.identitylighting;
				dst[cnt][2] = shaderstate.identitylighting;
			}
		}
		break;
	case RGB_GEN_IDENTITY_OVERBRIGHT:
		while((cnt)--)
		{
			dst[cnt][0] = shaderstate.identitylightmap;
			dst[cnt][1] = shaderstate.identitylightmap;
			dst[cnt][2] = shaderstate.identitylightmap;
		}
		break;
	default:
	case RGB_GEN_IDENTITY:
		while((cnt)--)
		{
			dst[cnt][0] = shaderstate.identitylighting;
			dst[cnt][1] = shaderstate.identitylighting;
			dst[cnt][2] = shaderstate.identitylighting;
		}
		break;
	case RGB_GEN_CONST:
		while((cnt)--)
		{
			dst[cnt][0] = pass->rgbgen_func.args[0];
			dst[cnt][1] = pass->rgbgen_func.args[1];
			dst[cnt][2] = pass->rgbgen_func.args[2];
		}
		break;
	case RGB_GEN_ENTITY_LIGHTING_DIFFUSE:
		R_LightArrays(shaderstate.curentity, mesh->xyz_array, dst, cnt, mesh->normals_array, shaderstate.identitylighting, true);
		break;
	case RGB_GEN_LIGHTING_DIFFUSE:
		R_LightArrays(shaderstate.curentity, mesh->xyz_array, dst, cnt, mesh->normals_array, shaderstate.identitylighting, false);
		break;
	case RGB_GEN_WAVE:
		{
			float *table;
			float c;

			table = FTableForFunc(pass->rgbgen_func.type);
			c = pass->rgbgen_func.args[2] + shaderstate.curtime * pass->rgbgen_func.args[3];
			c = FTABLE_EVALUATE(table, c) * pass->rgbgen_func.args[1] + pass->rgbgen_func.args[0];
			c = bound(0.0f, c, 1.0f);

			while((cnt)--)
			{
				dst[cnt][0] = c;
				dst[cnt][1] = c;
				dst[cnt][2] = c;
			}
		}
		break;

	case RGB_GEN_TOPCOLOR:
		if (cnt)
		{
			vec3_t rgb;
			R_FetchPlayerColour(shaderstate.curentity->topcolour, rgb);
			while((cnt)--)
			{
				dst[cnt][0] = rgb[0];
				dst[cnt][1] = rgb[1];
				dst[cnt][2] = rgb[2];
			}
		}
		break;
	case RGB_GEN_BOTTOMCOLOR:
		if (cnt)
		{
			vec3_t rgb;
			R_FetchPlayerColour(shaderstate.curentity->bottomcolour, rgb);
			while((cnt)--)
			{
				dst[cnt][0] = rgb[0];
				dst[cnt][1] = rgb[1];
				dst[cnt][2] = rgb[2];
			}
		}
		break;
	}
}
static void alphagen(const shaderpass_t *pass, int cnt, byte_vec4_t *srcb, avec4_t *srcf, avec4_t *dst, const mesh_t *mesh)
{
	float *table;
	float t;
	float f;
	vec3_t v1, v2;
	int i;

	switch (pass->alphagen)
	{
	default:
	case ALPHA_GEN_IDENTITY:
		if (shaderstate.flags & BEF_FORCETRANSPARENT)
		{
			while(cnt--)
				dst[cnt][3] = shaderstate.curentity->shaderRGBAf[3];
		}
		else
		{
			while(cnt--)
				dst[cnt][3] = 1;
		}
		break;

	case ALPHA_GEN_CONST:
		t = pass->alphagen_func.args[0];
		while(cnt--)
			dst[cnt][3] = t;
		break;

	case ALPHA_GEN_WAVE:
		table = FTableForFunc(pass->alphagen_func.type);
		f = pass->alphagen_func.args[2] + shaderstate.curtime * pass->alphagen_func.args[3];
		f = FTABLE_EVALUATE(table, f) * pass->alphagen_func.args[1] + pass->alphagen_func.args[0];
		t = bound(0.0f, f, 1.0f);
		while(cnt--)
			dst[cnt][3] = t;
		break;

	case ALPHA_GEN_PORTAL:
		//FIXME: should this be per-vert?
		if (r_refdef.recurse)
			f = 1;
		else
		{
			VectorAdd(mesh->xyz_array[0], shaderstate.curentity->origin, v1);
			VectorSubtract(r_origin, v1, v2);
			f = VectorLength(v2) * (1.0 / shaderstate.curshader->portaldist);
			f = bound(0.0f, f, 1.0f);
		}

		while(cnt--)
			dst[cnt][3] = f;
		break;

	case ALPHA_GEN_VERTEX:
		if (srcf)
		{
			while(cnt--)
			{
				dst[cnt][3] = srcf[cnt][3];
			}
		}
		else if (srcb)
		{
			float t = 1/255.0;
			while(cnt--)
			{
				dst[cnt][3] = srcb[cnt][3]*t;
			}
		}
		else
		{
			while(cnt--)
			{
				dst[cnt][3] = 1;
			}
			break;
		}
		break;

	case ALPHA_GEN_ENTITY:
		f = bound(0, shaderstate.curentity->shaderRGBAf[3], 1);
		while(cnt--)
		{
			dst[cnt][3] = f;
		}
		break;


	case ALPHA_GEN_SPECULAR:
		{
			VectorSubtract(r_origin, shaderstate.curentity->origin, v1);

			if (!Matrix3_Compare((const vec3_t*)shaderstate.curentity->axis, (const vec3_t*)axisDefault))
			{
				Matrix3_Multiply_Vec3(shaderstate.curentity->axis, v1, v2);
			}
			else
			{
				VectorCopy(v1, v2);
			}

			for (i = 0; i < cnt; i++)
			{
				VectorSubtract(v2, mesh->xyz_array[i], v1);
				f = DotProduct(v1, mesh->normals_array[i] ) * Q_rsqrt(DotProduct(v1,v1));
				f = f * f * f * f * f;
				dst[i][3] = bound (0.0f, f, 1.0f);
			}
		}
		break;
	}
}

//true if we used an array (flag to use uniforms for it instead if false)
static void BE_GenerateColourMods(unsigned int vertcount, const shaderpass_t *pass, VkBuffer *buffer, VkDeviceSize *offset)
{
	const mesh_t *m = shaderstate.meshlist[0];
//	if (pass->flags & SHADER_PASS_NOCOLORARRAY)
//		error
	if (					   ((pass->rgbgen == RGB_GEN_VERTEX_LIGHTING) ||
								(pass->rgbgen == RGB_GEN_VERTEX_EXACT) ||
								(pass->rgbgen == RGB_GEN_ONE_MINUS_VERTEX)) &&
								(pass->alphagen == ALPHA_GEN_VERTEX))
	{
		if (shaderstate.batchvbo)
		{	//just use the colour vbo provided
			*buffer = shaderstate.batchvbo->colours[0].vk.buff;
			*offset = shaderstate.batchvbo->colours[0].vk.offs;
		}
		else
		{	//we can't use the vbo due to gaps that we don't want to have to deal with
			//we can at least ensure that the data is written in one go to aid cpu cache.
			vec4_t *fte_restrict map;
			unsigned int mno;
			map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec4_t), buffer, offset);
			if (m->colors4f_array[0])
			{
				for (mno = 0; mno < shaderstate.nummeshes; mno++)
				{
					m = shaderstate.meshlist[mno];
					memcpy(map, m->colors4f_array[0], m->numvertexes * sizeof(vec4_t));
					map += m->numvertexes;
				}
			}
			else if (m->colors4b_array)
			{
				for (mno = 0; mno < shaderstate.nummeshes; mno++)
				{
					uint32_t v;
					m = shaderstate.meshlist[mno];
					for (v = 0; v < m->numvertexes; v++)
						Vector4Scale(m->colors4b_array[v], 1.0/255, map[v]);
					map += m->numvertexes;
				}
			}
			else
			{
				for (mno = 0; mno < vertcount; mno++)
					Vector4Set(map[mno], 1, 1, 1, 1);
			}
		}
	}
	else
	{
		vec4_t *fte_restrict map;
		unsigned int mno;
		map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec4_t), buffer, offset);
		for (mno = 0; mno < shaderstate.nummeshes; mno++)
		{
			m = shaderstate.meshlist[mno];
			colourgen(pass, m->numvertexes, m->colors4b_array, m->colors4f_array[0], map, m);
			alphagen(pass, m->numvertexes, m->colors4b_array, m->colors4f_array[0], map, m);
			map += m->numvertexes;
		}
	}
}

/*********************************************************************************************************/
/*========================================== texture coord generation =====================================*/
static void tcgen_environment(float *st, unsigned int numverts, float *xyz, float *normal)
{
	int			i;
	vec3_t		viewer, reflected;
	float		d;

	vec3_t		rorg;

	RotateLightVector(shaderstate.curentity->axis, shaderstate.curentity->origin, r_origin, rorg);

	for (i = 0 ; i < numverts ; i++, xyz += sizeof(vecV_t)/sizeof(vec_t), normal += 3, st += 2 )
	{
		VectorSubtract (rorg, xyz, viewer);
		VectorNormalizeFast (viewer);

		d = DotProduct (normal, viewer);

		reflected[0] = normal[0]*2*d - viewer[0];
		reflected[1] = normal[1]*2*d - viewer[1];
		reflected[2] = normal[2]*2*d - viewer[2];

		st[0] = 0.5 + reflected[1] * 0.5;
		st[1] = 0.5 - reflected[2] * 0.5;
	}
}

static float *tcgen(const shaderpass_t *pass, int cnt, float *dst, const mesh_t *mesh)
{
	int i;
	vecV_t *src;
	switch (pass->tcgen)
	{
	default:
	case TC_GEN_BASE:
		return (float*)mesh->st_array;
	case TC_GEN_LIGHTMAP:
		return (float*)mesh->lmst_array[0];
	case TC_GEN_NORMAL:
		return (float*)mesh->normals_array;
	case TC_GEN_SVECTOR:
		return (float*)mesh->snormals_array;
	case TC_GEN_TVECTOR:
		return (float*)mesh->tnormals_array;
	case TC_GEN_ENVIRONMENT:
		if (!mesh->normals_array)
			return (float*)mesh->st_array;
		tcgen_environment(dst, cnt, (float*)mesh->xyz_array, (float*)mesh->normals_array);
		return dst;

	case TC_GEN_DOTPRODUCT:
		return dst;//mesh->st_array[0];
	case TC_GEN_VECTOR:
		src = mesh->xyz_array;
		for (i = 0; i < cnt; i++, dst += 2)
		{
			dst[0] = DotProduct(pass->tcgenvec[0], src[i]);
			dst[1] = DotProduct(pass->tcgenvec[1], src[i]);
		}
		return dst;
	}
}

/*src and dst can be the same address when tcmods are chained*/
static void tcmod(const tcmod_t *tcmod, int cnt, const float *src, float *dst, const mesh_t *mesh)
{
	float *table;
	float t1, t2;
	float cost, sint;
	int j;

	switch (tcmod->type)
	{
		case SHADER_TCMOD_ROTATE:
			cost = tcmod->args[0] * shaderstate.curtime;
			sint = R_FastSin(cost);
			cost = R_FastSin(cost + 0.25);

			for (j = 0; j < cnt; j++, dst+=2,src+=2)
			{
				t1 = cost * (src[0] - 0.5f) - sint * (src[1] - 0.5f) + 0.5f;
				t2 = cost * (src[1] - 0.5f) + sint * (src[0] - 0.5f) + 0.5f;
				dst[0] = t1;
				dst[1] = t2;
			}
			break;

		case SHADER_TCMOD_SCALE:
			t1 = tcmod->args[0];
			t2 = tcmod->args[1];

			for (j = 0; j < cnt; j++, dst+=2,src+=2)
			{
				dst[0] = src[0] * t1;
				dst[1] = src[1] * t2;
			}
			break;

		case SHADER_TCMOD_TURB:
			t1 = tcmod->args[2] + shaderstate.curtime * tcmod->args[3];
			t2 = tcmod->args[1];

			for (j = 0; j < cnt; j++, dst+=2,src+=2)
			{
				dst[0] = src[0] + R_FastSin (src[0]*t2+t1) * t2;
				dst[1] = src[1] + R_FastSin (src[1]*t2+t1) * t2;
			}
			break;

		case SHADER_TCMOD_STRETCH:
			table = FTableForFunc(tcmod->args[0]);
			t2 = tcmod->args[3] + shaderstate.curtime * tcmod->args[4];
			t1 = FTABLE_EVALUATE(table, t2) * tcmod->args[2] + tcmod->args[1];
			t1 = t1 ? 1.0f / t1 : 1.0f;
			t2 = 0.5f - 0.5f * t1;
			for (j = 0; j < cnt; j++, dst+=2,src+=2)
			{
				dst[0] = src[0] * t1 + t2;
				dst[1] = src[1] * t1 + t2;
			}
			break;

		case SHADER_TCMOD_SCROLL:
			t1 = tcmod->args[0] * shaderstate.curtime;
			t2 = tcmod->args[1] * shaderstate.curtime;

			for (j = 0; j < cnt; j++, dst += 2, src+=2)
			{
				dst[0] = src[0] + t1;
				dst[1] = src[1] + t2;
			}
			break;

		case SHADER_TCMOD_TRANSFORM:
			for (j = 0; j < cnt; j++, dst+=2, src+=2)
			{
				t1 = src[0];
				t2 = src[1];
				dst[0] = t1 * tcmod->args[0] + t2 * tcmod->args[2] + tcmod->args[4];
				dst[1] = t1 * tcmod->args[1] + t1 * tcmod->args[3] + tcmod->args[5];
			}
			break;

		case SHADER_TCMOD_PAGE:
		default:
			for (j = 0; j < cnt; j++, dst += 2, src+=2)
			{
				dst[0] = src[0];
				dst[1] = src[1];
			}
			break;
	}
}

static void BE_GenerateTCMods(const shaderpass_t *pass, float *dest)
{
	mesh_t *mesh;
	unsigned int mno;
	int i;
	float *src;
	for (mno = 0; mno < shaderstate.nummeshes; mno++)
	{
		mesh = shaderstate.meshlist[mno];
		src = tcgen(pass, mesh->numvertexes, dest, mesh);
		//tcgen might return unmodified info
		if (pass->numtcmods)
		{
			tcmod(&pass->tcmods[0], mesh->numvertexes, src, dest, mesh);
			for (i = 1; i < pass->numtcmods; i++)
			{
				tcmod(&pass->tcmods[i], mesh->numvertexes, dest, dest, mesh);
			}
		}
		else if (src != dest)
		{
			memcpy(dest, src, sizeof(vec2_t)*mesh->numvertexes);
		}
		dest += mesh->numvertexes*2;
	}
}

//end texture coords
/*******************************************************************************************************************/
static void deformgen(const deformv_t *deformv, int cnt, vecV_t *src, vecV_t *dst, const mesh_t *mesh)
{
	float *table;
	int j, k;
	float args[4];
	float deflect;
	switch (deformv->type)
	{
	default:
	case DEFORMV_NONE:
		if (src != dst)
			memcpy(dst, src, sizeof(*src)*cnt);
		break;

	case DEFORMV_WAVE:
		if (!mesh->normals_array)
		{
			if (src != dst)
				memcpy(dst, src, sizeof(*src)*cnt);
			return;
		}
		args[0] = deformv->func.args[0];
		args[1] = deformv->func.args[1];
		args[3] = deformv->func.args[2] + deformv->func.args[3] * shaderstate.curtime;
		table = FTableForFunc(deformv->func.type);

		for ( j = 0; j < cnt; j++ )
		{
			deflect = deformv->args[0] * (src[j][0]+src[j][1]+src[j][2]) + args[3];
			deflect = FTABLE_EVALUATE(table, deflect) * args[1] + args[0];

			// Deflect vertex along its normal by wave amount
			VectorMA(src[j], deflect, mesh->normals_array[j], dst[j]);
		}
		break;

	case DEFORMV_NORMAL:
		//normal does not actually move the verts, but it does change the normals array
		//we don't currently support that.
		if (src != dst)
			memcpy(dst, src, sizeof(*src)*cnt);
/*
		args[0] = deformv->args[1] * shaderstate.curtime;

		for ( j = 0; j < cnt; j++ )
		{
			args[1] = normalsArray[j][2] * args[0];

			deflect = deformv->args[0] * R_FastSin(args[1]);
			normalsArray[j][0] *= deflect;
			deflect = deformv->args[0] * R_FastSin(args[1] + 0.25);
			normalsArray[j][1] *= deflect;
			VectorNormalizeFast(normalsArray[j]);
		}
*/		break;

	case DEFORMV_MOVE:
		table = FTableForFunc(deformv->func.type);
		deflect = deformv->func.args[2] + shaderstate.curtime * deformv->func.args[3];
		deflect = FTABLE_EVALUATE(table, deflect) * deformv->func.args[1] + deformv->func.args[0];

		for ( j = 0; j < cnt; j++ )
			VectorMA(src[j], deflect, deformv->args, dst[j]);
		break;

	case DEFORMV_BULGE:
		args[0] = deformv->args[0]/(2*M_PI);
		args[1] = deformv->args[1];
		args[2] = shaderstate.curtime * deformv->args[2]/(2*M_PI);

		for (j = 0; j < cnt; j++)
		{
			deflect = R_FastSin(mesh->st_array[j][0]*args[0] + args[2])*args[1];
			dst[j][0] = src[j][0]+deflect*mesh->normals_array[j][0];
			dst[j][1] = src[j][1]+deflect*mesh->normals_array[j][1];
			dst[j][2] = src[j][2]+deflect*mesh->normals_array[j][2];
		}
		break;

	case DEFORMV_AUTOSPRITE:
		if (mesh->numindexes < 6)
			break;

		for (j = 0; j < cnt-3; j+=4, src+=4, dst+=4)
		{
			vec3_t mid, d;
			float radius;
			mid[0] = 0.25*(src[0][0] + src[1][0] + src[2][0] + src[3][0]);
			mid[1] = 0.25*(src[0][1] + src[1][1] + src[2][1] + src[3][1]);
			mid[2] = 0.25*(src[0][2] + src[1][2] + src[2][2] + src[3][2]);
			VectorSubtract(src[0], mid, d);
			radius = 2*VectorLength(d);

			for (k = 0; k < 4; k++)
			{
				dst[k][0] = mid[0] + radius*((mesh->st_array[j+k][0]-0.5)*r_refdef.m_view[0+0]-(mesh->st_array[j+k][1]-0.5)*r_refdef.m_view[0+1]);
				dst[k][1] = mid[1] + radius*((mesh->st_array[j+k][0]-0.5)*r_refdef.m_view[4+0]-(mesh->st_array[j+k][1]-0.5)*r_refdef.m_view[4+1]);
				dst[k][2] = mid[2] + radius*((mesh->st_array[j+k][0]-0.5)*r_refdef.m_view[8+0]-(mesh->st_array[j+k][1]-0.5)*r_refdef.m_view[8+1]);
			}
		}
		break;

	case DEFORMV_AUTOSPRITE2:
		if (mesh->numindexes < 6)
			break;

		for (k = 0; k < mesh->numindexes; k += 6)
		{
			int long_axis, short_axis;
			vec3_t axis;
			float len[3];
			mat3_t m0, m1, m2, result;
			float *quad[4];
			vec3_t rot_centre, tv, tv2;

			quad[0] = (float *)(src + mesh->indexes[k+0]);
			quad[1] = (float *)(src + mesh->indexes[k+1]);
			quad[2] = (float *)(src + mesh->indexes[k+2]);

			for (j = 2; j >= 0; j--)
			{
				quad[3] = (float *)(src + mesh->indexes[k+3+j]);
				if (!VectorEquals (quad[3], quad[0]) &&
					!VectorEquals (quad[3], quad[1]) &&
					!VectorEquals (quad[3], quad[2]))
				{
					break;
				}
			}

			// build a matrix were the longest axis of the billboard is the Y-Axis
			VectorSubtract(quad[1], quad[0], m0[0]);
			VectorSubtract(quad[2], quad[0], m0[1]);
			VectorSubtract(quad[2], quad[1], m0[2]);
			len[0] = DotProduct(m0[0], m0[0]);
			len[1] = DotProduct(m0[1], m0[1]);
			len[2] = DotProduct(m0[2], m0[2]);

			if ((len[2] > len[1]) && (len[2] > len[0]))
			{
				if (len[1] > len[0])
				{
					long_axis = 1;
					short_axis = 0;
				}
				else
				{
					long_axis = 0;
					short_axis = 1;
				}
			}
			else if ((len[1] > len[2]) && (len[1] > len[0]))
			{
				if (len[2] > len[0])
				{
					long_axis = 2;
					short_axis = 0;
				}
				else
				{
					long_axis = 0;
					short_axis = 2;
				}
			}
			else //if ( (len[0] > len[1]) && (len[0] > len[2]) )
			{
				if (len[2] > len[1])
				{
					long_axis = 2;
					short_axis = 1;
				}
				else
				{
					long_axis = 1;
					short_axis = 2;
				}
			}

			if (DotProduct(m0[long_axis], m0[short_axis]))
			{
				VectorNormalize2(m0[long_axis], axis);
				VectorCopy(axis, m0[1]);

				if (axis[0] || axis[1])
				{
					VectorVectors(m0[1], m0[2], m0[0]);
				}
				else
				{
					VectorVectors(m0[1], m0[0], m0[2]);
				}
			}
			else
			{
				VectorNormalize2(m0[long_axis], axis);
				VectorNormalize2(m0[short_axis], m0[0]);
				VectorCopy(axis, m0[1]);
				CrossProduct(m0[0], m0[1], m0[2]);
			}

			for (j = 0; j < 3; j++)
				rot_centre[j] = (quad[0][j] + quad[1][j] + quad[2][j] + quad[3][j]) * 0.25;

			if (shaderstate.curentity)
			{
				VectorAdd(shaderstate.curentity->origin, rot_centre, tv);
			}
			else
			{
				VectorCopy(rot_centre, tv);
			}
			VectorSubtract(r_origin, tv, tv);

			// filter any longest-axis-parts off the camera-direction
			deflect = -DotProduct(tv, axis);

			VectorMA(tv, deflect, axis, m1[2]);
			VectorNormalizeFast(m1[2]);
			VectorCopy(axis, m1[1]);
			CrossProduct(m1[1], m1[2], m1[0]);

			Matrix3_Transpose(m1, m2);
			Matrix3_Multiply(m2, m0, result);

			for (j = 0; j < 4; j++)
			{
				int v = ((vecV_t*)quad[j]-src);
				VectorSubtract(quad[j], rot_centre, tv);
				Matrix3_Multiply_Vec3((void *)result, tv, tv2);
				VectorAdd(rot_centre, tv2, dst[v]);
			}
		}
		break;

//	case DEFORMV_PROJECTION_SHADOW:
//		break;
	}
}

static struct pipeline_s *BE_AddPipeline(program_t *p, unsigned int shaderflags, unsigned int blendflags, unsigned int permu)
{
	struct pipeline_s *pipe = Z_Malloc(sizeof(*pipe));
	if (!p->pipelines)
		p->pipelines = pipe;
	else
	{	//insert at end. if it took us a while to realise that we needed it, chances are its not that common.
		//so don't cause the other pipelines to waste cycles for it.
		struct pipeline_s *prev;
		for (prev = p->pipelines; ; prev = prev->next)
			if (!prev->next)
				break;
		prev->next = pipe;
	}

	pipe->flags = shaderflags;
	pipe->blendbits = blendflags;
	pipe->permu = permu;
	return pipe;
}
//the render pass has to be compatible with the ones that it'll be used with.
static VkRenderPass BE_PipelineRenderPass(unsigned int permu)
{
	int i = (permu&PERMUTATION_BEM_DEPTHONLY)?RP_DEPTHONLY:RP_FULLCLEAR;
	if (permu&PERMUTATION_BEM_MULTISAMPLE)
		i |= RP_MULTISAMPLE;
	if (permu&PERMUTATION_BEM_FP16)
		i |= RP_FP16;
	if (permu&PERMUTATION_BEM_VR)
		i |= RP_VR;
	if (permu&PERMUTATION_BEM_OUTPUT)
		i |= RP_OUTPUT;
	if (permu&PERMUTATION_BEM_8BIT)
		i |= RP_8BIT;
	if (!(permu&(PERMUTATION_BEM_DEPTHONLY|PERMUTATION_BEM_MULTISAMPLE)))
		i |= ((permu&PERMUTATION_BEM_MRT_MASK)>>PERMUTATION_BEM_MRT_SHIFT)<<RP_MRT_SHIFT;
	return VK_GetRenderPass(i);
}
//r_precompile calls this from its own threads, so it mustn't change anything but the pipe.
static VkResult BE_BuildPipeline(program_t *p, struct pipeline_s *pipe, VkRenderPass renderpass)
{
	unsigned int shaderflags = pipe->flags, blendflags = pipe->blendbits, permu = pipe->permu;
	VkDynamicState dynamicStateEnables[2]={0};
	VkPipelineDynamicStateCreateInfo dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
	VkVertexInputBindingDescription vbinds[VK_BUFF_MAX] = {{0}};
	VkVertexInputAttributeDescription vattrs[VK_BUFF_MAX] = {{0}};
	VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
	VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
	VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
	VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
	VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
	VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
	VkPipelineColorBlendAttachmentState att_state[R_MAX_RENDERTARGETS];
	unsigned int nummrt = (permu&PERMUTATION_BEM_MRT_MASK)>>PERMUTATION_BEM_MRT_SHIFT;
	VkGraphicsPipelineCreateInfo pipeCreateInfo = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
	VkPipelineShaderStageCreateInfo shaderStages[2] = {{0}};
	VkPipelineRasterizationStateRasterizationOrderAMD ro = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_RASTERIZATION_ORDER_AMD};	//long enough names for you?
#ifdef VK_KHR_fragment_shading_rate
	VkPipelineFragmentShadingRateStateCreateInfoKHR shadingrate = {VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR};
#endif
	struct specdata_s
	{
		int alphamode;
		int glowmode;
		int permu[16];
		union
		{
			float f;
			int i;
		} cvars[64];
	} specdata;
	VkSpecializationMapEntry specentries[256] = {{0}};
	VkSpecializationInfo specInfo = {0}, *bugsbeware;
	VkResult err;
	uint32_t i, s;
	unsigned char *cvardata;

	if (permu&PERMUTATION_BEM_GLOWONLY)
		blendflags = (blendflags & ~(SBITS_BLEND_BITS|SBITS_MISC_DEPTHWRITE)) | SBITS_SRCBLEND_ONE | SBITS_DSTBLEND_ONE;
	if (permu&PERMUTATION_BEM_WIREFRAME)
	{
		blendflags |= SBITS_MISC_NODEPTHTEST;
		blendflags &= ~SBITS_MISC_DEPTHWRITE;

		blendflags &= ~(SHADER_CULL_FRONT|SHADER_CULL_BACK);
	}

	dyn.flags = 0;
	dyn.dynamicStateCount = 0;
	dyn.pDynamicStates = dynamicStateEnables;

	//it wasn't supposed to be like this!
	//this stuff gets messy with tcmods and rgbgen/alphagen stuff
	vbinds[VK_BUFF_POS].binding = VK_BUFF_POS;
	vbinds[VK_BUFF_POS].stride = sizeof(vecV_t);
	vbinds[VK_BUFF_POS].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	vattrs[VK_BUFF_POS].binding = vbinds[VK_BUFF_POS].binding;
	vattrs[VK_BUFF_POS].location = VK_BUFF_POS;
	vattrs[VK_BUFF_POS].format = VK_FORMAT_R32G32B32_SFLOAT;
	vattrs[VK_BUFF_POS].offset = 0;
	vbinds[VK_BUFF_TC].binding = VK_BUFF_TC;
	vbinds[VK_BUFF_TC].stride = sizeof(vec2_t);
	vbinds[VK_BUFF_TC].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	vattrs[VK_BUFF_TC].binding = vbinds[VK_BUFF_TC].binding;
	vattrs[VK_BUFF_TC].location = VK_BUFF_TC;
	vattrs[VK_BUFF_TC].format = VK_FORMAT_R32G32_SFLOAT;
	vattrs[VK_BUFF_TC].offset = 0;
	vbinds[VK_BUFF_COL].binding = VK_BUFF_COL;
	vbinds[VK_BUFF_COL].stride = sizeof(vec4_t);
	vbinds[VK_BUFF_COL].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	vattrs[VK_BUFF_COL].binding = vbinds[VK_BUFF_COL].binding;
	vattrs[VK_BUFF_COL].location = VK_BUFF_COL;
	vattrs[VK_BUFF_COL].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	vattrs[VK_BUFF_COL].offset = 0;
	vbinds[VK_BUFF_LMTC].binding = VK_BUFF_LMTC;
	vbinds[VK_BUFF_LMTC].stride = sizeof(vec2_t);
	vbinds[VK_BUFF_LMTC].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	vattrs[VK_BUFF_LMTC].binding = vbinds[VK_BUFF_LMTC].binding;
	vattrs[VK_BUFF_LMTC].location = VK_BUFF_LMTC;
	vattrs[VK_BUFF_LMTC].format = VK_FORMAT_R32G32_SFLOAT;
	vattrs[VK_BUFF_LMTC].offset = 0;

	//fixme: in all seriousness, why is this not a single buffer?
	vbinds[VK_BUFF_NORM].binding = VK_BUFF_NORM;
	vbinds[VK_BUFF_NORM].stride = sizeof(vec3_t);
	vbinds[VK_BUFF_NORM].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	vattrs[VK_BUFF_NORM].binding = vbinds[VK_BUFF_NORM].binding;
	vattrs[VK_BUFF_NORM].location = VK_BUFF_NORM;
	vattrs[VK_BUFF_NORM].format = VK_FORMAT_R32G32B32_SFLOAT;
	vattrs[VK_BUFF_NORM].offset = 0;
	vbinds[VK_BUFF_SDIR].binding = VK_BUFF_SDIR;
	vbinds[VK_BUFF_SDIR].stride = sizeof(vec3_t);
	vbinds[VK_BUFF_SDIR].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	vattrs[VK_BUFF_SDIR].binding = vbinds[VK_BUFF_SDIR].binding;
	vattrs[VK_BUFF_SDIR].location = VK_BUFF_SDIR;
	vattrs[VK_BUFF_SDIR].format = VK_FORMAT_R32G32B32_SFLOAT;
	vattrs[VK_BUFF_SDIR].offset = 0;
	vbinds[VK_BUFF_TDIR].binding = VK_BUFF_TDIR;
	vbinds[VK_BUFF_TDIR].stride = sizeof(vec3_t);
	vbinds[VK_BUFF_TDIR].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	vattrs[VK_BUFF_TDIR].binding = vbinds[VK_BUFF_TDIR].binding;
	vattrs[VK_BUFF_TDIR].location = VK_BUFF_TDIR;
	vattrs[VK_BUFF_TDIR].format = VK_FORMAT_R32G32B32_SFLOAT;
	vattrs[VK_BUFF_TDIR].offset = 0;

	vi.vertexBindingDescriptionCount = countof(vbinds);
	vi.pVertexBindingDescriptions = vbinds;
	vi.vertexAttributeDescriptionCount = countof(vattrs);
	vi.pVertexAttributeDescriptions = vattrs;

	ia.topology = (blendflags&SBITS_LINES)?VK_PRIMITIVE_TOPOLOGY_LINE_LIST:VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	vp.viewportCount = 1;
	dynamicStateEnables[dyn.dynamicStateCount++] =	VK_DYNAMIC_STATE_VIEWPORT;
	vp.scissorCount = 1;
	dynamicStateEnables[dyn.dynamicStateCount++] =	VK_DYNAMIC_STATE_SCISSOR;
	//FIXME: fillModeNonSolid might mean mode_line is not supported.
	rs.polygonMode = (permu&PERMUTATION_BEM_WIREFRAME)?VK_POLYGON_MODE_LINE:VK_POLYGON_MODE_FILL;
	rs.lineWidth = 1;
	rs.cullMode = ((shaderflags&SHADER_CULL_FRONT)?VK_CULL_MODE_FRONT_BIT:0) | ((shaderflags&SHADER_CULL_BACK)?VK_CULL_MODE_BACK_BIT:0);
	rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	rs.depthClampEnable = VK_FALSE;
	rs.rasterizerDiscardEnable = VK_FALSE;
	if (shaderflags & SHADER_POLYGONOFFSET)
	{
		rs.depthBiasEnable = VK_TRUE;
		rs.depthBiasConstantFactor = -25;//shader->polyoffset.unit;
		rs.depthBiasClamp = 0;
		rs.depthBiasSlopeFactor = -0.05;//shader->polyoffset.factor;
	}
	else
		rs.depthBiasEnable = VK_FALSE;

	if (vk.amd_rasterization_order)
	{
		unsigned int b = blendflags & SBITS_BLEND_BITS;
		//we potentially allow a little z-fighting if they're equal. a single batch shouldn't really have such primitives.
		//must be no blending, or additive blending.
		switch(blendflags & SBITS_DEPTHFUNC_BITS)
		{
		case SBITS_DEPTHFUNC_EQUAL:
			break;
		default:
			if ((blendflags&(SBITS_MISC_NODEPTHTEST|SBITS_MISC_DEPTHWRITE)) == SBITS_MISC_DEPTHWRITE &&
				(!b || b == (SBITS_SRCBLEND_ONE|SBITS_DSTBLEND_ZERO) || b == SBITS_DSTBLEND_ONE))
			{
				rs.pNext = &ro;
				ro.rasterizationOrder = VK_RASTERIZATION_ORDER_RELAXED_AMD;
			}
		}
	}

	ms.pSampleMask = NULL;
	if (permu & PERMUTATION_BEM_MULTISAMPLE)
		ms.rasterizationSamples = vk.multisamplebits;
	else
		ms.rasterizationSamples = 1;
//	ms.sampleShadingEnable = VK_TRUE;	//call the fragment shader multiple times, instead of just once per final pixel
//	ms.minSampleShading = 0.25;
	ds.depthTestEnable = (blendflags&SBITS_MISC_NODEPTHTEST)?VK_FALSE:VK_TRUE;
	ds.depthWriteEnable = (blendflags&SBITS_MISC_DEPTHWRITE)?VK_TRUE:VK_FALSE;
	switch(blendflags & SBITS_DEPTHFUNC_BITS)
	{
	default:
	case SBITS_DEPTHFUNC_CLOSEREQUAL:	ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;	break;
	case SBITS_DEPTHFUNC_EQUAL:			ds.depthCompareOp = VK_COMPARE_OP_EQUAL;			break;
	case SBITS_DEPTHFUNC_CLOSER:		ds.depthCompareOp = VK_COMPARE_OP_LESS;				break;
	case SBITS_DEPTHFUNC_FURTHER:		ds.depthCompareOp = VK_COMPARE_OP_GREATER;			break;
	}
	ds.depthBoundsTestEnable = VK_FALSE;
	ds.back.failOp = VK_STENCIL_OP_KEEP;
	ds.back.passOp = VK_STENCIL_OP_KEEP;
	ds.back.compareOp = VK_COMPARE_OP_NEVER;//VK_COMPARE_OP_ALWAYS;
	ds.stencilTestEnable = VK_FALSE;
	ds.front = ds.back;
	memset(att_state, 0, sizeof(att_state));
	att_state[0].colorWriteMask =
		((blendflags&SBITS_MASK_RED)?0:VK_COLOR_COMPONENT_R_BIT) |
		((blendflags&SBITS_MASK_GREEN)?0:VK_COLOR_COMPONENT_G_BIT) |
		((blendflags&SBITS_MASK_BLUE)?0:VK_COLOR_COMPONENT_B_BIT) |
		((blendflags&SBITS_MASK_ALPHA)?0:VK_COLOR_COMPONENT_A_BIT);

	if ((blendflags & SBITS_BLEND_BITS) && (blendflags & SBITS_BLEND_BITS)!=(SBITS_SRCBLEND_ONE|SBITS_DSTBLEND_ZERO))
	{
		switch(blendflags & SBITS_SRCBLEND_BITS)
		{
		case SBITS_SRCBLEND_ZERO:					att_state[0].srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;				att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;				break;
		case SBITS_SRCBLEND_ONE:					att_state[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;					att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;					break;
		case SBITS_SRCBLEND_DST_COLOR:				att_state[0].srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;			att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;			break;
		case SBITS_SRCBLEND_ONE_MINUS_DST_COLOR:	att_state[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;	att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;	break;
		case SBITS_SRCBLEND_SRC_ALPHA:				att_state[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;			att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;			break;
		case SBITS_SRCBLEND_ONE_MINUS_SRC_ALPHA:	att_state[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;	att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;	break;
		case SBITS_SRCBLEND_DST_ALPHA:				att_state[0].srcColorBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;			att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;			break;
		case SBITS_SRCBLEND_ONE_MINUS_DST_ALPHA:	att_state[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;	att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;	break;
		case SBITS_SRCBLEND_ALPHA_SATURATE:			att_state[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;	att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;	break;
		default:	Sys_Error("Bad shader blend src\n"); return VK_ERROR_INITIALIZATION_FAILED;
		}
		switch(blendflags & SBITS_DSTBLEND_BITS)
		{
		case SBITS_DSTBLEND_ZERO:					att_state[0].dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;				att_state[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;				break;
		case SBITS_DSTBLEND_ONE:					att_state[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE;					att_state[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;					break;
		case SBITS_DSTBLEND_SRC_ALPHA:				att_state[0].dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;			att_state[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;			break;
		case SBITS_DSTBLEND_ONE_MINUS_SRC_ALPHA:	att_state[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;	att_state[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;	break;
		case SBITS_DSTBLEND_DST_ALPHA:				att_state[0].dstColorBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;			att_state[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;			break;
		case SBITS_DSTBLEND_ONE_MINUS_DST_ALPHA:	att_state[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;	att_state[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;	break;
		case SBITS_DSTBLEND_SRC_COLOR:				att_state[0].dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;			att_state[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;			break;
		case SBITS_DSTBLEND_ONE_MINUS_SRC_COLOR:	att_state[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;	att_state[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;	break;
		default:	Sys_Error("Bad shader blend dst\n"); return VK_ERROR_INITIALIZATION_FAILED;
		}
		att_state[0].colorBlendOp = VK_BLEND_OP_ADD;
		att_state[0].alphaBlendOp = VK_BLEND_OP_ADD;
		att_state[0].blendEnable = VK_TRUE;

		if (permu&PERMUTATION_BEM_GLOWONLY)
		{
			if (!(permu&PERMUTATION_BEM_GLOWMASK))
				att_state[0].colorWriteMask &= ~VK_COLOR_COMPONENT_A_BIT;	//nothing wants to know.
		}
		else if (permu&PERMUTATION_BEM_GLOWMASK)
		{	//(alpha-1) is how much light was added to whatever's already there, so only things that cover it up should change that.
			if ((blendflags & SBITS_DSTBLEND_BITS) == SBITS_DSTBLEND_ONE_MINUS_SRC_ALPHA)
			{
				att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
				att_state[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			}
			else
			{
				att_state[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
				att_state[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
			}
		}
	}
	else
	{
		att_state[0].blendEnable = VK_FALSE;
	}
	if (permu&PERMUTATION_BEM_DEPTHONLY)
		cb.attachmentCount = 0;
	else
	{
		cb.attachmentCount = 1;
		if (nummrt && !(permu&PERMUTATION_BEM_MULTISAMPLE))
		{	//extra colour targets. same blend state, but leave alone any the shader doesn't write (their contents would be undefined otherwise).
			for (i = 1; i <= nummrt; i++)
			{
				att_state[i] = att_state[0];
				if (vk.independentblend && !(p->fragoutputs & (1u<<i)))
					att_state[i].colorWriteMask = 0;
			}
			cb.attachmentCount = 1+nummrt;
		}
	}
	cb.pAttachments = att_state;


	s = 0;
	specentries[s].constantID = 0;
	specentries[s].offset = offsetof(struct specdata_s, alphamode);
	specentries[s].size = sizeof(specdata.alphamode);
	s++;
	if (blendflags & SBITS_ATEST_GE128)
		specdata.alphamode = 3;
	else if (blendflags & SBITS_ATEST_GT0)
		specdata.alphamode = 2;
	else if (blendflags & SBITS_ATEST_LT128)
		specdata.alphamode = 1;
	else //if (blendflags & SBITS_ATEST_NONE)
		specdata.alphamode = 0;

	specentries[s].constantID = 1;
	specentries[s].offset = offsetof(struct specdata_s, glowmode);
	specentries[s].size = sizeof(specdata.glowmode);
	s++;
	//these match sys/glow.h
	if (permu & PERMUTATION_BEM_GLOWONLY)
		specdata.glowmode = 3;
	else if (permu & PERMUTATION_BEM_GLOWNONE)
		specdata.glowmode = 2;
	else if ((permu & PERMUTATION_BEM_GLOWMASK) && !att_state[0].blendEnable)
		specdata.glowmode = 1;
	else
		specdata.glowmode = 0;

	for (i = 0; i < countof(specdata.permu); i++)
	{
		specentries[s].constantID = 16+i;
		specentries[s].offset = offsetof(struct specdata_s, permu[i]);
		specentries[s].size = sizeof(specdata.permu[i]);
		s++;
		specdata.permu[i] = !!(permu & (1u<<i));
	}

	//cvars
	for (cvardata = p->cvardata, i = 0; cvardata < p->cvardata + p->cvardatasize; )
	{
		unsigned short id = (cvardata[0]<<8)|cvardata[1];
		unsigned char type = cvardata[2], size = cvardata[3]-'0';
		char *name;
		cvar_t *var;
		unsigned int u;

		cvardata += 4;
		name = cvardata;
		cvardata += strlen(name)+1;

		if (i + size > countof(specdata.cvars))
			break;	//error

		if (type >= 'A' && type <= 'Z')
		{	//args will be handled by the blob loader.
			for (u = 0; u < size && u < 4; u++)
			{
				specentries[s].constantID = id;
				specentries[s].offset = offsetof(struct specdata_s, cvars[i]);
				specentries[s].size = sizeof(specdata.cvars[i]);

				specdata.cvars[i].i = (cvardata[u*4+0]<<24)|(cvardata[u*4+1]<<16)|(cvardata[u*4+2]<<8)|(cvardata[u*4+3]<<0);
				s++;
				i++;
				id++;
			}
		}
		else
		{
			var = Cvar_FindVar(name);
			if (var)
			{
				for (u = 0; u < size && u < 4; u++)
				{
					specentries[s].constantID = id;
					specentries[s].offset = offsetof(struct specdata_s, cvars[i]);
					specentries[s].size = sizeof(specdata.cvars[i]);

					if (type == 'i')
						specdata.cvars[i].i = var->ival;
					else
						specdata.cvars[i].f = var->vec4[u];
					s++;
					i++;
					id++;
				}
			}
		}
		cvardata += 4*size;
	}

	specInfo.mapEntryCount = s;
	specInfo.pMapEntries = specentries;
	specInfo.dataSize = sizeof(specdata);
	specInfo.pData = &specdata;

#if 0//def _DEBUG
	//vk_layer_lunarg_drawstate fucks up and pokes invalid bits of stack.
	bugsbeware = Z_Malloc(sizeof(*bugsbeware) + sizeof(*specentries)*s + sizeof(specdata));
	*bugsbeware = specInfo;
	bugsbeware->pData = bugsbeware+1;
	bugsbeware->pMapEntries = (VkSpecializationMapEntry*)((char*)bugsbeware->pData + specInfo.dataSize);
	memcpy((void*)bugsbeware->pData, specInfo.pData, specInfo.dataSize);
	memcpy((void*)bugsbeware->pMapEntries, specInfo.pMapEntries, sizeof(*specInfo.pMapEntries)*specInfo.mapEntryCount);
#else
	bugsbeware = &specInfo;
#endif
	//fixme: add more specialisations for custom cvars (yes, this'll flush+reload pipelines if they're changed)
	//fixme: add specialisations for permutations I guess
	//fixme: add geometry+tesselation support. because we can.

	shaderStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	shaderStages[0].module = p->vert;
	shaderStages[0].pName = "main";
	shaderStages[0].pSpecializationInfo = bugsbeware;
	shaderStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	shaderStages[1].module = p->frag;
	shaderStages[1].pName = "main";
	shaderStages[1].pSpecializationInfo = bugsbeware;

	pipeCreateInfo.flags				= 0;
	pipeCreateInfo.stageCount			= countof(shaderStages);
	pipeCreateInfo.pStages				= shaderStages;
	pipeCreateInfo.pVertexInputState	= &vi;
	pipeCreateInfo.pInputAssemblyState	= &ia;
	pipeCreateInfo.pTessellationState	= NULL;	//null is okay!
	pipeCreateInfo.pViewportState		= &vp;
	pipeCreateInfo.pRasterizationState	= &rs;
	pipeCreateInfo.pMultisampleState	= &ms;
	pipeCreateInfo.pDepthStencilState	= &ds;
	pipeCreateInfo.pColorBlendState		= &cb;
	pipeCreateInfo.pDynamicState		= &dyn;
	pipeCreateInfo.layout				= p->layout;
	pipeCreateInfo.renderPass			= renderpass;
	pipeCreateInfo.subpass				= 0;
	pipeCreateInfo.basePipelineHandle	= VK_NULL_HANDLE;
	pipeCreateInfo.basePipelineIndex	= -1;	//used to create derivatives for pipelines created in the same call.

//	pipeCreateInfo.flags = VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT;

#ifdef VK_KHR_fragment_shading_rate
	if (vk.khr_fragment_shading_rate)
	{
		//three ways to specify rates... we need to set which one wins here. we only do pipeline rates.
		shadingrate.combinerOps[0] = VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR;//pipeline vs primitive
		shadingrate.combinerOps[1] = VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR;//previous vs attachment
		if (blendflags & SBITS_MISC_FULLRATE)
		{
			shadingrate.fragmentSize.width = 1;
			shadingrate.fragmentSize.height = 1;
		}
		else
		{	//actually this is more quater-rate. oh well.
			shadingrate.fragmentSize.width = 2;
			shadingrate.fragmentSize.height = 2;
		}

		shadingrate.pNext = pipeCreateInfo.pNext;
		pipeCreateInfo.pNext = &shadingrate;
	}
#endif

	err = vkCreateGraphicsPipelines(vk.device, vk.pipelinecache, 1, &pipeCreateInfo, vkallocationcb, &pipe->pipeline);
	if (err)
		pipe->pipeline = VK_NULL_HANDLE;
	else
		DebugSetName(VK_OBJECT_TYPE_PIPELINE, (uint64_t)pipe->pipeline, p->name);
	return err;
}

//r_precompile: building a pipeline can take long enough to be felt, so build the ones we expect to need while the map's loading.
//that's a built-in list, plus whatever else turned out to be needed last time (saved in shaders.lst).
#define PRECOMPILE_VERSION 1	//change it whenever the meaning of any of the numbers does.
#define PRECOMPILE_MAX 1024
#define PRECOMPILE_THREADS 7
static const struct
{
	const char *name;
	unsigned int flags, blendbits, permu;
} precompile_builtin[] =
{
#include "vk_precompile.h"
	{NULL}
};
static struct
{
	struct
	{
		char *name;
		unsigned int flags, blendbits, permu;
	} known[PRECOMPILE_MAX];	//the built-in ones aren't in here
	size_t numknown;
	qboolean loaded;
	qboolean changed;
} precompile;
static qboolean VK_Precompile_IsKnown(const char *name, unsigned int flags, unsigned int blendbits, unsigned int permu)
{
	size_t i;
	for (i = 0; precompile_builtin[i].name; i++)
		if (precompile_builtin[i].permu == permu && precompile_builtin[i].blendbits == blendbits && precompile_builtin[i].flags == flags && !strcmp(precompile_builtin[i].name, name))
			return true;
	for (i = 0; i < precompile.numknown; i++)
		if (precompile.known[i].permu == permu && precompile.known[i].blendbits == blendbits && precompile.known[i].flags == flags && !strcmp(precompile.known[i].name, name))
			return true;
	return false;
}
static void VK_Precompile_Add(const char *name, unsigned int flags, unsigned int blendbits, unsigned int permu)
{
	if (precompile.numknown == PRECOMPILE_MAX || VK_Precompile_IsKnown(name, flags, blendbits, permu))
		return;
	precompile.known[precompile.numknown].name = Z_StrDup(name);
	precompile.known[precompile.numknown].flags = flags;
	precompile.known[precompile.numknown].blendbits = blendbits;
	precompile.known[precompile.numknown].permu = permu;
	precompile.numknown++;
	precompile.changed = true;
}
static void VK_Precompile_Load(void)
{
	char *file, *s, name[1024];
	unsigned int v[3], i;
	if (precompile.loaded)
		return;
	precompile.loaded = true;
	file = FS_MallocFile("shaders.lst", FS_ROOT, NULL);
	if (!file)
		return;
	s = COM_Parse(file);
	if (!strcmp(com_token, "shaders"))
	{
		s = COM_Parse(s);
		if (atoi(com_token) == PRECOMPILE_VERSION)
		{
			while ((s = COM_ParseOut(s, name, sizeof(name))))
			{
				for (i = 0; i < countof(v) && s; i++)
				{
					s = COM_Parse(s);
					v[i] = strtoul(com_token, NULL, 16);
				}
				if (!s || !*name)
					break;
				VK_Precompile_Add(name, v[0], v[1], v[2]);
			}
		}
	}
	FS_FreeFile(file);
	precompile.changed = false;
}
void VKBE_Precompile_Save(void)
{
	char *out, *o;
	size_t size = 64, i;
	if (!precompile.changed)
		return;
	precompile.changed = false;
	for (i = 0; i < precompile.numknown; i++)
		size += strlen(precompile.known[i].name) + 40;
	o = out = BZ_Malloc(size);
	Q_snprintfz(o, size, "shaders %i\n", PRECOMPILE_VERSION);
	o += strlen(o);
	for (i = 0; i < precompile.numknown; i++)
	{
		Q_snprintfz(o, size-(o-out), "\"%s\" %x %x %x\n", precompile.known[i].name, precompile.known[i].flags, precompile.known[i].blendbits, precompile.known[i].permu);
		o += strlen(o);
	}
	FS_WriteFile("shaders.lst", out, o-out, FS_ROOT);
	BZ_Free(out);
}

struct precompilejobs_s
{
	struct precompilejob_s
	{
		program_t *prog;
		struct pipeline_s *pipe;
		VkRenderPass renderpass;
	} *job;
	size_t numjobs, maxjobs, next;
	void *mutex;
};
static int VK_Precompile_Thread(void *ctx)
{
	struct precompilejobs_s *jobs = ctx;
	size_t i;
	for (;;)
	{
		Sys_LockMutex(jobs->mutex);
		i = jobs->next++;
		Sys_UnlockMutex(jobs->mutex);
		if (i >= jobs->numjobs)
			return 0;
		BE_BuildPipeline(jobs->job[i].prog, jobs->job[i].pipe, jobs->job[i].renderpass);
	}
}
static void VK_Precompile_Queue(struct precompilejobs_s *jobs, const char *name, unsigned int flags, unsigned int blendbits, unsigned int permu)
{
	program_t *p;
	struct pipeline_s *pipe;
	char progname[1024];
	if (permu & PERMUTATION_BEM_VR)
		return;
	if ((permu & (PERMUTATION_BEM_OUTPUT|PERMUTATION_BEM_8BIT)) && !vk.hdr.mode)
		return;
	if ((permu & PERMUTATION_BEM_MULTISAMPLE) && vk.multisamplebits == VK_SAMPLE_COUNT_1_BIT)
		return;
	if (!(vid.flags & VID_SRGBAWARE) && strstr(name, "#LINEAR=1"))
		return;
	Q_strncpyz(progname, name, sizeof(progname));
	p = Shader_FindGeneric(progname, qrenderer);
	if (!p)
		return;	//from some other mod, probably.
	p->refs--;	//(they're kept until the renderer restarts anyway)
	if (!p->vert || !p->frag)
		return;
	for (pipe = p->pipelines; pipe; pipe = pipe->next)
		if (pipe->flags == flags && pipe->blendbits == blendbits && pipe->permu == permu)
			return;	//already have it.
	if (jobs->numjobs == jobs->maxjobs)
		return;
	jobs->job[jobs->numjobs].prog = p;
	jobs->job[jobs->numjobs].pipe = BE_AddPipeline(p, flags, blendbits, permu);
	jobs->job[jobs->numjobs].renderpass = BE_PipelineRenderPass(permu);
	jobs->numjobs++;
}
//called when a map's loading.
static void VKBE_Precompile(void)
{
	struct precompilejobs_s jobs = {NULL};
	void *threads[PRECOMPILE_THREADS];
	double start = Sys_DoubleTime();
	size_t i;
	if (!r_precompile.ival)
		return;
	VK_Precompile_Load();
	VKBE_Precompile_Save();

	jobs.maxjobs = countof(precompile_builtin) + precompile.numknown;
	jobs.job = BZ_Malloc(sizeof(*jobs.job) * jobs.maxjobs);
	for (i = 0; precompile_builtin[i].name; i++)
		VK_Precompile_Queue(&jobs, precompile_builtin[i].name, precompile_builtin[i].flags, precompile_builtin[i].blendbits, precompile_builtin[i].permu);
	for (i = 0; i < precompile.numknown; i++)
		VK_Precompile_Queue(&jobs, precompile.known[i].name, precompile.known[i].flags, precompile.known[i].blendbits, precompile.known[i].permu);

	if (jobs.numjobs)
	{	//drivers' compilers can need a lot of stack, so these don't use the loader's threads.
		jobs.mutex = Sys_CreateMutex();
		for (i = 0; i < countof(threads); i++)
			threads[i] = (jobs.mutex && i+1 < jobs.numjobs)?Sys_CreateThread("precompile", VK_Precompile_Thread, &jobs, 0, 8*1024*1024):NULL;
		VK_Precompile_Thread(&jobs);
		for (i = 0; i < countof(threads); i++)
			if (threads[i])
				Sys_WaitOnThread(threads[i]);
		Sys_DestroyMutex(jobs.mutex);

		for (i = 0; i < jobs.numjobs; i++)
		{	//if any failed then forget about them. it'll get reported if it's actually needed.
			struct pipeline_s **link, *pipe = jobs.job[i].pipe;
			if (pipe->pipeline)
				continue;
			for (link = &jobs.job[i].prog->pipelines; *link; link = &(*link)->next)
				if (*link == pipe)
				{
					*link = pipe->next;
					Z_Free(pipe);
					break;
				}
		}
		Con_Printf("Prepared %u shaders in %.1f seconds\n", (unsigned int)jobs.numjobs, Sys_DoubleTime()-start);
	}
	BZ_Free(jobs.job);
}

static void BE_CreatePipeline(program_t *p, unsigned int shaderflags, unsigned int blendflags, unsigned int permu)
{
	struct pipeline_s *pipe;
	VkResult err;

	if (!p->vert || !p->frag)
		Sys_Error("program missing required shader\n");	//PANIC

	pipe = BE_AddPipeline(p, shaderflags, blendflags, permu);
	{
		R_PROF_BEGIN(prof_shaders, "preparing shaders");
		err = BE_BuildPipeline(p, pipe, BE_PipelineRenderPass(permu));
		R_PROF_END(prof_shaders);
	}
	if (cls.state == ca_active)
		r_prof_shadersbuilt++;
	if (r_precompile.ival && !err && p->name && Shader_IsGeneric(p))
	{	//so that it's ready next time.
		VK_Precompile_Load();
		VK_Precompile_Add(p->name, shaderflags, blendflags, permu);
	}

	if (err)
	{	//valid err values are VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_SHADER_NV
		//VK_INCOMPLETE is a Qualcom bug with certain spirv-opt optimisations.
		shaderstate.rc.activepipeline = VK_NULL_HANDLE;
		Sys_Error("%s creating pipeline %s for material %s. Check spir-v modules / drivers.\n", VK_VKErrorToString(err), p->name, shaderstate.curshader->name);
		return;
	}

	vkCmdBindPipeline(vk.rendertarg->cbuf, VK_PIPELINE_BIND_POINT_GRAPHICS, shaderstate.rc.activepipeline=pipe->pipeline);
}
static void BE_BindPipeline(program_t *p, unsigned int shaderflags, unsigned int blendflags, unsigned int permu)
{
	struct pipeline_s *pipe;
	blendflags &=	0
					| SBITS_SRCBLEND_BITS | SBITS_DSTBLEND_BITS | SBITS_MASK_BITS | SBITS_ATEST_BITS
					| SBITS_MISC_DEPTHWRITE | SBITS_MISC_NODEPTHTEST | SBITS_DEPTHFUNC_BITS
					| SBITS_LINES | SBITS_MISC_FULLRATE
					;
	shaderflags &= 0
					| SHADER_CULL_FRONT | SHADER_CULL_BACK
					| SHADER_POLYGONOFFSET
					;
	permu |= shaderstate.modepermutation;

	if (shaderflags & (SHADER_CULL_FRONT | SHADER_CULL_BACK))
		shaderflags ^= r_refdef.flipcull;

	for (pipe = p->pipelines; pipe; pipe = pipe->next)
	{
		if (pipe->flags == shaderflags)
			if (pipe->blendbits == blendflags)
				if (pipe->permu == permu)
				{
					if (pipe->pipeline != shaderstate.rc.activepipeline)
					{
						shaderstate.rc.activepipeline = pipe->pipeline;
						if (shaderstate.rc.activepipeline)
							vkCmdBindPipeline(vk.rendertarg->cbuf, VK_PIPELINE_BIND_POINT_GRAPHICS, shaderstate.rc.activepipeline);
					}
					return;
				}
	}

	//oh look. we need to build an entirely new pipeline object. hurrah... not.
	//split into a different function because of abusive stack combined with windows stack probes.
	BE_CreatePipeline(p, shaderflags, blendflags, permu);
}

static void BE_SetupTextureDescriptor(texid_t tex, texid_t fallbacktex, VkDescriptorSet set, VkWriteDescriptorSet *firstdesc, VkWriteDescriptorSet *desc, VkDescriptorImageInfo *img)
{
	if (!tex || !tex->vkimage)
		tex = fallbacktex;

	desc->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	desc->pNext = NULL;
	desc->dstSet = set;
	desc->dstBinding = desc-firstdesc;
	desc->dstArrayElement = 0;
	desc->descriptorCount = 1;
	desc->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	img->imageLayout = tex->vkimage->layout;
	img->imageView = tex->vkimage->view;
	img->sampler = tex->vkimage->sampler;
	desc->pImageInfo = img;
	desc->pBufferInfo = NULL;
	desc->pTexelBufferView = NULL;
}
static void BE_SetupUBODescriptor(VkDescriptorSet set, VkWriteDescriptorSet *firstdesc, VkWriteDescriptorSet *desc, VkDescriptorBufferInfo *info)
{
	desc->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	desc->pNext = NULL;
	desc->dstSet = set;
	desc->dstBinding = desc-firstdesc;
	desc->dstArrayElement = 0;
	desc->descriptorCount = 1;
	desc->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	desc->pImageInfo = NULL;
	desc->pBufferInfo = info;
	desc->pTexelBufferView = NULL;
}
#ifdef VK_KHR_acceleration_structure
static void BE_SetupAccelerationDescriptor(VkDescriptorSet set, VkWriteDescriptorSet *firstdesc, VkWriteDescriptorSet *desc, VkWriteDescriptorSetAccelerationStructureKHR *descas)
{
	desc->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	descas->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	desc->pNext = descas;
	descas->pNext = NULL;
	desc->dstSet = set;
	desc->dstBinding = desc-firstdesc;
	desc->dstArrayElement = 0;
	desc->descriptorCount = descas->accelerationStructureCount = 1;
	desc->descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	desc->pImageInfo = NULL;
	desc->pBufferInfo = NULL;
	desc->pTexelBufferView = NULL;
	descas->pAccelerationStructures = &shaderstate.tlas;
}
#endif

//e_lmscale depends on the batch's lightstyles, which aren't known when the entity's ubo is written (BE_RotateForEntity).
//work out what this batch needs (matching gl's SP_E_LMSCALE) and, if it differs, stream a modified copy of the entity ubo.
static void BE_ApplyBatchLightmapScale(program_t *p, int perm)
{
	vec4_t want[MAXRLIGHTMAPS];
	const batch_t *b = shaderstate.curbatch;
	float base = shaderstate.ubo_entity_lmbase;
	int j;
	lightstyleindex_t st;
	vkcbuf_entity_t *cbe;

	if (!b)
		return;
#if MAXRLIGHTMAPS > 1
	if (perm & PERMUTATION_LIGHTSTYLES)
	{	//each lightmap is scaled by its own style's current value; unused slots contribute nothing.
		for (j = 0; j < MAXRLIGHTMAPS; j++)
		{
			st = b->lmlightstyle[j];
			if (st == INVALID_LIGHTSTYLE || st >= cl_max_lightstyles)
			{
				for (; j < MAXRLIGHTMAPS; j++)
					Vector4Set(want[j], 0, 0, 0, 1);
				break;
			}
			Vector4Set(want[j], base*d_lightstylevalue[st]/256.0f, base*d_lightstylevalue[st]/256.0f, base*d_lightstylevalue[st]/256.0f, 1);
		}
	}
	else
#endif
	{	//a single lightmap. cpu-composited lightmaps have no style (already scaled), otherwise apply the one style.
		float sc = base;
		st = b->lmlightstyle[0];
		if (st != INVALID_LIGHTSTYLE && st < cl_max_lightstyles)
			sc *= d_lightstylevalue[st]/256.0f;
		for (j = 0; j < MAXRLIGHTMAPS; j++)
			Vector4Set(want[j], sc, sc, sc, 1);
	}

	//the wall shaders don't otherwise use the alpha, so for ssao programs it says whether the batch has light directions (deluxemap).
	//defaultwall uses them to light bumpmaps. directional ssao treats surfaces without them (eg: ammo boxes) as plain occlusion instead of guessing a direction.
	if (p->defaulttextures & (1u<<S_SSAO))
	{
		unsigned int lmi = b->lightmap[0];
		want[0][3] = (lmi < numlightmaps && lightmap[lmi]->hasdeluxe && !(cl.worldmodel && cl.worldmodel->lightmaps.deluxemapping_modelspace))?1:0;	//(q3 maps' are relative to the model instead of the surface, which our shader doesn't handle)
	}

	if (!memcmp(want, shaderstate.ubo_entity_cpu.e_lmscale, sizeof(want)))
		return;	//already what's bound (the common case: cpu lightmaps, or the same style as the last batch).
	memcpy(shaderstate.ubo_entity_cpu.e_lmscale, want, sizeof(want));
	cbe = VKBE_AllocateStreamingSpace(DB_UBO, (sizeof(*cbe) + 0x0ff) & ~0xff, &shaderstate.ubo_entity.buffer, &shaderstate.ubo_entity.offset);
	memcpy(cbe, &shaderstate.ubo_entity_cpu, sizeof(*cbe));
	shaderstate.ubo_entity.range = sizeof(*cbe);
}

//see-through things that glow are drawn without that (see sys/glow.h), and need this to add it.
//(the same thing twice, so this only needs a different pipeline.)
static void BE_DrawMeshGlow(program_t *p, shaderpass_t *pass, unsigned int shaderbits, unsigned int idxcount, unsigned int idxfirst)
{
	unsigned int perm = shaderstate.meshpermutation;
	if (!(perm & PERMUTATION_BEM_GLOWNONE))
		return;
	perm ^= PERMUTATION_BEM_GLOWNONE|PERMUTATION_BEM_GLOWONLY;
	BE_BindPipeline(p, shaderbits, VKBE_ApplyShaderBits(pass->shaderbits), perm);
	if (shaderstate.rc.activepipeline)
		vkCmdDrawIndexed(vk.rendertarg->cbuf, idxcount, 1, idxfirst, 0, 0);
}
static qboolean BE_SetupMeshProgram(program_t *p, shaderpass_t *pass, unsigned int shaderbits, unsigned int idxcount)
{
	int perm = 0;
	if (!p)
		return false;

	if (TEXLOADED(shaderstate.curtexnums->bump))
		perm |= PERMUTATION_BUMPMAP;
	if (TEXLOADED(shaderstate.curtexnums->fullbright))
		perm |= PERMUTATION_FULLBRIGHT;
	if (TEXLOADED(shaderstate.curtexnums->upperoverlay) || TEXLOADED(shaderstate.curtexnums->loweroverlay))
		perm |= PERMUTATION_UPPERLOWER;
	if (TEXLOADED(shaderstate.curtexnums->reflectcube) || TEXLOADED(shaderstate.curtexnums->reflectmask))
		perm |= PERMUTATION_REFLECTCUBEMASK;
	if (r_refdef.globalfog.density)
		perm |= PERMUTATION_FOG;
//	if (r_glsl_offsetmapping.ival && TEXLOADED(shaderstate.curtexnums->bump))
//		perm |= PERMUTATION_OFFSET;
#if MAXRLIGHTMAPS > 1
	if (shaderstate.curbatch->lightmap[1] >= 0)	//gpu-blended lightstyles (eg: q3/rbsp maps with multiple lightmaps per surface), as gl does.
		perm |= PERMUTATION_LIGHTSTYLES;
#endif
	perm &= p->supportedpermutations;
	BE_ApplyBatchLightmapScale(p, perm);

	if (p->hdrglow && vk.hdr.glow > 0 && !(shaderstate.modepermutation & PERMUTATION_BEM_DEPTHONLY) && ((perm & PERMUTATION_FULLBRIGHT) || !(p->supportedpermutations & PERMUTATION_FULLBRIGHT)))
	{
		switch(VKBE_ApplyShaderBits(pass->shaderbits) & SBITS_BLEND_BITS)
		{
		case SBITS_SRCBLEND_SRC_ALPHA|SBITS_DSTBLEND_ONE_MINUS_SRC_ALPHA:
		case SBITS_SRCBLEND_SRC_ALPHA|SBITS_DSTBLEND_ONE:
			perm |= PERMUTATION_BEM_GLOWNONE;
			break;
		}
	}
	shaderstate.meshpermutation = perm;

	BE_BindPipeline(p, shaderbits, VKBE_ApplyShaderBits(pass->shaderbits), perm);
	if (!shaderstate.rc.activepipeline)
		return false;	//err, something bad happened.

	//most gpus will have a fairly low descriptor set limit of 4 (this is the minimum required)
	//that isn't enough for all our textures, so we need to make stuff up as required.
	{
		VkDescriptorSet set = shaderstate.rc.descriptorsets[0] = vk.khr_push_descriptor?VK_NULL_HANDLE:VKBE_TempDescriptorSet(p->desclayout);
		VkWriteDescriptorSet descs[MAX_TMUS], *desc = descs;
#ifdef VK_KHR_acceleration_structure
		VkWriteDescriptorSetAccelerationStructureKHR descas;
#endif
		VkDescriptorImageInfo imgs[MAX_TMUS], *img = imgs;
		unsigned int i;
		texid_t t;
		//why do I keep wanting to write 'desk'? its quite annoying.

		//light / scene
		BE_SetupUBODescriptor(set, descs, desc++, &shaderstate.ubo_entity);
		BE_SetupUBODescriptor(set, descs, desc++, &shaderstate.ubo_light);
#ifdef VK_KHR_acceleration_structure
		if (p->rayquery)	//an alternative to shadowmaps...
		{
			shaderstate.needtlas = true;
			if (!shaderstate.tlas)
				return false;	//nope... maybe next frame
			BE_SetupAccelerationDescriptor(set, descs, desc++, &descas);
		}
#endif
		if (p->defaulttextures & (1u<<S_SHADOWMAP))
			BE_SetupTextureDescriptor(shaderstate.currentshadowmap, r_whiteimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_PROJECTIONMAP))
			BE_SetupTextureDescriptor(shaderstate.curdlight?shaderstate.curdlight->cubetexture:r_nulltex, r_whitecubeimage, set, descs, desc++, img++);

		//material
		if (p->defaulttextures & (1u<<S_DIFFUSE))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->base, r_blackimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_NORMALMAP))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->bump, missing_texture_normal, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_SPECULAR))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->specular, missing_texture_gloss, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_UPPERMAP))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->upperoverlay, r_blackimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_LOWERMAP))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->loweroverlay, r_blackimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_FULLBRIGHT))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->fullbright, r_blackimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_PALETTED))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->paletted, r_blackimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_REFLECTCUBE))
		{
			if (shaderstate.curtexnums && TEXLOADED(shaderstate.curtexnums->reflectcube))
				t = shaderstate.curtexnums->reflectcube;
			else if (shaderstate.curbatch->envmap)
				t = shaderstate.curbatch->envmap;
			else
				t = r_blackcubeimage;	//FIXME
			BE_SetupTextureDescriptor(t, r_blackcubeimage, set, descs, desc++, img++);
		}
		if (p->defaulttextures & (1u<<S_REFLECTMASK))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->reflectmask, r_whiteimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_DISPLACEMENT))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->displacement, r_whiteimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_OCCLUSION))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->occlusion, r_whiteimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_TRANSMISSION))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->transmission, r_whiteimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_THICKNESS))
			BE_SetupTextureDescriptor(shaderstate.curtexnums->thickness, r_whiteimage, set, descs, desc++, img++);

		//batch
		if (p->defaulttextures & (1u<<S_LIGHTMAP0))
		{
			unsigned int lmi = shaderstate.curbatch->lightmap[0];
			BE_SetupTextureDescriptor((lmi<numlightmaps)?lightmap[lmi]->lightmap_texture:NULL, r_whiteimage, set, descs, desc++, img++);
		}
		if (p->defaulttextures & (1u<<S_DELUXEMAP0))
		{
			texid_t delux = NULL;
			unsigned int lmi = shaderstate.curbatch->lightmap[0];
			if (lmi<numlightmaps && lightmap[lmi]->hasdeluxe)
				delux = lightmap[lmi+1]->lightmap_texture;
			BE_SetupTextureDescriptor(delux, missing_texture_normal, set, descs, desc++, img++);	//no light directions = straight out of the surface.
		}
#if MAXRLIGHTMAPS > 1
		if (p->defaulttextures & ((1u<<S_LIGHTMAP1)|(1u<<S_LIGHTMAP2)|(1u<<S_LIGHTMAP3)))
		{
			int lmi = shaderstate.curbatch->lightmap[1];
			BE_SetupTextureDescriptor((lmi<numlightmaps)?lightmap[lmi]->lightmap_texture:NULL, r_whiteimage, set, descs, desc++, img++);
			lmi = shaderstate.curbatch->lightmap[2];
			BE_SetupTextureDescriptor((lmi<numlightmaps)?lightmap[lmi]->lightmap_texture:NULL, r_whiteimage, set, descs, desc++, img++);
			lmi = shaderstate.curbatch->lightmap[3];
			BE_SetupTextureDescriptor((lmi<numlightmaps)?lightmap[lmi]->lightmap_texture:NULL, r_whiteimage, set, descs, desc++, img++);
		}
		if (p->defaulttextures & ((1u<<S_DELUXEMAP1)|(1u<<S_DELUXEMAP2)|(1u<<S_DELUXEMAP3)))
		{
			int lmi = shaderstate.curbatch->lightmap[1];
			if (lmi<numlightmaps && lightmap[lmi]->hasdeluxe)
			{
				BE_SetupTextureDescriptor((lmi+1<numlightmaps)?lightmap[lmi+1]->lightmap_texture:NULL, r_whiteimage, set, descs, desc++, img++);
				lmi = shaderstate.curbatch->lightmap[2];
				BE_SetupTextureDescriptor((lmi+1<numlightmaps)?lightmap[lmi+1]->lightmap_texture:NULL, r_whiteimage, set, descs, desc++, img++);
				lmi = shaderstate.curbatch->lightmap[3];
				BE_SetupTextureDescriptor((lmi+1<numlightmaps)?lightmap[lmi+1]->lightmap_texture:NULL, r_whiteimage, set, descs, desc++, img++);
			}
			else
			{
				BE_SetupTextureDescriptor(NULL, r_whiteimage, set, descs, desc++, img++);
				BE_SetupTextureDescriptor(NULL, r_whiteimage, set, descs, desc++, img++);
				BE_SetupTextureDescriptor(NULL, r_whiteimage, set, descs, desc++, img++);
			}
		}
#endif

		//view
		if (p->defaulttextures & (1u<<S_SSAO))
			BE_SetupTextureDescriptor(shaderstate.tex_ssao, r_nossaoimage, set, descs, desc++, img++);
		if (p->defaulttextures & (1u<<S_VOLFOG))
		{
			texid_t grid = VKBE_VolFog_Texture();
			if (!grid)
				return false;	//no 3d image to bind. can't happen unless we're out of memory.
			BE_SetupTextureDescriptor(grid, grid, set, descs, desc++, img++);
		}

		//shader / pass
		for (i = 0; i < p->numsamplers; i++)
			BE_SetupTextureDescriptor(SelectPassTexture(pass+i), r_blackimage, set, descs, desc++, img++);

		if (!set)
			vkCmdPushDescriptorSetKHR(vk.rendertarg->cbuf, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, desc-descs, descs);
		else
			vkUpdateDescriptorSets(vk.device, desc-descs, descs, 0, NULL);
	}
	if (!vk.khr_push_descriptor)
		vkCmdBindDescriptorSets(vk.rendertarg->cbuf, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, countof(shaderstate.rc.descriptorsets), shaderstate.rc.descriptorsets, 0, NULL);

	RQuantAdd(RQUANT_PRIMITIVEINDICIES, idxcount);
	RQuantAdd(RQUANT_DRAWS, 1);

	return true;
}

static void BE_DrawMeshChain_Internal(void)
{
	shader_t *altshader;
	unsigned int vertcount, idxcount, idxfirst;
	mesh_t *m;
	qboolean vblends;	//software
//	void *map;
//	int i;
	unsigned int mno;
	unsigned int passno;
	//extern cvar_t r_polygonoffset_submodel_factor;
//	float pushdepth;
//	float pushfactor;

	//I wasn't going to do this... but gah.
	VkBuffer vertexbuffers[VK_BUFF_MAX];
	VkDeviceSize vertexoffsets[VK_BUFF_MAX];

	altshader = shaderstate.curshader;
	switch (shaderstate.mode)
	{
	case BEM_LIGHT:
		altshader = shaderstate.shader_rtlight[shaderstate.curlmode];
		break;
	case BEM_DEPTHONLY:
		altshader = shaderstate.curshader->bemoverrides[bemoverride_depthonly];
		if (!altshader)
			altshader = shaderstate.depthonly;
		break;
	case BEM_WIREFRAME:
		altshader = R_RegisterShader("wireframe", SUF_NONE, 
			"{\n"
				"{\n"
					"map $whiteimage\n"
				"}\n"
			"}\n"
			);
		break;
	default:
	case BEM_STANDARD:
		altshader = shaderstate.curshader;
		break;
	}
	if (!altshader)
		return;

	if (shaderstate.forcebeflags & BEF_FORCENODEPTH)
	{
		RQuantAdd(RQUANT_2DBATCHES, 1);
	}
	else if (shaderstate.curentity == &r_worldentity)
	{
		RQuantAdd(RQUANT_WORLDBATCHES, 1);
	}
	else
	{
		RQuantAdd(RQUANT_ENTBATCHES, 1);
	}

	if (altshader->flags & SHADER_HASCURRENTRENDER)
		T_Gen_CurrentRender(false);	//requires lots of pass-related work...

	//if this flag is set, then we have to generate our own arrays. to avoid processing extra verticies this may require that we re-pack the verts
	if (shaderstate.meshlist[0]->xyz2_array)// && !altshader->prog)
	{
		vblends = true;
		shaderstate.batchvbo = NULL;
	}
	else
	{
		vblends = false;
		if (altshader->flags & SHADER_NEEDSARRAYS)
			shaderstate.batchvbo = NULL;
		else if (shaderstate.curshader->numdeforms)
			shaderstate.batchvbo = NULL;
	}

	/*index buffers are common to all passes*/
	if (shaderstate.batchvbo)
	{
		/*however, we still want to try to avoid discontinuities, because that would otherwise be more draw calls. we can have gaps in verts though*/
		if (shaderstate.nummeshes == 1)
		{
			m = shaderstate.meshlist[0];

			vkCmdBindIndexBuffer(vk.rendertarg->cbuf, shaderstate.batchvbo->indicies.vk.buff, shaderstate.batchvbo->indicies.vk.offs, VK_INDEX_TYPE);
			idxfirst = m->vbofirstelement;

			vertcount = m->vbofirstvert + m->numvertexes;
			idxcount = m->numindexes;
		}
		else if (0)//shaderstate.nummeshes == shaderstate.curbatch->maxmeshes)
		{
			idxfirst = 0;
			vertcount = shaderstate.batchvbo->vertcount;
			idxcount = shaderstate.batchvbo->indexcount;

			vkCmdBindIndexBuffer(vk.rendertarg->cbuf, shaderstate.batchvbo->indicies.vk.buff, shaderstate.batchvbo->indicies.vk.offs, VK_INDEX_TYPE);
		}
		else
		{
			index_t *fte_restrict map;
			VkBuffer buf;
			unsigned int i;
			VkDeviceSize offset;
			vertcount = shaderstate.batchvbo->vertcount;
			for (mno = 0, idxcount = 0; mno < shaderstate.nummeshes; mno++)
			{
				m = shaderstate.meshlist[mno];
				idxcount += m->numindexes;
			}
			map = VKBE_AllocateStreamingSpace(DB_EBO, idxcount * sizeof(*map), &buf, &offset);
			for (mno = 0; mno < shaderstate.nummeshes; mno++)
			{
				m = shaderstate.meshlist[mno];
				for (i = 0; i < m->numindexes; i++)
					map[i] = m->indexes[i]+m->vbofirstvert;
				map += m->numindexes;
			}
			vkCmdBindIndexBuffer(vk.rendertarg->cbuf, buf, offset, VK_INDEX_TYPE);
			idxfirst = 0;
		}
	}
	else
	{	/*we're going to be using dynamic array stuff here, so generate an index array list that has no vertex gaps*/
		index_t *fte_restrict map;
		VkBuffer buf;
		unsigned int i;
		VkDeviceSize offset;
		for (mno = 0, vertcount = 0, idxcount = 0; mno < shaderstate.nummeshes; mno++)
		{
			m = shaderstate.meshlist[mno];
			vertcount += m->numvertexes;
			idxcount += m->numindexes;
		}

		map = VKBE_AllocateStreamingSpace(DB_EBO, idxcount * sizeof(*map), &buf, &offset);
		for (mno = 0, vertcount = 0; mno < shaderstate.nummeshes; mno++)
		{
			m = shaderstate.meshlist[mno];
			if (!vertcount)
				memcpy(map, m->indexes, sizeof(index_t)*m->numindexes);
			else
			{
				for (i = 0; i < m->numindexes; i++)
					map[i] = m->indexes[i]+vertcount;
			}
			map += m->numindexes;
			vertcount += m->numvertexes;
		}
		vkCmdBindIndexBuffer(vk.rendertarg->cbuf, buf, offset, VK_INDEX_TYPE);
		idxfirst = 0;
	}

	/*vertex buffers are common to all passes*/
	if (shaderstate.batchvbo && !vblends)
	{
		vertexbuffers[VK_BUFF_POS] = shaderstate.batchvbo->coord.vk.buff;
		vertexoffsets[VK_BUFF_POS] = shaderstate.batchvbo->coord.vk.offs;
	}
	else
	{
		vecV_t *fte_restrict map;
		const mesh_t *m;
		unsigned int mno;
		unsigned int i;

		map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vecV_t), &vertexbuffers[VK_BUFF_POS], &vertexoffsets[VK_BUFF_POS]);
		
		if (vblends)
		{
			for (mno = 0; mno < shaderstate.nummeshes; mno++)
			{
				const mesh_t *m = shaderstate.meshlist[mno];
				vecV_t *ov = shaderstate.curshader->numdeforms?tmpbuf:map;
				vecV_t *iv1 = m->xyz_array;
				vecV_t *iv2 = m->xyz2_array;
				float w1 = m->xyz_blendw[0];
				float w2 = m->xyz_blendw[1];
				for (i = 0; i < m->numvertexes; i++)
				{
					ov[i][0] = iv1[i][0]*w1 + iv2[i][0]*w2;
					ov[i][1] = iv1[i][1]*w1 + iv2[i][1]*w2;
					ov[i][2] = iv1[i][2]*w1 + iv2[i][2]*w2;
				}
				if (shaderstate.curshader->numdeforms)
				{
					for (i = 0; i < shaderstate.curshader->numdeforms-1; i++)
						deformgen(&shaderstate.curshader->deforms[i], m->numvertexes, tmpbuf, tmpbuf, m);
					deformgen(&shaderstate.curshader->deforms[i], m->numvertexes, tmpbuf, map, m);
				}
				map += m->numvertexes;
			}
		}
		else if (shaderstate.curshader->numdeforms > 1)
		{	//horrible code, because multiple deforms would otherwise READ from the gpu memory
			for (mno = 0; mno < shaderstate.nummeshes; mno++)
			{
				m = shaderstate.meshlist[mno];
				deformgen(&shaderstate.curshader->deforms[0], m->numvertexes, m->xyz_array, tmpbuf, m);
				for (i = 1; i < shaderstate.curshader->numdeforms-1; i++)
					deformgen(&shaderstate.curshader->deforms[i], m->numvertexes, tmpbuf, tmpbuf, m);
				deformgen(&shaderstate.curshader->deforms[i], m->numvertexes, tmpbuf, map, m);
				map += m->numvertexes;
			}
		}
		else
		{
			for (mno = 0; mno < shaderstate.nummeshes; mno++)
			{
				m = shaderstate.meshlist[mno];
				deformgen(&shaderstate.curshader->deforms[0], m->numvertexes, m->xyz_array, map, m);
				map += m->numvertexes;
			}
		}
	}

	if (altshader->prog)
	{
		if (shaderstate.batchvbo)
		{
			vertexbuffers[VK_BUFF_COL] = shaderstate.batchvbo->colours[0].vk.buff;
			vertexoffsets[VK_BUFF_COL] = shaderstate.batchvbo->colours[0].vk.offs;
			vertexbuffers[VK_BUFF_TC]  = shaderstate.batchvbo->texcoord.vk.buff;
			vertexoffsets[VK_BUFF_TC]  = shaderstate.batchvbo->texcoord.vk.offs;
			vertexbuffers[VK_BUFF_LMTC]= shaderstate.batchvbo->lmcoord[0].vk.buff;
			vertexoffsets[VK_BUFF_LMTC]= shaderstate.batchvbo->lmcoord[0].vk.offs;

			vertexbuffers[VK_BUFF_NORM]= shaderstate.batchvbo->normals.vk.buff;
			vertexoffsets[VK_BUFF_NORM]= shaderstate.batchvbo->normals.vk.offs;
			vertexbuffers[VK_BUFF_SDIR]= shaderstate.batchvbo->svector.vk.buff;
			vertexoffsets[VK_BUFF_SDIR]= shaderstate.batchvbo->svector.vk.offs;
			vertexbuffers[VK_BUFF_TDIR]= shaderstate.batchvbo->tvector.vk.buff;
			vertexoffsets[VK_BUFF_TDIR]= shaderstate.batchvbo->tvector.vk.offs;

			if (!vertexbuffers[VK_BUFF_COL])
			{
				vertexbuffers[VK_BUFF_COL] = shaderstate.staticbuf;
				vertexoffsets[VK_BUFF_COL] = 0;
			}
			if (!vertexbuffers[VK_BUFF_LMTC])
			{
				vertexbuffers[VK_BUFF_LMTC] = vertexbuffers[VK_BUFF_TC];
				vertexoffsets[VK_BUFF_LMTC] = vertexoffsets[VK_BUFF_TC];
			}
		}
		else
		{
			const mesh_t *m;
			unsigned int mno;
			unsigned int i;

			if (shaderstate.meshlist[0]->normals_array[0])
			{
				vec3_t *fte_restrict map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec3_t), &vertexbuffers[VK_BUFF_NORM], &vertexoffsets[VK_BUFF_NORM]);
				for (mno = 0; mno < shaderstate.nummeshes; mno++)
				{
					m = shaderstate.meshlist[mno];
					memcpy(map, m->normals_array[0], sizeof(vec3_t)*m->numvertexes);
					map += m->numvertexes;
				}
			}
			else
			{
				vertexbuffers[VK_BUFF_NORM] = shaderstate.staticbuf;
				vertexoffsets[VK_BUFF_NORM] = sizeof(vec4_t)*65536;
			}

			if (shaderstate.meshlist[0]->snormals_array[0])
			{
				vec3_t *fte_restrict map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec3_t), &vertexbuffers[VK_BUFF_SDIR], &vertexoffsets[VK_BUFF_SDIR]);
				for (mno = 0; mno < shaderstate.nummeshes; mno++)
				{
					m = shaderstate.meshlist[mno];
					memcpy(map, m->snormals_array[0], sizeof(vec3_t)*m->numvertexes);
					map += m->numvertexes;
				}
			}
			else
			{
				vertexbuffers[VK_BUFF_SDIR] = shaderstate.staticbuf;
				vertexoffsets[VK_BUFF_SDIR] = sizeof(vec4_t)*65536 + sizeof(vec3_t)*65536;
			}

			if (shaderstate.meshlist[0]->tnormals_array[0])
			{
				vec3_t *fte_restrict map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec3_t), &vertexbuffers[VK_BUFF_TDIR], &vertexoffsets[VK_BUFF_TDIR]);
				for (mno = 0; mno < shaderstate.nummeshes; mno++)
				{
					m = shaderstate.meshlist[mno];
					memcpy(map, m->tnormals_array[0], sizeof(vec3_t)*m->numvertexes);
					map += m->numvertexes;
				}
			}
			else
			{
				vertexbuffers[VK_BUFF_TDIR] = shaderstate.staticbuf;
				vertexoffsets[VK_BUFF_TDIR] = sizeof(vec4_t)*65536 + sizeof(vec3_t)*65536 + sizeof(vec3_t)*65536;
			}

			if (shaderstate.meshlist[0]->colors4f_array[0])
			{
				vec4_t *fte_restrict map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec4_t), &vertexbuffers[VK_BUFF_COL], &vertexoffsets[VK_BUFF_COL]);
				for (mno = 0; mno < shaderstate.nummeshes; mno++)
				{
					m = shaderstate.meshlist[mno];
					memcpy(map, m->colors4f_array[0], sizeof(vec4_t)*m->numvertexes);
					map += m->numvertexes;
				}
			}
			else if (shaderstate.meshlist[0]->colors4b_array)
			{
				vec4_t *fte_restrict map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec4_t), &vertexbuffers[VK_BUFF_COL], &vertexoffsets[VK_BUFF_COL]);
				for (mno = 0; mno < shaderstate.nummeshes; mno++)
				{
					m = shaderstate.meshlist[mno];
					for (i = 0; i < m->numvertexes; i++)
					{
						Vector4Scale(m->colors4b_array[i], (1/255.0), map[i]);
					}
					map += m->numvertexes;
				}
			}
			else
			{	//FIXME: use some predefined buffer
				vec4_t *fte_restrict map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec4_t), &vertexbuffers[VK_BUFF_COL], &vertexoffsets[VK_BUFF_COL]);
				for (i = 0; i < vertcount; i++)
				{
					Vector4Set(map[i], 1, 1, 1, 1);
				}
			}

			if (shaderstate.meshlist[0]->lmst_array[0])
			{
				vec2_t *fte_restrict map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec2_t), &vertexbuffers[VK_BUFF_TC], &vertexoffsets[VK_BUFF_TC]);
				vec2_t *fte_restrict lmmap = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec2_t), &vertexbuffers[VK_BUFF_LMTC], &vertexoffsets[VK_BUFF_LMTC]);
				for (mno = 0; mno < shaderstate.nummeshes; mno++)
				{
					m = shaderstate.meshlist[mno];
					memcpy(map, m->st_array, sizeof(vec2_t)*m->numvertexes);
					memcpy(lmmap, m->lmst_array[0], sizeof(vec2_t)*m->numvertexes);
					map += m->numvertexes;
					lmmap += m->numvertexes;
				}
			}
			else
			{
				vec2_t *fte_restrict map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec2_t), &vertexbuffers[VK_BUFF_TC], &vertexoffsets[VK_BUFF_TC]);
				for (mno = 0; mno < shaderstate.nummeshes; mno++)
				{
					m = shaderstate.meshlist[mno];
					memcpy(map, m->st_array, sizeof(*m->st_array)*m->numvertexes);
					map += m->numvertexes;
				}
				
				vertexbuffers[VK_BUFF_LMTC] = vertexbuffers[VK_BUFF_TC];
				vertexoffsets[VK_BUFF_LMTC] = vertexoffsets[VK_BUFF_TC];
			}
		}

		vkCmdBindVertexBuffers(vk.rendertarg->cbuf, 0, VK_BUFF_MAX, vertexbuffers, vertexoffsets);
		if (BE_SetupMeshProgram(altshader->prog, altshader->passes, altshader->flags, idxcount))
		{
//			vkCmdPushConstants(vk.rendertarg->cbuf, altshader->prog->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(shaderstate.curtexnums->factors), shaderstate.curtexnums->factors);
			vkCmdDrawIndexed(vk.rendertarg->cbuf, idxcount, 1, idxfirst, 0, 0);
			BE_DrawMeshGlow(altshader->prog, altshader->passes, altshader->flags, idxcount, idxfirst);
		}
	}
	else if (1)
	{
		shaderpass_t *p;

		//Vulkan has no fixed function pipeline. we emulate it if we were given no spir-v to run.

		for (passno = 0; passno < altshader->numpasses; passno += p->numMergedPasses)
		{
			p = &altshader->passes[passno];

			if (p->texgen == T_GEN_UPPEROVERLAY && !TEXLOADED(shaderstate.curtexnums->upperoverlay))
				continue;
			if (p->texgen == T_GEN_LOWEROVERLAY && !TEXLOADED(shaderstate.curtexnums->loweroverlay))
				continue;
			if (p->texgen == T_GEN_FULLBRIGHT && !TEXLOADED(shaderstate.curtexnums->fullbright))
				continue;

			if (p->prog)
			{
				if (shaderstate.batchvbo)
				{
					vertexbuffers[VK_BUFF_TC] = shaderstate.batchvbo->texcoord.vk.buff;
					vertexoffsets[VK_BUFF_TC] = shaderstate.batchvbo->texcoord.vk.offs;
					vertexbuffers[VK_BUFF_LMTC] = shaderstate.batchvbo->lmcoord[0].vk.buff;
					vertexoffsets[VK_BUFF_LMTC] = shaderstate.batchvbo->lmcoord[0].vk.offs;
				}
				else
				{
					float *map;
					map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec2_t), &vertexbuffers[VK_BUFF_TC], &vertexoffsets[VK_BUFF_TC]);
					BE_GenerateTCMods(p, map);

					vertexbuffers[VK_BUFF_LMTC] = vertexbuffers[VK_BUFF_TC];
					vertexoffsets[VK_BUFF_LMTC] = vertexoffsets[VK_BUFF_TC];
				}

				BE_GenerateColourMods(vertcount, p, &vertexbuffers[VK_BUFF_COL], &vertexoffsets[VK_BUFF_COL]);

				vertexbuffers[VK_BUFF_NORM] = shaderstate.staticbuf;
				vertexoffsets[VK_BUFF_NORM] = sizeof(vec4_t)*65536;
				vertexbuffers[VK_BUFF_SDIR] = shaderstate.staticbuf;
				vertexoffsets[VK_BUFF_SDIR] = vertexoffsets[VK_BUFF_NORM] + sizeof(vec3_t)*65536;
				vertexbuffers[VK_BUFF_TDIR] = shaderstate.staticbuf;
				vertexoffsets[VK_BUFF_TDIR] = vertexoffsets[VK_BUFF_SDIR] + sizeof(vec3_t)*65536;

				vkCmdBindVertexBuffers(vk.rendertarg->cbuf, 0, VK_BUFF_MAX, vertexbuffers, vertexoffsets);
				if (BE_SetupMeshProgram(p->prog, p, altshader->flags, idxcount))
				{
					vkCmdDrawIndexed(vk.rendertarg->cbuf, idxcount, 1, idxfirst, 0, 0);
					BE_DrawMeshGlow(p->prog, p, altshader->flags, idxcount, idxfirst);
				}
				continue;
			}

			if (shaderstate.batchvbo)
			{	//texcoords are all compatible with static arrays, supposedly
				if (p->tcgen == TC_GEN_LIGHTMAP)
				{
					vertexbuffers[VK_BUFF_TC] = shaderstate.batchvbo->lmcoord[0].vk.buff;
					vertexoffsets[VK_BUFF_TC] = shaderstate.batchvbo->lmcoord[0].vk.offs;
				}
				else if (p->tcgen == TC_GEN_BASE)
				{
					vertexbuffers[VK_BUFF_TC] = shaderstate.batchvbo->texcoord.vk.buff;
					vertexoffsets[VK_BUFF_TC] = shaderstate.batchvbo->texcoord.vk.offs;
				}
				else
					Sys_Error("tcgen %u not supported\n", p->tcgen);
			}
			else
			{
				float *map;
				map = VKBE_AllocateStreamingSpace(DB_VBO, vertcount * sizeof(vec2_t), &vertexbuffers[VK_BUFF_TC], &vertexoffsets[VK_BUFF_TC]);
				BE_GenerateTCMods(p, map);
			}

			vertexbuffers[VK_BUFF_LMTC] = vertexbuffers[VK_BUFF_TC];
			vertexoffsets[VK_BUFF_LMTC] = vertexoffsets[VK_BUFF_TC];

			vertexbuffers[VK_BUFF_NORM] = shaderstate.staticbuf;
			vertexoffsets[VK_BUFF_NORM] = sizeof(vec4_t)*65536;
			vertexbuffers[VK_BUFF_SDIR] = shaderstate.staticbuf;
			vertexoffsets[VK_BUFF_SDIR] = vertexoffsets[VK_BUFF_NORM] + sizeof(vec3_t)*65536;
			vertexbuffers[VK_BUFF_TDIR] = shaderstate.staticbuf;
			vertexoffsets[VK_BUFF_TDIR] = vertexoffsets[VK_BUFF_SDIR] + sizeof(vec3_t)*65536;

			if (p->flags & SHADER_PASS_NOCOLORARRAY)
			{
				avec4_t passcolour;
				static avec4_t fakesource = {1,1,1,1};
				m = shaderstate.meshlist[0];
				colourgen(p, 1, NULL, &fakesource, &passcolour, m);
				alphagen(p, 1, NULL, &fakesource, &passcolour, m);

				//make sure nothing bugs out... this should be pure white.
				vertexbuffers[VK_BUFF_COL] = shaderstate.staticbuf;
				vertexoffsets[VK_BUFF_COL] = 0;

				vkCmdBindVertexBuffers(vk.rendertarg->cbuf, 0, VK_BUFF_MAX, vertexbuffers, vertexoffsets);
				if (BE_SetupMeshProgram(shaderstate.programfixedemu[1], p, altshader->flags, idxcount))
				{
					vkCmdPushConstants(vk.rendertarg->cbuf, shaderstate.programfixedemu[1]->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(passcolour), passcolour);
					vkCmdDrawIndexed(vk.rendertarg->cbuf, idxcount, 1, idxfirst, 0, 0);
				}
			}
			else
			{
				BE_GenerateColourMods(vertcount, p, &vertexbuffers[VK_BUFF_COL], &vertexoffsets[VK_BUFF_COL]);
				vkCmdBindVertexBuffers(vk.rendertarg->cbuf, 0, VK_BUFF_MAX, vertexbuffers, vertexoffsets);
				if (BE_SetupMeshProgram(shaderstate.programfixedemu[0], p, altshader->flags, idxcount))
					vkCmdDrawIndexed(vk.rendertarg->cbuf, idxcount, 1, idxfirst, 0, 0);
			}
		}
	}
}

void VKBE_SelectMode(backendmode_t mode)
{
	shaderstate.mode = mode;
	shaderstate.modepermutation = 0;

	if (vk.rendertarg->rpassflags & RP_MULTISAMPLE)
		shaderstate.modepermutation |= PERMUTATION_BEM_MULTISAMPLE;
	if (vk.rendertarg->rpassflags & RP_FP16)
		shaderstate.modepermutation |= PERMUTATION_BEM_FP16;
	if (vk.rendertarg->rpassflags & RP_VR)
		shaderstate.modepermutation |= PERMUTATION_BEM_VR;
	if (vk.rendertarg->rpassflags & RP_OUTPUT)
		shaderstate.modepermutation |= PERMUTATION_BEM_OUTPUT;
	if (vk.rendertarg->rpassflags & RP_8BIT)
		shaderstate.modepermutation |= PERMUTATION_BEM_8BIT;
	if (vk.rendertarg->glowmask)
		shaderstate.modepermutation |= PERMUTATION_BEM_GLOWMASK;
	if (!(vk.rendertarg->rpassflags & RP_MULTISAMPLE))
		shaderstate.modepermutation |= RP_MRTCOUNT(vk.rendertarg->rpassflags)<<PERMUTATION_BEM_MRT_SHIFT;

	switch(mode)
	{
	default:
		break;

	case BEM_DEPTHONLY:
		shaderstate.modepermutation |= PERMUTATION_BEM_DEPTHONLY;
		break;

	case BEM_WIREFRAME:
		shaderstate.modepermutation |= PERMUTATION_BEM_WIREFRAME;
		break;

	case BEM_LIGHT:
		//fixme: is this actually needed, or just a waste of time?
		VKBE_SelectEntity(&r_worldentity);
		break;
	}
}
qboolean VKBE_GenerateRTLightShader(unsigned int lmode)
{
	if (!shaderstate.shader_rtlight[lmode])
	{
#ifdef VK_KHR_acceleration_structure
		if (lmode & LSHADER_RAYQUERY)
			shaderstate.shader_rtlight[lmode] = R_RegisterShader(va("rq_rtlight%s%s",
															(lmode & LSHADER_SPOT)?"#SPOT=1":"#SPOT=0",
															(lmode & LSHADER_CUBE)?"#CUBE=1":"#CUBE=0")
														, SUF_NONE, LIGHTPASS_SHADER_RQ);
		else
#endif
			shaderstate.shader_rtlight[lmode] = R_RegisterShader(va("rtlight%s%s%s",
															(lmode & LSHADER_SMAP)?"#PCF=1":"#PCF=0",
															(lmode & LSHADER_SPOT)?"#SPOT=1":"#SPOT=0",
															(lmode & LSHADER_CUBE)?"#CUBE=1":"#CUBE=0")
														, SUF_NONE, LIGHTPASS_SHADER);
	}
	if (shaderstate.shader_rtlight[lmode]->flags & SHADER_NODRAW)
		return false;
	return true;
}
qboolean VKBE_SelectDLight(dlight_t *dl, vec3_t colour, vec3_t axis[3], unsigned int lmode)
{
	if (dl && TEXLOADED(dl->cubetexture))
		lmode |= LSHADER_CUBE;

	if (!VKBE_GenerateRTLightShader(lmode))
	{
		lmode &= ~(LSHADER_SMAP|LSHADER_CUBE);
		if (!VKBE_GenerateRTLightShader(lmode))
		{
			VKBE_SetupLightCBuffer(NULL, colour, NULL);
			return false;
		}
	}
	shaderstate.curdlight = dl;
	shaderstate.curlmode = lmode;

	VKBE_SetupLightCBuffer(dl, colour, axis);
	return true;
}

void VKBE_SelectEntity(entity_t *ent)
{
	BE_RotateForEntity(ent, ent->model);
}

//fixme: create allocations within larger ring buffers, use separate staging.
void *VKBE_CreateStagingBuffer(struct stagingbuf *n, size_t size, VkBufferUsageFlags usage)
{
	void *ptr;
	VkBufferCreateInfo bufinf = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	VkMemoryRequirements mem_reqs;
	VkMemoryAllocateInfo memAllocInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};

	memset(&n->mem, 0, sizeof(n->mem));

	n->retbuf = VK_NULL_HANDLE;
	n->usage = usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	bufinf.flags = 0;
	bufinf.size = n->size = size;
	bufinf.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	bufinf.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	bufinf.queueFamilyIndexCount = 0;
	bufinf.pQueueFamilyIndices = NULL;
	vkCreateBuffer(vk.device, &bufinf, vkallocationcb, &n->buf);

	vkGetBufferMemoryRequirements(vk.device, n->buf, &mem_reqs);

	memAllocInfo.allocationSize = mem_reqs.size;
	memAllocInfo.memoryTypeIndex = vk_find_memory_require(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
	if (memAllocInfo.memoryTypeIndex == ~0)
		Sys_Error("Unable to allocate buffer memory");

	VkAssert(vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &n->mem.memory));
	DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)n->mem.memory, "VKBE_CreateStagingBuffer");
	VkAssert(vkBindBufferMemory(vk.device, n->buf, n->mem.memory, n->mem.offset));
	VkAssert(vkMapMemory(vk.device, n->mem.memory, 0, n->size, 0, &ptr));

	return ptr;
}

struct fencedbufferwork
{
	struct vk_fencework fw;

	VkBuffer buf;
	vk_poolmem_t mem;
};
static void VKBE_DoneBufferStaging(void *staging)
{
	struct fencedbufferwork *n = staging;
	vkDestroyBuffer(vk.device, n->buf, vkallocationcb);
	VK_ReleasePoolMemory(&n->mem);
}
VkBuffer VKBE_FinishStaging(struct stagingbuf *n, vk_poolmem_t *mem)
{
	struct fencedbufferwork *fence;
	VkBuffer retbuf;
	
	//caller filled the staging buffer, and now wants to copy stuff to the gpu.
	vkUnmapMemory(vk.device, n->mem.memory);

	//create the hardware buffer
	if (n->retbuf)
		retbuf = n->retbuf;
	else
	{
		VkBufferCreateInfo bufinf = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

		bufinf.flags = 0;
		bufinf.size = n->size;
		bufinf.usage = n->usage;
		bufinf.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		bufinf.queueFamilyIndexCount = 0;
		bufinf.pQueueFamilyIndices = NULL;
		vkCreateBuffer(vk.device, &bufinf, vkallocationcb, &retbuf);
	}

	//sort out its memory
	{
		VkMemoryRequirements mem_reqs;
		vkGetBufferMemoryRequirements(vk.device, retbuf, &mem_reqs);
		if (!VK_AllocatePoolMemory(vk_find_memory_require(mem_reqs.memoryTypeBits, 0), mem_reqs.size, mem_reqs.alignment, mem))
		{
			VkMemoryAllocateInfo memAllocInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
			VkMemoryDedicatedAllocateInfoKHR khr_mdai = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO_KHR};

			//shouldn't really happen, but just in case...
			mem_reqs.size = max(1,mem_reqs.size);

			memAllocInfo.allocationSize = mem_reqs.size;
			memAllocInfo.memoryTypeIndex = vk_find_memory_require(mem_reqs.memoryTypeBits, 0);
			if (vk.khr_dedicated_allocation)
			{
				khr_mdai.buffer = retbuf;
				khr_mdai.pNext = memAllocInfo.pNext;
				memAllocInfo.pNext = &khr_mdai;
			}

			mem->pool = NULL;
			mem->offset = 0;
			mem->size = mem_reqs.size;
			mem->memory = VK_NULL_HANDLE;

			VkAssert(vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &mem->memory));
			DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)mem->memory, "VKBE_FinishStaging");
		}
		VkAssert(vkBindBufferMemory(vk.device, retbuf, mem->memory, mem->offset));
	}
	

	fence = VK_FencedBegin(VKBE_DoneBufferStaging, sizeof(*fence));
	fence->buf = n->buf;
	fence->mem = n->mem;

	//FIXME: barrier?

	//add the copy command
	{
		VkBufferCopy bcr = {0};
		bcr.srcOffset = 0;
		bcr.dstOffset = 0;
		bcr.size = n->size;
		vkCmdCopyBuffer(fence->fw.cbuf, n->buf, retbuf, 1, &bcr);
	}

	//FIXME: barrier?

	VK_FencedSubmit(fence);

	return retbuf;
}

void VKBE_GenBatchVBOs(vbo_t **vbochain, batch_t *firstbatch, batch_t *stopbatch)
{
	int maxvboelements;
	int maxvboverts;
	int vert = 0, idx = 0;
	batch_t *batch;
	vbo_t *vbo;
	int i, j;
	mesh_t *m;
	index_t *vboedata;
	qbyte *vbovdatastart, *vbovdata;
	struct stagingbuf vbuf, ebuf;
	vk_poolmem_t *poolmem;

	vbo = Z_Malloc(sizeof(*vbo));

	maxvboverts = 0;
	maxvboelements = 0;
	for(batch = firstbatch; batch != stopbatch; batch = batch->next)
	{
		for (i=0 ; i<batch->maxmeshes ; i++)
		{
			m = batch->mesh[i];
			maxvboelements += m->numindexes;
			maxvboverts += m->numvertexes;
		}
	}

	if (!maxvboverts || !maxvboelements)
		return;

	//determine array offsets.
	vbovdatastart = vbovdata = NULL;
	vbo->coord.vk.offs = vbovdata-vbovdatastart;		vbovdata += sizeof(vecV_t)*maxvboverts;
	vbo->texcoord.vk.offs = vbovdata-vbovdatastart;		vbovdata += sizeof(vec2_t)*maxvboverts;
	vbo->lmcoord[0].vk.offs = vbovdata-vbovdatastart;	vbovdata += sizeof(vec2_t)*maxvboverts;
	vbo->normals.vk.offs = vbovdata-vbovdatastart;		vbovdata += sizeof(vec3_t)*maxvboverts;
	vbo->svector.vk.offs = vbovdata-vbovdatastart;		vbovdata += sizeof(vec3_t)*maxvboverts;
	vbo->tvector.vk.offs = vbovdata-vbovdatastart;		vbovdata += sizeof(vec3_t)*maxvboverts;
	vbo->colours[0].vk.offs = vbovdata-vbovdatastart;	vbovdata += sizeof(vec4_t)*maxvboverts;

	vbovdatastart = vbovdata = VKBE_CreateStagingBuffer(&vbuf, vbovdata-vbovdatastart, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	vboedata = VKBE_CreateStagingBuffer(&ebuf, sizeof(*vboedata) * maxvboelements, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

	vbo->indicies.vk.offs = 0;

	for(batch = firstbatch; batch != stopbatch; batch = batch->next)
	{
		batch->vbo = vbo;
		for (j=0 ; j<batch->maxmeshes ; j++)
		{
			m = batch->mesh[j];
			m->vbofirstvert = vert;

			if (m->xyz_array)
				memcpy(vbovdata + vbo->coord.vk.offs		+ vert*sizeof(vecV_t), m->xyz_array,		sizeof(vecV_t)*m->numvertexes);
			if (m->st_array)
				memcpy(vbovdata + vbo->texcoord.vk.offs		+ vert*sizeof(vec2_t), m->st_array,			sizeof(vec2_t)*m->numvertexes);
			if (m->lmst_array[0])
				memcpy(vbovdata + vbo->lmcoord[0].vk.offs	+ vert*sizeof(vec2_t), m->lmst_array[0],	sizeof(vec2_t)*m->numvertexes);
			if (m->normals_array)
				memcpy(vbovdata + vbo->normals.vk.offs		+ vert*sizeof(vec3_t), m->normals_array,	sizeof(vec3_t)*m->numvertexes);
			if (m->snormals_array)
				memcpy(vbovdata + vbo->svector.vk.offs		+ vert*sizeof(vec3_t), m->snormals_array,	sizeof(vec3_t)*m->numvertexes);
			if (m->tnormals_array)
				memcpy(vbovdata + vbo->tvector.vk.offs		+ vert*sizeof(vec3_t), m->tnormals_array,	sizeof(vec3_t)*m->numvertexes);
			if (m->colors4f_array[0])
				memcpy(vbovdata + vbo->colours[0].vk.offs	+ vert*sizeof(vec4_t), m->colors4f_array[0],sizeof(vec4_t)*m->numvertexes);

			m->vbofirstelement = idx;
			for (i = 0; i < m->numindexes; i++)
			{
				*vboedata++ = vert + m->indexes[i];
			}
			idx += m->numindexes;
			vert += m->numvertexes;
		}
	}

	vbo->vbomem = poolmem = Z_Malloc(sizeof(*poolmem));
	vbo->coord.vk.buff = 
	vbo->texcoord.vk.buff = 
	vbo->lmcoord[0].vk.buff = 
	vbo->normals.vk.buff = 
	vbo->svector.vk.buff = 
	vbo->tvector.vk.buff = 
	vbo->colours[0].vk.buff = VKBE_FinishStaging(&vbuf, poolmem);

	vbo->ebomem = poolmem = Z_Malloc(sizeof(*poolmem));
	vbo->indicies.vk.buff = VKBE_FinishStaging(&ebuf, poolmem);
	vbo->indicies.vk.offs = 0;

	vbo->indexcount = maxvboelements;
	vbo->vertcount = maxvboverts;

	vbo->next = *vbochain;
	*vbochain = vbo;
}

void VKBE_GenBrushModelVBO(model_t *mod)
{
	unsigned int vcount, cvcount;

	batch_t *batch, *fbatch;
	int sortid;
	int i;

	fbatch = NULL;
	vcount = 0;
	for (sortid = 0; sortid < SHADER_SORT_COUNT; sortid++)
	{
		if (!mod->batches[sortid])
			continue;

		for (fbatch = batch = mod->batches[sortid]; batch != NULL; batch = batch->next)
		{
			for (i = 0, cvcount = 0; i < batch->maxmeshes; i++)
				cvcount += batch->mesh[i]->numvertexes;

			if (vcount + cvcount > MAX_INDICIES)
			{
				VKBE_GenBatchVBOs(&mod->vbos, fbatch, batch);
				fbatch = batch;
				vcount = 0;
			}

			vcount += cvcount;
		}

		VKBE_GenBatchVBOs(&mod->vbos, fbatch, batch);
	}
}

struct vkbe_clearvbo
{
	struct vk_frameend fe;
	vbo_t *vbo;
};
static void VKBE_SafeClearVBO(void *vboptr)
{
	vbo_t *vbo = *(vbo_t**)vboptr;

	if (vbo->indicies.vk.buff)
	{
		vkDestroyBuffer(vk.device, vbo->indicies.vk.buff, vkallocationcb);
		VK_ReleasePoolMemory(vbo->ebomem);
		BZ_Free(vbo->ebomem);
	}

	if (vbo->coord.vk.buff)
	{
		vkDestroyBuffer(vk.device, vbo->coord.vk.buff, vkallocationcb);
		VK_ReleasePoolMemory(vbo->vbomem);
		BZ_Free(vbo->vbomem);
	}

	BZ_Free(vbo);
}
/*Wipes a vbo*/
void VKBE_ClearVBO(vbo_t *vbo, qboolean dataonly)
{
	if (dataonly)
	{
		//create one for the safe callback to clear.
		vbo_t *nvbo = BZ_Malloc(sizeof(*vbo));
		nvbo->indicies = vbo->indicies;
		nvbo->coord = vbo->coord;

		//scrub it now
		memset(&vbo->indicies, 0, sizeof(vbo->indicies));
		memset(&vbo->coord, 0, sizeof(vbo->coord));
		vbo = nvbo;
	}
	VK_AtFrameEnd(VKBE_SafeClearVBO, &vbo, sizeof(vbo));
}

void VK_UploadLightmap(lightmapinfo_t *lm)
{
	extern cvar_t r_lightmap_nearest;
	struct pendingtextureinfo mips;
	image_t *tex;

	lm->modified = false;
	if (!TEXVALID(lm->lightmap_texture))
	{
		lm->lightmap_texture = Image_CreateTexture("***lightmap***", NULL, (r_lightmap_nearest.ival?IF_NEAREST:IF_LINEAR));
		if (!lm->lightmap_texture)
			return;
	}
	tex = lm->lightmap_texture;

	if (0)//vk.frame && tex->vkimage)
	{	//the inline streaming path.
		//the double-copy sucks but at least ensures that the dma copies stuff from THIS frame and not some of the next one too.
		int *data;
		VkBufferImageCopy bic;
		VkBuffer buf;
		//size_t x = 0, w = lm->width;
		size_t x = lm->rectchange.l, w = lm->rectchange.r - lm->rectchange.l;
		size_t y = lm->rectchange.t, h = lm->rectchange.b - lm->rectchange.t, i;

		data = VKBE_AllocateStreamingSpace(DB_STAGING, w * h * 4, &buf, &bic.bufferOffset);
		bic.bufferRowLength = w;
		bic.bufferImageHeight = h;
		bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		bic.imageSubresource.mipLevel = 0;
		bic.imageSubresource.baseArrayLayer = 0;
		bic.imageSubresource.layerCount = 1;
		bic.imageOffset.x = x;
		bic.imageOffset.y = y;
		bic.imageOffset.z = 0;
		bic.imageExtent.width = w;
		bic.imageExtent.height = h;
		bic.imageExtent.depth = 1;

		if (w == lm->width)	//can just copy the lot in a single call.
			memcpy(data, lm->lightmaps + 4*(y * lm->width), w*h*4);
		else
		{	//there's unused data on each row, oh well.
			for (i = 0; i < h; i++)
				memcpy(data + i * w, lm->lightmaps + 4*((y+i) * lm->width + x), w*4);
		}
		vkCmdCopyBufferToImage(vk.rendertarg->cbuf, buf, tex->vkimage->image, tex->vkimage->layout, 1, &bic);
	}
	else
	{	//the slow out-of-frame generic path.
		mips.extrafree = NULL;
		mips.type = PTI_2D;
		mips.mip[0].data = lm->lightmaps;
		mips.mip[0].needfree = false;
		mips.mip[0].width = lm->width;
		mips.mip[0].height = lm->height;
		mips.mip[0].depth = 1;
		switch(lm->fmt)
		{
		default:
		case PTI_A2BGR10:
		case PTI_E5BGR9:
		case PTI_RGBA16F:
		case PTI_RGBA32F:
		case PTI_L8:
			mips.encoding = lm->fmt;
			break;
		case PTI_BGRA8:
			mips.encoding = PTI_BGRX8;
			break;
		case TF_BGR24:	//shouldn't happen
			mips.encoding = PTI_R8;
			break;
		}
		mips.mipcount = 1;
		VK_LoadTextureMips(tex, &mips);
		tex->status = TEX_LOADED;
		tex->width = lm->width;
		tex->height = lm->height;
	}

	memset(lm->dirtyblocks, 0, sizeof(lm->dirtyblocks));
	//invert the size so we're not always updating the entire thing.
	lm->rectchange.l = lm->width;
	lm->rectchange.t = lm->height;
	lm->rectchange.r = 0;
	lm->rectchange.b = 0;
	lm->modified = false;
}
//per-frame dynamic lightmap updates (r_dynamic, lightstyles). only the changed parts are copied, via this frame's
//staging memory and one small command buffer that's submitted ahead of the frame's own (copies aren't allowed inside
//the render pass we're in when this gets called). a flickering light can change hundreds of lightmaps at once, and the gpu
//has to finish whatever it's doing at each barrier, so they all share the same two.
static struct
{
	struct
	{
		VkImage image;
		VkBuffer buf;
		unsigned int first, count;	//regions
	} *maps;
	size_t nummaps, maxmaps;
	VkBufferImageCopy *regions;
	size_t numregions, maxregions;
	VkImageMemoryBarrier *barriers;
	size_t maxbarriers;
} lmstream;
//budget is how many bytes it may still send this frame. when that runs out, it stays modified and the rest gets sent next time.
static qboolean VK_StreamLightmap(lightmapinfo_t *lm, size_t *budget)
{
	vk_image_t *img;
	VkBufferImageCopy *bic;
	unsigned int regions = 0, r, n, prev;
	const unsigned int maxregions = 1024;
	VkBuffer buf;
	VkDeviceSize offset;
	qbyte *data;
	size_t x, y, w, h, i, pb, rowbytes, datasize = 0, cols, rows, texels = 0, rowtexels;
	qboolean partial = false;
	struct dynbuffer *db;

	if (!vk.frame || lm->external || !TEXVALID(lm->lightmap_texture))
		return false;
	img = lm->lightmap_texture->vkimage;
	if (!img || !img->image || img->width != lm->width || img->height != lm->height || img->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
		return false;	//not created yet (or reformatted). let the slow path (re)create it.
	pb = lm->pixbytes;
	if (!pb || lm->rectchange.r <= lm->rectchange.l || lm->rectchange.b <= lm->rectchange.t)
		return false;
	{	//the image must store texels exactly as the lightmap does (eg: 24bit lightmaps get converted, so leave those to the slow path).
		unsigned int bb, bw, bh, bd;
		Image_BlockSizeForEncoding(img->encoding, &bb, &bw, &bh, &bd);
		if (bb != pb || bw != 1 || bh != 1 || bd != 1)
			return false;
	}

	if (lmstream.numregions + maxregions > lmstream.maxregions)
	{
		lmstream.maxregions = lmstream.maxregions*2 + maxregions;
		lmstream.regions = BZ_Realloc(lmstream.regions, sizeof(*lmstream.regions)*lmstream.maxregions);
	}
	bic = lmstream.regions + lmstream.numregions;

	//find which parts of it need to be sent. flickering lights tend to change little bits all over the place.
	cols = min(countof(lm->dirtyblocks), (lm->width+LMDIRTY_SIZE-1)/LMDIRTY_SIZE);
	rows = min(countof(lm->dirtyblocks), (lm->height+LMDIRTY_SIZE-1)/LMDIRTY_SIZE);
	for (y = lm->rectchange.t/LMDIRTY_SIZE; y < rows; y++)
	{
		for (x = 0, rowtexels = 0, n = 0; x < cols; x++)
			if (lm->dirtyblocks[y][x>>5] & (1u<<(x&31)))
			{
				if (!x || !(lm->dirtyblocks[y][(x-1)>>5] & (1u<<((x-1)&31))))
					n++;
				rowtexels += LMDIRTY_SIZE*LMDIRTY_SIZE;
			}
		if (!rowtexels)
			continue;
		if (regions && (regions+n > maxregions || (texels+rowtexels)*pb > *budget))
		{	//enough for now.
			partial = true;
			break;
		}
		texels += rowtexels;
		prev = regions;
		for (x = 0; x < cols; x++)
		{
			if (!(lm->dirtyblocks[y][x>>5] & (1u<<(x&31))))
			{
				if (!lm->dirtyblocks[y][x>>5])
					x |= 31;
				continue;
			}
			for (w = x+1; w < cols && (lm->dirtyblocks[y][w>>5] & (1u<<(w&31))); w++)
				;
			//extend one from the row above, if there's a match
			for (n = 0; n < prev; n++)
				if (bic[n].imageOffset.x == x*LMDIRTY_SIZE && bic[n].imageExtent.width == (w-x)*LMDIRTY_SIZE && bic[n].imageOffset.y+bic[n].imageExtent.height == y*LMDIRTY_SIZE)
					break;
			if (n < prev)
				bic[n].imageExtent.height += LMDIRTY_SIZE;
			else
			{
				bic[regions].imageOffset.x = x*LMDIRTY_SIZE;
				bic[regions].imageOffset.y = y*LMDIRTY_SIZE;
				bic[regions].imageExtent.width = (w-x)*LMDIRTY_SIZE;
				bic[regions].imageExtent.height = LMDIRTY_SIZE;
				regions++;
			}
			x = w;
		}
	}
	if (!regions)
	{	//don't know, so send the lot.
		bic[0].imageOffset.x = lm->rectchange.l;
		bic[0].imageOffset.y = lm->rectchange.t;
		bic[0].imageExtent.width = lm->rectchange.r - lm->rectchange.l;
		bic[0].imageExtent.height = lm->rectchange.b - lm->rectchange.t;
		regions = 1;
	}
	for (r = 0; r < regions; r++)
	{
		bic[r].imageExtent.width = min(bic[r].imageExtent.width, lm->width - bic[r].imageOffset.x);
		bic[r].imageExtent.height = min(bic[r].imageExtent.height, lm->height - bic[r].imageOffset.y);
		bic[r].imageExtent.depth = 1;
		bic[r].imageOffset.z = 0;
		bic[r].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		bic[r].imageSubresource.mipLevel = 0;
		bic[r].imageSubresource.baseArrayLayer = 0;
		bic[r].imageSubresource.layerCount = 1;
		bic[r].bufferOffset = datasize;
		bic[r].bufferRowLength = bic[r].imageExtent.width;
		bic[r].bufferImageHeight = bic[r].imageExtent.height;
		datasize += (bic[r].imageExtent.width*pb*bic[r].imageExtent.height + 15) & ~(size_t)15;	//keep later offsets aligned (copies need multiples of 4 and of the texel size)
	}

	//a worker might be changing more of it, so forget what we knew before copying it. anything that changes after that gets sent next time.
	if (partial)
	{	//y is the first row that still needs sending
		memset(lm->dirtyblocks, 0, sizeof(lm->dirtyblocks[0])*y);
		lm->rectchange.t = 0;
	}
	else
	{
		lm->modified = false;
		lm->rectchange.l = lm->width;
		lm->rectchange.t = lm->height;
		lm->rectchange.r = 0;
		lm->rectchange.b = 0;
		memset(lm->dirtyblocks, 0, sizeof(lm->dirtyblocks));
	}

	data = VKBE_AllocateStreamingSpace(DB_STAGING, datasize, &buf, &offset);
	for (r = 0; r < regions; r++)
	{
		x = bic[r].imageOffset.x;
		y = bic[r].imageOffset.y;
		h = bic[r].imageExtent.height;
		rowbytes = bic[r].imageExtent.width*pb;
		for (i = 0; i < h; i++)
			memcpy(data + bic[r].bufferOffset + i*rowbytes, lm->lightmaps + pb*((y+i)*lm->width + x), rowbytes);
		bic[r].bufferOffset += offset;
	}
	db = vk.dynbuf[DB_STAGING];
	if (db && !db->stagingcoherent)
	{	//this gets submitted before the frame's own flush.
		VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
		range.memory = db->stagingmemory;
		range.offset = 0;
		range.size = VK_WHOLE_SIZE;
		vkFlushMappedMemoryRanges(vk.device, 1, &range);
	}

	if (lmstream.nummaps == lmstream.maxmaps)
	{
		lmstream.maxmaps = lmstream.maxmaps*2 + 64;
		lmstream.maps = BZ_Realloc(lmstream.maps, sizeof(*lmstream.maps)*lmstream.maxmaps);
	}
	lmstream.maps[lmstream.nummaps].image = img->image;
	lmstream.maps[lmstream.nummaps].buf = buf;
	lmstream.maps[lmstream.nummaps].first = lmstream.numregions;
	lmstream.maps[lmstream.nummaps].count = regions;
	lmstream.nummaps++;
	lmstream.numregions += regions;

	*budget -= min(*budget, datasize);
	return true;
}
//sends everything that VK_StreamLightmap found.
static void VK_StreamLightmapsDone(void)
{
	struct vk_fencework *fw;
	size_t i;
	VkImageMemoryBarrier *b;
	if (!lmstream.nummaps)
		return;
	if (lmstream.maxbarriers < lmstream.nummaps)
	{
		lmstream.maxbarriers = lmstream.maxmaps;
		lmstream.barriers = BZ_Realloc(lmstream.barriers, sizeof(*lmstream.barriers)*lmstream.maxbarriers);
	}
	b = lmstream.barriers;
	memset(b, 0, sizeof(*b)*lmstream.nummaps);
	for (i = 0; i < lmstream.nummaps; i++)
	{
		b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		b[i].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
		b[i].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b[i].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		b[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b[i].image = lmstream.maps[i].image;
		b[i].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		b[i].subresourceRange.levelCount = 1;
		b[i].subresourceRange.layerCount = 1;
	}

	fw = VK_FencedBegin(NULL, 0);
	vkCmdPipelineBarrier(fw->cbuf, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, lmstream.nummaps, b);
	for (i = 0; i < lmstream.nummaps; i++)
		vkCmdCopyBufferToImage(fw->cbuf, lmstream.maps[i].buf, lmstream.maps[i].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, lmstream.maps[i].count, lmstream.regions + lmstream.maps[i].first);
	for (i = 0; i < lmstream.nummaps; i++)
	{
		b[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		b[i].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b[i].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	}
	vkCmdPipelineBarrier(fw->cbuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, lmstream.nummaps, b);
	VK_FencedSubmit(fw);
	lmstream.nummaps = lmstream.numregions = 0;
}

//how much lighting to send this frame. big updates (ad_tears has flickering lights that reach most of the map) get spread over about
//a twentieth of a second, as sending it all at once makes for one slow frame. small ones all go right away.
static size_t BE_LightmapBudget(void)
{
	static size_t budget;	//0 when the last update was all sent.
	static int budgetframe;
	size_t total = 0;
	int i, x, y;
	if (budget && budgetframe == cls.framecount)
		return 0;	//reflections get here too. once per frame is enough.
	if (budget && budgetframe == cls.framecount-1)
	{	//still sending. don't slow down as it runs out.
		budgetframe = cls.framecount;
		for (i = 0; i < numlightmaps; i++)
			if (lightmap[i] && lightmap[i]->modified)
				return budget;
		budget = 0;
		return ~(size_t)0;
	}
	for (i = 0; i < numlightmaps; i++)
	{
		lightmapinfo_t *lm = lightmap[i];
		if (!lm || !lm->modified)
			continue;
		for (y = lm->rectchange.t/LMDIRTY_SIZE; y < countof(lm->dirtyblocks) && y*LMDIRTY_SIZE < lm->rectchange.b; y++)
			for (x = 0; x < countof(lm->dirtyblocks[y]); x++)
			{
				unsigned int b = lm->dirtyblocks[y][x];
				for (; b; b &= b-1)
					total += LMDIRTY_SIZE*LMDIRTY_SIZE*lm->pixbytes;
			}
	}
	budget = total * bound(0.1, host_frametime/0.05, 1);
	budget = max(budget, 1024*1024);
	budgetframe = cls.framecount;
	return budget;
}

/*upload all lightmaps at the start to reduce lags*/
static void BE_UploadLightmaps(qboolean force)
{
	int i;
	size_t budget = ~(size_t)0;
	qboolean unfinished = false;
#ifdef MULTITHREAD
	extern int webo_blocklightmapupdates;
	if (!force)
	{
		if (webo_blocklightmapupdates == 3)
			return;	//a worker might still be changing them. see GLBE_UpdateLightmaps
		if (webo_blocklightmapupdates & 1)	//(otherwise they're only relit as they get drawn)
			budget = BE_LightmapBudget();
	}
#endif

	for (i = 0; i < numlightmaps; i++)
	{
		if (!lightmap[i])
			continue;

		if (force && !lightmap[i]->external)
		{
			lightmap[i]->rectchange.l = 0;
			lightmap[i]->rectchange.t = 0;
			lightmap[i]->rectchange.r = lightmap[i]->width;
			lightmap[i]->rectchange.b = lightmap[i]->height;
			lightmap[i]->modified = true;
		}

		if (lightmap[i]->modified)
		{
			if (!budget)
				unfinished = true;
			else if (force || !VK_StreamLightmap(lightmap[i], &budget))
				VK_UploadLightmap(lightmap[i]);
			else if (lightmap[i]->modified)
			{	//only sent some of it
				unfinished = true;
				budget = 0;
			}
		}
	}
#ifdef MULTITHREAD
	if (!force && !unfinished)
		webo_blocklightmapupdates |= 2;	//(until then, no new relighting can start)
#endif
	VK_StreamLightmapsDone();
}

void VKBE_UploadAllLightmaps(void)
{
	BE_UploadLightmaps(true);
}

qboolean VKBE_LightCullModel(vec3_t org, model_t *model)
{
#ifdef RTLIGHTS
	if ((shaderstate.mode == BEM_LIGHT || shaderstate.mode == BEM_STENCIL || shaderstate.mode == BEM_DEPTHONLY))
	{
		float dist;
		vec3_t disp;
		if (model->type == mod_alias)
		{
			VectorSubtract(org, shaderstate.lightinfo, disp);
			dist = DotProduct(disp, disp);
			if (dist > model->radius*model->radius + shaderstate.lightinfo[3]*shaderstate.lightinfo[3])
				return true;
		}
		else
		{
			int i;

			for (i = 0; i < 3; i++)
			{
				if (shaderstate.lightinfo[i]-shaderstate.lightinfo[3] > org[i] + model->maxs[i])
					return true;
				if (shaderstate.lightinfo[i]+shaderstate.lightinfo[3] < org[i] + model->mins[i])
					return true;
			}
		}
	}
#endif
	return false;
}

batch_t *VKBE_GetTempBatch(void)
{
	if (shaderstate.wbatch >= shaderstate.maxwbatches)
	{
		shaderstate.wbatch++;
		return NULL;
	}
	return &shaderstate.wbatches[shaderstate.wbatch++];
}

static void VKBE_SetupLightCBuffer(dlight_t *dl, vec3_t colour, vec3_t axis[3])
{
#ifdef RTLIGHTS
	extern cvar_t gl_specular;
#endif
	vkcbuf_light_t *cbl = VKBE_AllocateStreamingSpace(DB_UBO, (sizeof(*cbl) + 0x0ff) & ~0xff, &shaderstate.ubo_light.buffer, &shaderstate.ubo_light.offset);
	shaderstate.ubo_light.range = sizeof(*cbl);

	if (!dl)
	{
		memset(cbl, 0, sizeof(*cbl));

		Vector4Set(shaderstate.lightinfo, 0, 0, 0, 0);
		return;
	}


	cbl->l_lightradius = dl->radius;

#ifdef RTLIGHTS
	if (shaderstate.curlmode & LSHADER_ORTHO)
	{
		float view[16];
		float proj[16];
		float xmin = -dl->radius;
		float ymin = -dl->radius;
		float znear = -dl->radius;
		float xmax = dl->radius;
		float ymax = dl->radius;
		float zfar = dl->radius;
		Matrix4x4_CM_Orthographic(proj, xmin, xmax, ymax, ymin, znear, zfar);
		Matrix4x4_CM_ModelViewMatrixFromAxis(view, axis[0], axis[2], axis[1], dl->origin);
		Matrix4_Multiply(proj, view, cbl->l_cubematrix);
//		Matrix4x4_CM_LightMatrixFromAxis(cbl->l_cubematrix, axis[0], axis[1], axis[2], dl->origin);
	}
	else if (shaderstate.curlmode & LSHADER_SPOT)
	{
		float view[16];
		float proj[16];
		extern cvar_t r_shadow_shadowmapping_nearclip;
		Matrix4x4_CM_Projection_Far(proj, dl->fov, dl->fov, dl->nearclip?dl->nearclip:r_shadow_shadowmapping_nearclip.value, dl->radius, false);
		Matrix4x4_CM_ModelViewMatrixFromAxis(view, axis[0], axis[1], axis[2], dl->origin);
		Matrix4_Multiply(proj, view, cbl->l_cubematrix);
	}
	else
#endif
		Matrix4x4_CM_LightMatrixFromAxis(cbl->l_cubematrix, axis[0], axis[1], axis[2], dl->origin);
	VectorCopy(dl->origin, cbl->l_lightposition);
	cbl->padl1 = 0;
	VectorCopy(colour, cbl->l_colour);
#ifdef RTLIGHTS
	VectorCopy(dl->lightcolourscales, cbl->l_lightcolourscale);
	cbl->l_lightcolourscale[0] = dl->lightcolourscales[0];
	cbl->l_lightcolourscale[1] = dl->lightcolourscales[1];
	cbl->l_lightcolourscale[2] = dl->lightcolourscales[2] * gl_specular.value;
#endif
	cbl->l_lightradius = dl->radius;
	Vector4Copy(shaderstate.lightshadowmapproj, cbl->l_shadowmapproj);
	Vector2Copy(shaderstate.lightshadowmapscale, cbl->l_shadowmapscale);

	VectorCopy(dl->origin, shaderstate.lightinfo);
	shaderstate.lightinfo[3] = dl->radius;
}


//also updates the entity constant buffer
//r_fog_lit_debug 3 bookkeeping: why the grid wasn't used, counted between reports.
static struct
{
	int frames, subviews, offdraws;
	qboolean inscene;	//between the main view's fog setup and the end of its world drawing
	int noworld, nodensity, underwater, projection, setupfail;
	int movercols, movershadows;
} volfogdbg;

static void BE_RotateForEntity (const entity_t *fte_restrict e, const model_t *fte_restrict mod)
{
	int i;
	float modelmatrix[16];
	float *m = modelmatrix;
	float *proj;
	vkcbuf_entity_t *fte_restrict cbe = &shaderstate.ubo_entity_cpu;	//built here, then copied to the gpu at the end.

	shaderstate.curentity = e;

	if (e->flags & RF_DEPTHHACK)
		proj = r_refdef.m_projection_view;
	else
		proj = r_refdef.m_projection_std;

	if ((e->flags & RF_WEAPONMODEL) && r_refdef.playerview->viewentity > 0)
	{
		float em[16];
		float vm[16];

		if (e->flags & RF_WEAPONMODELNOBOB)
		{
			vm[0] = r_refdef.weaponmatrix[0][0];
			vm[1] = r_refdef.weaponmatrix[0][1];
			vm[2] = r_refdef.weaponmatrix[0][2];
			vm[3] = 0;

			vm[4] = r_refdef.weaponmatrix[1][0];
			vm[5] = r_refdef.weaponmatrix[1][1];
			vm[6] = r_refdef.weaponmatrix[1][2];
			vm[7] = 0;

			vm[8]  = r_refdef.weaponmatrix[2][0];
			vm[9]  = r_refdef.weaponmatrix[2][1];
			vm[10] = r_refdef.weaponmatrix[2][2];
			vm[11] = 0;

			vm[12] = r_refdef.weaponmatrix[3][0];
			vm[13] = r_refdef.weaponmatrix[3][1];
			vm[14] = r_refdef.weaponmatrix[3][2];
			vm[15] = 1;
		}
		else
		{
			vm[0] = r_refdef.weaponmatrix_bob[0][0];
			vm[1] = r_refdef.weaponmatrix_bob[0][1];
			vm[2] = r_refdef.weaponmatrix_bob[0][2];
			vm[3] = 0;

			vm[4] = r_refdef.weaponmatrix_bob[1][0];
			vm[5] = r_refdef.weaponmatrix_bob[1][1];
			vm[6] = r_refdef.weaponmatrix_bob[1][2];
			vm[7] = 0;

			vm[8] = r_refdef.weaponmatrix_bob[2][0];
			vm[9] = r_refdef.weaponmatrix_bob[2][1];
			vm[10] = r_refdef.weaponmatrix_bob[2][2];
			vm[11] = 0;

			vm[12] = r_refdef.weaponmatrix_bob[3][0];
			vm[13] = r_refdef.weaponmatrix_bob[3][1];
			vm[14] = r_refdef.weaponmatrix_bob[3][2];
			vm[15] = 1;
		}

		em[0] = e->axis[0][0];
		em[1] = e->axis[0][1];
		em[2] = e->axis[0][2];
		em[3] = 0;

		em[4] = e->axis[1][0];
		em[5] = e->axis[1][1];
		em[6] = e->axis[1][2];
		em[7] = 0;

		em[8] = e->axis[2][0];
		em[9] = e->axis[2][1];
		em[10] = e->axis[2][2];
		em[11] = 0;

		em[12] = e->origin[0];
		em[13] = e->origin[1];
		em[14] = e->origin[2];
		em[15] = 1;

		Matrix4_Multiply(vm, em, m);
	}
	else
	{
		m[0] = e->axis[0][0];
		m[1] = e->axis[0][1];
		m[2] = e->axis[0][2];
		m[3] = 0;

		m[4] = e->axis[1][0];
		m[5] = e->axis[1][1];
		m[6] = e->axis[1][2];
		m[7] = 0;

		m[8] = e->axis[2][0];
		m[9] = e->axis[2][1];
		m[10] = e->axis[2][2];
		m[11] = 0;

		m[12] = e->origin[0];
		m[13] = e->origin[1];
		m[14] = e->origin[2];
		m[15] = 1;
	}

	if (e->scale != 1 && e->scale != 0)	//hexen 2 stuff
	{
#ifdef HEXEN2
		float z;
		float escale;
		escale = e->scale;
		switch(e->drawflags&SCALE_TYPE_MASK)
		{
		default:
		case SCALE_TYPE_UNIFORM:
			VectorScale((m+0), escale, (m+0));
			VectorScale((m+4), escale, (m+4));
			VectorScale((m+8), escale, (m+8));
			break;
		case SCALE_TYPE_XYONLY:
			VectorScale((m+0), escale, (m+0));
			VectorScale((m+4), escale, (m+4));
			break;
		case SCALE_TYPE_ZONLY:
			VectorScale((m+8), escale, (m+8));
			break;
		}
		if (mod && (e->drawflags&SCALE_TYPE_MASK) != SCALE_TYPE_XYONLY)
		{
			switch(e->drawflags&SCALE_ORIGIN_MASK)
			{
			case SCALE_ORIGIN_CENTER:
				z = ((mod->maxs[2] + mod->mins[2]) * (1-escale))/2;
				VectorMA((m+12), z, e->axis[2], (m+12));
				break;
			case SCALE_ORIGIN_BOTTOM:
				VectorMA((m+12), mod->mins[2]*(1-escale), e->axis[2], (m+12));
				break;
			case SCALE_ORIGIN_TOP:
				VectorMA((m+12), -mod->maxs[2], e->axis[2], (m+12));
				break;
			}
		}
#else
		VectorScale((m+0), e->scale, (m+0));
		VectorScale((m+4), e->scale, (m+4));
		VectorScale((m+8), e->scale, (m+8));
#endif
	}
	else if (mod && !strcmp(mod->name, "progs/eyes.mdl"))
	{
		/*resize eyes, to make them easier to see*/
		m[14] -= (22 + 8);
		VectorScale((m+0), 2, (m+0));
		VectorScale((m+4), 2, (m+4));
		VectorScale((m+8), 2, (m+8));
	}
	if (mod && !ruleset_allow_larger_models.ival && mod->clampscale != 1)
	{	//possibly this should be on a per-frame basis, but that's a real pain to do
		Con_DPrintf("Rescaling %s by %f\n", mod->name, mod->clampscale);
		VectorScale((m+0), mod->clampscale, (m+0));
		VectorScale((m+4), mod->clampscale, (m+4));
		VectorScale((m+8), mod->clampscale, (m+8));
	}

	{
		float modelview[16];
		Matrix4_Multiply(r_refdef.m_view, m, modelview);
		Matrix4_Multiply(proj, modelview, cbe->m_modelviewproj);
	}
	memcpy(cbe->m_model, m, sizeof(cbe->m_model));
	Matrix4_Invert(modelmatrix, cbe->m_modelinv);
	Matrix4x4_CM_Transform3(cbe->m_modelinv, r_origin, cbe->e_eyepos);

	cbe->e_time = shaderstate.curtime = r_refdef.time - shaderstate.curentity->shaderTime;

	VectorCopy(e->light_avg, cbe->e_light_ambient);	cbe->pad1 = 0;
	VectorCopy(e->light_dir, cbe->e_light_dir);		cbe->pad2 = 0;
	VectorCopy(e->light_range, cbe->e_light_mul);	cbe->pad3 = 0;

	for (i = 0; i < MAXRLIGHTMAPS ; i++)
	{
		//FIXME: this is fucked, the batch isn't known yet.
		#if 0
		extern cvar_t gl_overbright;
		unsigned char s = shaderstate.curbatch?shaderstate.curbatch->lmlightstyle[i]:0;
		float sc;
		if (s == 255)
		{
			if (i == 0)
			{
				if (shaderstate.curentity->model && shaderstate.curentity->model->engineflags & MDLF_NEEDOVERBRIGHT)
					sc = (1<<bound(0, gl_overbright.ival, 2)) * shaderstate.identitylighting;
				else
					sc = shaderstate.identitylighting;
				cbe->e_lmscale[i][0] = sc;
				cbe->e_lmscale[i][1] = sc;
				cbe->e_lmscale[i][2] = sc;
				cbe->e_lmscale[i][3] = 1;
				i++;
			}
			for (; i < MAXRLIGHTMAPS ; i++)
			{
				cbe->e_lmscale[i][0] = 0;
				cbe->e_lmscale[i][1] = 0;
				cbe->e_lmscale[i][2] = 0;
				cbe->e_lmscale[i][3] = 1;
			}
			break;
		}
		#else
		float sc = 1;
		#endif
		if (shaderstate.curentity->model && shaderstate.curentity->model->engineflags & MDLF_NEEDOVERBRIGHT)
			sc = (1<<bound(0, gl_overbright.ival, 2)) * shaderstate.identitylighting;
		else
			sc = shaderstate.identitylighting;
//		sc *= d_lightstylevalue[s]/256.0f;

		Vector4Set(cbe->e_lmscale[i], sc, sc, sc, 1);
		shaderstate.ubo_entity_lmbase = sc;
	}

	R_FetchPlayerColour(e->topcolour, cbe->e_uppercolour);		cbe->pad4 = 0;
	R_FetchPlayerColour(e->bottomcolour, cbe->e_lowercolour);	cbe->pad5 = 0;
	VectorCopy(e->glowmod, cbe->e_glowmod);						cbe->e_hdrglow = vk.hdr.glow;
	if (shaderstate.flags & BEF_FORCECOLOURMOD)
		Vector4Copy(e->shaderRGBAf, cbe->e_colourident);
	else
		Vector4Set(cbe->e_colourident, 1, 1, 1, e->shaderRGBAf[3]);

	VectorCopy(r_refdef.globalfog.colour, cbe->w_fogcolours);
	cbe->w_fogcolours[3] = r_refdef.globalfog.alpha;

	cbe->w_fogdensity = r_refdef.globalfog.density;
	cbe->w_fogdepthbias = r_refdef.globalfog.depthbias;
	{
		extern cvar_t r_fog_lit_debug;
		Vector2Set(cbe->pad7, (shaderstate.volfog_active && !r_refdef.recurse)?1:0, (r_fog_lit_debug.ival==3)?1:0);	//[1]: r_fog_lit_debug 3, show where each pixel reads the grid
		extern cvar_t r_fog_lit, r_fog_volumetric;
		if (r_fog_lit_debug.ival == 3 && volfogdbg.inscene && shaderstate.mode == BEM_STANDARD && !shaderstate.volfog_active && !r_refdef.recurse && r_refdef.globalfog.density && (r_fog_lit.ival || r_fog_volumetric.ival))
			volfogdbg.offdraws++;	//fogged, but the main view's grid is off
	}
	Vector4Copy(shaderstate.volfog_rect, cbe->w_volfogrect);
	Vector4Copy(shaderstate.volfog_slice, cbe->w_volfogslice);
	memcpy(cbe->w_water, r_water.trace, sizeof(cbe->w_water));

	memcpy(VKBE_AllocateStreamingSpace(DB_UBO, (sizeof(*cbe) + 0x0ff) & ~0xff, &shaderstate.ubo_entity.buffer, &shaderstate.ubo_entity.offset), cbe, sizeof(*cbe));
	shaderstate.ubo_entity.range = sizeof(*cbe);

	/*ndr = (e->flags & RF_DEPTHHACK)?0.333:1;
	if (ndr != shaderstate.rc.depthrange)
	{
		VkViewport viewport;
		shaderstate.rc.depthrange = ndr;

		viewport.x = r_refdef.pxrect.x;
		viewport.y = r_refdef.pxrect.y;
		viewport.width = r_refdef.pxrect.width;
		viewport.height = r_refdef.pxrect.height;
		viewport.minDepth = 0;
		viewport.maxDepth = ndr;
		vkCmdSetViewport(vk.rendertarg->cbuf, 0, 1, &viewport);
	}*/
}

void VKBE_SubmitBatch(batch_t *batch)
{
	shader_t *shader = batch->shader;
	unsigned int bf;
	shaderstate.nummeshes = batch->meshes - batch->firstmesh;
	if (!shaderstate.nummeshes)
		return;
	shaderstate.curbatch = batch;
	shaderstate.batchvbo = batch->vbo;
	shaderstate.meshlist = batch->mesh + batch->firstmesh;
	shaderstate.curshader = shader->remapto;
	bf = batch->flags | shaderstate.forcebeflags;
	if (shaderstate.curentity != batch->ent || shaderstate.flags != bf)
	{
		shaderstate.flags = bf;
		BE_RotateForEntity(batch->ent, batch->ent->model);
		shaderstate.curtime = r_refdef.time - shaderstate.curentity->shaderTime;
	}
	if (batch->skin)
		shaderstate.curtexnums = batch->skin;
	else if (shader->numdefaulttextures)
		shaderstate.curtexnums = shader->defaulttextures + ((int)(shader->defaulttextures_fps * shaderstate.curtime) % shader->numdefaulttextures);
	else
		shaderstate.curtexnums = shader->defaulttextures;

	BE_DrawMeshChain_Internal();
}

void VKBE_DrawMesh_List(shader_t *shader, int nummeshes, mesh_t **meshlist, vbo_t *vbo, texnums_t *texnums, unsigned int beflags)
{
	shaderstate.curbatch = &shaderstate.dummybatch;
	shaderstate.batchvbo = vbo;
	shaderstate.curshader = shader->remapto;
	if (texnums)
		shaderstate.curtexnums = texnums;
	else if (shader->numdefaulttextures)
		shaderstate.curtexnums = shader->defaulttextures + ((int)(shader->defaulttextures_fps * shaderstate.curtime) % shader->numdefaulttextures);
	else
		shaderstate.curtexnums = shader->defaulttextures;
	shaderstate.meshlist = meshlist;
	shaderstate.nummeshes = nummeshes;
	shaderstate.flags = beflags | shaderstate.forcebeflags;

	BE_DrawMeshChain_Internal();
}

void VKBE_DrawMesh_Single(shader_t *shader, mesh_t *meshchain, vbo_t *vbo, unsigned int beflags)
{
	shaderstate.curbatch = &shaderstate.dummybatch;
	shaderstate.batchvbo = vbo;
	shaderstate.curtime = realtime;
	shaderstate.curshader = shader->remapto;
	if (shader->numdefaulttextures)
		shaderstate.curtexnums = shader->defaulttextures + ((int)(shader->defaulttextures_fps * shaderstate.curtime) % shader->numdefaulttextures);
	else
		shaderstate.curtexnums = shader->defaulttextures;
	shaderstate.meshlist = &meshchain;
	shaderstate.nummeshes = 1;
	shaderstate.flags = beflags | shaderstate.forcebeflags;

	BE_DrawMeshChain_Internal();
}

void VKBE_RT_Destroy(struct vk_rendertarg *targ)
{
	if (targ->framebuffer)
	{
		vkDestroyFramebuffer(vk.device, targ->framebuffer, vkallocationcb);
		VK_DestroyVkTexture(&targ->depth);
		VK_DestroyVkTexture(&targ->colour);
	}
	memset(targ, 0, sizeof(*targ));
}


struct vkbe_rtpurge
{
	VkFramebuffer framebuffer;
	vk_image_t colour;
	vk_image_t mscolour;
	vk_image_t depth;
	unsigned int nummrt;
	vk_image_t mrtcolour[R_MAX_RENDERTARGETS-1];
};
static void VKBE_RT_Purge(void *ptr)
{
	struct vkbe_rtpurge *ctx = ptr;
	unsigned int m;
	vkDestroyFramebuffer(vk.device, ctx->framebuffer, vkallocationcb);
	VK_DestroyVkTexture(&ctx->depth);
	VK_DestroyVkTexture(&ctx->mscolour);
	VK_DestroyVkTexture(&ctx->colour);
	for (m = 0; m < ctx->nummrt; m++)
		VK_DestroyVkTexture(&ctx->mrtcolour[m]);
}
void VKBE_RT_Gen(struct vk_rendertarg *targ, vk_image_t *colour, uint32_t width, uint32_t height, qboolean clear, unsigned int flags)
{
	//sooooo much work...
	VkImageCreateInfo colour_imginfo = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	VkImageCreateInfo mscolour_imginfo;
	VkImageCreateInfo depth_imginfo;
	struct vkbe_rtpurge *purge;
	static VkClearValue clearvalues[3+R_MAX_RENDERTARGETS-1];	//colour, depth, mscolour|mrt...
	unsigned int nummrt = RP_MRTCOUNT(targ->rpassflags), m;

	if (colour)
	{	//override the width+height if we already have an image to draw to.
		width = colour->width;
		height = colour->height;
	}
	if (colour || (targ->rpassflags&RP_MULTISAMPLE) || nummrt >= R_MAX_RENDERTARGETS)
	{	//mrt is only supported for our own single-sampled targets.
		targ->rpassflags &= ~RP_MRT_MASK;
		nummrt = 0;
	}

	if (colour)
		targ->rpassflags &= ~RP_SAMPLED;	//external images (vr) manage their own layouts.
	else
		targ->rpassflags |= RP_SAMPLED;

	targ->restartinfo.clearValueCount = 3+nummrt;	//attachment indexes: colour, depth, mscolour (msaa only), then mrt (non-msaa only, so starting at 2)
	targ->depthcleared = true;	//will be once its activated.

	if (targ->width == width && targ->height == height && targ->q_colour.flags == flags && (targ->externalimage || !width || targ->colour.vkformat == VK_RenderTargetFormat(targ->rpassflags)) && (!(targ->rpassflags&RP_MULTISAMPLE))==(targ->mscolour.image==VK_NULL_HANDLE) && targ->nummrt == nummrt)
	{
		if ((colour && colour->image == targ->colour.image) || (!colour && !targ->externalimage))
		{
			if (width == 0 || height == 0)
				targ->restartinfo.renderPass = VK_NULL_HANDLE;	//illegal combination used for destruction.
			else if (clear || targ->firstuse)
				targ->restartinfo.renderPass = VK_GetRenderPass(RP_FULLCLEAR|targ->rpassflags);
			else
				targ->restartinfo.renderPass = VK_GetRenderPass(RP_DEPTHCLEAR|targ->rpassflags);	//don't care
			return;	//no work to do.
		}
	}

	if (targ->framebuffer || targ->externalimage)
	{	//schedule the old one to be destroyed at the end of the current frame. DIE OLD ONE, DIE!
		purge = VK_AtFrameEnd(VKBE_RT_Purge, NULL, sizeof(*purge));
		purge->framebuffer = targ->framebuffer; 
		purge->colour = targ->colour;
		if (targ->externalimage)
			purge->colour.image = VK_NULL_HANDLE;
		purge->mscolour = targ->mscolour;
		purge->depth = targ->depth;
		purge->nummrt = targ->nummrt;
		for (m = 0; m < targ->nummrt; m++)
			purge->mrtcolour[m] = targ->mrtcolour[m];
		memset(&targ->colour, 0, sizeof(targ->colour));
		memset(&targ->mscolour, 0, sizeof(targ->mscolour));
		memset(&targ->depth, 0, sizeof(targ->depth));
		memset(targ->mrtcolour, 0, sizeof(targ->mrtcolour));
		targ->nummrt = 0;
		targ->framebuffer = VK_NULL_HANDLE;
	}

	targ->externalimage = !!colour;
	targ->q_colour.vkimage = &targ->colour;
	targ->q_depth.vkimage = &targ->depth;
	targ->q_colour.status = TEX_LOADED;
	targ->q_colour.width = width;
	targ->q_colour.height = height;
	targ->q_colour.flags = flags;

	targ->width = width;
	targ->height = height;

	if (width == 0 && height == 0)
	{
		targ->restartinfo.renderPass = VK_NULL_HANDLE;
		return;	//destroyed
	}
	if (targ->externalimage)
	{
		VkFormat old = vk.backbufformat;
		colour_imginfo.format = vk.backbufformat = colour->vkformat;
		targ->rpassflags |= RP_VR;
		targ->restartinfo.renderPass = VK_GetRenderPass(RP_FULLCLEAR|targ->rpassflags);

		vk.backbufformat = old;
	}
	else
	{
		targ->rpassflags &= ~RP_VR;
		targ->restartinfo.renderPass = VK_GetRenderPass(RP_FULLCLEAR|targ->rpassflags);

		colour_imginfo.format = VK_RenderTargetFormat(targ->rpassflags);
		targ->colour.vkformat = colour_imginfo.format;	//(vid_srgb and vid_hdr can change it)
	}
	colour_imginfo.flags = 0;
	colour_imginfo.imageType = VK_IMAGE_TYPE_2D;
	colour_imginfo.extent.width = width;
	colour_imginfo.extent.height = height;
	colour_imginfo.extent.depth = 1;
	colour_imginfo.mipLevels = 1;
	colour_imginfo.arrayLayers = 1;
	//colour buffer is always 1 sample. if multisampling then we have a hidden 'mscolour' image that is paired with the depth, resolving to the 'colour' image.
	colour_imginfo.samples = VK_SAMPLE_COUNT_1_BIT;
	colour_imginfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	//transfer bits are for blitting to/from script render targets (see VKBE_RT_CopyTexture).
	colour_imginfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	colour_imginfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	colour_imginfo.queueFamilyIndexCount = 0;
	colour_imginfo.pQueueFamilyIndices = NULL;
	colour_imginfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (targ->externalimage)
	{
		targ->colour.image = colour->image;
	}
	else
	{
		VkAssert(vkCreateImage(vk.device, &colour_imginfo, vkallocationcb, &targ->colour.image));
		DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)targ->colour.image, "RT Colour");
	}

	depth_imginfo = colour_imginfo;
	depth_imginfo.format = vk.depthformat;
	depth_imginfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	if (targ->rpassflags&RP_MULTISAMPLE)
	{
		mscolour_imginfo = colour_imginfo;
		depth_imginfo.samples = mscolour_imginfo.samples = vk.multisamplebits;
		VkAssert(vkCreateImage(vk.device, &mscolour_imginfo, vkallocationcb, &targ->mscolour.image));
		DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)targ->mscolour.image, "RT MS Colour");
		VK_AllocateBindImageMemory(&targ->mscolour, true);
	}
	VkAssert(vkCreateImage(vk.device, &depth_imginfo, vkallocationcb, &targ->depth.image));
	DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)targ->depth.image, "RT Depth");

	if (targ->externalimage)	//an external image is assumed to already have memory bound. don't allocate it elsewhere.
		memset(&targ->colour.mem, 0, sizeof(targ->colour.mem));
	else
		VK_AllocateBindImageMemory(&targ->colour, true);
	VK_AllocateBindImageMemory(&targ->depth, true);

	for (m = 0; m < nummrt; m++)
	{	//extra colour targets, identical to the main one.
		VkImageViewCreateInfo ivci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		VkAssert(vkCreateImage(vk.device, &colour_imginfo, vkallocationcb, &targ->mrtcolour[m].image));
		DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)targ->mrtcolour[m].image, "RT MRT Colour");
		VK_AllocateBindImageMemory(&targ->mrtcolour[m], true);
		ivci.image = targ->mrtcolour[m].image;
		ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		ivci.format = colour_imginfo.format;
		ivci.components.r = VK_COMPONENT_SWIZZLE_R;
		ivci.components.g = VK_COMPONENT_SWIZZLE_G;
		ivci.components.b = VK_COMPONENT_SWIZZLE_B;
		ivci.components.a = VK_COMPONENT_SWIZZLE_A;
		ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		ivci.subresourceRange.levelCount = 1;
		ivci.subresourceRange.layerCount = 1;
		VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &targ->mrtcolour[m].view));
		targ->mrtcolour[m].width = width;
		targ->mrtcolour[m].height = height;
		targ->mrtcolour[m].vkformat = colour_imginfo.format;
		targ->mrtcolour[m].layout = VK_IMAGE_LAYOUT_UNDEFINED;
	}
	targ->nummrt = nummrt;

	{
		VkImageViewCreateInfo ivci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		ivci.components.r = VK_COMPONENT_SWIZZLE_R;
		ivci.components.g = VK_COMPONENT_SWIZZLE_G;
		ivci.components.b = VK_COMPONENT_SWIZZLE_B;
		ivci.components.a = VK_COMPONENT_SWIZZLE_A;
		ivci.subresourceRange.baseMipLevel = 0;
		ivci.subresourceRange.levelCount = 1;
		ivci.subresourceRange.baseArrayLayer = 0;
		ivci.subresourceRange.layerCount = 1;
		ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		ivci.flags = 0;

		ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		ivci.format = colour_imginfo.format;
		ivci.image = targ->colour.image;
		VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &targ->colour.view));

		if (targ->rpassflags&RP_MULTISAMPLE)
		{
			ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			ivci.format = mscolour_imginfo.format;
			ivci.image = targ->mscolour.image;
			VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &targ->mscolour.view));
		}

		ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		ivci.format = depth_imginfo.format;
		ivci.image = targ->depth.image;
		VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &targ->depth.view));
	}

	{
		VkSamplerCreateInfo lmsampinfo = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
		lmsampinfo.minFilter = lmsampinfo.magFilter = (flags&IF_NEAREST)?VK_FILTER_NEAREST:VK_FILTER_LINEAR;
		lmsampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
		lmsampinfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		lmsampinfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		lmsampinfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		lmsampinfo.mipLodBias = 0.0;
		lmsampinfo.anisotropyEnable = VK_FALSE;
		lmsampinfo.maxAnisotropy = 1.0;
		lmsampinfo.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
		lmsampinfo.minLod = 0;
		lmsampinfo.maxLod = 0;
		lmsampinfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
		lmsampinfo.unnormalizedCoordinates = VK_FALSE;

		lmsampinfo.compareEnable = VK_FALSE;
		VK_CreateSamplerInfo(&lmsampinfo, &targ->colour);

		//depth here is read with plain sampler2D (eg: $refractiondepth in altwater), never shadow samplers, so no comparison mode.
		//nearest, because linear filtering of depth formats is optional.
		lmsampinfo.compareEnable = VK_FALSE;
		lmsampinfo.minFilter = lmsampinfo.magFilter = VK_FILTER_NEAREST;
		lmsampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		VK_CreateSamplerInfo(&lmsampinfo, &targ->depth);
	}

	targ->colour.layout = VK_IMAGE_LAYOUT_UNDEFINED;
	targ->mscolour.layout = VK_IMAGE_LAYOUT_UNDEFINED;
	targ->depth.layout = VK_IMAGE_LAYOUT_UNDEFINED;

	{
		VkFramebufferCreateInfo fbinfo = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
		VkImageView attachments[3+R_MAX_RENDERTARGETS-1] = {targ->colour.view, targ->depth.view, targ->mscolour.view};
		fbinfo.flags = 0;
		fbinfo.renderPass = targ->restartinfo.renderPass;
		fbinfo.attachmentCount = (targ->rpassflags&RP_MULTISAMPLE)?3:2;
		for (m = 0; m < nummrt; m++)	//mrt is never multisampled, so these follow depth.
			attachments[fbinfo.attachmentCount++] = targ->mrtcolour[m].view;
		fbinfo.pAttachments = attachments;
		fbinfo.width = width;
		fbinfo.height = height;
		fbinfo.layers = 1;
		VkAssert(vkCreateFramebuffer(vk.device, &fbinfo, vkallocationcb, &targ->framebuffer));
	}

	targ->restartinfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	targ->restartinfo.pNext = NULL;
	targ->restartinfo.framebuffer = targ->framebuffer;
	targ->restartinfo.renderArea.offset.x = 0;
	targ->restartinfo.renderArea.offset.y = 0;
	targ->restartinfo.renderArea.extent.width = width;
	targ->restartinfo.renderArea.extent.height = height;
	targ->restartinfo.pClearValues = clearvalues;
	clearvalues[1].depthStencil.depth = 1;
}

struct vkbe_rtpurge_cube
{
	vk_image_t colour;
	vk_image_t depth;
	struct
	{
		VkFramebuffer framebuffer;
		VkImageView iv[2];
	} face[6];
};
static void VKBE_RT_Purge_Cube(void *ptr)
{
	uint32_t f;
	struct vkbe_rtpurge_cube *ctx = ptr;
	for (f = 0; f < 6; f++)
	{
		vkDestroyFramebuffer(vk.device, ctx->face[f].framebuffer, vkallocationcb);
		vkDestroyImageView(vk.device, ctx->face[f].iv[0], vkallocationcb);
		vkDestroyImageView(vk.device, ctx->face[f].iv[1], vkallocationcb);
	}
	VK_DestroyVkTexture(&ctx->depth);
	VK_DestroyVkTexture(&ctx->colour);
}
//generate a cubemap-compatible 2d array, set up 6 render targets that render to their own views
void VKBE_RT_Gen_Cube(struct vk_rendertarg_cube *targ, uint32_t size, qboolean clear)
{
	VkImageCreateInfo colour_imginfo = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	VkImageCreateInfo depth_imginfo;
	struct vkbe_rtpurge_cube *purge;
	uint32_t f;
	static VkClearValue clearvalues[2];

	if (targ->size == size && !clear)
		return;	//no work to do.

	for (f = 0; f < 6; f++)
	{
		targ->face[f].rpassflags |= RP_SAMPLED;	//the cube gets sampled afterwards.
		if (clear)
			targ->face[f].restartinfo.renderPass = VK_GetRenderPass(RP_FULLCLEAR|targ->face[f].rpassflags);
		else
			targ->face[f].restartinfo.renderPass = VK_GetRenderPass(RP_DEPTHCLEAR|targ->face[f].rpassflags);	//don't care
		targ->face[f].restartinfo.clearValueCount = 2;
	}

	if (targ->size == size)
		return;	//no work to do.

	if (targ->size)
	{	//schedule the old one to be destroyed at the end of the current frame. DIE OLD ONE, DIE!
		purge = VK_AtFrameEnd(VKBE_RT_Purge_Cube, NULL, sizeof(*purge));
		for (f = 0; f < 6; f++)
		{
			purge->face[f].framebuffer = targ->face[f].framebuffer;
			targ->face[f].framebuffer = VK_NULL_HANDLE;
			purge->face[f].iv[0] = targ->face[f].colour.view;
			purge->face[f].iv[1] = targ->face[f].depth.view;
			targ->face[f].colour.view = VK_NULL_HANDLE;
			targ->face[f].depth.view = VK_NULL_HANDLE;
		}
		purge->colour = targ->colour;
		purge->depth = targ->depth;
		memset(&targ->colour, 0, sizeof(targ->colour));
		memset(&targ->depth, 0, sizeof(targ->depth));
	}

	targ->size = size;
	if (!size)
		return;

	targ->q_colour.vkimage = &targ->colour;
	targ->q_depth.vkimage = &targ->depth;

	colour_imginfo.format = vk.hdr.mode?vk.backbufformat:VK_FORMAT_R8G8B8A8_UNORM;
	colour_imginfo.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	colour_imginfo.imageType = VK_IMAGE_TYPE_2D;
	colour_imginfo.extent.width = size;
	colour_imginfo.extent.height = size;
	colour_imginfo.mipLevels = 1;
	colour_imginfo.arrayLayers = 6;
	colour_imginfo.samples = VK_SAMPLE_COUNT_1_BIT;
	colour_imginfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	colour_imginfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
	colour_imginfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	colour_imginfo.queueFamilyIndexCount = 0;
	colour_imginfo.pQueueFamilyIndices = NULL;
	colour_imginfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	VkAssert(vkCreateImage(vk.device, &colour_imginfo, vkallocationcb, &targ->colour.image));
	DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)targ->colour.image, "RT Cube Colour");

	depth_imginfo = colour_imginfo;
	depth_imginfo.format = vk.depthformat;
	depth_imginfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
	VkAssert(vkCreateImage(vk.device, &depth_imginfo, vkallocationcb, &targ->depth.image));
	DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)targ->depth.image, "RT Cube Depth");

	VK_AllocateBindImageMemory(&targ->colour, true);
	VK_AllocateBindImageMemory(&targ->depth, true);

//		set_image_layout(vk.frame->cbuf, targ->colour.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
//		set_image_layout(vk.frame->cbuf, targ->depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

	//public sampler
	{
		VkSamplerCreateInfo lmsampinfo = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
		lmsampinfo.minFilter = lmsampinfo.magFilter = VK_FILTER_LINEAR;
		lmsampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
		lmsampinfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		lmsampinfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		lmsampinfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		lmsampinfo.mipLodBias = 0.0;
		lmsampinfo.anisotropyEnable = VK_FALSE;
		lmsampinfo.maxAnisotropy = 1.0;
		lmsampinfo.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
		lmsampinfo.minLod = 0;
		lmsampinfo.maxLod = 0;
		lmsampinfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
		lmsampinfo.unnormalizedCoordinates = VK_FALSE;

		lmsampinfo.compareEnable = VK_FALSE;
		VkAssert(vkCreateSampler(vk.device, &lmsampinfo, NULL, &targ->colour.sampler));

		lmsampinfo.compareEnable = VK_FALSE;	//as for VKBE_RT_Gen.
		lmsampinfo.minFilter = lmsampinfo.magFilter = VK_FILTER_NEAREST;
		lmsampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		VkAssert(vkCreateSampler(vk.device, &lmsampinfo, NULL, &targ->depth.sampler));
	}

	//public cubemap views
	{
		VkImageViewCreateInfo ivci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		ivci.components.r = VK_COMPONENT_SWIZZLE_R;
		ivci.components.g = VK_COMPONENT_SWIZZLE_G;
		ivci.components.b = VK_COMPONENT_SWIZZLE_B;
		ivci.components.a = VK_COMPONENT_SWIZZLE_A;
		ivci.subresourceRange.baseMipLevel = 0;
		ivci.subresourceRange.levelCount = 1;
		ivci.subresourceRange.baseArrayLayer = 0;
		ivci.subresourceRange.layerCount = 6;
		ivci.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
		ivci.flags = 0;

		ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		ivci.format = colour_imginfo.format;
		ivci.image = targ->colour.image;
		VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &targ->colour.view));

		ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		ivci.format = depth_imginfo.format;
		ivci.image = targ->depth.image;
		VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &targ->depth.view));
	}

	for (f = 0; f < 6; f++)
	{
		targ->face[f].width = targ->face[f].height = size;

		//per-face view for the framebuffer
		{
			VkImageViewCreateInfo ivci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
			ivci.components.r = VK_COMPONENT_SWIZZLE_R;
			ivci.components.g = VK_COMPONENT_SWIZZLE_G;
			ivci.components.b = VK_COMPONENT_SWIZZLE_B;
			ivci.components.a = VK_COMPONENT_SWIZZLE_A;
			ivci.subresourceRange.baseMipLevel = 0;
			ivci.subresourceRange.levelCount = 1;
			ivci.subresourceRange.baseArrayLayer = f;
			ivci.subresourceRange.layerCount = 1;
			ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
			ivci.flags = 0;

			ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			ivci.format = colour_imginfo.format;
			ivci.image = targ->colour.image;
			VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &targ->face[f].colour.view));

			ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
			ivci.format = depth_imginfo.format;
			ivci.image = targ->depth.image;
			VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &targ->face[f].depth.view));
		}

		targ->colour.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		targ->depth.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;	//what RP_SAMPLED passes leave it in.

		{
			VkFramebufferCreateInfo fbinfo = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
			VkImageView attachments[2] = {targ->face[f].colour.view, targ->face[f].depth.view};
			fbinfo.flags = 0;
			fbinfo.renderPass = VK_GetRenderPass(RP_FULLCLEAR|targ->face[f].rpassflags);
			fbinfo.attachmentCount = countof(attachments);
			fbinfo.pAttachments = attachments;
			fbinfo.width = size;
			fbinfo.height = size;
			fbinfo.layers = 1;
			VkAssert(vkCreateFramebuffer(vk.device, &fbinfo, vkallocationcb, &targ->face[f].framebuffer));
		}

		targ->face[f].restartinfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
		targ->face[f].restartinfo.pNext = NULL;
		targ->face[f].restartinfo.framebuffer = targ->face[f].framebuffer;
		targ->face[f].restartinfo.renderArea.offset.x = 0;
		targ->face[f].restartinfo.renderArea.offset.y = 0;
		targ->face[f].restartinfo.renderArea.extent.width = size;
		targ->face[f].restartinfo.renderArea.extent.height = size;
		targ->face[f].restartinfo.pClearValues = clearvalues;
	}
	clearvalues[1].depthStencil.depth = 1;
}

//blits between a render target's colour buffer and a regular texture (for script-driven render targets).
//returns false if the formats don't allow it, in which case nothing is recorded.
static qboolean VKBE_RT_FormatCanBlit(VkFormat fmt, VkFormatFeatureFlags feature)
{	//called for every render-target copy, so remember the answers (core formats are all < 256).
	static VkPhysicalDevice cachedgpu;
	static VkFormatFeatureFlags cached[256];
	static qbyte known[256];
	VkFormatProperties props;
	if (fmt == VK_FORMAT_UNDEFINED)
		return false;
	if (cachedgpu != vk.gpu)
	{
		cachedgpu = vk.gpu;
		memset(known, 0, sizeof(known));
	}
	if ((unsigned)fmt < countof(cached))
	{
		if (!known[fmt])
		{
			vkGetPhysicalDeviceFormatProperties(vk.gpu, fmt, &props);
			cached[fmt] = props.optimalTilingFeatures;
			known[fmt] = true;
		}
		return (cached[fmt] & feature) == feature;
	}
	vkGetPhysicalDeviceFormatProperties(vk.gpu, fmt, &props);
	return (props.optimalTilingFeatures & feature) == feature;
}
static qboolean VKBE_RT_CopyTexture(VkCommandBuffer cbuf, struct vk_rendertarg *targ, VkImage rtimage, vk_image_t *tex, qboolean totexture)
{
	VkImageBlit blit;
	VkImageLayout rtlayout = (targ->rpassflags&RP_SAMPLED)?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;	//what our (non-multisampled) render passes leave it in.
	VkFilter filter;
	VkFormat rtformat = VK_RenderTargetFormat(targ->rpassflags);
	static VkFormat warnedformat;

	if (!tex || !tex->image || !tex->width || !tex->height)
		return false;
	if (!VKBE_RT_FormatCanBlit(tex->vkformat, totexture?VK_FORMAT_FEATURE_BLIT_DST_BIT:VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
		!VKBE_RT_FormatCanBlit(rtformat, totexture?VK_FORMAT_FEATURE_BLIT_SRC_BIT:VK_FORMAT_FEATURE_BLIT_DST_BIT))
	{
		if (warnedformat != tex->vkformat)
		{
			warnedformat = tex->vkformat;
			Con_Printf(CON_WARNING"Vulkan: render target format %i can't be blitted on this gpu\n", tex->vkformat);
		}
		return false;
	}

	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
	blit.srcOffsets[1].z = blit.dstOffsets[1].z = 1;

	if (totexture)
	{
		blit.srcOffsets[1].x = targ->width;
		blit.srcOffsets[1].y = targ->height;
		blit.dstOffsets[1].x = tex->width;
		blit.dstOffsets[1].y = tex->height;
		//linear filtering needs a format feature that not all formats have, and is pointless for a 1:1 copy.
		filter = (targ->width == tex->width && targ->height == tex->height)?VK_FILTER_NEAREST:VK_FILTER_LINEAR;

		set_image_layout(cbuf, rtimage, VK_IMAGE_ASPECT_COLOR_BIT,
				rtlayout,								VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,	VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,	VK_ACCESS_TRANSFER_READ_BIT,			VK_PIPELINE_STAGE_TRANSFER_BIT);
		set_image_layout(cbuf, tex->image, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_UNDEFINED,				VK_ACCESS_SHADER_READ_BIT,				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,	//we overwrite all of it.
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,	VK_ACCESS_TRANSFER_WRITE_BIT,			VK_PIPELINE_STAGE_TRANSFER_BIT);
		vkCmdBlitImage(cbuf, rtimage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tex->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, filter);
		set_image_layout(cbuf, tex->image, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,	VK_ACCESS_TRANSFER_WRITE_BIT,			VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_SHADER_READ_BIT,				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
		set_image_layout(cbuf, rtimage, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,	VK_ACCESS_TRANSFER_READ_BIT,			VK_PIPELINE_STAGE_TRANSFER_BIT,
				rtlayout,								VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,	VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
		tex->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	}
	else
	{
		VkImageLayout texlayout = tex->layout;
		if (texlayout == VK_IMAGE_LAYOUT_UNDEFINED)
			return false;	//nothing worth loading.
		blit.srcOffsets[1].x = tex->width;
		blit.srcOffsets[1].y = tex->height;
		blit.dstOffsets[1].x = targ->width;
		blit.dstOffsets[1].y = targ->height;
		filter = (targ->width == tex->width && targ->height == tex->height)?VK_FILTER_NEAREST:VK_FILTER_LINEAR;

		set_image_layout(cbuf, tex->image, VK_IMAGE_ASPECT_COLOR_BIT,
				texlayout,								VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,	VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,	VK_ACCESS_TRANSFER_READ_BIT,			VK_PIPELINE_STAGE_TRANSFER_BIT);
		set_image_layout(cbuf, rtimage, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_UNDEFINED,				0,										VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,	VK_ACCESS_TRANSFER_WRITE_BIT,			VK_PIPELINE_STAGE_TRANSFER_BIT);
		vkCmdBlitImage(cbuf, tex->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rtimage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, filter);
		set_image_layout(cbuf, rtimage, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,	VK_ACCESS_TRANSFER_WRITE_BIT,			VK_PIPELINE_STAGE_TRANSFER_BIT,
				rtlayout,								VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,	VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
		set_image_layout(cbuf, tex->image, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,	VK_ACCESS_TRANSFER_READ_BIT,			VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_SHADER_READ_BIT,				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
		tex->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	}
	return true;
}

static qboolean VKBE_RT_DepthFormatHasStencil(VkFormat fmt)
{
	return fmt == VK_FORMAT_D24_UNORM_S8_UINT || fmt == VK_FORMAT_D32_SFLOAT_S8_UINT || fmt == VK_FORMAT_D16_UNORM_S8_UINT;
}
//copies the render target's depth buffer into a depth texture (VF_RT_DEPTH). formats must match exactly, which VK_CreateTexture2DArray arranges for render-target depth textures.
static qboolean VKBE_RT_CopyDepth(VkCommandBuffer cbuf, struct vk_rendertarg *targ, vk_image_t *tex)
{
	VkImageCopy region;
	VkImageAspectFlags barrieraspect = VK_IMAGE_ASPECT_DEPTH_BIT;
	VkImageLayout rtlayout = (targ->rpassflags&RP_SAMPLED)?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;	//what the renderpass left it in
	static VkFormat warnedformat;
	if (!tex || !tex->image || tex->width != targ->width || tex->height != targ->height || (targ->rpassflags&RP_MULTISAMPLE))
		return false;
	if (tex->vkformat != vk.depthformat)
	{
		if (warnedformat != tex->vkformat)
		{
			warnedformat = tex->vkformat;
			Con_Printf(CON_WARNING"Vulkan: depth render target format %i doesn't match the depth buffer (%i)\n", tex->vkformat, vk.depthformat);
		}
		return false;
	}
	if (VKBE_RT_DepthFormatHasStencil(vk.depthformat))
		barrieraspect |= VK_IMAGE_ASPECT_STENCIL_BIT;

	memset(&region, 0, sizeof(region));
	region.srcSubresource.aspectMask = region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	region.srcSubresource.layerCount = region.dstSubresource.layerCount = 1;
	region.extent.width = targ->width;
	region.extent.height = targ->height;
	region.extent.depth = 1;

	set_image_layout(cbuf, targ->depth.image, barrieraspect,
			rtlayout,											VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,	VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,				VK_ACCESS_TRANSFER_READ_BIT,					VK_PIPELINE_STAGE_TRANSFER_BIT);
	set_image_layout(cbuf, tex->image, barrieraspect,
			VK_IMAGE_LAYOUT_UNDEFINED,							VK_ACCESS_SHADER_READ_BIT,						VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,				VK_ACCESS_TRANSFER_WRITE_BIT,					VK_PIPELINE_STAGE_TRANSFER_BIT);
	vkCmdCopyImage(cbuf, targ->depth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tex->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	set_image_layout(cbuf, tex->image, barrieraspect,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,				VK_ACCESS_TRANSFER_WRITE_BIT,					VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,			VK_ACCESS_SHADER_READ_BIT,						VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	set_image_layout(cbuf, targ->depth.image, barrieraspect,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,				VK_ACCESS_TRANSFER_READ_BIT,					VK_PIPELINE_STAGE_TRANSFER_BIT,
			rtlayout,											VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT,	VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	tex->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	return true;
}

static void BE_CopyWaterProbe(struct vk_rendertarg *rt, vk_image_t *image, vk_image_t *depth, int face);
void VKBE_RT_Begin(struct vk_rendertarg *targ)
{
	if (vk.rendertarg == targ)
		return;

	r_refdef.pxrect.x = 0;
	r_refdef.pxrect.y = 0;
	r_refdef.pxrect.width = targ->width;
	r_refdef.pxrect.height = targ->height;
	r_refdef.pxrect.maxheight = targ->height;

	vid.fbpwidth = targ->width;
	vid.fbpheight = targ->height;

#if 0
	targ->cbuf = vk.rendertarg->cbuf;
	if (vk.rendertarg)
		vkCmdEndRenderPass(vk.rendertarg->cbuf);
#else
	shaderstate.rc.activepipeline = VK_NULL_HANDLE;
	targ->cbuf = VK_AllocFrameCBuf();

	{
		VkCommandBufferBeginInfo begininf = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
		VkCommandBufferInheritanceInfo inh = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
		begininf.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | (targ->nested?0:VK_CBUF_SIMPLE);
		begininf.pInheritanceInfo = &inh;
		inh.renderPass = VK_NULL_HANDLE;	//unused
		inh.subpass = 0;					//unused
		inh.framebuffer = VK_NULL_HANDLE;	//unused
		inh.occlusionQueryEnable = VK_FALSE;
		inh.queryFlags = 0;
		inh.pipelineStatistics = 0;
		vkBeginCommandBuffer(targ->cbuf, &begininf);
		if (r_profile.ival)
			VK_Prof_BeginCBuf(targ->cbuf, (R_Prof_Current()>=0)?R_Prof_Current():R_Prof_Index("other"));
	}
#endif

	targ->mrtneedsclear = 0;
	if (targ->copytexture && targ->preloadtexture && !(targ->rpassflags&RP_MULTISAMPLE))
	{	//drawing on top of an existing texture. copy its contents in, then resume instead of clearing.
		if (VKBE_RT_CopyTexture(targ->cbuf, targ, targ->colour.image, targ->copytexture->vkimage, false))
		{
			unsigned int m;
			VkImageAspectFlags depthaspect = VK_IMAGE_ASPECT_DEPTH_BIT;
			if (VKBE_RT_DepthFormatHasStencil(vk.depthformat))
				depthaspect |= VK_IMAGE_ASPECT_STENCIL_BIT;	//layout transitions must cover both aspects of combined formats.
			set_image_layout(targ->cbuf, targ->depth.image, depthaspect,	//into whatever the RESUME pass expects.
					VK_IMAGE_LAYOUT_UNDEFINED,							0,												VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
					(targ->rpassflags&RP_SAMPLED)?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,	VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,	VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);
			for (m = 0; m < targ->nummrt; m++)
			{	//the pass will load these too, so they need to be in the right layout even if there's nothing to load.
				image_t *mt = targ->mrtcopytexture[m];
				if (!mt || !VKBE_RT_CopyTexture(targ->cbuf, targ, targ->mrtcolour[m].image, mt->vkimage, false))
				{
					set_image_layout(targ->cbuf, targ->mrtcolour[m].image, VK_IMAGE_ASPECT_COLOR_BIT,
							VK_IMAGE_LAYOUT_UNDEFINED,					0,										VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
							(targ->rpassflags&RP_SAMPLED)?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,	VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,	VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
					targ->mrtneedsclear |= 1u<<m;
				}
			}
			targ->restartinfo.renderPass = VK_GetRenderPass(RP_RESUME|targ->rpassflags);
			targ->restartinfo.clearValueCount = 0;
			targ->depthcleared = false;	//depth is garbage, needs clearing inside the pass.
		}
		targ->preloadtexture = false;
	}

	targ->prevtarg = vk.rendertarg;
	vk.rendertarg = targ;

	VKBE_SelectMode(shaderstate.mode);

	vkCmdBeginRenderPass(vk.rendertarg->cbuf, &targ->restartinfo, VK_SUBPASS_CONTENTS_INLINE);
	//future reuse shouldn't clear stuff
	if (targ->restartinfo.clearValueCount)
	{
		targ->depthcleared = true;
		targ->restartinfo.renderPass = VK_GetRenderPass(RP_RESUME|targ->rpassflags);
		targ->restartinfo.clearValueCount = 0;
	}

	{
		VkRect2D wrekt;
		VkViewport viewport;
		viewport.x = r_refdef.pxrect.x;
		viewport.y = r_refdef.pxrect.y;
		viewport.width = r_refdef.pxrect.width;
		viewport.height = r_refdef.pxrect.height;
		viewport.minDepth = 0;
		viewport.maxDepth = 1;
		vkCmdSetViewport(vk.rendertarg->cbuf, 0, 1, &viewport);
		wrekt.offset.x = viewport.x;
		wrekt.offset.y = viewport.y;
		wrekt.extent.width = viewport.width;
		wrekt.extent.height = viewport.height;
		vkCmdSetScissor(vk.rendertarg->cbuf, 0, 1, &wrekt);
	}
}

void VKBE_RT_End(struct vk_rendertarg *targ)
{
	if (R2D_Flush)
		R2D_Flush();

	vk.rendertarg = vk.rendertarg->prevtarg;

	vid.fbpwidth = vk.rendertarg->width;
	vid.fbpheight = vk.rendertarg->height;

#if 0
#else
	shaderstate.rc.activepipeline = VK_NULL_HANDLE;
	vkCmdEndRenderPass(targ->cbuf);
	if (targ->rpassflags&RP_SAMPLED)
	{	//our renderpasses have no external dependencies, so make the attachment writes visible to whatever samples them next (later submissions on this queue).
		VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
		mb.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT;
		vkCmdPipelineBarrier(targ->cbuf,
				VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
				0, 1, &mb, 0, NULL, 0, NULL);
	}
	if ((targ->rpassflags&RP_SAMPLED) || (targ->rpassflags&RP_MULTISAMPLE && !targ->externalimage))
		targ->colour.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;	//what the renderpass left it in, so descriptors say the right thing.
	if ((targ->rpassflags&RP_SAMPLED) && !(targ->rpassflags&RP_MULTISAMPLE))
		targ->depth.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	if (!(targ->rpassflags&RP_MULTISAMPLE))
	{
		unsigned int m;
		if (targ->copytexture)
			VKBE_RT_CopyTexture(targ->cbuf, targ, targ->colour.image, targ->copytexture->vkimage, true);
		for (m = 0; m < targ->nummrt; m++)
			if (targ->mrtcopytexture[m])
				VKBE_RT_CopyTexture(targ->cbuf, targ, targ->mrtcolour[m].image, targ->mrtcopytexture[m]->vkimage, true);
		if (targ->depthcopytexture)
			VKBE_RT_CopyDepth(targ->cbuf, targ, targ->depthcopytexture->vkimage);
		if (targ->probeimage)
			BE_CopyWaterProbe(targ, targ->probeimage, targ->probedepth, targ->probeface);
	}
	VK_Prof_EndCBuf(targ->cbuf);
	vkEndCommandBuffer(targ->cbuf);

	VK_Submit_Work(targ->cbuf, VK_NULL_HANDLE, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_NULL_HANDLE, VK_NULL_HANDLE, NULL, NULL);
	
//		VK_Submit_Work(VkCommandBuffer cmdbuf, VkSemaphore semwait, VkPipelineStageFlags semwaitstagemask, VkSemaphore semsignal, VkFence fencesignal, struct vkframe *presentframe, struct vk_fencework *fencedwork)
#endif

	VKBE_SelectMode(shaderstate.mode);
}

static void BE_WaterView(struct vk_rendertarg *rt, float scale, batch_t *batch, int portaltype)
{
	vrect_t ovrect = r_refdef.vrect;
	pxrect_t oprect = r_refdef.pxrect;

	r_refdef.vrect.x = 0;
	r_refdef.vrect.y = 0;
	r_refdef.vrect.width = max(1, vid.fbpwidth*scale);	//real pixels (the virtual size is the hud's, which is a lot smaller)
	r_refdef.vrect.height = max(1, vid.fbpheight*scale);
	VKBE_RT_Gen(rt, NULL, r_refdef.vrect.width, r_refdef.vrect.height, true, RT_IMAGEFLAGS);
	rt->nested = true;
	VKBE_RT_Begin(rt);
	R_DrawPortal(batch, cl.worldmodel->batches, NULL, portaltype);
	VKBE_RT_End(rt);

	r_refdef.vrect = ovrect;
	r_refdef.pxrect = oprect;
}
//copies what's just been drawn, and its depth, to that side's part of the textures.
//must be in the render target's own command buffer, outside of any pass.
static void BE_CopyWaterProbe(struct vk_rendertarg *rt, vk_image_t *image, vk_image_t *depth, int face)
{
	VkImageCopy region;
	VkImageMemoryBarrier b[2];
	VkImageAspectFlags depthaspect = VK_IMAGE_ASPECT_DEPTH_BIT;
	int i;
	if (VKBE_RT_DepthFormatHasStencil(vk.depthformat))
		depthaspect |= VK_IMAGE_ASPECT_STENCIL_BIT;

	set_image_layout(rt->cbuf, rt->colour.image, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,	VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,		VK_ACCESS_TRANSFER_READ_BIT,					VK_PIPELINE_STAGE_TRANSFER_BIT);
	set_image_layout(rt->cbuf, rt->depth.image, depthaspect,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,	VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,	VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,		VK_ACCESS_TRANSFER_READ_BIT,					VK_PIPELINE_STAGE_TRANSFER_BIT);

	memset(b, 0, sizeof(b));
	for (i = 0; i < 2; i++)
	{
		vk_image_t *img = i?depth:image;
		b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		b[i].srcQueueFamilyIndex = b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b[i].image = img->image;
		b[i].oldLayout = img->layout;
		b[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b[i].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
		b[i].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b[i].subresourceRange.aspectMask = i?depthaspect:VK_IMAGE_ASPECT_COLOR_BIT;
		b[i].subresourceRange.levelCount = 1;
		b[i].subresourceRange.layerCount = 1;
	}
	vkCmdPipelineBarrier(rt->cbuf, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, b);

	memset(&region, 0, sizeof(region));
	region.srcSubresource.aspectMask = region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.srcSubresource.layerCount = region.dstSubresource.layerCount = 1;
	region.dstOffset.x = (face%3)*WATERPROBE_SIZE;
	region.dstOffset.y = (face/3)*WATERPROBE_SIZE;
	region.extent.width = region.extent.height = WATERPROBE_SIZE;
	region.extent.depth = 1;
	vkCmdCopyImage(rt->cbuf, rt->colour.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	region.srcSubresource.aspectMask = region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	vkCmdCopyImage(rt->cbuf, rt->depth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, depth->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

	for (i = 0; i < 2; i++)
	{
		b[i].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b[i].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		b[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	}
	vkCmdPipelineBarrier(rt->cbuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 2, b);
	image->layout = depth->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	set_image_layout(rt->cbuf, rt->colour.image, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,		VK_ACCESS_TRANSFER_READ_BIT,					VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,	VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
	set_image_layout(rt->cbuf, rt->depth.image, depthaspect,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,		VK_ACCESS_TRANSFER_READ_BIT,					VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,	VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,	VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);
}
//draws one side of the surroundings, for r_waterstyle 7
static void BE_DrawWaterProbe(int probe, int face)
{
	refdef_t oldrefdef = r_refdef;
	struct vk_rendertarg *rt = &shaderstate.rt_waterprobe;
	texid_t *tex = &shaderstate.tex_waterprobe[probe], *depth = &shaderstate.tex_waterprobedepth[probe];

	if (!*tex)
		*tex = Image_CreateTexture(va("***waterprobe%i***", probe), NULL, IF_CLAMP|IF_NOMIPMAP);
	if (!(*tex)->vkimage)
	{
		(*tex)->vkimage = Z_Malloc(sizeof(*(*tex)->vkimage));
		*(*tex)->vkimage = VK_CreateTexture2DArray(WATERPROBE_SIZE*3, WATERPROBE_SIZE*2, 1, 1, -(int)vk.backbufformat, PTI_2D, false, (*tex)->ident);
		VK_CreateSampler((*tex)->flags, (*tex)->vkimage);
		(*tex)->status = TEX_LOADED;
	}
	if (!*depth)
		*depth = Image_CreateTexture(va("***waterprobedepth%i***", probe), NULL, IF_CLAMP|IF_NEAREST|IF_NOMIPMAP);
	if (!(*depth)->vkimage)
	{
		(*depth)->vkimage = Z_Malloc(sizeof(*(*depth)->vkimage));
		*(*depth)->vkimage = VK_CreateTexture2DArray(WATERPROBE_SIZE*3, WATERPROBE_SIZE*2, 1, 1, PTI_DEPTH24, PTI_2D, true, (*depth)->ident);
		VK_CreateSampler((*depth)->flags, (*depth)->vkimage);
		(*depth)->status = TEX_LOADED;
	}

	r_refdef.vrect.x = r_refdef.vrect.y = 0;
	r_refdef.vrect.width = r_refdef.vrect.height = WATERPROBE_SIZE;
	VKBE_RT_Gen(rt, NULL, WATERPROBE_SIZE, WATERPROBE_SIZE, true, RT_IMAGEFLAGS);
	rt->nested = true;
	VKBE_RT_Begin(rt);
	R_Water_ProbeView(probe, face, false);
	VKBE_SelectEntity(&r_worldentity);
	Surf_SetupFrame();
	Surf_DrawWorld();
	rt->probeimage = (*tex)->vkimage;
	rt->probedepth = (*depth)->vkimage;
	rt->probeface = face;
	VKBE_RT_End(rt);
	rt->probeimage = NULL;

	r_refdef = oldrefdef;
	AngleVectors(r_refdef.viewangles, vpn, vright, vup);
	VectorCopy(r_refdef.vieworg, r_origin);
}
//see R_Water_Begin. draws the batch itself.
static void BE_SubmitWater(batch_t *batch)
{
	r_waterplane_t *plane = R_Water_Find(batch);
	shader_t *bs = batch->shader;
	texnums_t *oskin = batch->skin;
	int oldbem = shaderstate.mode;
	float oldil = shaderstate.identitylighting;
	//only the usual reflective water has variants.
	qboolean variant = Shader_HasWaterVariants(bs);
	qboolean screen = variant && plane && plane->screen;
	qboolean reflect = (bs->flags & SHADER_HASREFLECT) && plane && plane->reflect;
	qboolean trace = variant && plane && plane->visible && Shader_IsTracedWater(bs);
	qboolean slime = false;
	texnums_t skin;

	if (!plane)
		return;	//facing away, so it'd get culled anyway.
	if (!plane->visible && !(bs->flags & SHADER_HASRIPPLEMAP))
		variant = screen = true;	//it's behind something, as far as we can tell. so don't go to any trouble.
	if ((bs->flags & SHADER_HASREFLECT) && !variant)
		reflect = true;	//can't do without.

	if (reflect)
	{
		if (plane->view < 0)
		{
			plane->view = min(r_water.numviews, countof(shaderstate.rt_reflection)-1);	//(mods' own shaders can go over the limit)
			r_water.numviews++;
			if (trace)
				r_refdef.flags |= RDF_MODELSONLY;	//it knows what the rest looks like
			BE_WaterView(&shaderstate.rt_reflection[plane->view], bs->portalfboscale, batch, 1);
			r_refdef.flags &= ~RDF_MODELSONLY;
			Vector4Copy(r_water.modelproj, plane->modelproj);
		}
		shaderstate.waterview = plane->view;
	}
	if (trace)
	{
		int i, f, from;
		float fade;
		int probe = R_Water_FindProbe(batch, plane, &from, &fade);
		while (R_Water_NextProbeFace(&i, &f))
			BE_DrawWaterProbe(i, f);
		if (probe < 0)
			probe = R_Water_FindProbe(batch, plane, &from, &fade);
		if (!r_water.grabbeddepth)
		{
			r_water.grabbed = r_water.grabbeddepth = true;
			T_Gen_CurrentRender(true);
		}
		if (batch->skin)
			skin = *batch->skin;
		else if (bs->defaulttextures)
			skin = bs->defaulttextures[bs->numdefaulttextures?((int)(bs->defaulttextures_fps * (r_refdef.time - batch->ent->shaderTime)) % bs->numdefaulttextures):0];
		else
			memset(&skin, 0, sizeof(skin));
		skin.specular = (probe>=0)?shaderstate.tex_waterprobe[probe]:r_blackimage;
		skin.upperoverlay = (from>=0)?shaderstate.tex_waterprobe[from]:skin.specular;
		shaderstate.tex_watersides = (probe>=0)?shaderstate.tex_waterprobedepth[probe]:r_whiteimage;
		skin.loweroverlay = (from>=0)?shaderstate.tex_waterprobedepth[from]:shaderstate.tex_watersides;
		R_Water_SetupTrace(plane, probe, from, fade, (float)r_refdef.pxrect.x/vk.rendertarg->width, (float)r_refdef.pxrect.y/vk.rendertarg->height, (float)r_refdef.pxrect.width/vk.rendertarg->width, (float)r_refdef.pxrect.height/vk.rendertarg->height);
		if (reflect)
		{
			struct vk_rendertarg *rt = &shaderstate.rt_reflection[plane->view];
			rt->q_depth.status = TEX_LOADED;
			skin.fullbright = &rt->q_colour;
			skin.reflectmask = &rt->q_depth;
			R_Water_SetupModels(plane, rt->width, rt->height, true);
		}
	}
	if (!variant && plane->screen && Shader_HasSlimeVariant(bs) && !(vk.rendertarg->rpassflags & RP_MULTISAMPLE))	//(can't copy depth from those)
	{
		if (!r_water.grabbeddepth)
		{
			r_water.grabbed = r_water.grabbeddepth = true;
			T_Gen_CurrentRender(true);
		}
		slime = screen = r_water.depthokay;
	}
	if (screen)
	{
		if (!r_water.grabbed)
		{
			r_water.grabbed = true;
			T_Gen_CurrentRender(false);
		}
		shaderstate.tex_refraction = shaderstate.tex_currentrender;
	}
	else
	{
		if (r_water.refractview < 0)
		{
			r_water.refractview = 0;
			BE_WaterView(&shaderstate.rt_refraction[r_water.refractview], 0.5, batch, 4);	//a little blurry, but so is water.
		}
		shaderstate.refractview = r_water.refractview;
		shaderstate.tex_refraction = &shaderstate.rt_refraction[r_water.refractview].q_colour;
	}
	VKBE_SelectMode(oldbem);
	shaderstate.identitylighting = oldil;

	if (variant || slime)
	{
		if (!batch->skin && bs->defaulttextures)
			batch->skin = bs->defaulttextures + (bs->numdefaulttextures?((int)(bs->defaulttextures_fps * (r_refdef.time - batch->ent->shaderTime)) % bs->numdefaulttextures):0);
		batch->shader = slime?Shader_SlimeVariant():Shader_WaterVariant(reflect, screen, trace);
		r_water.usedepth = slime;
	}
	if (trace)
	{
		batch->skin = &skin;
		shaderstate.watertrace = true;
		shaderstate.curentity = NULL;	//so that it generates new uniforms
	}
	VKBE_SubmitBatch(batch);
	r_water.usedepth = false;
	shaderstate.watertrace = false;
	batch->shader = bs;
	batch->skin = oskin;
}
static qboolean BE_GenerateRefraction(batch_t *batch, shader_t *bs)
{
	float oldil;
	int oldbem;
//	struct vk_rendertarg *targ;
	//these flags require rendering some view as an fbo
	if (r_refdef.recurse)
		return false;
	if (r_refdef.recurse == r_portalrecursion.ival || r_refdef.recurse == R_MAX_RECURSE)
		return false;
	if (shaderstate.mode != BEM_STANDARD && shaderstate.mode != BEM_DEPTHDARK)
		return false;
	if (Shader_IsReflectiveWater(bs) && cl.worldmodel && r_refdef.scenevis)
	{
		BE_SubmitWater(batch);
		return false;	//already drawn
	}
	oldbem = shaderstate.mode;
	oldil = shaderstate.identitylighting;
//	targ = vk.rendertarg;

	shaderstate.waterview = shaderstate.refractview = min(shaderstate.numwaterviews, countof(shaderstate.rt_refraction)-1);
	shaderstate.numwaterviews++;

	if (bs->flags & SHADER_HASREFLECT)
	{
		vrect_t orect = r_refdef.vrect;
		pxrect_t oprect = r_refdef.pxrect;

		r_refdef.vrect.x = 0;
		r_refdef.vrect.y = 0;
		r_refdef.vrect.width = max(1, vid.fbpwidth*bs->portalfboscale);	//real pixels (the virtual size is the hud's, which is a lot smaller)
		r_refdef.vrect.height = max(1, vid.fbpheight*bs->portalfboscale);
		VKBE_RT_Gen(&shaderstate.rt_reflection[shaderstate.waterview], NULL, r_refdef.vrect.width, r_refdef.vrect.height, true, RT_IMAGEFLAGS);
		shaderstate.rt_reflection[shaderstate.waterview].nested = true;
		VKBE_RT_Begin(&shaderstate.rt_reflection[shaderstate.waterview]);
		R_DrawPortal(batch, cl.worldmodel->batches, NULL, 1);
		VKBE_RT_End(&shaderstate.rt_reflection[shaderstate.waterview]);
		r_refdef.vrect = orect;
		r_refdef.pxrect = oprect;
	}
	if (bs->flags & (SHADER_HASREFRACT|SHADER_HASREFRACTDEPTH))
	{
		extern cvar_t r_refract_fbo;
		if (r_refract_fbo.ival || (bs->flags & SHADER_HASREFRACTDEPTH))
		{
			vrect_t ovrect = r_refdef.vrect;
			pxrect_t oprect = r_refdef.pxrect;

			r_refdef.vrect.x = 0;
			r_refdef.vrect.y = 0;
			r_refdef.vrect.width = max(1, vid.fbpwidth/2);	//a little blurry, but so is water.
			r_refdef.vrect.height = max(1, vid.fbpheight/2);
			VKBE_RT_Gen(&shaderstate.rt_refraction[shaderstate.waterview], NULL, r_refdef.vrect.width, r_refdef.vrect.height, true, RT_IMAGEFLAGS);
			shaderstate.rt_refraction[shaderstate.waterview].nested = true;
			VKBE_RT_Begin(&shaderstate.rt_refraction[shaderstate.waterview]);
			R_DrawPortal(batch, cl.worldmodel->batches, NULL, ((bs->flags & SHADER_HASREFRACTDEPTH)?3:2));	//fixme
			VKBE_RT_End(&shaderstate.rt_refraction[shaderstate.waterview]);
			r_refdef.vrect = ovrect;
			r_refdef.pxrect = oprect;

			shaderstate.tex_refraction = &shaderstate.rt_refraction[shaderstate.waterview].q_colour;
		}
		else
		{
			R_DrawPortal(batch, cl.worldmodel->batches, NULL, 3);
			T_Gen_CurrentRender(false);
			shaderstate.tex_refraction = shaderstate.tex_currentrender;
		}
	}
	/*
	if (bs->flags & SHADER_HASRIPPLEMAP)
	{
		vrect_t orect = r_refdef.vrect;
		pxrect_t oprect = r_refdef.pxrect;
		r_refdef.vrect.x = 0;
		r_refdef.vrect.y = 0;
		r_refdef.vrect.width = vid.fbvwidth/2;
		r_refdef.vrect.height = vid.fbvheight/2;
		r_refdef.pxrect.x = 0;
		r_refdef.pxrect.y = 0;
		r_refdef.pxrect.width = vid.fbpwidth/2;
		r_refdef.pxrect.height = vid.fbpheight/2;

		if (!shaderstate.tex_ripplemap)
		{
			//FIXME: can we use RGB8 instead?
			shaderstate.tex_ripplemap = Image_CreateTexture("***tex_ripplemap***", NULL, 0);
			if (!shaderstate.tex_ripplemap->num)
				qglGenTextures(1, &shaderstate.tex_ripplemap->num);
		}
		if (shaderstate.tex_ripplemap->width != r_refdef.pxrect.width || shaderstate.tex_ripplemap->height != r_refdef.pxrect.height)
		{
			shaderstate.tex_ripplemap->width = r_refdef.pxrect.width;
			shaderstate.tex_ripplemap->height = r_refdef.pxrect.height;
			GL_MTBind(0, GL_TEXTURE_2D, shaderstate.tex_ripplemap);
			qglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F_ARB, r_refdef.pxrect.width, r_refdef.pxrect.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
			qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		}
		oldfbo = GLBE_FBO_Update(&shaderstate.fbo_reflectrefrac, 0, &shaderstate.tex_ripplemap, 1, r_nulltex, r_refdef.pxrect.width, r_refdef.pxrect.height, 0);
		r_refdef.pxrect.maxheight = shaderstate.fbo_reflectrefrac.rb_size[1];
		GL_ViewportUpdate();

		qglClearColor(0, 0, 0, 1);
		qglClear(GL_COLOR_BUFFER_BIT);

		r_refdef.vrect.x = 0;
		r_refdef.vrect.y = 0;
		r_refdef.vrect.width = vid.fbvwidth;
		r_refdef.vrect.height = vid.fbvheight;
		BE_RT_Begin(&shaderstate.rt_refraction[shaderstate.waterview], vid.fbpwidth, vid.fbpheight);

		r_refdef.recurse+=1; //paranoid, should stop potential infinite loops
		GLBE_SubmitMeshes(cl.worldmodel->batches, SHADER_SORT_RIPPLE, SHADER_SORT_RIPPLE);
		r_refdef.recurse-=1;

		r_refdef.vrect = orect;
		r_refdef.pxrect = oprect;
		BE_RT_End();
	}
	*/
	VKBE_SelectMode(oldbem);
	shaderstate.identitylighting = oldil;

	return true;
}

static void BE_SubmitMeshesSortList(batch_t *sortlist)
{
	batch_t *batch;
	for (batch = sortlist; batch; batch = batch->next)
	{
		if (batch->meshes == batch->firstmesh)
			continue;

		if (batch->buildmeshes)
			batch->buildmeshes(batch);

		if (batch->shader->flags & SHADER_NODLIGHT)
			if (shaderstate.mode == BEM_LIGHT)
				continue;

		if (batch->shader->flags & SHADER_SKY)
		{
			if (shaderstate.mode == BEM_STANDARD || shaderstate.mode == BEM_DEPTHDARK)
			{
				if (R_DrawSkyChain (batch))
					continue;
			}
			else if (shaderstate.mode != BEM_FOG && shaderstate.mode != BEM_CREPUSCULAR && shaderstate.mode != BEM_WIREFRAME)
				continue;
		}

		if ((batch->shader->flags & (SHADER_HASREFLECT | SHADER_HASREFRACT | SHADER_HASRIPPLEMAP)) && shaderstate.mode != BEM_WIREFRAME)
			if (!BE_GenerateRefraction(batch, batch->shader))
				continue;

		VKBE_SubmitBatch(batch);
	}
}


/*generates a new modelview matrix, as well as vpn vectors*/
static void R_MirrorMatrix(plane_t *plane)
{
	float mirror[16];
	float view[16];
	float result[16];

	vec3_t pnorm;
	VectorNegate(plane->normal, pnorm);

	mirror[0] = 1-2*pnorm[0]*pnorm[0];
	mirror[1] = -2*pnorm[0]*pnorm[1];
	mirror[2] = -2*pnorm[0]*pnorm[2];
	mirror[3] = 0;

	mirror[4] = -2*pnorm[1]*pnorm[0];
	mirror[5] = 1-2*pnorm[1]*pnorm[1];
	mirror[6] = -2*pnorm[1]*pnorm[2] ;
	mirror[7] = 0;

	mirror[8]  = -2*pnorm[2]*pnorm[0];
	mirror[9]  = -2*pnorm[2]*pnorm[1];
	mirror[10] = 1-2*pnorm[2]*pnorm[2];
	mirror[11] = 0;

	mirror[12] = -2*pnorm[0]*plane->dist;
	mirror[13] = -2*pnorm[1]*plane->dist;
	mirror[14] = -2*pnorm[2]*plane->dist;
	mirror[15] = 1;

	view[0] = vpn[0];
	view[1] = vpn[1];
	view[2] = vpn[2];
	view[3] = 0;

	view[4] = -vright[0];
	view[5] = -vright[1];
	view[6] = -vright[2];
	view[7] = 0;

	view[8]  = vup[0];
	view[9]  = vup[1];
	view[10] = vup[2];
	view[11] = 0;

	view[12] = r_refdef.vieworg[0];
	view[13] = r_refdef.vieworg[1];
	view[14] = r_refdef.vieworg[2];
	view[15] = 1;

	VectorMA(r_refdef.vieworg, 0.25, plane->normal, r_refdef.pvsorigin);

	Matrix4_Multiply(mirror, view, result);

	vpn[0] = result[0];
	vpn[1] = result[1];
	vpn[2] = result[2];

	vright[0] = -result[4];
	vright[1] = -result[5];
	vright[2] = -result[6];

	vup[0] = result[8];
	vup[1] = result[9];
	vup[2] = result[10];

	r_refdef.vieworg[0] = result[12];
	r_refdef.vieworg[1] = result[13];
	r_refdef.vieworg[2] = result[14];
}
static entity_t *R_NearestPortal(plane_t *plane)
{
	int i;
	entity_t *best = NULL;
	float dist, bestd = 0;
	//for q3-compat, portals on world scan for a visedict to use for their view.
	for (i = 0; i < cl_numvisedicts; i++)
	{
		if (cl_visedicts[i].rtype == RT_PORTALSURFACE)
		{
			dist = DotProduct(cl_visedicts[i].origin, plane->normal)-plane->dist;
			dist = fabs(dist);
			if (dist < 64 && (!best || dist < bestd))
				best = &cl_visedicts[i];
		}
	}
	return best;
}

static void TransformCoord(vec3_t in, vec3_t planea[3], vec3_t planeo, vec3_t viewa[3], vec3_t viewo, vec3_t result)
{
	int		i;
	vec3_t	local;
	vec3_t	transformed;
	float	d;

	local[0] = in[0] - planeo[0];
	local[1] = in[1] - planeo[1];
	local[2] = in[2] - planeo[2];

	VectorClear(transformed);
	for ( i = 0 ; i < 3 ; i++ )
	{
		d = DotProduct(local, planea[i]);
		VectorMA(transformed, d, viewa[i], transformed);
	}

	result[0] = transformed[0] + viewo[0];
	result[1] = transformed[1] + viewo[1];
	result[2] = transformed[2] + viewo[2];
}
static void TransformDir(vec3_t in, vec3_t planea[3], vec3_t viewa[3], vec3_t result)
{
	int		i;
	float	d;
	vec3_t tmp;

	VectorCopy(in, tmp);

	VectorClear(result);
	for ( i = 0 ; i < 3 ; i++ )
	{
		d = DotProduct(tmp, planea[i]);
		VectorMA(result, d, viewa[i], result);
	}
}

void R_ObliqueNearClip(float *viewmat, mplane_t *wplane);
void CL_DrawDebugPlane(float *normal, float dist, float r, float g, float b, qboolean enqueue);
static void R_DrawPortal(batch_t *batch, batch_t **blist, batch_t *depthmasklist[2], int portaltype)
{
	entity_t *view;
	plane_t plane, oplane;
	float vmat[16];
	refdef_t oldrefdef;
	vec3_t r;
	int i;
	mesh_t *mesh = batch->mesh[batch->firstmesh];
	pvsbuffer_t newvis;
	float ivmat[16], trmat[16];

	if (r_refdef.recurse >= R_MAX_RECURSE-1)
		return;

	if (!mesh->xyz_array)
		return;

	if (!mesh->normals_array)
	{
		VectorSet(plane.normal, 0, 0, 1);
	}
	else
	{
		VectorCopy(mesh->normals_array[0], plane.normal);
	}

	if (batch->ent == &r_worldentity)
	{
		plane.dist = DotProduct(mesh->xyz_array[0], plane.normal);
	}
	else
	{
		vec3_t point;
		VectorCopy(plane.normal, oplane.normal);
		//rotate the surface normal around its entity's matrix
		plane.normal[0] = oplane.normal[0]*batch->ent->axis[0][0] + oplane.normal[1]*batch->ent->axis[1][0] + oplane.normal[2]*batch->ent->axis[2][0];
		plane.normal[1] = oplane.normal[0]*batch->ent->axis[0][1] + oplane.normal[1]*batch->ent->axis[1][1] + oplane.normal[2]*batch->ent->axis[2][1];
		plane.normal[2] = oplane.normal[0]*batch->ent->axis[0][2] + oplane.normal[1]*batch->ent->axis[1][2] + oplane.normal[2]*batch->ent->axis[2][2];

		//rotate some point on the mesh around its entity's matrix
		point[0] = mesh->xyz_array[0][0]*batch->ent->axis[0][0] + mesh->xyz_array[0][1]*batch->ent->axis[1][0] + mesh->xyz_array[0][2]*batch->ent->axis[2][0] + batch->ent->origin[0];
		point[1] = mesh->xyz_array[0][0]*batch->ent->axis[0][1] + mesh->xyz_array[0][1]*batch->ent->axis[1][1] + mesh->xyz_array[0][2]*batch->ent->axis[2][1] + batch->ent->origin[1];
		point[2] = mesh->xyz_array[0][0]*batch->ent->axis[0][2] + mesh->xyz_array[0][1]*batch->ent->axis[1][2] + mesh->xyz_array[0][2]*batch->ent->axis[2][2] + batch->ent->origin[2];

		//now we can figure out the plane dist
		plane.dist = DotProduct(point, plane.normal);
	}

	//if we're too far away from the surface, don't draw anything
	if (batch->shader->flags & SHADER_AGEN_PORTAL)
	{
		/*there's a portal alpha blend on that surface, that fades out after this distance*/
		if (DotProduct(r_refdef.vieworg, plane.normal)-plane.dist > batch->shader->portaldist)
			return;
	}
	//if we're behind it, then also don't draw anything. for our purposes, behind is when the entire near clipplane is behind.
	if (portaltype != 4 && DotProduct(r_refdef.vieworg, plane.normal)-plane.dist < -r_refdef.mindist)
		return;

	TRACE(("R_DrawPortal: portal type %i\n", portaltype));

	oldrefdef = r_refdef;
	r_refdef.recurse+=1;

	r_refdef.externalview = true;

	switch(portaltype)
	{
	case 1: /*fbo explicit mirror (fucked depth, working clip plane)*/
//		r_refdef.flipcull ^= SHADER_CULL_FLIP;
		R_MirrorMatrix(&plane);
		Matrix4x4_CM_ModelViewMatrixFromAxis(vmat, vpn, vright, vup, r_refdef.vieworg);

		VectorCopy(mesh->xyz_array[0], r_refdef.pvsorigin);
		for (i = 1; i < mesh->numvertexes; i++)
			VectorAdd(r_refdef.pvsorigin, mesh->xyz_array[i], r_refdef.pvsorigin);
		VectorScale(r_refdef.pvsorigin, 1.0/mesh->numvertexes, r_refdef.pvsorigin);

		if (Shader_IsReflectiveWater(batch->shader) && cl.worldmodel && cl.worldmodel->funcs.ClusterPVS && !r_novis.ival)
		{	//one point isn't enough to see everything that should be reflected, and any missing walls would show what's behind them.
			//so use what's visible from the viewer and from each part of the surface.
			newvis.buffer = alloca(newvis.buffersize=cl.worldmodel->pvsbytes);
			r_refdef.forcedvis = R_Water_Vis(oldrefdef.vieworg, R_Water_Find(batch), 0.1, &newvis);
			r_refdef.forcevis = !!r_refdef.forcedvis;
		}
		break;
	
	case 2:	/*fbo refraction (fucked depth, working clip plane)*/
	case 3:	/*screen copy refraction (screen depth, fucked clip planes)*/
		/*refraction image (same view, just with things culled*/
		r_refdef.externalview = oldrefdef.externalview;
		if ((portaltype == 2 || (batch->shader->flags & SHADER_HASREFRACTDEPTH)) && Shader_IsReflectiveWater(batch->shader))
			r_refdef.globalfog.density = 0;
		VectorNegate(plane.normal, plane.normal);
		plane.dist = -plane.dist;

		//use the player's origin for r_viewleaf, because there's not much we can do anyway*/
		VectorCopy(r_origin, r_refdef.pvsorigin);

		if (cl.worldmodel && cl.worldmodel->funcs.ClusterPVS && !r_novis.ival)
		{
			int clust, i, j;
			float d;
			vec3_t point;
			r_refdef.forcevis = true;
			r_refdef.forcedvis = NULL;
			newvis.buffer = alloca(newvis.buffersize=cl.worldmodel->pvsbytes);
			for (i = batch->firstmesh; i < batch->meshes; i++)
			{
				mesh = batch->mesh[i];
				VectorClear(point);
				for (j = 0; j < mesh->numvertexes; j++)
					VectorAdd(point, mesh->xyz_array[j], point);
				VectorScale(point, 1.0f/mesh->numvertexes, point);
				d = DotProduct(point, plane.normal) - plane.dist;
				d += 0.1;	//an epsilon on the far side
				VectorMA(point, d, plane.normal, point);

				clust = cl.worldmodel->funcs.ClusterForPoint(cl.worldmodel, point, NULL);
				if (i == batch->firstmesh)
					r_refdef.forcedvis = cl.worldmodel->funcs.ClusterPVS(cl.worldmodel, clust, &newvis, PVM_REPLACE);
				else
					r_refdef.forcedvis = cl.worldmodel->funcs.ClusterPVS(cl.worldmodel, clust, &newvis, PVM_MERGE);
			}
			if (Shader_IsReflectiveWater(batch->shader))
			{	//include the walls just above the surface too, which might not be visible from below it.
				clust = cl.worldmodel->funcs.ClusterForPoint(cl.worldmodel, r_refdef.vieworg, NULL);
				if (clust >= 0)
					r_refdef.forcedvis = cl.worldmodel->funcs.ClusterPVS(cl.worldmodel, clust, &newvis, PVM_MERGE);
			}
//			memset(newvis, 0xff, pvsbytes);
		}
		Matrix4x4_CM_ModelViewMatrixFromAxis(vmat, vpn, vright, vup, r_refdef.vieworg);
		break;

	case 4:	/*what's below all of the water: the normal view, just without any water in it*/
		r_refdef.externalview = oldrefdef.externalview;
		r_refdef.globalfog.density = 0;
		VectorCopy(r_origin, r_refdef.pvsorigin);
		if (cl.worldmodel && cl.worldmodel->funcs.ClusterPVS && !r_novis.ival)
		{
			newvis.buffer = alloca(newvis.buffersize=cl.worldmodel->pvsbytes);
			r_refdef.forcedvis = R_Water_Vis(oldrefdef.vieworg, NULL, -1, &newvis);
			r_refdef.forcevis = !!r_refdef.forcedvis;
		}
		Matrix4x4_CM_ModelViewMatrixFromAxis(vmat, vpn, vright, vup, r_refdef.vieworg);
		break;

	case 0:		/*q3 portal*/
	default:
#ifdef CSQC_DAT
		if (CSQC_SetupToRenderPortal(batch->ent->keynum))
		{
			oplane = plane;

			//transform the old surface plane into the new view matrix
			Matrix4_Invert(r_refdef.m_view, ivmat);
			Matrix4x4_CM_ModelViewMatrixFromAxis(vmat, vpn, vright, vup, r_refdef.vieworg);
			Matrix4_Multiply(ivmat, vmat, trmat);
			plane.normal[0] = -(oplane.normal[0] * trmat[0] + oplane.normal[1] * trmat[1] + oplane.normal[2] * trmat[2]);
			plane.normal[1] = -(oplane.normal[0] * trmat[4] + oplane.normal[1] * trmat[5] + oplane.normal[2] * trmat[6]);
			plane.normal[2] = -(oplane.normal[0] * trmat[8] + oplane.normal[1] * trmat[9] + oplane.normal[2] * trmat[10]);
			plane.dist = -oplane.dist + trmat[12]*oplane.normal[0] + trmat[13]*oplane.normal[1] + trmat[14]*oplane.normal[2];

			if (Cvar_Get("temp_useplaneclip", "1", 0, "temp")->ival)
				portaltype = 1;	//make sure the near clipplane is used.
		}
		else
#endif
			if (!(view = R_NearestPortal(&plane)) || VectorCompare(view->origin, view->oldorigin))
		{
			//a portal with no portal entity, or a portal rentity with an origin equal to its oldorigin, is a mirror.
//			r_refdef.flipcull ^= SHADER_CULL_FLIP;
			R_MirrorMatrix(&plane);
			Matrix4x4_CM_ModelViewMatrixFromAxis(vmat, vpn, vright, vup, r_refdef.vieworg);

			VectorCopy(mesh->xyz_array[0], r_refdef.pvsorigin);
			for (i = 1; i < mesh->numvertexes; i++)
				VectorAdd(r_refdef.pvsorigin, mesh->xyz_array[i], r_refdef.pvsorigin);
			VectorScale(r_refdef.pvsorigin, 1.0/mesh->numvertexes, r_refdef.pvsorigin);

			portaltype = 1;
		}
		else
		{
			float d;
			vec3_t paxis[3], porigin, vaxis[3], vorg;
			void PerpendicularVector( vec3_t dst, const vec3_t src );

			oplane = plane;

			/*calculate where the surface is meant to be*/
			VectorCopy(mesh->normals_array[0], paxis[0]);
			PerpendicularVector(paxis[1], paxis[0]);
			CrossProduct(paxis[0], paxis[1], paxis[2]);
			d = DotProduct(view->origin, plane.normal) - plane.dist;
			VectorMA(view->origin, -d, paxis[0], porigin);

			/*grab the camera origin*/
			VectorNegate(view->axis[0], vaxis[0]);
			VectorNegate(view->axis[1], vaxis[1]);
			VectorCopy(view->axis[2], vaxis[2]);
			VectorCopy(view->oldorigin, vorg);

			VectorCopy(vorg, r_refdef.pvsorigin);

			/*rotate it a bit*/
			if (view->framestate.g[FS_REG].frame[1])	//oldframe
			{
				if (view->framestate.g[FS_REG].frame[0])	//newframe
					d = realtime * view->framestate.g[FS_REG].frame[0];	//newframe
				else
					d = view->skinnum + sin(realtime)*4;
			}
			else
				d = view->skinnum;

			if (d)
			{
				vec3_t rdir;
				VectorCopy(vaxis[1], rdir);
				RotatePointAroundVector(vaxis[1], vaxis[0], rdir, d);
				CrossProduct(vaxis[0], vaxis[1], vaxis[2]);
			}

			TransformCoord(oldrefdef.vieworg, paxis, porigin, vaxis, vorg, r_refdef.vieworg);
			TransformDir(vpn, paxis, vaxis, vpn);
			TransformDir(vright, paxis, vaxis, vright);
			TransformDir(vup, paxis, vaxis, vup);
			Matrix4x4_CM_ModelViewMatrixFromAxis(vmat, vpn, vright, vup, r_refdef.vieworg);

			//transform the old surface plane into the new view matrix
			if (Matrix4_Invert(r_refdef.m_view, ivmat))
			{
				Matrix4_Multiply(ivmat, vmat, trmat);
				plane.normal[0] = -(oplane.normal[0] * trmat[0] + oplane.normal[1] * trmat[1] + oplane.normal[2] * trmat[2]);
				plane.normal[1] = -(oplane.normal[0] * trmat[4] + oplane.normal[1] * trmat[5] + oplane.normal[2] * trmat[6]);
				plane.normal[2] = -(oplane.normal[0] * trmat[8] + oplane.normal[1] * trmat[9] + oplane.normal[2] * trmat[10]);
				plane.dist = -oplane.dist + trmat[12]*oplane.normal[0] + trmat[13]*oplane.normal[1] + trmat[14]*oplane.normal[2];
				portaltype = 1;
			}
		}
		break;
	}

	/*FIXME: can we get away with stenciling the screen?*/
	/*Add to frustum culling instead of clip planes?*/
/*	if (qglClipPlane && portaltype)
	{
		GLdouble glplane[4];
		glplane[0] = plane.normal[0];
		glplane[1] = plane.normal[1];
		glplane[2] = plane.normal[2];
		glplane[3] = plane.dist;
		qglClipPlane(GL_CLIP_PLANE0, glplane);
		qglEnable(GL_CLIP_PLANE0);
	}
*/	//fixme: we can probably scissor a smaller frusum
	R_SetFrustum (r_refdef.m_projection_std, vmat);
	if (portaltype == 4)
		R_Water_Frustum(r_refdef.m_projection_std, vmat, r_water.mins, r_water.maxs);
	else if (portaltype == 1 && !oldrefdef.recurse && Shader_IsReflectiveWater(batch->shader))
	{	//(it's in the same part of the screen as the surface itself)
		r_waterplane_t *w = R_Water_Find(batch);
		if (w)
			R_Water_Frustum(r_refdef.m_projection_std, vmat, w->mins, w->maxs);
	}
	if (portaltype != 4 && r_refdef.frustum_numplanes < MAXFRUSTUMPLANES)
	{
		extern int SignbitsForPlane (mplane_t *out);
		mplane_t fp;
		VectorCopy(plane.normal, fp.normal);
		fp.dist = plane.dist;

//		if (DotProduct(fp.normal, vpn) < 0)
//		{
//			VectorNegate(fp.normal, fp.normal);
//			fp.dist *= -1;
//		}

		fp.type = PLANE_ANYZ;
		fp.signbits = SignbitsForPlane (&fp);

		if ((portaltype == 1 || portaltype == 2) && Shader_IsReflectiveWater(batch->shader))
		{	//keep a little of what's past the surface, or the gap shows along the edges of the water. (the view must stay on the clipped side)
			float d = fp.dist - DotProduct(r_refdef.vieworg, fp.normal);
			fp.dist -= bound(0, d*0.5, 4);
		}
		if (portaltype == 1 || portaltype == 2)
			R_ObliqueNearClip(vmat, &fp);
		if (r_refdef.flags & RDF_MODELSONLY)
			R_Water_ModelView(&plane);

		//our own culling should be an epsilon forwards so we don't still draw things behind the line due to precision issues.
		fp.dist += 0.01;
		r_refdef.frustum[r_refdef.frustum_numplanes++] = fp;
	}

	//force culling to update to match the new front face.
//	memcpy(r_refdef.m_view, vmat, sizeof(float)*16);
#if 0
	if (depthmasklist)
	{
		/*draw already-drawn portals as depth-only, to ensure that their contents are not harmed*/
		/*we can only do this AFTER the oblique perspective matrix is calculated, to avoid depth inconsistancies, while we still have the old view matrix*/
		int i;
		batch_t *dmask = NULL;
		//portals to mask are relative to the old view still.
		GLBE_SelectEntity(&r_worldentity);
		currententity = NULL;
		if (gl_config.arb_depth_clamp)
			qglEnable(GL_DEPTH_CLAMP_ARB);	//ignore the near clip plane(ish), this means nearer portals can still mask further ones.
		GL_ForceDepthWritable();
		GLBE_SelectMode(BEM_DEPTHONLY);
		for (i = 0; i < 2; i++)
		{
			for (dmask = depthmasklist[i]; dmask; dmask = dmask->next)
			{
				if (dmask == batch)
					continue;
				if (dmask->meshes == dmask->firstmesh)
					continue;
				GLBE_SubmitBatch(dmask);
			}
		}
		GLBE_SelectMode(BEM_STANDARD);
		if (gl_config.arb_depth_clamp)
			qglDisable(GL_DEPTH_CLAMP_ARB);

		currententity = NULL;
	}
#endif

	currententity = NULL;

	//now determine the stuff the backend will use.
	memcpy(r_refdef.m_view, vmat, sizeof(float)*16);
	VectorAngles(vpn, vup, r_refdef.viewangles, false);
	VectorCopy(r_refdef.vieworg, r_origin);

	//determine r_refdef.flipcull & SHADER_CULL_FLIP based upon whether right is right or not.
	CrossProduct(vpn, vup, r);
	if (DotProduct(r, vright) < 0)
		r_refdef.flipcull |= SHADER_CULL_FLIP;
	else
		r_refdef.flipcull &= ~SHADER_CULL_FLIP;
	if (r_refdef.m_projection_std[5]<0)
		r_refdef.flipcull ^= SHADER_CULL_FLIP;

	VKBE_SelectEntity(&r_worldentity);

	Surf_SetupFrame();
	Surf_DrawWorld();
	//FIXME: just call Surf_DrawWorld instead?
//	R_RenderScene();

#if 0
	if (r_portaldrawplanes.ival)
	{
		//the front of the plane should generally point away from the camera, and will be drawn in bright green. woo
		CL_DrawDebugPlane(plane.normal, plane.dist+0.01, 0.0, 0.5, 0.0, false);
		CL_DrawDebugPlane(plane.normal, plane.dist-0.01, 0.0, 0.5, 0.0, false);
		//the back of the plane points towards the camera, and will be drawn in blue, for the luls
		VectorNegate(plane.normal, plane.normal);
		plane.dist *= -1;
		CL_DrawDebugPlane(plane.normal, plane.dist+0.01, 0.0, 0.0, 0.2, false);
		CL_DrawDebugPlane(plane.normal, plane.dist-0.01, 0.0, 0.0, 0.2, false);
	}
#endif


	r_refdef = oldrefdef;

	/*broken stuff*/
	AngleVectors (r_refdef.viewangles, vpn, vright, vup);
	VectorCopy (r_refdef.vieworg, r_origin);

	VKBE_SelectEntity(&r_worldentity);

	TRACE(("GLR_DrawPortal: portal drawn\n"));

	currententity = NULL;
}

static void BE_SubmitMeshesPortals(batch_t **worldlist, batch_t *dynamiclist)
{
	batch_t *batch, *old;
	int i;
	/*attempt to draw portal shaders*/
	if (shaderstate.mode == BEM_STANDARD)
	{
		for (i = 0; i < 2; i++)
		{
			for (batch = i?dynamiclist:worldlist[SHADER_SORT_PORTAL]; batch; batch = batch->next)
			{
				if (batch->meshes == batch->firstmesh)
					continue;

				if (batch->buildmeshes)
					batch->buildmeshes(batch);

				/*draw already-drawn portals as depth-only, to ensure that their contents are not harmed*/
				VKBE_SelectMode(BEM_DEPTHONLY);
				for (old = worldlist[SHADER_SORT_PORTAL]; old && old != batch; old = old->next)
				{
					if (old->meshes == old->firstmesh)
						continue;
					VKBE_SubmitBatch(old);
				}
				if (!old)
				{
					for (old = dynamiclist; old != batch; old = old->next)
					{
						if (old->meshes == old->firstmesh)
							continue;
						VKBE_SubmitBatch(old);
					}
				}
				VKBE_SelectMode(BEM_STANDARD);

				R_DrawPortal(batch, worldlist, NULL, 0);

				{
					VkClearAttachment clr;
					VkClearRect rect;
					clr.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
					clr.clearValue.depthStencil.depth = 1;
					clr.clearValue.depthStencil.stencil = 0;
					clr.colorAttachment = 1;
					rect.rect.offset.x = r_refdef.pxrect.x;
					rect.rect.offset.y = r_refdef.pxrect.y;
					rect.rect.extent.width = r_refdef.pxrect.width;
					rect.rect.extent.height = r_refdef.pxrect.height;
					rect.layerCount = 1;
					rect.baseArrayLayer = 0;
					vkCmdClearAttachments(vk.rendertarg->cbuf, 1, &clr, 1, &rect);
				}
				VKBE_SelectMode(BEM_DEPTHONLY);
				VKBE_SubmitBatch(batch);
				VKBE_SelectMode(BEM_STANDARD);
			}
		}
	}
}

void VKBE_SubmitMeshes (batch_t **worldbatches, batch_t **blist, int first, int stop)
{
	int i;

	for (i = first; i < stop; i++)
	{
		if (worldbatches)
		{
			if (i == SHADER_SORT_PORTAL  && !r_refdef.recurse)
				BE_SubmitMeshesPortals(worldbatches, blist[i]);

			BE_SubmitMeshesSortList(worldbatches[i]);
		}
		BE_SubmitMeshesSortList(blist[i]);
	}
}

#ifdef RTLIGHTS
//FIXME: needs context for threading
void VKBE_BaseEntTextures(const qbyte *scenepvs, const int *sceneareas)
{
	batch_t *batches[SHADER_SORT_COUNT];
	BE_GenModelBatches(batches, shaderstate.curdlight, shaderstate.mode, scenepvs, sceneareas);
	VKBE_SubmitMeshes(NULL, batches, SHADER_SORT_PORTAL, SHADER_SORT_SEETHROUGH+1);
	VKBE_SelectEntity(&r_worldentity);
}

struct vk_shadowbuffer
{
	qboolean isstatic;

	VkBuffer vbuffer;
	VkDeviceSize voffset;
	vk_poolmem_t vmemory;
	unsigned int numverts;

	VkBuffer ibuffer;
	VkDeviceSize ioffset;
	vk_poolmem_t imemory;
	unsigned int numindicies;
};
//FIXME: needs context for threading
struct vk_shadowbuffer *VKBE_GenerateShadowBuffer(vecV_t *verts, int numverts, index_t *indicies, int numindicies, qboolean istemp)
{
	static struct vk_shadowbuffer tempbuf;
	if (!numverts || !numindicies)
		return NULL;
	if (istemp)
	{
		struct vk_shadowbuffer *buf = &tempbuf;
		void *fte_restrict map;

		map = VKBE_AllocateStreamingSpace(DB_VBO, sizeof(*verts)*numverts, &buf->vbuffer, &buf->voffset);
		memcpy(map, verts, sizeof(*verts)*numverts);
		buf->numverts = numverts;

		map = VKBE_AllocateStreamingSpace(DB_EBO, sizeof(*indicies)*numindicies, &buf->ibuffer, &buf->ioffset);
		memcpy(map, indicies, sizeof(*indicies)*numindicies);
		buf->numindicies = numindicies;
		return buf;
	}
	else
	{
		//FIXME: these buffers should really be some subsection of a larger buffer
		struct vk_shadowbuffer *buf = BZ_Malloc(sizeof(*buf));
		struct stagingbuf vbuf;
		void *fte_restrict map;
		buf->isstatic = true;

		map = VKBE_CreateStagingBuffer(&vbuf, sizeof(*verts) * numverts, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
		memcpy(map, verts, sizeof(*verts) * numverts);
		buf->vbuffer = VKBE_FinishStaging(&vbuf, &buf->vmemory);
		buf->voffset = 0;
		buf->numverts = numverts;

		map = VKBE_CreateStagingBuffer(&vbuf, sizeof(*indicies) * numindicies, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
		memcpy(map, indicies, sizeof(*indicies) * numindicies);
		buf->ibuffer = VKBE_FinishStaging(&vbuf, &buf->imemory);
		buf->ioffset = 0;
		buf->numindicies = numindicies;
		return buf;
	}
}
static void VKBE_DestroyShadowBuffer_Delayed(void *ctx)
{
	struct vk_shadowbuffer *buf = ctx;
	vkDestroyBuffer(vk.device, buf->vbuffer, vkallocationcb);
	vkDestroyBuffer(vk.device, buf->ibuffer, vkallocationcb);
	VK_ReleasePoolMemory(&buf->vmemory);
	VK_ReleasePoolMemory(&buf->imemory);
}
void VKBE_DestroyShadowBuffer(struct vk_shadowbuffer *buf)
{
	if (buf && buf->isstatic)
	{
		VK_AtFrameEnd(VKBE_DestroyShadowBuffer_Delayed, buf, sizeof(*buf));
		Z_Free(buf);
	}
}

//draws all depth-only surfaces from the perspective of the light.
//FIXME: needs context for threading
void VKBE_RenderShadowBuffer(struct vk_shadowbuffer *buf)
{
	shader_t *depthonlyshader;
	VkBuffer vertexbuffers[VK_BUFF_MAX];
	VkDeviceSize vertexoffsets[VK_BUFF_MAX];
	int i;
	if (!buf)
		return;

	depthonlyshader = R_RegisterShader("depthonly", SUF_NONE,
				"{\n"
					"program depthonly\n"
					"{\n"
						"depthwrite\n"
						"maskcolor\n"
					"}\n"
				"}\n"
			);

	//the shader only reads the positions, but every buffer that the pipeline lists must be bound.
	//(no other attribute is bigger than a position, so this has enough for all of them)
	for (i = 0; i < VK_BUFF_MAX; i++)
	{
		vertexbuffers[i] = buf->vbuffer;
		vertexoffsets[i] = buf->voffset;
	}
	vkCmdBindVertexBuffers(vk.rendertarg->cbuf, 0, VK_BUFF_MAX, vertexbuffers, vertexoffsets);
	vkCmdBindIndexBuffer(vk.rendertarg->cbuf, buf->ibuffer, buf->ioffset, VK_INDEX_TYPE);
	if (BE_SetupMeshProgram(depthonlyshader->prog, depthonlyshader->passes, 0, buf->numindicies))
		vkCmdDrawIndexed(vk.rendertarg->cbuf, buf->numindicies, 1, 0, 0, 0);
}


static void VK_TerminateShadowMap(void)
{
	struct shadowmaps_s *shad;
	unsigned int sbuf, i;

	for (sbuf = 0; sbuf < countof(shaderstate.shadow); sbuf++)
	{
		shad = &shaderstate.shadow[sbuf];
		if (!shad->image)
			continue;

		for (i = 0; i < countof(shad->buf); i++)
		{
			vkDestroyImageView(vk.device, shad->buf[i].vimage.view, vkallocationcb);
			vkDestroySampler(vk.device, shad->buf[i].vimage.sampler, vkallocationcb);
			vkDestroyFramebuffer(vk.device, shad->buf[i].framebuffer, vkallocationcb);
		}
		vkDestroyImage(vk.device, shad->image, vkallocationcb);
		vkFreeMemory(vk.device, shad->memory, vkallocationcb);

		shad->width = 0;
		shad->height = 0;
	}
}

qboolean VKBE_BeginShadowmap(qboolean isspot, uint32_t width, uint32_t height)
{
	struct shadowmaps_s *shad = &shaderstate.shadow[isspot];
	unsigned int sbuf;

//	const qboolean altqueue = false;

//	if (!altqueue)
		vkCmdEndRenderPass(vk.rendertarg->cbuf);

	if (shad->width != width || shad->height != height)
	{
		//actually, this will really only happen once per.
		//so we can be lazy and not free here... check out validation/leak warnings if this changes...

		unsigned int i;
		VkFramebufferCreateInfo fbinfo = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
		VkImageCreateInfo imginfo = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
		imginfo.format = vk.depthformat;
		imginfo.flags = 0;
		imginfo.imageType = VK_IMAGE_TYPE_2D;
		imginfo.extent.width = width;
		imginfo.extent.height = height;
		imginfo.extent.depth = 1;
		imginfo.mipLevels = 1;
		imginfo.arrayLayers = countof(shad->buf);
		imginfo.samples = VK_SAMPLE_COUNT_1_BIT;
		imginfo.tiling = VK_IMAGE_TILING_OPTIMAL;
		imginfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
		imginfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		imginfo.queueFamilyIndexCount = 0;
		imginfo.pQueueFamilyIndices = NULL;
		imginfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		VkAssert(vkCreateImage(vk.device, &imginfo, vkallocationcb, &shad->image));
		DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)shad->image, "Shadowmap");

		{
			VkMemoryRequirements mem_reqs;
			VkMemoryAllocateInfo memAllocInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
			vkGetImageMemoryRequirements(vk.device, shad->image, &mem_reqs);
			memAllocInfo.allocationSize = mem_reqs.size;
			memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
			if (memAllocInfo.memoryTypeIndex == ~0)
				memAllocInfo.memoryTypeIndex = vk_find_memory_require(mem_reqs.memoryTypeBits, 0);
			VkAssert(vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &shad->memory));
			DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)shad->memory, "VKBE_BeginShadowmap");
			VkAssert(vkBindImageMemory(vk.device, shad->image, shad->memory, 0));
		}

		fbinfo.flags = 0;
		fbinfo.renderPass = VK_GetRenderPass(RP_DEPTHONLY);
		fbinfo.attachmentCount = 1;
		fbinfo.width = width;
		fbinfo.height = height;
		fbinfo.layers = 1;
		for (i = 0; i < countof(shad->buf); i++)
		{
			VkImageViewCreateInfo ivci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
			ivci.format = imginfo.format;
			ivci.components.r = VK_COMPONENT_SWIZZLE_R;
			ivci.components.g = VK_COMPONENT_SWIZZLE_G;
			ivci.components.b = VK_COMPONENT_SWIZZLE_B;
			ivci.components.a = VK_COMPONENT_SWIZZLE_A;
			ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
			ivci.subresourceRange.baseMipLevel = 0;
			ivci.subresourceRange.levelCount = 1;
			ivci.subresourceRange.baseArrayLayer = i;
			ivci.subresourceRange.layerCount = 1;
			ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
			ivci.flags = 0;
			ivci.image = shad->image;
			shad->buf[i].vimage.image = shad->image;
			VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &shad->buf[i].vimage.view));

			{
				VkSamplerCreateInfo lmsampinfo = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
				lmsampinfo.minFilter = lmsampinfo.magFilter = VK_FILTER_LINEAR;
				lmsampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
				lmsampinfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				lmsampinfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				lmsampinfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				lmsampinfo.mipLodBias = 0.0;
				lmsampinfo.anisotropyEnable = VK_FALSE;
				lmsampinfo.maxAnisotropy = 1.0;
				lmsampinfo.compareEnable = VK_TRUE;
				lmsampinfo.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
				lmsampinfo.minLod = 0;
				lmsampinfo.maxLod = 0;
				lmsampinfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
				lmsampinfo.unnormalizedCoordinates = VK_FALSE;
				VkAssert(vkCreateSampler(vk.device, &lmsampinfo, NULL, &shad->buf[i].vimage.sampler));
			}

			shad->buf[i].qimage.vkimage = &shad->buf[i].vimage;
			shad->buf[i].vimage.layout = VK_IMAGE_LAYOUT_UNDEFINED;

			fbinfo.pAttachments = &shad->buf[i].vimage.view;
			VkAssert(vkCreateFramebuffer(vk.device, &fbinfo, vkallocationcb, &shad->buf[i].framebuffer));
		}

		shad->width = width;
		shad->height = height;
	}

	sbuf = shad->seq++%countof(shad->buf);
	shaderstate.currentshadowmap = &shad->buf[sbuf].qimage;

/*	set_image_layout(vk.rendertarg->cbuf, shaderstate.currentshadowmap->vkimage->image, VK_IMAGE_ASPECT_DEPTH_BIT,
		shaderstate.currentshadowmap->vkimage->layout,		VK_ACCESS_SHADER_READ_BIT,						VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,	VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,	VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
	shaderstate.currentshadowmap->vkimage->layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
*/
	{
		VkClearValue clearval;
		VkRenderPassBeginInfo rpass = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
		clearval.depthStencil.depth = 1;
		clearval.depthStencil.stencil = 0;
		rpass.renderPass = VK_GetRenderPass(RP_DEPTHONLY);
		rpass.framebuffer = shad->buf[sbuf].framebuffer;
		rpass.renderArea.offset.x = 0;
		rpass.renderArea.offset.y = 0;
		rpass.renderArea.extent.width = width;
		rpass.renderArea.extent.height = height;
		rpass.clearValueCount = 1;
		rpass.pClearValues = &clearval;
		vkCmdBeginRenderPass(vk.rendertarg->cbuf, &rpass, VK_SUBPASS_CONTENTS_INLINE);
	}
	shaderstate.currentshadowmap->vkimage->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;	//renderpass should transition it for us.

	//viewport+scissor will be done elsewhere
	//that wasn't too painful, was it?...
	return true;
}

void VKBE_DoneShadows(void)
{
//	struct shadowmaps_s *shad = &shaderstate.shadow[isspot];
	VkViewport viewport;

//	const qboolean altqueue = false;

	//we've rendered the shadowmap, but now we need to blit it to the screen
	//so set stuff back to the main view. FIXME: do these in batches to ease the load on tilers.
	vkCmdEndRenderPass(vk.rendertarg->cbuf);

	/*if (altqueue)
	{
		vkCmdSetEvent(alt, shadowcompleteevent);
		VKBE_FlushDynamicBuffers();
		VK_Submit_Work();
		vkCmdWaitEvents(main, 1, &shadowcompleteevent, barrierstuff);
		vkCmdResetEvent(main, shadowcompleteevent);
	}
	else*/
	{
		set_image_layout(vk.rendertarg->cbuf, shaderstate.currentshadowmap->vkimage->image, VK_IMAGE_ASPECT_DEPTH_BIT,
			shaderstate.currentshadowmap->vkimage->layout, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
		shaderstate.currentshadowmap->vkimage->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		vkCmdBeginRenderPass(vk.rendertarg->cbuf, &vk.rendertarg->restartinfo, VK_SUBPASS_CONTENTS_INLINE);

		viewport.x = r_refdef.pxrect.x;
		viewport.y = r_refdef.pxrect.y;//r_refdef.pxrect.maxheight - (r_refdef.pxrect.y+r_refdef.pxrect.height);	//silly GL...
		viewport.width = r_refdef.pxrect.width;
		viewport.height = r_refdef.pxrect.height;
		viewport.minDepth = 0;
		viewport.maxDepth = 1;
		vkCmdSetViewport(vk.rendertarg->cbuf, 0, 1, &viewport);
	}

	VKBE_SelectEntity(&r_worldentity);
}

void VKBE_SetupForShadowMap(dlight_t *dl, int texwidth, int texheight, float shadowscale)
{
#define SHADOWMAP_SIZE 512
	extern cvar_t r_shadow_shadowmapping_nearclip, r_shadow_shadowmapping_bias;
	float nc = dl->nearclip?dl->nearclip:r_shadow_shadowmapping_nearclip.value;
	float bias = r_shadow_shadowmapping_bias.value;

	//much of the projection matrix cancels out due to symmetry and stuff
	//we need to scale between -0.5,0.5 within the sub-image. the fragment shader will center on the subimage based upon the major axis.
	//in d3d, the depth value is scaled between 0 and 1 (gl is -1 to 1).
	//d3d's framebuffer is upside down or something annoying like that.
	shaderstate.lightshadowmapproj[0] = shadowscale * (1.0-(1.0/texwidth)) * 0.5/3.0;	//pinch x inwards
	shaderstate.lightshadowmapproj[1] = -shadowscale * (1.0-(1.0/texheight)) * 0.5/2.0;	//pinch y inwards
	shaderstate.lightshadowmapproj[2] = 0.5*(dl->radius+nc)/(nc-dl->radius);	//proj matrix 10
	shaderstate.lightshadowmapproj[3] = (dl->radius*nc)/(nc-dl->radius) - bias*nc*(1024/texheight);	//proj matrix 14	

	shaderstate.lightshadowmapscale[0] = 1.0/(SHADOWMAP_SIZE*3);
	shaderstate.lightshadowmapscale[1] = -1.0/(SHADOWMAP_SIZE*2);
}

//FIXME: needs context for threading
void VKBE_BeginShadowmapFace(void)
{
	VkRect2D wrekt;
	VkViewport viewport;

	viewport.x = r_refdef.pxrect.x;
	viewport.y = r_refdef.pxrect.maxheight - (r_refdef.pxrect.y+r_refdef.pxrect.height);	//silly GL...
	viewport.width = r_refdef.pxrect.width;
	viewport.height = r_refdef.pxrect.height;
	viewport.minDepth = 0;
	viewport.maxDepth = 1;
	vkCmdSetViewport(vk.rendertarg->cbuf, 0, 1, &viewport);

	wrekt.offset.x = viewport.x;
	wrekt.offset.y = viewport.y;
	wrekt.extent.width = viewport.width;
	wrekt.extent.height = viewport.height;
	vkCmdSetScissor(vk.rendertarg->cbuf, 0, 1, &wrekt);

	//shadowmaps never multisample...
	shaderstate.modepermutation &= ~(PERMUTATION_BEM_MULTISAMPLE|PERMUTATION_BEM_FP16|PERMUTATION_BEM_VR|PERMUTATION_BEM_MRT_MASK|PERMUTATION_BEM_OUTPUT|PERMUTATION_BEM_8BIT|PERMUTATION_BEM_GLOWMASK);
}
#endif


//screen-space ambient occlusion: a depth-only prepass of the opaque world+entities, an occlusion pass and two blur passes,
//all at r_ssao_scale of the view. the lighting shaders then sample the result through s_ssao.
//each pass is its own nested render target, so they're all submitted (in order) before the scene that uses them.
static struct
{
	uint32_t width, height;
	vk_image_t depth;
	image_t q_depth;
	VkFramebuffer framebuffer;
	VkClearValue clear;
	struct vk_rendertarg rt;	//just for VKBE_RT_Begin/End's command buffer handling. no images of its own.
} ssao_prepass;
static struct vk_rendertarg ssao_rt[3];

static void VKBE_SSAO_PurgePrepass(void)
{
	if (ssao_prepass.framebuffer)
	{
		struct vkbe_rtpurge *purge = VK_AtFrameEnd(VKBE_RT_Purge, NULL, sizeof(*purge));
		memset(purge, 0, sizeof(*purge));
		purge->framebuffer = ssao_prepass.framebuffer;
		purge->depth = ssao_prepass.depth;
	}
	memset(&ssao_prepass.depth, 0, sizeof(ssao_prepass.depth));
	ssao_prepass.framebuffer = VK_NULL_HANDLE;
	ssao_prepass.width = ssao_prepass.height = 0;
}
void VKBE_SSAO_Shutdown(void)
{
	unsigned int i;
	VKBE_SSAO_PurgePrepass();
	for (i = 0; i < countof(ssao_rt); i++)
		VKBE_RT_Gen(&ssao_rt[i], NULL, 0, 0, false, RT_IMAGEFLAGS);
	shaderstate.tex_ssao = NULL;
}

//a depth-only target (using the same RP_DEPTHONLY renderpass as shadowmaps, so BEM_DEPTHONLY pipelines are compatible with it).
static void VKBE_SSAO_GenPrepass(uint32_t width, uint32_t height)
{
	VkImageCreateInfo imginfo = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	VkImageViewCreateInfo ivci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	VkSamplerCreateInfo sampinfo = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	VkFramebufferCreateInfo fbinfo = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};

	if (ssao_prepass.framebuffer && ssao_prepass.width == width && ssao_prepass.height == height)
		return;
	VKBE_SSAO_PurgePrepass();

	imginfo.flags = 0;
	imginfo.imageType = VK_IMAGE_TYPE_2D;
	imginfo.format = vk.depthformat;
	imginfo.extent.width = width;
	imginfo.extent.height = height;
	imginfo.extent.depth = 1;
	imginfo.mipLevels = 1;
	imginfo.arrayLayers = 1;
	imginfo.samples = VK_SAMPLE_COUNT_1_BIT;
	imginfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	imginfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
	imginfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	imginfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	VkAssert(vkCreateImage(vk.device, &imginfo, vkallocationcb, &ssao_prepass.depth.image));
	DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)ssao_prepass.depth.image, "SSAO Depth");
	VK_AllocateBindImageMemory(&ssao_prepass.depth, true);

	ivci.image = ssao_prepass.depth.image;
	ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
	ivci.format = imginfo.format;
	ivci.components.r = VK_COMPONENT_SWIZZLE_R;
	ivci.components.g = VK_COMPONENT_SWIZZLE_G;
	ivci.components.b = VK_COMPONENT_SWIZZLE_B;
	ivci.components.a = VK_COMPONENT_SWIZZLE_A;
	ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	ivci.subresourceRange.baseMipLevel = 0;
	ivci.subresourceRange.levelCount = 1;
	ivci.subresourceRange.baseArrayLayer = 0;
	ivci.subresourceRange.layerCount = 1;
	VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &ssao_prepass.depth.view));

	//plain sampler2D reads, nearest because linear filtering of depth formats is optional.
	sampinfo.minFilter = sampinfo.magFilter = VK_FILTER_NEAREST;
	sampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampinfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampinfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampinfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampinfo.mipLodBias = 0.0;
	sampinfo.anisotropyEnable = VK_FALSE;
	sampinfo.maxAnisotropy = 1.0;
	sampinfo.compareEnable = VK_FALSE;
	sampinfo.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
	sampinfo.minLod = 0;
	sampinfo.maxLod = 0;
	sampinfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
	sampinfo.unnormalizedCoordinates = VK_FALSE;
	VK_CreateSamplerInfo(&sampinfo, &ssao_prepass.depth);

	ssao_prepass.depth.width = width;
	ssao_prepass.depth.height = height;
	ssao_prepass.depth.vkformat = imginfo.format;
	ssao_prepass.depth.layout = VK_IMAGE_LAYOUT_UNDEFINED;

	fbinfo.renderPass = VK_GetRenderPass(RP_DEPTHONLY);
	fbinfo.attachmentCount = 1;
	fbinfo.pAttachments = &ssao_prepass.depth.view;
	fbinfo.width = width;
	fbinfo.height = height;
	fbinfo.layers = 1;
	VkAssert(vkCreateFramebuffer(vk.device, &fbinfo, vkallocationcb, &ssao_prepass.framebuffer));

	memset(&ssao_prepass.q_depth, 0, sizeof(ssao_prepass.q_depth));
	ssao_prepass.q_depth.vkimage = &ssao_prepass.depth;
	ssao_prepass.q_depth.status = TEX_LOADED;
	ssao_prepass.q_depth.width = width;
	ssao_prepass.q_depth.height = height;
	ssao_prepass.width = width;
	ssao_prepass.height = height;
}

static void VKBE_SSAO_Generate(batch_t **worldbatches, batch_t **batches)
{
	shader_t *aoshader, *blurshader;
	pxrect_t oprect;
	uint32_t w, h;
	unsigned int i;
	float scale;
	mesh_t *mesh;

	shaderstate.tex_ssao = NULL;
	if (!r_ssao.ival || r_refdef.recurse || !worldbatches || (r_refdef.flags & RDF_NOWORLDMODEL))
		return;
	if (!r_refdef.m_projection_std[11])
		return;	//orthographic. the depth->distance maths needs a perspective projection.

	//looked up every time: it's a cheap hash lookup, and a cached pointer would dangle after the shader system gets flushed.
	aoshader = R_RegisterShader("fte_ssao_ao", SUF_NONE,
			"{\n"
				"program ssao_ao\n"
				"cull disable\n"	//shader-level: inside the pass it is ignored, and front culling discards the whole quad in gl
				"{\n"
					"map $whiteimage\n"
					"nodepthtest\n"
				"}\n"
			"}\n");
	blurshader = R_RegisterShader("fte_ssao_blur", SUF_NONE,
			"{\n"
				"program ssao_blur\n"
				"cull disable\n"	//shader-level: inside the pass it is ignored, and front culling discards the whole quad in gl
				"{\n"
					"map $whiteimage\n"
					"nodepthtest\n"
				"}\n"
			"}\n");
	if (!aoshader || !aoshader->prog || !blurshader || !blurshader->prog)
		return;

	scale = bound(0.25, r_ssao_scale.value, 1);
	if (r_refdef.pxrect.height*scale < 360)	//don't let it get too coarse when the view itself is small or scaled down.
		scale = min(1, 360.0/r_refdef.pxrect.height);
	w = max(1, r_refdef.pxrect.width * scale);
	h = max(1, r_refdef.pxrect.height * scale);
	oprect = r_refdef.pxrect;

	//depth prepass of opaque stuff.
	VKBE_SSAO_GenPrepass(w, h);
	memset(&ssao_prepass.rt, 0, sizeof(ssao_prepass.rt));
	ssao_prepass.rt.width = w;
	ssao_prepass.rt.height = h;
	ssao_prepass.rt.rpassflags = RP_SAMPLED;	//nothing else, so the pipelines match RP_DEPTHONLY. (sampled gets the end-of-pass barrier)
	ssao_prepass.clear.depthStencil.depth = 1;
	ssao_prepass.clear.depthStencil.stencil = 0;
	ssao_prepass.rt.restartinfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	ssao_prepass.rt.restartinfo.renderPass = VK_GetRenderPass(RP_DEPTHONLY);
	ssao_prepass.rt.restartinfo.framebuffer = ssao_prepass.framebuffer;
	ssao_prepass.rt.restartinfo.renderArea.extent.width = w;
	ssao_prepass.rt.restartinfo.renderArea.extent.height = h;
	ssao_prepass.rt.restartinfo.clearValueCount = 1;
	ssao_prepass.rt.restartinfo.pClearValues = &ssao_prepass.clear;
	VKBE_RT_Begin(&ssao_prepass.rt);
	VKBE_SelectEntity(&r_worldentity);
	VKBE_SelectMode(BEM_DEPTHONLY);
	VKBE_SubmitMeshes(worldbatches, batches, SHADER_SORT_OPAQUE, SHADER_SORT_OPAQUE+1);	//alpha-tested stuff is skipped, depthonly can't mask it.
	VKBE_SelectMode(BEM_STANDARD);
	VKBE_RT_End(&ssao_prepass.rt);
	ssao_prepass.depth.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;	//RP_DEPTHONLY's final layout.

	mesh = R_SSAO_Mesh();

	//occlusion
	ssao_rt[0].rpassflags = vk.hdr.mode?RP_8BIT:0;	//(alpha has part of the direction, which 11-bit floats don't have)
	VKBE_RT_Gen(&ssao_rt[0], NULL, w, h, false, RT_IMAGEFLAGS);
	VKBE_RT_Begin(&ssao_rt[0]);
	aoshader->defaulttextures->base = &ssao_prepass.q_depth;
	shaderstate.flags = BEF_FORCECOLOURMOD;	//the entity's uniforms are generated on selection.
	VKBE_SelectEntity(R_SSAO_Entity(0, w, h));
	VKBE_DrawMesh_Single(aoshader, mesh, NULL, BEF_FORCECOLOURMOD);
	VKBE_RT_End(&ssao_rt[0]);

	//blur it horizontally, then vertically, without blurring across depth discontinuities.
	for (i = 1; i <= 2; i++)
	{
		ssao_rt[i].rpassflags = ssao_rt[0].rpassflags;
		VKBE_RT_Gen(&ssao_rt[i], NULL, w, h, false, RT_IMAGEFLAGS);
		VKBE_RT_Begin(&ssao_rt[i]);
		blurshader->defaulttextures->base = &ssao_rt[i-1].q_colour;
		blurshader->defaulttextures->upperoverlay = &ssao_prepass.q_depth;
		shaderstate.flags = BEF_FORCECOLOURMOD;
		VKBE_SelectEntity(R_SSAO_Entity(i, w, h));
		VKBE_DrawMesh_Single(blurshader, mesh, NULL, BEF_FORCECOLOURMOD);
		VKBE_RT_End(&ssao_rt[i]);
	}
	aoshader->defaulttextures->base = NULL;
	blurshader->defaulttextures->base = NULL;
	blurshader->defaulttextures->upperoverlay = NULL;

	r_refdef.pxrect = oprect;
	shaderstate.flags = 0;
	VKBE_SelectEntity(&r_worldentity);

	shaderstate.tex_ssao = &ssao_rt[2].q_colour;
}

//froxel fog (experimental, r_fog_lit / r_fog_volumetric): a view-aligned 3D grid that a compute shader fills each frame with
//(fog light gathered from the eye to that depth, transmittance to that depth). the fogged shaders read it instead of the standard
//fog formula (see sys/fog.h). with neither option set the grid isn't touched and fog renders exactly as before.
//the compute work goes in its own command buffer, submitted ahead of the scene (like ssao's passes).
#define VOLFOG_WIDTH	160
#define VOLFOG_HEIGHT	90
#define VOLFOG_SLICES	128		//room for long ranges: the number used scales with the range (64 at 4096)
#define VOLFOG_NEAR		8
//lit fog: each light that shines into the fog gets a layer of a depth atlas holding its cube shadowmap (3*2 faces, as rtlights use).
//map lights keep their layer while they stay selected, so they're rendered once and only refreshed now and then (doors, lifts, monsters).
//moving lights are re-rendered every frame.
#define FOGSHADOW_TILE		128		//size of each cube face
#define FOGLIGHTS_STATIC	64		//map lights: enough for every one that matters in most places, so they needn't be swapped as the player moves
#define FOGLIGHTS_DYNAMIC	4		//moving lights (muzzle flashes, rockets, explosions...)
#define FOGLIGHTS_MAX		(FOGLIGHTS_STATIC+FOGLIGHTS_DYNAMIC)	//keep in sync with volfog_grid.comp
#define FOGLIGHTS_RING		16		//per-frame light lists in flight
#define FLOORMAP_W			128		//floor map cells across (x and y)
#define FLOORMAP_D			48		//and vertically
#define FLOORMAP_CELLXY		64		//quake units per cell across: 8192*8192 around the player, so its edge is lost in the distance
#define FLOORMAP_LIQUID		1e7f	//a cell under water, slime or lava: stored as FLOORMAP_LIQUID + the liquid's surface height. keep in sync with volfog_grid.comp
#define FLOORMAP_NONE		1e30f	//a solid cell that isn't just under a floor. keep in sync with volfog_grid.comp
#define FLOORMAP_KIND		131072.0f	//floors that are the surface of lava or slime have this * (fifths of the cell that's over lava + 6 * fifths over slime) added to their height. keep in sync with volfog_grid.comp
#define FLOORMAP_CELLZ		32		//and vertically (1536 units): fine enough for layers of fog
#define FLOORMAP_CELLS		(FLOORMAP_W*FLOORMAP_W*FLOORMAP_D)
#define FOGMOVERS_MAX		256		//lifts, doors etc
struct foglight_gpu
{	//std140, matches volfog_grid.comp
	vec4_t mat[3];			//world -> light space (rows)
	vec4_t shadowproj;		//as l_shadowmapproj
	vec4_t originradius;
	vec4_t colourlayer;		//rgb, atlas layer
	vec4_t prevcolour;		//rgb last frame, how much it follows r_fog_lit_scatter (0 or 1)
};
struct foglights_gpu
{
	vec4_t header;			//count, strength, debug, number of map lights (the rest are moving lights)
	vec4_t temporal;		//jitter, history weight, history valid, forward scattering
	vec4_t preveye;			//last frame's view, for reprojecting its lighting
	vec4_t prevfwd;
	vec4_t prevright;		//scaled by 1/tan(fovx/2)
	vec4_t prevup;			//scaled by 1/tan(fovy/2)
	vec4_t prevslice;		//near, 1/log2(far/near), moving lights' strength, brightness limit
	vec4_t floorregion;		//volumetric: world-space min corner of the floor map, w = how much to use it
	vec4_t floorinfo;		//x = first cell of the live half of the floor buffer, y = cell size, z = height above the floor of standard thickness, w = most thickness
	vec4_t lava;			//the light it gives off, 1/how far up it reaches
	vec4_t slime;			//the light it gives off
	struct foglight_gpu light[FOGLIGHTS_MAX];
};
static struct
{
	qboolean failed;			//no compute support or setup failed. fog stays standard.
	vk_image_t grid;
	image_t q_grid;
	VkDescriptorSetLayout dsl;
	VkDescriptorPool pool;
	VkPipelineLayout layout;
	VkPipeline pipeline;

	//shadow atlas
	vk_image_t shadow;
	VkImageView shadowlayerview[FOGLIGHTS_MAX];
	VkFramebuffer shadowfb[FOGLIGHTS_MAX];
	struct
	{
		dlight_t *light;		//what's in this layer (NULL = nothing)
		vec3_t origin;			//to notice if it moved or changed
		float radius;
		qboolean selected;		//chosen this frame
		float want;				//0-1: how bright it should be. lights dim as they get close to not being worth including, so nothing changes when they're swapped out.
		float fade;				//0-1: how bright it is. follows that gently.
		qboolean dirty;			//something moved in front of it
		qboolean hidden;		//nothing it lights can be seen from here
		qboolean isnew;			//placed this frame
		double rendertime;		//when its shadowmap was last redone
		vec3_t lastcolour;		//brightness it was last drawn with
	} slot[FOGLIGHTS_MAX];
	double lastfadetime;
	vec3_t lastfadeorg;
	unsigned int refresh;		//round-robin for re-rendering cached map lights
	model_t *slotmodel;

	//the light reaching each cell from map lights, last frame's and this frame's (ping-ponged), so it can be smoothed over time.
	vk_image_t lighting[2];
	image_t q_lighting[2];
	VkDescriptorSet sets[2];	//one per ping-pong parity
	unsigned int parity;
	qboolean historyvalid;
	vec3_t preveye, prevfwd, prevright, prevup;
	float prevnear, prevfar;

	//volumetric: a coarse 3D map around the player of the floor height below each cell, so fog can pool on every floor.
	//built on the cpu a few hundred columns per frame into the spare half of a double-buffered gpu buffer, then swapped in.
	struct
	{
		VkBuffer buf;
		VkDeviceMemory mem;
		float *map;				//persistently mapped, 2*FLOORMAP_CELLS floats
		int live;				//which half the shader reads
		qboolean valid;			//the live half holds a finished map
		vec3_t livemin;
		qboolean building;
		vec3_t buildmin;
		int nextcol;
		int framessinceswap;
		double fadestart;		//when the first map was finished: it's faded in.
		model_t *model;
	} floor;

	//lifts, doors and trains. they block light wherever they are, and count as floor where they're parked. remembered while they're out of sight.
	struct fogmover_s
	{
		model_t *model;			//each has its own submodel
		vec3_t mins, maxs;		//where it is now
		double movetime;		//when it last moved
		qboolean parked;		//it counts as floor, at:
		vec3_t parkmins, parkmaxs;	//the lowest place it's been seen to stop. fog lies on lifts there, and stays put when they rise out of it.
		vec3_t oldmins, oldmaxs;	//where it was parked before that
		qboolean stale;			//the floor map needs updating around it
	} mover[FOGMOVERS_MAX];
	int nummovers;
	double lastgridtime;

	//light lists
	VkBuffer lightbuf;
	VkDeviceMemory lightmem;
	qbyte *lightmap;			//persistently mapped
	VkDeviceSize lightstride;
	unsigned int lightseq;
} volfog;
struct volfog_push
{
	vec4_t eye;
	vec4_t rays[4];
	vec4_t fogcolour;
	vec4_t fogparms;
	vec4_t slice;
};

void VKBE_VolFog_Shutdown(void)
{
	if (volfog.pipeline)
		vkDestroyPipeline(vk.device, volfog.pipeline, vkallocationcb);
	if (volfog.layout)
		vkDestroyPipelineLayout(vk.device, volfog.layout, vkallocationcb);
	if (volfog.pool)
		vkDestroyDescriptorPool(vk.device, volfog.pool, vkallocationcb);
	if (volfog.dsl)
		vkDestroyDescriptorSetLayout(vk.device, volfog.dsl, vkallocationcb);
	if (volfog.grid.image)
		VK_DestroyVkTexture(&volfog.grid);
	if (volfog.lighting[0].image)
		VK_DestroyVkTexture(&volfog.lighting[0]);
	if (volfog.lighting[1].image)
		VK_DestroyVkTexture(&volfog.lighting[1]);
	{
		int i;
		for (i = 0; i < FOGLIGHTS_MAX; i++)
		{
			if (volfog.shadowfb[i])
				vkDestroyFramebuffer(vk.device, volfog.shadowfb[i], vkallocationcb);
			if (volfog.shadowlayerview[i])
				vkDestroyImageView(vk.device, volfog.shadowlayerview[i], vkallocationcb);
		}
	}
	if (volfog.shadow.image)
		VK_DestroyVkTexture(&volfog.shadow);
	if (volfog.floor.buf)
		vkDestroyBuffer(vk.device, volfog.floor.buf, vkallocationcb);
	if (volfog.floor.mem)
	{
		vkUnmapMemory(vk.device, volfog.floor.mem);
		vkFreeMemory(vk.device, volfog.floor.mem, vkallocationcb);
	}
	if (volfog.lightbuf)
		vkDestroyBuffer(vk.device, volfog.lightbuf, vkallocationcb);
	if (volfog.lightmem)
	{
		vkUnmapMemory(vk.device, volfog.lightmem);
		vkFreeMemory(vk.device, volfog.lightmem, vkallocationcb);
	}
	memset(&volfog, 0, sizeof(volfog));
	shaderstate.volfog_active = false;
#ifdef RTLIGHTS
	Sh_FogLights_Purge();
#endif
}

//a view-aligned 3D image the size of the grid, in general layout (written by compute, sampled by shaders), cleared to the given colour.
static qboolean VKBE_VolFog_Create3D(vk_image_t *img, image_t *q, const char *name, float clearr, float clearg, float clearb, float cleara)
{
	VkImageCreateInfo imginfo = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	VkImageViewCreateInfo ivci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	VkSamplerCreateInfo sampinfo = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	VkClearColorValue clear;
	struct vk_fencework *work;

	clear.float32[0] = clearr;
	clear.float32[1] = clearg;
	clear.float32[2] = clearb;
	clear.float32[3] = cleara;

	imginfo.imageType = VK_IMAGE_TYPE_3D;
	imginfo.format = VK_FORMAT_R16G16B16A16_SFLOAT;
	imginfo.extent.width = VOLFOG_WIDTH;
	imginfo.extent.height = VOLFOG_HEIGHT;
	imginfo.extent.depth = VOLFOG_SLICES;
	imginfo.mipLevels = 1;
	imginfo.arrayLayers = 1;
	imginfo.samples = VK_SAMPLE_COUNT_1_BIT;
	imginfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	imginfo.usage = VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	imginfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	imginfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(vk.device, &imginfo, vkallocationcb, &img->image) != VK_SUCCESS)
	{
		img->image = VK_NULL_HANDLE;
		return false;
	}
	DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)img->image, name);
	VK_AllocateBindImageMemory(img, true);

	ivci.image = img->image;
	ivci.viewType = VK_IMAGE_VIEW_TYPE_3D;
	ivci.format = imginfo.format;
	ivci.components.r = VK_COMPONENT_SWIZZLE_R;
	ivci.components.g = VK_COMPONENT_SWIZZLE_G;
	ivci.components.b = VK_COMPONENT_SWIZZLE_B;
	ivci.components.a = VK_COMPONENT_SWIZZLE_A;
	ivci.subresourceRange = range;
	VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &img->view));

	sampinfo.minFilter = sampinfo.magFilter = VK_FILTER_LINEAR;
	sampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampinfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampinfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampinfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampinfo.mipLodBias = 0.0;
	sampinfo.anisotropyEnable = VK_FALSE;
	sampinfo.maxAnisotropy = 1.0;
	sampinfo.compareEnable = VK_FALSE;
	sampinfo.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
	sampinfo.minLod = 0;
	sampinfo.maxLod = 0;
	sampinfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
	sampinfo.unnormalizedCoordinates = VK_FALSE;
	VK_CreateSamplerInfo(&sampinfo, img);

	img->width = VOLFOG_WIDTH;
	img->height = VOLFOG_HEIGHT;
	img->vkformat = imginfo.format;
	img->layout = VK_IMAGE_LAYOUT_GENERAL;	//it stays in general: written by compute, sampled by shaders.

	//one-off: into general, and cleared.
	work = VK_FencedBegin(NULL, 0);
	set_image_layout(work->cbuf, img->image, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_LAYOUT_UNDEFINED,	0,								VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
			VK_IMAGE_LAYOUT_GENERAL,	VK_ACCESS_TRANSFER_WRITE_BIT,	VK_PIPELINE_STAGE_TRANSFER_BIT);
	vkCmdClearColorImage(work->cbuf, img->image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
	set_image_layout(work->cbuf, img->image, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_LAYOUT_GENERAL,	VK_ACCESS_TRANSFER_WRITE_BIT,	VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_IMAGE_LAYOUT_GENERAL,	VK_ACCESS_SHADER_READ_BIT,		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
	VK_FencedSubmit(work);

	memset(q, 0, sizeof(*q));
	q->vkimage = img;
	q->status = TEX_LOADED;
	q->width = VOLFOG_WIDTH;
	q->height = VOLFOG_HEIGHT;
	return true;
}

//the grid image. created on first use, cleared to 'no fog' so it's harmless to bind before anything has filled it.
static texid_t VKBE_VolFog_Texture(void)
{
	if (volfog.grid.image)
		return &volfog.q_grid;
	if (volfog.failed || !VKBE_VolFog_Create3D(&volfog.grid, &volfog.q_grid, "Fog Grid", 0, 0, 0, 1))
	{
		volfog.failed = true;
		return NULL;
	}
	return &volfog.q_grid;
}

//the shadow atlas: a depth array with one 3*2-face layer per fog light, plus per-layer framebuffers to render them.
static qboolean VKBE_FogShadow_Create(void)
{
	VkImageCreateInfo imginfo = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	VkImageViewCreateInfo ivci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	VkSamplerCreateInfo sampinfo = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	VkFramebufferCreateInfo fbinfo = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
	VkImageMemoryBarrier imb = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	VkClearDepthStencilValue cleardepth = {1, 0};
	VkImageSubresourceRange range;
	VkImageAspectFlags aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
	struct vk_fencework *work;
	unsigned int i;

	if (VKBE_RT_DepthFormatHasStencil(vk.depthformat))
		aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;	//layout transitions and clears must cover both aspects.

	imginfo.imageType = VK_IMAGE_TYPE_2D;
	imginfo.format = vk.depthformat;
	imginfo.extent.width = FOGSHADOW_TILE*3;
	imginfo.extent.height = FOGSHADOW_TILE*2;
	imginfo.extent.depth = 1;
	imginfo.mipLevels = 1;
	imginfo.arrayLayers = FOGLIGHTS_MAX;
	imginfo.samples = VK_SAMPLE_COUNT_1_BIT;
	imginfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	imginfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	imginfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	imginfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(vk.device, &imginfo, vkallocationcb, &volfog.shadow.image) != VK_SUCCESS)
	{
		volfog.shadow.image = VK_NULL_HANDLE;
		return false;
	}
	DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)volfog.shadow.image, "Fog Shadow Atlas");
	VK_AllocateBindImageMemory(&volfog.shadow, true);

	//the whole array, for the compute shader
	ivci.image = volfog.shadow.image;
	ivci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
	ivci.format = imginfo.format;
	ivci.components.r = VK_COMPONENT_SWIZZLE_R;
	ivci.components.g = VK_COMPONENT_SWIZZLE_G;
	ivci.components.b = VK_COMPONENT_SWIZZLE_B;
	ivci.components.a = VK_COMPONENT_SWIZZLE_A;
	ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	ivci.subresourceRange.baseMipLevel = 0;
	ivci.subresourceRange.levelCount = 1;
	ivci.subresourceRange.baseArrayLayer = 0;
	ivci.subresourceRange.layerCount = FOGLIGHTS_MAX;
	VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &volfog.shadow.view));

	//each layer, to render into
	fbinfo.renderPass = VK_GetRenderPass(RP_DEPTHONLY);
	fbinfo.attachmentCount = 1;
	fbinfo.width = imginfo.extent.width;
	fbinfo.height = imginfo.extent.height;
	fbinfo.layers = 1;
	for (i = 0; i < FOGLIGHTS_MAX; i++)
	{
		ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		ivci.subresourceRange.baseArrayLayer = i;
		ivci.subresourceRange.layerCount = 1;
		VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &volfog.shadowlayerview[i]));
		fbinfo.pAttachments = &volfog.shadowlayerview[i];
		VkAssert(vkCreateFramebuffer(vk.device, &fbinfo, vkallocationcb, &volfog.shadowfb[i]));
	}

	//depth comparison, filtered (as rtlights' shadowmaps)
	sampinfo.minFilter = sampinfo.magFilter = VK_FILTER_LINEAR;
	sampinfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampinfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampinfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampinfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampinfo.mipLodBias = 0.0;
	sampinfo.anisotropyEnable = VK_FALSE;
	sampinfo.maxAnisotropy = 1.0;
	sampinfo.compareEnable = VK_TRUE;
	sampinfo.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
	sampinfo.minLod = 0;
	sampinfo.maxLod = 0;
	sampinfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
	sampinfo.unnormalizedCoordinates = VK_FALSE;
	VK_CreateSamplerInfo(&sampinfo, &volfog.shadow);

	volfog.shadow.width = imginfo.extent.width;
	volfog.shadow.height = imginfo.extent.height;
	volfog.shadow.vkformat = imginfo.format;
	volfog.shadow.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;	//RP_DEPTHONLY's final layout, and where every layer waits.

	//one-off: every layer cleared to 'nothing in the way', and left readable. unused layers still have to be in a valid layout to bind the array.
	range.aspectMask = aspect;
	range.baseMipLevel = 0;
	range.levelCount = 1;
	range.baseArrayLayer = 0;
	range.layerCount = FOGLIGHTS_MAX;
	work = VK_FencedBegin(NULL, 0);
	imb.srcAccessMask = 0;
	imb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	imb.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	imb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	imb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	imb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	imb.image = volfog.shadow.image;
	imb.subresourceRange = range;
	vkCmdPipelineBarrier(work->cbuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &imb);
	vkCmdClearDepthStencilImage(work->cbuf, volfog.shadow.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cleardepth, 1, &range);
	imb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	imb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	imb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	imb.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	vkCmdPipelineBarrier(work->cbuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &imb);
	VK_FencedSubmit(work);
	return true;
}

//a small persistently-mapped ring of light lists, one per dispatch, bound with a dynamic offset so nothing in flight gets rewritten.
static qboolean VKBE_FogLightBuffer_Create(void)
{
	VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	VkMemoryRequirements req;
	VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	VkDeviceSize align = max(16, vk.limits.minUniformBufferOffsetAlignment);
	void *map;

	volfog.lightstride = (sizeof(struct foglights_gpu) + align-1) & ~(align-1);
	bci.size = volfog.lightstride * FOGLIGHTS_RING;
	bci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
	bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(vk.device, &bci, vkallocationcb, &volfog.lightbuf) != VK_SUCCESS)
	{
		volfog.lightbuf = VK_NULL_HANDLE;
		return false;
	}
	vkGetBufferMemoryRequirements(vk.device, volfog.lightbuf, &req);
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = vk_find_memory_try(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (mai.memoryTypeIndex == ~0u)
		return false;
	if (vkAllocateMemory(vk.device, &mai, vkallocationcb, &volfog.lightmem) != VK_SUCCESS)
	{
		volfog.lightmem = VK_NULL_HANDLE;
		return false;
	}
	VkAssert(vkBindBufferMemory(vk.device, volfog.lightbuf, volfog.lightmem, 0));
	if (vkMapMemory(vk.device, volfog.lightmem, 0, bci.size, 0, &map) != VK_SUCCESS)
		return false;
	volfog.lightmap = map;
	memset(volfog.lightmap, 0, bci.size);
	return true;
}

//the floor map's storage: two halves, the shader reads one while the cpu fills the other.
static qboolean VKBE_FloorMap_Create(void)
{
	VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	VkMemoryRequirements req;
	VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	void *map;
	bci.size = sizeof(float) * FLOORMAP_CELLS * 2;
	bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(vk.device, &bci, vkallocationcb, &volfog.floor.buf) != VK_SUCCESS)
	{
		volfog.floor.buf = VK_NULL_HANDLE;
		return false;
	}
	vkGetBufferMemoryRequirements(vk.device, volfog.floor.buf, &req);
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = vk_find_memory_try(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (mai.memoryTypeIndex == ~0u)
		return false;
	if (vkAllocateMemory(vk.device, &mai, vkallocationcb, &volfog.floor.mem) != VK_SUCCESS)
	{
		volfog.floor.mem = VK_NULL_HANDLE;
		return false;
	}
	VkAssert(vkBindBufferMemory(vk.device, volfog.floor.buf, volfog.floor.mem, 0));
	if (vkMapMemory(vk.device, volfog.floor.mem, 0, bci.size, 0, &map) != VK_SUCCESS)
		return false;
	volfog.floor.map = map;
	memset(volfog.floor.map, 0, bci.size);
	return true;
}

//fills one column of the floor map: for each cell, the height of the floor below it (solid cells take the floor they're part of).
//one column of floor heights, traced down at a single point. solid[k] marks cells that point finds inside a wall or floor.
//liquids count as floor (fog lies on a pond, not at its bottom), and cells inside them are marked as liquid so they get no fog.
//kind[k] says if the floor is lava (1) or slime (6).
static void VKBE_FloorMap_ColumnAt(float *col, qboolean *solid, qbyte *kind, const vec3_t min, float px, float py)
{
	model_t *mod = cl.worldmodel;
	vec3_t p, end;
	trace_t tr;
	int k = FLOORMAP_D-1;
	float floorz = min[2] - 512;	//'a long way down' until we find something
	float surfz = -FLOORMAP_NONE;	//the liquid surface the last trace landed on, if it did
	float cellz;
	unsigned int c;
	int m;
	qbyte floorkind;

	memset(kind, 0, sizeof(*kind)*FLOORMAP_D);
	p[0] = px;
	p[1] = py;
	while (k >= 0)
	{
		cellz = min[2] + (k+0.5)*FLOORMAP_CELLZ;
		p[2] = cellz;
		c = mod->funcs.PointContents(mod, NULL, p);
		if (c & MASK_WORLDSOLID)
		{	//inside a wall or floor: belongs to the floor above it, if there was one.
			col[k] = (floorz < cellz+FLOORMAP_CELLZ && floorz > min[2]-512)?floorz:FLOORMAP_NONE;	//just under a floor: that floor. deeper in (walls, ceilings): no floor, so the shader doesn't blend it in.
			solid[k] = true;
			k--;
			continue;
		}
		if (c & MASK_WATER)
		{	//in a liquid: no fog here. note where its surface is, so the fog stops right at it.
			if (surfz < cellz)
				surfz = cellz + FLOORMAP_CELLZ*0.5;	//(started under the surface: assume it's just above)
			col[k] = FLOORMAP_LIQUID + surfz;
			solid[k] = false;
			k--;
			continue;
		}
		//open air: find the floor (or liquid surface) below, and every cell down to it shares it.
		VectorCopy(p, end);
		end[2] = min[2] - 512;
		memset(&tr, 0, sizeof(tr));
		if (mod->funcs.NativeTrace(mod, 0, NULL, NULL, p, end, vec3_origin, vec3_origin, false, MASK_WORLDSOLID|MASK_WATER, &tr) && tr.fraction < 1)
			floorz = tr.endpos[2];
		else
			floorz = end[2];
		floorz = min(floorz, cellz);	//(a trace that starts touching a surface may not move at all)
		{
			vec3_t below;
			VectorSet(below, p[0], p[1], floorz - 1);
			c = mod->funcs.PointContents(mod, NULL, below);
			surfz = (c & MASK_WATER)?floorz:-FLOORMAP_NONE;
			floorkind = (c & FTECONTENTS_LAVA)?1:((c & FTECONTENTS_SLIME)?6:0);
		}
		col[k] = floorz;	//this cell always gets it, so we always move on.
		kind[k] = floorkind;
		solid[k] = false;
		for (k--; k >= 0 && min[2] + (k+0.5)*FLOORMAP_CELLZ > floorz; k--)
		{
			col[k] = floorz;
			solid[k] = false;
			kind[k] = floorkind;
		}
	}

	//lifts etc: where they're parked, their tops are floors for the air above them. (they're nearly all boxes, so just use their bounds.)
	for (m = 0; m < volfog.nummovers; m++)
	{
		const struct fogmover_s *mv = &volfog.mover[m];
		float top = mv->parkmaxs[2];
		if (!mv->parked || px < mv->parkmins[0] || px > mv->parkmaxs[0] || py < mv->parkmins[1] || py > mv->parkmaxs[1])
			continue;
		for (k = 0; k < FLOORMAP_D; k++)
		{
			cellz = min[2] + (k+0.5)*FLOORMAP_CELLZ;
			if (solid[k] || cellz < mv->parkmins[2])
				continue;
			if (cellz <= top)
			{	//inside it: treated like the inside of world floors and walls.
				col[k] = (top < cellz+FLOORMAP_CELLZ)?top:FLOORMAP_NONE;
				solid[k] = true;
			}
			else if (col[k] < top)	//(cells above some other floor or liquid higher up already have something higher)
			{
				col[k] = top;
				kind[k] = 0;
			}
		}
	}
}

//a cell's floor is the highest floor found under any of a few points across it, so narrow walkways and ledges narrower than a cell still count as floor.
//points that land inside a wall at that height are ignored, so walls don't drag the floor up beside them. if any point is in a liquid, the cell is liquid.
static void VKBE_FloorMap_Column(float *out, const vec3_t min, int x, int y)
{
	static const float ofs[5][2] = {{0,0}, {-0.375,-0.375}, {0.375,-0.375}, {-0.375,0.375}, {0.375,0.375}};
	float col[5][FLOORMAP_D];
	qboolean solid[5][FLOORMAP_D];
	qbyte kind[5][FLOORMAP_D];
	int i, k;
	float cx = min[0] + (x+0.5)*FLOORMAP_CELLXY;
	float cy = min[1] + (y+0.5)*FLOORMAP_CELLXY;
	for (i = 0; i < 5; i++)
		VKBE_FloorMap_ColumnAt(col[i], solid[i], kind[i], min, cx + ofs[i][0]*FLOORMAP_CELLXY, cy + ofs[i][1]*FLOORMAP_CELLXY);
	for (k = 0; k < FLOORMAP_D; k++)
	{
		float best = col[0][k], liquid = -1;
		qboolean found = !solid[0][k];
		int open = 0, lava = 0, slime = 0;
		for (i = 0; i < 5; i++)
		{
			if (solid[i][k])
				continue;
			if (col[i][k] >= FLOORMAP_LIQUID*0.5)
			{
				liquid = max(liquid, col[i][k]);
				continue;
			}
			if (!found || col[i][k] > best)
				best = col[i][k];
			found = true;
			open++;
			lava += kind[i][k]==1;
			slime += kind[i][k]==6;
		}
		if (lava || slime)	//(rounded to fifths)
			best += FLOORMAP_KIND * ((lava*5+open/2)/open + 6*((slime*5+open/2)/open));
		out[(k*FLOORMAP_W + y)*FLOORMAP_W + x] = (liquid >= 0)?liquid:best;
	}
}

//notices lifts, doors etc that have moved, to get the shadowmaps around them updated, and where they park, to update the floor map.
static void VKBE_FogMovers_Update(void)
{
	int i, m, x, y, s, budget = 256;
	int lo[2], hi[2];
	struct fogmover_s *mv;
	for (i = 0; i < cl_numvisedicts; i++)
	{
		entity_t *e = &cl_visedicts[i];
		vec3_t mins, maxs;
		if (!e->model || e->model->loadstate != MLS_LOADED || e->model->type != mod_brush || e->model->submodelof != cl.worldmodel || e->model == cl.worldmodel)
			continue;	//only the map's own moving parts. (not ammo boxes)
		if (e->angles[0] || e->angles[1] || e->angles[2] || e->shaderRGBAf[3] < 1)
			continue;	//rotating things' bounds aren't much like them, and see-through things aren't floors.
		VectorAdd(e->origin, e->model->mins, mins);
		VectorAdd(e->origin, e->model->maxs, maxs);
		for (m = 0; m < volfog.nummovers; m++)
			if (volfog.mover[m].model == e->model)
				break;
		if (m == volfog.nummovers)
		{	//first time we've seen it
			if (m == FOGMOVERS_MAX)
				continue;
			volfog.nummovers++;
			mv = &volfog.mover[m];
			memset(mv, 0, sizeof(*mv));
			mv->model = e->model;
		}
		else
		{
			mv = &volfog.mover[m];
			if (VectorCompare(mins, mv->mins) && VectorCompare(maxs, mv->maxs))
			{	//hasn't moved. once it's been still for a second, it's parked. (trains that keep going never are)
				if (realtime - mv->movetime > 1 && !mv->stale && (!mv->parked || mins[2] < mv->parkmins[2]))
				{
					VectorCopy(mv->parked?mv->parkmins:mins, mv->oldmins);
					VectorCopy(mv->parked?mv->parkmaxs:maxs, mv->oldmaxs);
					VectorCopy(mins, mv->parkmins);
					VectorCopy(maxs, mv->parkmaxs);
					mv->parked = true;
					mv->stale = true;
				}
				continue;
			}
		}
		VectorCopy(mins, mv->mins);
		VectorCopy(maxs, mv->maxs);
		mv->movetime = realtime;

		//its shadow has moved too.
		for (s = 0; s < FOGLIGHTS_STATIC; s++)
		{
			float d, dist = 0;
			if (!volfog.slot[s].light)
				continue;
			for (x = 0; x < 3; x++)
			{
				d = max(max(mins[x]-volfog.slot[s].origin[x], volfog.slot[s].origin[x]-maxs[x]), 0);
				dist += d*d;
			}
			if (dist < volfog.slot[s].radius*volfog.slot[s].radius)
				volfog.slot[s].dirty = true;
		}
	}

	if (!volfog.floor.valid)
		return;	//the first map's still being built. they're all gone over once it's done.
	for (m = 0, mv = volfog.mover; m < volfog.nummovers && budget > 0; m++, mv++)
	{	//redo the columns it was parked in and is parked in now. (written straight into the live map: a frame seeing half an update does no harm.)
		if (!mv->stale)
			continue;
		for (i = 0; i < 2; i++)
		{
			lo[i] = floor((min(mv->parkmins[i], mv->oldmins[i]) - volfog.floor.livemin[i]) / FLOORMAP_CELLXY);
			hi[i] = floor((max(mv->parkmaxs[i], mv->oldmaxs[i]) - volfog.floor.livemin[i]) / FLOORMAP_CELLXY);
			lo[i] = bound(0, lo[i], FLOORMAP_W);
			hi[i] = bound(-1, hi[i], FLOORMAP_W-1);
		}
		for (y = lo[1]; y <= hi[1]; y++)
			for (x = lo[0]; x <= hi[0]; x++, budget--, volfogdbg.movercols++)
				VKBE_FloorMap_Column(volfog.floor.map + volfog.floor.live*FLOORMAP_CELLS, volfog.floor.livemin, x, y);
		mv->stale = false;
	}
}

//keeps the floor map centred on the player: rebuilds it (spread over a few frames) when the player's moved far enough from its centre.
static void VKBE_FloorMap_Update(void)
{
	vec3_t want;
	int i;
	double start;
	float budget;
	if (!volfog.floor.map || !cl.worldmodel || cl.worldmodel->loadstate != MLS_LOADED || !cl.worldmodel->funcs.NativeTrace || !cl.worldmodel->funcs.PointContents)
		return;
	if (volfog.floor.model != cl.worldmodel)
	{	//new map: the old one means nothing.
		volfog.floor.model = cl.worldmodel;
		volfog.floor.valid = false;
		volfog.floor.building = false;
		volfog.nummovers = 0;
	}
	volfog.floor.framessinceswap++;

	//cover the whole world if it fits (most maps do, so it never needs rebuilding, and distant water and floors are always known).
	//otherwise centre on the player's view, snapped so it only moves now and then, without wasting any of it past the edges of the world.
	for (i = 0; i < 3; i++)
	{
		float size = (i==2)?FLOORMAP_D*FLOORMAP_CELLZ:FLOORMAP_W*FLOORMAP_CELLXY;
		float cell = (i==2)?FLOORMAP_CELLZ:FLOORMAP_CELLXY;
		float lo = floor(cl.worldmodel->mins[i] / cell) * cell;
		float hi = ceil(cl.worldmodel->maxs[i] / cell) * cell;
		if (hi - lo <= size)
			want[i] = lo - floor((size - (hi - lo)) / 2 / cell) * cell;
		else
			want[i] = bound(lo, floor(r_refdef.vieworg[i] / 256 + 0.5) * 256 - size/2, hi - size);
	}

	if (!volfog.floor.building)
	{
		qboolean stale = !volfog.floor.valid ||
			fabs(want[0]-volfog.floor.livemin[0]) > 1024 || fabs(want[1]-volfog.floor.livemin[1]) > 1024 || fabs(want[2]-volfog.floor.livemin[2]) > 256;
		if (!stale || volfog.floor.framessinceswap < 4)	//(the spare half may still be in use by frames in flight for a few frames after a swap)
			return;
		VectorCopy(want, volfog.floor.buildmin);
		volfog.floor.nextcol = 0;
		volfog.floor.building = true;
	}

	//spread over as many frames as it takes, so there's no hitch. the first one gets more time, as fog has no floors until it's done.
	budget = volfog.floor.valid?0.0005:0.002;
	start = Sys_DoubleTime();
	for (; volfog.floor.nextcol < FLOORMAP_W*FLOORMAP_W && ((volfog.floor.nextcol&31) || Sys_DoubleTime()-start < budget); volfog.floor.nextcol++)
		VKBE_FloorMap_Column(volfog.floor.map + (!volfog.floor.live)*FLOORMAP_CELLS, volfog.floor.buildmin, volfog.floor.nextcol%FLOORMAP_W, volfog.floor.nextcol/FLOORMAP_W);
	if (volfog.floor.nextcol == FLOORMAP_W*FLOORMAP_W)
	{	//finished: swap it in.
		volfog.floor.live = !volfog.floor.live;
		VectorCopy(volfog.floor.buildmin, volfog.floor.livemin);
		if (!volfog.floor.valid)
			volfog.floor.fadestart = realtime;
		volfog.floor.valid = true;
		for (i = 0; i < volfog.nummovers; i++)
			volfog.mover[i].stale = volfog.mover[i].parked;	//they may have parked since their part of it was done
		volfog.floor.building = false;
		volfog.floor.framessinceswap = 0;
	}
}

static qboolean VKBE_VolFog_Setup(void)
{
	VkDescriptorSetLayoutBinding binding[6];
	VkDescriptorSetLayoutCreateInfo dslci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	VkDescriptorPoolSize poolsize[4] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
	VkDescriptorSetLayout layouts[2];
	VkDescriptorBufferInfo lightinfo, floorinfo;
	VkDescriptorImageInfo shadowinfo, lightoutinfo[2], historyinfo[2];
	VkWriteDescriptorSet writes[12];
	int i, p;
	VkDescriptorPoolCreateInfo dpci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	VkDescriptorSetAllocateInfo dsai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
	VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct volfog_push)};
	VkPipelineLayoutCreateInfo plci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	VkShaderModuleCreateInfo smci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	VkComputePipelineCreateInfo cpci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
	VkDescriptorImageInfo imginfo;
	VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
	VkShaderModule module;
	VkQueueFamilyProperties qprops[64];
	uint32_t qcount = countof(qprops);
	qboolean compute;

	if (volfog.pipeline)
		return true;
	if (volfog.failed)
		return false;

	//the graphics queue we use has to do compute too (vulkan guarantees one such family exists, but not that it's the one we picked).
	vkGetPhysicalDeviceQueueFamilyProperties(vk.gpu, &qcount, qprops);
	compute = vk.queuefam[0] < qcount && (qprops[vk.queuefam[0]].queueFlags & VK_QUEUE_COMPUTE_BIT);
	if (!compute || !VKBE_VolFog_Texture() || !VKBE_FogShadow_Create() || !VKBE_FogLightBuffer_Create() ||
		!VKBE_VolFog_Create3D(&volfog.lighting[0], &volfog.q_lighting[0], "Fog Lighting 0", 0, 0, 0, 0) ||
		!VKBE_VolFog_Create3D(&volfog.lighting[1], &volfog.q_lighting[1], "Fog Lighting 1", 0, 0, 0, 0) ||
		!VKBE_FloorMap_Create())
	{
		Con_Printf(CON_WARNING"Lit/volumetric fog unavailable: %s. Using standard fog.\n", compute?"couldn't create the fog's images or buffers":"the graphics queue has no compute support");
		volfog.failed = true;
		return false;
	}

	memset(binding, 0, sizeof(binding));
	binding[0].binding = 0;
	binding[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;	//the grid
	binding[1].binding = 1;
	binding[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;	//this frame's lights
	binding[2].binding = 2;
	binding[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;	//their shadowmaps
	binding[3].binding = 3;
	binding[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;	//this frame's map-light lighting
	binding[4].binding = 4;
	binding[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;	//last frame's, to smooth with
	binding[5].binding = 5;
	binding[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;	//volumetric: the floor map
	for (i = 0; i < 6; i++)
	{
		binding[i].descriptorCount = 1;
		binding[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	dslci.bindingCount = 6;
	dslci.pBindings = binding;
	VkAssert(vkCreateDescriptorSetLayout(vk.device, &dslci, vkallocationcb, &volfog.dsl));

	dpci.maxSets = 2;
	dpci.poolSizeCount = 4;
	dpci.pPoolSizes = poolsize;
	VkAssert(vkCreateDescriptorPool(vk.device, &dpci, vkallocationcb, &volfog.pool));
	layouts[0] = layouts[1] = volfog.dsl;
	dsai.descriptorPool = volfog.pool;
	dsai.descriptorSetCount = 2;
	dsai.pSetLayouts = layouts;
	VkAssert(vkAllocateDescriptorSets(vk.device, &dsai, volfog.sets));

	//two sets that swap which lighting volume is written and which is last frame's. nothing in them changes afterwards (the light list moves via the dynamic offset).
	imginfo.sampler = VK_NULL_HANDLE;
	imginfo.imageView = volfog.grid.view;
	imginfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	lightinfo.buffer = volfog.lightbuf;
	lightinfo.offset = 0;
	lightinfo.range = sizeof(struct foglights_gpu);
	shadowinfo.sampler = volfog.shadow.sampler;
	shadowinfo.imageView = volfog.shadow.view;
	shadowinfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	floorinfo.buffer = volfog.floor.buf;
	floorinfo.offset = 0;
	floorinfo.range = VK_WHOLE_SIZE;
	for (p = 0; p < 2; p++)
	{
		lightoutinfo[p].sampler = VK_NULL_HANDLE;
		lightoutinfo[p].imageView = volfog.lighting[p].view;
		lightoutinfo[p].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		historyinfo[p].sampler = volfog.lighting[!p].sampler;
		historyinfo[p].imageView = volfog.lighting[!p].view;
		historyinfo[p].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		for (i = 0; i < 6; i++)
		{
			VkWriteDescriptorSet *w = &writes[p*6+i];
			*w = write;
			w->dstSet = volfog.sets[p];
			w->dstBinding = i;
			w->descriptorCount = 1;
			w->descriptorType = binding[i].descriptorType;
		}
		writes[p*6+0].pImageInfo = &imginfo;
		writes[p*6+1].pBufferInfo = &lightinfo;
		writes[p*6+2].pImageInfo = &shadowinfo;
		writes[p*6+3].pImageInfo = &lightoutinfo[p];
		writes[p*6+4].pImageInfo = &historyinfo[p];
		writes[p*6+5].pBufferInfo = &floorinfo;
	}
	vkUpdateDescriptorSets(vk.device, 12, writes, 0, NULL);

	plci.setLayoutCount = 1;
	plci.pSetLayouts = &volfog.dsl;
	plci.pushConstantRangeCount = 1;
	plci.pPushConstantRanges = &push;
	VkAssert(vkCreatePipelineLayout(vk.device, &plci, vkallocationcb, &volfog.layout));

	smci.codeSize = sizeof(volfog_grid_spv);
	smci.pCode = volfog_grid_spv;
	VkAssert(vkCreateShaderModule(vk.device, &smci, vkallocationcb, &module));
	cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	cpci.stage.module = module;
	cpci.stage.pName = "main";
	cpci.layout = volfog.layout;
	if (vkCreateComputePipelines(vk.device, VK_NULL_HANDLE, 1, &cpci, vkallocationcb, &volfog.pipeline) != VK_SUCCESS)
		volfog.pipeline = VK_NULL_HANDLE;
	vkDestroyShaderModule(vk.device, module, vkallocationcb);
	if (!volfog.pipeline)
	{
		Con_Printf(CON_WARNING"Lit/volumetric fog unavailable: couldn't create the compute pipeline. Using standard fog.\n");
		volfog.failed = true;
		return false;
	}
	return true;
}

//renders one light's cube shadowmap into its atlas layer. each light is its own nested render target (like ssao's prepass), submitted ahead of the fog's compute work.
static void VKBE_FogShadow_Render(dlight_t *l, unsigned int layer)
{
	struct vk_rendertarg rt;
	VkClearValue clear;
	pxrect_t oprect = r_refdef.pxrect;
	const dlight_t *olddlight = shaderstate.curdlight;
	unsigned int oldflags = shaderstate.flags;
	texnums_t *oldtexnums = shaderstate.curtexnums;
	batch_t *oldbatch = shaderstate.curbatch;
	static texnums_t notextures;	//nothing loaded
	static batch_t nobatch;			//no lightmaps
	int i;
	vec4_t oldlightinfo;
	Vector4Copy(shaderstate.lightinfo, oldlightinfo);

	memset(&rt, 0, sizeof(rt));
	rt.width = FOGSHADOW_TILE*3;
	rt.height = FOGSHADOW_TILE*2;
	rt.rpassflags = RP_SAMPLED;	//nothing else, so the pipelines match RP_DEPTHONLY.
	clear.depthStencil.depth = 1;
	clear.depthStencil.stencil = 0;
	rt.restartinfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	rt.restartinfo.renderPass = VK_GetRenderPass(RP_DEPTHONLY);
	rt.restartinfo.framebuffer = volfog.shadowfb[layer];
	rt.restartinfo.renderArea.extent.width = rt.width;
	rt.restartinfo.renderArea.extent.height = rt.height;
	rt.restartinfo.clearValueCount = 1;
	rt.restartinfo.pClearValues = &clear;
	VKBE_RT_Begin(&rt);
	shaderstate.flags = 0;		//whatever was drawn last may have left depth testing (and thus depth writes) forced off.
	//the depth-only draws still look at the 'current' surface's textures and batch, which may be nothing at all this early in the frame
	//(eg: when the last thing drawn was the menu).
	for (i = 0; i < MAXRLIGHTMAPS; i++)
	{
		nobatch.lightmap[i] = -1;
		nobatch.lmlightstyle[i] = INVALID_LIGHTSTYLE;
	}
	shaderstate.curtexnums = &notextures;
	shaderstate.curbatch = &nobatch;
	shaderstate.curdlight = l;	//entities skip casting shadows from lights they own (a muzzle flash inside the player).
	VectorCopy(l->origin, shaderstate.lightinfo);	//for culling entities that can't reach the light.
	shaderstate.lightinfo[3] = l->radius;
	Sh_RenderFogShadowFaces(l, FOGSHADOW_TILE);
	shaderstate.curdlight = olddlight;
	Vector4Copy(oldlightinfo, shaderstate.lightinfo);
	shaderstate.flags = oldflags;
	shaderstate.curtexnums = oldtexnums;
	shaderstate.curbatch = oldbatch;
	VKBE_RT_End(&rt);
	r_refdef.pxrect = oprect;

	volfog.slot[layer].light = l;
	volfog.slot[layer].dirty = false;
	volfog.slot[layer].rendertime = realtime;
	VectorCopy(l->origin, volfog.slot[layer].origin);
	volfog.slot[layer].radius = l->radius;
}

//which parts of the map each light reaches, so lights are only skipped when none of the fog they light can be seen.
//(going by whether the light itself can be seen made the fog's brightness jump about as the player moved.)
static struct
{
	model_t *model;
	size_t rowbytes, count;
	qbyte *bits;			//count*rowbytes
	struct {vec3_t origin; float radius;} *key;
} foglight_reach;
#define FOGLIGHT_REACH_MAXBYTES	(8*1024*1024)
static const qbyte *VKBE_FogLight_Reach(const dlight_t *l, size_t idx, size_t count)
{
	model_t *mod = cl.worldmodel;
	static pvsbuffer_t spherebuf, pvsbuf;
	qbyte *row;
	const qbyte *sphere, *pvs;
	size_t i;
	int clus;
	if (foglight_reach.model != mod || foglight_reach.count != count || foglight_reach.rowbytes != mod->pvsbytes)
	{
		BZ_Free(foglight_reach.bits);
		BZ_Free(foglight_reach.key);
		memset(&foglight_reach, 0, sizeof(foglight_reach));
		foglight_reach.model = mod;
		foglight_reach.count = count;
		foglight_reach.rowbytes = mod->pvsbytes;
		if (count && mod->pvsbytes && mod->funcs.ClustersInSphere && mod->funcs.ClusterForPoint && mod->funcs.ClusterPVS && count*mod->pvsbytes <= FOGLIGHT_REACH_MAXBYTES)
		{
			foglight_reach.bits = BZ_Malloc(count*mod->pvsbytes);
			foglight_reach.key = BZ_Malloc(count*sizeof(*foglight_reach.key));
			memset(foglight_reach.key, 0, count*sizeof(*foglight_reach.key));	//(lights with no radius are skipped, so none match)
		}
	}
	if (!foglight_reach.bits)
		return NULL;	//no idea
	row = foglight_reach.bits + idx*foglight_reach.rowbytes;
	if (foglight_reach.key[idx].radius != l->radius || !VectorCompare(foglight_reach.key[idx].origin, l->origin))
	{	//what's both near enough and in sight of the light.
		VectorCopy(l->origin, foglight_reach.key[idx].origin);
		foglight_reach.key[idx].radius = l->radius;
		sphere = mod->funcs.ClustersInSphere(mod, l->origin, l->radius, &spherebuf, NULL);
		clus = mod->funcs.ClusterForPoint(mod, l->origin, NULL);
		pvs = (clus >= 0)?mod->funcs.ClusterPVS(mod, clus, &pvsbuf, PVM_FAST):NULL;
		for (i = 0; i < foglight_reach.rowbytes; i++)
			row[i] = (sphere?sphere[i]:0xff) & (pvs?pvs[i]:0xff);
	}
	return row;
}

//how much a light matters to the fog in this view (lower is better), or -1 to skip it.
//what can be seen from where the viewer stands, whichever way they face. (the scene's own vis follows the view direction, which made lights drop out and fade back in as the view turned.)
static qbyte *foglight_pvs;
static pvsbuffer_t foglight_pvsbuf;

static float VKBE_FogLight_Score(dlight_t *l, float range, const qbyte *reach)
{
	vec3_t d;
	float dist;
	int clus;
	size_t i;
	if (l->radius < 48 || (l->flags & LFLAG_NOSHADOWS) || l->fov)
		return -1;	//tiny lights barely light the fog, and lights that cast no shadows would shine through walls. spotlights aren't handled (yet).
	if (VectorLength(l->color) <= 0)
		return -1;
	//(lights off to the side are kept: dropping them made them fade back in whenever the view turned towards them.)
	VectorSubtract(l->origin, r_refdef.vieworg, d);
	dist = VectorLength(d);
	if (dist - l->radius > range)
		return -1;
	if (foglight_pvs && reach)
	{	//can any of what it lights be seen from here?
		for (i = 0; i < foglight_reach.rowbytes; i++)
			if (foglight_pvs[i] & reach[i])
				break;
		if (i == foglight_reach.rowbytes)
			return -1;
	}
	else if (foglight_pvs && cl.worldmodel->funcs.ClusterForPoint)
	{	//if the light's spot can't be seen from here, nor can whatever it lights.
		clus = cl.worldmodel->funcs.ClusterForPoint(cl.worldmodel, l->origin, NULL);
		if (clus >= 0 && !(foglight_pvs[clus>>3] & (1u<<(clus&7))))
			return -1;
	}
	return dist / l->radius;
}

//keeps the best n lights (lowest scores).
static int VKBE_FogLight_Consider(dlight_t **best, float *bestscore, int count, int max, dlight_t *l, float score)
{
	int i;
	if (score < 0)
		return count;
	if (count == max && score >= bestscore[count-1])
		return count;
	if (count < max)
		count++;
	for (i = count-1; i > 0 && bestscore[i-1] > score; i--)
	{
		best[i] = best[i-1];
		bestscore[i] = bestscore[i-1];
	}
	best[i] = l;
	bestscore[i] = score;
	return count;
}

//how bright a light is in the fog, compared to how it lights the walls.
static float VKBE_FogLight_Scale(const dlight_t *l)
{
	extern cvar_t r_fog_lit_flame, r_fog_lit_fixture, r_fog_lit_fill;
	switch(l->fogclass)
	{
	case FOGCLASS_FLAME:	return max(0, r_fog_lit_flame.value);
	case FOGCLASS_FILL:		return max(0, r_fog_lit_fill.value);
	case FOGCLASS_OWN:		return l->fogscale;
	default:				return max(0, r_fog_lit_fixture.value);
	}
}

static void VKBE_FogLight_Write(struct foglight_gpu *g, dlight_t *l, unsigned int layer, float fade)
{
	extern cvar_t r_shadow_shadowmapping_nearclip, r_shadow_shadowmapping_bias;
	float m[16];
	float nc = l->nearclip?l->nearclip:r_shadow_shadowmapping_nearclip.value;
	float scale = (FOGSHADOW_TILE-4) / (float)FOGSHADOW_TILE;
	float texw = FOGSHADOW_TILE*3, texh = FOGSHADOW_TILE*2;
	vec3_t bright = {1,1,1};
	int r;

	Matrix4x4_CM_LightMatrixFromAxis(m, l->axis[0], l->axis[1], l->axis[2], l->origin);
	for (r = 0; r < 3; r++)
		Vector4Set(g->mat[r], m[r], m[4+r], m[8+r], m[12+r]);

	//same as VKBE_SetupForShadowMap, for a full-sized tile.
	g->shadowproj[0] = scale * (1.0-(1.0/texw)) * 0.5/3.0;
	g->shadowproj[1] = -scale * (1.0-(1.0/texh)) * 0.5/2.0;
	g->shadowproj[2] = 0.5*(l->radius+nc)/(nc-l->radius);
	g->shadowproj[3] = (l->radius*nc)/(nc-l->radius) - r_shadow_shadowmapping_bias.value*nc*(1024/texh);

	if (l->style >= 0 && l->style < cl_max_lightstyles)
	{	//flickering, switchable and coloured lightstyles, as rtlights apply them.
		for (r = 0; r < 3; r++)
			bright[r] = cl_lightstyle[l->style].colours[r] * d_lightstylevalue[l->style]/255.0f;
	}
	g->prevcolour[3] = !l->fogeven;
	Vector4Set(g->originradius, l->origin[0], l->origin[1], l->origin[2], l->radius);
	Vector4Set(g->colourlayer, l->color[0]*bright[0]*fade, l->color[1]*bright[1]*fade, l->color[2]*bright[2]*fade, layer);
}

//picks the lights for this view, makes sure their shadowmaps are current, and writes the light list. returns its offset in the light buffer.
static uint32_t VKBE_FogLights_Update(float range)
{
	extern cvar_t r_fog_lit, r_fog_lit_dlights, r_fog_lit_renders;
	dlight_t *maplights, *l;
	size_t nummaplights, i;
	dlight_t *best[FOGLIGHTS_STATIC+1], *dbest[FOGLIGHTS_DYNAMIC];
	float cutoff;
	float bestscore[FOGLIGHTS_STATIC+1], dbestscore[FOGLIGHTS_DYNAMIC];
	int nbest = 0, ndbest = 0, maxd, renders, n, s, spare;
	struct foglights_gpu *out;
	uint32_t offset;
	qboolean placed[FOGLIGHTS_STATIC];

	offset = (volfog.lightseq++ % FOGLIGHTS_RING) * volfog.lightstride;
	out = (struct foglights_gpu*)(volfog.lightmap + offset);
	out->header[0] = 0;
	if (!r_fog_lit.ival)
		return offset;	//no lights, just fog.

	if (volfog.slotmodel != cl.worldmodel)
	{	//new map: whatever the layers held is gone.
		memset(volfog.slot, 0, sizeof(volfog.slot));
		volfog.slotmodel = cl.worldmodel;
	}

	foglight_pvs = NULL;
	if (cl.worldmodel->funcs.ClusterForPoint && cl.worldmodel->funcs.ClusterPVS)
	{
		int viewclus = cl.worldmodel->funcs.ClusterForPoint(cl.worldmodel, r_refdef.vieworg, NULL);
		if (viewclus >= 0)
			foglight_pvs = cl.worldmodel->funcs.ClusterPVS(cl.worldmodel, viewclus, &foglight_pvsbuf, PVM_FAST);
	}

	//map lights. one more than there's room for, to know where the cut-off is.
	maplights = Sh_FogLights(&nummaplights);
	for (i = 0; i < nummaplights; i++)
	{
		float score, scale;
		l = &maplights[i];
		if (l->radius <= 0)
			continue;
		scale = VKBE_FogLight_Scale(l);
		if (scale <= 0)
			continue;
		score = VKBE_FogLight_Score(l, range, VKBE_FogLight_Reach(l, i, nummaplights));
		if (score > 0)
			score /= sqrt(scale);	//(the brighter ones matter more)
		nbest = VKBE_FogLight_Consider(best, bestscore, nbest, FOGLIGHTS_STATIC+1, l, score);
	}
	cutoff = 0;
	if (nbest > FOGLIGHTS_STATIC)
		cutoff = bestscore[--nbest];	//the best one that didn't make it
	//moving lights
	maxd = bound(0, r_fog_lit_dlights.ival, FOGLIGHTS_DYNAMIC);
	if (maxd)
	{
		//moving lights live below RTL_FIRST, from rtlights_first up. the map's own lights are above it.
		for (i = rtlights_first, l = cl_dlights+rtlights_first; i < RTL_FIRST && i < rtlights_max; i++, l++)
		{
			if (l->radius <= 0)
				continue;
			ndbest = VKBE_FogLight_Consider(dbest, dbestscore, ndbest, maxd, l, VKBE_FogLight_Score(l, range, NULL));
		}
	}

	//map lights that already have their shadowmap keep it.
	for (s = 0; s < FOGLIGHTS_STATIC; s++)
		volfog.slot[s].selected = false;
	for (n = 0; n < nbest; n++)
	{
		placed[n] = false;
		for (s = 0; s < FOGLIGHTS_STATIC; s++)
		{
			if (volfog.slot[s].light == best[n] && volfog.slot[s].radius == best[n]->radius && VectorCompare(volfog.slot[s].origin, best[n]->origin))
			{
				volfog.slot[s].selected = true;
				volfog.slot[s].want = cutoff?bound(0, (cutoff - bestscore[n]) / (cutoff*0.3), 1):1;	//gone by the time it's swapped out
				placed[n] = true;
				break;
			}
		}
	}
	//new ones take layers that are free, or whose light can't be seen. a few per frame, so arriving somewhere new doesn't stall.
	renders = max(1, r_fog_lit_renders.ival);
	for (n = 0; n < nbest && renders > 0; n++)
	{
		if (placed[n])
			continue;
		spare = -1;
		for (s = 0; s < FOGLIGHTS_STATIC; s++)
		{
			if (volfog.slot[s].selected)
				continue;
			if (!volfog.slot[s].light || volfog.slot[s].fade <= 0)
				break;	//free
			if (volfog.slot[s].hidden)
				spare = s;
		}
		if (s == FOGLIGHTS_STATIC)
			s = spare;
		if (s >= 0)
		{
			VKBE_FogShadow_Render(best[n], s);
			volfog.slot[s].selected = true;
			volfog.slot[s].want = cutoff?bound(0, (cutoff - bestscore[n]) / (cutoff*0.3), 1):1;
			//it's only just come into view (or barely matters), so it needn't fade in: that would be more noticeable.
			volfog.slot[s].fade = volfog.slot[s].want;
			volfog.slot[s].hidden = false;
			volfog.slot[s].isnew = true;
			placed[n] = true;
			renders--;
		}
	}
	//chosen lights head for the brightness they should have, over about half a second. ones that just can't be seen from here stay as they are until their layer's needed, as they're often back soon.
	{
		double now = realtime;
		float step = bound(0, now - volfog.lastfadetime, 0.1) * 2;
		vec3_t moved;
		VectorSubtract(r_refdef.vieworg, volfog.lastfadeorg, moved);
		if (DotProduct(moved, moved) > 256*256)
			step = 1;	//somewhere else entirely (teleported, or a new map): nothing to be gentle about.
		volfog.lastfadetime = now;
		VectorCopy(r_refdef.vieworg, volfog.lastfadeorg);
		for (s = 0; s < FOGLIGHTS_STATIC; s++)
		{
			if (!volfog.slot[s].light)
				continue;
			if (volfog.slot[s].selected)
			{
				volfog.slot[s].fade = bound(volfog.slot[s].fade - step, volfog.slot[s].want, volfog.slot[s].fade + step);
				volfog.slot[s].hidden = false;
			}
			else
			{
				dlight_t *sl = volfog.slot[s].light;
				i = sl - maplights;
				volfog.slot[s].hidden = i < nummaplights && sl->radius == volfog.slot[s].radius && VectorCompare(sl->origin, volfog.slot[s].origin) && VKBE_FogLight_Score(sl, range, VKBE_FogLight_Reach(sl, i, nummaplights)) < 0;
				if (volfog.slot[s].hidden)
					continue;
				volfog.slot[s].fade -= step;
				if (volfog.slot[s].fade <= 0)
				{
					volfog.slot[s].fade = 0;
					volfog.slot[s].light = NULL;	//its layer is free
				}
			}
		}
	}
	//lights that a door or lift has just moved near get their shadows redone straight away. (no more than 25 times a second each, as some maps have trains that never stop.)
	renders = max(1, r_fog_lit_renders.ival);
	for (n = 0, i = 0; n < FOGLIGHTS_STATIC && i < renders; n++)
	{
		s = (volfog.refresh + n) % FOGLIGHTS_STATIC;
		if (volfog.slot[s].light && volfog.slot[s].dirty && fabs(realtime-volfog.slot[s].rendertime) > 0.04)
		{
			VKBE_FogShadow_Render(volfog.slot[s].light, s);
			volfogdbg.movershadows++;
			i++;
		}
	}
	//otherwise refresh one cached light per frame, round-robin, so monsters and players show up in their shadows.
	for (n = i?FOGLIGHTS_STATIC:0; n < FOGLIGHTS_STATIC; n++)
	{
		s = volfog.refresh++ % FOGLIGHTS_STATIC;
		if (volfog.slot[s].light && !R_CullSphere(volfog.slot[s].origin, volfog.slot[s].radius))	//(ones that can't be seen can wait)
		{
			VKBE_FogShadow_Render(volfog.slot[s].light, s);
			break;
		}
	}
	//moving lights are redrawn every frame.
	for (n = 0; n < ndbest; n++)
		VKBE_FogShadow_Render(dbest[n], FOGLIGHTS_STATIC+n);
	for (n = ndbest; n < FOGLIGHTS_DYNAMIC; n++)
		volfog.slot[FOGLIGHTS_STATIC+n].light = NULL;

	//the list for the compute shader
	i = 0;
	for (s = 0; s < FOGLIGHTS_STATIC; s++)
		if (volfog.slot[s].light && volfog.slot[s].fade > 0)
		{
			float f = volfog.slot[s].fade;
			VKBE_FogLight_Write(&out->light[i], volfog.slot[s].light, s, f*f*(3-2*f) * VKBE_FogLight_Scale(volfog.slot[s].light));	//smoothstep
			VectorCopy(volfog.slot[s].isnew?out->light[i].colourlayer:volfog.slot[s].lastcolour, out->light[i].prevcolour);	//(new ones let the smoothing blend them in)
			volfog.slot[s].isnew = false;
			VectorCopy(out->light[i].colourlayer, volfog.slot[s].lastcolour);
			if (R_CullSphere(volfog.slot[s].origin, volfog.slot[s].radius))
				continue;	//none of what it reaches is in view, so don't spend time on it. (its shadowmap's kept)
			i++;
		}
	out->header[3] = i;	//map lights first, smoothed over time. moving lights after.
	for (n = 0; n < ndbest; n++)
		if (!R_CullSphere(dbest[n]->origin, dbest[n]->radius))
			VKBE_FogLight_Write(&out->light[i++], dbest[n], FOGLIGHTS_STATIC+n, 1);
	out->header[0] = i;

	VKBE_SelectMode(BEM_STANDARD);
	VKBE_SelectEntity(&r_worldentity);
	return offset;
}

//fills the grid for the current view. leaves shaderstate.volfog_active saying whether the fogged shaders should use it.
static void VKBE_VolFog_GenerateGrid(void)
{
	extern cvar_t r_fog_volumetric_height, r_fog_volumetric_noise, r_fog_volumetric_size, r_fog_volumetric_wind, r_fog_volumetric_midpoint, r_fog_volumetric_floor;
	extern cvar_t r_fog_volumetric, r_fog_lit, r_fog_lit_strength, r_fog_lit_dlight_strength, r_fog_lit_scatter, r_fog_lit_clamp, r_fog_lit_debug, r_fog_lit_smoothing, r_fog_grid_range, r_fog_exp2, r_fog_linear;
	extern cvar_t r_fog_lava_strength, r_fog_lava_color, r_fog_lava_height, r_fog_slime_strength, r_fog_slime_color;
	struct volfog_push pc;
	uint32_t lightoffset;
	VkCommandBuffer cbuf;
	VkCommandBufferBeginInfo begininf = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	VkCommandBufferInheritanceInfo inh = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
	VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
	float tx, ty, zfar, znear;
	vec3_t right;
	int i, slices;

	if (r_refdef.recurse)
	{
		volfogdbg.subviews++;
		return;
	}	//reflections, refractions and portals are drawn partway through the main view: leave its grid switched on (they use standard fog themselves, see the entity uniforms). switching it off here dropped the rest of the main view to standard fog whenever water or a portal was on screen.
	shaderstate.volfog_active = false;
	if (!r_fog_volumetric.ival && !r_fog_lit.ival)
		return;	//standard fog: the normal formula, untouched.
	volfogdbg.frames++;
	if (r_refdef.flags & RDF_NOWORLDMODEL)
	{
		volfogdbg.noworld++;
		return;
	}
	if (!r_refdef.globalfog.density)
	{
		volfogdbg.nodensity++;
		return;
	}
	if ((r_refdef.flags & RDF_UNDERWATER) && cl.fog[FOGTYPE_WATER].density)
	{
		volfogdbg.underwater++;
		return;	//water fog stays standard.
	}
	if (!r_refdef.m_projection_std[11] || !r_refdef.m_projection_std[0] || !r_refdef.m_projection_std[5])
	{
		volfogdbg.projection++;
		return;	//not a normal perspective view.
	}
	if (!VKBE_VolFog_Setup())
	{
		volfogdbg.setupfail++;
		return;
	}

	znear = VOLFOG_NEAR;
	zfar = max(znear*2, r_fog_grid_range.value);

	//the floor map: where the floors and liquids are. liquids get no fog in either mode, and volumetric fog pools on the floors.
	{
		R_PROF_BEGIN(prof_floor, "fog floor map");
		VKBE_FloorMap_Update();
		VKBE_FogMovers_Update();	//(before the shadowmaps, so they know what's moved)
		R_PROF_END(prof_floor);
	}

	//lit fog: shadowmaps for the chosen lights (their own command buffers, submitted before ours), and this frame's light list.
	{
		R_PROF_BEGIN(prof_fogsh, "fog shadowmaps");
		lightoffset = VKBE_FogLights_Update(zfar);
		R_PROF_END(prof_fogsh);
	}
	{
		struct foglights_gpu *lights = (struct foglights_gpu*)(volfog.lightmap + lightoffset);
		static unsigned int seq;
		vec3_t moved;
		float weight = bound(0, r_fog_lit_smoothing.value, 0.95);
		double elapsed = realtime - volfog.lastgridtime;
		float lavalight = r_fog_lit.ival?max(0, r_fog_lava_strength.value):0;
		float slimelight = r_fog_lit.ival?max(0, r_fog_slime_strength.value):0;
		qboolean lit = lights->header[0] > 0 || lavalight || slimelight || r_fog_volumetric.ival;	//(volumetric smooths the fog's thickness the same way)

		volfog.lastgridtime = realtime;
		if (weight)	//the setting is for 60fps. blend more often = blend less each time.
			weight = min(pow(weight, bound(0.001, elapsed, 0.25) * 60), 0.98);

		lights->header[1] = max(0, r_fog_lit_strength.value);
		lights->header[2] = r_fog_lit_debug.ival;
		VectorScale(r_fog_lava_color.vec4, lavalight, lights->lava);
		lights->lava[3] = 1/max(8, r_fog_lava_height.value);
		VectorScale(r_fog_slime_color.vec4, slimelight, lights->slime);
		lights->slime[3] = (lavalight || slimelight)?1:0;

		//smoothing: each frame samples the lighting at a different depth within each cell, and blends it with last frame's (reprojected).
		//last frame's is no good if there wasn't one, the grid changed shape, or we teleported.
		VectorSubtract(r_refdef.vieworg, volfog.preveye, moved);
		if (!lit || !weight || volfog.prevnear != znear || volfog.prevfar != zfar || DotProduct(moved, moved) > 256*256)
			volfog.historyvalid = false;
		if (weight)
		{	//golden-ratio sequence: evenly covers 0-1 over time.
			float j = (seq++ % 1000) * 0.618034f;
			lights->temporal[0] = j - floor(j);
		}
		else
			lights->temporal[0] = 0.5;	//middle of each cell, as without smoothing
		lights->temporal[1] = 1-weight;	//how much of this frame's sample to take
		lights->temporal[2] = volfog.historyvalid;
		lights->temporal[3] = bound(0, r_fog_lit_scatter.value, 0.9);
		VectorCopy(volfog.preveye, lights->preveye);		lights->preveye[3] = 0;
		VectorCopy(volfog.prevfwd, lights->prevfwd);		lights->prevfwd[3] = 0;
		VectorCopy(volfog.prevright, lights->prevright);	lights->prevright[3] = 0;
		VectorCopy(volfog.prevup, lights->prevup);			lights->prevup[3] = 0;
		Vector4Set(lights->prevslice, volfog.prevnear, volfog.prevfar>volfog.prevnear?1/log2(volfog.prevfar/volfog.prevnear):0,
				max(0, r_fog_lit_dlight_strength.value), max(0, r_fog_lit_clamp.value));
		volfog.historyvalid = lit && weight;	//next frame can use this one's
	}

	//corner rays, scaled to one unit of view depth (so position = eye + ray*viewdepth). uv (0,0) is the top-left of the view.
	tx = 1/fabs(r_refdef.m_projection_std[0]);
	ty = 1/fabs(r_refdef.m_projection_std[5]);
	//(r_refdef.viewaxis isn't filled in for normal views: vpn/vright/vup are the current view's directions.)
	VectorCopy(vright, right);
	for (i = 0; i < 4; i++)
	{
		float sx = (i&1)?tx:-tx;
		float sy = (i&2)?-ty:ty;
		VectorMA(vpn, sx, right, pc.rays[i]);
		VectorMA(pc.rays[i], sy, vup, pc.rays[i]);
		pc.rays[i][3] = 0;
	}
	VectorCopy(r_refdef.vieworg, pc.eye);	pc.eye[3] = 0;
	VectorCopy(r_refdef.globalfog.colour, pc.fogcolour);
	pc.fogcolour[3] = r_refdef.globalfog.alpha;
	pc.fogparms[0] = r_refdef.globalfog.density;
	pc.fogparms[1] = r_refdef.globalfog.depthbias;
	pc.fogparms[2] = r_fog_linear.ival?2:(r_fog_exp2.ival?1:0);
	pc.fogparms[3] = 0;
	//keep each slice the same fraction of the distance as 64 slices at the default range, so long ranges don't get coarse slices.
	slices = bound(64, (int)(1 + 63 * log(zfar/znear) / log(4096.0/VOLFOG_NEAR) + 0.5), VOLFOG_SLICES);
	Vector4Set(pc.slice, znear, zfar, slices, 0);

	{
		struct foglights_gpu *lights = (struct foglights_gpu*)(volfog.lightmap + lightoffset);
		Vector4Set(lights->floorregion, volfog.floor.livemin[0], volfog.floor.livemin[1], volfog.floor.livemin[2], volfog.floor.valid?bound(0.001, (realtime-volfog.floor.fadestart)*4, 1):0);
		Vector4Set(lights->floorinfo, volfog.floor.live*FLOORMAP_CELLS, 0, r_fog_volumetric_midpoint.value, max(1, r_fog_volumetric_floor.value));
	}
	if (r_fog_volumetric.ival)
	{	//volumetric: thickness follows the floor below each spot (from the floor map), and drifts.
		pc.rays[0][3] = max(8, r_fog_volumetric_height.value);
		pc.rays[1][3] = bound(0, r_fog_volumetric_noise.value, 1);
		pc.rays[2][3] = 1.0 / max(32, r_fog_volumetric_size.value);
		pc.rays[3][3] = r_fog_volumetric_wind.value;
		pc.fogparms[3] = 1;
		pc.slice[3] = fmod(realtime, 100000.0);
	}

	cbuf = VK_AllocFrameCBuf();
	begininf.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT|VK_CBUF_SIMPLE;
	begininf.pInheritanceInfo = &inh;
	vkBeginCommandBuffer(cbuf, &begininf);
	if (r_profile.ival)
		VK_Prof_BeginCBuf(cbuf, R_Prof_Current());

	//anything still reading last frame's grid must finish before we overwrite it, and the shadowmaps rendered just before us must be finished and visible.
	//and last frame's lighting, written by the last dispatch, is read back as history.
	mb.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT;
	mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
	vkCmdPipelineBarrier(cbuf, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);

	vkCmdBindPipeline(cbuf, VK_PIPELINE_BIND_POINT_COMPUTE, volfog.pipeline);
	vkCmdBindDescriptorSets(cbuf, VK_PIPELINE_BIND_POINT_COMPUTE, volfog.layout, 0, 1, &volfog.sets[volfog.parity], 1, &lightoffset);
	vkCmdPushConstants(cbuf, volfog.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
	vkCmdDispatch(cbuf, (VOLFOG_WIDTH+7)/8, (VOLFOG_HEIGHT+7)/8, 1);

	mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cbuf, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
	VK_Prof_EndCBuf(cbuf);
	vkEndCommandBuffer(cbuf);
	VK_Submit_Work(cbuf, VK_NULL_HANDLE, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_NULL_HANDLE, VK_NULL_HANDLE, NULL, NULL);

	//next frame reprojects into this one, and reads what this one wrote.
	VectorCopy(r_refdef.vieworg, volfog.preveye);
	VectorCopy(vpn, volfog.prevfwd);
	VectorScale(right, 1/tx, volfog.prevright);
	VectorScale(vup, 1/ty, volfog.prevup);
	volfog.prevnear = znear;
	volfog.prevfar = zfar;
	volfog.parity ^= 1;

	//how the fogged shaders find their texel: gl_FragCoord is in framebuffer pixels, the grid covers the view's rect.
	Vector4Set(shaderstate.volfog_rect,
			1.0/r_refdef.pxrect.width, 1.0/r_refdef.pxrect.height,
			-(float)r_refdef.pxrect.x/r_refdef.pxrect.width, -(float)r_refdef.pxrect.y/r_refdef.pxrect.height);
	Vector4Set(shaderstate.volfog_slice, znear, 1/log2(zfar/znear), zfar, slices);
	shaderstate.volfog_active = true;

	if (r_fog_lit_debug.ival == 3)
	{	//r_fog_lit_debug 3: report the sizes that line the grid up with the screen.
		static double nextreport;
		if (realtime > nextreport)
		{
			nextreport = realtime + 2;
			Con_Printf("fog grid: view rect %i %i %ix%i (maxheight %i), render target %ux%u, vid %ix%i, fb %ix%i, pixel %ix%i\n",
				r_refdef.pxrect.x, r_refdef.pxrect.y, r_refdef.pxrect.width, r_refdef.pxrect.height, r_refdef.pxrect.maxheight,
				vk.rendertarg?vk.rendertarg->width:0, vk.rendertarg?vk.rendertarg->height:0,
				(int)vid.width, (int)vid.height, (int)vid.fbpwidth, (int)vid.fbpheight, (int)vid.pixelwidth, (int)vid.pixelheight);
			Con_Printf("fog grid: %i views, %i reflection/portal views; grid off for %i fogged draws in main views; skipped: %i no world, %i no fog density, %i underwater, %i odd projection, %i setup failed\n",
				volfogdbg.frames, volfogdbg.subviews, volfogdbg.offdraws, volfogdbg.noworld, volfogdbg.nodensity, volfogdbg.underwater, volfogdbg.projection, volfogdbg.setupfail);
			Con_Printf("fog grid: floor map %s, %i of %i columns done, %i lifts/doors known, %i floor columns redone for ones that parked, %i shadowmaps redone for ones that moved\n",
				volfog.floor.valid?"in use":"not ready", volfog.floor.nextcol, FLOORMAP_W*FLOORMAP_W, volfog.nummovers, volfogdbg.movercols, volfogdbg.movershadows);
			memset(&volfogdbg, 0, sizeof(volfogdbg));
			Con_Printf("fog grid: setpos %g %g %g %g %g %g (map %s)\n",
				r_refdef.vieworg[0], r_refdef.vieworg[1], r_refdef.vieworg[2], r_refdef.viewangles[0], r_refdef.viewangles[1], r_refdef.viewangles[2],
				cl.worldmodel?cl.worldmodel->name:"");
		}
	}
}

//the grid switch lives in the per-entity uniforms, which are only rewritten when the entity changes. make sure the next draw writes them afresh,
//else whatever entity was current before this (often the world itself) keeps the old switch, and the view drops to standard fog depending on what happens to be drawn first.
static void VKBE_VolFog_Generate(void)
{
	VKBE_VolFog_GenerateGrid();
	shaderstate.curentity = NULL;
	if (!r_refdef.recurse)
		volfogdbg.inscene = true;
}

void VKBE_DrawWorld (batch_t **worldbatches)
{
	batch_t *batches[SHADER_SORT_COUNT];
	texid_t oldssao = shaderstate.tex_ssao;	//portals/mirrors recurse in here mid-scene, so restore the parent view's occlusion afterwards.
	RSpeedLocals();

	shaderstate.tex_ssao = NULL;

	shaderstate.curentity = NULL;

	{
		VkViewport viewport;

		viewport.x = r_refdef.pxrect.x;
		viewport.y = r_refdef.pxrect.y;
		viewport.width = r_refdef.pxrect.width;
		viewport.height = r_refdef.pxrect.height;
		viewport.minDepth = 0;
		viewport.maxDepth = 1;
		vkCmdSetViewport(vk.rendertarg->cbuf, 0, 1, &viewport);
	}

	if (!r_refdef.recurse)
	{
		if (shaderstate.wbatch > shaderstate.maxwbatches)
		{
			int newm = shaderstate.wbatch;
			Z_Free(shaderstate.wbatches);
			shaderstate.wbatches = Z_Malloc(newm * sizeof(*shaderstate.wbatches));
			memset(shaderstate.wbatches + shaderstate.maxwbatches, 0, (newm - shaderstate.maxwbatches) * sizeof(*shaderstate.wbatches));
			shaderstate.maxwbatches = newm;
		}
		shaderstate.wbatch = 0;
	}

	RSpeedRemark();

	shaderstate.curdlight = NULL;
	//fixme: figure out some way to safely orphan this data so that we can throw the rest to a worker.
	{
		R_PROF_BEGIN(prof_models, "model batches");
		BE_GenModelBatches(batches, shaderstate.curdlight, BEM_STANDARD, r_refdef.scenevis, r_refdef.sceneareas);
		R_PROF_END(prof_models);
	}

	{
		R_PROF_BEGIN(prof_lm, "lightmap uploads");
		BE_UploadLightmaps(false);
		R_PROF_END(prof_lm);
	}
	if (r_refdef.scenevis)
	{
		//make sure the world draws correctly
		r_worldentity.shaderRGBAf[0] = 1;
		r_worldentity.shaderRGBAf[1] = 1;
		r_worldentity.shaderRGBAf[2] = 1;
		r_worldentity.shaderRGBAf[3] = 1;
		r_worldentity.axis[0][0] = 1;
		r_worldentity.axis[1][1] = 1;
		r_worldentity.axis[2][2] = 1;

#ifdef RTLIGHTS
		if (r_refdef.scenevis && r_shadow_realtime_world.ival)
			shaderstate.identitylighting = r_shadow_realtime_world_lightmaps.value;
		else
#endif
			shaderstate.identitylighting = r_lightmap_scale.value;
		shaderstate.identitylighting *= r_refdef.hdr_value;
		shaderstate.identitylightmap = shaderstate.identitylighting / (1<<gl_overbright.ival);

		if (r_lightprepass)
		{
			//set up render target for gbuffer
			//draw opaque gbuffers
			//switch render targets to lighting (renderpasses?)
			//draw lpp lights
			//revert to screen
			//draw opaques again.
		}
		else
		{
			{
				R_PROF_BEGIN(prof_fog, "fog grid");
				VKBE_VolFog_Generate();
				R_PROF_END(prof_fog);
			}
			{
				R_PROF_BEGIN(prof_ssao, "ssao");
				VKBE_SSAO_Generate(worldbatches, batches);
				R_PROF_END(prof_ssao);
			}
			VKBE_SelectMode(BEM_STANDARD);

			if (!r_refdef.recurse)
				R_Water_Begin(worldbatches, batches);
			VKBE_SubmitMeshes(worldbatches, batches, SHADER_SORT_PORTAL, SHADER_SORT_SEETHROUGH+1);
			RSpeedEnd(RSPEED_OPAQUE);

#ifdef RTLIGHTS
			RSpeedRemark();
			VKBE_SelectEntity(&r_worldentity);
			{
				R_PROF_BEGIN(prof_rt, "realtime lights");
				if (!(r_refdef.flags & RDF_MODELSONLY))
					Sh_DrawLights(r_refdef.scenevis);
				R_PROF_END(prof_rt);
			}
			RSpeedEnd(RSPEED_RTLIGHTS);
#endif
		}

		RSpeedRemark();
		VKBE_SubmitMeshes(worldbatches, batches, SHADER_SORT_SEETHROUGH+1, SHADER_SORT_COUNT);
		RSpeedEnd(RSPEED_TRANSPARENTS);

		if (r_wireframe.ival)
		{
			VKBE_SelectMode(BEM_WIREFRAME);
			VKBE_SubmitMeshes(worldbatches, batches, SHADER_SORT_PORTAL, SHADER_SORT_NEAREST);
			VKBE_SelectMode(BEM_STANDARD);
		}
	}
	else
	{
		shaderstate.identitylighting = 1;
		shaderstate.identitylightmap = 1;
		VKBE_SubmitMeshes(NULL, batches, SHADER_SORT_PORTAL, SHADER_SORT_COUNT);
		RSpeedEnd(RSPEED_TRANSPARENTS);
	}

	R_RenderDlights ();

	shaderstate.identitylighting = 1;
	BE_RotateForEntity(&r_worldentity, NULL);

	if (r_refdef.recurse)
		RQ_RenderBatch();
	else
		RQ_RenderBatchClear();

	shaderstate.tex_ssao = oldssao;
	if (!r_refdef.recurse)
		volfogdbg.inscene = false;
}

void VKBE_VBO_Begin(vbobctx_t *ctx, size_t maxsize)
{
	struct stagingbuf *n = Z_Malloc(sizeof(*n));
	ctx->vboptr[0] = n;
	ctx->maxsize = maxsize;
	ctx->pos = 0;

	ctx->fallback = VKBE_CreateStagingBuffer(n, maxsize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);

	//preallocate the target buffer, so we can prematurely refer to it.
	{
		VkBufferCreateInfo bufinf = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

		bufinf.flags = 0;
		bufinf.size = n->size;
		bufinf.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		bufinf.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		bufinf.queueFamilyIndexCount = 0;
		bufinf.pQueueFamilyIndices = NULL;
		vkCreateBuffer(vk.device, &bufinf, vkallocationcb, &n->retbuf);
	}
}
void VKBE_VBO_Data(vbobctx_t *ctx, void *data, size_t size, vboarray_t *varray)
{
	struct stagingbuf *n = ctx->vboptr[0];
	varray->vk.offs = ctx->pos;
	varray->vk.buff = n->retbuf;
	ctx->pos += size;

	memcpy((char*)ctx->fallback + varray->vk.offs, data, size);
}
void VKBE_VBO_Finish(vbobctx_t *ctx, void *edata, size_t esize, vboarray_t *earray, void **vbomem, void **ebomem)
{
	struct stagingbuf *n;
	struct stagingbuf ebo;
	vk_poolmem_t *poolmem;
	index_t *map = VKBE_CreateStagingBuffer(&ebo, esize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
	memcpy(map, edata, esize);
	*ebomem = poolmem = Z_Malloc(sizeof(*poolmem));
	earray->vk.buff = VKBE_FinishStaging(&ebo, poolmem);
	earray->vk.offs = 0;

	if (ctx)
	{
		n = ctx->vboptr[0];
		*vbomem = poolmem = Z_Malloc(sizeof(*poolmem));
		/*buffer was pre-created*/VKBE_FinishStaging(n, poolmem);
		Z_Free(n);
	}
}
//an index buffer that the cpu can just write to, without copies or extra work for the gpu. fails if the gpu's memory isn't directly accessible.
void *VKBE_EBO_CreateMapped(size_t size, vboarray_t *earray, void **ebomem)
{
	VkBufferCreateInfo bufinf = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	VkMemoryAllocateInfo memAllocInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	VkMemoryRequirements mem_reqs;
	VkBuffer buf;
	VkDeviceMemory mem;
	vk_poolmem_t *poolmem;
	void *ptr;

	bufinf.size = size;
	bufinf.usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
	bufinf.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (VK_SUCCESS != vkCreateBuffer(vk.device, &bufinf, vkallocationcb, &buf))
		return NULL;
	vkGetBufferMemoryRequirements(vk.device, buf, &mem_reqs);
	memAllocInfo.allocationSize = mem_reqs.size;
	memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (memAllocInfo.memoryTypeIndex == ~0u || VK_SUCCESS != vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &mem))
	{
		vkDestroyBuffer(vk.device, buf, vkallocationcb);
		return NULL;
	}
	DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)mem, "VKBE_EBO_CreateMapped");
	if (VK_SUCCESS != vkBindBufferMemory(vk.device, buf, mem, 0) || VK_SUCCESS != vkMapMemory(vk.device, mem, 0, size, 0, &ptr))
	{
		vkDestroyBuffer(vk.device, buf, vkallocationcb);
		vkFreeMemory(vk.device, mem, vkallocationcb);
		return NULL;
	}

	*ebomem = poolmem = Z_Malloc(sizeof(*poolmem));	//freed (and so unmapped) by VKBE_VBO_Destroy
	poolmem->pool = NULL;
	poolmem->offset = 0;
	poolmem->size = mem_reqs.size;
	poolmem->memory = mem;
	earray->vk.buff = buf;
	earray->vk.offs = 0;
	return ptr;
}
void VKBE_VBO_Destroy(vboarray_t *vearray, void *mem)
{
	vk_poolmem_t *poolmem = mem;
	struct fencedbufferwork *fence;
	if (!vearray->vk.buff)
		return;	//not actually allocated...

	fence = VK_AtFrameEnd(VKBE_DoneBufferStaging, NULL, sizeof(*fence));
	fence->buf = vearray->vk.buff;
	fence->mem = *poolmem;

	Z_Free(poolmem);
}

void VKBE_Scissor(srect_t *rect)
{
	VkRect2D wrekt;
	if (rect)
	{
		wrekt.offset.x = rect->x * vid.fbpwidth;
		wrekt.offset.y = (1 - (rect->height + rect->y))*vid.fbpheight;  //our api was made for gl. :(
		wrekt.extent.width = rect->width * vid.fbpwidth;
		wrekt.extent.height = rect->height * vid.fbpheight;

		if (wrekt.offset.x+wrekt.extent.width > vid.fbpwidth)
			wrekt.extent.width = vid.fbpwidth - wrekt.offset.x;
		if (wrekt.offset.y+wrekt.extent.height > vid.fbpheight)
			wrekt.extent.height = vid.fbpheight - wrekt.offset.y;
		if (wrekt.offset.x < 0)
		{
			wrekt.extent.width += wrekt.offset.x;
			wrekt.offset.x = 0;
		}
		if (wrekt.offset.y < 0)
		{
			wrekt.extent.height += wrekt.offset.x;
			wrekt.offset.y = 0;
		}
	}
	else
	{
		wrekt.offset.x = 0;
		wrekt.offset.y = 0;
		wrekt.extent.width = vid.fbpwidth;
		wrekt.extent.height = vid.fbpheight;
	}

	vkCmdSetScissor(vk.rendertarg->cbuf, 0, 1, &wrekt);
}

#endif
