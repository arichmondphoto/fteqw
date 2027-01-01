/*
native metal renderer (macOS): "vid_renderer metal".

the game's modern renderer (vk/) talks to the gpu through a table of about 90 functions that it looks up at startup.
this file provides those functions, written directly on top of metal and for exactly what vk/ does with them. nothing here is a general
purpose vulkan implementation, and neither MoltenVK nor any other vulkan driver is involved. all of the renderer's features (lit and
volumetric fog, ssao, bloom, the profiler...) are shared, so a change to them only needs making once.

how things map:
	command buffers	one MTLCommandBuffer each, encoded directly as the game draws and committed when submitted.
	barriers		nothing to do: metal tracks what each pass reads and writes by itself.
	memory			the cpu and gpu share memory, so host-visible memory is one shared MTLBuffer that VkBuffers are slices of.
					textures are made directly from the device, their VkDeviceMemory is only bookkeeping.
	descriptors		pushed straight into metal's per-slot bindings (see mtl_slots.h for the slots).
	shaders			converted in advance by tools/metal-shaders, looked up by a hash of the spir-v.
	gpu timestamps	the command buffer's own start and end times (that's all r_profile needs).
*/
#ifdef __APPLE__
//(before the game's own headers, which define macros with some very ordinary names)
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include "quakedef.h"
#endif
#if defined(__APPLE__) && defined(VKQUAKE) && !defined(SERVERONLY)
#include "../vk/vkrenderer.h"
#include "mtl_slots.h"

#if !__has_feature(objc_arc)
#error "this needs -fobjc-arc"
#endif

#define MTL_MAXUNIFORMS		(MTLSLOT_PUSH-MTLSLOT_UNIFORM)
#define MTL_MAXTEXTURES		31
#define MTL_MAXSAMPLERS		16
#define MTL_MAXCOLOUR		8
#define MTL_QUEUES			4
#define MTL_MAXSAMPLES		4096	//the most that metal allows
#define MTL_MAXBATCH		64		//command buffers sharing one of metal's

static const struct mtlshadersrc
{
	uint64_t hash;
	const char *name;
	uint32_t workgroup[3];
	const char *source;
} mtl_shadersrc[] =
{
#include "mtl_shaders.h"
};

//handles are retained objects. H2O doesn't take ownership.
#define H2O(t,h) ((__bridge t*)(void*)(h))
#define NEWHANDLE(t,o) ((t)CFBridgingRetain(o))
#define FREEHANDLE(h) do{if (h) CFRelease((void*)(h));}while(0)

@interface FTEQueue : NSObject
{@public id<MTLCommandQueue> q;}
@end
@implementation FTEQueue @end

@interface FTEMemory : NSObject
{@public id<MTLBuffer> buf; VkDeviceSize size; uint32_t type;}
@end
@implementation FTEMemory @end

@interface FTEBuffer : NSObject
{@public id<MTLBuffer> buf; VkDeviceSize offset, size;}
@end
@implementation FTEBuffer @end

@interface FTEImage : NSObject
{@public
	id<MTLTexture> tex;
	id<CAMetalDrawable> drawable;	//swapchain images only. tex changes with each acquire.
	MTLTextureDescriptor *desc;
	VkFormat fmt;
	VkDeviceSize memsize, memalign;
	bool swapchain, acquired;
	CAMetalLayer *layer;	//swapchain images only
}
@end
@implementation FTEImage @end

@interface FTEView : NSObject
{@public
	id<MTLTexture> tex;		//nil for swapchain images, whose texture changes every frame.
	FTEImage *image;
	NSUInteger level, slice;	//for rendering to.
	bool ownview;			//tex is a view rather than the whole image
}
@end
@implementation FTEView @end
static void MTL_GetDrawable(__unsafe_unretained FTEImage *img);
static inline __unsafe_unretained id<MTLTexture> MTL_ViewTex(__unsafe_unretained FTEView *v)
{
	if (v->tex)
		return v->tex;
	MTL_GetDrawable(v->image);
	return v->image->tex;
}

@interface FTESampler : NSObject
{@public id<MTLSamplerState> s;}
@end
@implementation FTESampler @end

@interface FTEShader : NSObject
{@public const struct mtlshadersrc *src; id<MTLLibrary> lib;}
@end
@implementation FTEShader @end

@interface FTEPass : NSObject
{@public
	unsigned int numattach;
	VkAttachmentDescription attach[2*MTL_MAXCOLOUR+1];
	unsigned int numcolour;
	uint32_t colour[MTL_MAXCOLOUR], resolve[MTL_MAXCOLOUR], depth;	//attachment indexes, or VK_ATTACHMENT_UNUSED
}
@end
@implementation FTEPass @end

@interface FTEFramebuffer : NSObject
{@public FTEView *view[2*MTL_MAXCOLOUR+1]; unsigned int numviews; uint32_t width, height;}
@end
@implementation FTEFramebuffer @end

@interface FTEPipeline : NSObject
{@public
	id<MTLRenderPipelineState> rs;
	id<MTLDepthStencilState> ds;
	id<MTLComputePipelineState> cs;
	MTLSize workgroup;
	MTLCullMode cull;
	MTLWinding winding;
	MTLTriangleFillMode fill;
	MTLPrimitiveType prim;
	float biasconst, biasslope, biasclamp;
	uint32_t vattribs;	//vertex streams the shader reads
}
@end
@implementation FTEPipeline @end

struct mtlbinding
{
	VkDescriptorType type;
	__unsafe_unretained FTEBuffer *buf;
	VkDeviceSize offset;
	__unsafe_unretained FTEView *view;
	__unsafe_unretained FTESampler *samp;
};
@interface FTEDescSet : NSObject
{@public struct mtlbinding b[MTL_MAXTEXTURES]; unsigned int numbindings;}
@end
@implementation FTEDescSet @end
@interface FTEDescLayout : NSObject
{@public VkDescriptorSetLayoutBinding b[MTL_MAXTEXTURES]; unsigned int num;}
@end
@implementation FTEDescLayout @end
@interface FTEDescPool : NSObject
{@public NSMutableArray<FTEDescSet*> *sets;}
@end
@implementation FTEDescPool @end

//the passes in one of the game's command buffers, for working out how long they took.
@interface FTETimed : NSObject
{@public unsigned int first[64], num; id<MTLCommandBuffer> cb;}
@end
@implementation FTETimed @end
@interface FTEQueryPool : NSObject
{@public unsigned int count; NSMutableArray *timed;}
@end
@implementation FTEQueryPool @end

@interface FTESemaphore : NSObject
{@public bool timeline; uint64_t value;}
@end
@implementation FTESemaphore @end
@interface FTEFence : NSObject
{@public bool signalled;}
@end
@implementation FTEFence @end

//several of the game's command buffers can share one of metal's, as each one costs the cpu and gpu something. see MTL_JoinBatch.
@interface FTEBatch : NSObject
{@public
	id<MTLCommandBuffer> cb;
	unsigned int open;			//still being recorded
	unsigned int ended;			//recorded but not submitted yet
	unsigned int total;
	bool committed;
	bool solo;					//can't be shared, and gets sent as soon as it's submitted
	NSMutableArray<FTEFence*> *fences;	//to signal when it finishes
	FTESemaphore *sem;
	uint64_t semvalue;
}
@end
@implementation FTEBatch @end

@interface FTECmdPool : NSObject
{@public id<MTLCommandQueue> q; bool mainqueue; NSMutableSet *cbufs;}
@end
@implementation FTECmdPool @end

@interface FTECmd : NSObject
{@public
	__unsafe_unretained FTECmdPool *pool;
	FTEBatch *batch;
	id<MTLCommandBuffer> cb;	//the batch's
	bool simple;
	id<MTLRenderCommandEncoder> re;
	id<MTLBlitCommandEncoder> be;
	id<MTLComputeCommandEncoder> ce;

	//the current pass
	__unsafe_unretained FTEPass *pass;
	uint32_t passwidth, passheight;
	MTLPixelFormat passcolour[MTL_MAXCOLOUR], passdepth;
	unsigned int passnumcolour, passsamples;
	VkViewport viewport;	//these outlast the pass that they were set in
	VkRect2D scissor;
	bool hasviewport, hasscissor;

	//what the encoder currently has set, so we only send changes. (cleared for each new encoder)
	__unsafe_unretained FTEPipeline *pipe, *cpipe;
	__unsafe_unretained id<MTLRenderPipelineState> cur_rs;
	__unsafe_unretained id<MTLDepthStencilState> cur_ds;
	int cur_cull, cur_winding, cur_fill;
	float cur_bias[3];
	__unsafe_unretained id<MTLBuffer> cur_vb[MTLSLOT_PUSH], cur_fb[MTLSLOT_PUSH];
	NSUInteger cur_vo[MTLSLOT_PUSH], cur_fo[MTLSLOT_PUSH];
	__unsafe_unretained id<MTLTexture> cur_ft[MTL_MAXTEXTURES];
	__unsafe_unretained id<MTLSamplerState> cur_fs[MTL_MAXSAMPLERS];

	//index buffer
	__unsafe_unretained FTEBuffer *ibuf;
	VkDeviceSize ioffset;
	MTLIndexType itype;

	//compute
	__unsafe_unretained FTEDescSet *cset;
	uint32_t cdynoffset[4];
	unsigned char push[256];
	unsigned int pushsize;

	FTETimed *timed;
}
@end
@implementation FTECmd @end

@interface FTESurface : NSObject
{@public CAMetalLayer *layer;}
@end
@implementation FTESurface @end
@interface FTESwapchain : NSObject
{@public
	FTESurface *surface;
	NSMutableArray<FTEImage*> *images;
	CGSize natural;		//the window's size when this was made
	unsigned int next;
	bool sync;			//waits for the screen to refresh
}
@end
@implementation FTESwapchain @end

//there's only ever one of these.
static struct
{
	id<MTLDevice> dev;
	unsigned int instances;	//how many are using dev
	id<MTLCommandQueue> queue[MTL_QUEUES];
	FTEQueue *queueobj[MTL_QUEUES];
	bool lost, reportederror;
	pthread_mutex_t lock;	//fences and semaphores, which are signalled from metal's own threads.
	pthread_cond_t cond;
	unsigned int inflight;	//submitted command buffers that haven't finished

	pthread_t mainthread;	//only things recorded by this thread share batches
	FTEBatch *joinable;		//what the next command buffer may be added to
	FTEBatch *pending;		//submitted by the game, but held back in case there's more to come
	unsigned int numopen;	//how many the main thread is recording
	unsigned int numsimple;	//how many of those are simple ones

	//r_profile
	id<MTLCounterSampleBuffer> samples;
	unsigned int nextsample;
	id<MTLBuffer> zeros;	//stands in for vertex streams that a mesh doesn't have

	//for clears and stretched copies in the middle of things
	id<MTLLibrary> utillib;
	NSMutableDictionary<NSNumber*, id<MTLRenderPipelineState>> *utilpipes;
	id<MTLDepthStencilState> utildepth[2];
	id<MTLSamplerState> utilsamp[2];
	char gpuname[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
} mtl = {.lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER};

static const char mtl_utilsource[] =
	"#include <metal_stdlib>\n"
	"using namespace metal;\n"
	"struct clearparms {float4 colour; float depth;};\n"
	"struct cv {float4 pos [[position]];};\n"
	"vertex cv clear_v(uint i [[vertex_id]], constant clearparms &p [[buffer(0)]])\n"
	"{cv o; o.pos = float4((i&1)?3.0:-1.0, (i&2)?3.0:-1.0, p.depth, 1.0); return o;}\n"
	"fragment void clear_d() {}\n"
	"constant int which [[function_constant(0)]];\n"
	"constant bool w0 = which==0, w1 = which==1, w2 = which==2, w3 = which==3, w4 = which==4, w5 = which==5, w6 = which==6, w7 = which==7;\n"
	"struct mout {float4 c0 [[color(0), function_constant(w0)]]; float4 c1 [[color(1), function_constant(w1)]]; float4 c2 [[color(2), function_constant(w2)]]; float4 c3 [[color(3), function_constant(w3)]];\n"
	" float4 c4 [[color(4), function_constant(w4)]]; float4 c5 [[color(5), function_constant(w5)]]; float4 c6 [[color(6), function_constant(w6)]]; float4 c7 [[color(7), function_constant(w7)]];};\n"
	"fragment mout clear_c(constant clearparms &p [[buffer(0)]])\n"
	"{mout o; if (w0) o.c0 = p.colour; if (w1) o.c1 = p.colour; if (w2) o.c2 = p.colour; if (w3) o.c3 = p.colour; if (w4) o.c4 = p.colour; if (w5) o.c5 = p.colour; if (w6) o.c6 = p.colour; if (w7) o.c7 = p.colour; return o;}\n"
	"struct blitparms {float4 src;};\n"	//offset, scale
	"struct bv {float4 pos [[position]]; float2 tc;};\n"
	"vertex bv blit_v(uint i [[vertex_id]], constant blitparms &p [[buffer(0)]])\n"
	"{bv o; float2 t = float2((i&1)?2.0:0.0, (i&2)?2.0:0.0); o.pos = float4(t.x*2.0-1.0, 1.0-t.y*2.0, 0.0, 1.0); o.tc = p.src.xy + t*p.src.zw; return o;}\n"
	"fragment float4 blit_f(bv in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {return t.sample(s, in.tc);}\n";


///////////////////////////////////////////////////////////////////////////////////////////////////
//formats

enum {F_LINEAR=1, F_COLOUR=2, F_BLEND=4, F_DEPTH=8, F_BLOCK=16, F_STORAGE=32};
struct mtlformat
{
	VkFormat vk;
	MTLPixelFormat mtl;
	unsigned int flags;
	unsigned int bytes, bw, bh;	//per block
};
#define F_ALL (F_LINEAR|F_COLOUR|F_BLEND)
static const struct mtlformat mtl_formats[] =
{
	{VK_FORMAT_R8G8B8A8_UNORM,			MTLPixelFormatRGBA8Unorm,		F_ALL|F_STORAGE,	4,1,1},
	{VK_FORMAT_R8G8B8A8_SRGB,			MTLPixelFormatRGBA8Unorm_sRGB,	F_ALL,	4,1,1},
	{VK_FORMAT_B8G8R8A8_UNORM,			MTLPixelFormatBGRA8Unorm,		F_ALL,	4,1,1},
	{VK_FORMAT_B8G8R8A8_SRGB,			MTLPixelFormatBGRA8Unorm_sRGB,	F_ALL,	4,1,1},
	{VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,	MTLPixelFormatRGB9E5Float,		F_LINEAR,	4,1,1},
	{VK_FORMAT_B10G11R11_UFLOAT_PACK32,	MTLPixelFormatRG11B10Float,		F_ALL,	4,1,1},
	{VK_FORMAT_A2B10G10R10_UNORM_PACK32,MTLPixelFormatRGB10A2Unorm,		F_ALL,	4,1,1},
	{VK_FORMAT_A2R10G10B10_UNORM_PACK32,MTLPixelFormatBGR10A2Unorm,		F_ALL,	4,1,1},
	{VK_FORMAT_R5G6B5_UNORM_PACK16,		MTLPixelFormatB5G6R5Unorm,		F_ALL,	2,1,1},
	{VK_FORMAT_R4G4B4A4_UNORM_PACK16,	MTLPixelFormatABGR4Unorm,		F_ALL,	2,1,1},
	{VK_FORMAT_R5G5B5A1_UNORM_PACK16,	MTLPixelFormatA1BGR5Unorm,		F_ALL,	2,1,1},
	{VK_FORMAT_A1R5G5B5_UNORM_PACK16,	MTLPixelFormatBGR5A1Unorm,		F_ALL,	2,1,1},
	{VK_FORMAT_R16G16B16A16_SFLOAT,		MTLPixelFormatRGBA16Float,		F_ALL|F_STORAGE,	8,1,1},
	{VK_FORMAT_R32G32B32A32_SFLOAT,		MTLPixelFormatRGBA32Float,		F_COLOUR|F_BLEND|F_STORAGE,	16,1,1},
	{VK_FORMAT_R8_UNORM,				MTLPixelFormatR8Unorm,			F_ALL,	1,1,1},
	{VK_FORMAT_R8_SRGB,					MTLPixelFormatR8Unorm_sRGB,		F_ALL,	1,1,1},
	{VK_FORMAT_R8_SNORM,				MTLPixelFormatR8Snorm,			F_ALL,	1,1,1},
	{VK_FORMAT_R8G8_UNORM,				MTLPixelFormatRG8Unorm,			F_ALL,	2,1,1},
	{VK_FORMAT_R8G8_SNORM,				MTLPixelFormatRG8Snorm,			F_ALL,	2,1,1},
	{VK_FORMAT_R16_UNORM,				MTLPixelFormatR16Unorm,			F_ALL,	2,1,1},
	{VK_FORMAT_R16G16B16A16_UNORM,		MTLPixelFormatRGBA16Unorm,		F_ALL,	8,1,1},
	{VK_FORMAT_R16_SFLOAT,				MTLPixelFormatR16Float,			F_ALL,	2,1,1},
	{VK_FORMAT_R32_SFLOAT,				MTLPixelFormatR32Float,			F_COLOUR|F_BLEND|F_STORAGE,	4,1,1},

	{VK_FORMAT_D16_UNORM,				MTLPixelFormatDepth16Unorm,		F_LINEAR|F_DEPTH,	2,1,1},
	{VK_FORMAT_D32_SFLOAT,				MTLPixelFormatDepth32Float,		F_LINEAR|F_DEPTH,	4,1,1},

	{VK_FORMAT_BC1_RGB_UNORM_BLOCK,		MTLPixelFormatBC1_RGBA,			F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_BC1_RGB_SRGB_BLOCK,		MTLPixelFormatBC1_RGBA_sRGB,	F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_BC1_RGBA_UNORM_BLOCK,	MTLPixelFormatBC1_RGBA,			F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_BC1_RGBA_SRGB_BLOCK,		MTLPixelFormatBC1_RGBA_sRGB,	F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_BC2_UNORM_BLOCK,			MTLPixelFormatBC2_RGBA,			F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_BC2_SRGB_BLOCK,			MTLPixelFormatBC2_RGBA_sRGB,	F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_BC3_UNORM_BLOCK,			MTLPixelFormatBC3_RGBA,			F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_BC3_SRGB_BLOCK,			MTLPixelFormatBC3_RGBA_sRGB,	F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_BC4_UNORM_BLOCK,			MTLPixelFormatBC4_RUnorm,		F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_BC4_SNORM_BLOCK,			MTLPixelFormatBC4_RSnorm,		F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_BC5_UNORM_BLOCK,			MTLPixelFormatBC5_RGUnorm,		F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_BC5_SNORM_BLOCK,			MTLPixelFormatBC5_RGSnorm,		F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_BC6H_UFLOAT_BLOCK,		MTLPixelFormatBC6H_RGBUfloat,	F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_BC6H_SFLOAT_BLOCK,		MTLPixelFormatBC6H_RGBFloat,	F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_BC7_UNORM_BLOCK,			MTLPixelFormatBC7_RGBAUnorm,	F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_BC7_SRGB_BLOCK,			MTLPixelFormatBC7_RGBAUnorm_sRGB,F_LINEAR|F_BLOCK,	16,4,4},

	{VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,	MTLPixelFormatETC2_RGB8,		F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK,	MTLPixelFormatETC2_RGB8_sRGB,	F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK,MTLPixelFormatETC2_RGB8A1,		F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK,MTLPixelFormatETC2_RGB8A1_sRGB,	F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,MTLPixelFormatEAC_RGBA8,		F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK,MTLPixelFormatEAC_RGBA8_sRGB,	F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_EAC_R11_UNORM_BLOCK,		MTLPixelFormatEAC_R11Unorm,		F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_EAC_R11_SNORM_BLOCK,		MTLPixelFormatEAC_R11Snorm,		F_LINEAR|F_BLOCK,	8,4,4},
	{VK_FORMAT_EAC_R11G11_UNORM_BLOCK,	MTLPixelFormatEAC_RG11Unorm,	F_LINEAR|F_BLOCK,	16,4,4},
	{VK_FORMAT_EAC_R11G11_SNORM_BLOCK,	MTLPixelFormatEAC_RG11Snorm,	F_LINEAR|F_BLOCK,	16,4,4},
#define ASTC(w,h) \
	{VK_FORMAT_ASTC_##w##x##h##_UNORM_BLOCK, MTLPixelFormatASTC_##w##x##h##_LDR, F_LINEAR|F_BLOCK, 16,w,h}, \
	{VK_FORMAT_ASTC_##w##x##h##_SRGB_BLOCK, MTLPixelFormatASTC_##w##x##h##_sRGB, F_LINEAR|F_BLOCK, 16,w,h},
	ASTC(4,4) ASTC(5,4) ASTC(5,5) ASTC(6,5) ASTC(6,6) ASTC(8,5) ASTC(8,6) ASTC(8,8) ASTC(10,5) ASTC(10,6) ASTC(10,8) ASTC(10,10) ASTC(12,10) ASTC(12,12)
#undef ASTC
};
static const struct mtlformat *MTL_Format(VkFormat fmt)
{
	size_t i;
	for (i = 0; i < countof(mtl_formats); i++)
		if (mtl_formats[i].vk == fmt)
			return &mtl_formats[i];
	return NULL;
}
static bool MTL_FormatSupported(const struct mtlformat *f)
{
	bool apple = [mtl.dev supportsFamily:MTLGPUFamilyApple2];
	if (!f)
		return false;
	if (f->mtl >= MTLPixelFormatBC1_RGBA && f->mtl <= MTLPixelFormatBC7_RGBAUnorm_sRGB)
	{
		if (@available(macOS 11.0, *))
			return mtl.dev.supportsBCTextureCompression;
		return true;
	}
	if (f->flags & F_BLOCK)
		return apple;	//etc2+astc
	switch(f->mtl)
	{	//only on apple's own gpus.
	case MTLPixelFormatR8Unorm_sRGB:
	case MTLPixelFormatB5G6R5Unorm:
	case MTLPixelFormatABGR4Unorm:
	case MTLPixelFormatA1BGR5Unorm:
	case MTLPixelFormatBGR5A1Unorm:
		return apple;
	default:
		return true;
	}
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//device

static VKAPI_ATTR VkResult VKAPI_CALL MTL_EnumerateInstanceLayerProperties(uint32_t *count, VkLayerProperties *props)
{
	*count = 0;
	return VK_SUCCESS;
}
static VkResult MTL_ListExtensions(const char *const*names, uint32_t num, uint32_t *count, VkExtensionProperties *props)
{
	uint32_t i;
	if (props)
	{
		for (i = 0; i < num && i < *count; i++)
		{
			memset(&props[i], 0, sizeof(props[i]));
			Q_strncpyz(props[i].extensionName, names[i], sizeof(props[i].extensionName));
			props[i].specVersion = 1;
		}
		*count = i;
	}
	else
		*count = num;
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_EnumerateInstanceExtensionProperties(const char *layer, uint32_t *count, VkExtensionProperties *props)
{
	static const char *const names[] = {VK_KHR_SURFACE_EXTENSION_NAME, "VK_EXT_metal_surface"};
	return MTL_ListExtensions(names, countof(names), count, props);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_EnumerateDeviceExtensionProperties(VkPhysicalDevice gpu, const char *layer, uint32_t *count, VkExtensionProperties *props)
{
	static const char *const names[] =
	{
		VK_KHR_SWAPCHAIN_EXTENSION_NAME,
		"VK_KHR_portability_subset",	//tells the renderer that swapchains may be smaller than the window
		VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
	};
	return MTL_ListExtensions(names, countof(names), count, props);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_EnumerateInstanceVersion(uint32_t *ver)
{
	*ver = VK_API_VERSION_1_2;
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *cb, VkInstance *out)
{
	//there can be a second one while the game's running, as that's how the list of renderers gets made (eg: setrenderer without any arguments).
	//they share the device, so it can't go away until the last of them does.
	if (!mtl.dev)
	{
		@autoreleasepool
		{
			mtl.dev = MTLCreateSystemDefaultDevice();
			if (!mtl.dev)
				return VK_ERROR_INCOMPATIBLE_DRIVER;
			Q_strncpyz(mtl.gpuname, mtl.dev.name.UTF8String, sizeof(mtl.gpuname));
		}
		mtl.instances = 0;
	}
	mtl.instances++;
	*out = (VkInstance)&mtl;
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyInstance(VkInstance inst, const VkAllocationCallbacks *cb)
{
	if (inst && !--mtl.instances)
		mtl.dev = nil;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_EnumeratePhysicalDevices(VkInstance inst, uint32_t *count, VkPhysicalDevice *out)
{
	if (out && *count)
		*out = (VkPhysicalDevice)&mtl;
	*count = 1;
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_GetPhysicalDeviceProperties(VkPhysicalDevice gpu, VkPhysicalDeviceProperties *p)
{
	unsigned int s;
	memset(p, 0, sizeof(*p));
	p->apiVersion = VK_API_VERSION_1_2;
	p->driverVersion = 1;
	p->vendorID = 0x106b;
	p->deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
	Q_strncpyz(p->deviceName, mtl.gpuname, sizeof(p->deviceName));
	p->limits.maxImageDimension2D = 16384;
	p->limits.maxSamplerAnisotropy = 16;
	p->limits.minUniformBufferOffsetAlignment = 256;	//(4 on apple's gpus, 256 on others)
	p->limits.bufferImageGranularity = 1;
	p->limits.timestampPeriod = 1;
	p->limits.framebufferColorSampleCounts = 0;
	for (s = 1; s <= 8; s <<= 1)
		if ([mtl.dev supportsTextureSampleCount:s])
			p->limits.framebufferColorSampleCounts |= s;
	p->limits.framebufferDepthSampleCounts = p->limits.framebufferColorSampleCounts;
}
static VKAPI_ATTR void VKAPI_CALL MTL_GetPhysicalDeviceProperties2(VkPhysicalDevice gpu, VkPhysicalDeviceProperties2 *p)
{
	VkBaseOutStructure *n;
	MTL_GetPhysicalDeviceProperties(gpu, &p->properties);
	for (n = p->pNext; n; n = n->pNext)
	{
		if (n->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES)
		{
			VkPhysicalDeviceVulkan12Properties *v = (void*)n;
			Q_strncpyz(v->driverName, "Metal", sizeof(v->driverName));
			Q_strncpyz(v->driverInfo, "FTE-Forked's own", sizeof(v->driverInfo));
		}
	}
}
static VKAPI_ATTR void VKAPI_CALL MTL_GetPhysicalDeviceFeatures(VkPhysicalDevice gpu, VkPhysicalDeviceFeatures *f)
{
	memset(f, 0, sizeof(*f));
	f->textureCompressionBC = MTL_FormatSupported(MTL_Format(VK_FORMAT_BC1_RGBA_UNORM_BLOCK));
	f->textureCompressionETC2 = f->textureCompressionASTC_LDR = [mtl.dev supportsFamily:MTLGPUFamilyApple2];
	f->samplerAnisotropy = VK_TRUE;
	f->independentBlend = VK_TRUE;
	f->fillModeNonSolid = VK_TRUE;
}
static VKAPI_ATTR void VKAPI_CALL MTL_GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice gpu, uint32_t *count, VkQueueFamilyProperties *q)
{	//each family has the one queue, so that vk_presentskip's presenter gets one to itself.
	uint32_t i;
	if (!q)
	{
		*count = MTL_QUEUES;
		return;
	}
	for (i = 0; i < *count && i < MTL_QUEUES; i++)
	{
		memset(&q[i], 0, sizeof(q[i]));
		q[i].queueFlags = VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT|VK_QUEUE_TRANSFER_BIT;
		q[i].queueCount = 1;
		q[i].timestampValidBits = 64;
		q[i].minImageTransferGranularity = (VkExtent3D){1,1,1};
	}
	*count = i;
}
enum {MEM_SHARED, MEM_PRIVATE, MEM_TILE, MEM_TYPES};
static VKAPI_ATTR void VKAPI_CALL MTL_GetPhysicalDeviceMemoryProperties(VkPhysicalDevice gpu, VkPhysicalDeviceMemoryProperties *p)
{
	memset(p, 0, sizeof(*p));
	p->memoryHeapCount = 1;
	p->memoryHeaps[0].size = mtl.dev.recommendedMaxWorkingSetSize;
	p->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
	p->memoryTypeCount = MEM_TYPES;
	p->memoryTypes[MEM_SHARED].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
	p->memoryTypes[MEM_PRIVATE].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	p->memoryTypes[MEM_TILE].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT|VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
}
static VKAPI_ATTR void VKAPI_CALL MTL_GetPhysicalDeviceFormatProperties(VkPhysicalDevice gpu, VkFormat format, VkFormatProperties *p)
{
	const struct mtlformat *f = MTL_Format(format);
	VkFormatFeatureFlags r = 0;
	memset(p, 0, sizeof(*p));
	if (!MTL_FormatSupported(f))
		return;
	r = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
	if (f->flags & F_LINEAR)
		r |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
	if (f->flags & F_COLOUR)
		r |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT;
	if (f->flags & F_BLEND)
		r |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
	if (f->flags & F_DEPTH)
		r |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
	if (f->flags & F_STORAGE)
		r |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
	p->optimalTilingFeatures = r;
}

static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *cb, VkDevice *out)
{
	unsigned int i;
	@autoreleasepool
	{
		NSError *err = nil;
		MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
		MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new];
		for (i = 0; i < MTL_QUEUES; i++)
		{
			mtl.queue[i] = [mtl.dev newCommandQueueWithMaxCommandBufferCount:512];	//(each pass is its own, and the default of 64 blocks when they're all in use)
			mtl.queueobj[i] = [FTEQueue new];
			mtl.queueobj[i]->q = mtl.queue[i];
		}
		mtl.lost = mtl.reportederror = false;
		mtl.inflight = 0;
		mtl.mainthread = pthread_self();
		mtl.joinable = mtl.pending = nil;
		mtl.numopen = mtl.numsimple = 0;
		mtl.nextsample = 0;
		if (@available(macOS 11.0, *))
		{
			if ([mtl.dev supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary])
				for (id<MTLCounterSet> set in mtl.dev.counterSets)
					if ([set.name isEqualToString:MTLCommonCounterSetTimestamp])
					{
						MTLCounterSampleBufferDescriptor *cd = [MTLCounterSampleBufferDescriptor new];
						cd.counterSet = set;
						cd.storageMode = MTLStorageModeShared;
						cd.sampleCount = MTL_MAXSAMPLES;
						mtl.samples = [mtl.dev newCounterSampleBufferWithDescriptor:cd error:&err];
						if (!mtl.samples)
							Con_Printf(CON_WARNING"Metal: no gpu timings for r_profile: %s\n", err.localizedDescription.UTF8String);
					}
			if (!mtl.samples && !err)
				Con_DPrintf("Metal: this gpu can't time its passes, so r_profile won't have gpu timings\n");
		}
		mtl.zeros = [mtl.dev newBufferWithLength:65536*sizeof(vec4_t) options:MTLResourceStorageModeShared];
		memset(mtl.zeros.contents, 0, mtl.zeros.length);
		mtl.utilpipes = [NSMutableDictionary new];
		mtl.utillib = [mtl.dev newLibraryWithSource:@(mtl_utilsource) options:nil error:&err];
		if (!mtl.utillib)
		{
			Con_Printf(CON_ERROR"Metal: %s\n", err.localizedDescription.UTF8String);
			return VK_ERROR_INITIALIZATION_FAILED;
		}
		for (i = 0; i < 2; i++)
		{
			dd.depthCompareFunction = MTLCompareFunctionAlways;
			dd.depthWriteEnabled = i;
			mtl.utildepth[i] = [mtl.dev newDepthStencilStateWithDescriptor:dd];
			sd.minFilter = sd.magFilter = i?MTLSamplerMinMagFilterLinear:MTLSamplerMinMagFilterNearest;
			mtl.utilsamp[i] = [mtl.dev newSamplerStateWithDescriptor:sd];
		}
	}
	*out = (VkDevice)&mtl;
	return VK_SUCCESS;
}
static void MTL_FlushPending(void);
static VKAPI_ATTR VkResult VKAPI_CALL MTL_DeviceWaitIdle(VkDevice dev)
{
	MTL_FlushPending();
	pthread_mutex_lock(&mtl.lock);
	while (mtl.inflight)
		pthread_cond_wait(&mtl.cond, &mtl.lock);
	pthread_mutex_unlock(&mtl.lock);
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_QueueWaitIdle(VkQueue q)
{
	return MTL_DeviceWaitIdle(VK_NULL_HANDLE);
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyDevice(VkDevice dev, const VkAllocationCallbacks *cb)
{
	unsigned int i;
	MTL_DeviceWaitIdle(dev);
	for (i = 0; i < MTL_QUEUES; i++)
	{
		mtl.queue[i] = nil;
		mtl.queueobj[i] = nil;
	}
	mtl.joinable = mtl.pending = nil;
	mtl.samples = nil;
	mtl.zeros = nil;
	mtl.utillib = nil;
	mtl.utilpipes = nil;
	for (i = 0; i < 2; i++)
	{
		mtl.utildepth[i] = nil;
		mtl.utilsamp[i] = nil;
	}
}
static VKAPI_ATTR void VKAPI_CALL MTL_GetDeviceQueue(VkDevice dev, uint32_t family, uint32_t idx, VkQueue *out)
{
	*out = (VkQueue)(__bridge void*)mtl.queueobj[family%MTL_QUEUES];
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//memory, buffers and images

static VKAPI_ATTR VkResult VKAPI_CALL MTL_AllocateMemory(VkDevice dev, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *cb, VkDeviceMemory *out)
{
	FTEMemory *m = [FTEMemory new];
	m->size = info->allocationSize;
	m->type = info->memoryTypeIndex;
	if (m->type == MEM_SHARED)
	{
		m->buf = [mtl.dev newBufferWithLength:max(16,(NSUInteger)m->size) options:MTLResourceStorageModeShared];
		if (!m->buf)
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	*out = NEWHANDLE(VkDeviceMemory, m);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_FreeMemory(VkDevice dev, VkDeviceMemory mem, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(mem);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_MapMemory(VkDevice dev, VkDeviceMemory mem, VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags flags, void **out)
{
	__unsafe_unretained FTEMemory *m = H2O(FTEMemory, mem);
	if (!m->buf)
		return VK_ERROR_MEMORY_MAP_FAILED;
	*out = (char*)m->buf.contents + offset;
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_UnmapMemory(VkDevice dev, VkDeviceMemory mem)
{
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_FlushMappedMemoryRanges(VkDevice dev, uint32_t num, const VkMappedMemoryRange *r)
{
	return VK_SUCCESS;	//it's all coherent
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateBuffer(VkDevice dev, const VkBufferCreateInfo *info, const VkAllocationCallbacks *cb, VkBuffer *out)
{
	FTEBuffer *b = [FTEBuffer new];
	b->size = info->size;
	*out = NEWHANDLE(VkBuffer, b);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyBuffer(VkDevice dev, VkBuffer buf, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(buf);
}
static VKAPI_ATTR void VKAPI_CALL MTL_GetBufferMemoryRequirements(VkDevice dev, VkBuffer buf, VkMemoryRequirements *r)
{
	r->size = (H2O(FTEBuffer, buf)->size + 255) & ~(VkDeviceSize)255;
	r->alignment = 256;
	r->memoryTypeBits = (1u<<MEM_SHARED);	//the gpu reads it just as fast as private memory, so there's no point in anything else.
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_BindBufferMemory(VkDevice dev, VkBuffer buf, VkDeviceMemory mem, VkDeviceSize offset)
{
	__unsafe_unretained FTEBuffer *b = H2O(FTEBuffer, buf);
	b->buf = H2O(FTEMemory, mem)->buf;
	b->offset = offset;
	return b->buf?VK_SUCCESS:VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateImage(VkDevice dev, const VkImageCreateInfo *info, const VkAllocationCallbacks *cb, VkImage *out)
{
	const struct mtlformat *f = MTL_Format(info->format);
	FTEImage *img;
	MTLTextureDescriptor *d;
	MTLTextureUsage usage = MTLTextureUsageShaderRead;
	if (!MTL_FormatSupported(f))
	{
		Con_Printf(CON_ERROR"Metal: unsupported texture format %i\n", info->format);
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	}
	@autoreleasepool
	{
		img = [FTEImage new];
		d = [MTLTextureDescriptor new];
		if (info->imageType == VK_IMAGE_TYPE_3D)
			d.textureType = MTLTextureType3D;
		else if (info->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)
			d.textureType = MTLTextureTypeCube;
		else if (info->samples > 1)
			d.textureType = MTLTextureType2DMultisample;
		else if (info->arrayLayers > 1)
			d.textureType = MTLTextureType2DArray;
		else
			d.textureType = MTLTextureType2D;
		d.pixelFormat = f->mtl;
		d.width = info->extent.width;
		d.height = info->extent.height;
		d.depth = info->extent.depth;
		d.mipmapLevelCount = info->mipLevels;
		d.sampleCount = max(1, info->samples);
		d.arrayLength = (d.textureType == MTLTextureType2DArray)?info->arrayLayers:1;
		//anything that's rendered or stretch-copied to has to be a render target. saying so for others would cost them their compression.
		if (info->usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
			usage |= MTLTextureUsageRenderTarget;
		else if ((info->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && (f->flags & (F_COLOUR|F_DEPTH)))
			usage |= MTLTextureUsageRenderTarget;
		else if (f->flags & F_DEPTH)
			usage |= MTLTextureUsageRenderTarget;	//cleared by a render pass
		if (info->usage & VK_IMAGE_USAGE_STORAGE_BIT)
			usage |= MTLTextureUsageShaderWrite;
		d.usage = usage;
		d.storageMode = MTLStorageModePrivate;
		if (info->usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT)
		{
			if ([mtl.dev supportsFamily:MTLGPUFamilyApple2])
			{
				if (@available(macOS 11.0, *))
					d.storageMode = MTLStorageModeMemoryless;
			}
			d.usage = MTLTextureUsageRenderTarget;
		}
		img->desc = d;
		img->fmt = info->format;
		if (d.storageMode == MTLStorageModePrivate)
		{
			MTLSizeAndAlign sa = [mtl.dev heapTextureSizeAndAlignWithDescriptor:d];
			img->memsize = sa.size;
			img->memalign = sa.align;
		}
		else
			img->memsize = img->memalign = 16;
	}
	*out = NEWHANDLE(VkImage, img);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyImage(VkDevice dev, VkImage image, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(image);
}
static VKAPI_ATTR void VKAPI_CALL MTL_GetImageMemoryRequirements(VkDevice dev, VkImage image, VkMemoryRequirements *r)
{
	__unsafe_unretained FTEImage *img = H2O(FTEImage, image);
	r->size = max(16,img->memsize);
	r->alignment = max(16,img->memalign);
	r->memoryTypeBits = (1u<<MEM_PRIVATE);
	if (img->desc.storageMode == MTLStorageModeMemoryless)
		r->memoryTypeBits |= (1u<<MEM_TILE);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_BindImageMemory(VkDevice dev, VkImage image, VkDeviceMemory mem, VkDeviceSize offset)
{
	__unsafe_unretained FTEImage *img = H2O(FTEImage, image);
	img->tex = [mtl.dev newTextureWithDescriptor:img->desc];
	return img->tex?VK_SUCCESS:VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
static MTLTextureSwizzle MTL_Swizzle(VkComponentSwizzle s, MTLTextureSwizzle identity)
{
	switch(s)
	{
	case VK_COMPONENT_SWIZZLE_ZERO:	return MTLTextureSwizzleZero;
	case VK_COMPONENT_SWIZZLE_ONE:	return MTLTextureSwizzleOne;
	case VK_COMPONENT_SWIZZLE_R:	return MTLTextureSwizzleRed;
	case VK_COMPONENT_SWIZZLE_G:	return MTLTextureSwizzleGreen;
	case VK_COMPONENT_SWIZZLE_B:	return MTLTextureSwizzleBlue;
	case VK_COMPONENT_SWIZZLE_A:	return MTLTextureSwizzleAlpha;
	default:						return identity;
	}
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateImageView(VkDevice dev, const VkImageViewCreateInfo *info, const VkAllocationCallbacks *cb, VkImageView *out)
{
	__unsafe_unretained FTEImage *img = H2O(FTEImage, info->image);
	FTEView *v = [FTEView new];
	v->image = img;
	v->level = info->subresourceRange.baseMipLevel;
	v->slice = info->subresourceRange.baseArrayLayer;
	if (!img->swapchain)
	{
		MTLTextureType type;
		MTLTextureSwizzleChannels sw;
		uint32_t levels = info->subresourceRange.levelCount, layers = info->subresourceRange.layerCount;
		bool plain;
		if (!img->tex)
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;
		if (levels == VK_REMAINING_MIP_LEVELS)
			levels = (uint32_t)(img->tex.mipmapLevelCount - v->level);
		if (layers == VK_REMAINING_ARRAY_LAYERS)
			layers = (uint32_t)(img->tex.arrayLength - v->slice);
		switch(info->viewType)
		{
		case VK_IMAGE_VIEW_TYPE_3D:			type = MTLTextureType3D;		break;
		case VK_IMAGE_VIEW_TYPE_CUBE:		type = MTLTextureTypeCube;		break;
		case VK_IMAGE_VIEW_TYPE_2D_ARRAY:	type = MTLTextureType2DArray;	break;
		default:							type = (img->tex.sampleCount > 1)?MTLTextureType2DMultisample:MTLTextureType2D;	break;
		}
		sw.red = MTL_Swizzle(info->components.r, MTLTextureSwizzleRed);
		sw.green = MTL_Swizzle(info->components.g, MTLTextureSwizzleGreen);
		sw.blue = MTL_Swizzle(info->components.b, MTLTextureSwizzleBlue);
		sw.alpha = MTL_Swizzle(info->components.a, MTLTextureSwizzleAlpha);
		plain = sw.red == MTLTextureSwizzleRed && sw.green == MTLTextureSwizzleGreen && sw.blue == MTLTextureSwizzleBlue && sw.alpha == MTLTextureSwizzleAlpha;
		if (plain && type == img->tex.textureType && !v->level && !v->slice && levels == img->tex.mipmapLevelCount)
			v->tex = img->tex;	//all of it, as it is.
		else
		{
			v->tex = [img->tex newTextureViewWithPixelFormat:img->tex.pixelFormat textureType:type
						levels:NSMakeRange(v->level, levels) slices:NSMakeRange(v->slice, (type == MTLTextureType3D)?1:layers) swizzle:sw];
			v->ownview = true;
			v->level = v->slice = 0;	//relative to the view
			if (!v->tex)
				return VK_ERROR_OUT_OF_DEVICE_MEMORY;
		}
	}
	*out = NEWHANDLE(VkImageView, v);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyImageView(VkDevice dev, VkImageView view, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(view);
}

static MTLCompareFunction MTL_Compare(VkCompareOp op)
{
	switch(op)
	{
	default:
	case VK_COMPARE_OP_NEVER:				return MTLCompareFunctionNever;
	case VK_COMPARE_OP_LESS:				return MTLCompareFunctionLess;
	case VK_COMPARE_OP_EQUAL:				return MTLCompareFunctionEqual;
	case VK_COMPARE_OP_LESS_OR_EQUAL:		return MTLCompareFunctionLessEqual;
	case VK_COMPARE_OP_GREATER:				return MTLCompareFunctionGreater;
	case VK_COMPARE_OP_NOT_EQUAL:			return MTLCompareFunctionNotEqual;
	case VK_COMPARE_OP_GREATER_OR_EQUAL:	return MTLCompareFunctionGreaterEqual;
	case VK_COMPARE_OP_ALWAYS:				return MTLCompareFunctionAlways;
	}
}
static MTLSamplerAddressMode MTL_Address(VkSamplerAddressMode m)
{
	switch(m)
	{
	default:
	case VK_SAMPLER_ADDRESS_MODE_REPEAT:			return MTLSamplerAddressModeRepeat;
	case VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT:	return MTLSamplerAddressModeMirrorRepeat;
	case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE:		return MTLSamplerAddressModeClampToEdge;
	case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER:	return MTLSamplerAddressModeClampToBorderColor;
	}
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateSampler(VkDevice dev, const VkSamplerCreateInfo *info, const VkAllocationCallbacks *cb, VkSampler *out)
{
	FTESampler *s = [FTESampler new];
	@autoreleasepool
	{
		MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
		d.minFilter = (info->minFilter == VK_FILTER_LINEAR)?MTLSamplerMinMagFilterLinear:MTLSamplerMinMagFilterNearest;
		d.magFilter = (info->magFilter == VK_FILTER_LINEAR)?MTLSamplerMinMagFilterLinear:MTLSamplerMinMagFilterNearest;
		d.mipFilter = (info->mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR)?MTLSamplerMipFilterLinear:MTLSamplerMipFilterNearest;
		d.sAddressMode = MTL_Address(info->addressModeU);
		d.tAddressMode = MTL_Address(info->addressModeV);
		d.rAddressMode = MTL_Address(info->addressModeW);
		d.maxAnisotropy = info->anisotropyEnable?bound(1, (int)info->maxAnisotropy, 16):1;
		d.lodMinClamp = max(0, info->minLod);
		d.lodMaxClamp = max(d.lodMinClamp, info->maxLod);
		if (info->compareEnable)
			d.compareFunction = MTL_Compare(info->compareOp);
		if (info->mipLodBias && [d respondsToSelector:NSSelectorFromString(@"setLodBias:")])
			[d setValue:@(info->mipLodBias) forKey:@"lodBias"];	//macos 26+. there's no equivalent before that.
		s->s = [mtl.dev newSamplerStateWithDescriptor:d];
	}
	if (!s->s)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	*out = NEWHANDLE(VkSampler, s);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroySampler(VkDevice dev, VkSampler s, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(s);
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//shaders and pipelines

static uint64_t MTL_HashSPIRV(const void *d, size_t len)
{	//keep in sync with tools/metal-shaders/convert.cpp
	const unsigned char *b = d;
	uint64_t h = 0xcbf29ce484222325ull;
	while (len--)
		h = (h ^ *b++) * 0x100000001b3ull;
	return h;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateShaderModule(VkDevice dev, const VkShaderModuleCreateInfo *info, const VkAllocationCallbacks *cb, VkShaderModule *out)
{	//compiled when a pipeline first needs it, as many never are.
	uint64_t h = MTL_HashSPIRV(info->pCode, info->codeSize);
	FTEShader *s = [FTEShader new];
	size_t i;
	for (i = 0; i < countof(mtl_shadersrc); i++)
		if (mtl_shadersrc[i].hash == h)
			s->src = &mtl_shadersrc[i];
	*out = NEWHANDLE(VkShaderModule, s);
	return VK_SUCCESS;	//(if it's missing then we complain when it gets used)
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyShaderModule(VkDevice dev, VkShaderModule s, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(s);
}
static id<MTLFunction> MTL_ShaderFunction(const VkPipelineShaderStageCreateInfo *stage)
{
	__unsafe_unretained FTEShader *s = H2O(FTEShader, stage->module);
	NSError *err = nil;
	id<MTLFunction> fn;
	NSDictionary<NSString *, MTLFunctionConstant *> *consts;
	if (!s->src)
	{
		Con_Printf(CON_ERROR"Metal: no metal version of this shader (tools/metal-shaders needs to be run again, or it's from a mod)\n");
		return nil;
	}
	@synchronized(s)	//(r_precompile uses several threads)
	{
	if (!s->lib)
	{
		MTLCompileOptions *o = [MTLCompileOptions new];
		o.languageVersion = MTLLanguageVersion2_3;
		if (@available(macOS 11.0, *))
			o.preserveInvariance = YES;
		s->lib = [mtl.dev newLibraryWithSource:@(s->src->source) options:o error:&err];
		if (!s->lib)
		{
			Con_Printf(CON_ERROR"Metal: compiling %s: %s\n", s->src->name, err.localizedDescription.UTF8String);
			return nil;
		}
	}
	}
	fn = [s->lib newFunctionWithName:@"fte_main"];
	consts = fn.functionConstantsDictionary;
	if (!consts.count)
		return fn;
	{
		MTLFunctionConstantValues *vals = [MTLFunctionConstantValues new];
		const VkSpecializationInfo *spec = stage->pSpecializationInfo;
		uint32_t i;
		for (MTLFunctionConstant *c in consts.allValues)
		{
			for (i = 0; spec && i < spec->mapEntryCount; i++)
			{
				if (spec->pMapEntries[i].constantID == c.index)
				{
					const void *v = (const char*)spec->pData + spec->pMapEntries[i].offset;
					if (c.type == MTLDataTypeBool)
					{
						bool b = *(const uint32_t*)v != 0;
						[vals setConstantValue:&b type:MTLDataTypeBool atIndex:c.index];
					}
					else
						[vals setConstantValue:v type:c.type atIndex:c.index];
					break;
				}
			}
		}
		fn = [s->lib newFunctionWithName:@"fte_main" constantValues:vals error:&err];
		if (!fn)
			Con_Printf(CON_ERROR"Metal: specialising %s: %s\n", s->src->name, err.localizedDescription.UTF8String);
	}
	return fn;
}
static MTLBlendFactor MTL_Blend(VkBlendFactor f)
{
	switch(f)
	{
	default:
	case VK_BLEND_FACTOR_ZERO:					return MTLBlendFactorZero;
	case VK_BLEND_FACTOR_ONE:					return MTLBlendFactorOne;
	case VK_BLEND_FACTOR_SRC_COLOR:				return MTLBlendFactorSourceColor;
	case VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR:	return MTLBlendFactorOneMinusSourceColor;
	case VK_BLEND_FACTOR_DST_COLOR:				return MTLBlendFactorDestinationColor;
	case VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR:	return MTLBlendFactorOneMinusDestinationColor;
	case VK_BLEND_FACTOR_SRC_ALPHA:				return MTLBlendFactorSourceAlpha;
	case VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA:	return MTLBlendFactorOneMinusSourceAlpha;
	case VK_BLEND_FACTOR_DST_ALPHA:				return MTLBlendFactorDestinationAlpha;
	case VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA:	return MTLBlendFactorOneMinusDestinationAlpha;
	case VK_BLEND_FACTOR_SRC_ALPHA_SATURATE:	return MTLBlendFactorSourceAlphaSaturated;
	}
}
static MTLVertexFormat MTL_VertexFormat(VkFormat f)
{
	switch(f)
	{
	case VK_FORMAT_R32_SFLOAT:			return MTLVertexFormatFloat;
	case VK_FORMAT_R32G32_SFLOAT:		return MTLVertexFormatFloat2;
	default:
	case VK_FORMAT_R32G32B32_SFLOAT:	return MTLVertexFormatFloat3;
	case VK_FORMAT_R32G32B32A32_SFLOAT:	return MTLVertexFormatFloat4;
	}
}
static VkResult MTL_CreateGraphicsPipeline(const VkGraphicsPipelineCreateInfo *info, VkPipeline *out)
{
	__unsafe_unretained FTEPass *pass = H2O(FTEPass, info->renderPass);
	FTEPipeline *p = [FTEPipeline new];
	MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
	MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
	const VkPipelineRasterizationStateCreateInfo *rs = info->pRasterizationState;
	const VkPipelineDepthStencilStateCreateInfo *ds = info->pDepthStencilState;
	const VkPipelineColorBlendStateCreateInfo *cb = info->pColorBlendState;
	const VkPipelineVertexInputStateCreateInfo *vi = info->pVertexInputState;
	NSError *err = nil;
	uint32_t i;

	for (i = 0; i < info->stageCount; i++)
	{
		id<MTLFunction> fn = MTL_ShaderFunction(&info->pStages[i]);
		if (!fn)
			return VK_ERROR_INITIALIZATION_FAILED;
		if (info->pStages[i].stage == VK_SHADER_STAGE_VERTEX_BIT)
		{
			d.vertexFunction = fn;
			for (MTLVertexAttribute *a in fn.vertexAttributes)
				if (a.active && a.attributeIndex < 32)
					p->vattribs |= 1u<<a.attributeIndex;
		}
		else
			d.fragmentFunction = fn;
		d.label = @(H2O(FTEShader, info->pStages[i].module)->src->name);
	}

	for (i = 0; i < vi->vertexAttributeDescriptionCount; i++)
	{
		const VkVertexInputAttributeDescription *a = &vi->pVertexAttributeDescriptions[i];
		if (!(p->vattribs & (1u<<a->location)))
			continue;
		vd.attributes[a->location].format = MTL_VertexFormat(a->format);
		vd.attributes[a->location].offset = a->offset;
		vd.attributes[a->location].bufferIndex = MTLSLOT_VERTEX+a->binding;
	}
	for (i = 0; i < vi->vertexBindingDescriptionCount; i++)
	{
		const VkVertexInputBindingDescription *b = &vi->pVertexBindingDescriptions[i];
		if (!(p->vattribs & (1u<<b->binding)))
			continue;	//(the game's streams each hold the one attribute, with the same index)
		vd.layouts[MTLSLOT_VERTEX+b->binding].stride = b->stride;
		vd.layouts[MTLSLOT_VERTEX+b->binding].stepFunction = MTLVertexStepFunctionPerVertex;
	}
	d.vertexDescriptor = vd;

	d.rasterSampleCount = max(1, info->pMultisampleState->rasterizationSamples);
	if (pass->depth != VK_ATTACHMENT_UNUSED)
		d.depthAttachmentPixelFormat = MTL_Format(pass->attach[pass->depth].format)->mtl;
	for (i = 0; i < pass->numcolour; i++)
	{
		MTLRenderPipelineColorAttachmentDescriptor *a = d.colorAttachments[i];
		const VkPipelineColorBlendAttachmentState *b = (i < cb->attachmentCount)?&cb->pAttachments[i]:NULL;
		if (pass->colour[i] == VK_ATTACHMENT_UNUSED)
			continue;
		a.pixelFormat = MTL_Format(pass->attach[pass->colour[i]].format)->mtl;
		a.writeMask = MTLColorWriteMaskNone;
		if (!b)
			continue;
		if (b->colorWriteMask & VK_COLOR_COMPONENT_R_BIT)	a.writeMask |= MTLColorWriteMaskRed;
		if (b->colorWriteMask & VK_COLOR_COMPONENT_G_BIT)	a.writeMask |= MTLColorWriteMaskGreen;
		if (b->colorWriteMask & VK_COLOR_COMPONENT_B_BIT)	a.writeMask |= MTLColorWriteMaskBlue;
		if (b->colorWriteMask & VK_COLOR_COMPONENT_A_BIT)	a.writeMask |= MTLColorWriteMaskAlpha;
		a.blendingEnabled = b->blendEnable;
		if (b->blendEnable)
		{	//the game only ever adds.
			a.sourceRGBBlendFactor = MTL_Blend(b->srcColorBlendFactor);
			a.destinationRGBBlendFactor = MTL_Blend(b->dstColorBlendFactor);
			a.sourceAlphaBlendFactor = MTL_Blend(b->srcAlphaBlendFactor);
			a.destinationAlphaBlendFactor = MTL_Blend(b->dstAlphaBlendFactor);
		}
	}
	if (!pass->numcolour)
	{	//depth only. solid surfaces don't need a fragment shader at all, which lets the gpu race through them. masked ones have to be able to discard.
		const VkSpecializationInfo *spec = info->pStages[0].pSpecializationInfo;
		bool masked = false;
		for (i = 0; spec && i < spec->mapEntryCount; i++)
			if (!spec->pMapEntries[i].constantID)	//alpha test mode
				masked = *(const int*)((const char*)spec->pData + spec->pMapEntries[i].offset) != 0;
		if (!masked)
			d.fragmentFunction = nil;
	}
	d.inputPrimitiveTopology = (info->pInputAssemblyState->topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST)?MTLPrimitiveTopologyClassLine:MTLPrimitiveTopologyClassTriangle;

	p->rs = [mtl.dev newRenderPipelineStateWithDescriptor:d error:&err];
	if (!p->rs)
	{
		Con_Printf(CON_ERROR"Metal: pipeline %s: %s\n", d.label.UTF8String, err.localizedDescription.UTF8String);
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	if (pass->depth != VK_ATTACHMENT_UNUSED)
	{
		MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new];
		//(in vulkan, nothing gets written when the test is off)
		dd.depthCompareFunction = ds->depthTestEnable?MTL_Compare(ds->depthCompareOp):MTLCompareFunctionAlways;
		dd.depthWriteEnabled = ds->depthTestEnable && ds->depthWriteEnable;
		p->ds = [mtl.dev newDepthStencilStateWithDescriptor:dd];
	}
	p->prim = (info->pInputAssemblyState->topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST)?MTLPrimitiveTypeLine:MTLPrimitiveTypeTriangle;
	p->cull = (rs->cullMode & VK_CULL_MODE_FRONT_BIT)?MTLCullModeFront:(rs->cullMode & VK_CULL_MODE_BACK_BIT)?MTLCullModeBack:MTLCullModeNone;
	p->winding = (rs->frontFace == VK_FRONT_FACE_COUNTER_CLOCKWISE)?MTLWindingCounterClockwise:MTLWindingClockwise;
	p->fill = (rs->polygonMode == VK_POLYGON_MODE_LINE)?MTLTriangleFillModeLines:MTLTriangleFillModeFill;
	if (rs->depthBiasEnable)
	{
		p->biasconst = rs->depthBiasConstantFactor;
		p->biasslope = rs->depthBiasSlopeFactor;
		p->biasclamp = rs->depthBiasClamp;
	}
	*out = NEWHANDLE(VkPipeline, p);
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateGraphicsPipelines(VkDevice dev, VkPipelineCache cache, uint32_t num, const VkGraphicsPipelineCreateInfo *info, const VkAllocationCallbacks *cb, VkPipeline *out)
{
	VkResult r = VK_SUCCESS, e;
	@autoreleasepool
	{
		while (num --> 0)
		{
			*out = VK_NULL_HANDLE;
			e = MTL_CreateGraphicsPipeline(info++, out++);
			if (e != VK_SUCCESS)
				r = e;
		}
	}
	return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateComputePipelines(VkDevice dev, VkPipelineCache cache, uint32_t num, const VkComputePipelineCreateInfo *info, const VkAllocationCallbacks *cb, VkPipeline *out)
{
	@autoreleasepool
	{
		while (num --> 0)
		{
			NSError *err = nil;
			id<MTLFunction> fn = MTL_ShaderFunction(&info->stage);
			FTEPipeline *p = [FTEPipeline new];
			const uint32_t *wg;
			*out = VK_NULL_HANDLE;
			if (!fn)
				return VK_ERROR_INITIALIZATION_FAILED;
			p->cs = [mtl.dev newComputePipelineStateWithFunction:fn error:&err];
			if (!p->cs)
			{
				Con_Printf(CON_ERROR"Metal: compute pipeline: %s\n", err.localizedDescription.UTF8String);
				return VK_ERROR_INITIALIZATION_FAILED;
			}
			wg = H2O(FTEShader, info->stage.module)->src->workgroup;
			p->workgroup = MTLSizeMake(wg[0], wg[1], wg[2]);
			*out++ = NEWHANDLE(VkPipeline, p);
			info++;
		}
	}
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyPipeline(VkDevice dev, VkPipeline p, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(p);
}
//macos keeps its own cache of compiled shaders.
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreatePipelineCache(VkDevice dev, const VkPipelineCacheCreateInfo *info, const VkAllocationCallbacks *cb, VkPipelineCache *out)
{
	*out = (VkPipelineCache)&mtl;
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_GetPipelineCacheData(VkDevice dev, VkPipelineCache c, size_t *size, void *data)
{
	*size = 0;
	return VK_INCOMPLETE;	//nothing worth saving, and don't let it write over the vulkan renderer's.
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyPipelineCache(VkDevice dev, VkPipelineCache c, const VkAllocationCallbacks *cb)
{
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreatePipelineLayout(VkDevice dev, const VkPipelineLayoutCreateInfo *info, const VkAllocationCallbacks *cb, VkPipelineLayout *out)
{
	*out = (VkPipelineLayout)&mtl;	//the slots are fixed
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyPipelineLayout(VkDevice dev, VkPipelineLayout l, const VkAllocationCallbacks *cb)
{
}

static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateRenderPass(VkDevice dev, const VkRenderPassCreateInfo *info, const VkAllocationCallbacks *cb, VkRenderPass *out)
{
	FTEPass *p = [FTEPass new];
	const VkSubpassDescription *s = &info->pSubpasses[0];
	uint32_t i;
	p->numattach = min(info->attachmentCount, countof(p->attach));
	memcpy(p->attach, info->pAttachments, sizeof(*p->attach)*p->numattach);
	for (i = 0; i < s->colorAttachmentCount && i < MTL_MAXCOLOUR; i++)
	{
		p->colour[i] = s->pColorAttachments[i].attachment;
		p->resolve[i] = s->pResolveAttachments?s->pResolveAttachments[i].attachment:VK_ATTACHMENT_UNUSED;
		if (p->colour[i] != VK_ATTACHMENT_UNUSED)
			p->numcolour = i+1;
	}
	p->depth = s->pDepthStencilAttachment?s->pDepthStencilAttachment->attachment:VK_ATTACHMENT_UNUSED;
	*out = NEWHANDLE(VkRenderPass, p);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyRenderPass(VkDevice dev, VkRenderPass p, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(p);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateFramebuffer(VkDevice dev, const VkFramebufferCreateInfo *info, const VkAllocationCallbacks *cb, VkFramebuffer *out)
{
	FTEFramebuffer *f = [FTEFramebuffer new];
	uint32_t i;
	f->numviews = min(info->attachmentCount, countof(f->view));
	for (i = 0; i < f->numviews; i++)
		f->view[i] = H2O(FTEView, info->pAttachments[i]);
	f->width = info->width;
	f->height = info->height;
	*out = NEWHANDLE(VkFramebuffer, f);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyFramebuffer(VkDevice dev, VkFramebuffer f, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(f);
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//descriptors

static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateDescriptorSetLayout(VkDevice dev, const VkDescriptorSetLayoutCreateInfo *info, const VkAllocationCallbacks *cb, VkDescriptorSetLayout *out)
{
	FTEDescLayout *l = [FTEDescLayout new];
	l->num = min(info->bindingCount, MTL_MAXTEXTURES);
	memcpy(l->b, info->pBindings, sizeof(*l->b)*l->num);
	*out = NEWHANDLE(VkDescriptorSetLayout, l);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyDescriptorSetLayout(VkDevice dev, VkDescriptorSetLayout l, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(l);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateDescriptorPool(VkDevice dev, const VkDescriptorPoolCreateInfo *info, const VkAllocationCallbacks *cb, VkDescriptorPool *out)
{
	FTEDescPool *p = [FTEDescPool new];
	p->sets = [NSMutableArray new];
	*out = NEWHANDLE(VkDescriptorPool, p);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyDescriptorPool(VkDevice dev, VkDescriptorPool p, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(p);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_ResetDescriptorPool(VkDevice dev, VkDescriptorPool p, VkDescriptorPoolResetFlags flags)
{
	[H2O(FTEDescPool, p)->sets removeAllObjects];
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_AllocateDescriptorSets(VkDevice dev, const VkDescriptorSetAllocateInfo *info, VkDescriptorSet *out)
{
	__unsafe_unretained FTEDescPool *p = H2O(FTEDescPool, info->descriptorPool);
	uint32_t i;
	for (i = 0; i < info->descriptorSetCount; i++)
	{
		FTEDescSet *s = [FTEDescSet new];
		s->numbindings = H2O(FTEDescLayout, info->pSetLayouts[i])->num;
		[p->sets addObject:s];	//(the pool owns it)
		out[i] = (VkDescriptorSet)(__bridge void*)s;
	}
	return VK_SUCCESS;
}
static void MTL_WriteBinding(struct mtlbinding *b, const VkWriteDescriptorSet *w)
{
	b->type = w->descriptorType;
	if (w->pImageInfo)
	{
		b->view = H2O(FTEView, w->pImageInfo->imageView);
		b->samp = H2O(FTESampler, w->pImageInfo->sampler);
	}
	else if (w->pBufferInfo)
	{
		b->buf = H2O(FTEBuffer, w->pBufferInfo->buffer);
		b->offset = w->pBufferInfo->offset;
	}
}
static VKAPI_ATTR void VKAPI_CALL MTL_UpdateDescriptorSets(VkDevice dev, uint32_t num, const VkWriteDescriptorSet *w, uint32_t numcopies, const VkCopyDescriptorSet *copies)
{
	for (; num --> 0; w++)
		if (w->dstBinding < MTL_MAXTEXTURES)
			MTL_WriteBinding(&H2O(FTEDescSet, w->dstSet)->b[w->dstBinding], w);
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//command buffers

static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateCommandPool(VkDevice dev, const VkCommandPoolCreateInfo *info, const VkAllocationCallbacks *cb, VkCommandPool *out)
{
	FTECmdPool *p = [FTECmdPool new];
	p->q = mtl.queue[info->queueFamilyIndex%MTL_QUEUES];
	p->mainqueue = !(info->queueFamilyIndex%MTL_QUEUES);
	p->cbufs = [NSMutableSet new];
	*out = NEWHANDLE(VkCommandPool, p);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyCommandPool(VkDevice dev, VkCommandPool p, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(p);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_ResetCommandPool(VkDevice dev, VkCommandPool p, VkCommandPoolResetFlags flags)
{
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_AllocateCommandBuffers(VkDevice dev, const VkCommandBufferAllocateInfo *info, VkCommandBuffer *out)
{
	__unsafe_unretained FTECmdPool *p = H2O(FTECmdPool, info->commandPool);
	uint32_t i;
	for (i = 0; i < info->commandBufferCount; i++)
	{
		FTECmd *c = [FTECmd new];
		c->pool = p;
		[p->cbufs addObject:c];
		out[i] = (VkCommandBuffer)(__bridge void*)c;
	}
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_FreeCommandBuffers(VkDevice dev, VkCommandPool pool, uint32_t num, const VkCommandBuffer *c)
{
	for (; num --> 0; c++)
		if (*c)
			[H2O(FTECmdPool, pool)->cbufs removeObject:H2O(FTECmd, *c)];
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_ResetCommandBuffer(VkCommandBuffer cbuf, VkCommandBufferResetFlags flags)
{
	return VK_SUCCESS;
}
//each of metal's command buffers costs the cpu and gpu some time to hand over, so the game's little ones (uploads, fog, each step of ssao and bloom...)
//get recorded into a shared one where possible. the rules:
//	a simple command buffer (VK_CBUF_SIMPLE) may join the last batch, if nothing else is being recorded into that.
//	anything else (the scene, the screen) starts its own batch, as others get recorded and submitted while it's still going.
//	something that turns up partway through a simple one (a texture getting loaded when it's first needed) can't join anything. it's sent by itself,
//		ahead of the batch that it interrupted, which is where it's needed.
//	once something in a different batch has ended, nothing more may join the older one. so batches can be sent in the order that the game submits them.
static FTEBatch *MTL_JoinBatch(__unsafe_unretained FTECmd *c)
{
	FTEBatch *b = nil;
	bool shareable = c->pool->mainqueue && pthread_equal(pthread_self(), mtl.mainthread);
	pthread_mutex_lock(&mtl.lock);
	if (shareable && c->simple && mtl.joinable && !mtl.joinable->open && !mtl.joinable->committed && mtl.joinable->total < MTL_MAXBATCH)
		b = mtl.joinable;
	else
	{
		b = [FTEBatch new];
		b->fences = [NSMutableArray new];
		b->solo = !shareable || mtl.numsimple;
	}
	b->open++;
	b->total++;
	if (shareable)
	{
		mtl.numopen++;
		if (c->simple)
			mtl.numsimple++;
	}
	pthread_mutex_unlock(&mtl.lock);
	if (!b->cb)
	{	//unretained: the game already keeps everything alive until the gpu has finished with it.
		b->cb = [c->pool->q commandBufferWithUnretainedReferences];
	}
	return b;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_BeginCommandBuffer(VkCommandBuffer cbuf, const VkCommandBufferBeginInfo *info)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	c->simple = !!(info->flags & VK_CBUF_SIMPLE);
	@autoreleasepool
	{
		c->batch = MTL_JoinBatch(c);
		c->cb = c->batch->cb;
	}
	c->pipe = c->cpipe = nil;
	c->cset = nil;
	c->pushsize = 0;
	c->hasviewport = c->hasscissor = false;
	c->timed = nil;
	return c->cb?VK_SUCCESS:VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
//r_profile: a pair of samples for an encoder that's about to be created. returns the first's index, or -1 if we're not timing.
static int MTL_TimeEncoder(__unsafe_unretained FTECmd *c)
{
	unsigned int i;
	if (!c->timed || !mtl.samples || c->timed->num == countof(c->timed->first))
		return -1;
	i = mtl.nextsample;
	mtl.nextsample = (mtl.nextsample+2) % MTL_MAXSAMPLES;
	c->timed->first[c->timed->num++] = i;
	return i;
}
//stops copies and compute (or, with inpass, drawing) so that something else can start.
static void MTL_EndEncoders(__unsafe_unretained FTECmd *c, bool inpass)
{
	if (c->be)
	{
		[c->be endEncoding];
		c->be = nil;
	}
	if (c->ce)
	{
		[c->ce endEncoding];
		c->ce = nil;
	}
	if (inpass && c->re)
	{
		[c->re endEncoding];
		c->re = nil;
	}
}
static __unsafe_unretained id<MTLBlitCommandEncoder> MTL_Blitter(__unsafe_unretained FTECmd *c)
{
	if (!c->be)
	{
		MTL_EndEncoders(c, true);
		@autoreleasepool
		{
			int t = MTL_TimeEncoder(c);
			if (t >= 0)
			{
				if (@available(macOS 11.0, *))
				{
					MTLBlitPassDescriptor *d = [MTLBlitPassDescriptor blitPassDescriptor];
					d.sampleBufferAttachments[0].sampleBuffer = mtl.samples;
					d.sampleBufferAttachments[0].startOfEncoderSampleIndex = t;
					d.sampleBufferAttachments[0].endOfEncoderSampleIndex = t+1;
					c->be = [c->cb blitCommandEncoderWithDescriptor:d];
				}
			}
			else
				c->be = [c->cb blitCommandEncoder];
		}
	}
	return c->be;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_EndCommandBuffer(VkCommandBuffer cbuf)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	MTL_EndEncoders(c, true);
	pthread_mutex_lock(&mtl.lock);
	c->batch->open--;
	c->batch->ended++;
	if (c->pool->mainqueue && pthread_equal(pthread_self(), mtl.mainthread))
	{
		mtl.numopen--;
		if (c->simple)
			mtl.numsimple--;
		//(the frame itself is the outermost, and gets sent as soon as it's submitted)
		if (!c->batch->solo)
			mtl.joinable = (c->simple || mtl.numopen)?c->batch:nil;
	}
	pthread_mutex_unlock(&mtl.lock);
	return VK_SUCCESS;
}

//a new render encoder has nothing set.
static void MTL_ForgetState(__unsafe_unretained FTECmd *c)
{
	c->cur_rs = nil;
	c->cur_ds = nil;
	c->cur_cull = MTLCullModeNone;
	c->cur_winding = MTLWindingClockwise;
	c->cur_fill = MTLTriangleFillModeFill;
	c->cur_bias[0] = c->cur_bias[1] = c->cur_bias[2] = 0;
	memset(c->cur_vb, 0, sizeof(c->cur_vb));
	memset(c->cur_fb, 0, sizeof(c->cur_fb));
	memset(c->cur_ft, 0, sizeof(c->cur_ft));
	memset(c->cur_fs, 0, sizeof(c->cur_fs));
}
static void MTL_ApplyPipeline(__unsafe_unretained FTECmd *c)
{
	__unsafe_unretained FTEPipeline *p = c->pipe;
	if (!p || !c->re)
		return;
	if (c->cur_rs != p->rs)
	{
		[c->re setRenderPipelineState:p->rs];
		c->cur_rs = p->rs;
	}
	if (p->ds && c->cur_ds != p->ds)
	{
		[c->re setDepthStencilState:p->ds];
		c->cur_ds = p->ds;
	}
	if (c->cur_cull != p->cull)
		[c->re setCullMode:p->cull], c->cur_cull = p->cull;
	if (c->cur_winding != p->winding)
		[c->re setFrontFacingWinding:p->winding], c->cur_winding = p->winding;
	if (c->cur_fill != p->fill)
		[c->re setTriangleFillMode:p->fill], c->cur_fill = p->fill;
	if (c->cur_bias[0] != p->biasconst || c->cur_bias[1] != p->biasslope || c->cur_bias[2] != p->biasclamp)
	{
		[c->re setDepthBias:p->biasconst slopeScale:p->biasslope clamp:p->biasclamp];
		c->cur_bias[0] = p->biasconst;
		c->cur_bias[1] = p->biasslope;
		c->cur_bias[2] = p->biasclamp;
	}
}

static MTLLoadAction MTL_Load(VkAttachmentLoadOp op)
{
	return (op == VK_ATTACHMENT_LOAD_OP_LOAD)?MTLLoadActionLoad:(op == VK_ATTACHMENT_LOAD_OP_CLEAR)?MTLLoadActionClear:MTLLoadActionDontCare;
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdSetViewport(VkCommandBuffer cbuf, uint32_t first, uint32_t num, const VkViewport *v);
static VKAPI_ATTR void VKAPI_CALL MTL_CmdSetScissor(VkCommandBuffer cbuf, uint32_t first, uint32_t num, const VkRect2D *r);
static VKAPI_ATTR void VKAPI_CALL MTL_CmdBeginRenderPass(VkCommandBuffer cbuf, const VkRenderPassBeginInfo *info, VkSubpassContents contents)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	__unsafe_unretained FTEPass *p = H2O(FTEPass, info->renderPass);
	__unsafe_unretained FTEFramebuffer *fb = H2O(FTEFramebuffer, info->framebuffer);
	uint32_t i;
	static const VkClearValue noclear;

	MTL_EndEncoders(c, true);
	@autoreleasepool
	{
		MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
		c->pass = p;
		c->passwidth = fb->width;
		c->passheight = fb->height;
		c->passnumcolour = p->numcolour;
		c->passsamples = 1;
		c->passdepth = MTLPixelFormatInvalid;
		for (i = 0; i < p->numcolour; i++)
		{
			uint32_t a = p->colour[i];
			const VkClearValue *cv;
			c->passcolour[i] = MTLPixelFormatInvalid;
			if (a == VK_ATTACHMENT_UNUSED || a >= fb->numviews)
				continue;
			cv = (a < info->clearValueCount)?&info->pClearValues[a]:&noclear;
			d.colorAttachments[i].texture = MTL_ViewTex(fb->view[a]);
			d.colorAttachments[i].level = fb->view[a]->level;
			d.colorAttachments[i].slice = fb->view[a]->slice;
			d.colorAttachments[i].loadAction = MTL_Load(p->attach[a].loadOp);
			d.colorAttachments[i].storeAction = (p->attach[a].storeOp == VK_ATTACHMENT_STORE_OP_STORE)?MTLStoreActionStore:MTLStoreActionDontCare;
			d.colorAttachments[i].clearColor = MTLClearColorMake(cv->color.float32[0], cv->color.float32[1], cv->color.float32[2], cv->color.float32[3]);
			c->passcolour[i] = d.colorAttachments[i].texture.pixelFormat;
			c->passsamples = (unsigned int)d.colorAttachments[i].texture.sampleCount;
			if (p->resolve[i] != VK_ATTACHMENT_UNUSED && p->resolve[i] < fb->numviews)
			{
				__unsafe_unretained FTEView *r = fb->view[p->resolve[i]];
				d.colorAttachments[i].resolveTexture = MTL_ViewTex(r);
				d.colorAttachments[i].resolveLevel = r->level;
				d.colorAttachments[i].resolveSlice = r->slice;
				d.colorAttachments[i].storeAction = (p->attach[a].storeOp == VK_ATTACHMENT_STORE_OP_STORE)?MTLStoreActionStoreAndMultisampleResolve:MTLStoreActionMultisampleResolve;
			}
		}
		if (p->depth != VK_ATTACHMENT_UNUSED && p->depth < fb->numviews)
		{
			uint32_t a = p->depth;
			const VkClearValue *cv = (a < info->clearValueCount)?&info->pClearValues[a]:&noclear;
			__unsafe_unretained id<MTLTexture> t = MTL_ViewTex(fb->view[a]);
			d.depthAttachment.texture = t;
			d.depthAttachment.level = fb->view[a]->level;
			d.depthAttachment.slice = fb->view[a]->slice;
			d.depthAttachment.loadAction = MTL_Load(p->attach[a].loadOp);
			d.depthAttachment.storeAction = (p->attach[a].storeOp == VK_ATTACHMENT_STORE_OP_STORE && t.storageMode == MTLStorageModePrivate)?MTLStoreActionStore:MTLStoreActionDontCare;
			d.depthAttachment.clearDepth = cv->depthStencil.depth;
			c->passdepth = t.pixelFormat;
			c->passsamples = (unsigned int)t.sampleCount;
		}
		{	//(only the pixels: the next pass's vertices are often done at the same time, which would get counted twice)
			int t = MTL_TimeEncoder(c);
			if (t >= 0)
			{
				if (@available(macOS 11.0, *))
				{
					d.sampleBufferAttachments[0].sampleBuffer = mtl.samples;
					d.sampleBufferAttachments[0].startOfVertexSampleIndex = MTLCounterDontSample;
					d.sampleBufferAttachments[0].endOfVertexSampleIndex = MTLCounterDontSample;
					d.sampleBufferAttachments[0].startOfFragmentSampleIndex = t;
					d.sampleBufferAttachments[0].endOfFragmentSampleIndex = t+1;
				}
			}
		}
		c->re = [c->cb renderCommandEncoderWithDescriptor:d];
	}
	MTL_ForgetState(c);
	//vulkan keeps these from one pass to the next (eg: when a pass was only interrupted to copy the screen).
	if (c->hasviewport)
		MTL_CmdSetViewport(cbuf, 0, 1, &c->viewport);
	if (c->hasscissor)
		MTL_CmdSetScissor(cbuf, 0, 1, &c->scissor);
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdEndRenderPass(VkCommandBuffer cbuf)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	MTL_EndEncoders(c, true);
	c->pass = nil;
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdBindPipeline(VkCommandBuffer cbuf, VkPipelineBindPoint point, VkPipeline pipe)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	if (point == VK_PIPELINE_BIND_POINT_COMPUTE)
		c->cpipe = H2O(FTEPipeline, pipe);
	else
		c->pipe = H2O(FTEPipeline, pipe);	//set when drawing
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdSetViewport(VkCommandBuffer cbuf, uint32_t first, uint32_t num, const VkViewport *v)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	MTLViewport m = {v->x, v->y, v->width, v->height, v->minDepth, v->maxDepth};
	c->viewport = *v;
	c->hasviewport = true;
	[c->re setViewport:m];
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdSetScissor(VkCommandBuffer cbuf, uint32_t first, uint32_t num, const VkRect2D *r)
{	//metal insists that it's inside the render target.
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	int64_t x1 = bound(0, (int64_t)r->offset.x, (int64_t)c->passwidth), y1 = bound(0, (int64_t)r->offset.y, (int64_t)c->passheight);
	int64_t x2 = bound(x1, (int64_t)r->offset.x + r->extent.width, (int64_t)c->passwidth), y2 = bound(y1, (int64_t)r->offset.y + r->extent.height, (int64_t)c->passheight);
	MTLScissorRect m = {(NSUInteger)x1, (NSUInteger)y1, (NSUInteger)(x2-x1), (NSUInteger)(y2-y1)};
	c->scissor = *r;
	c->hasscissor = true;
	[c->re setScissorRect:m];
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdBindIndexBuffer(VkCommandBuffer cbuf, VkBuffer buf, VkDeviceSize offset, VkIndexType type)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	c->ibuf = H2O(FTEBuffer, buf);
	c->ioffset = c->ibuf->offset + offset;
	c->itype = (type == VK_INDEX_TYPE_UINT16)?MTLIndexTypeUInt16:MTLIndexTypeUInt32;
}
static inline void MTL_SetVertexBuffer(__unsafe_unretained FTECmd *c, __unsafe_unretained id<MTLBuffer> buf, NSUInteger offset, unsigned int slot)
{
	if (c->cur_vb[slot] != buf)
	{
		[c->re setVertexBuffer:buf offset:offset atIndex:slot];
		c->cur_vb[slot] = buf;
		c->cur_vo[slot] = offset;
	}
	else if (c->cur_vo[slot] != offset)
	{
		[c->re setVertexBufferOffset:offset atIndex:slot];
		c->cur_vo[slot] = offset;
	}
}
static inline void MTL_SetFragmentBuffer(__unsafe_unretained FTECmd *c, __unsafe_unretained id<MTLBuffer> buf, NSUInteger offset, unsigned int slot)
{
	if (c->cur_fb[slot] != buf)
	{
		[c->re setFragmentBuffer:buf offset:offset atIndex:slot];
		c->cur_fb[slot] = buf;
		c->cur_fo[slot] = offset;
	}
	else if (c->cur_fo[slot] != offset)
	{
		[c->re setFragmentBufferOffset:offset atIndex:slot];
		c->cur_fo[slot] = offset;
	}
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdBindVertexBuffers(VkCommandBuffer cbuf, uint32_t first, uint32_t num, const VkBuffer *bufs, const VkDeviceSize *offsets)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	uint32_t i;
	for (i = 0; i < num; i++)
	{
		if (bufs[i])
		{
			__unsafe_unretained FTEBuffer *b = H2O(FTEBuffer, bufs[i]);
			MTL_SetVertexBuffer(c, b->buf, b->offset + offsets[i], MTLSLOT_VERTEX+first+i);
		}
		else	//a mesh without that kind of data
			MTL_SetVertexBuffer(c, mtl.zeros, 0, MTLSLOT_VERTEX+first+i);
	}
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdPushDescriptorSetKHR(VkCommandBuffer cbuf, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t set, uint32_t num, const VkWriteDescriptorSet *w)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	for (; num --> 0; w++)
	{
		unsigned int b = w->dstBinding;
		if (w->pImageInfo)
		{
			__unsafe_unretained id<MTLTexture> t = MTL_ViewTex(H2O(FTEView, w->pImageInfo->imageView));
			__unsafe_unretained id<MTLSamplerState> s = H2O(FTESampler, w->pImageInfo->sampler)->s;
			if (b < MTL_MAXTEXTURES && c->cur_ft[b] != t)
			{
				[c->re setFragmentTexture:t atIndex:b];
				c->cur_ft[b] = t;
			}
			if (b < MTL_MAXSAMPLERS && c->cur_fs[b] != s)
			{
				[c->re setFragmentSamplerState:s atIndex:b];
				c->cur_fs[b] = s;
			}
		}
		else if (w->pBufferInfo && w->pBufferInfo->buffer && b < MTL_MAXUNIFORMS)
		{
			__unsafe_unretained FTEBuffer *u = H2O(FTEBuffer, w->pBufferInfo->buffer);
			MTL_SetVertexBuffer(c, u->buf, u->offset + w->pBufferInfo->offset, MTLSLOT_UNIFORM+b);
			MTL_SetFragmentBuffer(c, u->buf, u->offset + w->pBufferInfo->offset, MTLSLOT_UNIFORM+b);
		}
	}
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdBindDescriptorSets(VkCommandBuffer cbuf, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t first, uint32_t num, const VkDescriptorSet *sets, uint32_t numdyn, const uint32_t *dyn)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	__unsafe_unretained FTEDescSet *s = H2O(FTEDescSet, sets[0]);
	unsigned int i;
	if (point == VK_PIPELINE_BIND_POINT_COMPUTE)
	{
		c->cset = s;
		for (i = 0; i < countof(c->cdynoffset); i++)
			c->cdynoffset[i] = (i < numdyn)?dyn[i]:0;
		return;
	}
	//only when vk_khr_push_descriptor is turned off.
	for (i = 0; i < s->numbindings; i++)
	{
		struct mtlbinding *b = &s->b[i];
		if (b->view)
		{
			[c->re setFragmentTexture:MTL_ViewTex(b->view) atIndex:i];
			c->cur_ft[i] = MTL_ViewTex(b->view);
			if (i < MTL_MAXSAMPLERS && b->samp)
			{
				[c->re setFragmentSamplerState:b->samp->s atIndex:i];
				c->cur_fs[i] = b->samp->s;
			}
		}
		else if (b->buf && i < MTL_MAXUNIFORMS)
		{
			MTL_SetVertexBuffer(c, b->buf->buf, b->buf->offset + b->offset, MTLSLOT_UNIFORM+i);
			MTL_SetFragmentBuffer(c, b->buf->buf, b->buf->offset + b->offset, MTLSLOT_UNIFORM+i);
		}
	}
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdPushConstants(VkCommandBuffer cbuf, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset, uint32_t size, const void *data)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	if (stages & VK_SHADER_STAGE_COMPUTE_BIT)
	{
		if (offset+size > sizeof(c->push))
			return;
		memcpy(c->push+offset, data, size);
		c->pushsize = max(c->pushsize, offset+size);
		return;
	}
	if (stages & VK_SHADER_STAGE_VERTEX_BIT)
		[c->re setVertexBytes:data length:size atIndex:MTLSLOT_PUSH];
	if (stages & VK_SHADER_STAGE_FRAGMENT_BIT)
		[c->re setFragmentBytes:data length:size atIndex:MTLSLOT_PUSH];
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdDrawIndexed(VkCommandBuffer cbuf, uint32_t count, uint32_t instances, uint32_t first, int32_t vertoffset, uint32_t firstinstance)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	if (!count || !c->pipe)
		return;
	MTL_ApplyPipeline(c);
	[c->re drawIndexedPrimitives:c->pipe->prim indexCount:count indexType:c->itype indexBuffer:c->ibuf->buf indexBufferOffset:c->ioffset + first*((c->itype == MTLIndexTypeUInt16)?2:4)];
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdDraw(VkCommandBuffer cbuf, uint32_t count, uint32_t instances, uint32_t first, uint32_t firstinstance)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	if (!count || !c->pipe)
		return;
	MTL_ApplyPipeline(c);
	[c->re drawPrimitives:c->pipe->prim vertexStart:first vertexCount:count];
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdDispatch(VkCommandBuffer cbuf, uint32_t x, uint32_t y, uint32_t z)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	unsigned int i, dyn = 0;
	if (!c->cpipe || !c->cset)
		return;
	if (!c->ce)
	{
		MTL_EndEncoders(c, true);
		@autoreleasepool
		{
			int t = MTL_TimeEncoder(c);
			if (t >= 0)
			{
				if (@available(macOS 11.0, *))
				{
					MTLComputePassDescriptor *d = [MTLComputePassDescriptor computePassDescriptor];
					d.sampleBufferAttachments[0].sampleBuffer = mtl.samples;
					d.sampleBufferAttachments[0].startOfEncoderSampleIndex = t;
					d.sampleBufferAttachments[0].endOfEncoderSampleIndex = t+1;
					c->ce = [c->cb computeCommandEncoderWithDescriptor:d];
				}
			}
			else
				c->ce = [c->cb computeCommandEncoder];
		}
	}
	[c->ce setComputePipelineState:c->cpipe->cs];
	for (i = 0; i < c->cset->numbindings; i++)
	{
		struct mtlbinding *b = &c->cset->b[i];
		if (b->view)
		{
			[c->ce setTexture:MTL_ViewTex(b->view) atIndex:i];
			if (b->samp && i < MTL_MAXSAMPLERS)
				[c->ce setSamplerState:b->samp->s atIndex:i];
		}
		else if (b->buf)
		{
			NSUInteger ofs = b->buf->offset + b->offset;
			if ((b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) && dyn < countof(c->cdynoffset))
				ofs += c->cdynoffset[dyn++];
			[c->ce setBuffer:b->buf->buf offset:ofs atIndex:MTLSLOT_UNIFORM+i];
		}
	}
	if (c->pushsize)
		[c->ce setBytes:c->push length:c->pushsize atIndex:MTLSLOT_PUSH];
	[c->ce dispatchThreadgroups:MTLSizeMake(x,y,z) threadsPerThreadgroup:c->cpipe->workgroup];
}

//metal tracks which passes read and write what by itself.
static VKAPI_ATTR void VKAPI_CALL MTL_CmdPipelineBarrier(VkCommandBuffer cbuf, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags flags, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i)
{
}

//clears part of the current pass's attachments, by drawing over them.
static VKAPI_ATTR void VKAPI_CALL MTL_CmdClearAttachments(VkCommandBuffer cbuf, uint32_t num, const VkClearAttachment *a, uint32_t numrects, const VkClearRect *rects)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	uint32_t i, r;
	if (!c->re)
		return;
	@autoreleasepool
	{
		for (; num --> 0; a++)
		{
			struct {float colour[4]; float depth; float pad[3];} parms = {{0}};
			bool depth = !!(a->aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT);
			uint64_t key = depth?1:(2+a->colorAttachment);
			id<MTLRenderPipelineState> pipe;
			for (i = 0; i < c->passnumcolour; i++)
				key = key*1021 + c->passcolour[i];
			key = (key*1021 + c->passdepth)*16 + c->passsamples;
			pipe = mtl.utilpipes[@(key)];
			if (!pipe)
			{
				NSError *err = nil;
				MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
				d.vertexFunction = [mtl.utillib newFunctionWithName:@"clear_v"];
				if (!depth)
				{
					MTLFunctionConstantValues *v = [MTLFunctionConstantValues new];
					int which = a->colorAttachment;
					[v setConstantValue:&which type:MTLDataTypeInt atIndex:0];
					d.fragmentFunction = [mtl.utillib newFunctionWithName:@"clear_c" constantValues:v error:&err];
				}
				for (i = 0; i < c->passnumcolour; i++)
				{
					d.colorAttachments[i].pixelFormat = c->passcolour[i];
					d.colorAttachments[i].writeMask = (!depth && i == a->colorAttachment)?MTLColorWriteMaskAll:MTLColorWriteMaskNone;
				}
				d.depthAttachmentPixelFormat = c->passdepth;
				d.rasterSampleCount = c->passsamples;
				pipe = [mtl.dev newRenderPipelineStateWithDescriptor:d error:&err];
				if (!pipe)
				{
					Con_Printf(CON_ERROR"Metal: clear: %s\n", err.localizedDescription.UTF8String);
					return;
				}
				mtl.utilpipes[@(key)] = pipe;
			}
			if (depth)
				parms.depth = a->clearValue.depthStencil.depth;
			else
				memcpy(parms.colour, a->clearValue.color.float32, sizeof(parms.colour));
			[c->re setRenderPipelineState:pipe];
			if (c->passdepth != MTLPixelFormatInvalid)
				[c->re setDepthStencilState:mtl.utildepth[depth]];
			[c->re setCullMode:MTLCullModeNone];
			[c->re setTriangleFillMode:MTLTriangleFillModeFill];
			[c->re setDepthBias:0 slopeScale:0 clamp:0];
			[c->re setVertexBytes:&parms length:sizeof(parms) atIndex:0];
			[c->re setFragmentBytes:&parms length:sizeof(parms) atIndex:0];
			for (r = 0; r < numrects; r++)
			{
				VkViewport vp = {rects[r].rect.offset.x, rects[r].rect.offset.y, rects[r].rect.extent.width, rects[r].rect.extent.height, 0, 1};
				MTL_CmdSetViewport(cbuf, 0, 1, &vp);
				MTL_CmdSetScissor(cbuf, 0, 1, &rects[r].rect);
				[c->re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
			}
			//the viewport is left as the cleared area, which is what the game goes on to draw in. everything else gets set again.
			c->cur_rs = nil;
			c->cur_ds = nil;
			c->cur_cull = c->cur_fill = -1;
			c->cur_bias[0] = c->cur_bias[1] = c->cur_bias[2] = 0;
			c->cur_vb[0] = c->cur_fb[0] = nil;
		}
	}
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//copies

static uint16_t MTL_Half(float f)
{	//only used for clear colours.
	union {float f; uint32_t i;} u = {f};
	int e = (int)((u.i>>23)&0xff) - 127 + 15;
	if (e <= 0)
		return (u.i>>16)&0x8000;
	if (e >= 31)
		return ((u.i>>16)&0x8000)|0x7c00;
	return ((u.i>>16)&0x8000)|(e<<10)|((u.i>>13)&0x3ff);
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdClearColorImage(VkCommandBuffer cbuf, VkImage image, VkImageLayout layout, const VkClearColorValue *v, uint32_t num, const VkImageSubresourceRange *r)
{	//only the fog's volumes are cleared this way.
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	__unsafe_unretained FTEImage *img = H2O(FTEImage, image);
	NSUInteger w = img->tex.width, h = img->tex.height, d = img->tex.depth, i;
	id<MTLBuffer> tmp;
	uint16_t *p;
	if (img->fmt != VK_FORMAT_R16G16B16A16_SFLOAT)
		return;
	tmp = [mtl.dev newBufferWithLength:w*h*8 options:MTLResourceStorageModeShared];
	p = tmp.contents;
	for (i = 0; i < w*h*4; i++)
		p[i] = MTL_Half(v->float32[i&3]);
	for (i = 0; i < d; i++)
		[MTL_Blitter(c) copyFromBuffer:tmp sourceOffset:0 sourceBytesPerRow:w*8 sourceBytesPerImage:w*h*8 sourceSize:MTLSizeMake(w,h,1) toTexture:img->tex destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,i)];
	[c->cb addCompletedHandler:^(id<MTLCommandBuffer> cb){(void)tmp;}];	//keep it until then
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdClearDepthStencilImage(VkCommandBuffer cbuf, VkImage image, VkImageLayout layout, const VkClearDepthStencilValue *v, uint32_t num, const VkImageSubresourceRange *r)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	__unsafe_unretained FTEImage *img = H2O(FTEImage, image);
	uint32_t i, layers = r->layerCount;
	if (layers == VK_REMAINING_ARRAY_LAYERS)
		layers = (uint32_t)img->tex.arrayLength - r->baseArrayLayer;
	MTL_EndEncoders(c, true);
	@autoreleasepool
	{
		for (i = 0; i < layers; i++)
		{
			MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
			d.depthAttachment.texture = img->tex;
			d.depthAttachment.slice = r->baseArrayLayer+i;
			d.depthAttachment.loadAction = MTLLoadActionClear;
			d.depthAttachment.storeAction = MTLStoreActionStore;
			d.depthAttachment.clearDepth = v->depth;
			[[c->cb renderCommandEncoderWithDescriptor:d] endEncoding];
		}
	}
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdCopyBuffer(VkCommandBuffer cbuf, VkBuffer src, VkBuffer dst, uint32_t num, const VkBufferCopy *r)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	__unsafe_unretained FTEBuffer *s = H2O(FTEBuffer, src), *d = H2O(FTEBuffer, dst);
	for (; num --> 0; r++)
		if (r->size)
			[MTL_Blitter(c) copyFromBuffer:s->buf sourceOffset:s->offset+r->srcOffset toBuffer:d->buf destinationOffset:d->offset+r->dstOffset size:(r->size+3)&~(VkDeviceSize)3];
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdCopyImage(VkCommandBuffer cbuf, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t num, const VkImageCopy *r)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	__unsafe_unretained FTEImage *s = H2O(FTEImage, src), *d = H2O(FTEImage, dst);
	uint32_t i;
	MTL_GetDrawable(d);
	for (; num --> 0; r++)
	{
		MTLSize size = MTLSizeMake(r->extent.width, r->extent.height, r->extent.depth);
		//if the window just changed size then the drawable can be a different size from what we expect.
		size.width = min(size.width, min(s->tex.width-r->srcOffset.x, d->tex.width-r->dstOffset.x));
		size.height = min(size.height, min(s->tex.height-r->srcOffset.y, d->tex.height-r->dstOffset.y));
		for (i = 0; i < max(1,r->srcSubresource.layerCount); i++)
			[MTL_Blitter(c) copyFromTexture:s->tex sourceSlice:r->srcSubresource.baseArrayLayer+i sourceLevel:r->srcSubresource.mipLevel sourceOrigin:MTLOriginMake(r->srcOffset.x, r->srcOffset.y, r->srcOffset.z) sourceSize:size
				toTexture:d->tex destinationSlice:r->dstSubresource.baseArrayLayer+i destinationLevel:r->dstSubresource.mipLevel destinationOrigin:MTLOriginMake(r->dstOffset.x, r->dstOffset.y, r->dstOffset.z)];
	}
}
static void MTL_RowSize(const struct mtlformat *f, const VkBufferImageCopy *r, NSUInteger *row, NSUInteger *image)
{
	uint32_t w = r->bufferRowLength?r->bufferRowLength:r->imageExtent.width;
	uint32_t h = r->bufferImageHeight?r->bufferImageHeight:r->imageExtent.height;
	*row = (NSUInteger)((w+f->bw-1)/f->bw) * f->bytes;
	*image = *row * ((h+f->bh-1)/f->bh);
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdCopyBufferToImage(VkCommandBuffer cbuf, VkBuffer src, VkImage dst, VkImageLayout layout, uint32_t num, const VkBufferImageCopy *r)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	__unsafe_unretained FTEBuffer *s = H2O(FTEBuffer, src);
	__unsafe_unretained FTEImage *d = H2O(FTEImage, dst);
	const struct mtlformat *f = MTL_Format(d->fmt);
	NSUInteger row, image;
	uint32_t i;
	for (; num --> 0; r++)
	{
		MTL_RowSize(f, r, &row, &image);
		for (i = 0; i < max(1,r->imageSubresource.layerCount); i++)
			[MTL_Blitter(c) copyFromBuffer:s->buf sourceOffset:s->offset + r->bufferOffset + i*image*max(1,r->imageExtent.depth) sourceBytesPerRow:row sourceBytesPerImage:image
				sourceSize:MTLSizeMake(r->imageExtent.width, r->imageExtent.height, r->imageExtent.depth)
				toTexture:d->tex destinationSlice:r->imageSubresource.baseArrayLayer+i destinationLevel:r->imageSubresource.mipLevel
				destinationOrigin:MTLOriginMake(r->imageOffset.x, r->imageOffset.y, r->imageOffset.z)];
	}
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdCopyImageToBuffer(VkCommandBuffer cbuf, VkImage src, VkImageLayout layout, VkBuffer dst, uint32_t num, const VkBufferImageCopy *r)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	__unsafe_unretained FTEBuffer *d = H2O(FTEBuffer, dst);
	__unsafe_unretained FTEImage *s = H2O(FTEImage, src);
	const struct mtlformat *f = MTL_Format(s->fmt);
	NSUInteger row, image;
	for (; num --> 0; r++)
	{
		MTL_RowSize(f, r, &row, &image);
		[MTL_Blitter(c) copyFromTexture:s->tex sourceSlice:r->imageSubresource.baseArrayLayer sourceLevel:r->imageSubresource.mipLevel
			sourceOrigin:MTLOriginMake(r->imageOffset.x, r->imageOffset.y, r->imageOffset.z) sourceSize:MTLSizeMake(r->imageExtent.width, r->imageExtent.height, r->imageExtent.depth)
			toBuffer:d->buf destinationOffset:d->offset + r->bufferOffset destinationBytesPerRow:row destinationBytesPerImage:image];
	}
}
//a copy that can also stretch and change format. metal has no such thing, so draw it.
static VKAPI_ATTR void VKAPI_CALL MTL_CmdBlitImage(VkCommandBuffer cbuf, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t num, const VkImageBlit *r, VkFilter filter)
{
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	__unsafe_unretained FTEImage *s = H2O(FTEImage, src), *d = H2O(FTEImage, dst);
	@autoreleasepool
	{
		uint64_t key = 0x100000000ull + d->tex.pixelFormat;
		id<MTLRenderPipelineState> pipe = mtl.utilpipes[@(key)];
		if (!pipe)
		{
			NSError *err = nil;
			MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
			p.vertexFunction = [mtl.utillib newFunctionWithName:@"blit_v"];
			p.fragmentFunction = [mtl.utillib newFunctionWithName:@"blit_f"];
			p.colorAttachments[0].pixelFormat = d->tex.pixelFormat;
			pipe = [mtl.dev newRenderPipelineStateWithDescriptor:p error:&err];
			if (!pipe)
			{
				Con_Printf(CON_ERROR"Metal: blit: %s\n", err.localizedDescription.UTF8String);
				return;
			}
			mtl.utilpipes[@(key)] = pipe;
		}
		MTL_EndEncoders(c, true);
		for (; num --> 0; r++)
		{
			NSUInteger slevel = r->srcSubresource.mipLevel, dlevel = r->dstSubresource.mipLevel;
			float sw = max(1, s->tex.width>>slevel), sh = max(1, s->tex.height>>slevel);
			int dx = min(r->dstOffsets[0].x, r->dstOffsets[1].x), dy = min(r->dstOffsets[0].y, r->dstOffsets[1].y);
			int dw = abs(r->dstOffsets[1].x-r->dstOffsets[0].x), dh = abs(r->dstOffsets[1].y-r->dstOffsets[0].y);
			float parms[4] = {r->srcOffsets[0].x/sw, r->srcOffsets[0].y/sh, (r->srcOffsets[1].x-r->srcOffsets[0].x)/sw, (r->srcOffsets[1].y-r->srcOffsets[0].y)/sh};
			MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor renderPassDescriptor];
			id<MTLRenderCommandEncoder> e;
			id<MTLTexture> st = s->tex;
			if (slevel || r->srcSubresource.baseArrayLayer || st.textureType != MTLTextureType2D)
			{
				st = [st newTextureViewWithPixelFormat:st.pixelFormat textureType:MTLTextureType2D levels:NSMakeRange(slevel,1) slices:NSMakeRange(r->srcSubresource.baseArrayLayer,1)];
				[c->cb addCompletedHandler:^(id<MTLCommandBuffer> cb){(void)st;}];
			}
			pd.colorAttachments[0].texture = d->tex;
			pd.colorAttachments[0].level = dlevel;
			pd.colorAttachments[0].slice = r->dstSubresource.baseArrayLayer;
			pd.colorAttachments[0].loadAction = (dx || dy || dw != max(1, d->tex.width>>dlevel) || dh != max(1, d->tex.height>>dlevel))?MTLLoadActionLoad:MTLLoadActionDontCare;
			pd.colorAttachments[0].storeAction = MTLStoreActionStore;
			e = [c->cb renderCommandEncoderWithDescriptor:pd];
			[e setRenderPipelineState:pipe];
			[e setViewport:(MTLViewport){dx, dy, dw, dh, 0, 1}];
			[e setVertexBytes:parms length:sizeof(parms) atIndex:0];
			[e setFragmentTexture:st atIndex:0];
			[e setFragmentSamplerState:mtl.utilsamp[filter == VK_FILTER_LINEAR] atIndex:0];
			[e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
			[e endEncoding];
		}
	}
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//gpu timings

//the renderer asks for the start and end of each of its command buffers. passes overlap on this kind of gpu, so that'd count things twice.
//instead we add up how long each pass inside it spent on pixels (or compute, or copies), and make the start time fit that.
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateQueryPool(VkDevice dev, const VkQueryPoolCreateInfo *info, const VkAllocationCallbacks *cb, VkQueryPool *out)
{
	FTEQueryPool *p = [FTEQueryPool new];
	uint32_t i;
	p->count = info->queryCount/2;	//one for each start+end pair
	p->timed = [NSMutableArray arrayWithCapacity:p->count];
	for (i = 0; i < p->count; i++)
		[p->timed addObject:[NSNull null]];
	*out = NEWHANDLE(VkQueryPool, p);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyQueryPool(VkDevice dev, VkQueryPool p, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(p);
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdResetQueryPool(VkCommandBuffer cbuf, VkQueryPool pool, uint32_t first, uint32_t num)
{
	__unsafe_unretained FTEQueryPool *p = H2O(FTEQueryPool, pool);
	if (first/2 < p->count)
		p->timed[first/2] = [NSNull null];
}
static VKAPI_ATTR void VKAPI_CALL MTL_CmdWriteTimestamp(VkCommandBuffer cbuf, VkPipelineStageFlagBits stage, VkQueryPool pool, uint32_t query)
{
	__unsafe_unretained FTEQueryPool *p = H2O(FTEQueryPool, pool);
	__unsafe_unretained FTECmd *c = H2O(FTECmd, cbuf);
	if (query/2 >= p->count || (query&1))
		return;	//(the end is the end of whatever's in it by then)
	c->timed = [FTETimed new];
	c->timed->cb = c->cb;
	p->timed[query/2] = c->timed;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_GetQueryPoolResults(VkDevice dev, VkQueryPool pool, uint32_t first, uint32_t num, size_t size, void *data, VkDeviceSize stride, VkQueryResultFlags flags)
{	//(always pairs, 64bit with availability)
	__unsafe_unretained FTEQueryPool *p = H2O(FTEQueryPool, pool);
	uint64_t *start = data, *end;
	uint32_t i;
	if (!mtl.samples)
		return VK_NOT_READY;
	if (@available(macOS 11.0, *))
	{
		@autoreleasepool
		{
			for (first /= 2, num /= 2; num --> 0 && first < p->count; first++, start = (uint64_t*)((char*)start + stride*2))
			{
				id o = p->timed[first];
				uint64_t total = 0, last = 0;
				end = (uint64_t*)((char*)start + stride);
				start[0] = start[1] = end[0] = end[1] = 0;
				if (o == [NSNull null])
					continue;
				{
					FTETimed *t = o;
					if (t->cb.status != MTLCommandBufferStatusCompleted)
						continue;
					for (i = 0; i < t->num; i++)
					{
						//(one pair at a time, as asking for any that were never written gets nothing at all)
						NSData *d = [mtl.samples resolveCounterRange:NSMakeRange(t->first[i], 2)];
						const MTLCounterResultTimestamp *ts = d.bytes;
						uint64_t a, b;
						if (!ts)
							continue;
						a = ts[0].timestamp;
						b = ts[1].timestamp;
						if (a == MTLCounterErrorValue || b == MTLCounterErrorValue || b < a)
							continue;	//(passes that drew nothing don't have any)
						total += b-a;
						last = max(last, b);
					}
					if (!last)
						last = (uint64_t)(t->cb.GPUEndTime*1000000000.0);
					end[0] = last;
					start[0] = last - total;
					start[1] = end[1] = 1;
					p->timed[first] = [NSNull null];
				}
			}
		}
	}
	return VK_SUCCESS;
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//submission

static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateSemaphore(VkDevice dev, const VkSemaphoreCreateInfo *info, const VkAllocationCallbacks *cb, VkSemaphore *out)
{
	FTESemaphore *s = [FTESemaphore new];
	const VkSemaphoreTypeCreateInfo *t;
	for (t = info->pNext; t; t = t->pNext)
		if (t->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO && t->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE)
		{
			s->timeline = true;
			s->value = t->initialValue;
		}
	*out = NEWHANDLE(VkSemaphore, s);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroySemaphore(VkDevice dev, VkSemaphore s, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(s);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateFence(VkDevice dev, const VkFenceCreateInfo *info, const VkAllocationCallbacks *cb, VkFence *out)
{
	FTEFence *f = [FTEFence new];
	f->signalled = !!(info->flags & VK_FENCE_CREATE_SIGNALED_BIT);
	*out = NEWHANDLE(VkFence, f);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroyFence(VkDevice dev, VkFence f, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(f);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_ResetFences(VkDevice dev, uint32_t num, const VkFence *f)
{
	pthread_mutex_lock(&mtl.lock);
	for (; num --> 0; f++)
		H2O(FTEFence, *f)->signalled = false;
	pthread_mutex_unlock(&mtl.lock);
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_GetFenceStatus(VkDevice dev, VkFence f)
{
	bool s;
	pthread_mutex_lock(&mtl.lock);
	s = H2O(FTEFence, f)->signalled;
	pthread_mutex_unlock(&mtl.lock);
	return s?VK_SUCCESS:mtl.lost?VK_ERROR_DEVICE_LOST:VK_NOT_READY;
}
//call with the lock held. returns false once the time's up.
static bool MTL_WaitUntil(const struct timespec *until)
{
	if (!until)
		return !pthread_cond_wait(&mtl.cond, &mtl.lock);
	return pthread_cond_timedwait(&mtl.cond, &mtl.lock, until) != ETIMEDOUT;
}
static const struct timespec *MTL_Deadline(struct timespec *ts, uint64_t timeout)
{
	if (timeout >= 1000000000ull*3600*24)
		return NULL;	//forever
	clock_gettime(CLOCK_REALTIME, ts);
	ts->tv_sec += timeout/1000000000ull;
	ts->tv_nsec += timeout%1000000000ull;
	if (ts->tv_nsec >= 1000000000)
	{
		ts->tv_nsec -= 1000000000;
		ts->tv_sec++;
	}
	return ts;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_WaitForFences(VkDevice dev, uint32_t num, const VkFence *f, VkBool32 all, uint64_t timeout)
{
	struct timespec ts;
	const struct timespec *until = MTL_Deadline(&ts, timeout);
	__unsafe_unretained FTEFence *fence = H2O(FTEFence, *f);	//only ever one at a time
	bool ok = true;
	MTL_FlushPending();
	pthread_mutex_lock(&mtl.lock);
	while (!fence->signalled && ok)
		ok = MTL_WaitUntil(until);
	ok = fence->signalled;
	pthread_mutex_unlock(&mtl.lock);
	return ok?VK_SUCCESS:VK_TIMEOUT;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_WaitSemaphores(VkDevice dev, const VkSemaphoreWaitInfo *info, uint64_t timeout)
{
	struct timespec ts;
	const struct timespec *until = MTL_Deadline(&ts, timeout);
	__unsafe_unretained FTESemaphore *s = H2O(FTESemaphore, info->pSemaphores[0]);
	bool ok = true;
	pthread_mutex_lock(&mtl.lock);
	while (s->value < info->pValues[0] && ok)
		ok = MTL_WaitUntil(until);
	ok = s->value >= info->pValues[0];
	pthread_mutex_unlock(&mtl.lock);
	return ok?VK_SUCCESS:VK_TIMEOUT;
}

static void MTL_Error(id<MTLCommandBuffer> cb)
{
	if (cb.status != MTLCommandBufferStatusError)
		return;
	if (!mtl.reportederror)
	{
		mtl.reportederror = true;
		fprintf(stderr, "Metal: the gpu reported an error: %s\n", cb.error.localizedDescription.UTF8String);
		NSLog(@"FTE: metal command buffer error: %@", cb.error);
	}
	mtl.lost = true;
}
//hands a batch to the gpu. call with the lock held.
static void MTL_Commit(FTEBatch *b)
{
	if (b->committed)
		return;	//can't happen, but metal aborts if it did.
	b->committed = true;
	mtl.inflight++;
	if (mtl.joinable == b)
		mtl.joinable = nil;
	if (mtl.pending == b)
		mtl.pending = nil;
	[b->cb addCompletedHandler:^(id<MTLCommandBuffer> cb)
	{	//called on one of metal's threads.
		MTL_Error(cb);
		pthread_mutex_lock(&mtl.lock);
		mtl.inflight--;
		for (FTEFence *f in b->fences)
			f->signalled = true;
		if (b->sem && b->sem->value < b->semvalue)
			b->sem->value = b->semvalue;
		b->cb = nil;
		pthread_cond_broadcast(&mtl.cond);
		pthread_mutex_unlock(&mtl.lock);
	}];
	[b->cb commit];
}
//something's going to wait for the gpu, so stop holding back.
static void MTL_FlushPending(void)
{
	if (!pthread_equal(pthread_self(), mtl.mainthread))
		return;
	@autoreleasepool
	{
		pthread_mutex_lock(&mtl.lock);
		mtl.joinable = nil;	//the submission thread might not have caught up yet. this lets it send the last one when it does.
		if (mtl.pending && !mtl.pending->open && !mtl.pending->ended)
			MTL_Commit(mtl.pending);
		pthread_mutex_unlock(&mtl.lock);
	}
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_QueueSubmit(VkQueue q, uint32_t num, const VkSubmitInfo *info, VkFence vfence)
{
	FTEFence *fence = vfence?H2O(FTEFence, vfence):nil;
	uint32_t i, j;
	@autoreleasepool
	{
		pthread_mutex_lock(&mtl.lock);
		for (i = 0; i < num; i++)
		{
			FTESemaphore *sem = nil;
			uint64_t semvalue = 0;
			const VkTimelineSemaphoreSubmitInfo *t;
			for (t = info[i].pNext; t; t = t->pNext)
				if (t->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO && t->signalSemaphoreValueCount)
				{
					sem = H2O(FTESemaphore, info[i].pSignalSemaphores[0]);
					semvalue = t->pSignalSemaphoreValues[0];
				}
			//(ordinary semaphores need nothing: work on a queue runs in the order it's committed, and a drawable can be drawn to as soon as we have it)
			for (j = 0; j < info[i].commandBufferCount; j++)
			{
				__unsafe_unretained FTECmd *c = H2O(FTECmd, info[i].pCommandBuffers[j]);
				FTEBatch *b = c->batch;
				bool last = (j == info[i].commandBufferCount-1);
				c->batch = nil;
				c->cb = nil;
				b->ended--;
				if (last && sem)
				{
					b->sem = sem;
					b->semvalue = semvalue;
				}
				if (last && i == num-1 && fence)
				{
					[b->fences addObject:fence];
					fence = nil;
				}
				if (b->solo)
				{
					MTL_Commit(b);
					continue;
				}
				if (mtl.pending && mtl.pending != b && !mtl.pending->open && !mtl.pending->ended)
					MTL_Commit(mtl.pending);	//everything in it was submitted before this
				if (!b->open && !b->ended && mtl.joinable != b)
					MTL_Commit(b);	//nothing else can be added.
				else
					mtl.pending = b;
			}
		}
		if (fence)
		{	//nothing left to wait for but whatever's already been submitted.
			FTEBatch *b = [FTEBatch new];
			if (mtl.pending && !mtl.pending->open && !mtl.pending->ended)
				MTL_Commit(mtl.pending);
			b->fences = [NSMutableArray arrayWithObject:fence];
			b->cb = [H2O(FTEQueue, q)->q commandBufferWithUnretainedReferences];
			MTL_Commit(b);
		}
		pthread_mutex_unlock(&mtl.lock);
	}
	return mtl.lost?VK_ERROR_DEVICE_LOST:VK_SUCCESS;
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//the window

VkSurfaceKHR MTL_CreateSurface(void *metallayer)
{
	FTESurface *s = [FTESurface new];
	s->layer = (__bridge CAMetalLayer*)metallayer;
	return NEWHANDLE(VkSurfaceKHR, s);
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroySurfaceKHR(VkInstance inst, VkSurfaceKHR s, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(s);
}
static CGSize MTL_NaturalSize(__unsafe_unretained FTESurface *s)
{
	CGSize r = s->layer.bounds.size;
	r.width = floor(r.width*s->layer.contentsScale);
	r.height = floor(r.height*s->layer.contentsScale);
	return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_GetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice gpu, uint32_t family, VkSurfaceKHR s, VkBool32 *out)
{
	*out = VK_TRUE;
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_GetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice gpu, VkSurfaceKHR s, uint32_t *count, VkSurfaceFormatKHR *out)
{
	static const VkSurfaceFormatKHR formats[] =
	{
		{VK_FORMAT_B8G8R8A8_UNORM,			VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
		{VK_FORMAT_B8G8R8A8_SRGB,			VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
		{VK_FORMAT_A2B10G10R10_UNORM_PACK32,VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
		{VK_FORMAT_R16G16B16A16_SFLOAT,		VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT},
		{VK_FORMAT_A2R10G10B10_UNORM_PACK32,VK_COLOR_SPACE_HDR10_ST2084_EXT},	//(metal calls it bgr10a2)
	};
	if (out)
	{
		*count = min(*count, countof(formats));
		memcpy(out, formats, sizeof(*out) * *count);
	}
	else
		*count = countof(formats);
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_GetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice gpu, VkSurfaceKHR s, uint32_t *count, VkPresentModeKHR *out)
{
	static const VkPresentModeKHR modes[] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR};
	if (out)
	{
		*count = min(*count, countof(modes));
		memcpy(out, modes, sizeof(*out) * *count);
	}
	else
		*count = countof(modes);
	return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_GetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice gpu, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR *c)
{
	CGSize size = MTL_NaturalSize(H2O(FTESurface, s));
	memset(c, 0, sizeof(*c));
	c->minImageCount = 2;
	c->maxImageCount = 3;
	c->currentExtent.width = max(1, (uint32_t)size.width);
	c->currentExtent.height = max(1, (uint32_t)size.height);
	c->minImageExtent.width = c->minImageExtent.height = 1;
	c->maxImageExtent.width = c->maxImageExtent.height = 16384;
	c->maxImageArrayLayers = 1;
	c->supportedTransforms = c->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	c->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	return VK_SUCCESS;
}
//the few bits of appkit that we need, without its headers (or linking to it).
@interface NSObject (FTEHDRScreen)
- (id)window;
- (id)screen;
- (id)mainScreen;
- (CGFloat)maximumExtendedDynamicRangeColorComponentValue;
- (CGFloat)maximumPotentialExtendedDynamicRangeColorComponentValue;
@end
//macos can show some hdr on nearly any recent screen, by brightening the backlight and darkening everything that's not hdr to match.
//how much depends on the screen's brightness, and it takes a moment to get there, so this keeps changing while we're running.
qboolean MTL_QueryHDRScreen(struct vkhdrscreen_s *out)
{
	@autoreleasepool
	{
		FTESurface *s = vk.surface?H2O(FTESurface, vk.surface):nil;
		id view = s?(id)s->layer.delegate:nil;	//(an NSView, when it's a view's own layer)
		id screen = nil;
		if ([view respondsToSelector:@selector(window)])
			screen = [[view window] screen];
		if (!screen)
			screen = [(id)NSClassFromString(@"NSScreen") mainScreen];	//sdl has loaded appkit for us
		if ([screen respondsToSelector:@selector(maximumPotentialExtendedDynamicRangeColorComponentValue)])	//10.15
		{
			out->known = true;
			out->hdr = [screen maximumPotentialExtendedDynamicRangeColorComponentValue] > 1;
			out->white = 100;	//hdr10's 100 nits is 1.0 to macos, which is its normal white.
			out->peak = 100 * max(1, [screen maximumExtendedDynamicRangeColorComponentValue]);
			return true;
		}
	}
	return false;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_CreateSwapchainKHR(VkDevice dev, const VkSwapchainCreateInfoKHR *info, const VkAllocationCallbacks *cb, VkSwapchainKHR *out)
{
	FTESwapchain *sc = [FTESwapchain new];
	CAMetalLayer *l;
	CGColorSpaceRef cs;
	uint32_t i, n = bound(2, info->minImageCount, 3);
	sc->surface = H2O(FTESurface, info->surface);
	l = sc->surface->layer;
	@autoreleasepool
	{
		sc->natural = MTL_NaturalSize(sc->surface);
		l.device = mtl.dev;
		l.pixelFormat = MTL_Format(info->imageFormat)->mtl;
		l.framebufferOnly = NO;	//vk_presentskip copies to it, and screenshots read it back.
		l.drawableSize = CGSizeMake(info->imageExtent.width, info->imageExtent.height);
		l.maximumDrawableCount = n;
		l.displaySyncEnabled = (info->presentMode != VK_PRESENT_MODE_IMMEDIATE_KHR);
		l.opaque = YES;
		l.allowsNextDrawableTimeout = YES;	//a second, rather than hanging if the window's hidden.
		l.wantsExtendedDynamicRangeContent = (info->imageColorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
		if (info->imageColorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)
			cs = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
		else if (info->imageColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT)
		{	//hdr10. vk.hdr does the tone mapping, so there's no EDRMetadata (which would have macos do it too).
			if (@available(macOS 11.0, *))
				cs = CGColorSpaceCreateWithName(kCGColorSpaceITUR_2100_PQ);
			else
				cs = CGColorSpaceCreateWithName(CFSTR("kCGColorSpaceITUR_2020_PQ_EOTF"));
		}
		else
			cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
		l.colorspace = cs;
		CGColorSpaceRelease(cs);
	}
	sc->sync = (info->presentMode != VK_PRESENT_MODE_IMMEDIATE_KHR);
	sc->images = [NSMutableArray new];
	for (i = 0; i < n; i++)
	{
		FTEImage *img = [FTEImage new];
		img->swapchain = true;
		img->fmt = info->imageFormat;
		img->layer = l;
		[sc->images addObject:img];
	}
	*out = NEWHANDLE(VkSwapchainKHR, sc);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL MTL_DestroySwapchainKHR(VkDevice dev, VkSwapchainKHR s, const VkAllocationCallbacks *cb)
{
	FREEHANDLE(s);
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_GetSwapchainImagesKHR(VkDevice dev, VkSwapchainKHR s, uint32_t *count, VkImage *out)
{
	__unsafe_unretained FTESwapchain *sc = H2O(FTESwapchain, s);
	uint32_t i;
	if (out)
		for (i = 0; i < *count && i < sc->images.count; i++)
			out[i] = (VkImage)(__bridge void*)sc->images[i];
	*count = (uint32_t)sc->images.count;
	return VK_SUCCESS;
}
//the real screen images are only asked for when something's about to be drawn to them. there's only three, and holding on to them early halves the framerate with vsync.
static void MTL_GetDrawable(__unsafe_unretained FTEImage *img)
{
	if (img->drawable || !img->swapchain)
		return;
	@autoreleasepool
	{
		img->drawable = [img->layer nextDrawable];	//waits for the screen if they're all in use
		if (img->drawable)
			img->tex = img->drawable.texture;
		else
		{	//waited a whole second without getting one (the window's probably hidden). draw to nowhere.
			MTLTextureDescriptor *d = [MTLTextureDescriptor new];
			d.pixelFormat = img->layer.pixelFormat;
			d.width = img->layer.drawableSize.width;
			d.height = img->layer.drawableSize.height;
			d.usage = MTLTextureUsageShaderRead|MTLTextureUsageRenderTarget;
			d.storageMode = MTLStorageModePrivate;
			img->tex = [mtl.dev newTextureWithDescriptor:d];
		}
	}
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_AcquireNextImageKHR(VkDevice dev, VkSwapchainKHR s, uint64_t timeout, VkSemaphore sem, VkFence fence, uint32_t *idx)
{
	__unsafe_unretained FTESwapchain *sc = H2O(FTESwapchain, s);
	VkResult r = VK_SUCCESS;
	uint32_t i;
	@autoreleasepool
	{
		CGSize now;
		pthread_mutex_lock(&mtl.lock);
		for (i = 0; i < sc->images.count; i++)
			if (!sc->images[(sc->next+i)%sc->images.count]->acquired)
				break;
		if (i < sc->images.count)
		{
			i = (sc->next+i)%sc->images.count;
			sc->images[i]->acquired = true;
			sc->next = (i+1)%sc->images.count;
			if (fence)
				H2O(FTEFence, fence)->signalled = true;	//it's usable straight away. (nobody can be waiting for it yet)
		}
		else
			i = ~0u;
		pthread_mutex_unlock(&mtl.lock);
		if (i == ~0u)
			return timeout?VK_TIMEOUT:VK_NOT_READY;
		*idx = i;
		if (sc->sync && timeout && timeout != UINT64_MAX)
			MTL_GetDrawable(sc->images[i]);	//the presenter thread wants to know when the screen's ready for another, so that it can pick the newest frame then.
		now = MTL_NaturalSize(sc->surface);
		if (now.width != sc->natural.width || now.height != sc->natural.height)
			r = VK_SUBOPTIMAL_KHR;	//the window changed size
	}
	return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL MTL_QueuePresentKHR(VkQueue q, const VkPresentInfoKHR *info)
{
	__unsafe_unretained FTESwapchain *sc = H2O(FTESwapchain, info->pSwapchains[0]);
	FTEImage *img = sc->images[info->pImageIndices[0]];
	CGSize now;
	@autoreleasepool
	{
		pthread_mutex_lock(&mtl.lock);
		if (img->drawable)
		{
			id<MTLCommandBuffer> cb = [H2O(FTEQueue, q)->q commandBuffer];
			[cb presentDrawable:img->drawable];
			mtl.inflight++;
			[cb addCompletedHandler:^(id<MTLCommandBuffer> done)
			{
				MTL_Error(done);
				pthread_mutex_lock(&mtl.lock);
				mtl.inflight--;
				pthread_cond_broadcast(&mtl.cond);
				pthread_mutex_unlock(&mtl.lock);
			}];
			[cb commit];
		}
		img->drawable = nil;	//(tex stays, as the last command buffer may still be drawing to it)
		img->acquired = false;
		pthread_mutex_unlock(&mtl.lock);
		now = MTL_NaturalSize(sc->surface);
	}
	if (now.width != sc->natural.width || now.height != sc->natural.height)
		return VK_SUBOPTIMAL_KHR;
	return VK_SUCCESS;
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//looking them up

PFN_vkVoidFunction VKAPI_CALL MTL_GetInstanceProcAddr(VkInstance inst, const char *name);
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL MTL_GetDeviceProcAddr(VkDevice dev, const char *name)
{
	return MTL_GetInstanceProcAddr(VK_NULL_HANDLE, name);
}
PFN_vkVoidFunction VKAPI_CALL MTL_GetInstanceProcAddr(VkInstance inst, const char *name)
{
	//going through a PFN_vk* has the compiler check that each really is the right type of function.
#define F(n) if (!strcmp(name, "vk"#n)) {PFN_vk##n f = MTL_##n; return (PFN_vkVoidFunction)f;}
		F(GetInstanceProcAddr)
		F(EnumerateInstanceLayerProperties) F(EnumerateInstanceExtensionProperties) F(EnumerateInstanceVersion) F(CreateInstance) F(DestroyInstance)
		F(EnumeratePhysicalDevices) F(EnumerateDeviceExtensionProperties) F(GetPhysicalDeviceProperties) F(GetPhysicalDeviceProperties2) F(GetPhysicalDeviceFeatures)
		F(GetPhysicalDeviceQueueFamilyProperties) F(GetPhysicalDeviceMemoryProperties) F(GetPhysicalDeviceFormatProperties)
		F(GetPhysicalDeviceSurfaceSupportKHR) F(GetPhysicalDeviceSurfaceFormatsKHR) F(GetPhysicalDeviceSurfacePresentModesKHR) F(GetPhysicalDeviceSurfaceCapabilitiesKHR) F(DestroySurfaceKHR)
		F(CreateDevice) F(DestroyDevice) F(DeviceWaitIdle) F(QueueWaitIdle) F(GetDeviceQueue) F(GetDeviceProcAddr)
		F(AllocateMemory) F(FreeMemory) F(MapMemory) F(UnmapMemory) F(FlushMappedMemoryRanges)
		F(CreateBuffer) F(DestroyBuffer) F(GetBufferMemoryRequirements) F(BindBufferMemory)
		F(CreateImage) F(DestroyImage) F(GetImageMemoryRequirements) F(BindImageMemory) F(CreateImageView) F(DestroyImageView) F(CreateSampler) F(DestroySampler)
		F(CreateShaderModule) F(DestroyShaderModule) F(CreateGraphicsPipelines) F(CreateComputePipelines) F(DestroyPipeline)
		F(CreatePipelineCache) F(GetPipelineCacheData) F(DestroyPipelineCache) F(CreatePipelineLayout) F(DestroyPipelineLayout)
		F(CreateRenderPass) F(DestroyRenderPass) F(CreateFramebuffer) F(DestroyFramebuffer)
		F(CreateDescriptorSetLayout) F(DestroyDescriptorSetLayout) F(CreateDescriptorPool) F(DestroyDescriptorPool) F(ResetDescriptorPool) F(AllocateDescriptorSets) F(UpdateDescriptorSets)
		F(CreateCommandPool) F(DestroyCommandPool) F(ResetCommandPool) F(AllocateCommandBuffers) F(FreeCommandBuffers) F(ResetCommandBuffer) F(BeginCommandBuffer) F(EndCommandBuffer)
		F(CmdBeginRenderPass) F(CmdEndRenderPass) F(CmdBindPipeline) F(CmdSetViewport) F(CmdSetScissor) F(CmdBindIndexBuffer) F(CmdBindVertexBuffers)
		F(CmdPushDescriptorSetKHR) F(CmdBindDescriptorSets) F(CmdPushConstants) F(CmdDrawIndexed) F(CmdDraw) F(CmdDispatch) F(CmdPipelineBarrier) F(CmdClearAttachments)
		F(CmdClearColorImage) F(CmdClearDepthStencilImage) F(CmdCopyBuffer) F(CmdCopyImage) F(CmdCopyBufferToImage) F(CmdCopyImageToBuffer) F(CmdBlitImage)
		F(CreateQueryPool) F(DestroyQueryPool) F(CmdResetQueryPool) F(CmdWriteTimestamp) F(GetQueryPoolResults)
		F(CreateSemaphore) F(DestroySemaphore) F(CreateFence) F(DestroyFence) F(ResetFences) F(GetFenceStatus) F(WaitForFences) F(WaitSemaphores) F(QueueSubmit)
		F(CreateSwapchainKHR) F(DestroySwapchainKHR) F(GetSwapchainImagesKHR) F(AcquireNextImageKHR) F(QueuePresentKHR)
#undef F
	return NULL;
}
#endif
