//#include "glquake.h"

#if defined(_WIN32)
	#define WIN32_LEAN_AND_MEAN
	#define VK_USE_PLATFORM_WIN32_KHR
	#define VKInstWin32Funcs VKFunc(CreateWin32SurfaceKHR)
#elif defined(ANDROID)
	#define VK_USE_PLATFORM_ANDROID_KHR
	#define VKInstXLibFuncs VKFunc(CreateAndroidSurfaceKHR)
#elif defined(__linux__)
	#ifndef NO_X11
		#define VK_USE_PLATFORM_XLIB_KHR
		#define VKInstXLibFuncs VKFunc(CreateXlibSurfaceKHR)

		#define VK_USE_PLATFORM_XCB_KHR
		#define VKInstXCBFuncs VKFunc(CreateXcbSurfaceKHR)
	#endif
	#ifdef WAYLANDQUAKE
		#define VK_USE_PLATFORM_WAYLAND_KHR
		#define VKInstWaylandFuncs VKFunc(CreateWaylandSurfaceKHR)
	#endif
#elif defined(__FreeBSD__) || defined(__OpenBSD__)
	#define VK_USE_PLATFORM_XLIB_KHR
	#define VKInstXLibFuncs VKFunc(CreateXlibSurfaceKHR)

	#define VK_USE_PLATFORM_XCB_KHR
	#define VKInstXCBFuncs VKFunc(CreateXcbSurfaceKHR)
#endif

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#if defined(_MSC_VER) && !defined(UINT64_MAX)
#define UINT64_MAX _UI64_MAX
#ifndef _UI64_MAX
#define _UI64_MAX 0xffffffffffffffffui64
#endif
#endif

#ifndef VKInstWin32Funcs
#define VKInstWin32Funcs
#endif
#ifndef VKInstXLibFuncs
#define VKInstXLibFuncs
#endif
#ifndef VKInstXCBFuncs
#define VKInstXCBFuncs
#endif
#ifndef VKInstWaylandFuncs
#define VKInstWaylandFuncs
#endif
#define VKInstArchFuncs VKInstWin32Funcs VKInstXLibFuncs VKInstXCBFuncs VKInstWaylandFuncs

#ifdef VK_EXT_debug_utils
#define VKDebugFuncs	\
	VKFunc(SetDebugUtilsObjectNameEXT)
#else
#define VKDebugFuncs
#endif

//funcs needed for creating an instance
#define VKInstFuncs \
	VKFunc(EnumerateInstanceLayerProperties)		\
	VKFunc(EnumerateInstanceExtensionProperties)	\
	VKFunc(EnumerateInstanceVersion)				\
	VKFunc(CreateInstance)

//funcs specific to an instance
#define VKInst2Funcs \
	VKFunc(EnumeratePhysicalDevices)				\
	VKFunc(EnumerateDeviceExtensionProperties)		\
	VKFunc(GetPhysicalDeviceProperties)				\
	VKFunc(GetPhysicalDeviceQueueFamilyProperties)	\
	VKFunc(GetPhysicalDeviceSurfaceSupportKHR)		\
	VKFunc(GetPhysicalDeviceSurfaceFormatsKHR)		\
	VKFunc(GetPhysicalDeviceSurfacePresentModesKHR)	\
	VKFunc(GetPhysicalDeviceSurfaceCapabilitiesKHR)	\
	VKFunc(GetPhysicalDeviceMemoryProperties)		\
	VKFunc(GetPhysicalDeviceFormatProperties)		\
	VKFunc(GetPhysicalDeviceFeatures)				\
	VKFunc(DestroySurfaceKHR)						\
	VKFunc(CreateDevice)							\
	VKFunc(DestroyInstance)							\
	VKDebugFuncs									\
	VKInstArchFuncs

//funcs specific to a device
#define VKDevFuncs \
	VKFunc(AcquireNextImageKHR)			\
	VKFunc(QueuePresentKHR)				\
	VKFunc(CreateSwapchainKHR)			\
	VKFunc(GetSwapchainImagesKHR)		\
	VKFunc(SetHdrMetadataEXT)			\
	VKFunc(DestroySwapchainKHR)			\
	VKFunc(CmdBeginRenderPass)			\
	VKFunc(CmdEndRenderPass)			\
	VKFunc(CmdBindPipeline)				\
	VKFunc(CmdDrawIndexedIndirect)		\
	VKFunc(CmdDraw)						\
	VKFunc(CmdDispatch)						\
	VKFunc(CreateQueryPool)				\
	VKFunc(DestroyQueryPool)			\
	VKFunc(CmdResetQueryPool)			\
	VKFunc(CmdWriteTimestamp)			\
	VKFunc(GetQueryPoolResults)			\
	VKFunc(CmdDrawIndexed)				\
	VKFunc(CmdSetViewport)				\
	VKFunc(CmdSetScissor)				\
	VKFunc(CmdBindDescriptorSets)		\
	VKFunc(CmdBindIndexBuffer)			\
	VKFunc(CmdBindVertexBuffers)		\
	VKFunc(CmdPushConstants)			\
	VKFunc(CmdPushDescriptorSetKHR)		\
	VKFunc(CmdClearAttachments)			\
	VKFunc(CmdClearColorImage)			\
	VKFunc(CmdClearDepthStencilImage)	\
	VKFunc(CmdCopyImage)				\
	VKFunc(CmdCopyBuffer)				\
	VKFunc(CmdCopyImageToBuffer)		\
	VKFunc(CmdCopyBufferToImage)		\
	VKFunc(CmdBlitImage)				\
	VKFunc(CmdPipelineBarrier)			\
	VKFunc(CmdSetEvent)					\
	VKFunc(CmdResetEvent)				\
	VKFunc(CmdWaitEvents)				\
	VKFunc(CreateDescriptorSetLayout)	\
	VKFunc(DestroyDescriptorSetLayout)	\
	VKFunc(CreatePipelineLayout)		\
	VKFunc(DestroyPipelineLayout)		\
	VKFunc(CreateShaderModule)			\
	VKFunc(DestroyShaderModule)			\
	VKFunc(CreateGraphicsPipelines)		\
	VKFunc(CreateComputePipelines)		\
	VKFunc(DestroyPipeline)				\
	VKFunc(CreatePipelineCache)			\
	VKFunc(GetPipelineCacheData)		\
	VKFunc(DestroyPipelineCache)		\
	VKFunc(QueueSubmit)					\
	VKFunc(QueueWaitIdle)				\
	VKFunc(DeviceWaitIdle)				\
	VKFunc(BeginCommandBuffer)			\
	VKFunc(ResetCommandBuffer)			\
	VKFunc(EndCommandBuffer)			\
	VKFunc(DestroyDevice)				\
	VKFunc(GetDeviceQueue)				\
	VKFunc(GetBufferMemoryRequirements)	\
	VKFunc(GetImageMemoryRequirements)	\
	VKFunc(GetImageMemoryRequirements2KHR)	\
	VKFunc(GetImageSubresourceLayout)	\
	VKFunc(CreateFramebuffer)			\
	VKFunc(DestroyFramebuffer)			\
	VKFunc(CreateCommandPool)			\
	VKFunc(ResetCommandPool)			\
	VKFunc(DestroyCommandPool)			\
	VKFunc(CreateDescriptorPool)		\
	VKFunc(ResetDescriptorPool)			\
	VKFunc(DestroyDescriptorPool)		\
	VKFunc(AllocateDescriptorSets)		\
	VKFunc(CreateSampler)				\
	VKFunc(DestroySampler)				\
	VKFunc(CreateImage)					\
	VKFunc(DestroyImage)				\
	VKFunc(CreateBuffer)				\
	VKFunc(DestroyBuffer)				\
	VKFunc(AllocateMemory)				\
	VKFunc(FreeMemory)					\
	VKFunc(BindBufferMemory)			\
	VKFunc(BindImageMemory)				\
	VKFunc(MapMemory)					\
	VKFunc(FlushMappedMemoryRanges)		\
	VKFunc(UnmapMemory)					\
	VKFunc(UpdateDescriptorSets)		\
	VKFunc(AllocateCommandBuffers)		\
	VKFunc(FreeCommandBuffers)			\
	VKFunc(CreateRenderPass)			\
	VKFunc(DestroyRenderPass)			\
	VKFunc(CreateSemaphore)				\
	VKFunc(DestroySemaphore)			\
	VKFunc(CreateFence)					\
	VKFunc(GetFenceStatus)				\
	VKFunc(WaitForFences)				\
	VKFunc(ResetFences)					\
	VKFunc(DestroyFence)				\
	VKFunc(CreateImageView)				\
	VKFunc(DestroyImageView)

//funcs for ray query's acceleration structures
#ifdef VK_KHR_acceleration_structure
#define VKAccelStructFuncs \
	VKFunc(GetBufferDeviceAddress)/*1.2*/				\
	VKFunc(GetAccelerationStructureBuildSizesKHR)		\
	VKFunc(CreateAccelerationStructureKHR)				\
	VKFunc(GetAccelerationStructureDeviceAddressKHR)	\
	VKFunc(DestroyAccelerationStructureKHR)				\
	VKFunc(CmdBuildAccelerationStructuresKHR)
#else
#define VKAccelStructFuncs
#endif

//all vulkan funcs
#define VKFuncs \
	VKInstFuncs		\
	VKInst2Funcs	\
	VKDevFuncs		\
	VKAccelStructFuncs \
	VKFunc(GetInstanceProcAddr)\
	VKFunc(GetDeviceProcAddr)


#ifdef VK_NO_PROTOTYPES
	#define VKFunc(n) extern PFN_vk##n vk##n;
	VKFuncs
	#undef VKFunc
#else
//	#define VKFunc(n) static const PFN_vk##n vk##n = vk##n;
//	VKFuncs
//	#undef VKFunc
#endif

#define vkallocationcb NULL
#ifdef _DEBUG
#define VkAssert(f) do {VkResult err = f; if (err) Sys_Error("%s == %s", #f, VK_VKErrorToString(err)); } while(0)
#define VkWarnAssert(f) do {VkResult err = f; if (err) Con_Printf("%s == %s\n", #f, VK_VKErrorToString(err)); } while(0)
#else
#define VkAssert(f) f
#define VkWarnAssert(f) f
#endif

typedef struct
{
	struct vk_mempool_s *pool;
	VkDeviceMemory memory;
	size_t size;
	size_t offset;
} vk_poolmem_t;

typedef struct vk_image_s
{
	VkImage image;
	vk_poolmem_t mem;
	VkImageView view;
	VkSampler sampler;
	VkImageLayout layout;

	VkFormat vkformat;
	uint32_t width;
	uint32_t height;
	uint32_t layers;
	uint32_t mipcount;
	uint32_t encoding;
	uint32_t type;	//PTI_2D/3D/CUBE
} vk_image_t;
enum dynbuf_e
{
	DB_VBO,
	DB_EBO,
	DB_UBO,
	DB_STAGING,
#ifdef VK_KHR_acceleration_structure
	DB_ACCELERATIONSTRUCT,
	DB_ACCELERATIONSCRATCH,
	DB_ACCELERATIONMESHDATA,
	DB_ACCELERATIONINSTANCE,
#endif
	DB_MAX
};
//what the system says about the screen that our window's on.
struct vkhdrscreen_s
{
	qboolean known;	//false if there's no way to tell.
	qboolean hdr;	//it's showing hdr right now.
	float white;	//nits that ordinary (sdr) white has to be sent as to match everything else on the screen. 0 for unknown.
	float peak;		//the brightest it can go, on the same scale. 0 for unknown.
	qboolean gamma22;	//sdr programs are shown with a plain 2.2 gamma, instead of srgb's own curve (which has lighter shadows).
};
extern qboolean (*vk_queryhdrscreen)(struct vkhdrscreen_s *out);	//set just before VK_Init. NULL if the platform can't say.
extern qboolean vk_queryhdrscreen_cheap;	//it can be called every frame
struct vk_rendertarg
{
	VkCommandBuffer cbuf;	//cbuf allocated for this render target.
	VkFramebuffer framebuffer;
	vk_image_t colour, depth, mscolour;

	image_t q_colour, q_depth, q_mscolour;	//extra sillyness...

	uint32_t width;
	uint32_t height;

	uint32_t rpassflags;
	qboolean depthcleared;	//starting a new gameview needs cleared depth relative to other views, but the first probably won't.

	VkRenderPassBeginInfo restartinfo;
	VkSemaphore presentsemaphore;
	qboolean firstuse;
	qboolean externalimage;
	qboolean glowmask;		//its alpha says how much light vid_hdr_color_glow added (1 is none), so that bloom can leave it out.
	qboolean nested;		//other passes might get drawn partway through this one (the scene, with its reflections etc). see VK_CBUF_SIMPLE.

	image_t *copytexture;		//if set, the colour buffer is blitted into this texture at VKBE_RT_End (used for script-driven render targets).
	qboolean preloadtexture;	//if set, copytexture's current contents are blitted into the colour buffer at VKBE_RT_Begin.

	//extra colour attachments, for multiple render targets (count is RP_MRTCOUNT(rpassflags)). same size+format as colour.
	unsigned int nummrt;		//how many mrtcolour images currently exist.
	vk_image_t mrtcolour[R_MAX_RENDERTARGETS-1];
	image_t *mrtcopytexture[R_MAX_RENDERTARGETS-1];	//blitted to/from like copytexture.
	unsigned int mrtneedsclear;	//bitmask of mrt attachments that couldn't be preloaded and need clearing once the pass has begun.
	image_t *depthcopytexture;	//if set, the depth buffer is copied into this texture at VKBE_RT_End (VF_RT_DEPTH).
	vk_image_t *probeimage, *probedepth;	//as above, for r_waterstyle 7
	int probeface;

	struct vk_rendertarg *prevtarg;
};
struct vk_rendertarg_cube
{
	uint32_t size;
	image_t q_colour, q_depth;	//extra sillyness...
	vk_image_t colour, depth;
	struct vk_rendertarg face[6];
};

#define VQ_RENDER 0
#define VQ_PRESENT 1
#define VQ_ALTRENDER 2
#define VQ_ALTRENDER_COUNT 16
#define VQ_COUNT 3
extern struct vulkaninfo_s
{
	unsigned short	triplebuffer;
	qboolean		vsync;
	qboolean		allowsubmissionthread;

	qboolean		khr_swapchain;					//aka: not headless. we're actually rendering stuff!
	qboolean		khr_get_memory_requirements2;	//slightly richer info
	qboolean		khr_dedicated_allocation;		//standardised version of the above where the driver decides whether a resource is worth a dedicated allocation.
	qboolean		khr_push_descriptor;			//more efficient descriptor streaming
	qboolean		independentblend;				//per-attachment blend/write masks, needed to leave mrt targets alone when a shader doesn't write them
	qboolean		amd_rasterization_order;		//allows primitives to draw in any order
#ifdef VK_EXT_astc_decode_mode
	qboolean		ext_astc_decode_mode;			//small perf boost
#endif
#ifdef VK_KHR_fragment_shading_rate
	qboolean		khr_fragment_shading_rate;		//small perf boost. probably more useful for battery.
#endif
#ifdef VK_KHR_ray_query
	qboolean		khr_ray_query;
	qboolean		khr_portability_subset;	//MoltenVK and other non-conformant 'portability' implementations.
	qboolean		scaledextent;	//swapchain deliberately smaller than the window (MoltenVK fullscreen at a lower resolution). VK_SUBOPTIMAL_KHR is expected then, not a reason to rebuild.
#endif
#ifdef VK_KHR_acceleration_structure
	qboolean		khr_acceleration_structure;
	qboolean		khr_deferred_host_operations;	//need to enable it, we don't make use of it though.
#endif

	VkInstance instance;
	VkDevice device;
	VkPhysicalDevice gpu;
	uint32_t apiversion;	//the device api, capped by instance version, capped by our own version... sigh
	VkSurfaceKHR surface;
	uint32_t queuefam[VQ_COUNT];
	uint32_t queuenum[VQ_COUNT];
	VkQueue queue_render;
	VkQueue queue_present;
	VkQueue queue_alt[1];
	VkPhysicalDeviceMemoryProperties memory_properties;
	VkCommandPool cmdpool;
	VkPhysicalDeviceLimits limits;
	unsigned int profbits;	//meaningful bits in the graphics queue's timestamps. 0 if it has none.

	//we have a ringbuffer for acquires
#define ACQUIRELIMIT 8
	VkSemaphore acquiresemaphores[ACQUIRELIMIT];
	VkFence acquirefences[ACQUIRELIMIT];
	uint32_t acquirebufferidx[ACQUIRELIMIT];
	unsigned int acquirenext;			//first usable buffer, but we still need to wait on its fence (accessed on main thread).
	volatile unsigned int acquirelast;	//last buffer that we have successfully asked to aquire (set inside the submission thread).
	//acquirenext <= acquirelast, acquirelast-acquirenext<=ACQUIRELIMIT

	VkPipelineCache pipelinecache;

	struct vk_fencework 
	{
		VkFence fence;
		struct vk_fencework *next;
		void (*Passed) (void*);
		VkCommandBuffer cbuf;
	} *fencework, *fencework_last;	//callback for each fence as its passed. mostly for loading code or freeing memory.
	VkFence sparefences[64];	//signalled+reset fences from completed fencework, recycled instead of create/destroy per upload.
	unsigned int numsparefences;

	int filtermip[3];
	int filterpic[3];
	int mipcap[2];
	float lodbias;
	float max_anistophy;	//limits.maxSamplerAnistrophy

	struct vk_mempool_s
	{
		struct vk_mempool_s *next;

		uint32_t memtype;
		VkDeviceMemory memory;

		VkDeviceSize memorysize;
		VkDeviceSize used;			//bytes currently handed out (including granularity padding)
		unsigned int allocations;	//number of live sub-allocations
		struct vk_memblock_s
		{	//free ranges, sorted by offset, adjacent ranges always merged.
			struct vk_memblock_s *next;
			VkDeviceSize offset;
			VkDeviceSize size;
		} *freeblocks;
	} *mempools;

	struct descpool
	{
		VkDescriptorPool pool;
		int availsets;
		int totalsets;
		struct descpool *next;
	} *descpool;
	struct dynbuffer
	{
		size_t flushed;	//size already copied to the gpu
		size_t offset;	//size written by the cpu (that might not yet be flushed)
		size_t size;	//maximum buffer size
		size_t align;
		qboolean stagingcoherent;
		VkBuffer stagingbuf;
		VkDeviceMemory stagingmemory;
		VkBuffer devicebuf;
		VkDeviceMemory devicememory;
		VkBuffer renderbuf;	//either staging or device. this is the buffer that we tell vulkan about
		void *ptr;

		struct dynbuffer *next;
	} *dynbuf[DB_MAX];
	struct vk_rendertarg *backbufs;
	struct vk_rendertarg *rendertarg;
	struct vkframe {
		struct vkframe *next;
		struct dynbuffer *dynbufs[DB_MAX];
		struct descpool *descpools;
		VkSemaphore acquiresemaphore;
		VkCommandBuffer *cbufs;
		size_t			numcbufs;
		size_t			maxcbufs;
		VkFence finishedfence;
		struct vk_frameend {
			struct vk_frameend *next;
			void (*FrameEnded) (void*);
		} *frameendjobs;

		struct vk_rendertarg *backbuf;	//what the game draws to
		struct vk_rendertarg *finalbuf;	//what ends up on the screen: the same thing, unless vk.hdr.mode
		qboolean skippresent;	//rendered into one of vk.skip.img instead of a swapchain image (vk_presentskip). the presenter thread puts the newest one on screen.
		int skipimage;			//which of vk.skip.img
		uint64_t skipseq;		//vk.skip.timeline value signalled when the gpu has finished this frame.
		uint64_t presentid;		//VK_KHR_present_id value for this frame's present, 0 if none.

#define VK_PROFMAX 64
		VkQueryPool profpool;	//r_profile: two timestamps for each command buffer
		unsigned int numprof;
		struct {VkCommandBuffer cbuf; int section;} prof[VK_PROFMAX];
	} *frame, *unusedframes;
#define VK_SKIPIMAGES 5		//one being drawn, the newest one, the one the presenter is copying, and (only when paced) some older finished ones to choose from.
	struct
	{	//vk_presentskip: the game renders every frame offscreen and never waits on the swapchain.
		//a separate presenter thread, with its own queue, copies the newest finished frame to the screen whenever the
		//presentation engine hands it an image. only the presenter ever blocks on that (CAMetalLayer nextDrawable on MoltenVK).
		unsigned int count;			//number of offscreen images. 0 = present skipping is off.
		qboolean shared;			//no spare queue, so the presenter uses the game's. everything that uses it needs to lock qlock.
		qboolean matched;			//VSYNC_MATCHED: paced, and the game draws a whole number of frames for each refresh.
		qboolean presentwait;		//paced, using vkWaitForPresentKHR to keep in step with the screen instead of waiting for a free swapchain image.
		qboolean paced;				//VSYNC_FAST: the swapchain waits for the screen, so choose frames that make movement even.
		struct vk_rendertarg *img;	//= &vk.backbufs[vk.backbuf_count]
		VkImageLayout srclayout;	//the layout frames leave the offscreen images in.
		qboolean copied[VK_SKIPIMAGES];	//the presenter's used it since, which leaves it in TRANSFER_SRC_OPTIMAL.
		VkSemaphore timeline;		//signalled with each frame's skipseq once the gpu has finished it.
		uint64_t seq;				//last skipseq handed out (main thread).
		uint64_t lastwriter[VK_SKIPIMAGES];	//skipseq of the newest frame drawn into each image.
		uint64_t ready[VK_SKIPIMAGES];	//the same, but 0 until it's been submitted.
		double frametime[VK_SKIPIMAGES];	//when it's showing (game time, not when it was finished)
		int latest;					//image holding the newest submitted frame, -1 for none.
		uint64_t latestseq;
		int held;					//image the presenter is currently copying from, -1 for none.
		void *cond;					//protects lastwriter/ready/frametime/latest/held, wakes the presenter.
		void *thread;
		volatile qboolean quit;
		void *qlock;				//serialises the presenter's queue against vkDeviceWaitIdle.
		VkQueue queue;
		uint32_t queuefam;			//queue family of the presenter's queue (may differ from the game's on MoltenVK).
		uint32_t queuenum;			//queue index within queuefam, ~0u if we couldn't get a spare queue.
		VkCommandPool pool;
		VkCommandBuffer cbuf;
		VkFence fence;
		VkSemaphore acquiresem;
		volatile unsigned int presented;	//stats, counted by the presenter.
		unsigned int statspresented;
		uint64_t statsseq;
		double statstime;
	} skip;
	qboolean khr_present_id;
	qboolean khr_present_wait;
	qboolean khr_present_id2;	//the same again, but they also say which windows they work for. mesa only has these by default.
	qboolean khr_present_wait2;
	qboolean ext_hdr_metadata;
	struct vk_frameend *frameendjobs;
	uint32_t backbuf_count;

//vkBeginCommandBuffer flag: this command buffer gets recorded and submitted without starting any others in the meantime.
//vulkan ignores this bit for ordinary command buffers. metal/mtl_vulkan.m uses it to know what it can safely send to the gpu in one go.
#define VK_CBUF_SIMPLE	VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT

#define RP_RESUME		0
#define RP_DEPTHCLEAR	1	//
#define RP_FULLCLEAR	2
#define RP_DEPTHONLY	3	//shadowmaps (clears depth)
#define RP_MULTISAMPLE	(1u<<2)
#define RP_PRESENTABLE	(1u<<3)
#define RP_FP16			(1u<<4)
#define RP_VR			(1u<<5)	//potentially a different colour format.
#define RP_MRT_SHIFT	6		//3 bits: number of extra colour attachments (for VF_RT_DESTCOLOUR1+). never combined with RP_MULTISAMPLE.
#define RP_MRT_MASK		(7u<<RP_MRT_SHIFT)
#define RP_MRTCOUNT(f)	(((f)>>RP_MRT_SHIFT)&7u)
#define RP_SAMPLED		(1u<<9)	//our own offscreen target: the (single-sample) colour attachment ends in SHADER_READ_ONLY_OPTIMAL so it can be sampled afterwards. layouts don't affect pipeline compatibility.
#define RP_OUTPUT		(1u<<11)	//vid_hdr: converting the finished frame to what the screen wants, in vk.hdr.format.
#define RP_NODEPTH		(1u<<10)	//the depth isn't needed afterwards (eg: post-processing), so there's no need to write it out. don't resume these.
#define RP_8BIT			(1u<<12)	//vid_hdr: the 8-bit format that'd be used without it. for data that needs an alpha channel, or is going to an 8-bit texture anyway.
	VkRenderPass renderpass[1u<<13];
	VkSwapchainKHR swapchain;
	uint32_t bufferidx;

	VkSampleCountFlagBits multisamplebits;
	VkFormat depthformat;
	VkFormat backbufformat;
	struct
	{	//vid_hdr: everything gets drawn to one linear floating-point image (of backbufformat), then converted to hdr10 as the last step of each frame.
		int mode;					//VIDHDR_*
		VkFormat format;			//what the swapchain (and vk.skip.img) uses
		struct vk_rendertarg draw;	//what the game draws to. frames are drawn one after the other, so they can all share it.
		struct vkhdrscreen_s screen;
		qboolean forcedsrgb;		//vid_srgb was 0. the textures stay linear until vid_restart, so the screen has to as well.
		double nextpoll;
		float deepen, glow;			//vid_hdr_color: how much to change colours and glowing textures by, this frame. 0 if not.
	} hdr;
	qboolean srgbcapable;

	qboolean neednewswapchain;	//something changed that invalidates the old one.
	qboolean devicelost;		//we seriously fucked up somewhere. or the gpu is shite.

	struct vksamplers_s
	{
		VkSampler samp;
		unsigned int usages;	//refcounted.
		unsigned int flags;
		VkSamplerCreateInfo props;
		struct vksamplers_s *next;
		struct vksamplers_s **link;
	} *samplers;

	struct vkwork_s
	{
		struct vkwork_s *next;
		VkQueue queue;
		VkCommandBuffer cmdbuf;
		VkSemaphore semwait;
		VkPipelineStageFlags semwaitstagemask;
		VkSemaphore semsignal;
		VkFence fencesignal;

		struct vk_fencework *fencedwork;
		struct vkframe *present;

		uint64_t skipseq;	//vk_presentskip frame: signal vk.skip.timeline with this, then offer skipimage to the presenter. 0 otherwise.
		int skipimage;
	} *work;
	void *submitthread;
	void *submitcondition;
	void (*dopresent)(struct vkframe *theframe);

	texid_t sourcecolour;
	texid_t sourcedepth;

	shader_t *scenepp_waterwarp;
	shader_t *scenepp_antialias;
	shader_t *scenepp_easu;
	shader_t *scenepp_rcas;
	shader_t *scenepp_rescale;
} vk;

struct pipeline_s
{
	struct pipeline_s *next;
	unsigned int permu;		//matches the permutation (masked by permutations that are supposed to be supported), plus PERMUTATION_BEM_* bits.
	unsigned int flags:16;	//matches the shader flags (cull etc)
	unsigned int blendbits; //matches blend state.
	VkPipeline pipeline;
};

void VKBE_Precompile_Save(void);
void VK_Pace_Report(void);
uint32_t vk_find_memory_try(uint32_t typeBits, VkFlags requirements_mask);
uint32_t vk_find_memory_require(uint32_t typeBits, VkFlags requirements_mask);

void VK_DoPresent(struct vkframe *theframe);

qboolean VK_EnumerateDevices (void *usercontext, void(*callback)(void *context, const char *devicename, const char *outputname, const char *desc), const char *descprefix, PFN_vkGetInstanceProcAddr vk_GetInstanceProcAddr);
qboolean VK_Init(rendererstate_t *info, const char *const*sysextname, unsigned int numsysext, qboolean (*createSurface)(void), void (*dopresent)(struct vkframe *theframe));
void VK_Shutdown(void);

void VK_R_BloomMake (texid_t source, qboolean glowmask);
void VK_R_BloomCombine (texid_t source, qboolean glowmask, int x, int y, int w, int h);
void VK_R_BloomShutdown(void);
texid_t VK_R_SMAAWeights(texid_t source);
shader_t *R_SMAA_BlendShader(texid_t weights);
void VK_R_SMAAShutdown(void);
qboolean R_CanBloom(void);

struct programshared_s;
struct programpermu_s;
qboolean VK_LoadGLSL(struct programshared_s *prog, struct programpermu_s *permu, int ver, const char **precompilerconstants, const char *vert, const char *tcs, const char *tes, const char *geom, const char *frag, qboolean noerrors, vfsfile_t *blobfile);

VkCommandBuffer VK_AllocFrameCBuf(void);
void VK_Prof_BeginCBuf(VkCommandBuffer cbuf, int section);	//r_profile: just after vkBeginCommandBuffer, on something from VK_AllocFrameCBuf
void VK_Prof_EndCBuf(VkCommandBuffer cbuf);					//just before vkEndCommandBuffer
void VK_Submit_Work(VkCommandBuffer cmdbuf, VkSemaphore semwait, VkPipelineStageFlags semwaitstagemask, VkSemaphore semsignal, VkFence fencesignal, struct vkframe *presentframe, struct vk_fencework *fencedwork);

void VKBE_Init(void);
void VKBE_InitFramePools(struct vkframe *frame);
void VKBE_ForgetPipeline(void);
void VKBE_RestartFrame(void);
void VKBE_FlushDynamicBuffers(void);
void VKBE_Set2D(qboolean twodee);
void VKBE_ShutdownFramePools(struct vkframe *frame);
void VKBE_WaterShutdown(void);
void VKBE_Shutdown(void);
void VKBE_SelectMode(backendmode_t mode);
void VKBE_DrawMesh_List(shader_t *shader, int nummeshes, mesh_t **mesh, vbo_t *vbo, texnums_t *texnums, unsigned int beflags);
void VKBE_DrawMesh_Single(shader_t *shader, mesh_t *meshchain, vbo_t *vbo, unsigned int beflags);
void VKBE_SubmitBatch(batch_t *batch);
batch_t *VKBE_GetTempBatch(void);
void VKBE_GenBrushModelVBO(model_t *mod);
void VKBE_ClearVBO(vbo_t *vbo, qboolean dataonly);
void VKBE_UploadAllLightmaps(void);
void VKBE_DrawWorld (batch_t **worldbatches);
qboolean VKBE_LightCullModel(vec3_t org, model_t *model);
void VKBE_SelectEntity(entity_t *ent);
qboolean VKBE_SelectDLight(dlight_t *dl, vec3_t colour, vec3_t axis[3], unsigned int lmode);
void VKBE_VBO_Begin(vbobctx_t *ctx, size_t maxsize);
void VKBE_VBO_Data(vbobctx_t *ctx, void *data, size_t size, vboarray_t *varray);
void *VKBE_EBO_CreateMapped(size_t size, vboarray_t *earray, void **ebomem);
void VKBE_VBO_Finish(vbobctx_t *ctx, void *edata, size_t esize, vboarray_t *earray, void **vbomem, void **ebomem);
void VKBE_VBO_Destroy(vboarray_t *vearray, void *mem);
void VKBE_Scissor(srect_t *rect);
void VKBE_BaseEntTextures(const qbyte *scenepvs, const int *sceneareas);

struct vk_shadowbuffer;
struct vk_shadowbuffer *VKBE_GenerateShadowBuffer(vecV_t *verts, int numverts, index_t *indicies, int numindicies, qboolean istemp);
void VKBE_DestroyShadowBuffer(struct vk_shadowbuffer *buf);
void VKBE_RenderShadowBuffer(struct vk_shadowbuffer *buf);
void VKBE_SetupForShadowMap(dlight_t *dl, int texwidth, int texheight, float shadowscale);
qboolean VKBE_BeginShadowmap(qboolean isspot, uint32_t width, uint32_t height);
void VKBE_BeginShadowmapFace(void);
void VKBE_DoneShadows(void);

void VKBE_RT_Gen_Cube(struct vk_rendertarg_cube *targ, uint32_t size, qboolean clear);
void VKBE_SSAO_Shutdown(void);
void VKBE_VolFog_Shutdown(void);
void VKBE_RT_Gen(struct vk_rendertarg *targ, vk_image_t *colour, uint32_t width, uint32_t height, qboolean clear, unsigned int flags);
void VKBE_RT_Begin(struct vk_rendertarg *targ);
void VKBE_RT_End(struct vk_rendertarg *targ);
void VKBE_RT_Destroy(struct vk_rendertarg *targ);

char *VK_VKErrorToString(VkResult err);	//helper for converting vulkan error codes to strings, if we get something unexpected.

qboolean VK_AllocatePoolMemory(uint32_t pooltype, VkDeviceSize memsize, VkDeviceSize poolalignment, vk_poolmem_t *mem);
void VK_ReleasePoolMemory(vk_poolmem_t *mem);
qboolean VK_AllocateImageMemory(VkImage image, qboolean dedicated, vk_poolmem_t *mem);	//dedicated should normally be TRUE for render targets
qboolean VK_AllocateBindImageMemory(vk_image_t *image, qboolean dedicated);	//dedicated should normally be TRUE for render targets
struct stagingbuf
{
	VkBuffer buf;
	VkBuffer retbuf;
	vk_poolmem_t mem;
	size_t size;
	VkBufferUsageFlags usage;
};
vk_image_t VK_CreateTexture2DArray(uint32_t width, uint32_t height, uint32_t layers, uint32_t mips, uploadfmt_t encoding, unsigned int type, qboolean rendertarget, const char *debugname);
void set_image_layout(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspectMask, VkImageLayout old_image_layout, VkAccessFlags srcaccess, VkPipelineStageFlagBits srcstagemask, VkImageLayout new_image_layout, VkAccessFlags dstaccess, VkPipelineStageFlagBits dststagemask);
void VK_CreateSampler(unsigned int flags, vk_image_t *img);
void VK_CreateSamplerInfo(VkSamplerCreateInfo *info, vk_image_t *img);
void *VKBE_CreateStagingBuffer(struct stagingbuf *n, size_t size, VkBufferUsageFlags usage);
VkBuffer VKBE_FinishStaging(struct stagingbuf *n, vk_poolmem_t *memptr);
void *VK_FencedBegin(void (*passed)(void *work), size_t worksize);
void VK_FencedSubmit(void *work);
void VK_FencedCheck(void);
void *VK_AtFrameEnd(void (*passed)(void *work), void *data, size_t worksize);



void	VK_Draw_Init(void);
void	VK_Draw_Shutdown(void);

void	VK_UpdateFiltering			(image_t *imagelist, int filtermip[3], int filterpic[3], int mipcap[2], float lodbias, float anis);
qboolean VK_LoadTextureMips			(texid_t tex, const struct pendingtextureinfo *mips);
void    VK_DestroyTexture			(texid_t tex);
void	VK_DestroyVkTexture			(vk_image_t *img);

void	VK_R_Init					(void);
void	VK_R_DeInit					(void);
void	VK_R_RenderView				(void);

char	*VKVID_GetRGBInfo			(int *bytestride, int *truevidwidth, int *truevidheight, enum uploadfmt *fmt);

qboolean	VK_SCR_UpdateScreen			(void);

void	VKBE_RenderToTextureUpdate2d(qboolean destchanged);
VkRenderPass VK_GetRenderPass(int pass);
VkFormat VK_RenderTargetFormat(unsigned int rpassflags);	//for everything but RP_OUTPUT

//improved rgb get that calls the callback when the data is actually available. used for video capture.
void VKVID_QueueGetRGBData			(void (*gotrgbdata) (void *rgbdata, qintptr_t bytestride, size_t width, size_t height, enum uploadfmt fmt));
