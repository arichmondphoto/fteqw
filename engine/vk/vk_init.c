#include "quakedef.h"
#ifdef VKQUAKE
#include "vkrenderer.h"
#include <limits.h>	//UINT_MAX (glibc headers happen to pull it in, macOS ones do not)
#include "gl_draw.h"
#include "shader.h"
#include "renderque.h"	//is anything still using this?

#include "vr.h"

extern qboolean vid_isfullscreen;

cvar_t vk_stagingbuffers						= CVARFD ("vk_stagingbuffers",			"", CVAR_RENDERERLATCH, "Configures which dynamic buffers are copied into gpu memory for rendering, instead of reading from shared memory. Empty for default settings.\nAccepted chars are u(niform), e(lements), v(ertex), 0(none).");
static cvar_t vk_submissionthread				= CVARD	("vk_submissionthread",			"", "Execute submits+presents on a thread dedicated to executing them. This may be a significant speedup on certain drivers.");
static cvar_t vk_debug							= CVARFD("vk_debug",					"0", CVAR_VIDEOLATCH, "Register a debug handler to display driver/layer messages. 2 enables the standard validation layers.");
static cvar_t vk_dualqueue						= CVARFD("vk_dualqueue",				"", CVAR_VIDEOLATCH, "Attempt to use a separate queue for presentation. Blank for default.");
static cvar_t vk_busywait						= CVARD ("vk_busywait",					"", "Force busy waiting until the GPU finishes doing its thing.");
static cvar_t vk_waitfence						= CVARD ("vk_waitfence",				"", "Waits on fences, instead of semaphores. This is more likely to result in gpu stalls while the cpu waits.");
static cvar_t vk_usememorypools					= CVARFD("vk_usememorypools",			"",	CVAR_VIDEOLATCH, "Allocates memory pools for sub allocations. Vulkan has a limit to the number of memory allocations allowed so this should always be enabled. Freed memory is returned to the pools and reused. Blank for default (enabled), 0 to disable.");
static cvar_t vk_khr_get_memory_requirements2	= CVARFD("vk_khr_get_memory_requirements2", "", CVAR_VIDEOLATCH, "Enable extended memory info querires");
static cvar_t vk_khr_dedicated_allocation		= CVARFD("vk_khr_dedicated_allocation",	"", CVAR_VIDEOLATCH, "Flag vulkan memory allocations as dedicated, where applicable.");
static cvar_t vk_khr_push_descriptor			= CVARFD("vk_khr_push_descriptor",		"", CVAR_VIDEOLATCH, "Enables better descriptor streaming.");
static cvar_t vk_presentskip					= CVARFD("vk_presentskip",				"", CVAR_VIDEOLATCH|CVAR_ARCHIVE, "With vsync off or either of the fast choices (vid_vsync 0, 3 or 4), render every frame offscreen and let a separate presenter thread copy the newest finished one to the screen whenever the system will take one. The game never waits for the screen (on macOS/MoltenVK that wait caps the framerate at the compositor's pace), so it runs uncapped while the display still gets the newest frame each refresh. On by default on Macs, off elsewhere. 0: off. 1: on (needs Vulkan 1.2 and a spare queue, or Metal). vid_vsync 3 and 4 do this by themselves when they need to. With developer 1 it reports frames rendered/presented each second.");
extern unsigned int vk_scaledwidth, vk_scaledheight;	//(defined below)
#if defined(MULTITHREAD) && defined(VK_API_VERSION_1_2)
#define VK_PRESENTER	//the vk_presentskip presenter thread is available in this build.
static PFN_vkWaitSemaphores qvkWaitSemaphores;
static qboolean VK_Presenter_Start(void);
static void VK_Presenter_Stop(void);
static void VK_Presenter_Free(void);
static void VK_Skip_FrameSubmitted(int image, uint64_t seq);
#endif
#ifdef VK_KHR_present_wait
static PFN_vkWaitForPresentKHR qvkWaitForPresentKHR;
//newer than the headers that we build with.
typedef struct
{
	VkStructureType sType;
	void *pNext;
	VkBool32 supported;
} vkpresent2_bool_t;	//VkSurfaceCapabilitiesPresentId2KHR, VkSurfaceCapabilitiesPresentWait2KHR, VkPhysicalDevicePresentId2FeaturesKHR, VkPhysicalDevicePresentWait2FeaturesKHR
typedef struct
{
	VkStructureType sType;
	const void *pNext;
	uint64_t presentId;
	uint64_t timeout;
} vkpresent2_waitinfo_t;	//VkPresentWait2InfoKHR
#define VKPRESENT2_CAPS_ID			((VkStructureType)1000479000)
#define VKPRESENT2_PRESENT_ID		((VkStructureType)1000479001)	//(VkPresentId2KHR is the same as VkPresentIdKHR)
#define VKPRESENT2_FEATURES_ID		((VkStructureType)1000479002)
#define VKPRESENT2_CAPS_WAIT		((VkStructureType)1000480000)
#define VKPRESENT2_FEATURES_WAIT	((VkStructureType)1000480001)
#define VKPRESENT2_WAIT_INFO		((VkStructureType)1000480002)
#define VKPRESENT2_SWAPCHAIN_FLAGS	(0x40|0x80)
typedef VkResult (VKAPI_PTR *vkpresent2_wait_t)(VkDevice device, VkSwapchainKHR swapchain, const vkpresent2_waitinfo_t *info);
static vkpresent2_wait_t qvkWaitForPresent2KHR;
static qboolean vk_surfacecaps2;	//instance has VK_KHR_get_surface_capabilities2

//whether vkWaitForPresent2KHR works with our window.
static qboolean VK_HasPresentWait2(void)
{
	PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR func;
	vkpresent2_bool_t id = {VKPRESENT2_CAPS_ID};
	vkpresent2_bool_t wait = {VKPRESENT2_CAPS_WAIT, &id};
	VkPhysicalDeviceSurfaceInfo2KHR info = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR};
	VkSurfaceCapabilities2KHR caps = {VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, &wait};
	if (!vk.khr_present_wait2 || !vk.surface)
		return false;
	func = (PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR)vkGetInstanceProcAddr(vk.instance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR");
	info.surface = vk.surface;
	return func && func(vk.gpu, &info, &caps) == VK_SUCCESS && id.supported && wait.supported;
}
static VkResult VK_WaitForPresent(uint64_t id, uint64_t timeoutns)
{
	if (vk.khr_present_wait2)
	{
		vkpresent2_waitinfo_t info = {VKPRESENT2_WAIT_INFO};
		info.presentId = id;
		info.timeout = timeoutns;
		return qvkWaitForPresent2KHR(vk.device, vk.swapchain, &info);
	}
	return qvkWaitForPresentKHR(vk.device, vk.swapchain, id, timeoutns);
}
#endif
static cvar_t vk_amd_rasterization_order		= CVARFD("vk_amd_rasterization_order",	"",	CVAR_VIDEOLATCH, "Enables the use of relaxed rasterization ordering, for a small speedup at the minor risk of a little zfighting.");
#ifdef VK_KHR_fragment_shading_rate
static cvar_t vK_khr_fragment_shading_rate		= CVARFD("vK_khr_fragment_shading_rate","",	CVAR_VIDEOLATCH, "Enables the use of variable shading rates.");
#endif
#ifdef VK_EXT_astc_decode_mode
static cvar_t vk_ext_astc_decode_mode			= CVARFD("vk_ext_astc_decode_mode",		"",	CVAR_VIDEOLATCH, "Enables reducing texture cache sizes for LDR ASTC-compressed textures.");
#endif
#ifdef VK_KHR_ray_query
static cvar_t vk_khr_ray_query					= CVARFD("vk_khr_ray_query",			"",	CVAR_VIDEOLATCH, "Required for the use of hardware raytraced shadows.");
#endif
extern cvar_t vid_hdr, vid_hdr_brightness, vid_hdr_peak, vid_hdr_force, vid_hdr_curve, vid_hdr_color, vid_hdr_color_strength, vid_hdr_color_glow;
extern cvar_t vid_srgb, vid_vsync, vid_triplebuffer, r_stereo_method, vid_multisample, vid_bpp;

texid_t r_blackcubeimage, r_whitecubeimage;


void VK_RegisterVulkanCvars(void)
{
#define VKRENDEREROPTIONS	"Vulkan-Specific Renderer Options"
	Cvar_Register (&vk_stagingbuffers,			VKRENDEREROPTIONS);
	Cvar_Register (&vk_submissionthread,		VKRENDEREROPTIONS);
	Cvar_Register (&vk_debug,					VKRENDEREROPTIONS);
	Cvar_Register (&vk_dualqueue,				VKRENDEREROPTIONS);
	Cvar_Register (&vk_busywait,				VKRENDEREROPTIONS);
	Cvar_Register (&vk_waitfence,				VKRENDEREROPTIONS);
	Cvar_Register (&vk_usememorypools,			VKRENDEREROPTIONS);

	Cvar_Register (&vk_khr_get_memory_requirements2,VKRENDEREROPTIONS);
	Cvar_Register (&vk_khr_dedicated_allocation,	VKRENDEREROPTIONS);
	Cvar_Register (&vk_khr_push_descriptor,			VKRENDEREROPTIONS);
	Cvar_Register (&vk_presentskip,					VKRENDEREROPTIONS);
	Cvar_Register (&vk_amd_rasterization_order,		VKRENDEREROPTIONS);
#ifdef VK_KHR_fragment_shading_rate
	Cvar_Register (&vK_khr_fragment_shading_rate,	VKRENDEREROPTIONS);
#endif
#ifdef VK_EXT_astc_decode_mode
	Cvar_Register (&vk_ext_astc_decode_mode,	VKRENDEREROPTIONS);
#endif
#ifdef VK_KHR_ray_query
	Cvar_Register (&vk_khr_ray_query,			VKRENDEREROPTIONS);
#endif
}
void R2D_Console_Resize(void);
static void VK_DestroySampler(VkSampler s);

extern qboolean		scr_con_forcedraw;

#ifndef MULTITHREAD
#define Sys_LockConditional(c)
#define Sys_UnlockConditional(c)
#endif

static const char *vklayerlist[] =
{
#if 1
	"VK_LAYER_KHRONOS_validation"
#elif 1
	"VK_LAYER_LUNARG_standard_validation"
#else
		//older versions of the sdk were crashing out on me,
//	"VK_LAYER_LUNARG_api_dump",
"VK_LAYER_LUNARG_device_limits",
//"VK_LAYER_LUNARG_draw_state",
"VK_LAYER_LUNARG_image",
//"VK_LAYER_LUNARG_mem_tracker",
"VK_LAYER_LUNARG_object_tracker",
"VK_LAYER_LUNARG_param_checker",
"VK_LAYER_LUNARG_screenshot",
"VK_LAYER_LUNARG_swapchain",
"VK_LAYER_GOOGLE_threading",
"VK_LAYER_GOOGLE_unique_objects",
//"VK_LAYER_LUNARG_vktrace",
#endif
};
#define vklayercount (vk_debug.ival>1?countof(vklayerlist):0)


//code to initialise+destroy vulkan contexts.
//this entire file is meant to be platform-agnostic.
//the vid code still needs to set up vkGetInstanceProcAddr, and do all the window+input stuff.

#ifdef VK_NO_PROTOTYPES
	#define VKFunc(n) PFN_vk##n vk##n;
	#ifdef VK_EXT_debug_utils
		static VKFunc(CreateDebugUtilsMessengerEXT)
		static VKFunc(DestroyDebugUtilsMessengerEXT)
	#endif
	#ifdef VK_EXT_debug_report
		static VKFunc(CreateDebugReportCallbackEXT)
		static VKFunc(DestroyDebugReportCallbackEXT)
	#endif
	VKFuncs
	#undef VKFunc
#endif

void VK_Submit_Work(VkCommandBuffer cmdbuf, VkSemaphore semwait, VkPipelineStageFlags semwaitstagemask, VkSemaphore semsignal, VkFence fencesignal, struct vkframe *presentframe, struct vk_fencework *fencedwork);
#ifdef MULTITHREAD
static int VK_Submit_Thread(void *arg);
#endif
static void VK_Submit_DoWork(void);
static void VK_Submit_SkipFrame(VkCommandBuffer cmdbuf, VkFence fencesignal, struct vk_fencework *fencedwork, uint64_t skipseq, int skipimage);

static void VK_DestroyRenderPasses(void);
VkRenderPass VK_GetRenderPass(int pass);
static void VK_Shutdown_PostProc(void);
		
struct vulkaninfo_s vk;
static struct vk_rendertarg postproc[8];
static unsigned int postproc_buf;
static struct vk_rendertarg_cube vk_rt_cubemap;
#define HDR_IMAGEFLAGS (IF_CLAMP|IF_NOMIPMAP|IF_NEAREST|IF_NOPICMIP|IF_NOSRGB)	//vk.hdr.draw only gets sampled at its own size
static struct vk_rendertarg vk_rt_script;	//target for VF_RT_DESTCOLOUR (csqc/menuqc render-to-texture). results are blitted into the named texture.
static qboolean vk_rt_script_active;
static void VK_RT_Script_End(void);
static qboolean VK_RT_Script_Start(unsigned int w, unsigned int h, image_t *colourtex, image_t **mrttex, unsigned int nummrt, image_t *depthtex);

qboolean VK_SCR_GrabBackBuffer(void);

#if defined(__linux__) && defined(__GLIBC__)
#include <execinfo.h>
#define DOBACKTRACE()					\
do {							\
	void *bt[16];					\
	int i, fr = backtrace(bt, countof(bt));		\
	char **strings = backtrace_symbols(bt, fr);	\
	for (i = 0; i < fr; i++)			\
		if (strings)				\
			Con_Printf("\t%s\n", strings[i]);	\
		else					\
			Con_Printf("\t%p\n", bt[i]);	\
	free(strings);					\
} while(0)
#else
#define DOBACKTRACE()
#endif

char *VK_VKErrorToString(VkResult err)
{
	switch(err)
	{
	//positive codes
	case VK_SUCCESS:						return "VK_SUCCESS";
	case VK_NOT_READY:						return "VK_NOT_READY";
	case VK_TIMEOUT:						return "VK_TIMEOUT";
	case VK_EVENT_SET:						return "VK_EVENT_SET";
	case VK_EVENT_RESET:					return "VK_EVENT_RESET";
	case VK_INCOMPLETE:						return "VK_INCOMPLETE";

	//core errors
	case VK_ERROR_OUT_OF_HOST_MEMORY:		return "VK_ERROR_OUT_OF_HOST_MEMORY";
	case VK_ERROR_OUT_OF_DEVICE_MEMORY:		return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
	case VK_ERROR_INITIALIZATION_FAILED:	return "VK_ERROR_INITIALIZATION_FAILED";
	case VK_ERROR_DEVICE_LOST:				return "VK_ERROR_DEVICE_LOST";	//by far the most common.
	case VK_ERROR_MEMORY_MAP_FAILED:		return "VK_ERROR_MEMORY_MAP_FAILED";
	case VK_ERROR_LAYER_NOT_PRESENT:		return "VK_ERROR_LAYER_NOT_PRESENT";
	case VK_ERROR_EXTENSION_NOT_PRESENT:	return "VK_ERROR_EXTENSION_NOT_PRESENT";
	case VK_ERROR_FEATURE_NOT_PRESENT:		return "VK_ERROR_FEATURE_NOT_PRESENT";
	case VK_ERROR_INCOMPATIBLE_DRIVER:		return "VK_ERROR_INCOMPATIBLE_DRIVER";
	case VK_ERROR_TOO_MANY_OBJECTS:			return "VK_ERROR_TOO_MANY_OBJECTS";
	case VK_ERROR_FORMAT_NOT_SUPPORTED:		return "VK_ERROR_FORMAT_NOT_SUPPORTED";
	case VK_ERROR_FRAGMENTED_POOL:			return "VK_ERROR_FRAGMENTED_POOL";

	case VK_ERROR_SURFACE_LOST_KHR:			return "VK_ERROR_SURFACE_LOST_KHR";
	case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
	case VK_SUBOPTIMAL_KHR:					return "VK_SUBOPTIMAL_KHR";
	case VK_ERROR_OUT_OF_DATE_KHR:			return "VK_ERROR_OUT_OF_DATE_KHR";
	case VK_ERROR_INCOMPATIBLE_DISPLAY_KHR:	return "VK_ERROR_INCOMPATIBLE_DISPLAY_KHR";

	case VK_ERROR_VALIDATION_FAILED_EXT:	return "VK_ERROR_VALIDATION_FAILED_EXT";
	case VK_ERROR_INVALID_SHADER_NV:		return "VK_ERROR_INVALID_SHADER_NV";
	case VK_ERROR_OUT_OF_POOL_MEMORY_KHR:	return "VK_ERROR_OUT_OF_POOL_MEMORY_KHR";
	case VK_ERROR_INVALID_EXTERNAL_HANDLE_KHR:	return "VK_ERROR_INVALID_EXTERNAL_HANDLE_KHR";

#ifdef VK_EXT_image_drm_format_modifier
    case VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT:		return "VK_ERROR_OUT_OF_POOL_MEMORY_KHR";
#endif
#ifdef VK_EXT_descriptor_indexing
    case VK_ERROR_FRAGMENTATION_EXT:			return "VK_ERROR_OUT_OF_POOL_MEMORY_KHR";
#endif
#ifdef VK_EXT_global_priority
    case VK_ERROR_NOT_PERMITTED_EXT:			return "VK_ERROR_OUT_OF_POOL_MEMORY_KHR";
#endif
#ifdef VK_EXT_buffer_device_address
    case VK_ERROR_INVALID_DEVICE_ADDRESS_EXT:	return "VK_ERROR_OUT_OF_POOL_MEMORY_KHR";
#endif

	//irrelevant parts of the enum
//	case VK_RESULT_RANGE_SIZE:
	case VK_RESULT_MAX_ENUM:
	default:
		break;
	}
	return va("%d", (int)err);
}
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
			name
		};
		vkSetDebugUtilsObjectNameEXT(vk.device, &info);
	}
}
static VkDebugUtilsMessengerEXT vk_debugucallback;
char *DebugAnnotObjectToString(VkObjectType t)
{
	switch(t)
	{
	case VK_OBJECT_TYPE_UNKNOWN:						return "VK_OBJECT_TYPE_UNKNOWN";
    case VK_OBJECT_TYPE_INSTANCE:						return "VK_OBJECT_TYPE_INSTANCE";
	case VK_OBJECT_TYPE_PHYSICAL_DEVICE:				return "VK_OBJECT_TYPE_PHYSICAL_DEVICE";
	case VK_OBJECT_TYPE_DEVICE:							return "VK_OBJECT_TYPE_DEVICE";
	case VK_OBJECT_TYPE_QUEUE:							return "VK_OBJECT_TYPE_QUEUE";
	case VK_OBJECT_TYPE_SEMAPHORE:						return "VK_OBJECT_TYPE_SEMAPHORE";
	case VK_OBJECT_TYPE_COMMAND_BUFFER:					return "VK_OBJECT_TYPE_COMMAND_BUFFER";
	case VK_OBJECT_TYPE_FENCE:							return "VK_OBJECT_TYPE_FENCE";
	case VK_OBJECT_TYPE_DEVICE_MEMORY:					return "VK_OBJECT_TYPE_DEVICE_MEMORY";
	case VK_OBJECT_TYPE_BUFFER:							return "VK_OBJECT_TYPE_BUFFER";
	case VK_OBJECT_TYPE_IMAGE:							return "VK_OBJECT_TYPE_IMAGE";
	case VK_OBJECT_TYPE_EVENT:							return "VK_OBJECT_TYPE_EVENT";
	case VK_OBJECT_TYPE_QUERY_POOL:						return "VK_OBJECT_TYPE_QUERY_POOL";
	case VK_OBJECT_TYPE_BUFFER_VIEW:					return "VK_OBJECT_TYPE_BUFFER_VIEW";
	case VK_OBJECT_TYPE_IMAGE_VIEW:						return "VK_OBJECT_TYPE_IMAGE_VIEW";
	case VK_OBJECT_TYPE_SHADER_MODULE:					return "VK_OBJECT_TYPE_SHADER_MODULE";
	case VK_OBJECT_TYPE_PIPELINE_CACHE:					return "VK_OBJECT_TYPE_PIPELINE_CACHE";
	case VK_OBJECT_TYPE_PIPELINE_LAYOUT:				return "VK_OBJECT_TYPE_PIPELINE_LAYOUT";
	case VK_OBJECT_TYPE_RENDER_PASS:					return "VK_OBJECT_TYPE_RENDER_PASS";
	case VK_OBJECT_TYPE_PIPELINE:						return "VK_OBJECT_TYPE_PIPELINE";
	case VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT:			return "VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT";
	case VK_OBJECT_TYPE_SAMPLER:						return "VK_OBJECT_TYPE_SAMPLER";
	case VK_OBJECT_TYPE_DESCRIPTOR_POOL:				return "VK_OBJECT_TYPE_DESCRIPTOR_POOL";
	case VK_OBJECT_TYPE_DESCRIPTOR_SET:					return "VK_OBJECT_TYPE_DESCRIPTOR_SET";
	case VK_OBJECT_TYPE_FRAMEBUFFER:					return "VK_OBJECT_TYPE_FRAMEBUFFER";
	case VK_OBJECT_TYPE_COMMAND_POOL:					return "VK_OBJECT_TYPE_COMMAND_POOL";
	case VK_OBJECT_TYPE_SAMPLER_YCBCR_CONVERSION:		return "VK_OBJECT_TYPE_SAMPLER_YCBCR_CONVERSION";
	case VK_OBJECT_TYPE_DESCRIPTOR_UPDATE_TEMPLATE:		return "VK_OBJECT_TYPE_DESCRIPTOR_UPDATE_TEMPLATE";
	case VK_OBJECT_TYPE_SURFACE_KHR:					return "VK_OBJECT_TYPE_SURFACE_KHR";
	case VK_OBJECT_TYPE_SWAPCHAIN_KHR:					return "VK_OBJECT_TYPE_SWAPCHAIN_KHR";
	case VK_OBJECT_TYPE_DISPLAY_KHR:					return "VK_OBJECT_TYPE_DISPLAY_KHR";
	case VK_OBJECT_TYPE_DISPLAY_MODE_KHR:				return "VK_OBJECT_TYPE_DISPLAY_MODE_KHR";
	case VK_OBJECT_TYPE_DEBUG_REPORT_CALLBACK_EXT:		return "VK_OBJECT_TYPE_DEBUG_REPORT_CALLBACK_EXT";
#ifdef VK_NVX_device_generated_commands
	case VK_OBJECT_TYPE_OBJECT_TABLE_NVX:				return "VK_OBJECT_TYPE_OBJECT_TABLE_NVX";
	case VK_OBJECT_TYPE_INDIRECT_COMMANDS_LAYOUT_NVX:	return "VK_OBJECT_TYPE_INDIRECT_COMMANDS_LAYOUT_NVX";
#endif
	case VK_OBJECT_TYPE_DEBUG_UTILS_MESSENGER_EXT:		return "VK_OBJECT_TYPE_DEBUG_UTILS_MESSENGER_EXT";
	case VK_OBJECT_TYPE_VALIDATION_CACHE_EXT:			return "VK_OBJECT_TYPE_VALIDATION_CACHE_EXT";
#ifdef VK_NV_ray_tracing
	case VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_NV:		return "VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_NV";
#endif
#ifdef VK_KHR_acceleration_structure
	case VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR:		return "VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR";
#endif
//	case VK_OBJECT_TYPE_RANGE_SIZE:
    case VK_OBJECT_TYPE_MAX_ENUM:
		break;
	default:
		break;
	}
	return "UNKNOWNTYPE";
}
static VKAPI_ATTR VkBool32 VKAPI_CALL mydebugutilsmessagecallback(VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity, VkDebugUtilsMessageTypeFlagsEXT messageType, const VkDebugUtilsMessengerCallbackDataEXT*pCallbackData, void* pUserData)
{
	char prefix[64];
	int l = 0;	//developer level
	if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT)
	{	//spam?
		strcpy(prefix, "VERBOSE:");
		l = 2;
	}
	else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT)
	{	//generally stuff like 'object created'
		strcpy(prefix, "INFO:");
		l = 1;
	}
	else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
		strcpy(prefix, CON_WARNING"WARNING:");
	else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
		strcpy(prefix, CON_ERROR "ERROR:");

	if (messageType & VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT)
		strcat(prefix, "GENERAL");
	else
	{
		if (messageType & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT)
			strcat(prefix, "SPEC");
		if (messageType & VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT)
		{
			if (messageType & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT)
			{
				strcat(prefix, "|");
			}
			strcat(prefix,"PERF");
		}
	}
	Con_DLPrintf(l, "%s[%d] %s - %s\n", prefix, pCallbackData->messageIdNumber, pCallbackData->pMessageIdName?pCallbackData->pMessageIdName:"", pCallbackData->pMessage);

	if (pCallbackData->objectCount > 0)
	{
		uint32_t object;
		for(object = 0; object < pCallbackData->objectCount; ++object)
			Con_DLPrintf(l, "       Object[%d] - Type %s, Value %"PRIx64", Name \"%s\"\n", object,
						DebugAnnotObjectToString(pCallbackData->pObjects[object].objectType),
						pCallbackData->pObjects[object].objectHandle,
						pCallbackData->pObjects[object].pObjectName);
	}

	if (pCallbackData->cmdBufLabelCount > 0)
	{
		uint32_t label;
		for (label = 0; label < pCallbackData->cmdBufLabelCount; ++label)
			Con_DLPrintf(l, "       Label[%d] - %s { %f, %f, %f, %f}\n", label,
						pCallbackData->pCmdBufLabels[label].pLabelName,
						pCallbackData->pCmdBufLabels[label].color[0],
						pCallbackData->pCmdBufLabels[label].color[1],
						pCallbackData->pCmdBufLabels[label].color[2],
						pCallbackData->pCmdBufLabels[label].color[3]);
	}
	return false;
}
#else
#define DebugSetName(objtype,handle,name)
#endif
#ifdef VK_EXT_debug_report
static VkDebugReportCallbackEXT vk_debugcallback;
static VkBool32 VKAPI_PTR mydebugreportcallback(
				VkDebugReportFlagsEXT                       flags,
				VkDebugReportObjectTypeEXT                  objectType,
				uint64_t                                    object,
				size_t                                      location,
				int32_t                                     messageCode,
				const char*                                 pLayerPrefix,
				const char*                                 pMessage,
				void*                                       pUserData)
{
	if (flags & VK_DEBUG_REPORT_ERROR_BIT_EXT)
	{
		Con_Printf("ERR: %s: %s\n", pLayerPrefix, pMessage);
//		DOBACKTRACE();
	}
	else if (flags & VK_DEBUG_REPORT_WARNING_BIT_EXT)
	{
		if (!strncmp(pMessage, "Additional bits in Source accessMask", 36) && strstr(pMessage, "VK_IMAGE_LAYOUT_UNDEFINED"))
			return false;	//I don't give a fuck. undefined can be used to change layouts on a texture that already exists too.
		Con_Printf("WARN: %s: %s\n", pLayerPrefix, pMessage);
		DOBACKTRACE();
	}
	else if (flags & VK_DEBUG_REPORT_DEBUG_BIT_EXT)
	{
		Con_DPrintf("DBG: %s: %s\n", pLayerPrefix, pMessage);
//		DOBACKTRACE();
	}
	else if (flags & VK_DEBUG_REPORT_INFORMATION_BIT_EXT)
	{
#ifdef _WIN32
//		OutputDebugString(va("INF: %s\n", pMessage));
#else
		Con_Printf("INF: %s: %s\n", pLayerPrefix, pMessage);
//		DOBACKTRACE();
#endif
	}
	else if (flags & VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT)
	{
		Con_Printf("PERF: %s: %s\n", pLayerPrefix, pMessage);    
		DOBACKTRACE();
	}
	else
	{
		Con_Printf("OTHER: %s: %s\n", pLayerPrefix, pMessage);
		DOBACKTRACE();
	}
	return false;
}
#endif

//typeBits is some vulkan requirement thing (like textures must be device-local).
//requirements_mask are things that the engine may require (like host-visible).
//note that there is absolutely no guarentee that hardware requirements will match what the host needs.
//thus you may need to use staging.
uint32_t vk_find_memory_try(uint32_t typeBits, VkFlags requirements_mask)
{
	uint32_t i;
	for (i = 0; i < 32; i++)
	{
		if ((typeBits & 1) == 1)
		{
			if ((vk.memory_properties.memoryTypes[i].propertyFlags & requirements_mask) == requirements_mask)
				return i;
		}
		typeBits >>= 1;
	}
	return ~0u;
}
uint32_t vk_find_memory_require(uint32_t typeBits, VkFlags requirements_mask)
{
	uint32_t ret = vk_find_memory_try(typeBits, requirements_mask);
	if (ret == ~0)
		Sys_Error("Unable to find suitable vulkan memory pool\n");
	return ret;
}

void VK_DestroyVkTexture(vk_image_t *img)
{
	if (!img)
		return;
	if (img->sampler)
		VK_DestroySampler(img->sampler);
	if (img->view)
		vkDestroyImageView(vk.device, img->view, vkallocationcb);
	if (img->image)
		vkDestroyImage(vk.device, img->image, vkallocationcb);
	VK_ReleasePoolMemory(&img->mem);
}
static void VK_DestroyVkTexture_Delayed(void *w)
{
	VK_DestroyVkTexture(w);
}

static void VK_DestroySwapChain(void)
{
	uint32_t i;

#ifdef VK_PRESENTER
	VK_Presenter_Stop();	//before anything else: it uses the swapchain from its own thread.
#endif
#ifdef MULTITHREAD
	if (vk.submitcondition)
	{
		Sys_LockConditional(vk.submitcondition);
		vk.neednewswapchain = true;
		Sys_ConditionSignal(vk.submitcondition);
		Sys_UnlockConditional(vk.submitcondition);
	}
	if (vk.submitthread)
	{
		Sys_WaitOnThread(vk.submitthread);
		vk.submitthread = NULL;
	}
#endif
	while (vk.work)
	{
		Sys_LockConditional(vk.submitcondition);
		VK_Submit_DoWork();
		Sys_UnlockConditional(vk.submitcondition);
	}
	if (vk.dopresent)
		vk.dopresent(NULL);
	if (vk.device)
		vkDeviceWaitIdle(vk.device);
	/*while (vk.aquirenext < vk.aquirelast)
	{
		VkWarnAssert(vkWaitForFences(vk.device, 1, &vk.acquirefences[vk.aquirenext%ACQUIRELIMIT], VK_FALSE, UINT64_MAX));
		vk.aquirenext++;
	}*/
	VK_FencedCheck();
	while(vk.frameendjobs)
	{	//we've fully synced the gpu now, we can clean up any resources that were pending but not assigned yet.
		struct vk_frameend *job = vk.frameendjobs;
		vk.frameendjobs = job->next;
		job->FrameEnded(job+1);
		Z_Free(job);
	}

	if (vk.frame)
	{
		vk.frame->next = vk.unusedframes;
		vk.unusedframes = vk.frame;
		vk.frame = NULL;
	}

	if (vk.dopresent)
		vk.dopresent(NULL);

	//wait for it to all finish first...
	if (vk.device)
		vkDeviceWaitIdle(vk.device);
#if 0	//don't bother waiting as they're going to be destroyed anyway, and we're having a lot of fun with drivers that don't bother signalling them on teardown
	vk.acquirenext = vk.acquirelast;
#else
	//clean up our acquires so we know the driver isn't going to update anything.
	while (vk.acquirenext < vk.acquirelast)
	{
		if (vk.acquirefences[vk.acquirenext%ACQUIRELIMIT])
			VkWarnAssert(vkWaitForFences(vk.device, 1, &vk.acquirefences[vk.acquirenext%ACQUIRELIMIT], VK_FALSE, 1000000000u));	//drivers suck, especially in times of error, and especially if its nvidia's vulkan driver.
		vk.acquirenext++;
	}
#endif
	for (i = 0; i < ACQUIRELIMIT; i++)
	{
		if (vk.acquirefences[i])
			vkDestroyFence(vk.device, vk.acquirefences[i], vkallocationcb);
		vk.acquirefences[i] = VK_NULL_HANDLE;
	}

	for (i = 0; i < vk.backbuf_count + vk.skip.count; i++)
	{
		//swapchain stuff
		if (vk.backbufs[i].framebuffer)
			vkDestroyFramebuffer(vk.device, vk.backbufs[i].framebuffer, vkallocationcb);
		vk.backbufs[i].framebuffer = VK_NULL_HANDLE;
		if (vk.backbufs[i].colour.view)
			vkDestroyImageView(vk.device, vk.backbufs[i].colour.view, vkallocationcb);
		vk.backbufs[i].colour.view = VK_NULL_HANDLE;
		VK_DestroyVkTexture(&vk.backbufs[i].depth);
		VK_DestroyVkTexture(&vk.backbufs[i].mscolour);
		vkDestroySemaphore(vk.device, vk.backbufs[i].presentsemaphore, vkallocationcb);
		if (i >= vk.backbuf_count)
			VK_DestroyVkTexture(&vk.backbufs[i].colour);	//the offscreen images own their colour image (swapchain images belong to the swapchain).
	}
	VKBE_RT_Gen(&vk.hdr.draw, NULL, 0, 0, false, HDR_IMAGEFLAGS);
	vk.skip.count = 0;
	vk.skip.img = NULL;
#ifdef VK_PRESENTER
	VK_Presenter_Free();
#endif

	while(vk.unusedframes)
	{
		struct vkframe *frame = vk.unusedframes;
		vk.unusedframes = frame->next;

		VKBE_ShutdownFramePools(frame);

		vkFreeCommandBuffers(vk.device, vk.cmdpool, frame->maxcbufs, frame->cbufs);
		BZ_Free(frame->cbufs);
		if (frame->profpool)
			vkDestroyQueryPool(vk.device, frame->profpool, vkallocationcb);
		vkDestroyFence(vk.device, frame->finishedfence, vkallocationcb);
		Z_Free(frame);
	}

	if (vk.swapchain)
	{
		vkDestroySwapchainKHR(vk.device, vk.swapchain, vkallocationcb);
		vk.swapchain = VK_NULL_HANDLE;
	}

	if (vk.backbufs)
		free(vk.backbufs);
	vk.backbufs = NULL;
	vk.backbuf_count = 0;
}

static unsigned int vk_pacedimages = 2;	//VSYNC_FAST: swapchain images with the presenter thread. more adds lag, but some systems can't manage every refresh with just two.
static unsigned int vk_pacedqueue = 1;	//VSYNC_FAST with vkWaitForPresentKHR: how many frames may be waiting for the screen. more adds lag, but with just one a busy gpu can miss every other refresh.
extern float vk_displayhz;
static qboolean VK_HasPresentMode(VkPresentModeKHR mode)
{
	VkPresentModeKHR modes[16];
	uint32_t count = countof(modes);
	if (!vk.surface || vkGetPhysicalDeviceSurfacePresentModesKHR(vk.gpu, vk.surface, &count, modes) < 0)
		return false;
	while (count --> 0)
		if (modes[count] == mode)
			return true;
	return false;
}

qboolean (*vk_queryhdrscreen)(struct vkhdrscreen_s *out);
qboolean vk_queryhdrscreen_cheap;
#define VIDHDR_PERFORMANCE	1	//11-bit floats
#define VIDHDR_QUALITY		2	//16-bit floats
#ifdef __APPLE__
#define HDR_SDRWHITE	100	//macos shows 100 nits in hdr10 as bright as white is everywhere else, whatever the brightness is set to.
#else
#define HDR_SDRWHITE	203	//what bt.2408 says, and what wayland does.
#endif
#define HDR_PEAK		1000
static void VK_HDR_GetLevels(float *white, float *peak)
{
	struct vkhdrscreen_s unknown = {false}, *screen = &vk.hdr.screen;
	if (screen->known && !screen->hdr)
		screen = &unknown;	//vid_hdr_force. these would be the levels of its normal mode.
	*white = (screen->white>0)?screen->white:HDR_SDRWHITE;
	*white *= bound(0.1, vid_hdr_brightness.value, 5);
	*peak = (vid_hdr_peak.value>0)?vid_hdr_peak.value:(screen->peak>0)?screen->peak:HDR_PEAK;
	*peak = bound(50, *peak, 10000);
}
//whether to show shadows as they'd be with a 2.2 gamma.
static qboolean VK_HDR_Gamma22(void)
{
	return (vid_hdr_curve.ival>0)?vid_hdr_curve.ival>1:vk.hdr.screen.gamma22;
}
static void VK_HDR_QueryScreen(void)
{
	memset(&vk.hdr.screen, 0, sizeof(vk.hdr.screen));
	if (vk_queryhdrscreen && !vk_queryhdrscreen(&vk.hdr.screen))
		memset(&vk.hdr.screen, 0, sizeof(vk.hdr.screen));
}
static qboolean VK_HDR_ScreenOkay(void)
{
	return !vk.hdr.screen.known || vk.hdr.screen.hdr || vid_hdr_force.ival;
}
//works out if this screen can do hdr10, and how. returns the VIDHDR_ mode to use, and the swapchain's format.
static int VK_HDR_ChooseMode(const VkSurfaceFormatKHR *fmts, uint32_t numfmts, VkSurfaceFormatKHR *out)
{
	static const char *warned;
	const char *problem = NULL;
	qboolean supported = false;
	int mode;
	while (numfmts --> 0)
	{
		if (fmts[numfmts].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT && (fmts[numfmts].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || fmts[numfmts].format == VK_FORMAT_A2R10G10B10_UNORM_PACK32))
		{
			*out = fmts[numfmts];
			supported = true;
		}
	}
	VK_HDR_QueryScreen();
	vid.hdr = !supported?VIDHDR_UNSUPPORTED:VK_HDR_ScreenOkay()?VIDHDR_AVAILABLE:VIDHDR_SCREENOFF;

	if (vid_srgb.ival > 1 && !vid_hdr.ival && vid.hdr == VIDHDR_AVAILABLE)
	{	//the old way to ask for hdr. swap it over, so that the menu shows what's really going on.
		Cvar_ForceSetValue(&vid_hdr, VIDHDR_QUALITY);
		Cvar_ForceSetValue(&vid_srgb, 1);
		vid_srgb.modified = false;
	}
	vid_hdr.modified = false;
	vid_hdr_force.modified = false;

	mode = bound(0, vid_hdr.ival, VIDHDR_QUALITY);
	if (mode)
	{
		if (vid.hdr == VIDHDR_UNSUPPORTED)
			problem = "vid_hdr: this screen, desktop or graphics driver doesn't support HDR10\n";
		else if (vid.hdr == VIDHDR_SCREENOFF)
			problem = "vid_hdr: HDR isn't turned on for this screen (vid_hdr_force 1 tries it anyway)\n";
		else if (vk.swapchain && !(vid.flags & VID_SRGBAWARE))
			problem = "vid_hdr: needs a vid_restart\n";	//the textures were loaded for the wrong sort of blending.
	}
	if (problem && problem != warned)
		Con_Printf(CON_WARNING"%s", problem);
	warned = problem;
	return problem?0:mode;
}
static VkFormat VK_HDR_SceneFormat(int mode)
{
	if (mode == VIDHDR_PERFORMANCE)
	{	//blending to it isn't guarenteed.
		const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT;
		VkFormatProperties props;
		vkGetPhysicalDeviceFormatProperties(vk.gpu, VK_FORMAT_B10G11R11_UFLOAT_PACK32, &props);
		if ((props.optimalTilingFeatures & need) == need)
			return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
		Con_Printf("vid_hdr: this GPU can't draw with 11-bit color, using 16-bit\n");
	}
	return VK_FORMAT_R16G16B16A16_SFLOAT;
}
//whether most of this map's textures were replaced with bigger ones, rather than being the originals.
static qboolean VK_HDR_HasHDTextures(void)
{
	model_t *w = cl.worldmodel;
	int i, hd = 0, total = 0;
	if (!w || w->loadstate != MLS_LOADED || !w->textures)
		return false;
	for (i = 0; i < w->numtextures; i++)
	{
		texture_t *t = w->textures[i];
		image_t *img = (t && t->shader && t->shader->numdefaulttextures >= 0 && t->shader->defaulttextures)?t->shader->defaulttextures->base:NULL;
		if (!img || img->status != TEX_LOADED || !t->srcwidth)
			continue;
		total++;
		if (img->width > (int)t->srcwidth)
			hd++;
	}
	return hd*2 > total;
}
//works out what vid_hdr_color does to the next frame.
static void VK_HDR_UpdateColor(void)
{
	qboolean on = vk.hdr.mode && (vid_hdr_color.ival > 1 || (vid_hdr_color.ival == 1 && VK_HDR_HasHDTextures()));
	vk.hdr.deepen = on?bound(0, vid_hdr_color_strength.value, 2):0;
	vk.hdr.glow = on?2*bound(0, vid_hdr_color_glow.value, 2):0;
}
//tells the screen how bright our picture gets, so that it doesn't have to guess (and then darken everything to make room for 10000 nits).
static void VK_HDR_SendMetadata(void)
{
	VkHdrMetadataEXT md = {VK_STRUCTURE_TYPE_HDR_METADATA_EXT};
	float white, peak;
	if (!vk.ext_hdr_metadata || !vkSetHdrMetadataEXT)
		return;
	VK_HDR_GetLevels(&white, &peak);
	md.displayPrimaryRed.x		= 0.708;	md.displayPrimaryRed.y		= 0.292;
	md.displayPrimaryGreen.x	= 0.170;	md.displayPrimaryGreen.y	= 0.797;
	md.displayPrimaryBlue.x		= 0.131;	md.displayPrimaryBlue.y		= 0.046;
	md.whitePoint.x				= 0.3127;	md.whitePoint.y				= 0.3290;
	md.maxLuminance = peak;
	md.minLuminance = 0.001;
	md.maxContentLightLevel = peak;
	md.maxFrameAverageLightLevel = min(white, peak);
	vkSetHdrMetadataEXT(vk.device, 1, &vk.swapchain, &md);
}
//is the screen still doing what it was when the swapchain was made?
static void VK_HDR_CheckScreen(void)
{
	struct vkhdrscreen_s old = vk.hdr.screen;
	qboolean wasokay = VK_HDR_ScreenOkay();
	double now;
	if (!vk.khr_swapchain || !vk_queryhdrscreen || !vk_queryhdrscreen_cheap || vid.hdr == VIDHDR_UNSUPPORTED)
		return;
	now = Sys_DoubleTime();
	if (now < vk.hdr.nextpoll)
		return;
	vk.hdr.nextpoll = now + 0.2;
	VK_HDR_QueryScreen();
	if (VK_HDR_ScreenOkay() != wasokay)
	{
		vid.hdr = VK_HDR_ScreenOkay()?VIDHDR_AVAILABLE:VIDHDR_SCREENOFF;
		if (vid_hdr.ival)
			vk.neednewswapchain = true;
	}
	else if (vk.hdr.mode && vk.ext_hdr_metadata && fabs(old.peak - vk.hdr.screen.peak) > 1)
		vk.neednewswapchain = true;	//for the metadata
}

static qboolean VK_CreateSwapChain(void)
{
	qboolean reloadshaders = false;
	VkSurfaceFormatKHR hdrformat = {VK_FORMAT_UNDEFINED};
	VkFormat finalformat, oldfinalformat = vk.hdr.format;
	int wantsrgb;
	uint32_t fmtcount;
	VkSurfaceFormatKHR *surffmts;
	uint32_t presentmodes;
	VkPresentModeKHR *presentmode;
	VkSurfaceCapabilitiesKHR surfcaps;
	VkSwapchainCreateInfoKHR swapinfo = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
	uint32_t i, curpri, preaquirecount;
#ifdef VK_PRESENTER
	qboolean havepresenter = false;
#endif
	VkSwapchainKHR newvkswapchain;
	VkImage *images;
	VkDeviceMemory *memories;
	VkImageView attachments[3];
	VkFramebufferCreateInfo fb_info = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
	VkSampleCountFlagBits oldms;
	uint32_t rpassflags = 0;
	VkResult err;

	VkFormat oldformat = vk.backbufformat;
	VkFormat olddepthformat = vk.depthformat;

	vk.dopresent(NULL);	//make sure they're all pushed through.


	vid_vsync.modified = false;
	vid_triplebuffer.modified = false;
	vid_srgb.modified = false;
	vk_submissionthread.modified = false;
	vk_waitfence.modified = false;
	vid_multisample.modified = false;

	vk.triplebuffer = vid_triplebuffer.ival;
	vk.vsync = vid_vsync.ival;
	wantsrgb = min(vid_srgb.ival, 1);	//(2+ used to ask for hdr)

	if (!vk.khr_swapchain)
	{	//headless
		if (vk.swapchain || vk.backbuf_count)
			VK_DestroySwapChain();
		vk.hdr.mode = 0;
		vid.hdr = VIDHDR_UNSUPPORTED;

		vk.backbufformat = ((vid.flags&VID_SRGBAWARE)||vid_srgb.ival)?VK_FORMAT_B8G8R8A8_SRGB:VK_FORMAT_B8G8R8A8_UNORM;
		vk.backbuf_count = 4;

		swapinfo.imageExtent.width = vid.pixelwidth;
		swapinfo.imageExtent.height = vid.pixelheight;

		images = malloc(sizeof(VkImage)*vk.backbuf_count);
		memset(images, 0, sizeof(VkImage)*vk.backbuf_count);
		memories = malloc(sizeof(VkDeviceMemory)*vk.backbuf_count);
		memset(memories, 0, sizeof(VkDeviceMemory)*vk.backbuf_count);

		vk.acquirelast = vk.acquirenext = 0;
		for (i = 0; i < ACQUIRELIMIT; i++)
		{
			if (1)
			{
				VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
				fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
				VkAssert(vkCreateFence(vk.device,&fci,vkallocationcb,&vk.acquirefences[i]));
				vk.acquiresemaphores[i] = VK_NULL_HANDLE;
			}
			else
			{
				VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
				VkAssert(vkCreateSemaphore(vk.device, &sci, vkallocationcb, &vk.acquiresemaphores[i]));
				DebugSetName(VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)vk.acquiresemaphores[i], "vk.acquiresemaphores");
				vk.acquirefences[i] = VK_NULL_HANDLE;
			}

			vk.acquirebufferidx[vk.acquirelast%ACQUIRELIMIT] = vk.acquirelast%vk.backbuf_count;
			vk.acquirelast++;
		}

		for (i = 0; i < vk.backbuf_count; i++)
		{
			VkMemoryRequirements mem_reqs;
			VkMemoryAllocateInfo memAllocInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
			VkMemoryDedicatedAllocateInfoKHR khr_mdai = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO_KHR};
			VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};

			ici.flags = 0;
			ici.imageType = VK_IMAGE_TYPE_2D;
			ici.format = vk.backbufformat;
			ici.extent.width = vid.pixelwidth;
			ici.extent.height = vid.pixelheight;
			ici.extent.depth = 1;
			ici.mipLevels = 1;
			ici.arrayLayers = 1;
			ici.samples = VK_SAMPLE_COUNT_1_BIT;
			ici.tiling = VK_IMAGE_TILING_OPTIMAL;
			ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
			ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
			ici.queueFamilyIndexCount = 0;
			ici.pQueueFamilyIndices = NULL;
			ici.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

			VkAssert(vkCreateImage(vk.device, &ici, vkallocationcb, &images[i]));
			DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)images[i], "backbuffer");

			vkGetImageMemoryRequirements(vk.device, images[i], &mem_reqs);

			memAllocInfo.allocationSize = mem_reqs.size;
			memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
			if (memAllocInfo.memoryTypeIndex == ~0)
				memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
			if (memAllocInfo.memoryTypeIndex == ~0)
				memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
			if (memAllocInfo.memoryTypeIndex == ~0)
				memAllocInfo.memoryTypeIndex = vk_find_memory_require(mem_reqs.memoryTypeBits, 0);

			if (vk.khr_dedicated_allocation)
			{
				khr_mdai.pNext = memAllocInfo.pNext;
				khr_mdai.image = images[i];
				memAllocInfo.pNext = &khr_mdai;
			}

			VkAssert(vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &memories[i]));
			DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)memories[i], "VK_CreateSwapChain");
			VkAssert(vkBindImageMemory(vk.device, images[i], memories[i], 0));
		}
	}
	else
	{	//using vulkan's presentation engine.
		int BOOST_UNORM, BOOST_SNORM, BOOST_SRGB, BOOST_UFLOAT, BOOST_SFLOAT;

		int hdrmode;

		VkAssert(vkGetPhysicalDeviceSurfaceFormatsKHR(vk.gpu, vk.surface, &fmtcount, NULL));
		surffmts = malloc(sizeof(VkSurfaceFormatKHR)*fmtcount);
		VkAssert(vkGetPhysicalDeviceSurfaceFormatsKHR(vk.gpu, vk.surface, &fmtcount, surffmts));

		hdrmode = VK_HDR_ChooseMode(surffmts, fmtcount, &hdrformat);
		if (hdrmode && !vid_srgb.ival)
			vk.hdr.forcedsrgb = true;
		wantsrgb = min(vid_srgb.ival, 1);
		if (!wantsrgb && vk.hdr.forcedsrgb && (vid.flags & VID_SRGBAWARE))
			wantsrgb = 1;

		if (wantsrgb)
		{
			BOOST_UNORM		= 0;
			BOOST_SNORM		= 0;
			BOOST_SRGB		= 256;
			BOOST_UFLOAT	= 128;
			BOOST_SFLOAT	= 128;
		}
		else
		{
			BOOST_UNORM		= 256;
			BOOST_SNORM		= 256;
			BOOST_SRGB		= 0;
			BOOST_UFLOAT	= 128;
			BOOST_SFLOAT	= 128;
		}

		VkAssert(vkGetPhysicalDeviceSurfacePresentModesKHR(vk.gpu, vk.surface, &presentmodes, NULL));
		presentmode = malloc(sizeof(VkPresentModeKHR)*presentmodes);
		VkAssert(vkGetPhysicalDeviceSurfacePresentModesKHR(vk.gpu, vk.surface, &presentmodes, presentmode));

		vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.gpu, vk.surface, &surfcaps);

		swapinfo.surface = vk.surface;
		swapinfo.minImageCount = surfcaps.minImageCount+vk.triplebuffer;
		if (swapinfo.minImageCount > surfcaps.maxImageCount)
			swapinfo.minImageCount = surfcaps.maxImageCount;
		if (swapinfo.minImageCount < surfcaps.minImageCount)
			swapinfo.minImageCount = surfcaps.minImageCount;

		//VSYNC_FAST never makes the game wait, and shows one of its newer frames at each refresh.
		//use the presenter thread with an ordinary vsynced swapchain, so we can choose the frame that keeps movement even.
		//its queue must be kept short, or it'd be showing old frames. if we can't, mailbox always has the newest frame (which isn't as even).
		vk.skip.paced = false;
		vk.skip.matched = false;
		vk.skip.presentwait = false;
		if (VSYNC_ISFAST(vk.vsync))
		{
#if defined(VK_PRESENTER) && defined(VK_KHR_present_wait)
			vk.skip.presentwait = (vk.khr_present_wait || VK_HasPresentWait2()) && vk.skip.queuenum != ~0u && qvkWaitSemaphores;
			if (vk.skip.presentwait && vk.khr_present_wait2)
				swapinfo.flags |= VKPRESENT2_SWAPCHAIN_FLAGS;
#endif
#ifdef VK_PRESENTER
			//without a queue of its own, the presenter must never block with the game's.
			havepresenter = vk.skip.queuenum != ~0u && qvkWaitSemaphores && (!vk.skip.shared || vk.skip.presentwait);
			//(matching can't work with mailbox, so it's worth a longer queue)
			vk.skip.matched = vk.vsync == VSYNC_MATCHED && havepresenter;
			if (vk.skip.shared)
				vk_pacedqueue = max(vk_pacedqueue, 2);	//our copies have to wait for the game's own rendering.
#endif
			if (vk.vsync == VSYNC_MATCHED && !vk.skip.matched)
				Con_Printf(CON_WARNING"vid_vsync %i: frame matching isn't supported here, using %i\n", vk.vsync, VSYNC_FAST);
			if (!vk.skip.presentwait && !vk.skip.matched && VK_HasPresentMode(VK_PRESENT_MODE_MAILBOX_KHR))
			{	//needs one on screen, one waiting, and one to draw to.
				swapinfo.minImageCount = max(swapinfo.minImageCount, max(3, surfcaps.minImageCount+1));
				if (surfcaps.maxImageCount && swapinfo.minImageCount > surfcaps.maxImageCount)
					swapinfo.minImageCount = surfcaps.maxImageCount;
			}
#ifdef VK_PRESENTER
			else if (havepresenter)
			{
				vk.skip.paced = true;
				swapinfo.minImageCount = max(surfcaps.minImageCount, vk.skip.presentwait?vk_pacedqueue+2:vk_pacedimages);
				if (surfcaps.maxImageCount && swapinfo.minImageCount > surfcaps.maxImageCount)
					swapinfo.minImageCount = surfcaps.maxImageCount;
			}
#endif
			else
				Con_Printf(CON_WARNING"vid_vsync %i: not supported here, using normal vsync\n", vk.vsync);
		}

		vk.scaledextent = false;
		// With offscreen rendering, the size is not known at first
		if (surfcaps.currentExtent.width == UINT32_MAX && surfcaps.currentExtent.height == UINT32_MAX)
		{
			swapinfo.imageExtent.width = bound(surfcaps.minImageExtent.width, vid.pixelwidth, surfcaps.maxImageExtent.width);
			swapinfo.imageExtent.height = bound(surfcaps.minImageExtent.height, vid.pixelheight, surfcaps.maxImageExtent.height);
		}
		else
		{
			swapinfo.imageExtent.width = surfcaps.currentExtent.width;
			swapinfo.imageExtent.height = surfcaps.currentExtent.height;

			//MoltenVK accepts a smaller swapchain than its window and the CAMetalLayer stretches it to fit (kCAGravityResize),
			//so a lower fullscreen resolution doesn't need a display mode switch.
			if (vk.khr_portability_subset && vk_scaledwidth && vk_scaledheight &&
				vk_scaledwidth <= surfcaps.currentExtent.width && vk_scaledheight <= surfcaps.currentExtent.height &&
				(vk_scaledwidth < surfcaps.currentExtent.width || vk_scaledheight < surfcaps.currentExtent.height))
			{
				swapinfo.imageExtent.width = bound(surfcaps.minImageExtent.width, vk_scaledwidth, surfcaps.maxImageExtent.width);
				swapinfo.imageExtent.height = bound(surfcaps.minImageExtent.height, vk_scaledheight, surfcaps.maxImageExtent.height);
				vk.scaledextent = true;	//(MoltenVK will report every acquire/present as suboptimal from now on)
				Con_DPrintf("Vulkan: rendering %u*%u, scaled to fill %u*%u\n", swapinfo.imageExtent.width, swapinfo.imageExtent.height, surfcaps.currentExtent.width, surfcaps.currentExtent.height);
			}
		}

		swapinfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		if (vk.skip.paced || (vk_presentskip.ival && !vk.vsync))
			swapinfo.imageUsage |= surfcaps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT;	//the presenter thread copies to it.
		swapinfo.preTransform = surfcaps.currentTransform;//VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
		if (surfcaps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
			swapinfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
		else if (surfcaps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR)
		{
			swapinfo.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
			Con_Printf(CON_WARNING"Vulkan swapchain using composite alpha premultiplied\n");
		}
		else if (surfcaps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR)
		{
			swapinfo.compositeAlpha = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
			Con_Printf(CON_WARNING"Vulkan swapchain using composite alpha postmultiplied\n");
		}
		else
		{
			swapinfo.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;	//erk?
			Con_Printf(CON_WARNING"composite alpha inherit\n");
		}
		swapinfo.imageArrayLayers = /*(r_stereo_method.ival==1)?2:*/1;
		swapinfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
		swapinfo.queueFamilyIndexCount = 0;
		swapinfo.pQueueFamilyIndices = NULL;
		swapinfo.clipped = vid_isfullscreen?VK_FALSE:VK_TRUE;	//allow fragment shaders to be skipped on parts that are obscured by another window. screenshots might get weird, so use proper captures if required/automagic.

		swapinfo.presentMode = VK_PRESENT_MODE_FIFO_KHR;	//support is guarenteed by spec, in theory.
		for (i = 0, curpri = 0; i < presentmodes; i++)
		{
			uint32_t priority = 0;
			if (VSYNC_ISFAST(vk.vsync))
				priority = (presentmode[i] == VK_PRESENT_MODE_MAILBOX_KHR && !vk.skip.paced)?2:((presentmode[i] == VK_PRESENT_MODE_FIFO_KHR)?1:0);
			else switch(presentmode[i])
			{
			default://ignore it if we don't know it.
				break;
				//this is awkward. normally we use vsync<0 to allow tearing-with-vsync, but that leaves us with a problem as far as what 0 should signify - tearing or not.
				//if we're using mailbox then we could instead discard the command buffers and skip rendering of the actual scenes.
				//we could have our submission thread wait some time period after the last vswap (ie: before the next) before submitting the command.
				//this could reduce gpu load at higher resolutions without lying too much about cpu usage...
			case VK_PRESENT_MODE_IMMEDIATE_KHR:
				priority = (vk.vsync?0:2) + 2;	//for most quake players, latency trumps tearing.
				break;
			case VK_PRESENT_MODE_MAILBOX_KHR:
				priority = (vk.vsync?0:2) + 1;
				break;
			case VK_PRESENT_MODE_FIFO_KHR:
				priority = (vk.vsync?2:0) + 1;
				break;
			case VK_PRESENT_MODE_FIFO_RELAXED_KHR:
				priority = (vk.vsync?2:0) + 2;	//strict vsync results in weird juddering if rtlights etc caues framerates to drop below the refreshrate. and nvidia just suck with vsync, so I'm not taking any chances.
				break;
			}
			if (priority > curpri)
			{
				curpri = priority;
				swapinfo.presentMode = presentmode[i];
			}
		}

		if (!vk.vsync && swapinfo.presentMode != VK_PRESENT_MODE_IMMEDIATE_KHR)
			if (!vk.swapchain)	//only warn on vid_restart, otherwise its annoying when resizing.
				Con_Printf("Warning: vulkan graphics driver does not support VK_PRESENT_MODE_IMMEDIATE_KHR.\n");

		vk.srgbcapable = false;
		swapinfo.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
		swapinfo.imageFormat = VK_FORMAT_UNDEFINED;
		for (i = 0, curpri = 0; i < fmtcount; i++)
		{
			uint32_t priority = 0;

			switch(surffmts[i].format)
			{
			case VK_FORMAT_B8G8R8A8_UNORM:
			case VK_FORMAT_R8G8B8A8_UNORM:
			case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
				priority = ((vid_bpp.ival>=24)?24:11)+BOOST_UNORM;
				break;
			case VK_FORMAT_B8G8R8A8_SNORM:
			case VK_FORMAT_R8G8B8A8_SNORM:
			case VK_FORMAT_A8B8G8R8_SNORM_PACK32:
				priority = ((vid_bpp.ival>=21)?21:2)+BOOST_SNORM;
				break;
			case VK_FORMAT_B8G8R8A8_SRGB:
			case VK_FORMAT_R8G8B8A8_SRGB:
			case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
				priority = ((vid_bpp.ival>=24)?24:11)+BOOST_SRGB;
				vk.srgbcapable = true;
				break;
			case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
			case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
				priority = ((vid_bpp.ival==30)?30:10)+BOOST_UNORM;
				break;

			case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
				priority = ((vid_bpp.ival==32)?32:11)+BOOST_UFLOAT;
				break;
			case VK_FORMAT_R16G16B16A16_SFLOAT:	//16bit per-channel formats
				priority = ((vid_bpp.ival>=48)?48:9)+BOOST_SFLOAT;
				break;
			case VK_FORMAT_R16G16B16A16_UNORM:
				priority = ((vid_bpp.ival>=48)?48:9)+BOOST_UNORM;
				break;
			case VK_FORMAT_R16G16B16A16_SNORM:
				priority = ((vid_bpp.ival>=48)?48:9)+BOOST_SFLOAT;
				break;
			case VK_FORMAT_R32G32B32A32_SFLOAT:	//32bit per-channel formats
				priority = ((vid_bpp.ival>=47)?96:8)+BOOST_SFLOAT;
				break;

			case VK_FORMAT_B5G6R5_UNORM_PACK16:
			case VK_FORMAT_R5G6B5_UNORM_PACK16:
				priority = 16+BOOST_UNORM;
				break;
			case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
			case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
				priority = 12+BOOST_UNORM;
				break;
			case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
			case VK_FORMAT_R5G5B5A1_UNORM_PACK16:
			case VK_FORMAT_B5G5R5A1_UNORM_PACK16:
				priority = 15+BOOST_UNORM;
				break;

			default:	//no idea, use as lowest priority.
				priority = 1;
				break;
			}

			//always favour colour spaces we actually understand. (this used to be &&'d together, which can never be true,
			//so the colour space was ignored and with compositors that expose colour management (eg: kde 6)
			//we could end up on a bt709/p3/passthrough colour space, making everything look washed out or off.)
			if (surffmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)		//sRGB
				priority += 1024;

			if (priority > curpri)
			{
				curpri = priority;
				swapinfo.imageColorSpace = surffmts[i].colorSpace;
				swapinfo.imageFormat = surffmts[i].format;
			}
		}

		if (swapinfo.imageFormat == VK_FORMAT_UNDEFINED)
		{	//if we found this format then it means the drivers don't really give a damn. pick a real format.
			if (wantsrgb)
				swapinfo.imageFormat = VK_FORMAT_R8G8B8A8_SRGB;
			else
				swapinfo.imageFormat = VK_FORMAT_R8G8B8A8_UNORM;
		}

		vk.hdr.mode = hdrmode;
		if (vk.hdr.mode)
		{
			swapinfo.imageColorSpace = hdrformat.colorSpace;
			swapinfo.imageFormat = hdrformat.format;
			vk.hdr.format = swapinfo.imageFormat;
			vk.backbufformat = VK_HDR_SceneFormat(vk.hdr.mode);
		}
		else
		{
			vk.hdr.format = VK_FORMAT_UNDEFINED;
			vk.backbufformat = swapinfo.imageFormat;
		}

		Con_DPrintf("Vulkan swapchain format %i, color space %i\n", swapinfo.imageFormat, swapinfo.imageColorSpace);
		if (vk.backbufformat != oldformat || vk.hdr.format != oldfinalformat)
		{
			VK_DestroyRenderPasses();
			if (oldformat != VK_FORMAT_UNDEFINED)
			{	//some things copy what's been drawn, and need it to still be in the same format.
				VKBE_WaterShutdown();
				VKBE_RT_Gen_Cube(&vk_rt_cubemap, 0, false);
			}
			reloadshaders = true;
		}

		//VK_COLORSPACE_SRGB_NONLINEAR means the presentation engine will interpret the image as SRGB whether its a UNORM or SRGB format or not.
		//an SRGB format JUST means rendering converts linear->srgb and does not apply to the presentation engine.
		vid.flags &= ~VID_SRGB_FB;
		if (vk.hdr.mode || swapinfo.imageColorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)
			vid.flags |= VID_SRGB_FB_LINEAR;
		else
		{
			switch(vk.backbufformat)
			{
			case VK_FORMAT_R8G8B8_SRGB:
			case VK_FORMAT_B8G8R8_SRGB:
			case VK_FORMAT_B8G8R8A8_SRGB:
			case VK_FORMAT_R8G8B8A8_SRGB:
			case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
				vid.flags |= VID_SRGB_FB_LINEAR;
				break;
			default:
				break;	//non-srgb (or compressed)
			}
		}

		free(presentmode);
		free(surffmts);

		if (vid_isfullscreen)	//nvidia really doesn't like this. its fine when windowed though.
			VK_DestroySwapChain();
		swapinfo.oldSwapchain = vk.swapchain;

		newvkswapchain = VK_NULL_HANDLE;
		err = vkCreateSwapchainKHR(vk.device, &swapinfo, vkallocationcb, &newvkswapchain);
		switch(err)
		{
		case VK_SUCCESS:
			break;
		default:
			Sys_Error("vkCreateSwapchainKHR returned undocumented error!\n");
		case VK_ERROR_OUT_OF_HOST_MEMORY:
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
        case VK_ERROR_DEVICE_LOST:
        case VK_ERROR_SURFACE_LOST_KHR:
        case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR:
        case VK_ERROR_INITIALIZATION_FAILED:
			if (swapinfo.oldSwapchain)
				Con_Printf(CON_WARNING"vkCreateSwapchainKHR(%u * %u) failed with error %s\n", swapinfo.imageExtent.width, swapinfo.imageExtent.height, VK_VKErrorToString(err));
			else
				Sys_Error("vkCreateSwapchainKHR(%u * %u) failed with error %s\n", swapinfo.imageExtent.width, swapinfo.imageExtent.height, VK_VKErrorToString(err));
			VK_DestroySwapChain();
			return false;
        }
		if (!newvkswapchain)
			return false;
		if (vk.swapchain)
		{
			VK_DestroySwapChain();
		}
		vk.swapchain = newvkswapchain;
		if (vk.hdr.mode)
			VK_HDR_SendMetadata();

		VkAssert(vkGetSwapchainImagesKHR(vk.device, vk.swapchain, &vk.backbuf_count, NULL));
		images = malloc(sizeof(VkImage)*vk.backbuf_count);
		memories = NULL;
		VkAssert(vkGetSwapchainImagesKHR(vk.device, vk.swapchain, &vk.backbuf_count, images));

		//vk_presentskip: the presenter thread does all acquiring+presenting, the game only renders offscreen.
		vk.skip.count = 0;
#ifdef VK_PRESENTER
		if (vk.skip.paced || (vk_presentskip.ival && !vk.vsync && vk.skip.queuenum != ~0u && !vk.skip.shared && qvkWaitSemaphores))
			vk.skip.count = vk.skip.paced?VK_SKIPIMAGES:3;
#endif

		vk.acquirelast = vk.acquirenext = 0;
		for (i = 0; i < ACQUIRELIMIT; i++)
		{
			if (vk_waitfence.ival || !*vk_waitfence.string)
			{
				VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
				VkAssert(vkCreateFence(vk.device,&fci,vkallocationcb,&vk.acquirefences[i]));
				vk.acquiresemaphores[i] = VK_NULL_HANDLE;
			}
			else
			{
				VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
				VkAssert(vkCreateSemaphore(vk.device, &sci, vkallocationcb, &vk.acquiresemaphores[i]));
				DebugSetName(VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)vk.acquiresemaphores[i], "vk.acquiresemaphores");
				vk.acquirefences[i] = VK_NULL_HANDLE;
			}
		}
		if (!vk_submissionthread.value && *vk_submissionthread.string)
			preaquirecount = 1;	//no real point asking for more.
		else
			preaquirecount = vk.backbuf_count;
		/*-1 to hide any weird thread issues*/
		while (!vk.skip.count && vk.acquirelast < ACQUIRELIMIT-1 && vk.acquirelast < preaquirecount && vk.acquirelast <= vk.backbuf_count-surfcaps.minImageCount)
		{
			VkAssert(vkAcquireNextImageKHR(vk.device, vk.swapchain, UINT64_MAX, vk.acquiresemaphores[vk.acquirelast%ACQUIRELIMIT], vk.acquirefences[vk.acquirelast%ACQUIRELIMIT], &vk.acquirebufferidx[vk.acquirelast%ACQUIRELIMIT]));
			vk.acquirelast++;
		}
	}

	finalformat = vk.hdr.mode?vk.hdr.format:vk.backbufformat;	//what gets presented
	oldms = vk.multisamplebits;

	vk.multisamplebits = VK_SAMPLE_COUNT_1_BIT;
	if (vid_multisample.ival>1)
	{
		VkSampleCountFlags fl = vk.limits.framebufferColorSampleCounts & vk.limits.framebufferDepthSampleCounts;
//		Con_Printf("Warning: vulkan multisample does not work with rtlights or render targets etc etc\n");
		for (i = 1; i < 30; i++)
			if ((fl & (1<<i)) && (1<<i) <= vid_multisample.ival)
				vk.multisamplebits = (1<<i);
	}

	rpassflags = RP_PRESENTABLE;

	//destroy+recreate the renderpass if something changed that prevents them being compatible (this also requires rebuilding all the pipelines too, which sucks).
	if (oldms != vk.multisamplebits || oldformat != vk.backbufformat || olddepthformat != vk.depthformat)
	{
		VK_DestroyRenderPasses();
		reloadshaders = true;
	}

	if (reloadshaders)
	{
		Shader_NeedReload(true);
		Shader_DoReload();
	}

	attachments[0] = VK_NULL_HANDLE;	//colour
	attachments[1] = VK_NULL_HANDLE;	//depth
	attachments[2] = VK_NULL_HANDLE;	//mscolour

	if (rpassflags & RP_MULTISAMPLE)
		fb_info.attachmentCount = 3;
	else
	{
		rpassflags &= ~RP_PRESENTABLE;
		fb_info.attachmentCount = 2;
	}
	if (vk.hdr.mode)
	{	//the game draws to this instead.
		vk.hdr.draw.rpassflags = 0;
		VKBE_RT_Gen(&vk.hdr.draw, NULL, swapinfo.imageExtent.width, swapinfo.imageExtent.height, false, HDR_IMAGEFLAGS);
		vk.hdr.draw.firstuse = true;
		vk.hdr.draw.colour.width = swapinfo.imageExtent.width;	//rt_gen only fills in q_colour's.
		vk.hdr.draw.colour.height = swapinfo.imageExtent.height;
		rpassflags |= RP_OUTPUT;
	}
	fb_info.renderPass = VK_GetRenderPass(RP_FULLCLEAR|rpassflags);
	fb_info.pAttachments = attachments;
	fb_info.width = swapinfo.imageExtent.width;
	fb_info.height = swapinfo.imageExtent.height;
	fb_info.layers = 1;


	//frames leave the offscreen images in whatever layout the main render pass ends in.
	vk.skip.srclayout = (rpassflags & RP_PRESENTABLE)?VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	vk.skip.img = NULL;
	vk.backbufs = malloc(sizeof(*vk.backbufs)*(vk.backbuf_count+VK_SKIPIMAGES));
	memset(vk.backbufs, 0, sizeof(*vk.backbufs)*(vk.backbuf_count+VK_SKIPIMAGES));
	for (i = 0; i < vk.backbuf_count + vk.skip.count; i++)
	{
		VkImageViewCreateInfo ivci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};

		if (i >= vk.backbuf_count)
		{	//vk_presentskip: our own offscreen image in place of a swapchain image.
			VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
			ici.imageType = VK_IMAGE_TYPE_2D;
			ici.format = finalformat;
			ici.extent.width = swapinfo.imageExtent.width;
			ici.extent.height = swapinfo.imageExtent.height;
			ici.extent.depth = 1;
			ici.mipLevels = 1;
			ici.arrayLayers = 1;
			ici.samples = VK_SAMPLE_COUNT_1_BIT;
			ici.tiling = VK_IMAGE_TILING_OPTIMAL;
			ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
			ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
			ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			if (vk.skip.queuefam != vk.queuefam[0])
			{	//the presenter reads it from another queue family.
				uint32_t fams[2] = {vk.queuefam[0], vk.skip.queuefam};
				ici.sharingMode = VK_SHARING_MODE_CONCURRENT;
				ici.queueFamilyIndexCount = 2;
				ici.pQueueFamilyIndices = fams;
				VkAssert(vkCreateImage(vk.device, &ici, vkallocationcb, &vk.backbufs[i].colour.image));
			}
			else
				VkAssert(vkCreateImage(vk.device, &ici, vkallocationcb, &vk.backbufs[i].colour.image));
			DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)vk.backbufs[i].colour.image, "backbuffer (skipped presents)");
			VK_AllocateBindImageMemory(&vk.backbufs[i].colour, true);
			if (i == vk.backbuf_count)
				vk.skip.img = &vk.backbufs[i];
		}
		else
		{
			vk.backbufs[i].colour.image = images[i];
			DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)vk.backbufs[i].colour.image, "backbuffer");
		}

		ivci.format = finalformat;
//		ivci.components.r = VK_COMPONENT_SWIZZLE_R;
//		ivci.components.g = VK_COMPONENT_SWIZZLE_G;
//		ivci.components.b = VK_COMPONENT_SWIZZLE_B;
//		ivci.components.a = VK_COMPONENT_SWIZZLE_A;
		ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		ivci.subresourceRange.baseMipLevel = 0;
		ivci.subresourceRange.levelCount = 1;
		ivci.subresourceRange.baseArrayLayer = 0;
		ivci.subresourceRange.layerCount = 1;
		ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		ivci.flags = 0;
		ivci.image = vk.backbufs[i].colour.image;
		if (memories && i < vk.backbuf_count)
			vk.backbufs[i].colour.mem.memory = memories[i];
		vk.backbufs[i].colour.width = swapinfo.imageExtent.width;
		vk.backbufs[i].colour.height = swapinfo.imageExtent.height;
		VkAssert(vkCreateImageView(vk.device, &ivci, vkallocationcb, &vk.backbufs[i].colour.view));

		vk.backbufs[i].firstuse = true;
		vk.backbufs[i].rpassflags = rpassflags;

		//create the depth buffer texture. possibly multisampled.
		if (vk.hdr.mode)
			attachments[1] = vk.hdr.draw.depth.view;	//not used by then, but every pass has one.
		else
		{
			//depth image
			{
				VkImageCreateInfo depthinfo = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
				depthinfo.flags = 0;
				depthinfo.imageType = VK_IMAGE_TYPE_2D;
				depthinfo.format = vk.depthformat;
				depthinfo.extent.width = swapinfo.imageExtent.width;
				depthinfo.extent.height = swapinfo.imageExtent.height;
				depthinfo.extent.depth = 1;
				depthinfo.mipLevels = 1;
				depthinfo.arrayLayers = 1;
				depthinfo.samples = (rpassflags & RP_MULTISAMPLE)?vk.multisamplebits:VK_SAMPLE_COUNT_1_BIT;
				depthinfo.tiling = VK_IMAGE_TILING_OPTIMAL;
				depthinfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|((depthinfo.samples==VK_SAMPLE_COUNT_1_BIT)?VK_IMAGE_USAGE_TRANSFER_SRC_BIT:0);	//(r_waterstyle 7 copies it)
				depthinfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
				depthinfo.queueFamilyIndexCount = 0;
				depthinfo.pQueueFamilyIndices = NULL;
				depthinfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
				VkAssert(vkCreateImage(vk.device, &depthinfo, vkallocationcb, &vk.backbufs[i].depth.image));
				DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)vk.backbufs[i].depth.image, "backbuffer depth");
			}

			//depth memory
			VK_AllocateBindImageMemory(&vk.backbufs[i].depth, true);

			//depth view
			{
				VkImageViewCreateInfo depthviewinfo = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
				depthviewinfo.format = vk.depthformat;
				depthviewinfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
				depthviewinfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
				depthviewinfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
				depthviewinfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
				depthviewinfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;//|VK_IMAGE_ASPECT_STENCIL_BIT;
				depthviewinfo.subresourceRange.baseMipLevel = 0;
				depthviewinfo.subresourceRange.levelCount = 1;
				depthviewinfo.subresourceRange.baseArrayLayer = 0;
				depthviewinfo.subresourceRange.layerCount = 1;
				depthviewinfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
				depthviewinfo.flags = 0;
				depthviewinfo.image = vk.backbufs[i].depth.image;
				VkAssert(vkCreateImageView(vk.device, &depthviewinfo, vkallocationcb, &vk.backbufs[i].depth.view));
				attachments[1] = vk.backbufs[i].depth.view;
			}
		}

		//if we're using multisampling, create the intermediate multisample texture that we're actually going to render to.
		if (rpassflags & RP_MULTISAMPLE)
		{
			//mscolour image
			{
				VkImageCreateInfo mscolourinfo = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
				mscolourinfo.flags = 0;
				mscolourinfo.imageType = VK_IMAGE_TYPE_2D;
				mscolourinfo.format = vk.backbufformat;
				mscolourinfo.extent.width = swapinfo.imageExtent.width;
				mscolourinfo.extent.height = swapinfo.imageExtent.height;
				mscolourinfo.extent.depth = 1;
				mscolourinfo.mipLevels = 1;
				mscolourinfo.arrayLayers = 1;
				mscolourinfo.samples = vk.multisamplebits;
				mscolourinfo.tiling = VK_IMAGE_TILING_OPTIMAL;
				mscolourinfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
				mscolourinfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
				mscolourinfo.queueFamilyIndexCount = 0;
				mscolourinfo.pQueueFamilyIndices = NULL;
				mscolourinfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
				VkAssert(vkCreateImage(vk.device, &mscolourinfo, vkallocationcb, &vk.backbufs[i].mscolour.image));
				DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)vk.backbufs[i].mscolour.image, "multisample");
			}

			//mscolour memory
			VK_AllocateBindImageMemory(&vk.backbufs[i].mscolour, true);

			//mscolour view
			{
				VkImageViewCreateInfo mscolourviewinfo = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
				mscolourviewinfo.format = vk.backbufformat;
				mscolourviewinfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
				mscolourviewinfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
				mscolourviewinfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
				mscolourviewinfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
				mscolourviewinfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
				mscolourviewinfo.subresourceRange.baseMipLevel = 0;
				mscolourviewinfo.subresourceRange.levelCount = 1;
				mscolourviewinfo.subresourceRange.baseArrayLayer = 0;
				mscolourviewinfo.subresourceRange.layerCount = 1;
				mscolourviewinfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
				mscolourviewinfo.flags = 0;
				mscolourviewinfo.image = vk.backbufs[i].mscolour.image;
				VkAssert(vkCreateImageView(vk.device, &mscolourviewinfo, vkallocationcb, &vk.backbufs[i].mscolour.view));
				attachments[2] = vk.backbufs[i].mscolour.view;
			}
		}


		attachments[0] = vk.backbufs[i].colour.view;
		VkAssert(vkCreateFramebuffer(vk.device, &fb_info, vkallocationcb, &vk.backbufs[i].framebuffer));

		{
			VkSemaphoreCreateInfo seminfo = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
			VkAssert(vkCreateSemaphore(vk.device, &seminfo, vkallocationcb, &vk.backbufs[i].presentsemaphore));
			DebugSetName(VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)vk.backbufs[i].presentsemaphore, "vk.backbufs.presentsemaphore");
		}
	}
	free(images);
	free(memories);

#ifdef VK_PRESENTER
	if (vk.skip.count && !VK_Presenter_Start())
		vk.neednewswapchain = true;	//couldn't start it. (shouldn't happen)
#endif

	vid.pixelwidth = swapinfo.imageExtent.width;
	vid.pixelheight = swapinfo.imageExtent.height;
	R2D_Console_Resize();

	return true;
}

	
void	VK_Draw_Init(void)
{
	r_deluxemapping = r_deluxemapping_cvar.ival;	//load maps' light directions (.lux), for bumpmaps and directional ssao. (reset to false whenever a renderer starts, so each has to say if it can use them)
	R2D_Init();
}
void	VK_Draw_Shutdown(void)
{
	R2D_Shutdown();
	Shader_Shutdown();
	Image_Shutdown();
}

static void VK_DestroySampler(VkSampler s)
{
	struct vksamplers_s *ref;
	for (ref = vk.samplers; ref; ref = ref->next)
	{
		if (ref->samp == s)
		{
			if (--ref->usages == 0)
			{
				vkDestroySampler(vk.device, ref->samp, vkallocationcb);
				*ref->link = ref->next;
				if (ref->next)
					ref->next->link = ref->link;
				Z_Free(ref);
			}
			break;	//ref might not be valid any more.
		}
	}
}
static void VK_DestroySampler_FrameEnd(void *w)
{
	VK_DestroySampler(*(VkSampler*)w);
}

void VK_CreateSamplerInfo(VkSamplerCreateInfo *info, vk_image_t *img)
{
	unsigned int flags = IF_RENDERTARGET;
	struct vksamplers_s *ref;

	if (img->sampler)
		VK_DestroySampler(img->sampler);


	for (ref = vk.samplers; ref; ref = ref->next)
		if (ref->flags == flags)
			if (!memcmp(&ref->props, info, sizeof(*info)))
				break;

	if (!ref)
	{
		ref = Z_Malloc(sizeof(*ref));
		ref->flags = flags;
		ref->props = *info;
		ref->next = vk.samplers;
		ref->link = &vk.samplers;
		if (vk.samplers)
			vk.samplers->link = &ref->next;
		vk.samplers = ref;
		VkAssert(vkCreateSampler(vk.device, &ref->props, NULL, &ref->samp));
	}
	ref->usages++;
	img->sampler = ref->samp;
}
void VK_CreateSampler(unsigned int flags, vk_image_t *img)
{
	struct vksamplers_s *ref;
	qboolean clamptoedge = flags & IF_CLAMP;
	VkSamplerCreateInfo lmsampinfo = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};


	if (img->sampler)
		VK_DestroySampler(img->sampler);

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
	lmsampinfo.mipLodBias = vk.lodbias;
	lmsampinfo.anisotropyEnable = (flags & IF_NEAREST)?false:(vk.max_anistophy > 1);
	lmsampinfo.maxAnisotropy = vk.max_anistophy;
	lmsampinfo.compareEnable = VK_FALSE;
	lmsampinfo.compareOp = VK_COMPARE_OP_NEVER;
	lmsampinfo.minLod = vk.mipcap[0];	//this isn't quite right
	lmsampinfo.maxLod = vk.mipcap[1];
	lmsampinfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
	lmsampinfo.unnormalizedCoordinates = VK_FALSE;

	for (ref = vk.samplers; ref; ref = ref->next)
		if (ref->flags == flags)
			if (!memcmp(&ref->props, &lmsampinfo, sizeof(lmsampinfo)))
				break;

	if (!ref)
	{
		ref = Z_Malloc(sizeof(*ref));
		ref->flags = flags;
		ref->props = lmsampinfo;
		ref->next = vk.samplers;
		ref->link = &vk.samplers;
		if (vk.samplers)
			vk.samplers->link = &ref->next;
		vk.samplers = ref;
		VkAssert(vkCreateSampler(vk.device, &ref->props, NULL, &ref->samp));
	}
	ref->usages++;
	img->sampler = ref->samp;
}

void VK_UpdateFiltering(image_t *imagelist, int filtermip[3], int filterpic[3], int mipcap[2], float lodbias, float anis)
{
	uint32_t i;
	for (i = 0; i < countof(vk.filtermip); i++)
		vk.filtermip[i] = filtermip[i];
	for (i = 0; i < countof(vk.filterpic); i++)
		vk.filterpic[i] = filterpic[i];
	for (i = 0; i < countof(vk.mipcap); i++)
		vk.mipcap[i] = mipcap[i];
	vk.lodbias = lodbias;
	vk.max_anistophy = bound(1.0, anis, vk.limits.maxSamplerAnisotropy);

	while(imagelist)
	{
		if (imagelist->vkimage)
		{
			if (imagelist->vkimage->sampler)
			{	//the sampler might still be in use, so clean it up at the end of the frame.
				//all this to avoid syncing all the queues...
				VK_AtFrameEnd(VK_DestroySampler_FrameEnd, &imagelist->vkimage->sampler, sizeof(imagelist->vkimage->sampler));
				imagelist->vkimage->sampler = VK_NULL_HANDLE;
			}
			VK_CreateSampler(imagelist->flags, imagelist->vkimage);
		}
		imagelist = imagelist->next;
	}
}

//VKPOOL_RANGES_BEGIN
//Sub-allocator for pooled device memory.
//Each pool keeps an offset-sorted list of free ranges. Allocation is first-fit, freeing merges with neighbours,
//so memory released by textures/buffers gets reused instead of being leaked until vid_restart.
//All ranges are padded to bufferImageGranularity so linear buffers and optimal-tiled images never share a page.
static VkDeviceSize VK_Pool_RoundUp(VkDeviceSize v, VkDeviceSize align)
{
	if (align <= 1)
		return v;
	return ((v + align - 1) / align) * align;	//alignments are powers of two per spec, but don't depend on it.
}
//returns true and sets *outoffset if the pool had room.
static qboolean VK_Pool_AllocRange(struct vk_mempool_s *p, VkDeviceSize size, VkDeviceSize align, VkDeviceSize *outoffset)
{
	struct vk_memblock_s **link, *b, *tail;
	VkDeviceSize start, end;
	for (link = &p->freeblocks; (b = *link); link = &b->next)
	{
		start = VK_Pool_RoundUp(b->offset, align);
		end = b->offset + b->size;
		if (start + size > end || start + size < start)
			continue;

		//split off whatever is left after the allocation.
		if (start + size < end)
		{
			tail = Z_Malloc(sizeof(*tail));
			tail->offset = start + size;
			tail->size = end - (start + size);
			tail->next = b->next;
			b->next = tail;
		}
		//keep the alignment padding in front as its own free range (rather than losing it).
		if (start > b->offset)
			b->size = start - b->offset;
		else
		{
			*link = b->next;
			Z_Free(b);
		}

		p->used += size;
		p->allocations++;
		*outoffset = start;
		return true;
	}
	return false;
}
static void VK_Pool_FreeRange(struct vk_mempool_s *p, VkDeviceSize offset, VkDeviceSize size)
{
	struct vk_memblock_s *prev = NULL, *next, *n;
	for (next = p->freeblocks; next && next->offset < offset; next = next->next)
		prev = next;

	if (prev && prev->offset + prev->size == offset)
	{	//extends the previous range
		prev->size += size;
		n = prev;
	}
	else
	{
		n = Z_Malloc(sizeof(*n));
		n->offset = offset;
		n->size = size;
		n->next = next;
		if (prev)
			prev->next = n;
		else
			p->freeblocks = n;
	}
	if (next && n->offset + n->size == next->offset)
	{	//and touches the following one too
		n->size += next->size;
		n->next = next->next;
		Z_Free(next);
	}

	p->used -= size;
	p->allocations--;
}
//VKPOOL_RANGES_END

//how big each new pool block should be. small enough not to starve an integrated gpu's small device-local heap.
static VkDeviceSize VK_Pool_BlockSize(uint32_t pooltype)
{
	const VkDeviceSize minblock = 16*1024*1024, maxblock = 128*1024*1024;
	VkDeviceSize heapsize, blocksize;
	if (pooltype >= vk.memory_properties.memoryTypeCount)
		return minblock;
	heapsize = vk.memory_properties.memoryHeaps[vk.memory_properties.memoryTypes[pooltype].heapIndex].size;
	blocksize = heapsize / 16;
	if (blocksize < minblock)
		blocksize = minblock;
	if (blocksize > maxblock)
		blocksize = maxblock;
	return blocksize;
}

qboolean VK_AllocatePoolMemory(uint32_t pooltype, VkDeviceSize memsize, VkDeviceSize poolalignment, vk_poolmem_t *mem)
{
	struct vk_mempool_s *p;
	VkDeviceSize granularity, offset, blocksize;

	if (!vk_usememorypools.ival && *vk_usememorypools.string)
		return false;	//explicitly disabled. blank means default (enabled).

	granularity = max(1, vk.limits.bufferImageGranularity);
	poolalignment = VK_Pool_RoundUp(max(1, poolalignment), granularity);
	memsize = VK_Pool_RoundUp(max(1, memsize), granularity);

	blocksize = VK_Pool_BlockSize(pooltype);
	if (memsize > blocksize/2)
		return false;	//big things get their own dedicated allocation, so they don't fragment the pools.

	for (p = vk.mempools; p; p = p->next)
	{
		if (p->memtype == pooltype && VK_Pool_AllocRange(p, memsize, poolalignment, &offset))
			break;
	}
	if (!p)
	{
		VkMemoryAllocateInfo poolai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
		p = Z_Malloc(sizeof(*p));
		p->memorysize = poolai.allocationSize = blocksize;
		p->memtype = poolai.memoryTypeIndex = pooltype;

		if (VK_SUCCESS != vkAllocateMemory(vk.device, &poolai, vkallocationcb, &p->memory))
		{	//out of memory? oh well, a smaller dedicated allocation might still work.
			Z_Free(p);
			return false;
		}
		DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)p->memory, "VK_AllocatePoolMemory");
		p->freeblocks = Z_Malloc(sizeof(*p->freeblocks));
		p->freeblocks->offset = 0;
		p->freeblocks->size = p->memorysize;
		p->next = vk.mempools;
		vk.mempools = p;

		if (!VK_Pool_AllocRange(p, memsize, poolalignment, &offset))
			return false;	//shouldn't happen.
	}
	mem->offset = offset;
	mem->size = memsize;	//rounded size, exactly what gets returned to the pool.
	mem->memory = p->memory;
	mem->pool = p;
	return true;
}

struct vk_poolrelease
{
	struct vk_mempool_s *pool;
	VkDeviceSize offset;
	VkDeviceSize size;
};
static void VK_FreePool(struct vk_mempool_s *p)
{
	struct vk_memblock_s *b;
	vkFreeMemory(vk.device, p->memory, vkallocationcb);
	while ((b = p->freeblocks))
	{
		p->freeblocks = b->next;
		Z_Free(b);
	}
	Z_Free(p);
}
static void VK_ReleasePoolMemory_FrameEnd(void *ctx)
{
	struct vk_poolrelease *r = ctx;
	struct vk_mempool_s **link, *p, *o;

	for (link = &vk.mempools; (p = *link); link = &p->next)
		if (p == r->pool)
			break;
	if (!p)
		return;	//pools already torn down.

	VK_Pool_FreeRange(p, r->offset, r->size);

	if (!p->allocations)
	{	//give empty blocks back to the driver, but keep one per memory type around to avoid thrashing.
		for (o = vk.mempools; o; o = o->next)
			if (o != p && o->memtype == p->memtype)
				break;
		if (o)
		{
			*link = p->next;
			VK_FreePool(p);
		}
	}
}
void VK_ReleasePoolMemory(vk_poolmem_t *mem)
{
	if (mem->pool)
	{
		//the gpu may still be reading from this range, so only make it reusable once the current frame has completed.
		struct vk_poolrelease r;
		r.pool = mem->pool;
		r.offset = mem->offset;
		r.size = mem->size;
		VK_AtFrameEnd(VK_ReleasePoolMemory_FrameEnd, &r, sizeof(r));

		mem->pool = NULL;
		mem->memory = VK_NULL_HANDLE;
	}
	else if (mem->memory)
	{
		vkFreeMemory(vk.device, mem->memory, vkallocationcb);
		mem->memory = VK_NULL_HANDLE;
	}
}


//does NOT bind.
//image memory is NOT expected to be host-visible. you'll get what vulkan gives you.
qboolean VK_AllocateImageMemory(VkImage image, qboolean dedicated, vk_poolmem_t *mem)
{
	uint32_t pooltype;
	VkMemoryRequirements2KHR mem_reqs2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2_KHR};

	if (!dedicated && vk.khr_get_memory_requirements2)
	{
		VkImageMemoryRequirementsInfo2KHR imri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2_KHR};
		VkMemoryDedicatedRequirementsKHR mdr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS_KHR};
		imri.image = image;
		if (vk.khr_dedicated_allocation)
			mem_reqs2.pNext = &mdr;	//chain the result struct
		vkGetImageMemoryRequirements2KHR(vk.device, &imri, &mem_reqs2);

		//and now we know if it should be dedicated or not.
		dedicated |= mdr.prefersDedicatedAllocation || mdr.requiresDedicatedAllocation;
	}
	else
		vkGetImageMemoryRequirements(vk.device, image, &mem_reqs2.memoryRequirements);

	pooltype = vk_find_memory_try(mem_reqs2.memoryRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (pooltype == ~0)
		pooltype = vk_find_memory_require(mem_reqs2.memoryRequirements.memoryTypeBits, 0);

	if (!dedicated && VK_AllocatePoolMemory(pooltype, mem_reqs2.memoryRequirements.size, mem_reqs2.memoryRequirements.alignment, mem))
		return true;	//got a shared allocation.
	else
	{	//make it dedicated one way or another.
		VkMemoryAllocateInfo memAllocInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
		VkMemoryDedicatedAllocateInfoKHR khr_mdai = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO_KHR};
		VkResult err;

		//shouldn't really happen, but just in case...
		mem_reqs2.memoryRequirements.size = max(1,mem_reqs2.memoryRequirements.size);

		memAllocInfo.allocationSize = mem_reqs2.memoryRequirements.size;
		memAllocInfo.memoryTypeIndex = pooltype;
		if (vk.khr_dedicated_allocation)
		{
			khr_mdai.image = image;
			khr_mdai.pNext = memAllocInfo.pNext;
			memAllocInfo.pNext = &khr_mdai;
		}

		mem->pool = NULL;
		mem->offset = 0;
		mem->size = mem_reqs2.memoryRequirements.size;
		mem->memory = VK_NULL_HANDLE;

		err = vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &mem->memory);
		if (err != VK_SUCCESS)
			return false;
		DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)mem->memory, "VK_AllocateImageMemory");
		return true;
	}
}
qboolean VK_AllocateBindImageMemory(vk_image_t *image, qboolean dedicated)
{
	if (VK_AllocateImageMemory(image->image, dedicated, &image->mem))
	{
		VkAssert(vkBindImageMemory(vk.device, image->image, image->mem.memory, image->mem.offset));
		return true;
	}
	return false;	//out of memory?
}


static qboolean VK_IsDepthEncoding(uploadfmt_t encoding)
{
	return encoding == PTI_DEPTH16 || encoding == PTI_DEPTH24 || encoding == PTI_DEPTH32 || encoding == PTI_DEPTH24_8;
}
static VkImageAspectFlags VK_DepthFormatAspects(VkFormat fmt)
{
	if (fmt == VK_FORMAT_D24_UNORM_S8_UINT || fmt == VK_FORMAT_D32_SFLOAT_S8_UINT || fmt == VK_FORMAT_D16_UNORM_S8_UINT)
		return VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
	return VK_IMAGE_ASPECT_DEPTH_BIT;
}
vk_image_t VK_CreateTexture2DArray(uint32_t width, uint32_t height, uint32_t layers, uint32_t mips, uploadfmt_t encoding, unsigned int type, qboolean rendertarget, const char *debugname)
{
	vk_image_t ret;
	VkImageViewCreateInfo viewInfo = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	VkFormat format = VK_FORMAT_UNDEFINED;
#ifdef VK_EXT_astc_decode_mode
	VkImageViewASTCDecodeModeEXT astcmode;
#endif

	ret.width = width;
	ret.height = height;
	ret.layers = layers;
	ret.mipcount = mips;
	ret.encoding = encoding;
	ret.type = type;
	ret.layout = VK_IMAGE_LAYOUT_UNDEFINED;

	//vulkan expresses packed formats in terms of native endian (if big-endian, then everything makes sense), non-packed formats are expressed in byte order (consistent with big-endian).
	//PTI formats are less well-defined...
	if ((int)encoding < 0) 
		format = -(int)encoding;
	else switch(encoding)
	{
	//16bit formats.
	case PTI_RGB565:			format = VK_FORMAT_R5G6B5_UNORM_PACK16;			break;
	case PTI_RGBA4444:			format = VK_FORMAT_R4G4B4A4_UNORM_PACK16;		break;
	case PTI_ARGB4444:			/*format = VK_FORMAT_A4R4G4B4_UNORM_PACK16;*/	break;
	case PTI_RGBA5551:			format = VK_FORMAT_R5G5B5A1_UNORM_PACK16;		break;
	case PTI_ARGB1555:			format = VK_FORMAT_A1R5G5B5_UNORM_PACK16;		break;
	case PTI_R16:				format = VK_FORMAT_R16_UNORM;					break;
	case PTI_RGBA16:			format = VK_FORMAT_R16G16B16A16_UNORM;			break;
	//float formats
	case PTI_R16F:				format = VK_FORMAT_R16_SFLOAT;					break;
	case PTI_R32F:				format = VK_FORMAT_R32_SFLOAT;					break;
	case PTI_RGBA16F:			format = VK_FORMAT_R16G16B16A16_SFLOAT;			break;
	case PTI_RGBA32F:			format = VK_FORMAT_R32G32B32A32_SFLOAT;			break;
	//weird formats
	case PTI_P8:
	case PTI_R8:				format = VK_FORMAT_R8_UNORM;					break;
	case PTI_RG8:				format = VK_FORMAT_R8G8_UNORM;					break;
	case PTI_R8_SNORM:			format = VK_FORMAT_R8_SNORM;					break;
	case PTI_RG8_SNORM:			format = VK_FORMAT_R8G8_SNORM;					break;
	case PTI_A2BGR10:			format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;	break;
	case PTI_E5BGR9:			format = VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;		break;
	case PTI_B10G11R11F:		format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;		break;
	//swizzled/legacy formats
	case PTI_L8:				format = VK_FORMAT_R8_UNORM;					break;
	case PTI_L8A8:				format = VK_FORMAT_R8G8_UNORM;					break;
	case PTI_L8_SRGB:			format = VK_FORMAT_R8_SRGB;						break;
	case PTI_L8A8_SRGB:			/*unsupportable*/								break;
	//compressed formats
	case PTI_BC1_RGB:			format = VK_FORMAT_BC1_RGB_UNORM_BLOCK;			break;
	case PTI_BC1_RGB_SRGB:		format = VK_FORMAT_BC1_RGB_SRGB_BLOCK;			break;
	case PTI_BC1_RGBA:			format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;		break;
	case PTI_BC1_RGBA_SRGB:		format = VK_FORMAT_BC1_RGBA_SRGB_BLOCK;			break;
	case PTI_BC2_RGBA:			format = VK_FORMAT_BC2_UNORM_BLOCK;				break;
	case PTI_BC2_RGBA_SRGB:		format = VK_FORMAT_BC2_SRGB_BLOCK;				break;
	case PTI_BC3_RGBA:			format = VK_FORMAT_BC3_UNORM_BLOCK;				break;
	case PTI_BC3_RGBA_SRGB:		format = VK_FORMAT_BC3_SRGB_BLOCK;				break;
	case PTI_BC4_R:				format = VK_FORMAT_BC4_UNORM_BLOCK;				break;
	case PTI_BC4_R_SNORM:		format = VK_FORMAT_BC4_SNORM_BLOCK;				break;
	case PTI_BC5_RG:			format = VK_FORMAT_BC5_UNORM_BLOCK;				break;
	case PTI_BC5_RG_SNORM:		format = VK_FORMAT_BC5_SNORM_BLOCK;				break;
	case PTI_BC6_RGB_UFLOAT:	format = VK_FORMAT_BC6H_UFLOAT_BLOCK;			break;
	case PTI_BC6_RGB_SFLOAT:	format = VK_FORMAT_BC6H_SFLOAT_BLOCK;			break;
	case PTI_BC7_RGBA:			format = VK_FORMAT_BC7_UNORM_BLOCK;				break;
	case PTI_BC7_RGBA_SRGB:		format = VK_FORMAT_BC7_SRGB_BLOCK;				break;
	case PTI_ETC1_RGB8:			format = VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;		break;	//vulkan doesn't support etc1, but etc2 is a superset so its all okay.
	case PTI_ETC2_RGB8:			format = VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;		break;
	case PTI_ETC2_RGB8_SRGB:	format = VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK;		break;
	case PTI_ETC2_RGB8A1:		format = VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK;	break;
	case PTI_ETC2_RGB8A1_SRGB:	format = VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK;	break;
	case PTI_ETC2_RGB8A8:		format = VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;	break;
	case PTI_ETC2_RGB8A8_SRGB:	format = VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;	break;
	case PTI_EAC_R11:			format = VK_FORMAT_EAC_R11_UNORM_BLOCK;			break;
	case PTI_EAC_R11_SNORM:		format = VK_FORMAT_EAC_R11_SNORM_BLOCK;			break;
	case PTI_EAC_RG11:			format = VK_FORMAT_EAC_R11G11_UNORM_BLOCK;		break;
	case PTI_EAC_RG11_SNORM:	format = VK_FORMAT_EAC_R11G11_SNORM_BLOCK;		break;

	case PTI_ASTC_4X4_LDR:		format = VK_FORMAT_ASTC_4x4_UNORM_BLOCK;		break;
	case PTI_ASTC_4X4_SRGB:		format = VK_FORMAT_ASTC_4x4_SRGB_BLOCK;			break;
	case PTI_ASTC_5X4_LDR:		format = VK_FORMAT_ASTC_5x4_UNORM_BLOCK;		break;
	case PTI_ASTC_5X4_SRGB:		format = VK_FORMAT_ASTC_5x4_SRGB_BLOCK;			break;
	case PTI_ASTC_5X5_LDR:		format = VK_FORMAT_ASTC_5x5_UNORM_BLOCK;		break;
	case PTI_ASTC_5X5_SRGB:		format = VK_FORMAT_ASTC_5x5_SRGB_BLOCK;			break;
	case PTI_ASTC_6X5_LDR:		format = VK_FORMAT_ASTC_6x5_UNORM_BLOCK;		break;
	case PTI_ASTC_6X5_SRGB:		format = VK_FORMAT_ASTC_6x5_SRGB_BLOCK;			break;
	case PTI_ASTC_6X6_LDR:		format = VK_FORMAT_ASTC_6x6_UNORM_BLOCK;		break;
	case PTI_ASTC_6X6_SRGB:		format = VK_FORMAT_ASTC_6x6_SRGB_BLOCK;			break;
	case PTI_ASTC_8X5_LDR:		format = VK_FORMAT_ASTC_8x5_UNORM_BLOCK;		break;
	case PTI_ASTC_8X5_SRGB:		format = VK_FORMAT_ASTC_8x5_SRGB_BLOCK;			break;
	case PTI_ASTC_8X6_LDR:		format = VK_FORMAT_ASTC_8x6_UNORM_BLOCK;		break;
	case PTI_ASTC_8X6_SRGB:		format = VK_FORMAT_ASTC_8x6_SRGB_BLOCK;			break;
	case PTI_ASTC_8X8_LDR:		format = VK_FORMAT_ASTC_8x8_UNORM_BLOCK;		break;
	case PTI_ASTC_8X8_SRGB:		format = VK_FORMAT_ASTC_8x8_SRGB_BLOCK;			break;
	case PTI_ASTC_10X5_LDR:		format = VK_FORMAT_ASTC_10x5_UNORM_BLOCK;		break;
	case PTI_ASTC_10X5_SRGB:	format = VK_FORMAT_ASTC_10x5_SRGB_BLOCK;		break;
	case PTI_ASTC_10X6_LDR:		format = VK_FORMAT_ASTC_10x6_UNORM_BLOCK;		break;
	case PTI_ASTC_10X6_SRGB:	format = VK_FORMAT_ASTC_10x6_SRGB_BLOCK;		break;
	case PTI_ASTC_10X8_LDR:		format = VK_FORMAT_ASTC_10x8_UNORM_BLOCK;		break;
	case PTI_ASTC_10X8_SRGB:	format = VK_FORMAT_ASTC_10x8_SRGB_BLOCK;		break;
	case PTI_ASTC_10X10_LDR:	format = VK_FORMAT_ASTC_10x10_UNORM_BLOCK;		break;
	case PTI_ASTC_10X10_SRGB:	format = VK_FORMAT_ASTC_10x10_SRGB_BLOCK;		break;
	case PTI_ASTC_12X10_LDR:	format = VK_FORMAT_ASTC_12x10_UNORM_BLOCK;		break;
	case PTI_ASTC_12X10_SRGB:	format = VK_FORMAT_ASTC_12x10_SRGB_BLOCK;		break;
	case PTI_ASTC_12X12_LDR:	format = VK_FORMAT_ASTC_12x12_UNORM_BLOCK;		break;
	case PTI_ASTC_12X12_SRGB:	format = VK_FORMAT_ASTC_12x12_SRGB_BLOCK;		break;
#ifdef VK_EXT_texture_compression_astc_hdr
	case PTI_ASTC_4X4_HDR:		format = VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_5X4_HDR:		format = VK_FORMAT_ASTC_5x4_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_5X5_HDR:		format = VK_FORMAT_ASTC_5x5_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_6X5_HDR:		format = VK_FORMAT_ASTC_6x5_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_6X6_HDR:		format = VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_8X5_HDR:		format = VK_FORMAT_ASTC_8x5_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_8X6_HDR:		format = VK_FORMAT_ASTC_8x6_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_8X8_HDR:		format = VK_FORMAT_ASTC_8x8_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_10X5_HDR:		format = VK_FORMAT_ASTC_10x5_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_10X6_HDR:		format = VK_FORMAT_ASTC_10x6_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_10X8_HDR:		format = VK_FORMAT_ASTC_10x8_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_10X10_HDR:	format = VK_FORMAT_ASTC_10x10_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_12X10_HDR:	format = VK_FORMAT_ASTC_12x10_SFLOAT_BLOCK_EXT;	break;
	case PTI_ASTC_12X12_HDR:	format = VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK_EXT;	break;
#else	//better than crashing.
	case PTI_ASTC_4X4_HDR:		format = VK_FORMAT_ASTC_4x4_UNORM_BLOCK;	break;
	case PTI_ASTC_5X4_HDR:		format = VK_FORMAT_ASTC_5x4_UNORM_BLOCK;	break;
	case PTI_ASTC_5X5_HDR:		format = VK_FORMAT_ASTC_5x5_UNORM_BLOCK;	break;
	case PTI_ASTC_6X5_HDR:		format = VK_FORMAT_ASTC_6x5_UNORM_BLOCK;	break;
	case PTI_ASTC_6X6_HDR:		format = VK_FORMAT_ASTC_6x6_UNORM_BLOCK;	break;
	case PTI_ASTC_8X5_HDR:		format = VK_FORMAT_ASTC_8x5_UNORM_BLOCK;	break;
	case PTI_ASTC_8X6_HDR:		format = VK_FORMAT_ASTC_8x6_UNORM_BLOCK;	break;
	case PTI_ASTC_8X8_HDR:		format = VK_FORMAT_ASTC_8x8_UNORM_BLOCK;	break;
	case PTI_ASTC_10X5_HDR:		format = VK_FORMAT_ASTC_10x5_UNORM_BLOCK;	break;
	case PTI_ASTC_10X6_HDR:		format = VK_FORMAT_ASTC_10x6_UNORM_BLOCK;	break;
	case PTI_ASTC_10X8_HDR:		format = VK_FORMAT_ASTC_10x8_UNORM_BLOCK;	break;
	case PTI_ASTC_10X10_HDR:	format = VK_FORMAT_ASTC_10x10_UNORM_BLOCK;	break;
	case PTI_ASTC_12X10_HDR:	format = VK_FORMAT_ASTC_12x10_UNORM_BLOCK;	break;
	case PTI_ASTC_12X12_HDR:	format = VK_FORMAT_ASTC_12x12_UNORM_BLOCK;	break;
#endif

#ifdef ASTC3D
	case PTI_ASTC_3X3X3_HDR:	//vulkan doesn't support these for some reason
	case PTI_ASTC_4X3X3_HDR:
	case PTI_ASTC_4X4X3_HDR:
	case PTI_ASTC_4X4X4_HDR:
	case PTI_ASTC_5X4X4_HDR:
	case PTI_ASTC_5X5X4_HDR:
	case PTI_ASTC_5X5X5_HDR:
	case PTI_ASTC_6X5X5_HDR:
	case PTI_ASTC_6X6X5_HDR:
	case PTI_ASTC_6X6X6_HDR:
	case PTI_ASTC_3X3X3_LDR:
	case PTI_ASTC_4X3X3_LDR:
	case PTI_ASTC_4X4X3_LDR:
	case PTI_ASTC_4X4X4_LDR:
	case PTI_ASTC_5X4X4_LDR:
	case PTI_ASTC_5X5X4_LDR:
	case PTI_ASTC_5X5X5_LDR:
	case PTI_ASTC_6X5X5_LDR:
	case PTI_ASTC_6X6X5_LDR:
	case PTI_ASTC_6X6X6_LDR:
	case PTI_ASTC_3X3X3_SRGB:
	case PTI_ASTC_4X3X3_SRGB:
	case PTI_ASTC_4X4X3_SRGB:
	case PTI_ASTC_4X4X4_SRGB:
	case PTI_ASTC_5X4X4_SRGB:
	case PTI_ASTC_5X5X4_SRGB:
	case PTI_ASTC_5X5X5_SRGB:
	case PTI_ASTC_6X5X5_SRGB:
	case PTI_ASTC_6X6X5_SRGB:
	case PTI_ASTC_6X6X6_SRGB:	break;
#endif

	//depth formats
	case PTI_DEPTH16:			format = VK_FORMAT_D16_UNORM;					break;
	case PTI_DEPTH24:			format = VK_FORMAT_X8_D24_UNORM_PACK32;			break;
	case PTI_DEPTH32:			format = VK_FORMAT_D32_SFLOAT;					break;
	case PTI_DEPTH24_8:			format = VK_FORMAT_D24_UNORM_S8_UINT;			break;
	//srgb formats
	case PTI_BGRA8_SRGB:
	case PTI_BGRX8_SRGB:		format = VK_FORMAT_B8G8R8A8_SRGB;				break;
	case PTI_RGBA8_SRGB:
	case PTI_RGBX8_SRGB:		format = VK_FORMAT_R8G8B8A8_SRGB;				break;
	//standard formats
	case PTI_BGRA8:
	case PTI_BGRX8:				format = VK_FORMAT_B8G8R8A8_UNORM;				break;
	case PTI_RGBA8:
	case PTI_RGBX8:				format = VK_FORMAT_R8G8B8A8_UNORM;				break;
	//misaligned formats
	case PTI_RGB8:				format = VK_FORMAT_R8G8B8_UNORM;				break;
	case PTI_BGR8:				format = VK_FORMAT_B8G8R8_UNORM;				break;
	case PTI_RGB32F:			format = VK_FORMAT_R32G32B32_SFLOAT;			break;

	case PTI_RGB8_SRGB:			format = VK_FORMAT_R8G8B8_SRGB;					break;
	case PTI_BGR8_SRGB:			format = VK_FORMAT_B8G8R8_SRGB;					break;

	//unsupported 'formats'
	case PTI_MAX:
#ifdef FTE_TARGET_WEB
	case PTI_WHOLEFILE:
#endif
	case PTI_EMULATED:
		break;
	}
	if (format == VK_FORMAT_UNDEFINED)	//no default case means warnings for unsupported formats above.
		Sys_Error("VK_CreateTexture2DArray: Unsupported image encoding: %u(%s)\n", encoding, Image_FormatName(encoding));

	if (rendertarget && VK_IsDepthEncoding(encoding) && vk.depthformat != VK_FORMAT_UNDEFINED)
	{	//depth render targets (VF_RT_DEPTH) are filled by copying our depth buffer, which needs identical formats.
		VkFormatProperties fp;
		vkGetPhysicalDeviceFormatProperties(vk.gpu, vk.depthformat, &fp);
		if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)
			format = vk.depthformat;
	}

	ici.flags = (ret.type==PTI_CUBE)?VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT:0;
	ici.imageType = VK_IMAGE_TYPE_2D;
	ici.format = format;
	ici.extent.width = width;
	ici.extent.height = height;
	ici.extent.depth = 1;
	ici.mipLevels = mips;
	ici.arrayLayers = layers;
	ici.samples = VK_SAMPLE_COUNT_1_BIT;
	ici.tiling = VK_IMAGE_TILING_OPTIMAL;
	//render targets get written via blits from an internal colour buffer (and read back when drawing on top of them), so they need both transfer bits.
	ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|(rendertarget?VK_IMAGE_USAGE_TRANSFER_SRC_BIT:0);
	ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	ici.queueFamilyIndexCount = 0;
	ici.pQueueFamilyIndices = NULL;
	ici.initialLayout = ret.layout;

	VkAssert(vkCreateImage(vk.device, &ici, vkallocationcb, &ret.image));
	DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)ret.image, debugname);
	ret.vkformat = format;

	ret.view = VK_NULL_HANDLE;
	ret.sampler = VK_NULL_HANDLE;

	if (!VK_AllocateBindImageMemory(&ret, false))
		return ret;	//oom?


	viewInfo.flags = 0;
	viewInfo.image = ret.image;
	switch(ret.type)
	{
	default:
		return ret;
	case PTI_CUBE:
		viewInfo.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
		break;
	case PTI_2D:
		viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
		break;
	case PTI_2D_ARRAY:
		viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
		break;
	}
	viewInfo.format = format;
	switch(encoding)
	{
	//formats that explicitly drop the alpha
	case PTI_BC1_RGB:
	case PTI_BC1_RGB_SRGB:
	case PTI_RGBX8:
	case PTI_RGBX8_SRGB:
	case PTI_BGRX8:
	case PTI_BGRX8_SRGB:
		viewInfo.components.r = VK_COMPONENT_SWIZZLE_R;
		viewInfo.components.g = VK_COMPONENT_SWIZZLE_G;
		viewInfo.components.b = VK_COMPONENT_SWIZZLE_B;
		viewInfo.components.a = VK_COMPONENT_SWIZZLE_ONE;
		break;
	case PTI_L8:		//must be an R8 texture
	case PTI_L8_SRGB:	//must be an R8 texture
		viewInfo.components.r = VK_COMPONENT_SWIZZLE_R;
		viewInfo.components.g = VK_COMPONENT_SWIZZLE_R;
		viewInfo.components.b = VK_COMPONENT_SWIZZLE_R;
		viewInfo.components.a = VK_COMPONENT_SWIZZLE_ONE;
		break;
	case PTI_L8A8:	//must be an RG8 texture
		viewInfo.components.r = VK_COMPONENT_SWIZZLE_R;
		viewInfo.components.g = VK_COMPONENT_SWIZZLE_R;
		viewInfo.components.b = VK_COMPONENT_SWIZZLE_R;
		viewInfo.components.a = VK_COMPONENT_SWIZZLE_G;
		break;
	default:
		viewInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
		viewInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
		viewInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
		viewInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
		break;

#ifdef VK_EXT_astc_decode_mode
	case PTI_ASTC_4X4_LDR:	//set these to use rgba8 decoding, because we know they're not hdr and the format is basically 8bit anyway.
	case PTI_ASTC_5X4_LDR:	//we do NOT do this for the hdr, as that would cause data loss.
	case PTI_ASTC_5X5_LDR:	//we do NOT do this for sRGB because its pointless.
	case PTI_ASTC_6X5_LDR:
	case PTI_ASTC_6X6_LDR:
	case PTI_ASTC_8X5_LDR:
	case PTI_ASTC_8X6_LDR:
	case PTI_ASTC_8X8_LDR:
	case PTI_ASTC_10X5_LDR:
	case PTI_ASTC_10X6_LDR:
	case PTI_ASTC_10X8_LDR:
	case PTI_ASTC_10X10_LDR:
	case PTI_ASTC_12X10_LDR:
	case PTI_ASTC_12X12_LDR:
		viewInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
		viewInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
		viewInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
		viewInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
		if (vk.ext_astc_decode_mode)
		{
			astcmode.pNext = viewInfo.pNext;
			astcmode.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_ASTC_DECODE_MODE_EXT;
			astcmode.decodeMode = VK_FORMAT_R8G8B8A8_UNORM;
			viewInfo.pNext = &astcmode;
		}
		break;
#endif
	}
	viewInfo.subresourceRange.aspectMask = VK_IsDepthEncoding(encoding)?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT;	//can only sample one aspect of depth+stencil formats.
	viewInfo.subresourceRange.baseMipLevel = 0;
	viewInfo.subresourceRange.levelCount = mips;
	viewInfo.subresourceRange.baseArrayLayer = 0;
	viewInfo.subresourceRange.layerCount = layers;
	VkAssert(vkCreateImageView(vk.device, &viewInfo, NULL, &ret.view));

	return ret;
}
void set_image_layout(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspectMask, 
		VkImageLayout old_image_layout, VkAccessFlags srcaccess, VkPipelineStageFlagBits srcstagemask,
	       	VkImageLayout new_image_layout, VkAccessFlags dstaccess, VkPipelineStageFlagBits dststagemask)
{
	//images have weird layout representations.
	//we need to use a side-effect of memory barriers in order to convert from one layout to another, so that we can actually use the image.
	VkImageMemoryBarrier imgbarrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	imgbarrier.pNext = NULL;
	imgbarrier.srcAccessMask = srcaccess;
	imgbarrier.dstAccessMask = dstaccess;
	imgbarrier.oldLayout = old_image_layout;
	imgbarrier.newLayout = new_image_layout;
	imgbarrier.image = image;
	imgbarrier.subresourceRange.aspectMask = aspectMask;
	imgbarrier.subresourceRange.baseMipLevel = 0;
	imgbarrier.subresourceRange.levelCount = 1;
	imgbarrier.subresourceRange.baseArrayLayer = 0;
	imgbarrier.subresourceRange.layerCount = 1;
	imgbarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	imgbarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
/*
	if (new_image_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)	// Make sure anything that was copying from this image has completed
		imgbarrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	else if (new_image_layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)	// Make sure anything that was copying from this image has completed
		imgbarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	else if (new_image_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
		imgbarrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	else if (new_image_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL)
		imgbarrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	else if (new_image_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) // Make sure any Copy or CPU writes to image are flushed 
		imgbarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;

	if (old_image_layout == VK_IMAGE_LAYOUT_PREINITIALIZED)
		imgbarrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
	else if (old_image_layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
		imgbarrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	else if (old_image_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
		imgbarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
*/
	vkCmdPipelineBarrier(cmd, srcstagemask, dststagemask, 0, 0, NULL, 0, NULL, 1, &imgbarrier);
}

void VK_FencedCheck(void)
{
	while(vk.fencework)
	{
		Sys_LockConditional(vk.submitcondition);
		if (VK_SUCCESS == vkGetFenceStatus(vk.device, vk.fencework->fence))
		{
			struct vk_fencework *w;
			w = vk.fencework;
			vk.fencework = w->next;
			if (!vk.fencework)
				vk.fencework_last = NULL;
			Sys_UnlockConditional(vk.submitcondition);

			if (w->Passed)
				w->Passed(w);
			if (w->cbuf)
				vkFreeCommandBuffers(vk.device, vk.cmdpool, 1, &w->cbuf);
			if (w->fence)
			{	//recycle the fence rather than paying for vkCreateFence again on the next upload.
				if (vk.numsparefences < countof(vk.sparefences) && VK_SUCCESS == vkResetFences(vk.device, 1, &w->fence))
					vk.sparefences[vk.numsparefences++] = w->fence;
				else
					vkDestroyFence(vk.device, w->fence, vkallocationcb);
			}
			Z_Free(w);
			continue;
		}
		Sys_UnlockConditional(vk.submitcondition);
		break;
	}
}
//allocate and begin a commandbuffer so we can do the copies
void *VK_FencedBegin(void (*passed)(void *work), size_t worksize)
{
	struct vk_fencework *w = BZ_Malloc(worksize?worksize:sizeof(*w));

	VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	VkCommandBufferInheritanceInfo cmdinh = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
	VkCommandBufferBeginInfo cmdinf = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	cbai.commandPool = vk.cmdpool;
	cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cbai.commandBufferCount = 1;
	VkAssert(vkAllocateCommandBuffers(vk.device, &cbai, &w->cbuf));
	DebugSetName(VK_OBJECT_TYPE_COMMAND_BUFFER, (uint64_t)w->cbuf, "VK_FencedBegin");
	cmdinf.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT|VK_CBUF_SIMPLE;
	cmdinf.pInheritanceInfo = &cmdinh;
	vkBeginCommandBuffer(w->cbuf, &cmdinf);

	w->Passed = passed;
	w->next = NULL;

	return w;
}
//end+submit a commandbuffer, and set up a fence so we know when its complete. this is not within the context of any frame, so make sure any textures are safe to rewrite early...
//completion can be signalled before the current frame finishes, so watch out for that too.
void VK_FencedSubmit(void *work)
{
	struct vk_fencework *w = work;
	VkFenceCreateInfo fenceinfo = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};

	if (w->cbuf)
		vkEndCommandBuffer(w->cbuf);

	//check if we can release anything yet.
	VK_FencedCheck();

	//creating fences is expensive on some drivers, so reuse ones from completed work where we can.
	if (vk.numsparefences)
		w->fence = vk.sparefences[--vk.numsparefences];
	else
		VkAssert(vkCreateFence(vk.device, &fenceinfo, vkallocationcb, &w->fence));

	VK_Submit_Work(w->cbuf, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, w->fence, NULL, w);
}

void VK_FencedSync(void *work)
{
	struct vk_fencework *w = work;
	VK_FencedSubmit(w);

#ifdef MULTITHREAD
	//okay, this is crazy, but it ensures that the work was submitted BEFORE the WaitForFence call.
	//we should probably come up with a better sync method.
	if (vk.submitthread)
	{
		qboolean nnsc = vk.neednewswapchain;
		vk.neednewswapchain = true;
		Sys_LockConditional(vk.submitcondition);	//annoying, but required for it to be reliable with respect to other things.
		Sys_ConditionSignal(vk.submitcondition);
		Sys_UnlockConditional(vk.submitcondition);
		Sys_WaitOnThread(vk.submitthread);
		vk.submitthread = NULL;

		while (vk.work)
		{
			Sys_LockConditional(vk.submitcondition);
			VK_Submit_DoWork();
			Sys_UnlockConditional(vk.submitcondition);
		}

		//we know all work is synced now...

		vk.neednewswapchain = nnsc;
		vk.submitthread = Sys_CreateThread("vksubmission", VK_Submit_Thread, NULL, THREADP_HIGHEST, 0);
	}
#endif

	//fixme: waiting for the fence while it may still be getting created by the worker is unsafe.
	vkWaitForFences(vk.device, 1, &w->fence, VK_FALSE, UINT64_MAX);
}

//called to schedule the release of a resource that may be referenced by an active command buffer.
//the command buffer in question may even have not yet been submitted yet.
void *VK_AtFrameEnd(void (*frameended)(void *work), void *workdata, size_t worksize)
{
	struct vk_frameend *w = Z_Malloc(sizeof(*w) + worksize);

	w->FrameEnded = frameended;
	w->next = vk.frameendjobs;
	vk.frameendjobs = w;

	if (workdata)
		memcpy(w+1, workdata, worksize);

	return w+1;
}

struct texturefence
{
	struct vk_fencework w;

	int mips;
	VkBuffer stagingbuffer;
	VkDeviceMemory stagingmemory;
};
static void VK_TextureLoaded(void *ctx)
{
	struct texturefence *w = ctx;
	vkDestroyBuffer(vk.device, w->stagingbuffer, vkallocationcb);
	vkFreeMemory(vk.device, w->stagingmemory, vkallocationcb);
}
//depth textures can't go through the colour staging path (wrong aspects everywhere), and in practice they're only ever render targets with no data.
//create (or reuse) and clear to far.
static qboolean VK_LoadDepthTexture(texid_t tex, const struct pendingtextureinfo *mips)
{
	static qboolean warned;
	struct vk_fencework *fence;
	vk_image_t target;
	VkClearDepthStencilValue clr;
	VkImageSubresourceRange range;
	VkImageAspectFlags aspect;
	uint32_t width = mips->mip[0].width, height = mips->mip[0].height;

	if (mips->type != PTI_2D || !width || !height)
		return false;
	if (mips->mip[0].data && !warned)
	{
		warned = true;
		Con_DPrintf(CON_WARNING"%s: uploading depth data isn't supported on vulkan, it'll be cleared instead\n", tex->ident);
	}

	if (tex->vkimage && (tex->vkimage->width != width || tex->vkimage->height != height || tex->vkimage->encoding != mips->encoding || tex->vkimage->type != mips->type))
	{
		VK_AtFrameEnd(VK_DestroyVkTexture_Delayed, tex->vkimage, sizeof(*tex->vkimage));
		Z_Free(tex->vkimage);
		tex->vkimage = NULL;
	}
	if (tex->vkimage)
	{
		target = *tex->vkimage;	//same size, just clear it again.
		Z_Free(tex->vkimage);
		tex->vkimage = NULL;
	}
	else
	{
		target = VK_CreateTexture2DArray(width, height, 1, 1, mips->encoding, mips->type, !!(tex->flags & IF_RENDERTARGET), tex->ident);
		if (target.mem.memory == VK_NULL_HANDLE)
		{
			VK_DestroyVkTexture(&target);
			return false;
		}
	}

	aspect = VK_DepthFormatAspects(target.vkformat);
	fence = VK_FencedBegin(NULL, 0);
	set_image_layout(fence->cbuf, target.image, aspect,
			VK_IMAGE_LAYOUT_UNDEFINED,				VK_ACCESS_SHADER_READ_BIT,		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,	VK_ACCESS_TRANSFER_WRITE_BIT,	VK_PIPELINE_STAGE_TRANSFER_BIT);
	clr.depth = 1;
	clr.stencil = 0;
	range.aspectMask = aspect;
	range.baseMipLevel = 0;
	range.levelCount = 1;
	range.baseArrayLayer = 0;
	range.layerCount = 1;
	vkCmdClearDepthStencilImage(fence->cbuf, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clr, 1, &range);
	set_image_layout(fence->cbuf, target.image, aspect,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,		VK_ACCESS_TRANSFER_WRITE_BIT,	VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,	VK_ACCESS_SHADER_READ_BIT,		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	VK_FencedSubmit(fence);
	target.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	if (!target.sampler)
		VK_CreateSampler(tex->flags, &target);
	tex->vkdescriptor = VK_NULL_HANDLE;
	tex->vkimage = Z_Malloc(sizeof(*tex->vkimage));
	*tex->vkimage = target;
	return true;
}

qboolean VK_LoadTextureMips (texid_t tex, const struct pendingtextureinfo *mips)
{
	VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	VkMemoryRequirements mem_reqs;
	VkMemoryAllocateInfo memAllocInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	void *mapdata;

	struct texturefence *fence;
	VkCommandBuffer vkloadcmd;
	vk_image_t target;
	uint32_t i;
	uint32_t blockwidth, blockheight, blockdepth;
	uint32_t blockbytes;
	uint32_t layers;
	uint32_t mipcount = mips->mipcount;
	switch(mips->type)
	{
	case PTI_2D:
		if (!mipcount || mips->mip[0].width == 0 || mips->mip[0].height == 0 || mips->mip[0].depth != 1)
			return false;
		break;
	case PTI_2D_ARRAY:
		if (!mipcount || mips->mip[0].width == 0 || mips->mip[0].height == 0 || mips->mip[0].depth == 0)
			return false;
		break;
	case PTI_CUBE:
		if (!mipcount || mips->mip[0].width == 0 || mips->mip[0].height == 0 || mips->mip[0].depth != 6)
			return false;
		break;
	default:
		return false;
	}

	if (VK_IsDepthEncoding(mips->encoding))
		return VK_LoadDepthTexture(tex, mips);

	layers = mips->mip[0].depth;

	if (layers == 1 && mipcount > 1)
	{	//npot mipmapped textures are awkward.
		//vulkan floors.
		for (i = 1; i < mipcount; i++)
		{
			if (mips->mip[i].width != max(1,(mips->mip[i-1].width>>1)) ||
				mips->mip[i].height != max(1,(mips->mip[i-1].height>>1)))
			{	//okay, this mip looks like it was sized wrongly.
				mipcount = i;
				break;
			}
		}
	}

	Image_BlockSizeForEncoding(mips->encoding, &blockbytes, &blockwidth, &blockheight, &blockdepth);

	fence = VK_FencedBegin(VK_TextureLoaded, sizeof(*fence));
	fence->mips = mipcount;
	vkloadcmd = fence->w.cbuf;

	//create our target image

	if (tex->vkimage)
	{
		if (tex->vkimage->width != mips->mip[0].width ||
			tex->vkimage->height != mips->mip[0].height ||
			tex->vkimage->layers != layers ||
			tex->vkimage->mipcount != mipcount ||
			tex->vkimage->encoding != mips->encoding ||
			tex->vkimage->type != mips->type)
		{
			VK_AtFrameEnd(VK_DestroyVkTexture_Delayed, tex->vkimage, sizeof(*tex->vkimage));
//			vkDeviceWaitIdle(vk.device);	//erk, we can't cope with a commandbuffer poking the texture while things happen
//			VK_FencedCheck();
//			VK_DestroyVkTexture(tex->vkimage);
			Z_Free(tex->vkimage);
			tex->vkimage = NULL;
		}
	}

	if (tex->vkimage)
	{
		target = *tex->vkimage;	//can reuse it
		Z_Free(tex->vkimage);
		//we're meant to be replacing the entire thing, so we can just transition from undefined here
//		set_image_layout(vkloadcmd, target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT);

		{
			//images have weird layout representations.
			//we need to use a side-effect of memory barriers in order to convert from one layout to another, so that we can actually use the image.
			VkImageMemoryBarrier imgbarrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
			imgbarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			imgbarrier.newLayout = target.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			imgbarrier.image = target.image;
			imgbarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			imgbarrier.subresourceRange.baseMipLevel = 0;
			imgbarrier.subresourceRange.levelCount = mipcount;
			imgbarrier.subresourceRange.baseArrayLayer = 0;
			imgbarrier.subresourceRange.layerCount = layers;
			imgbarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			imgbarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;

			imgbarrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
			imgbarrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			vkCmdPipelineBarrier(vkloadcmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &imgbarrier);
		}
	}
	else
	{
		target = VK_CreateTexture2DArray(mips->mip[0].width, mips->mip[0].height, layers, mipcount, mips->encoding, mips->type, !!(tex->flags&IF_RENDERTARGET), tex->ident);

		if (target.mem.memory == VK_NULL_HANDLE)
		{
			VK_DestroyVkTexture(&target);
			return false;	//the alloc failed? can't copy to that which does not exist.
		}

		{
			//images have weird layout representations.
			//we need to use a side-effect of memory barriers in order to convert from one layout to another, so that we can actually use the image.
			VkImageMemoryBarrier imgbarrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
			imgbarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			imgbarrier.newLayout = target.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			imgbarrier.image = target.image;
			imgbarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			imgbarrier.subresourceRange.baseMipLevel = 0;
			imgbarrier.subresourceRange.levelCount = mipcount;
			imgbarrier.subresourceRange.baseArrayLayer = 0;
			imgbarrier.subresourceRange.layerCount = layers;
			imgbarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			imgbarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;

			imgbarrier.srcAccessMask = 0;
			imgbarrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			vkCmdPipelineBarrier(vkloadcmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &imgbarrier);
		}
	}

	//figure out how big our staging buffer needs to be
	bci.size = 0;
	for (i = 0; i < mipcount; i++)
	{
		uint32_t blockswidth = (mips->mip[i].width+blockwidth-1) / blockwidth;
		uint32_t blocksheight = (mips->mip[i].height+blockheight-1) / blockheight;
		uint32_t blocksdepth = (mips->mip[i].depth+blockdepth-1) / blockdepth;
		bci.size += blockswidth*blocksheight*blocksdepth*blockbytes;
	}
	bci.flags = 0;
	bci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	bci.queueFamilyIndexCount = 0;
	bci.pQueueFamilyIndices = NULL;

	//FIXME: nvidia's vkCreateBuffer ends up calling NtYieldExecution.
	//which is basically a waste of time, and its hurting framerates.

	//create+map the staging buffer
	VkAssert(vkCreateBuffer(vk.device, &bci, vkallocationcb, &fence->stagingbuffer));
	vkGetBufferMemoryRequirements(vk.device, fence->stagingbuffer, &mem_reqs);
	memAllocInfo.allocationSize = mem_reqs.size;
	memAllocInfo.memoryTypeIndex = vk_find_memory_require(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
	if (VK_SUCCESS != vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &fence->stagingmemory))
	{
		VK_FencedSubmit(fence);
		return false;	//some sort of oom error?
	}
	DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)fence->stagingmemory, "VK_LoadTextureMips");
	VkAssert(vkBindBufferMemory(vk.device, fence->stagingbuffer, fence->stagingmemory, 0));
	VkAssert(vkMapMemory(vk.device, fence->stagingmemory, 0, bci.size, 0, &mapdata));
	if (!mapdata)
		Sys_Error("Unable to map staging image\n");

	bci.size = 0;
	for (i = 0; i < mipcount; i++)
	{
		size_t mipofs = 0;
		VkBufferImageCopy region;
		//figure out the number of 'blocks' in the image.
		//for non-compressed formats this is just the width directly.
		//for compressed formats (ie: s3tc/dxt) we need to round up to deal with npot.
		uint32_t blockswidth = (mips->mip[i].width+blockwidth-1) / blockwidth;
		uint32_t blocksheight = (mips->mip[i].height+blockheight-1) / blockheight;
		uint32_t blocksdepth = (mips->mip[i].depth+blockdepth-1) / blockdepth, z;

		//build it in layers...
		for (z = 0; z < blocksdepth; z++)
		{
			if (mips->mip[i].data)
				memcpy((char*)mapdata + bci.size, (char*)mips->mip[i].data+mipofs, blockswidth*blockbytes*blocksheight*blockdepth);
			else
				memset((char*)mapdata + bci.size, 0, blockswidth*blockbytes*blocksheight*blockdepth);

			//queue up a buffer->image copy for this mip
			region.bufferOffset = bci.size;
			region.bufferRowLength = blockswidth*blockwidth;
			region.bufferImageHeight = blocksheight*blockheight;
			region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			region.imageSubresource.mipLevel = i;
			region.imageSubresource.baseArrayLayer = z*blockdepth;
			region.imageSubresource.layerCount = blockdepth;
			region.imageOffset.x = 0;
			region.imageOffset.y = 0;
			region.imageOffset.z = 0;
			region.imageExtent.width = mips->mip[i].width;
			region.imageExtent.height = mips->mip[i].height;
			region.imageExtent.depth = blockdepth;

			vkCmdCopyBufferToImage(vkloadcmd, fence->stagingbuffer, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
			bci.size += blockdepth*blockswidth*blocksheight*blockbytes;
			mipofs += blockdepth*blockswidth*blocksheight*blockbytes;
		}
	}
	vkUnmapMemory(vk.device, fence->stagingmemory);

	//layouts are annoying. and weird.
	{
		//images have weird layout representations.
		//we need to use a side-effect of memory barriers in order to convert from one layout to another, so that we can actually use the image.
		VkImageMemoryBarrier imgbarrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		imgbarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		imgbarrier.newLayout = target.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		imgbarrier.image = target.image;
		imgbarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		imgbarrier.subresourceRange.baseMipLevel = 0;
		imgbarrier.subresourceRange.levelCount = mipcount;
		imgbarrier.subresourceRange.baseArrayLayer = 0;
		imgbarrier.subresourceRange.layerCount = layers;
		imgbarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imgbarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;

		imgbarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		imgbarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
		vkCmdPipelineBarrier(vkloadcmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &imgbarrier);
	}

	VK_FencedSubmit(fence);

	//FIXME: should probably reuse these samplers.
	if (!target.sampler)
		VK_CreateSampler(tex->flags, &target);

	tex->vkdescriptor = VK_NULL_HANDLE;

	tex->vkimage = Z_Malloc(sizeof(*tex->vkimage));
	*tex->vkimage = target;

	return true;
}
void    VK_DestroyTexture			(texid_t tex)
{
	if (tex->vkimage)
	{	//the gpu may still be drawing the last frame with it (eg: lightmaps, when changing map or restarting video).
		VK_AtFrameEnd(VK_DestroyVkTexture_Delayed, tex->vkimage, sizeof(*tex->vkimage));
		Z_Free(tex->vkimage);
		tex->vkimage = NULL;
	}
	tex->vkdescriptor = VK_NULL_HANDLE;
}




void	VK_R_Init					(void)
{
	uint32_t white[6] = {~0u,~0u,~0u,~0u,~0u,~0u};
	r_blackcubeimage = Image_CreateTexture("***blackcube***", NULL, IF_NEAREST|IF_TEXTYPE_CUBE|IF_NOPURGE);
	Image_Upload(r_blackcubeimage, TF_RGBX32, NULL, NULL, 1, 1, 6, IF_NEAREST|IF_NOMIPMAP|IF_NOGAMMA|IF_TEXTYPE_CUBE);

	r_whitecubeimage = Image_CreateTexture("***whitecube***", NULL, IF_NEAREST|IF_TEXTYPE_CUBE|IF_NOPURGE);
	Image_Upload(r_whitecubeimage, TF_RGBX32, white, NULL, 1, 1, 6, IF_NEAREST|IF_NOMIPMAP|IF_NOGAMMA|IF_TEXTYPE_CUBE);
}
void	VK_R_DeInit					(void)
{
	R_GAliasFlushSkinCache(true);
	Surf_DeInit();
	VK_Shutdown_PostProc();
	VK_DestroySwapChain();
	VKBE_Shutdown();

	R2D_Shutdown();
	Shader_Shutdown();
	Image_Shutdown();
}

void VK_SetupViewPortProjection(qboolean flipy, const float eyematrix[12], const float fovoverrides[4], const float projmatrix[16])
{
	float fov_x, fov_y;
	float fovv_x, fovv_y;

	float fov_l, fov_r, fov_d, fov_u;

	if (eyematrix)
	{
		extern cvar_t in_vraim;
		matrix3x4 basematrix;
		matrix3x4 viewmatrix;
		vec3_t newa;

		if (r_refdef.base_known)
		{	//mod is specifying its own base ang+org.
			Matrix3x4_RM_FromAngles(r_refdef.base_angles, r_refdef.base_origin, basematrix[0]);
		}
		else
		{	//mod provides no info.
			//client will fiddle with input_angles
			newa[0] = newa[2] = 0;	//ignore player pitch+roll. sorry. apply the eye's transform on top.
			newa[1] = r_refdef.viewangles[1];
			if (in_vraim.ival)
				newa[1] -= SHORT2ANGLE(r_refdef.playerview->vrdev[VRDEV_HEAD].angles[YAW]);
			Matrix3x4_RM_FromAngles(newa, r_refdef.vieworg, basematrix[0]);
		}
		Matrix3x4_Multiply(eyematrix, basematrix[0], viewmatrix[0]);
		Matrix3x4_RM_ToVectors(viewmatrix[0], vpn, vright, vup, r_origin);
		VectorNegate(vright, vright);

	}
	else
	{
		AngleVectors (r_refdef.viewangles, vpn, vright, vup);
		VectorCopy (r_refdef.vieworg, r_origin);
	}

//	screenaspect = (float)r_refdef.vrect.width/r_refdef.vrect.height;

	/*view matrix*/
	if (flipy)	//mimic gl and give bottom-up
	{
		vec3_t down;
		VectorNegate(vup, down);
		VectorCopy(down, vup);
		Matrix4x4_CM_ModelViewMatrixFromAxis(r_refdef.m_view, vpn, vright, down, r_refdef.vieworg);
		r_refdef.flipcull = SHADER_CULL_FRONT | SHADER_CULL_BACK;
	}
	else
	{
		Matrix4x4_CM_ModelViewMatrixFromAxis(r_refdef.m_view, vpn, vright, vup, r_refdef.vieworg);
		r_refdef.flipcull = 0;
	}

	if (projmatrix)
	{
		memcpy(r_refdef.m_projection_std, projmatrix, sizeof(r_refdef.m_projection_std));
		memcpy(r_refdef.m_projection_view, projmatrix, sizeof(r_refdef.m_projection_std));
	}
	else
	{
		fov_x = r_refdef.fov_x;//+sin(cl.time)*5;
		fov_y = r_refdef.fov_y;//-sin(cl.time+1)*5;
		fovv_x = r_refdef.fovv_x;
		fovv_y = r_refdef.fovv_y;
		if ((r_refdef.flags & RDF_UNDERWATER) && !(r_refdef.flags & RDF_WATERWARP))
		{
			fov_x *= 1 + (((sin(cl.time * 4.7) + 1) * 0.015) * r_waterwarp.value);
			fov_y *= 1 + (((sin(cl.time * 3.0) + 1) * 0.015) * r_waterwarp.value);
			fovv_x *= 1 + (((sin(cl.time * 4.7) + 1) * 0.015) * r_waterwarp.value);
			fovv_y *= 1 + (((sin(cl.time * 3.0) + 1) * 0.015) * r_waterwarp.value);
		}
		if (fovoverrides)
		{
			fov_l = fovoverrides[0];
			fov_r = fovoverrides[1];
			fov_d = fovoverrides[2];
			fov_u = fovoverrides[3];

			fov_x = fov_r-fov_l;
			fov_y = fov_u-fov_d;

			fovv_x = fov_x;
			fovv_y = fov_y;
			r_refdef.flipcull = ((fov_u < fov_d)^(fov_r < fov_l))?SHADER_CULL_FLIP:0;
		}
		else
		{
			fov_l = -fov_x / 2;
			fov_r = fov_x / 2;
			fov_d = -fov_y / 2;
			fov_u = fov_y / 2;
		}

		if (r_xflip.ival)
		{
			float t = fov_l;
			fov_l = fov_r;
			fov_r = t;
			r_refdef.flipcull ^= SHADER_CULL_FLIP;
			fovv_x *= -1;
		}

		Matrix4x4_CM_Projection_Offset(r_refdef.m_projection_std, fov_l, fov_r, fov_d, fov_u, r_refdef.mindist, r_refdef.maxdist, false);
		Matrix4x4_CM_Projection_Offset(r_refdef.m_projection_view, -fovv_x/2, fovv_x/2, -fovv_y/2, fovv_y/2, r_refdef.mindist, r_refdef.maxdist, false);
	}

	r_refdef.m_projection_view[2+4*0] *= 0.333;
	r_refdef.m_projection_view[2+4*1] *= 0.333;
	r_refdef.m_projection_view[2+4*2] *= 0.333;
	r_refdef.m_projection_view[2+4*3] *= 0.333;
}

void VK_Set2D(void)
{
	if (vk_rt_script_active && vk.rendertarg == &vk_rt_script)
	{	//drawing into a script's render target. 2d coords are the texture's pixels, like gl.
		vid.fbvwidth = vid.fbpwidth = vk_rt_script.width;
		vid.fbvheight = vid.fbpheight = vk_rt_script.height;
		r_refdef.pxrect.maxheight = vk_rt_script.height;
	}
	else
	{
		vid.fbvwidth = vid.width;
		vid.fbvheight = vid.height;
		vid.fbpwidth = vid.pixelwidth;
		vid.fbpheight = vid.pixelheight;
		r_refdef.pxrect.maxheight = vid.pixelheight;
	}

	r_refdef.pxrect.x = 0;
	r_refdef.pxrect.y = 0;
	r_refdef.pxrect.width = vid.fbpwidth;
	r_refdef.pxrect.height = vid.fbpheight;

/*
	{
		VkClearDepthStencilValue val;
		VkImageSubresourceRange range;
		val.depth = 1;
		val.stencil = 0;
		range.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		range.baseArrayLayer = 0;
		range.baseMipLevel = 0;
		range.layerCount = 1;
		range.levelCount = 1;
		vkCmdClearDepthStencilImage(vk.frame->cbuf, vk.depthbuf.image, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, &val, 1, &range);
	}
*/
	
/*
	vkCmdEndRenderPass(vk.frame->cbuf);
	{
		VkRenderPassBeginInfo rpiinfo = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
		VkClearValue	clearvalues[1];
		clearvalues[0].depthStencil.depth = 1.0;
		clearvalues[0].depthStencil.stencil = 0;
		rpiinfo.renderPass = VK_GetRenderPass(RP_CLEARDEPTH);
		rpiinfo.renderArea.offset.x = r_refdef.pxrect.x;
		rpiinfo.renderArea.offset.y = r_refdef.pxrect.y;
		rpiinfo.renderArea.extent.width = r_refdef.pxrect.width;
		rpiinfo.renderArea.extent.height = r_refdef.pxrect.height;
		rpiinfo.framebuffer = vk.frame->backbuf->framebuffer;
		rpiinfo.clearValueCount = 1;
		rpiinfo.pClearValues = clearvalues;
		vkCmdBeginRenderPass(vk.frame->cbuf, &rpiinfo, VK_SUBPASS_CONTENTS_INLINE);
	}
*/
	{
		VkViewport vp[1];
		VkRect2D scissor[1];
		vp[0].x = r_refdef.pxrect.x;
		vp[0].y = r_refdef.pxrect.y;
		vp[0].width = r_refdef.pxrect.width;
		vp[0].height = r_refdef.pxrect.height;
		vp[0].minDepth = 0.0;
		vp[0].maxDepth = 1.0;
		scissor[0].offset.x = r_refdef.pxrect.x;
		scissor[0].offset.y = r_refdef.pxrect.y;
		scissor[0].extent.width = r_refdef.pxrect.width;
		scissor[0].extent.height = r_refdef.pxrect.height;
		vkCmdSetViewport(vk.rendertarg->cbuf, 0, countof(vp), vp);
		vkCmdSetScissor(vk.rendertarg->cbuf, 0, countof(scissor), scissor);
	}

	VKBE_Set2D(true);

	r_refdef.flipcull = 0;
	if (0)
		Matrix4x4_CM_Orthographic(r_refdef.m_projection_std, 0, vid.fbvwidth, 0, vid.fbvheight, -99999, 99999);
	else
		Matrix4x4_CM_Orthographic(r_refdef.m_projection_std, 0, vid.fbvwidth, vid.fbvheight, 0, -99999, 99999);
	Matrix4x4_Identity(r_refdef.m_view);

	BE_SelectEntity(&r_worldentity);
}

static void VK_Shutdown_PostProc(void)
{
	unsigned int i;
	if (vk.device)
	{
		for (i = 0; i < countof(postproc); i++)
			VKBE_RT_Gen(&postproc[i], NULL, 0, 0, true, RT_IMAGEFLAGS);
		vk_rt_script_active = false;
		vk_rt_script.copytexture = NULL;
		vk_rt_script.depthcopytexture = NULL;
		memset(vk_rt_script.mrtcopytexture, 0, sizeof(vk_rt_script.mrtcopytexture));
		VKBE_RT_Gen(&vk_rt_script, NULL, 0, 0, true, RT_IMAGEFLAGS);
		VK_R_BloomShutdown();
		VK_R_SMAAShutdown();
		VKBE_WaterShutdown();
		VKBE_SSAO_Shutdown();
	}

	vk.scenepp_waterwarp = NULL;
	vk.scenepp_antialias = NULL;
	vk.scenepp_easu = NULL;
	vk.scenepp_rcas = NULL;
	vk.scenepp_rescale = NULL;	//was missed, so it dangled after the shaders were flushed (eg: gl->vk vid_restart) and crashed in R2D_Image.
}
static void VK_Init_PostProc(void)
{
	texid_t scenepp_texture_warp, scenepp_texture_edge;
	//this block liberated from the opengl code
	{
#define PP_WARP_TEX_SIZE 64
#define PP_AMP_TEX_SIZE 64
#define PP_AMP_TEX_BORDER 4
		int i, x, y;
		unsigned char pp_warp_tex[PP_WARP_TEX_SIZE*PP_WARP_TEX_SIZE*4];
		unsigned char pp_edge_tex[PP_AMP_TEX_SIZE*PP_AMP_TEX_SIZE*4];

//		scenepp_postproc_cube = r_nulltex;

//		TEXASSIGN(sceneblur_texture, Image_CreateTexture("***postprocess_blur***", NULL, 0));

		TEXASSIGN(scenepp_texture_warp, Image_CreateTexture("***postprocess_warp***", NULL, IF_NOMIPMAP|IF_NOGAMMA|IF_LINEAR));
		TEXASSIGN(scenepp_texture_edge, Image_CreateTexture("***postprocess_edge***", NULL, IF_NOMIPMAP|IF_NOGAMMA|IF_LINEAR));

		// init warp texture - this specifies offset in
		for (y=0; y<PP_WARP_TEX_SIZE; y++)
		{
			for (x=0; x<PP_WARP_TEX_SIZE; x++)
			{
				float fx, fy;

				i = (x + y*PP_WARP_TEX_SIZE) * 4;

				fx = sin(((double)y / PP_WARP_TEX_SIZE) * M_PI * 2);
				fy = cos(((double)x / PP_WARP_TEX_SIZE) * M_PI * 2);

				pp_warp_tex[i  ] = (fx+1.0f)*127.0f;
				pp_warp_tex[i+1] = (fy+1.0f)*127.0f;
				pp_warp_tex[i+2] = 0;
				pp_warp_tex[i+3] = 0xff;
			}
		}

		Image_Upload(scenepp_texture_warp, TF_RGBX32, pp_warp_tex, NULL, PP_WARP_TEX_SIZE, PP_WARP_TEX_SIZE, 1, IF_LINEAR|IF_NOMIPMAP|IF_NOGAMMA);

		// TODO: init edge texture - this is ampscale * 2, with ampscale calculated
		// init warp texture - this specifies offset in
		for (y=0; y<PP_AMP_TEX_SIZE; y++)
		{
			for (x=0; x<PP_AMP_TEX_SIZE; x++)
			{
				float fx = 1, fy = 1;

				i = (x + y*PP_AMP_TEX_SIZE) * 4;

				if (x < PP_AMP_TEX_BORDER)
				{
					fx = (float)x / PP_AMP_TEX_BORDER;
				}
				if (x > PP_AMP_TEX_SIZE - PP_AMP_TEX_BORDER)
				{
					fx = (PP_AMP_TEX_SIZE - (float)x) / PP_AMP_TEX_BORDER;
				}
				
				if (y < PP_AMP_TEX_BORDER)
				{
					fy = (float)y / PP_AMP_TEX_BORDER;
				}
				if (y > PP_AMP_TEX_SIZE - PP_AMP_TEX_BORDER)
				{
					fy = (PP_AMP_TEX_SIZE - (float)y) / PP_AMP_TEX_BORDER;
				}

				//avoid any sudden changes.
				fx=sin(fx*M_PI*0.5);
				fy=sin(fy*M_PI*0.5);

				//lame
				fx = fy = min(fx, fy);

				pp_edge_tex[i  ] = fx * 255;
				pp_edge_tex[i+1] = fy * 255;
				pp_edge_tex[i+2] = 0;
				pp_edge_tex[i+3] = 0xff;
			}
		}

		Image_Upload(scenepp_texture_edge, TF_RGBX32, pp_edge_tex, NULL, PP_AMP_TEX_SIZE, PP_AMP_TEX_SIZE, 1, IF_LINEAR|IF_NOMIPMAP|IF_NOGAMMA);
	}


	vk.scenepp_waterwarp = R_RegisterShader("waterwarp", SUF_NONE,
		"{\n"
			"program underwaterwarp\n"
			"{\n"
				"map $sourcecolour\n"
			"}\n"
			"{\n"
				"map $upperoverlay\n"
			"}\n"
			"{\n"
				"map $loweroverlay\n"
			"}\n"
		"}\n"
		);
	vk.scenepp_waterwarp->defaulttextures->upperoverlay = scenepp_texture_warp;
	vk.scenepp_waterwarp->defaulttextures->loweroverlay = scenepp_texture_edge;

	vk.scenepp_antialias = R_RegisterShader("fte_ppantialias", 0, 
		"{\n"
			"program fxaa\n"
			"{\n"
				"map $sourcecolour\n"
			"}\n"
		"}\n"
		);
}



static qboolean VK_R_RenderScene_Cubemap(struct vk_rendertarg *fb)
{
	int cmapsize = 512;
	int i;
	static vec3_t ang[6] =
				{	{0, -90, 0}, {0, 90, 0},
					{90, 0, 0}, {-90, 0, 0},
					{0, 0, 0}, {0, -180, 0}	};
	vec3_t saveang;
	vec3_t saveorg;

	vrect_t vrect;
	pxrect_t prect;
	extern cvar_t ffov;

	shader_t *shader;
	int facemask;
	extern cvar_t r_projection;
	int osm;
	struct vk_rendertarg_cube *rtc = &vk_rt_cubemap;

	if (!*ffov.string || !strcmp(ffov.string, "0"))
	{
		if (ffov.vec4[0] != scr_fov.value)
		{
			ffov.value = ffov.vec4[0] = scr_fov.value;
			Shader_NeedReload(false);	//gah!
		}
	}

	facemask = 0;
	switch(r_projection.ival)
	{
	default:	//invalid.
		return false;
	case PROJ_STEREOGRAPHIC:
		shader = R_RegisterShader("postproc_stereographic", SUF_NONE,
				"{\n"
					"program postproc_stereographic\n"
					"{\n"
						"map $sourcecube\n"
					"}\n"
				"}\n"
				);

		facemask |= 1<<4; /*front view*/
		if (ffov.value > 70)
		{
			facemask |= (1<<0) | (1<<1); /*side/top*/
			if (ffov.value > 85)
				facemask |= (1<<2) | (1<<3); /*bottom views*/
			if (ffov.value > 300)
				facemask |= 1<<5; /*back view*/
		}
		break;
	case PROJ_FISHEYE:
		shader = R_RegisterShader("postproc_fisheye", SUF_NONE,
				"{\n"
					"program postproc_fisheye\n"
					"{\n"
						"map $sourcecube\n"
					"}\n"
				"}\n"
				);

		//fisheye view sees up to a full sphere
		facemask |= 1<<4; /*front view*/
		if (ffov.value > 77)
			facemask |= (1<<0) | (1<<1) | (1<<2) | (1<<3); /*side/top/bottom views*/
		if (ffov.value > 270)
			facemask |= 1<<5; /*back view*/
		break;
	case PROJ_PANORAMA:
		shader = R_RegisterShader("postproc_panorama", SUF_NONE,
				"{\n"
					"program postproc_panorama\n"
					"{\n"
						"map $sourcecube\n"
					"}\n"
				"}\n"
				);

		//panoramic view needs at most the four sides
		facemask |= 1<<4; /*front view*/
		if (ffov.value > 90)
		{
			facemask |= (1<<0) | (1<<1); /*side views*/
			if (ffov.value > 270)
				facemask |= 1<<5; /*back view*/
		}
		facemask = 0x3f;
		break;
	case PROJ_LAEA:
		shader = R_RegisterShader("postproc_laea", SUF_NONE,
				"{\n"
					"program postproc_laea\n"
					"{\n"
						"map $sourcecube\n"
					"}\n"
				"}\n"
				);

		facemask |= 1<<4; /*front view*/
		if (ffov.value > 90)
		{
			facemask |= (1<<0) | (1<<1) | (1<<2) | (1<<3); /*side/top/bottom views*/
			if (ffov.value > 270)
				facemask |= 1<<5; /*back view*/
		}
		break;

	case PROJ_EQUIRECTANGULAR:
		shader = R_RegisterShader("postproc_equirectangular", SUF_NONE,
				"{\n"
					"program postproc_equirectangular\n"
					"{\n"
						"map $sourcecube\n"
					"}\n"
				"}\n"
				);

		facemask = 0x3f;
#if 0
		facemask |= 1<<4; /*front view*/
		if (ffov.value > 90)
		{
			facemask |= (1<<0) | (1<<1) | (1<<2) | (1<<3); /*side/top/bottom views*/
			if (ffov.value > 270)
				facemask |= 1<<5; /*back view*/
		}
#endif
		break;
	case PROJ_PANINI:
		shader = R_RegisterShader("postproc_panini", SUF_NONE,
				"{\n"
					"program postproc_panini\n"
					"{\n"
						"map $sourcecube\n"
					"}\n"
				"}\n"
				);

		facemask |= 1<<4; /*front view*/
		if (ffov.value > 70)
		{
			facemask |= (1<<0) | (1<<1); /*side/top*/
			if (ffov.value > 85)
				facemask |= (1<<2) | (1<<3); /*bottom views*/
			if (ffov.value > 300)
				facemask |= 1<<5; /*back view*/
		}
		break;
	}

	if (!shader || !shader->prog)
		return false;	//erk. shader failed.

	//FIXME: we should be able to rotate the view

	vrect = r_refdef.vrect;
	prect = r_refdef.pxrect;
//	prect.x = (vrect.x * vid.pixelwidth)/vid.width;
//	prect.width = (vrect.width * vid.pixelwidth)/vid.width;
//	prect.y = (vrect.y * vid.pixelheight)/vid.height;
//	prect.height = (vrect.height * vid.pixelheight)/vid.height;

	if (sh_config.texture_non_power_of_two_pic)
	{
		cmapsize = prect.width > prect.height?prect.width:prect.height;
		if (cmapsize > 4096)//sh_config.texture_maxsize)
			cmapsize = 4096;//sh_config.texture_maxsize;
	}


	r_refdef.flags |= RDF_FISHEYE;
	vid.fbpwidth = vid.fbpheight = cmapsize;

	//FIXME: gl_max_size

	VectorCopy(r_refdef.vieworg, saveorg);
	VectorCopy(r_refdef.viewangles, saveang);
	saveang[2] = 0;

	osm = r_refdef.stereomethod;
	r_refdef.stereomethod = STEREO_OFF;

	VKBE_RT_Gen_Cube(rtc, cmapsize, r_clear.ival?true:false);

	vrect = r_refdef.vrect;	//save off the old vrect

	r_refdef.vrect.width = (cmapsize * vid.fbvwidth) / vid.fbpwidth;
	r_refdef.vrect.height = (cmapsize * vid.fbvheight) / vid.fbpheight;
	r_refdef.vrect.x = 0;
	r_refdef.vrect.y = prect.y;

	ang[0][0] = -saveang[0];
	ang[0][1] = -90;
	ang[0][2] = -saveang[0];

	ang[1][0] = -saveang[0];
	ang[1][1] = 90;
	ang[1][2] = saveang[0];
	ang[5][0] = -saveang[0]*2;

	//in theory, we could use a geometry shader to duplicate the polygons to each face.
	//that would of course require that every bit of glsl had such a geometry shader.
	//it would at least reduce cpu load quite a bit.
	for (i = 0; i < 6; i++)
	{
		if (!(facemask & (1<<i)))
			continue;

		rtc->face[i].nested = true;
		VKBE_RT_Begin(&rtc->face[i]);

		r_refdef.fov_x = 90;
		r_refdef.fov_y = 90;
		r_refdef.viewangles[0] = saveang[0]+ang[i][0];
		r_refdef.viewangles[1] = saveang[1]+ang[i][1];
		r_refdef.viewangles[2] = saveang[2]+ang[i][2];


		VK_SetupViewPortProjection(true, NULL, NULL, NULL);

		/*if (!vk.rendertarg->depthcleared)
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
			vkCmdClearAttachments(vk.frame->cbuf, 1, &clr, 1, &rect);
			vk.rendertarg->depthcleared = true;
		}*/

		VKBE_SelectEntity(&r_worldentity);

		R_SetFrustum (r_refdef.m_projection_std, r_refdef.m_view);
		RQ_BeginFrame();
//		if (!(r_refdef.flags & RDF_NOWORLDMODEL))
//		{
//			if (cl.worldmodel)
//				P_DrawParticles ();
//		}
		Surf_DrawWorld();
		RQ_RenderBatchClear();

		vk.rendertarg->depthcleared = false;

		if (R2D_Flush)
			Con_Printf("no flush\n");

		VKBE_RT_End(&rtc->face[i]);
	}

	r_refdef.vrect = vrect;
	r_refdef.pxrect = prect;
	VectorCopy(saveorg, r_refdef.vieworg);
	r_refdef.stereomethod = osm;

	fb->nested = true;
	VKBE_RT_Begin(fb);

	r_refdef.flipcull = 0;
	VK_Set2D();

	shader->defaulttextures->reflectcube = &rtc->q_colour;

	// draw it through the shader
	if (r_projection.ival == PROJ_EQUIRECTANGULAR)
	{
		//note vr screenshots have requirements here
		R2D_Image(vrect.x, vrect.y, vrect.width, vrect.height, 0, 1, 1, 0, shader);
	}
	else if (r_projection.ival == PROJ_PANORAMA)
	{
		float saspect = .5;
		float taspect = vrect.height / vrect.width * ffov.value / 90;//(0.5 * vrect.width) / vrect.height;
		R2D_Image(vrect.x, vrect.y, vrect.width, vrect.height, -saspect, taspect, saspect, -taspect, shader);
	}
	else if (vrect.width > vrect.height)
	{
		float aspect = (0.5 * vrect.height) / vrect.width;
		R2D_Image(vrect.x, vrect.y, vrect.width, vrect.height, -0.5, aspect, 0.5, -aspect, shader);
	}
	else
	{
		float aspect = (0.5 * vrect.width) / vrect.height;
		R2D_Image(vrect.x, vrect.y, vrect.width, vrect.height, -aspect, 0.5, aspect, -0.5, shader);
	}

	if (R2D_Flush)
		R2D_Flush();

	return true;
}

void VK_R_RenderEye(texid_t image, const pxrect_t *viewport, const vec4_t fovoverride, const float projmatrix[16], const float eyematrix[12])
{
	struct vk_rendertarg *rt;

	VK_SetupViewPortProjection(false, eyematrix, fovoverride, projmatrix);

	rt = &postproc[postproc_buf++%countof(postproc)];
	rt->rpassflags = RP_VR;
	VKBE_RT_Gen(rt, image?image->vkimage:NULL, 320, 200, false, RT_IMAGEFLAGS);
	rt->nested = true;
	VKBE_RT_Begin(rt);


	if (!vk.rendertarg->depthcleared)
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
		vk.rendertarg->depthcleared = true;
	}

	VKBE_SelectEntity(&r_worldentity);

	R_SetFrustum (r_refdef.m_projection_std, r_refdef.m_view);
	RQ_BeginFrame();
//	if (!(r_refdef.flags & RDF_NOWORLDMODEL))
//	{
//		if (cl.worldmodel)
//			P_DrawParticles ();
//	}
	Surf_DrawWorld();
	RQ_RenderBatchClear();

	vk.rendertarg->depthcleared = false;

	VKBE_RT_End(rt);
	rt->rpassflags &= ~RP_VR;
}

//starts the next post-processing step: into another offscreen target if there's more to come after it, or straight to the screen if not.
//rect gets the area to draw to. returns the target.
static struct vk_rendertarg *VK_PostProc_Begin(struct vk_rendertarg *rtscreen, qboolean more, uint32_t width, uint32_t height, vrect_t *rect)
{
	struct vk_rendertarg *rt;
	if (!more)
	{
		*rect = r_refdef.vrect;
		return rtscreen;
	}
	rt = &postproc[postproc_buf++%countof(postproc)];
	rt->rpassflags = RP_NODEPTH;
	if ((r_refdef.flags & RDF_BLOOM) && vk.hdr.glow > 0)	//bloom's still to come, and needs the alpha.
		rt->rpassflags |= RP_FP16;
	rt->glowmask = false;	//(only the scene gets drawn with it)
	VKBE_RT_Gen(rt, NULL, width, height, false, RT_IMAGEFLAGS);
	rt->nested = false;
	VKBE_RT_Begin(rt);
	rect->x = 0;
	rect->y = 0;
	rect->width = vid.width;
	rect->height = vid.height;
	return rt;
}
static void VK_PostProc_End(struct vk_rendertarg *rt, struct vk_rendertarg *rtscreen)
{
	if (R2D_Flush)
		R2D_Flush();
	if (rt != rtscreen)
		VKBE_RT_End(rt);
}

void	VK_R_RenderView				(void)
{
	extern unsigned int r_viewcontents;
	struct vk_rendertarg *rt, *rtscreen = vk.rendertarg;
	extern cvar_t r_fxaa;
	extern	cvar_t r_renderscale, r_postprocshader, r_upscale, r_upscale_sharpness;
	qboolean upscale = false;
	uint32_t outwidth, outheight;	//size of the view on screen, before any render scale
	vrect_t rect;
	qboolean glowmask;
	float renderscale = r_renderscale.value;
	shader_t *custompostproc;
	//when a script has pointed us at a render target, draw straight into it (like gl does), skipping post-processing.
	qboolean toscripttarget;
	qboolean depthonlytarget = false;
	int pixwidth, pixheight, virtwidth, virtheight;
	texid_t depthtex = r_nulltex;
	unsigned int dw = 0, dh = 0;

	if (*r_refdef.rt_depth.texname)
	{	//VF_RT_DEPTH: the scene's depth gets copied into this texture.
		depthtex = R2D_RT_GetTexture(r_refdef.rt_depth.texname, &dw, &dh);
		if (!TEXVALID(depthtex) || !depthtex->vkimage || !dw || !dh)
			depthtex = r_nulltex;
	}
	if (vk_rt_script_active && vk.rendertarg == &vk_rt_script)
	{
		if (depthtex && (dw != vk_rt_script.width || dh != vk_rt_script.height))
		{
			Con_DPrintf(CON_WARNING"RT: destcolour and depth render targets are of different sizes\n");
			depthtex = r_nulltex;
		}
		vk_rt_script.depthcopytexture = depthtex;
	}
	else if (depthtex && !*r_refdef.rt_destcolour[0].texname && vk.frame && vk.rendertarg)
	{	//depth with no colour. use a temporary target just for this view.
		depthonlytarget = VK_RT_Script_Start(dw, dh, NULL, NULL, 0, depthtex);
	}
	toscripttarget = vk_rt_script_active && vk.rendertarg == &vk_rt_script;
	pixwidth = toscripttarget?vk_rt_script.width:vid.pixelwidth;
	pixheight = toscripttarget?vk_rt_script.height:vid.pixelheight;
	virtwidth = toscripttarget?vk_rt_script.width:vid.width;
	virtheight = toscripttarget?vk_rt_script.height:vid.height;

	if (r_norefresh.value || !vid.fbpwidth || !vid.fbpheight)
	{
		if (depthonlytarget)
			VK_RT_Script_End();
		VK_Set2D ();
		return;
	}

	VKBE_Set2D(false);

	Surf_SetupFrame();

	if (!toscripttarget && vid.vr && vid.vr->Render(VK_R_RenderEye))
	{
		VK_Set2D ();
		return;
	}

	//check if we can do underwater warp
	if (cls.protocol != CP_QUAKE2)	//quake2 tells us directly
	{
		if (r_viewcontents & FTECONTENTS_FLUID)
			r_refdef.flags |= RDF_UNDERWATER;
		else
			r_refdef.flags &= ~RDF_UNDERWATER;
	}
	if (r_refdef.flags & RDF_UNDERWATER)
	{
		extern cvar_t r_projection;
		if (!r_waterwarp.value || r_projection.ival)
			r_refdef.flags &= ~RDF_UNDERWATER;	//no warp at all
		else if (r_waterwarp.value > 0)
			r_refdef.flags |= RDF_WATERWARP;	//try fullscreen warp instead if we can
	}

	if (!r_refdef.globalfog.density)
	{
		extern cvar_t r_fog_linear;

		int fogtype = ((r_refdef.flags & RDF_UNDERWATER) && cl.fog[FOGTYPE_WATER].density)?FOGTYPE_WATER:FOGTYPE_AIR;
		CL_BlendFog(&r_refdef.globalfog, &cl.oldfog[fogtype], realtime, &cl.fog[fogtype]);
		if (!r_fog_linear.ival)
			r_refdef.globalfog.density /= 64;	//FIXME
	}

	custompostproc = NULL;
	if ((r_refdef.flags & RDF_NOWORLDMODEL) || toscripttarget)
		renderscale = 1;	//with no worldmodel, this is probably meant to be transparent so make sure that there's no post-proc stuff messing up transparencies.
	else
	{
		if (*r_postprocshader.string)
		{
			custompostproc = R_RegisterCustom(NULL, r_postprocshader.string, SUF_NONE, NULL, NULL);
			if (custompostproc)
				r_refdef.flags |= RDF_CUSTOMPOSTPROC;
		}

		if (r_fxaa.ival) //overlays will have problems.
			r_refdef.flags |= RDF_ANTIALIAS;

		if (R_CanBloom() || vk.hdr.glow > 0)	//(vid_hdr_color_glow's halo is made along with bloom's)
			r_refdef.flags |= RDF_BLOOM;

		if (vid_hardwaregamma.ival == 4 && (v_gamma.value!=1||v_contrast.value!=1||v_contrastboost.value!=1||v_brightness.value!=0))
			r_refdef.flags |= RDF_SCENEGAMMA;
	}

	if (toscripttarget)	//not supported when drawing into a script's texture (gl doesn't either).
		r_refdef.flags &= ~(RDF_ALLPOSTPROC|RDF_RENDERSCALE);

	//
	// figure out the viewport
	//
	{
		int x = r_refdef.vrect.x * pixwidth/virtwidth;
		int x2 = (r_refdef.vrect.x + r_refdef.vrect.width) * pixwidth/virtwidth;
		int y = (r_refdef.vrect.y) * pixheight/virtheight;
		int y2 = ((int)(r_refdef.vrect.y + r_refdef.vrect.height)) * pixheight/virtheight;

		if (!toscripttarget)
		{	// fudge around because of frac screen scale
			if (x > 0)
				x--;
			if (x2 < pixwidth)
				x2++;
			if (y > 0)	//was 'y < 0', which pushed negative offsets further out (and gave an invalid negative scissor).
				y--;
			if (y2 < pixheight)
				y2++;
		}
		else
		{	//keep the scissor inside the texture.
			if (x < 0)
				x = 0;
			if (y < 0)
				y = 0;
			if (x2 > pixwidth)
				x2 = pixwidth;
			if (y2 > pixheight)
				y2 = pixheight;
		}

		r_refdef.pxrect.x = x;
		r_refdef.pxrect.y = y;
		r_refdef.pxrect.width = x2 - x;
		r_refdef.pxrect.height = y2 - y;
		r_refdef.pxrect.maxheight = pixheight;
	}

	outwidth = r_refdef.pxrect.width;
	outheight = r_refdef.pxrect.height;
	if (!toscripttarget && (renderscale != 1.0 || vk.multisamplebits != VK_SAMPLE_COUNT_1_BIT))
	{
		r_refdef.flags |= RDF_RENDERSCALE;
		upscale = r_upscale.ival && renderscale > 0 && renderscale < 1;
		if (renderscale < 0)
			renderscale *= -1;
		r_refdef.pxrect.width *= renderscale;
		r_refdef.pxrect.height *= renderscale;
		r_refdef.pxrect.maxheight = r_refdef.pxrect.height;
	}

	if (r_refdef.pxrect.width <= 0 || r_refdef.pxrect.height <= 0)
	{
		if (depthonlytarget)
		{
			VK_RT_Script_End();
			VK_Set2D();
		}
		return;	//you're not allowed to do that, dude.
	}

	//msaa: the scene is drawn into a multisampled postproc target (see RDF_RENDERSCALE above) which resolves when its renderpass ends.
	//VF_RT_DESTCOLOUR: handled via vk_rt_script, which is already the active target here.

	postproc_buf = 0;
	if (r_refdef.flags & (RDF_ALLPOSTPROC|RDF_RENDERSCALE|RDF_SCENEGAMMA))
	{
		r_refdef.pxrect.x = 0;
		r_refdef.pxrect.y = 0;
		rt = &postproc[postproc_buf++%countof(postproc)];
		rt->rpassflags = 0;
		if (vk.multisamplebits!=VK_SAMPLE_COUNT_1_BIT)
			rt->rpassflags |= RP_MULTISAMPLE;
		if (r_refdef.flags&RDF_SCENEGAMMA)	//if we're doing scenegamma here, use an fp16 target for extra precision
			rt->rpassflags |= RP_FP16;
		rt->glowmask = (r_refdef.flags&RDF_BLOOM) && vk.hdr.glow > 0;
		if (rt->glowmask)	//bloom mustn't see what vid_hdr_color_glow adds, and that's kept in the alpha channel, which vid_hdr 1's format doesn't have.
			rt->rpassflags |= RP_FP16;
		VKBE_RT_Gen(rt, NULL, r_refdef.pxrect.width, r_refdef.pxrect.height, false, (r_renderscale.value < 0)?RT_IMAGEFLAGS-IF_LINEAR+IF_NEAREST:RT_IMAGEFLAGS);
	}
	else
		rt = rtscreen;

	if (!(r_refdef.flags & RDF_NOWORLDMODEL) && VK_R_RenderScene_Cubemap(rt))
	{
		rt->glowmask = false;	//(the cubemap doesn't have it)
	}
	else
	{
		R_PROF_BEGIN(prof_scene, "scene");
		VK_SetupViewPortProjection(false, NULL, NULL, NULL);

		if (rt != rtscreen)
		{
			rt->nested = true;	//water etc draws its reflections as it comes to them.
			VKBE_RT_Begin(rt);
		}
		else
		{
			VkViewport vp[1];
			VkRect2D scissor[1];
			vp[0].x = r_refdef.pxrect.x;
			vp[0].y = r_refdef.pxrect.y;
			vp[0].width = r_refdef.pxrect.width;
			vp[0].height = r_refdef.pxrect.height;
			vp[0].minDepth = 0.0;
			vp[0].maxDepth = 1.0;
			scissor[0].offset.x = r_refdef.pxrect.x;
			scissor[0].offset.y = r_refdef.pxrect.y;
			scissor[0].extent.width = r_refdef.pxrect.width;
			scissor[0].extent.height = r_refdef.pxrect.height;
			vkCmdSetViewport(vk.rendertarg->cbuf, 0, countof(vp), vp);
			vkCmdSetScissor(vk.rendertarg->cbuf, 0, countof(scissor), scissor);
		}

		if (!vk.rendertarg->depthcleared)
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
			vk.rendertarg->depthcleared = true;
		}

		VKBE_SelectEntity(&r_worldentity);

		R_SetFrustum (r_refdef.m_projection_std, r_refdef.m_view);
		RQ_BeginFrame();
//		if (!(r_refdef.flags & RDF_NOWORLDMODEL))
//		{
//			if (cl.worldmodel)
//				P_DrawParticles ();
//		}
		Surf_DrawWorld();
		RQ_RenderBatchClear();

		vk.rendertarg->depthcleared = false;

		VK_Set2D ();

		if (rt != rtscreen)
			VKBE_RT_End(rt);
		R_PROF_END(prof_scene);
	}

	if ((r_refdef.flags & RDF_ALLPOSTPROC) || upscale)
	{
		R_PROF_BEGIN(prof_post, "post-processing");
		if (!vk.scenepp_waterwarp)
			VK_Init_PostProc();
		glowmask = rt->glowmask;
		//FIXME: chain renderpasses as required.

		if (r_refdef.flags & RDF_SCENEGAMMA)
		{
			shader_t *s = R_RegisterShader("fte_scenegamma", 0,
				"{\n"
					"program defaultgammacb\n"
					"affine\n"
					"{\n"
						"map $sourcecolour\n"
						"nodepthtest\n"
					"}\n"
				"}\n"
				);

			r_refdef.flags &= ~RDF_SCENEGAMMA;
			vk.sourcecolour = &rt->q_colour;
			rt = VK_PostProc_Begin(rtscreen, (r_refdef.flags & RDF_ALLPOSTPROC) || upscale, rt->width, rt->height, &rect);
			R2D_ImageColours (v_gammainverted.ival?v_gamma.value:(1/v_gamma.value), v_contrast.value, v_brightness.value, v_contrastboost.value);
			R2D_Image(rect.x, rect.y, rect.width, rect.height, 0, 0, 1, 1, s);
			R2D_ImageColours (1, 1, 1, 1);
			VK_PostProc_End(rt, rtscreen);
		}

		if (r_refdef.flags & RDF_WATERWARP)
		{
			r_refdef.flags &= ~RDF_WATERWARP;
			vk.sourcecolour = &rt->q_colour;
			rt = VK_PostProc_Begin(rtscreen, (r_refdef.flags & RDF_ALLPOSTPROC) || upscale, rt->width, rt->height, &rect);
			R2D_Image(rect.x, rect.y, rect.width, rect.height, 0, 0, 1, 1, vk.scenepp_waterwarp);
			VK_PostProc_End(rt, rtscreen);
		}
		if (r_refdef.flags & RDF_CUSTOMPOSTPROC)
		{
			r_refdef.flags &= ~RDF_CUSTOMPOSTPROC;
			vk.sourcecolour = &rt->q_colour;
			rt = VK_PostProc_Begin(rtscreen, (r_refdef.flags & RDF_ALLPOSTPROC) || upscale, rt->width, rt->height, &rect);
			R2D_Image(rect.x, rect.y, rect.width, rect.height, 0, 1, 1, 0, custompostproc);
			VK_PostProc_End(rt, rtscreen);
		}
		if (r_refdef.flags & RDF_ANTIALIAS)
		{
			shader_t *s = vk.scenepp_antialias;
			R_PROF_BEGIN(prof_aa, "anti-aliasing");
			if (r_fxaa.ival >= 2)
				s = R_SMAA_BlendShader(VK_R_SMAAWeights(&rt->q_colour));
			r_refdef.flags &= ~RDF_ANTIALIAS;
			R2D_ImageColours(rt->width, rt->height, 1, 1);
			vk.sourcecolour = &rt->q_colour;
			rt = VK_PostProc_Begin(rtscreen, (r_refdef.flags & RDF_ALLPOSTPROC) || upscale, rt->width, rt->height, &rect);
			R2D_Image(rect.x, rect.y, rect.width, rect.height, 0, 1, 1, 0, s);
			R2D_ImageColours(1, 1, 1, 1);
			VK_PostProc_End(rt, rtscreen);
			R_PROF_END(prof_aa);
		}
		if (r_refdef.flags & RDF_BLOOM)
		{
			R_PROF_BEGIN(prof_bloom, "bloom");
			{
				struct vk_rendertarg *src = rt;
				VK_R_BloomMake(&src->q_colour, glowmask);
				r_refdef.flags &= ~RDF_BLOOM;
				rt = VK_PostProc_Begin(rtscreen, upscale, src->width, src->height, &rect);
				VK_R_BloomCombine(&src->q_colour, glowmask, rect.x, rect.y, rect.width, rect.height);
				VK_PostProc_End(rt, rtscreen);
			}
			R_PROF_END(prof_bloom);
		}
		if (upscale)
		{	//everything above happens at the lower resolution, the hud at the full one.
			float linear = (vid.flags & VID_SRGB_FB_LINEAR)?1:0;
			float sharp = bound(0, r_upscale_sharpness.value, 1);
			//looked up every time: it's a cheap hash lookup, and a cached pointer goes stale whenever the shader system is flushed.
			vk.scenepp_easu = R_RegisterShader("fte_fsr_easu", 0,
				"{\n"
					"program fsr_easu\n"
					"{\n"
						"map $sourcecolour\n"
						"nodepthtest\n"
					"}\n"
				"}\n"
				);
			vk.scenepp_rcas = R_RegisterShader("fte_fsr_rcas", 0,
				"{\n"
					"program fsr_rcas\n"
					"{\n"
						"map $sourcecolour\n"
						"nodepthtest\n"
					"}\n"
				"}\n"
				);
			{
				R_PROF_BEGIN(prof_upscale, "upscale");
				vk.sourcecolour = &rt->q_colour;
				rt = VK_PostProc_Begin(rtscreen, sharp > 0, outwidth, outheight, &rect);
				R2D_ImageColours(0, linear, 0, 1);
				R2D_Image(rect.x, rect.y, rect.width, rect.height, 0, 0, 1, 1, vk.scenepp_easu);
				VK_PostProc_End(rt, rtscreen);
				if (sharp > 0)
				{
					vk.sourcecolour = &rt->q_colour;
					rt = VK_PostProc_Begin(rtscreen, false, 0, 0, &rect);
					R2D_ImageColours(sharp, linear, 0, 1);
					R2D_Image(rect.x, rect.y, rect.width, rect.height, 0, 0, 1, 1, vk.scenepp_rcas);
					VK_PostProc_End(rt, rtscreen);
				}
				R2D_ImageColours(1, 1, 1, 1);
				R_PROF_END(prof_upscale);
			}
		}
		R_PROF_END(prof_post);
	}
	else if (r_refdef.flags & RDF_RENDERSCALE)
	{
		//look it up every time: it's a cheap hash lookup, and a cached pointer goes stale whenever the shader system is flushed.
		vk.scenepp_rescale = R_RegisterShader("fte_rescaler", 0, 
				"{\n"
					"program default2d\n"
					"{\n"
						"map $sourcecolour\n"
					"}\n"
				"}\n"
				);
		vk.sourcecolour = &rt->q_colour;
		rt = rtscreen;
		R2D_Image(r_refdef.vrect.x, r_refdef.vrect.y, r_refdef.vrect.width, r_refdef.vrect.height, 0, 0, 1, 1, vk.scenepp_rescale);
		R2D_Flush();
	}
	if (depthonlytarget)
	{	//copies the depth out, and goes back to whatever we were drawing to before.
		VK_RT_Script_End();
		VK_Set2D();
	}

	//restore whatever source textures the scripts asked for (postproc above borrowed them).
	VKBE_RenderToTextureUpdate2d(false);
}


typedef struct
{
	uint32_t imageformat;
	uint32_t imagestride;
	uint32_t imagewidth;
	uint32_t imageheight;
	VkBuffer buffer;
	size_t memsize;
	VkDeviceMemory memory;
	VkImage tempimage;	//only if it needed converting first
	VkDeviceMemory tempmemory;
	void (*gotrgbdata) (void *rgbdata, intptr_t bytestride, size_t width, size_t height, enum uploadfmt fmt);
} vkscreencapture_t;

static void VKVID_CopiedRGBData (void*ctx)
{	//some fence got hit, we did our copy, data is now cpu-visible, cache-willing.
	vkscreencapture_t *capt = ctx;
	void *imgdata;
	VkAssert(vkMapMemory(vk.device, capt->memory, 0, capt->memsize, 0, &imgdata));
	capt->gotrgbdata(imgdata, capt->imagestride, capt->imagewidth, capt->imageheight, capt->imageformat);
	vkUnmapMemory(vk.device, capt->memory);
	vkDestroyBuffer(vk.device, capt->buffer, vkallocationcb);
	vkFreeMemory(vk.device, capt->memory, vkallocationcb);
	if (capt->tempimage)
	{
		vkDestroyImage(vk.device, capt->tempimage, vkallocationcb);
		vkFreeMemory(vk.device, capt->tempmemory, vkallocationcb);
	}
}
void VKVID_QueueGetRGBData			(void (*gotrgbdata) (void *rgbdata, intptr_t bytestride, size_t width, size_t height, enum uploadfmt fmt))
{
	//should be half way through rendering
	vkscreencapture_t *capt;
	struct vk_rendertarg *rt;
	VkImage src;
	VkImageLayout rtlayout;

	VkBufferImageCopy icpy;

	VkMemoryRequirements mem_reqs;
	VkMemoryAllocateInfo memAllocInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};


	if (!VK_SCR_GrabBackBuffer())
		return;

	if (!vk.frame->backbuf->colour.width || !vk.frame->backbuf->colour.height)
		return; //erm, some kind of error?

	capt = VK_AtFrameEnd(VKVID_CopiedRGBData, NULL, sizeof(*capt));
	capt->gotrgbdata = gotrgbdata;
	capt->tempimage = VK_NULL_HANDLE;

	capt->imageformat = TF_BGRA32;
	capt->imagestride = vk.frame->backbuf->colour.width*4;	//vulkan is top-down, so this should be positive.
	capt->imagewidth = vk.frame->backbuf->colour.width;
	capt->imageheight = vk.frame->backbuf->colour.height;

	bci.flags = 0;
	bci.size = capt->memsize = capt->imagewidth*capt->imageheight*4;
	bci.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	bci.queueFamilyIndexCount = 0;
	bci.pQueueFamilyIndices = NULL;

	VkAssert(vkCreateBuffer(vk.device, &bci, vkallocationcb, &capt->buffer));
	vkGetBufferMemoryRequirements(vk.device, capt->buffer, &mem_reqs);
	memAllocInfo.allocationSize = mem_reqs.size;
	memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
	if (memAllocInfo.memoryTypeIndex == ~0u)
		memAllocInfo.memoryTypeIndex = vk_find_memory_require(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
	VkAssert(vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &capt->memory));
	DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)capt->memory, "VKVID_QueueGetRGBData");
	VkAssert(vkBindBufferMemory(vk.device, capt->buffer, capt->memory, 0));

	rt = vk.frame->backbuf;
	rtlayout = (rt->rpassflags&RP_SAMPLED)?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	if (R2D_Flush)
		R2D_Flush();
	vkCmdEndRenderPass(rt->cbuf);	//can't copy things in the middle of one.

	src = rt->colour.image;
	set_image_layout(rt->cbuf, src, VK_IMAGE_ASPECT_COLOR_BIT,
			rtlayout, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	if (vk.backbufformat != VK_FORMAT_B8G8R8A8_UNORM && vk.backbufformat != VK_FORMAT_B8G8R8A8_SRGB)
	{	//other formats need converting to something that the video code can cope with (and might not even be the same size).
		VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
		VkImageBlit iblt;
		ici.imageType = VK_IMAGE_TYPE_2D;
		ici.format = (vid.flags & VID_SRGB_FB)?VK_FORMAT_B8G8R8A8_SRGB:VK_FORMAT_B8G8R8A8_UNORM;
		ici.extent.width = capt->imagewidth;
		ici.extent.height = capt->imageheight;
		ici.extent.depth = 1;
		ici.mipLevels = 1;
		ici.arrayLayers = 1;
		ici.samples = VK_SAMPLE_COUNT_1_BIT;
		ici.tiling = VK_IMAGE_TILING_OPTIMAL;
		ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		VkAssert(vkCreateImage(vk.device, &ici, vkallocationcb, &capt->tempimage));
		vkGetImageMemoryRequirements(vk.device, capt->tempimage, &mem_reqs);
		memAllocInfo.allocationSize = mem_reqs.size;
		memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (memAllocInfo.memoryTypeIndex == ~0u)
			memAllocInfo.memoryTypeIndex = vk_find_memory_require(mem_reqs.memoryTypeBits, 0);
		VkAssert(vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &capt->tempmemory));
		VkAssert(vkBindImageMemory(vk.device, capt->tempimage, capt->tempmemory, 0));

		set_image_layout(rt->cbuf, capt->tempimage, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_UNDEFINED, 0, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
		memset(&iblt, 0, sizeof(iblt));
		iblt.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		iblt.srcSubresource.layerCount = 1;
		iblt.srcOffsets[1].x = capt->imagewidth;
		iblt.srcOffsets[1].y = capt->imageheight;
		iblt.srcOffsets[1].z = 1;
		iblt.dstSubresource = iblt.srcSubresource;
		iblt.dstOffsets[1] = iblt.srcOffsets[1];
		vkCmdBlitImage(rt->cbuf, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, capt->tempimage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &iblt, VK_FILTER_NEAREST);
		set_image_layout(rt->cbuf, capt->tempimage, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
		src = capt->tempimage;
	}

	icpy.bufferOffset = 0;
	icpy.bufferRowLength = 0;	//packed
	icpy.bufferImageHeight = 0;	//packed
	icpy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	icpy.imageSubresource.mipLevel = 0;
	icpy.imageSubresource.baseArrayLayer = 0;
	icpy.imageSubresource.layerCount = 1;
	icpy.imageOffset.x = 0;
	icpy.imageOffset.y = 0;
	icpy.imageOffset.z = 0;
	icpy.imageExtent.width = capt->imagewidth;
	icpy.imageExtent.height = capt->imageheight;
	icpy.imageExtent.depth = 1;

	vkCmdCopyImageToBuffer(rt->cbuf, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, capt->buffer, 1, &icpy);

	set_image_layout(rt->cbuf, rt->colour.image, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
			rtlayout, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
	vkCmdBeginRenderPass(rt->cbuf, &rt->restartinfo, VK_SUBPASS_CONTENTS_INLINE);
}

char	*VKVID_GetRGBInfo			(int *bytestride, int *truevidwidth, int *truevidheight, enum uploadfmt *fmt)
{
	//in order to deal with various backbuffer formats (like half-float) etc, we play safe and blit the framebuffer to a safe format.
	//we then transfer that into a buffer that we can then directly read.
	//and then we allocate a C buffer that we then copy it into...
	//so yeah, 3 copies. life sucks.
	//blit requires support for VK_IMAGE_USAGE_TRANSFER_DST_BIT on our image, which means we need optimal, which means we can't directly map it, which means we need the buffer copy too.
	//this might be relaxed on mobile, but who really takes screenshots on mobiles anyway?!? anyway, video capture shouldn't be using this either way so top performance isn't a concern
	if (VK_SCR_GrabBackBuffer())
	{
		VkImageLayout framebufferlayout = vk.hdr.mode?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:(vk.frame->skippresent && vk.skip.copied[vk.frame->skipimage])?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;//vk.frame->backbuf->colour.layout;

		void *imgdata, *outdata;
		struct vk_fencework *fence = VK_FencedBegin(NULL, 0);
		VkImage tempimage;
		VkDeviceMemory tempmemory;
		VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
		VkBuffer tempbuffer;
		VkDeviceMemory tempbufmemory;
		VkMemoryRequirements mem_reqs;
		VkMemoryAllocateInfo memAllocInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
		VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
		//VkFormatProperties vkfmt;

		ici.flags = 0;
		ici.imageType = VK_IMAGE_TYPE_2D;
		/*vkGetPhysicalDeviceFormatProperties(vk.gpu, VK_FORMAT_B8G8R8_UNORM, &vkfmt);
		if ((vkfmt.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) && (vkfmt.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT_KHR))
		{	//if we can do BGR, then use it, because that's what most PC file formats use, like tga.
			//we don't really want alpha data anyway.
			if (vid.flags & VID_SRGB_FB)
				ici.format = VK_FORMAT_B8G8R8_SRGB;
			else
				ici.format = VK_FORMAT_B8G8R8_UNORM;
		}
		else*/
		{	//otherwise lets just get bgra data.
			if (vid.flags & VID_SRGB_FB)
				ici.format = VK_FORMAT_B8G8R8A8_SRGB;
			else
				ici.format = VK_FORMAT_B8G8R8A8_UNORM;
		}
		ici.extent.width = vid.pixelwidth;
		ici.extent.height = vid.pixelheight;
		ici.extent.depth = 1;
		ici.mipLevels = 1;
		ici.arrayLayers = 1;
		ici.samples = VK_SAMPLE_COUNT_1_BIT;
		ici.tiling = VK_IMAGE_TILING_OPTIMAL;
		ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		ici.queueFamilyIndexCount = 0;
		ici.pQueueFamilyIndices = NULL;
		ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		VkAssert(vkCreateImage(vk.device, &ici, vkallocationcb, &tempimage));
		DebugSetName(VK_OBJECT_TYPE_IMAGE, (uint64_t)tempimage, "VKVID_GetRGBInfo staging");
		vkGetImageMemoryRequirements(vk.device, tempimage, &mem_reqs);
		memAllocInfo.allocationSize = mem_reqs.size;
		memAllocInfo.memoryTypeIndex = vk_find_memory_require(mem_reqs.memoryTypeBits, 0);
		VkAssert(vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &tempmemory));
		DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)tempmemory, "VKVID_GetRGBInfo staging");
		VkAssert(vkBindImageMemory(vk.device, tempimage, tempmemory, 0));

		bci.flags = 0;
		bci.size = vid.pixelwidth*vid.pixelheight*4;
		bci.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
		bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		bci.queueFamilyIndexCount = 0;
		bci.pQueueFamilyIndices = NULL;

		VkAssert(vkCreateBuffer(vk.device, &bci, vkallocationcb, &tempbuffer));
		DebugSetName(VK_OBJECT_TYPE_BUFFER, (uint64_t)tempbuffer, "VKVID_GetRGBInfo buffer");
		vkGetBufferMemoryRequirements(vk.device, tempbuffer, &mem_reqs);
		memAllocInfo.allocationSize = mem_reqs.size;
		memAllocInfo.memoryTypeIndex = vk_find_memory_try(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
		if (memAllocInfo.memoryTypeIndex == ~0u)
			memAllocInfo.memoryTypeIndex = vk_find_memory_require(mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
		VkAssert(vkAllocateMemory(vk.device, &memAllocInfo, vkallocationcb, &tempbufmemory));
		DebugSetName(VK_OBJECT_TYPE_DEVICE_MEMORY, (uint64_t)tempbufmemory, "VKVID_GetRGBInfo buffer");
		VkAssert(vkBindBufferMemory(vk.device, tempbuffer, tempbufmemory, 0));


		set_image_layout(fence->cbuf, vk.frame->backbuf->colour.image, VK_IMAGE_ASPECT_COLOR_BIT,
				framebufferlayout, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
		set_image_layout(fence->cbuf, tempimage, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_UNDEFINED, 0, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
		{
			VkImageBlit iblt;
			iblt.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			iblt.srcSubresource.mipLevel = 0;
			iblt.srcSubresource.baseArrayLayer = 0;
			iblt.srcSubresource.layerCount = 1;
			iblt.srcOffsets[0].x = 0;
			iblt.srcOffsets[0].y = 0;
			iblt.srcOffsets[0].z = 0;
			iblt.srcOffsets[1].x = vid.pixelwidth;
			iblt.srcOffsets[1].y = vid.pixelheight;
			iblt.srcOffsets[1].z = 1;
			iblt.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			iblt.dstSubresource.mipLevel = 0;
			iblt.dstSubresource.baseArrayLayer = 0;
			iblt.dstSubresource.layerCount = 1;
			iblt.dstOffsets[0].x = 0;
			iblt.dstOffsets[0].y = 0;
			iblt.dstOffsets[0].z = 0;
			iblt.dstOffsets[1].x = vid.pixelwidth;
			iblt.dstOffsets[1].y = vid.pixelheight;
			iblt.dstOffsets[1].z = 1;

			vkCmdBlitImage(fence->cbuf, vk.frame->backbuf->colour.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tempimage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &iblt, VK_FILTER_LINEAR);
		}
		set_image_layout(fence->cbuf, vk.frame->backbuf->colour.image, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
				framebufferlayout, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
		set_image_layout(fence->cbuf, tempimage, VK_IMAGE_ASPECT_COLOR_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);

		{
			VkBufferImageCopy icpy;
			icpy.bufferOffset = 0;
			icpy.bufferRowLength = 0;	//packed
			icpy.bufferImageHeight = 0;	//packed
			icpy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			icpy.imageSubresource.mipLevel = 0;
			icpy.imageSubresource.baseArrayLayer = 0;
			icpy.imageSubresource.layerCount = 1;
			icpy.imageOffset.x = 0;
			icpy.imageOffset.y = 0;
			icpy.imageOffset.z = 0;
			icpy.imageExtent.width = ici.extent.width;
			icpy.imageExtent.height = ici.extent.height;
			icpy.imageExtent.depth = 1;

			vkCmdCopyImageToBuffer(fence->cbuf, tempimage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tempbuffer, 1, &icpy);
		}

		VK_FencedSync(fence);

		outdata = BZ_Malloc(4*ici.extent.width*ici.extent.height);
		if (ici.format == VK_FORMAT_B8G8R8_SRGB || ici.format == VK_FORMAT_B8G8R8_UNORM)
			*fmt = PTI_BGR8;
		else if (ici.format == VK_FORMAT_R8G8B8_SRGB || ici.format == VK_FORMAT_R8G8B8_UNORM)
			*fmt = PTI_RGB8;
		else if (ici.format == VK_FORMAT_R8G8B8A8_SRGB || ici.format == VK_FORMAT_R8G8B8A8_UNORM)
			*fmt = PTI_RGBA8;
		else
			*fmt = PTI_BGRA8;
		*bytestride = ici.extent.width*4;
		*truevidwidth = ici.extent.width;
		*truevidheight = ici.extent.height;

		VkAssert(vkMapMemory(vk.device, tempbufmemory, 0, 4*ici.extent.width*ici.extent.height, 0, &imgdata));
		memcpy(outdata, imgdata, 4*ici.extent.width*ici.extent.height);
		vkUnmapMemory(vk.device, tempbufmemory);

		vkDestroyImage(vk.device, tempimage, vkallocationcb);
		vkFreeMemory(vk.device, tempmemory, vkallocationcb);

		vkDestroyBuffer(vk.device, tempbuffer, vkallocationcb);
		vkFreeMemory(vk.device, tempbufmemory, vkallocationcb);

		return outdata;
	}
	return NULL;
}

static void VK_PaintScreen(void)
{
	qboolean nohud;
	qboolean noworld;

	
	vid.fbvwidth = vid.width;
	vid.fbvheight = vid.height;
	vid.fbpwidth = vid.pixelwidth;
	vid.fbpheight = vid.pixelheight;

	r_refdef.pxrect.x = 0;
	r_refdef.pxrect.y = 0;
	r_refdef.pxrect.width = vid.fbpwidth;
	r_refdef.pxrect.height = vid.fbpheight;
	r_refdef.pxrect.maxheight = vid.pixelheight;

	vid.numpages = vk.backbuf_count + 1;

	R2D_Font_Changed();

	VK_Set2D ();

	Shader_DoReload();

	if (scr_disabled_for_loading)
	{
		extern float scr_disabled_time;
		if (Sys_DoubleTime() - scr_disabled_time > 60 || !Key_Dest_Has(~kdm_game))
		{
			//FIXME: instead of reenabling the screen, we should just draw the relevent things skipping only the game.
			scr_disabled_for_loading = false;
		}
		else
		{
//			scr_drawloading = true;
			SCR_DrawLoading (true);
//			scr_drawloading = false;
			return;
		}
	}

/*	if (!scr_initialized || !con_initialized)
	{
		RSpeedEnd(RSPEED_TOTALREFRESH);
		return;                         // not initialized yet
	}
*/

#ifdef TEXTEDITOR
	if (editormodal)
	{
		Editor_Draw();
		V_UpdatePalette (false);
		Media_RecordFrame();
		R2D_BrightenScreen();

		if (key_dest_mask & kdm_console)
			Con_DrawConsole(vid.height/2, false);
		else
			Con_DrawConsole(0, false);
//		SCR_DrawCursor();
		return;
	}
#endif

//
// do 3D refresh drawing, and then update the screen
//
	SCR_SetUpToDrawConsole ();

	noworld = false;
	nohud = false;

	if (topmenu && topmenu->isopaque)
		nohud = true;
#ifdef VM_CG
	else if (q3 && q3->cg.Redraw(cl.time))
		nohud = true;
#endif
#ifdef CSQC_DAT
	else if (CSQC_DrawView())
		nohud = true;
#endif
	else
	{
		if (r_worldentity.model && cls.state == ca_active)
			V_RenderView (nohud);
		else
		{
			noworld = true;
		}
	}

	scr_con_forcedraw = false;
	if (noworld)
	{
		//draw the levelshot or the conback fullscreen
		if (R2D_DrawLevelshot())
			;
		else if (scr_con_current != vid.height)
		{
#ifdef HAVE_LEGACY
			extern cvar_t dpcompat_console;
			if (dpcompat_console.ival)
			{
				R2D_ImageColours(0,0,0,1);
				R2D_FillBlock(0, 0, vid.width, vid.height);
				R2D_ImageColours(1,1,1,1);
			}
			else
#endif
				R2D_ConsoleBackground(0, vid.height, true);
		}
		else
			scr_con_forcedraw = true;

		nohud = true;
	}

	r_refdef.playerview = &cl.playerview[0];
	if (!vrui.enabled)
		SCR_DrawTwoDimensional(nohud);

	V_UpdatePalette (false);
	R2D_BrightenScreen();

	Media_RecordFrame();

	RSpeedShow();
}

VkCommandBuffer VK_AllocFrameCBuf(void)
{
	struct vkframe *frame = vk.frame;
	if (frame->numcbufs == frame->maxcbufs)
	{
		VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};

		frame->maxcbufs++;
		frame->cbufs = BZ_Realloc(frame->cbufs, sizeof(*frame->cbufs)*frame->maxcbufs);

		cbai.commandPool = vk.cmdpool;
		cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		cbai.commandBufferCount = frame->maxcbufs - frame->numcbufs;
		VkAssert(vkAllocateCommandBuffers(vk.device, &cbai, frame->cbufs+frame->numcbufs));
		DebugSetName(VK_OBJECT_TYPE_COMMAND_BUFFER, (uint64_t)frame->cbufs[frame->numcbufs], "VK_AllocFrameCBuf");
	}
	return frame->cbufs[frame->numcbufs++];
}

//r_profile: gpu timings, one pair of timestamps around each command buffer.
//every render target gets its own command buffer, and tile-based gpus (apple) can only be timed between render passes anyway.
void VK_Prof_BeginCBuf(VkCommandBuffer cbuf, int section)
{
	struct vkframe *f = vk.frame;
	unsigned int q;
	if (!r_profile.ival || !vk.profbits || section < 0 || f->numprof == VK_PROFMAX)
		return;
	if (!f->profpool)
	{
		VkQueryPoolCreateInfo qpi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
		qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
		qpi.queryCount = VK_PROFMAX*2;
		if (vkCreateQueryPool(vk.device, &qpi, vkallocationcb, &f->profpool) != VK_SUCCESS)
		{
			Con_Printf("r_profile: no gpu timings, couldn't create a query pool\n");
			f->profpool = VK_NULL_HANDLE;
			vk.profbits = 0;	//don't keep trying
			return;
		}
	}
	q = f->numprof++;
	f->prof[q].cbuf = cbuf;
	f->prof[q].section = section;
	vkCmdResetQueryPool(cbuf, f->profpool, q*2, 2);
	vkCmdWriteTimestamp(cbuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, f->profpool, q*2+0);
}
void VK_Prof_EndCBuf(VkCommandBuffer cbuf)
{
	struct vkframe *f = vk.frame;
	unsigned int q;
	for (q = f->numprof; q-- > 0; )
	{
		if (f->prof[q].cbuf == cbuf)
		{
			vkCmdWriteTimestamp(cbuf, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f->profpool, q*2+1);
			return;
		}
	}
}
//the gpu has finished with this frame: collect its timings before it gets reused.
static void VK_Prof_Collect(struct vkframe *f)
{
	uint64_t res[VK_PROFMAX*2][2], first = ~(uint64_t)0, last = 0;	//value+availability
	double tick = vk.limits.timestampPeriod / 1000000.0, total;
	unsigned int i, j, n = f->numprof;
	uint64_t mask = (vk.profbits >= 64)?~(uint64_t)0:(((uint64_t)1<<vk.profbits)-1);
	static int whole = -1;
	VkResult err;
	f->numprof = 0;
	if (!n || !r_profile.ival)
		return;
	memset(res, 0, sizeof(res));
	err = vkGetQueryPoolResults(vk.device, f->profpool, 0, n*2, sizeof(res), res, sizeof(res[0]), VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
	if (err != VK_SUCCESS && err != VK_NOT_READY)
		return;
	for (i = 0; i < n*2; i++)
	{
		if (!res[i][1])
			return;	//some are missing, so the totals would be wrong. skip this frame.
		res[i][0] &= mask;
	}
	for (i = 0; i < n; i++)
	{
		first = min(first, res[i*2+0][0]);
		last = max(last, res[i*2+1][0]);
		if (f->prof[i].section < 0)
			continue;	//already added to an earlier one
		for (total = 0, j = i; j < n; j++)
		{
			if (f->prof[j].section != f->prof[i].section)
				continue;
			if (res[j*2+1][0] > res[j*2+0][0])
				total += (res[j*2+1][0] - res[j*2+0][0]) * tick;
			if (j != i)
				f->prof[j].section = -1;
		}
		R_Prof_GPUResult(f->prof[i].section, total);
	}
	if (last > first)
	{
		if (whole < 0)
			whole = R_Prof_Index("whole frame");
		R_Prof_GPUResult(whole, (last-first)*tick);
	}
}

//vk_presentskip: with vsync off, every frame is rendered into one of VK_SKIPIMAGES offscreen images and never presented
//by the game itself. a presenter thread, on its own queue, copies the newest finished frame to a swapchain image and
//presents it whenever the presentation engine gives it one. so the only thing that ever blocks on the screen (on
//MoltenVK, CAMetalLayer nextDrawable, which only frees images at the compositor's pace) is the presenter, never the
//game loop, the submission thread or the render queue.
unsigned int vk_scaledwidth, vk_scaledheight;	//MoltenVK: fullscreen at this resolution instead of the window's real size, stretched by the Metal layer. 0 = native. (set by the windowing code)
extern double host_frameclock;
float vk_displayhz;	//display refresh rate, if the windowing code knows it (0 = unknown). (informational)
#ifdef VK_PRESENTER
#define VK_SKIPINFLIGHT 2	//frames the game may queue ahead of the gpu. keeps latency down (and memory bounded).

//VSYNC_FAST: picks which frame to show at each refresh.
//showing whichever's newest when we happen to look makes movement uneven, as we're never woken at quite the same point (and frames never finish at quite the same rate).
//instead, go by the time that each frame was drawn for: work out when the screen's really refreshing, and pick the frame that's the same distance behind that every time.
typedef struct
{
	double period;	//time between refreshes
	double clock;	//when the last one happened, without the jitter of when we got to hear about it.
	double offset;	//how far behind it the frames are that we show. changes very slowly, as changing it changes how fast things seem to move.
	double lastframe;	//the time of the last one we showed
	double sincelast;	//time between the last refresh and the one before it.
	double lastnow, otherperiod;	//in case the screen's not really running at the rate we were told (or we weren't told).
	int others;
	qboolean started;
} vkpace_t;
//an image has just become available, so the screen's just refreshed. returns how many refreshes went by without us.
static int VK_Pace_Refresh(vkpace_t *p, double now, double hz)
{
	double next, err, gap = now - p->lastnow;
	int missed = 0;
	if (!p->period)
		p->period = 1/((hz >= 20)?hz:60);
	if (p->lastnow && gap > 0.002 && gap < 0.05 && fabs(gap - p->period) > p->period*0.1)
	{	//is this what it's really doing? only believe it if it keeps doing it.
		if (p->others && fabs(gap - p->otherperiod) < p->otherperiod*0.1)
		{
			p->otherperiod += (gap - p->otherperiod)*0.1;
			if (++p->others >= 30 && (hz < 20 || p->otherperiod < p->period*1.5))	//(much slower than we were told means that we're missing them)
			{
				p->period = p->otherperiod;
				p->others = 0;
				p->clock = 0;
			}
		}
		else
		{
			p->otherperiod = gap;
			p->others = 1;
		}
	}
	else
		p->others = 0;
	p->lastnow = now;
	next = p->clock + p->period;
	if (!p->clock || now > next + p->period*8 || now < p->clock)
	{	//not been showing anything for a while.
		p->clock = now;
		p->started = false;
		return 0;
	}
	if (now > next + p->period*0.6)
	{
		missed = (now - next)/p->period + 0.4;
		next += missed*p->period;
	}
	//we can only ever hear about it late, so trust the early ones more.
	err = now - next;
	if (err < 0)
		next += err*0.2;
	else
		next += min(err, 0.002)*0.03;
	p->period += bound(-0.001, err, 0.001)*0.002;
	p->sincelast = next - p->clock;
	p->clock = next;
	return missed;
}
//times are of the finished frames we could show, all newer than the last. returns the index of the best.
static int VK_Pace_Pick(vkpace_t *p, const double *times, int count)
{
	double want, err, age, newest = times[0];
	int i, best = 0;
	for (i = 1; i < count; i++)
		newest = max(newest, times[i]);
	age = p->clock - newest;
	if (!p->started || fabs(age - p->offset) > p->period*3)
	{	//just started, or everything stopped for a while.
		p->started = true;
		p->offset = age;
		want = newest;
	}
	else
	{
		if (age > p->offset)	//the frame we want wasn't ready, so aim for slightly older ones.
			p->offset += min(age - p->offset, 0.0002);
		else
			p->offset -= min(p->offset - age, 0.00001);
		want = p->lastframe + p->sincelast;	//perfectly even
		err = (p->clock - p->offset) - want;
		want += err*0.5;	//split the difference, so we don't flip between two frames that are equally far off.
	}
	for (i = 1; i < count; i++)
		if (fabs(times[i] - want) < fabs(times[best] - want))
			best = i;
	p->lastframe = times[best];
	return best;
}
//VSYNC_MATCHED: as VSYNC_FAST, but also makes the game draw a whole number of frames for each refresh, in step with the screen.
//otherwise some refreshes get more frames than others, which makes movement uneven unless there are lots of them.
#define PACE_TOOBAD 24	//about this many refreshes of trouble (it's 3 for each bad one, less the good ones) is enough to give up on a rate.
#define PACE_FREERUN 5	//frames per refresh. if there's no limit and it manages this many then it doesn't matter, so let it.
typedef struct
{
	int lock;			//frames per refresh. 0 = let it run free.
	int refreshes;		//since we last decided anything
	int recent;			//how many of the last few were bad (fades)
	unsigned int frames;	//the game's frame count at the start of that.
	double idle, starttime;	//and how long it'd spent waiting for its next frame.
	double nextprobe, probegap, raised;
	int slow;			//how many seconds in a row it's not managed it
	double offset;		//how far behind the refresh the frames are that we show
	double nextcloser, closergap;	//when to try showing newer ones again
	double wentcloser;
	int early;			//how many times in a row the frame we wanted was already gone
} vkmatch_t;
static void VK_Match_Restart(vkmatch_t *m)
{
	m->refreshes = 0;
	m->recent = 0;
}
//goes down by one. tries again soon, unless we've only just tried.
static void VK_Match_Lower(vkmatch_t *m, double now)
{
	m->lock--;	//(0 will measure it again)
	if (now - m->raised < 15)
		m->probegap = min(m->probegap*2, 64);
	else
		m->probegap = 1;
	m->nextprobe = now + m->probegap;
	m->slow = 0;
	VK_Match_Restart(m);
}
//once per refresh. frames and idle are the game's running totals, limit is the most frames per refresh that we're allowed (0 for no limit).
static void VK_Match_Refresh(vkmatch_t *m, double now, unsigned int frames, double idle, qboolean bad, int limit)
{
	double rate, spare;
	if (limit < 0)
	{	//less than one per refresh. just go by the clock.
		m->lock = 0;
		VK_Match_Restart(m);
		return;
	}
	if (limit && m->lock > limit)
	{
		m->lock = limit;
		VK_Match_Restart(m);
	}
	if (++m->refreshes <= 12)
	{	//let things settle first
		m->frames = frames;
		m->idle = idle;
		m->starttime = now;
		m->recent = 0;
		return;
	}
	if (bad)
		m->recent = min(m->recent+3, 60);
	else if (m->recent)
		m->recent--;
	rate = (frames - m->frames) / (double)(m->refreshes-12);

	if (!m->lock)
	{	//see how fast it is.
		if (m->refreshes < 12+30)
			return;
		if (limit || rate < PACE_FREERUN)
		{
			m->lock = rate*0.95;
			if (limit && (m->lock >= limit || rate > limit*0.85))
				m->lock = limit;	//our limit's timer tends to run a little slow.
			m->raised = now;
			m->probegap = 4;
			m->nextprobe = now + m->probegap;
			m->closergap = 0;	//work out the offset again.
		}
		VK_Match_Restart(m);
	}
	else if (m->recent >= PACE_TOOBAD)
		VK_Match_Lower(m, now);	//really can't keep up. (but ride out short bursts, as changing is more obvious than those are)
	else if (m->refreshes >= 12+60)
	{
		if (rate >= m->lock*0.95)
			m->slow = 0;
		else if (++m->slow >= 2 || rate < m->lock*0.75)
		{
			VK_Match_Lower(m, now);
			return;
		}
		spare = (idle - m->idle) / (now - m->starttime);
		if (now > m->nextprobe && (!limit || m->lock < limit) && spare > 1.2/(m->lock+1))
		{	//seems to have the time for another.
			if (!limit && m->lock+1 >= PACE_FREERUN)
			{
				m->lock = 0;
				m->raised = now;
			}
			else
			{
				m->lock++;
				m->raised = now;
			}
		}
		VK_Match_Restart(m);
	}
}
//the game's about to draw another frame. returns the time it should be for.
static double VK_Match_Slot(double clock, double gap, double last, double now)
{
	double slot = clock + ceil((last + gap*0.5 - clock)/gap)*gap;
	if (now > slot + gap*2)
		slot += floor((now - slot)/gap)*gap;	//too slow, so skip some. (otherwise it can catch up)
	return slot;
}
//as VK_Pace_Pick, but the frames are evenly spaced already. keeps one in hand if they're sometimes late.
static int VK_Match_Pick(vkmatch_t *m, vkpace_t *p, const double *times, int count, qboolean *bad)
{
	double gap = p->period/m->lock, err, want, newest = times[0];
	int i, best = 0;
	for (i = 1; i < count; i++)
		newest = max(newest, times[i]);
	if (!p->started || !m->closergap)
	{
		p->started = true;
		m->offset = floor((p->clock - newest)/gap + 0.5)*gap;
		m->offset = bound(0, m->offset, 0.05);
		m->closergap = 20;
		m->nextcloser = p->clock + m->closergap;
	}
	m->offset = floor(m->offset/gap + 0.5)*gap;
	want = p->clock - m->offset;
	for (i = 1; i < count; i++)
		if (fabs(times[i] - want) < fabs(times[best] - want) - gap*((times[i] < times[best])?0.1:-0.1))	//(prefer the newer one if it's halfway)
			best = i;
	err = want - times[best];
	*bad = fabs(err) > gap*0.6;
	m->early = (err < -gap*0.6)?m->early+1:0;
	if (m->early >= 2)
	{	//we've already shown newer ones, so that's how far behind we really are.
		m->offset = max(0, m->offset - floor(-err/gap + 0.5)*gap);
		m->early = 0;
	}
	else if (want - newest > gap*0.6)
	{	//wasn't ready in time. stay this far behind from now on, so that the next one is.
		if (m->offset + gap < gap*(VK_SKIPIMAGES-1.5))	//(any older and it'll have been drawn over)
			m->offset += gap;
		if (p->clock < m->wentcloser + 5)	//that was soon
			m->closergap = min(m->closergap*2, 600);
		m->nextcloser = p->clock + m->closergap;
	}
	else if (p->clock > m->nextcloser)
	{
		if (m->offset >= gap)
		{
			m->offset -= gap;
			m->wentcloser = p->clock;
		}
		m->nextcloser = p->clock + m->closergap;
	}
	p->offset = m->offset;
	p->lastframe = times[best];
	return best;
}
static struct
{	//shared between the game and the presenter thread, protected by vk.skip.cond
	double clock, period;	//when the screen last refreshed (0 if we don't know), and how often it does.
	int lock;				//frames per refresh, 0 for however many it likes.
	int limit;				//the most it's allowed. 0 for no limit, -1 when that's less than one.
	double idle;			//how long the game's spent waiting, in total.
	double waitstart;
} vk_matching;
//VSYNC_MATCHED: returns when the game's next frame should be drawn (and what time it should be drawn for), or 0 to use the normal limits.
//last is what its previous frame was for.
double VK_Match_NextFrame(double now, double last, float maxfps)
{
	double slot = 0;
	if (!vk.skip.matched || !vk.skip.thread)
		return 0;
	Sys_LockConditional(vk.skip.cond);
	if (vk_matching.period)
	{
		vk_matching.limit = (maxfps > 0)?maxfps*1.02*vk_matching.period:0;
		if (maxfps > 0 && !vk_matching.limit)
			vk_matching.limit = -1;
	}
	if (vk_matching.lock && vk_matching.clock && now - vk_matching.clock < 0.25)
	{
		slot = VK_Match_Slot(vk_matching.clock, vk_matching.period/vk_matching.lock, min(last, now), now);
		if (slot > now + 0.0001)
		{
			if (!vk_matching.waitstart)
				vk_matching.waitstart = now;
		}
		else if (vk_matching.waitstart)
		{
			vk_matching.idle += now - vk_matching.waitstart;
			vk_matching.waitstart = 0;
		}
	}
	else
		vk_matching.waitstart = 0;
	Sys_UnlockConditional(vk.skip.cond);
	return slot;
}
static struct
{	//for r_profile_report
	unsigned int shown, missed, uneven;
	double worst;
} vk_pacestats;
void VK_Pace_Report(void)
{
	if (!vk.skip.paced)
	{
		if (VSYNC_ISFAST(vk.vsync))
			Con_Printf("fast vsync: the driver's choosing the frames\n");
		return;
	}
	Con_Printf("fast vsync: timed by %s, %s queue, %u waiting. the system says the screen's %s\n", !vk.skip.presentwait?"free images":vk.khr_present_wait2?"present_wait2":"present_wait", vk.skip.shared?"shared":"own",
		vk.skip.presentwait?vk_pacedqueue:vk_pacedimages-1, vk_displayhz?va("%.2f hz", vk_displayhz):"unknown");
	if (!vk_pacestats.shown)
		return;
	Con_Printf("fast vsync: %u refreshes, %u missed, %u uneven (more than 4 ms off), worst %.1f ms\n", vk_pacestats.shown, vk_pacestats.missed, vk_pacestats.uneven, vk_pacestats.worst*1000);
	if (vk.skip.matched)
		Con_Printf(vk_matching.lock?"frame matching: %i frames per refresh, %.2f hz\n":"frame matching: not needed or not possible right now (%i), %.2f hz\n", vk_matching.lock, vk_matching.period?1/vk_matching.period:0);
	memset(&vk_pacestats, 0, sizeof(vk_pacestats));
}
static VkResult VK_Skip_WaitTimeline(uint64_t value, uint64_t timeoutns)
{
	VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
	wi.semaphoreCount = 1;
	wi.pSemaphores = &vk.skip.timeline;
	wi.pValues = &value;
	return qvkWaitSemaphores(vk.device, &wi, timeoutns);
}

static int VK_Presenter_Thread(void *arg)
{
	uint64_t shownseq = 0;
	VkResult err = VK_SUCCESS;
	double framewait = 0;
	unsigned int checks = 0, misses = 0, badchecks = 0;
	float hz;
#ifdef VK_KHR_present_wait
	static uint64_t presentid;	//must always go up.
	uint64_t firstid = presentid+1;	//swapchains don't know about each other's.
	uint64_t waitid;
	unsigned int waittimeouts = 0;
	qboolean waitworks = false;
#endif
	vkpace_t pace;
	vkmatch_t match;
	memset(&pace, 0, sizeof(pace));
	memset(&match, 0, sizeof(match));
	while (!vk.skip.quit)
	{
		int img;
		uint64_t seq;
		uint32_t idx;

		if (vk.skip.paced)
			framewait = Sys_DoubleTime();
		//wait for a frame newer than the one we last showed.
		Sys_LockConditional(vk.skip.cond);
		while (!vk.skip.quit && (vk.skip.latest < 0 || vk.skip.latestseq == shownseq))
			Sys_ConditionWait(vk.skip.cond);
		if (vk.skip.quit)
		{
			Sys_UnlockConditional(vk.skip.cond);
			break;
		}
		//missing every other refresh looks the same as a screen that's half as fast. so if we've not been told, assume that it's us until we've run out of things to try.
		hz = vk_displayhz;
		if (hz < 20 && (vk.skip.presentwait?vk_pacedqueue:vk_pacedimages) < 3)
			hz = 60;
		if (vk.skip.paced)
		{	//wait for the screen first, so that what we show is as new as it can be.
			Sys_UnlockConditional(vk.skip.cond);
			framewait = Sys_DoubleTime() - framewait;
#ifdef VK_KHR_present_wait
			if (vk.skip.presentwait)
			{	//the last one reaching the screen tells us when it refreshed, and that there's nothing else queued.
				qboolean timedout = false;
				if (presentid >= firstid + vk_pacedqueue-1)
				{	//leaves the others queued, if there's meant to be more than one
					waitid = presentid - (vk_pacedqueue-1);
					err = VK_WaitForPresent(waitid, (waittimeouts?20:100)*1000*1000);
					timedout = (err == VK_TIMEOUT);
					if (!timedout)
						waitworks = true, waittimeouts = 0;
					else if (++waittimeouts >= 20 && !waitworks)
					{	//it's never worked, so do without it.
						vk.khr_present_wait = vk.khr_present_wait2 = false;
						vk.neednewswapchain = true;
					}
				}
				if (timedout)
					pace.clock = 0, err = VK_SUCCESS;	//probably hidden.
				else if (err == VK_SUCCESS || err == VK_SUBOPTIMAL_KHR)
				{
					int missed = VK_Pace_Refresh(&pace, Sys_DoubleTime(), hz);
					if (framewait < pace.period*0.5)
					{
						vk_pacestats.missed += missed;
						misses += !!missed;
					}
					if (++checks >= 120)
					{	//each one's a visible hitch, so it's worth the extra lag. but ignore it if it was just the once.
						badchecks = (misses > 6)?badchecks+1:0;
						if ((misses > 40 || badchecks >= 2) && vk_pacedqueue < 3)
						{
							vk_pacedqueue++;
							vk.neednewswapchain = true;
							badchecks = 0;
						}
						checks = misses = 0;
					}
				}
				if (err == VK_SUCCESS || err == VK_SUBOPTIMAL_KHR)
					err = vkAcquireNextImageKHR(vk.device, vk.swapchain, 100*1000*1000, vk.skip.acquiresem, VK_NULL_HANDLE, &idx);
			}
			else
#endif
				err = vkAcquireNextImageKHR(vk.device, vk.swapchain, 100*1000*1000, vk.skip.acquiresem, VK_NULL_HANDLE, &idx);
			if (!vk.skip.presentwait && (err == VK_SUCCESS || err == VK_SUBOPTIMAL_KHR))
			{
				int missed = VK_Pace_Refresh(&pace, Sys_DoubleTime(), hz);
				if (framewait < pace.period*0.5)
				{	//otherwise it's just that the game was slow
					vk_pacestats.missed += missed;
					misses += !!missed;
				}
				if (++checks >= 120)
				{
					if (misses > 40 && vk_pacedimages < 3)
					{	//only managing every other refresh. windowed mode can hold on to them for longer.
						vk_pacedimages++;
						vk.neednewswapchain = true;
					}
					checks = misses = 0;
				}
			}
			Sys_LockConditional(vk.skip.cond);
		}
		img = vk.skip.held = vk.skip.latest;	//the game won't draw into it while we hold it.
		seq = vk.skip.latestseq;
		if (vk.skip.paced)
		{	//waiting for the gpu could miss the refresh, so only consider the ones that are already finished, if there are any.
			unsigned int n, count = 0;
			double times[VK_SKIPIMAGES], last = pace.lastframe, step;
			int imgs[VK_SKIPIMAGES];
			qboolean started = pace.started, bad = false;
			for (n = 0; n < vk.skip.count; n++)
				if (vk.skip.ready[n] > shownseq && VK_Skip_WaitTimeline(vk.skip.ready[n], 0) == VK_SUCCESS)
				{
					times[count] = vk.skip.frametime[n];
					imgs[count++] = n;
				}
			if (count)
			{
				if (match.lock)
					n = VK_Match_Pick(&match, &pace, times, count, &bad);
				else
					n = VK_Pace_Pick(&pace, times, count);
				img = vk.skip.held = imgs[n];
				seq = vk.skip.ready[img];
				if (started && pace.started)
				{
					step = fabs((pace.lastframe - last) - pace.sincelast);
					vk_pacestats.shown++;
					if (step > 0.004)
						vk_pacestats.uneven++;
					vk_pacestats.worst = max(vk_pacestats.worst, step);
				}
			}
			else
				pace.started = false, bad = true;	//too slow to be even. we'll just show whatever's next.
			if (vk.skip.matched)
			{
				if (pace.clock)
					VK_Match_Refresh(&match, pace.clock, vk.skip.seq, vk_matching.idle, bad, vk_matching.limit);
				vk_matching.lock = match.lock;
				vk_matching.clock = pace.clock;
				vk_matching.period = pace.period;
			}
		}
		Sys_UnlockConditional(vk.skip.cond);

		//it's been submitted, but the gpu may still be drawing it.
		if (err == VK_SUCCESS || err == VK_SUBOPTIMAL_KHR)
		{
			VkResult werr;
			do
				werr = VK_Skip_WaitTimeline(seq, 100*1000*1000);
			while (werr == VK_TIMEOUT && !vk.skip.quit);
			if (werr != VK_SUCCESS)
				err = werr;
		}

		//get somewhere to show it. this is where we block for the compositor.
		if (err == VK_SUCCESS && !vk.skip.paced)
			err = vkAcquireNextImageKHR(vk.device, vk.swapchain, 100*1000*1000, vk.skip.acquiresem, VK_NULL_HANDLE, &idx);

		if (err == VK_SUCCESS || err == VK_SUBOPTIMAL_KHR)
		{
			VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
			VkImageMemoryBarrier b[2] = {{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER},{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}};
			VkImageCopy region;
			VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
			VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
			VkPipelineStageFlags waitstage = VK_PIPELINE_STAGE_TRANSFER_BIT;
			struct vk_rendertarg *src = &vk.skip.img[img], *dst = &vk.backbufs[idx];
#ifdef VK_KHR_present_wait
			VkPresentIdKHR pid = {VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
#endif
			if (err == VK_SUBOPTIMAL_KHR && !vk.scaledextent)
				vk.neednewswapchain = true;	//still usable, but the main thread should rebuild things.

			bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
			vkBeginCommandBuffer(vk.skip.cbuf, &bi);	//(pool allows implicit resets)

			b[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			b[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			b[0].oldLayout = vk.skip.srclayout;
			b[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;	//(the next frame drawn into it starts from UNDEFINED anyway)
			b[0].srcQueueFamilyIndex = b[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b[0].image = src->colour.image;
			b[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			b[0].subresourceRange.levelCount = 1;
			b[0].subresourceRange.layerCount = 1;
			b[1] = b[0];
			b[1].srcAccessMask = 0;
			b[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			b[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;	//overwriting all of it.
			b[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			b[1].image = dst->colour.image;
			vkCmdPipelineBarrier(vk.skip.cbuf, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, b);

			memset(&region, 0, sizeof(region));
			region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			region.srcSubresource.layerCount = 1;
			region.dstSubresource = region.srcSubresource;
			region.extent.width = dst->colour.width;
			region.extent.height = dst->colour.height;
			region.extent.depth = 1;
			vkCmdCopyImage(vk.skip.cbuf, src->colour.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->colour.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

			b[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			b[1].dstAccessMask = 0;
			b[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			b[1].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
			vkCmdPipelineBarrier(vk.skip.cbuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b[1]);
			vkEndCommandBuffer(vk.skip.cbuf);

			si.waitSemaphoreCount = 1;
			si.pWaitSemaphores = &vk.skip.acquiresem;
			si.pWaitDstStageMask = &waitstage;
			si.commandBufferCount = 1;
			si.pCommandBuffers = &vk.skip.cbuf;
			si.signalSemaphoreCount = 1;
			si.pSignalSemaphores = &dst->presentsemaphore;

			pi.waitSemaphoreCount = 1;
			pi.pWaitSemaphores = &dst->presentsemaphore;
			pi.swapchainCount = 1;
			pi.pSwapchains = &vk.swapchain;
			pi.pImageIndices = &idx;
#ifdef VK_KHR_present_wait
			if (vk.skip.presentwait)
			{
				presentid++;	//(per-swapchain, but it's fine if they skip some)
				if (vk.khr_present_wait2)
					pid.sType = VKPRESENT2_PRESENT_ID;
				pid.swapchainCount = 1;
				pid.pPresentIds = &presentid;
				pi.pNext = &pid;
			}
#endif

			Sys_LockMutex(vk.skip.qlock);
			err = vkQueueSubmit(vk.skip.queue, 1, &si, vk.skip.fence);
			if (err == VK_SUCCESS)
				err = vkQueuePresentKHR(vk.skip.queue, &pi);
			Sys_UnlockMutex(vk.skip.qlock);

			if (err == VK_SUCCESS || err == VK_SUBOPTIMAL_KHR || err == VK_ERROR_OUT_OF_DATE_KHR)
			{	//wait for the copy, so the game can have the image back (and we can reuse our command buffer).
				VkResult ferr;
				do
					ferr = vkWaitForFences(vk.device, 1, &vk.skip.fence, VK_FALSE, 100*1000*1000);
				while (ferr == VK_TIMEOUT && !vk.skip.quit);
				vkResetFences(vk.device, 1, &vk.skip.fence);
				if (ferr != VK_SUCCESS)
					err = ferr;
			}
			if (err == VK_SUCCESS || err == VK_SUBOPTIMAL_KHR)
			{
				shownseq = seq;
				vk.skip.copied[img] = true;
				vk.skip.presented++;
			}
			if (err == VK_SUBOPTIMAL_KHR)
				err = VK_SUCCESS;
		}
		else if (err == VK_TIMEOUT || err == VK_NOT_READY)
			err = VK_SUCCESS;	//nothing to show it on yet. try again with whatever is newest by then.

		Sys_LockConditional(vk.skip.cond);
		vk.skip.held = -1;
		Sys_UnlockConditional(vk.skip.cond);

		if (err != VK_SUCCESS)
		{	//out of date, lost, etc. the main thread will rebuild the swapchain, which restarts us.
			if (err == VK_ERROR_DEVICE_LOST)
				vk.devicelost = true;
			vk.neednewswapchain = true;
			break;
		}
	}
	return 0;
}

static qboolean VK_Presenter_Start(void)
{
	VkSemaphoreTypeCreateInfo tci = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
	VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
	VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};

	tci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	tci.initialValue = 0;
	sci.pNext = &tci;
	if (vkCreateSemaphore(vk.device, &sci, vkallocationcb, &vk.skip.timeline) != VK_SUCCESS)
		return false;
	sci.pNext = NULL;
	VkAssert(vkCreateSemaphore(vk.device, &sci, vkallocationcb, &vk.skip.acquiresem));
	VkAssert(vkCreateFence(vk.device, &fci, vkallocationcb, &vk.skip.fence));
	cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	cpci.queueFamilyIndex = vk.skip.queuefam;
	VkAssert(vkCreateCommandPool(vk.device, &cpci, vkallocationcb, &vk.skip.pool));
	cbai.commandPool = vk.skip.pool;
	cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cbai.commandBufferCount = 1;
	VkAssert(vkAllocateCommandBuffers(vk.device, &cbai, &vk.skip.cbuf));

	vk.skip.seq = 0;
	memset(vk.skip.lastwriter, 0, sizeof(vk.skip.lastwriter));
	memset(vk.skip.ready, 0, sizeof(vk.skip.ready));
	memset(vk.skip.copied, 0, sizeof(vk.skip.copied));
	vk.skip.latest = -1;
	vk.skip.latestseq = 0;
	vk.skip.held = -1;
	vk.skip.quit = false;
	vk.skip.presented = vk.skip.statspresented = 0;
	vk.skip.statsseq = 0;
	vk.skip.statstime = Sys_DoubleTime();
	memset(&vk_matching, 0, sizeof(vk_matching));
	if (!vk.skip.cond)
		vk.skip.cond = Sys_CreateConditional();
	if (!vk.skip.qlock)
		vk.skip.qlock = Sys_CreateMutex();
	vk.skip.thread = Sys_CreateThread("vkpresenter", VK_Presenter_Thread, NULL, THREADP_HIGHEST, 0);
	if (!vk.skip.thread)
		return false;
	Con_DPrintf("vk_presentskip: presenter thread started\n");
	return true;
}

//stops the presenter thread. the swapchain is safe to touch again afterwards.
static void VK_Presenter_Stop(void)
{
	if (vk.skip.thread)
	{
		vk.skip.quit = true;
		Sys_LockConditional(vk.skip.cond);
		Sys_ConditionSignal(vk.skip.cond);
		Sys_UnlockConditional(vk.skip.cond);
		Sys_WaitOnThread(vk.skip.thread);
		vk.skip.thread = NULL;
	}
	if (vk.skip.queue && vk.skip.pool)
	{
		if (vk.skip.qlock)
			Sys_LockMutex(vk.skip.qlock);
		vkQueueWaitIdle(vk.skip.queue);
		if (vk.skip.qlock)
			Sys_UnlockMutex(vk.skip.qlock);
	}
}

//frees the presenter's objects. only once the gpu is idle (frames still signal the timeline).
static void VK_Presenter_Free(void)
{
	VK_Presenter_Stop();
	if (vk.skip.pool)
		vkDestroyCommandPool(vk.device, vk.skip.pool, vkallocationcb);	//(frees the cbuf)
	vk.skip.pool = VK_NULL_HANDLE;
	vk.skip.cbuf = VK_NULL_HANDLE;
	if (vk.skip.fence)
		vkDestroyFence(vk.device, vk.skip.fence, vkallocationcb);
	vk.skip.fence = VK_NULL_HANDLE;
	if (vk.skip.acquiresem)
		vkDestroySemaphore(vk.device, vk.skip.acquiresem, vkallocationcb);
	vk.skip.acquiresem = VK_NULL_HANDLE;
	if (vk.skip.timeline)
		vkDestroySemaphore(vk.device, vk.skip.timeline, vkallocationcb);
	vk.skip.timeline = VK_NULL_HANDLE;
	if (vk.skip.cond)
		Sys_DestroyConditional(vk.skip.cond);
	vk.skip.cond = NULL;
	if (vk.skip.qlock)
		Sys_DestroyMutex(vk.skip.qlock);
	vk.skip.qlock = NULL;
}

//main thread: picks the offscreen image for the next frame. returns its index and the frame's timeline value.
static int VK_Skip_BeginFrame(uint64_t *outseq)
{
	uint64_t seq = ++vk.skip.seq;
	unsigned int n;
	int best = -1;
	double now;

	//don't let the game run more than a couple of frames ahead of the gpu.
	if (seq > VK_SKIPINFLIGHT)
	{
		int tries;
		for (tries = 0; tries < 20; tries++)
		{
			if (VK_Skip_WaitTimeline(seq - VK_SKIPINFLIGHT, 50*1000*1000) != VK_TIMEOUT)
				break;
#ifdef MULTITHREAD
			if (!vk.submitthread)
#endif
			{	//nobody's submitting it (the submission thread stops when the swapchain needs rebuilding). do it ourselves.
				Sys_LockConditional(vk.submitcondition);
				while (vk.work)
					VK_Submit_DoWork();
				Sys_UnlockConditional(vk.submitcondition);
			}
		}
	}

	//any image except the newest finished frame (the presenter's next copy) or the one it's copying now.
	//of those, the one drawn longest ago, so we don't keep overwriting one that's about to become the newest.
	Sys_LockConditional(vk.skip.cond);
	for (n = 0; n < vk.skip.count; n++)
	{
		if ((int)n == vk.skip.latest || (int)n == vk.skip.held)
			continue;
		if (best < 0 || vk.skip.lastwriter[n] < vk.skip.lastwriter[best])
			best = n;
	}
	if (best < 0)
		best = 0;	//can't happen with 3 images.
	vk.skip.lastwriter[best] = seq;
	vk.skip.ready[best] = 0;
	vk.skip.frametime[best] = host_frameclock;	//what it's being drawn for
	Sys_UnlockConditional(vk.skip.cond);

	now = Sys_DoubleTime();
	if (now - vk.skip.statstime >= 1)
	{
		unsigned int presented = vk.skip.presented;
		if (developer.ival)
			Con_Printf("vk_presentskip: %u rendered, %u presented\n", (unsigned int)(seq - vk.skip.statsseq), presented - vk.skip.statspresented);
		vk.skip.statspresented = presented;
		vk.skip.statsseq = seq;
		vk.skip.statstime = now;
	}

	*outseq = seq;
	return best;
}

//submission thread (or whoever submits): a frame has been handed to the gpu, so the presenter may show it once it finishes.
static void VK_Skip_FrameSubmitted(int image, uint64_t seq)
{
	if (!vk.skip.cond)
		return;
	Sys_LockConditional(vk.skip.cond);
	if (image >= 0 && image < (int)vk.skip.count && vk.skip.lastwriter[image] == seq && seq > vk.skip.latestseq)
	{	//(if a newer frame has since been started in the same image, that one will be offered instead)
		vk.skip.latest = image;
		vk.skip.ready[image] = seq;
		vk.skip.copied[image] = false;
		vk.skip.latestseq = seq;
		Sys_ConditionSignal(vk.skip.cond);
	}
	Sys_UnlockConditional(vk.skip.cond);
}
#endif

qboolean VK_SCR_GrabBackBuffer(void)
{
	VkSemaphore sem;
	qboolean skip;
	int skipimage = -1;
	uint64_t skipseq = 0;
	int prof_wait;
	RSpeedLocals();

	if (vk.frame)	//erk, we already have one...
		return true;


	RSpeedRemark();

	{
		prof_wait = R_Prof_Index("waiting for gpu");
		if (r_profile.ival)
			R_Prof_Begin(prof_wait);
	}
	VK_FencedCheck();

	if (!vk.unusedframes)
	{
		struct vkframe *newframe = Z_Malloc(sizeof(*vk.frame));
		VKBE_InitFramePools(newframe);
		newframe->next = vk.unusedframes;
		vk.unusedframes = newframe;
	}

	skip = vk.skip.count > 0;
	if (skip)
	{	//vk_presentskip: draw offscreen, the presenter thread deals with the swapchain.
		sem = VK_NULL_HANDLE;
#ifdef VK_PRESENTER
		skipimage = VK_Skip_BeginFrame(&skipseq);
#endif
	}
	else
	{
		while (vk.acquirenext == vk.acquirelast)
		{	//we're still waiting for the render thread to increment acquirelast.
			//shouldn't really happen, but can if the gpu is slow.
			if (vk.neednewswapchain)
			{	//the render thread is is likely to have died... don't loop until infinity.
	#ifdef MULTITHREAD
				if (vk.submitthread)
				{
					//signal its condition, in case its sleeping, so we don't wait for infinity
					Sys_LockConditional(vk.submitcondition);
					Sys_ConditionSignal(vk.submitcondition);
					Sys_UnlockConditional(vk.submitcondition);

					//now wait+clean up the thread
					Sys_WaitOnThread(vk.submitthread);
					vk.submitthread = NULL;
				}
	#endif
				return false;
			}
			Sys_Sleep(0);	//o.O
	#ifdef _WIN32
			Sys_SendKeyEvents();
	#endif
		}

		if (vk.acquirefences[vk.acquirenext%ACQUIRELIMIT] != VK_NULL_HANDLE)
		{
			//wait for the queued acquire to actually finish
			if (vk_busywait.ival)
			{	//busy wait, to try to get the highest fps possible
				for (;;)
				{
					switch(vkGetFenceStatus(vk.device, vk.acquirefences[vk.acquirenext%ACQUIRELIMIT]))
					{
					case VK_SUCCESS:
						break;	//hurrah
					case VK_NOT_READY:
						continue;	//keep going until its actually signaled. submission thread is probably just slow.
					case VK_TIMEOUT:
						continue;	//erk? this isn't a documented result here.
					case VK_ERROR_DEVICE_LOST:
						Sys_Error("Vulkan device lost");
					default:
						return false;
					}
					break;
				}
			}
			else
			{
				//friendly wait
				int failures = 0;
				for(;;)
				{
					VkResult err = vkWaitForFences(vk.device, 1, &vk.acquirefences[vk.acquirenext%ACQUIRELIMIT], VK_FALSE, 1000000000);

					if (err == VK_SUCCESS)
						break;
					else if (err == VK_TIMEOUT)
					{
						if (++failures == 5)
							Sys_Error("waiting for fence for over 5 seconds. Assuming bug.");
						continue;
					}
					else if (err == VK_ERROR_DEVICE_LOST)
						Sys_Error("Vulkan device lost");
					else if (err != VK_ERROR_OUT_OF_HOST_MEMORY && err != VK_ERROR_OUT_OF_DEVICE_MEMORY)
						Sys_Error("vkWaitForFences returned unspecified result: %s", VK_VKErrorToString(err));
					return false;
				}
			}
			VkAssert(vkResetFences(vk.device, 1, &vk.acquirefences[vk.acquirenext%ACQUIRELIMIT]));
		}
		vk.bufferidx = vk.acquirebufferidx[vk.acquirenext%ACQUIRELIMIT];

		sem = vk.acquiresemaphores[vk.acquirenext%ACQUIRELIMIT];
		vk.acquirenext++;
	}

	//grab the first unused
	Sys_LockConditional(vk.submitcondition);
	vk.frame = vk.unusedframes;
	vk.unusedframes = vk.frame->next;
	vk.frame->next = NULL;
	Sys_UnlockConditional(vk.submitcondition);

	VkAssert(vkResetFences(vk.device, 1, &vk.frame->finishedfence));
	VK_Prof_Collect(vk.frame);
	R_PROF_END(prof_wait);

	vk.frame->skippresent = skip;
	vk.frame->skipimage = skipimage;
	vk.frame->skipseq = skipseq;
	vk.frame->presentid = 0;
	vk.frame->finalbuf = skip?&vk.skip.img[skipimage]:&vk.backbufs[vk.bufferidx];
	vk.frame->backbuf = vk.hdr.mode?&vk.hdr.draw:vk.frame->finalbuf;
	vk.rendertarg = vk.frame->backbuf;

	vk.frame->numcbufs = 0;
	vk.rendertarg->cbuf = VK_AllocFrameCBuf();
	vk.frame->acquiresemaphore = sem;

	RSpeedEnd(RSPEED_SETUP);





	
	{
		VkCommandBufferBeginInfo begininf = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
		VkCommandBufferInheritanceInfo inh = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
		begininf.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		begininf.pInheritanceInfo = &inh;
		inh.renderPass = VK_NULL_HANDLE;	//unused
		inh.subpass = 0;					//unused
		inh.framebuffer = VK_NULL_HANDLE;	//unused
		inh.occlusionQueryEnable = VK_FALSE;
		inh.queryFlags = 0;
		inh.pipelineStatistics = 0;
		vkBeginCommandBuffer(vk.rendertarg->cbuf, &begininf);
	}
	if (r_profile.ival)
		VK_Prof_BeginCBuf(vk.rendertarg->cbuf, R_Prof_Index("screen+hud"));	//(and the scene, if nothing needs it drawn to a texture first)

//	VK_DebugFramerate();

//	vkCmdWriteTimestamp(vk.frame->cbuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, querypool, vk.bufferidx*2+0);

	if (!(vk.rendertarg->rpassflags & RP_PRESENTABLE))
	{
		VkImageMemoryBarrier imgbarrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		imgbarrier.pNext = NULL;
		imgbarrier.srcAccessMask = 0;//VK_ACCESS_MEMORY_READ_BIT;
		imgbarrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		imgbarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;//vk.rendertarg->colour.layout;	//'Alternately, oldLayout can be VK_IMAGE_LAYOUT_UNDEFINED, if the image's contents need not be preserved.'
		imgbarrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		imgbarrier.image = vk.frame->backbuf->colour.image;
		imgbarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		imgbarrier.subresourceRange.baseMipLevel = 0;
		imgbarrier.subresourceRange.levelCount = 1;
		imgbarrier.subresourceRange.baseArrayLayer = 0;
		imgbarrier.subresourceRange.layerCount = 1;
		imgbarrier.srcQueueFamilyIndex = vk.queuefam[1];
		imgbarrier.dstQueueFamilyIndex = vk.queuefam[0];
		if (vk.frame->backbuf->firstuse || vk.frame->skippresent || vk.hdr.mode)
		{	//(the skip buffer is never presented, so has no presentation layout/queue to come from)
			imgbarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			imgbarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			imgbarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		}
		vk.rendertarg->colour.layout = imgbarrier.newLayout;
		vkCmdPipelineBarrier(vk.rendertarg->cbuf, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &imgbarrier);
	}
	{
		VkImageMemoryBarrier imgbarrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		imgbarrier.pNext = NULL;
		imgbarrier.srcAccessMask = 0;
		imgbarrier.dstAccessMask = 0;//VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		imgbarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		imgbarrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		imgbarrier.image = vk.frame->backbuf->depth.image;
		imgbarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		imgbarrier.subresourceRange.baseMipLevel = 0;
		imgbarrier.subresourceRange.levelCount = 1;
		imgbarrier.subresourceRange.baseArrayLayer = 0;
		imgbarrier.subresourceRange.layerCount = 1;
		imgbarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imgbarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		if (vk.hdr.mode)
		{	//the last frame might still be using it.
			imgbarrier.srcAccessMask = imgbarrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
			vkCmdPipelineBarrier(vk.rendertarg->cbuf, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, 0, 0, NULL, 0, NULL, 1, &imgbarrier);
		}
		else
			vkCmdPipelineBarrier(vk.rendertarg->cbuf, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &imgbarrier);
	}
	VKBE_RestartFrame();
	VK_HDR_UpdateColor();

	{
		int rp = vk.frame->backbuf->rpassflags;
		VkClearValue	clearvalues[3];
		extern cvar_t r_clear;
		VkRenderPassBeginInfo rpbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};

		//attachments are: screen[1], depth[msbits], (screen[msbits])

		clearvalues[0].color.float32[0] = !!(r_clear.ival & 1);
		clearvalues[0].color.float32[1] = !!(r_clear.ival & 2);
		clearvalues[0].color.float32[2] = !!(r_clear.ival & 4);
		clearvalues[0].color.float32[3] = 1;
		clearvalues[1].depthStencil.depth = 1.0;
		clearvalues[1].depthStencil.stencil = 0;

		if (rp & RP_MULTISAMPLE)
		{
			clearvalues[2].color.float32[0] = !!(r_clear.ival & 1);
			clearvalues[2].color.float32[1] = !!(r_clear.ival & 2);
			clearvalues[2].color.float32[2] = !!(r_clear.ival & 4);
			clearvalues[2].color.float32[3] = 1;
			rpbi.clearValueCount = 3;
		}
		else
			rpbi.clearValueCount = 2;

		if (r_clear.ival || vk.frame->backbuf->firstuse)
			rpbi.renderPass = VK_GetRenderPass(RP_FULLCLEAR|rp);
		else
			rpbi.renderPass = VK_GetRenderPass(RP_DEPTHCLEAR|rp);
		rpbi.framebuffer = vk.frame->backbuf->framebuffer;
		rpbi.renderArea.offset.x = 0;
		rpbi.renderArea.offset.y = 0;
		rpbi.renderArea.extent.width = vk.frame->backbuf->colour.width;
		rpbi.renderArea.extent.height = vk.frame->backbuf->colour.height;
		rpbi.pClearValues = clearvalues;
		vkCmdBeginRenderPass(vk.rendertarg->cbuf, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

		vk.frame->backbuf->width = rpbi.renderArea.extent.width;
		vk.frame->backbuf->height = rpbi.renderArea.extent.height;

		rpbi.clearValueCount = 0;
		rpbi.pClearValues = NULL;
		rpbi.renderPass = VK_GetRenderPass(RP_RESUME|rp);
		vk.rendertarg->restartinfo = rpbi;
		vk.rendertarg->depthcleared = true;
	}
	vk.frame->backbuf->firstuse = false;
	return true;
}

struct vk_presented
{
	struct vk_fencework fw;
	struct vkframe *frame;
};
void VK_Presented(void *fw)
{
	struct vk_presented *pres = fw;
	struct vkframe *frame = pres->frame;
	pres->fw.fence = VK_NULL_HANDLE;	//don't allow that to be freed.

	while(frame->frameendjobs)
	{
		struct vk_frameend *job = frame->frameendjobs;
		frame->frameendjobs = job->next;
		job->FrameEnded(job+1);
		Z_Free(job);
	}

	frame->next = vk.unusedframes;
	vk.unusedframes = frame;
}

#if 0
void VK_DebugFramerate(void)
{
	static double lastupdatetime;
	static double lastsystemtime;
	double t;
	extern int fps_count;
	float lastfps;

	float frametime;

	t = Sys_DoubleTime();
	if ((t - lastupdatetime) >= 1.0)
	{
		lastfps = fps_count/(t - lastupdatetime);
		fps_count = 0;
		lastupdatetime = t;

		OutputDebugStringA(va("%g fps\n", lastfps));
	}
	frametime = t - lastsystemtime;
	lastsystemtime = t;
}
#endif

//vid_hdr: the frame's finished (and its render pass ended), so convert it to hdr10.
static void VK_HDR_Output(void)
{
	struct vk_rendertarg *src = vk.frame->backbuf, *dst = vk.frame->finalbuf;
	VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
	VkRenderPassBeginInfo rpbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	VkClearValue clearvalues[2];
	float white, peak;
	shader_t *s = R_RegisterShader("fte_hdr10", 0,
		"{\n"
			"program hdr10\n"
			"{\n"
				"map $sourcecolour\n"
				"nodepthtest\n"
			"}\n"
		"}\n"
		);

	//the pass left the source ready to be sampled, but it needs to have been written first.
	mb.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	b.srcAccessMask = 0;
	b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;	//we're replacing all of it
	b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	b.image = dst->colour.image;
	b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	b.subresourceRange.levelCount = 1;
	b.subresourceRange.layerCount = 1;
	b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	vkCmdPipelineBarrier(src->cbuf, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 1, &mb, 0, NULL, 1, &b);
	src->colour.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	dst->colour.layout = b.newLayout;

	memset(clearvalues, 0, sizeof(clearvalues));
	clearvalues[1].depthStencil.depth = 1;
	rpbi.renderPass = VK_GetRenderPass(RP_DEPTHCLEAR|RP_NODEPTH|RP_OUTPUT);
	rpbi.framebuffer = dst->framebuffer;
	rpbi.renderArea.extent.width = dst->colour.width;
	rpbi.renderArea.extent.height = dst->colour.height;
	rpbi.clearValueCount = countof(clearvalues);
	rpbi.pClearValues = clearvalues;
	dst->cbuf = src->cbuf;
	dst->width = dst->colour.width;
	dst->height = dst->colour.height;
	dst->restartinfo = rpbi;	//(nothing should interrupt it)
	dst->firstuse = false;
	vk.rendertarg = dst;
	VKBE_ForgetPipeline();	//it's in the middle of a command buffer, but a different pass.
	vkCmdBeginRenderPass(dst->cbuf, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
	VK_Set2D();
	VKBE_SelectMode(BEM_STANDARD);

	VK_HDR_GetLevels(&white, &peak);
	vk.sourcecolour = &src->q_colour;
	R2D_ImageColours(white, peak, VK_HDR_Gamma22()?1:0, 1+vk.hdr.deepen);
	R2D_Image(0, 0, vid.width, vid.height, 0, 0, 1, 1, s);
	R2D_ImageColours(1, 1, 1, 1);
	if (R2D_Flush)
		R2D_Flush();
	vkCmdEndRenderPass(dst->cbuf);

	vk.rendertarg = src;	//whatever's left to do uses its command buffer.
	VKBE_SelectMode(BEM_STANDARD);
	VKBE_ForgetPipeline();
}

qboolean	VK_SCR_UpdateScreen			(void)
{
	VkImageLayout fblayout;

	VK_FencedCheck();

	//a few cvars need some extra work if they're changed
	if ((vk.allowsubmissionthread && vk_submissionthread.modified) || vid_vsync.modified || vk_waitfence.modified || vid_triplebuffer.modified || vid_srgb.modified || vid_hdr.modified || vid_hdr_force.modified || vid_multisample.modified)
		vk.neednewswapchain = true;
	VK_HDR_CheckScreen();

	if (vk.devicelost)
	{	//vkQueueSubmit returning vk_error_device_lost means we give up and try resetting everything.
		//if someone's installing new drivers then wait a little time before reloading everything, in the hope that any other dependant files got copied. or something.
		//fixme: don't allow this to be spammed...
		Sys_Sleep(5);
		Con_Printf("Device was lost. Restarting video\n");
		Cmd_ExecuteString("vid_restart", RESTRICT_LOCAL);
		return false;
	}

	if (vk.neednewswapchain && !vk.frame)
	{
#ifdef VK_PRESENTER
		VK_Presenter_Stop();	//it uses the swapchain too.
#endif
#ifdef MULTITHREAD
		//kill the thread
		if (vk.submitthread)
		{
			Sys_LockConditional(vk.submitcondition);	//annoying, but required for it to be reliable with respect to other things.
			Sys_ConditionSignal(vk.submitcondition);
			Sys_UnlockConditional(vk.submitcondition);
			Sys_WaitOnThread(vk.submitthread);
			vk.submitthread = NULL;
		}
#endif
		//make sure any work is actually done BEFORE the swapchain gets destroyed
		while (vk.work)
		{
			Sys_LockConditional(vk.submitcondition);
			VK_Submit_DoWork();
			Sys_UnlockConditional(vk.submitcondition);
		}
		if (vk.dopresent)
			vk.dopresent(NULL);
		vkDeviceWaitIdle(vk.device);
		if (!VK_CreateSwapChain())
			return false;
		vk.neednewswapchain = false;

#ifdef MULTITHREAD
		if (vk.allowsubmissionthread && (vk_submissionthread.ival || !*vk_submissionthread.string))
		{
			vk.submitthread = Sys_CreateThread("vksubmission", VK_Submit_Thread, NULL, THREADP_HIGHEST, 0);
		}
#endif
	}

	if (!VK_SCR_GrabBackBuffer())
		return false;

	VKBE_Set2D(true);
	VKBE_SelectDLight(NULL, vec3_origin, NULL, 0);

	VK_PaintScreen();

	if (R2D_Flush)
		R2D_Flush();
	VK_RT_Script_End();	//in case something forgot to stop drawing to a render target.

	vkCmdEndRenderPass(vk.rendertarg->cbuf);

	fblayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	/*if (0)
	{
		vkscreencapture_t *capt = VK_AtFrameEnd(atframeend, sizeof(vkscreencapture_t));
		VkImageMemoryBarrier imgbarrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		VkBufferImageCopy region;
		imgbarrier.pNext = NULL;
		imgbarrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		imgbarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		imgbarrier.oldLayout = fblayout;
		imgbarrier.newLayout = fblayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		imgbarrier.image = vk.frame->backbuf->colour.image;
		imgbarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		imgbarrier.subresourceRange.baseMipLevel = 0;
		imgbarrier.subresourceRange.levelCount = 1;
		imgbarrier.subresourceRange.baseArrayLayer = 0;
		imgbarrier.subresourceRange.layerCount = 1;
		imgbarrier.srcQueueFamilyIndex = vk.queuefam[0];
		imgbarrier.dstQueueFamilyIndex = vk.queuefam[0];
		vkCmdPipelineBarrier(vk.frame->cbuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &imgbarrier);

		region.bufferOffset = 0;
		region.bufferRowLength = 0;		//tightly packed
		region.bufferImageHeight = 0;	//tightly packed
		region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.imageSubresource.mipLevel = 0;
		region.imageSubresource.baseArrayLayer = 0;
		region.imageSubresource.layerCount = 1;
		region.imageOffset.x = 0;
		region.imageOffset.y = 0;
		region.imageOffset.z = 0;
		region.imageExtent.width = capt->imagewidth = vk.frame->backbuf->colour.width;
		region.imageExtent.height = capt->imageheight = vk.frame->backbuf->colour.height;
		region.imageExtent.depth = 1;
		vkCmdCopyImageToBuffer(vk.frame->cbuf, vk.frame->backbuf->colour.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
	}*/

	if (vk.hdr.mode)
		VK_HDR_Output();

	if (!(vk.frame->finalbuf->rpassflags & RP_PRESENTABLE) && !vk.frame->skippresent)
	{
		VkImageMemoryBarrier imgbarrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		imgbarrier.pNext = NULL;
		imgbarrier.srcAccessMask = /*VK_ACCESS_TRANSFER_READ_BIT|*/VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		imgbarrier.dstAccessMask = 0;
		imgbarrier.oldLayout = fblayout;
		imgbarrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
		imgbarrier.image = vk.frame->finalbuf->colour.image;
		imgbarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		imgbarrier.subresourceRange.baseMipLevel = 0;
		imgbarrier.subresourceRange.levelCount = 1;
		imgbarrier.subresourceRange.baseArrayLayer = 0;
		imgbarrier.subresourceRange.layerCount = 1;
		imgbarrier.srcQueueFamilyIndex = vk.queuefam[0];
		imgbarrier.dstQueueFamilyIndex = vk.queuefam[1];
		vkCmdPipelineBarrier(vk.rendertarg->cbuf,  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &imgbarrier);
		vk.frame->finalbuf->colour.layout = imgbarrier.newLayout;
	}

//	vkCmdWriteTimestamp(vk.rendertarg->cbuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, querypool, vk.bufferidx*2+1);
	VK_Prof_EndCBuf(vk.rendertarg->cbuf);
	vkEndCommandBuffer(vk.rendertarg->cbuf);

	VKBE_FlushDynamicBuffers();

	{
		struct vk_presented *fw = Z_Malloc(sizeof(*fw));
		fw->fw.Passed = VK_Presented;
		fw->fw.fence = vk.frame->finishedfence;
		fw->frame = vk.frame;
		//hand over any post-frame jobs to the frame in question.
		vk.frame->frameendjobs = vk.frameendjobs;
		vk.frameendjobs = NULL;

		if (vk.frame->skippresent)	//rendered offscreen: no swapchain image to wait for, the presenter thread shows it.
			VK_Submit_SkipFrame(vk.rendertarg->cbuf, vk.frame->finishedfence, &fw->fw, vk.frame->skipseq, vk.frame->skipimage);
		else
			VK_Submit_Work(vk.rendertarg->cbuf, vk.frame->acquiresemaphore, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, vk.frame->finalbuf->presentsemaphore, vk.frame->finishedfence, vk.frame, &fw->fw);
	}

	//now would be a good time to do any compute work or lightmap updates...

	vk.frame = NULL;

	VK_FencedCheck();

	VID_SwapBuffers();

#ifdef TEXTEDITOR
	if (editormodal)
	{	//FIXME
		VK_SCR_GrabBackBuffer();
	}
#endif
	return true;
}

static qboolean VK_RT_IsFloatFormat(VkFormat fmt)
{
	switch(fmt)
	{
	case VK_FORMAT_R16G16B16A16_SFLOAT:
	case VK_FORMAT_R32G32B32A32_SFLOAT:
	case VK_FORMAT_R16_SFLOAT:
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
	case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
		return true;
	default:
		return false;
	}
}
//finish drawing into the script's render target (blitting the result into its texture).
static void VK_RT_Script_End(void)
{
	unsigned int m;
	if (!vk_rt_script_active)
		return;
	vk_rt_script_active = false;
	if (vk.rendertarg == &vk_rt_script)
		VKBE_RT_End(&vk_rt_script);
	else
		Con_DPrintf(CON_WARNING"VK_RT_Script_End: render target was not the active target\n");
	vk_rt_script.copytexture = NULL;
	vk_rt_script.depthcopytexture = NULL;
	for (m = 0; m < countof(vk_rt_script.mrtcopytexture); m++)
		vk_rt_script.mrtcopytexture[m] = NULL;
}
//starts drawing into an internal target of the given size, whose contents get copied into the given textures when it ends.
static qboolean VK_RT_Script_Start(unsigned int w, unsigned int h, image_t *colourtex, image_t **mrttex, unsigned int nummrt, image_t *depthtex)
{
	unsigned int rpassflags = 0, m;
	VkClearAttachment clr[R_MAX_RENDERTARGETS+1];
	VkClearRect rect;
	unsigned int numclears = 0;

	//render in fp16 if any of the textures can hold more than 8 bits, otherwise in the same format as the screen so existing pipelines can be used.
	if (colourtex && VK_RT_IsFloatFormat(colourtex->vkimage->vkformat))
		rpassflags |= RP_FP16;
	for (m = 0; m < nummrt; m++)
		if (VK_RT_IsFloatFormat(mrttex[m]->vkimage->vkformat))
			rpassflags |= RP_FP16;
	if (vk.hdr.mode && !(rpassflags & RP_FP16))
		rpassflags |= RP_8BIT;	//the scene's format might not have alpha.
	rpassflags |= nummrt<<RP_MRT_SHIFT;

	if (rpassflags != vk_rt_script.rpassflags)
		VKBE_RT_Gen(&vk_rt_script, NULL, 0, 0, true, RT_IMAGEFLAGS);	//format changed, force new buffers.
	vk_rt_script.rpassflags = rpassflags;
	VKBE_RT_Gen(&vk_rt_script, NULL, w, h, true, RT_IMAGEFLAGS);
	if (!vk_rt_script.framebuffer || vk_rt_script.nummrt != nummrt)
		return false;

	vk_rt_script.copytexture = colourtex;
	for (m = 0; m < countof(vk_rt_script.mrtcopytexture); m++)
		vk_rt_script.mrtcopytexture[m] = (m < nummrt)?mrttex[m]:NULL;
	vk_rt_script.depthcopytexture = depthtex;
	vk_rt_script.preloadtexture = !!colourtex;	//drawing composites on top of whatever was there before, like gl.
	vk_rt_script.nested = true;
	VKBE_RT_Begin(&vk_rt_script);
	vk_rt_script_active = true;

	//preloading colour leaves depth (and any mrt targets that had nothing to load) as junk, so clear them now that the pass has started.
	if (!vk_rt_script.depthcleared)
	{
		clr[numclears].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		clr[numclears].clearValue.depthStencil.depth = 1;
		clr[numclears].clearValue.depthStencil.stencil = 0;
		clr[numclears].colorAttachment = 0;
		numclears++;
		vk_rt_script.depthcleared = true;
	}
	for (m = 0; m < nummrt; m++)
	{
		if (vk_rt_script.mrtneedsclear & (1u<<m))
		{
			memset(&clr[numclears], 0, sizeof(clr[numclears]));
			clr[numclears].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			clr[numclears].colorAttachment = 1+m;
			numclears++;
		}
	}
	vk_rt_script.mrtneedsclear = 0;
	if (numclears)
	{
		rect.rect.offset.x = 0;
		rect.rect.offset.y = 0;
		rect.rect.extent.width = w;
		rect.rect.extent.height = h;
		rect.layerCount = 1;
		rect.baseArrayLayer = 0;
		vkCmdClearAttachments(vk_rt_script.cbuf, numclears, clr, 1, &rect);
	}
	return true;
}
//start drawing into the textures named by rt_destcolour[], if any.
static void VK_RT_Script_Begin(void)
{
	unsigned int w, h, mw, mh, m, nummrt = 0;
	texid_t tex, t;
	image_t *mrttex[R_MAX_RENDERTARGETS-1];
	static qboolean warned;

	if (!*r_refdef.rt_destcolour[0].texname || !vk.frame || !vk.rendertarg)
		return;
	tex = R2D_RT_GetTexture(r_refdef.rt_destcolour[0].texname, &w, &h);
	if (!TEXVALID(tex) || !tex->vkimage || !tex->vkimage->image || !w || !h)
		return;

	//multiple render targets. like gl, the list ends at the first one that isn't set.
	for (m = 1; m < R_MAX_RENDERTARGETS && *r_refdef.rt_destcolour[m].texname; m++)
	{
		t = R2D_RT_GetTexture(r_refdef.rt_destcolour[m].texname, &mw, &mh);
		if (!TEXVALID(t) || !t->vkimage || !t->vkimage->image || mw != w || mh != h)
		{
			Con_DPrintf(CON_WARNING"RT: destcolour%u (%s) is missing or a different size to destcolour0\n", m, r_refdef.rt_destcolour[m].texname);
			break;
		}
		mrttex[nummrt++] = t;
	}
	if (nummrt && !vk.independentblend && !warned)
	{
		warned = true;
		Con_Printf(CON_WARNING"Vulkan: gpu lacks independentBlend, so shaders that don't write every render target will leave junk in the others\n");
	}

	//depth is filled in by 3d views, see VK_R_RenderView.
	VK_RT_Script_Start(w, h, tex, mrttex, nummrt, NULL);
}
void	VKBE_RenderToTextureUpdate2d(qboolean destchanged)
{
	unsigned int width, height;
	if (destchanged)
	{
		if (R2D_Flush)
			R2D_Flush();
		VK_RT_Script_End();
		VK_RT_Script_Begin();
		if (vk.rendertarg)
			VK_Set2D();
	}
	else
	{
		vk.sourcecolour = *r_refdef.rt_sourcecolour.texname?R2D_RT_GetTexture(r_refdef.rt_sourcecolour.texname, &width, &height):r_nulltex;
		vk.sourcedepth = *r_refdef.rt_depth.texname?R2D_RT_GetTexture(r_refdef.rt_depth.texname, &width, &height):r_nulltex;
	}
}

static void VK_DestroyRenderPasses(void)
{
	int i;
	for (i = 0; i < countof(vk.renderpass); i++)
	{
		if (vk.renderpass[i] != VK_NULL_HANDLE)
		{
			vkDestroyRenderPass(vk.device, vk.renderpass[i], vkallocationcb);
			vk.renderpass[i] = VK_NULL_HANDLE;
		}
	}
}
VkFormat VK_RenderTargetFormat(unsigned int rpassflags)
{
	if (rpassflags & RP_FP16)
		return VK_FORMAT_R16G16B16A16_SFLOAT;
	if (rpassflags & RP_8BIT)
		return VK_FORMAT_B8G8R8A8_SRGB;
	return vk.backbufformat;
}
VkRenderPass VK_GetRenderPass(int pass)
{
	int numattachments;
	unsigned int nummrt, m;
	static	VkAttachmentReference color_reference;
	static	VkAttachmentReference depth_reference;
	static	VkAttachmentReference resolve_reference;
	static	VkAttachmentReference colour_references[R_MAX_RENDERTARGETS];	//colour + mrt extras, contiguous as the subpass wants them.
	static	VkAttachmentDescription attachments[3+R_MAX_RENDERTARGETS-1] = {{0}};
	static	VkSubpassDescription subpass = {0};
	static 	VkRenderPassCreateInfo rp_info = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};

//two render passes are compatible for piplines when they match exactly except for:
//initial and final layouts in attachment descriptions.
//load and store operations in attachment descriptions.
//image layouts in attachment references.

	if (vk.multisamplebits == VK_SAMPLE_COUNT_1_BIT)
		pass &= ~RP_MULTISAMPLE;	//no difference

	nummrt = RP_MRTCOUNT(pass);
	if ((pass & RP_MULTISAMPLE) || (pass&3)==RP_DEPTHONLY || nummrt >= R_MAX_RENDERTARGETS)
	{	//not supported together.
		pass &= ~RP_MRT_MASK;
		nummrt = 0;
	}

	if (vk.renderpass[pass] != VK_NULL_HANDLE)
		return vk.renderpass[pass];	//already built

	numattachments = 0;
	if ((pass&3)==RP_DEPTHONLY)
		color_reference.attachment = ~(uint32_t)0;	//no colour buffer...
	else
		color_reference.attachment = numattachments++;
	depth_reference.attachment = numattachments++;
	resolve_reference.attachment = ~(uint32_t)0;
	if ((pass & RP_MULTISAMPLE) && color_reference.attachment != ~(uint32_t)0)
	{	//if we're using multisample, then render to a third texture, with a resolve to the original colour texture.
		resolve_reference.attachment = color_reference.attachment;
		color_reference.attachment = numattachments++;
	}

	color_reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	depth_reference.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	resolve_reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	if (color_reference.attachment != ~(uint32_t)0)
	{
		if (pass&RP_OUTPUT)
			attachments[color_reference.attachment].format = vk.hdr.format;
		else	//FIXME: RP_VR's might be different
			attachments[color_reference.attachment].format = VK_RenderTargetFormat(pass);
		attachments[color_reference.attachment].samples = (pass & RP_MULTISAMPLE)?vk.multisamplebits:VK_SAMPLE_COUNT_1_BIT;
//		attachments[color_reference.attachment].loadOp = pass?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[color_reference.attachment].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		attachments[color_reference.attachment].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[color_reference.attachment].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		attachments[color_reference.attachment].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		attachments[color_reference.attachment].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	}

	if (depth_reference.attachment != ~(uint32_t)0)
	{
		attachments[depth_reference.attachment].format = vk.depthformat;
		attachments[depth_reference.attachment].samples = (pass & RP_MULTISAMPLE)?vk.multisamplebits:VK_SAMPLE_COUNT_1_BIT;
//		attachments[depth_reference.attachment].loadOp = pass?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_CLEAR;
		attachments[depth_reference.attachment].storeOp = (pass&RP_NODEPTH)?VK_ATTACHMENT_STORE_OP_DONT_CARE:VK_ATTACHMENT_STORE_OP_STORE;
		attachments[depth_reference.attachment].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[depth_reference.attachment].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		attachments[depth_reference.attachment].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		attachments[depth_reference.attachment].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	}

	if (resolve_reference.attachment != ~(uint32_t)0)
	{
		attachments[resolve_reference.attachment].format = vk.backbufformat;
		attachments[resolve_reference.attachment].samples = VK_SAMPLE_COUNT_1_BIT;
		attachments[resolve_reference.attachment].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[resolve_reference.attachment].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		attachments[resolve_reference.attachment].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[resolve_reference.attachment].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		attachments[resolve_reference.attachment].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		attachments[resolve_reference.attachment].finalLayout = (pass&RP_PRESENTABLE)?VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	}

	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.flags = 0;
	subpass.inputAttachmentCount = 0;
	subpass.pInputAttachments = NULL;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &color_reference;
	subpass.pResolveAttachments = (resolve_reference.attachment != ~(uint32_t)0)?&resolve_reference:NULL;
	subpass.pDepthStencilAttachment = &depth_reference;
	subpass.preserveAttachmentCount = 0;
	subpass.pPreserveAttachments = NULL;

	rp_info.attachmentCount = numattachments;
	rp_info.pAttachments = attachments;
	rp_info.subpassCount = 1;
	rp_info.pSubpasses = &subpass;
	rp_info.dependencyCount = 0;
	rp_info.pDependencies = NULL;

	switch(pass&3)
	{
	case RP_RESUME:
		//nothing cleared, both are just re-loaded.
		attachments[color_reference.attachment].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		attachments[depth_reference.attachment].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		break;
	case RP_DEPTHCLEAR:
		//depth cleared, colour is whatever.
		attachments[depth_reference.attachment].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		attachments[color_reference.attachment].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[depth_reference.attachment].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
		break;
	case RP_FULLCLEAR:
		//both cleared
		attachments[color_reference.attachment].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		attachments[depth_reference.attachment].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		attachments[color_reference.attachment].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
		attachments[depth_reference.attachment].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
		break;
	case RP_DEPTHONLY:
		attachments[depth_reference.attachment].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
//		attachments[color_reference.attachment].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[depth_reference.attachment].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;

		attachments[depth_reference.attachment].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	}

	if ((pass & RP_SAMPLED) && !(pass & RP_MULTISAMPLE) && color_reference.attachment != ~(uint32_t)0)
	{	//leave our offscreen colour and depth buffers ready to be sampled (they were previously sampled while still in attachment layouts, which is invalid).
		attachments[color_reference.attachment].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		attachments[depth_reference.attachment].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		if ((pass&3) == RP_RESUME)
		{
			attachments[color_reference.attachment].initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			attachments[depth_reference.attachment].initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		}
		else
			attachments[color_reference.attachment].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;	//cleared or don't-care (depth is cleared, so already undefined)
	}

	if (nummrt)
	{	//extra colour attachments come after depth, and behave exactly like the main colour attachment.
		colour_references[0] = color_reference;
		for (m = 0; m < nummrt; m++)
		{
			colour_references[1+m].attachment = numattachments;
			colour_references[1+m].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			attachments[numattachments++] = attachments[color_reference.attachment];
		}
		subpass.colorAttachmentCount = 1+nummrt;
		subpass.pColorAttachments = colour_references;
		rp_info.attachmentCount = numattachments;
	}

	VkAssert(vkCreateRenderPass(vk.device, &rp_info, vkallocationcb, &vk.renderpass[pass]));
	DebugSetName(VK_OBJECT_TYPE_RENDER_PASS, (uint64_t)vk.renderpass[pass], va("RP%i", pass));
	return vk.renderpass[pass];
}

void VK_DoPresent(struct vkframe *theframe)
{
	VkResult err;
	uint32_t framenum;
	VkPresentInfoKHR presinfo = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
	if (!theframe)
		return;	//used to ensure that the queue is flushed at shutdown
	framenum = theframe->finalbuf - vk.backbufs;
	presinfo.waitSemaphoreCount = 1;
	presinfo.pWaitSemaphores = &theframe->finalbuf->presentsemaphore;
	presinfo.swapchainCount = 1;
	presinfo.pSwapchains = &vk.swapchain;
	presinfo.pImageIndices = &framenum;
#ifdef VK_KHR_present_id
	VkPresentIdKHR presid = {VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
	if (vk.khr_present_id && theframe->presentid)
	{
		presid.swapchainCount = 1;
		presid.pPresentIds = &theframe->presentid;
		presinfo.pNext = &presid;
	}
#endif

	{
		RSpeedMark();
		err = vkQueuePresentKHR(vk.queue_present, &presinfo);
		RSpeedEnd(RSPEED_PRESENT);
	}
	{
		RSpeedMark();
		if (err == VK_SUBOPTIMAL_KHR && vk.scaledextent)
			err = VK_SUCCESS;	//expected: the swapchain is smaller than the window on purpose.
		if (err)
		{
			if (err == VK_SUBOPTIMAL_KHR)
				Con_DPrintf("vkQueuePresentKHR: VK_SUBOPTIMAL_KHR\n");
			else if (err == VK_ERROR_OUT_OF_DATE_KHR)
				Con_DPrintf("vkQueuePresentKHR: VK_ERROR_OUT_OF_DATE_KHR\n");
			else
				Con_Printf("ERROR: vkQueuePresentKHR: %i\n", err);
			vk.neednewswapchain = true;
		}
		else
		{
			int r = vk.acquirelast%ACQUIRELIMIT;
			uint64_t timeout = (vk.acquirelast==vk.acquirenext)?UINT64_MAX:0;	//
			err = vkAcquireNextImageKHR(vk.device, vk.swapchain, timeout, vk.acquiresemaphores[r], vk.acquirefences[r], &vk.acquirebufferidx[r]);
			switch(err)
			{
			case VK_SUBOPTIMAL_KHR:	//success, but with a warning.
				if (!vk.scaledextent)	//(expected when the swapchain is smaller than the window on purpose)
					vk.neednewswapchain = true;
				vk.acquirelast++;
				break;
			case VK_SUCCESS:	//success
				vk.acquirelast++;
				break;

			//we gave the presentation engine an image, but its refusing to give us one back.
			//logically this means the implementation lied about its VkSurfaceCapabilitiesKHR::minImageCount
			case VK_TIMEOUT:	//'success', yet still no result
			case VK_NOT_READY:
				//no idea how to handle. let it slip?
				if (vk.acquirelast == vk.acquirenext)
					vk.neednewswapchain = true;	//slipped too much
				break;

			case VK_ERROR_OUT_OF_DATE_KHR:
				//unable to present, but we at least don't need to throw everything away.
				vk.neednewswapchain = true;
				break;
			case VK_ERROR_DEVICE_LOST:
			case VK_ERROR_OUT_OF_HOST_MEMORY:
			case VK_ERROR_OUT_OF_DEVICE_MEMORY:
			case VK_ERROR_SURFACE_LOST_KHR:
				//something really bad happened.
				Con_Printf("ERROR: vkAcquireNextImageKHR: %s\n", VK_VKErrorToString(err));
				vk.neednewswapchain = true;
				vk.devicelost = true;
				break;
			default:
			//case VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT:
				//we don't know why we're getting this. vendor problem.
				Con_Printf("ERROR: vkAcquireNextImageKHR: undocumented/extended %s\n", VK_VKErrorToString(err));
				vk.neednewswapchain = true;
				vk.devicelost = true;	//this might be an infinite loop... no idea how to handle it.
				break;
			}
		}
		RSpeedEnd(RSPEED_ACQUIRE);
	}
}

static void VK_Submit_DoWork(void)
{
	VkCommandBuffer cbuf[64];
	VkSemaphore wsem[64];
	VkPipelineStageFlags wsemstageflags[64];
	VkSemaphore ssem[64];

	VkQueue	subqueue = NULL;
	VkSubmitInfo subinfo[64];
	unsigned int subcount = 0;
	struct vkwork_s *work;
	struct vkframe *present = NULL;
	VkFence waitfence = VK_NULL_HANDLE;
	VkResult err;
	struct vk_fencework *fencedwork = NULL;
	qboolean errored = false;
	uint64_t skipseq = 0;
	int skipimage = -1;
#ifdef VK_PRESENTER
	VkTimelineSemaphoreSubmitInfo tlinfo = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
#endif

	while(vk.work && !present && !waitfence && !fencedwork && !skipseq && subcount < countof(subinfo))
	{
		work = vk.work;
		if (subcount && subqueue != work->queue)
			break;
		subinfo[subcount].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		subinfo[subcount].pNext = NULL;
		subinfo[subcount].waitSemaphoreCount = work->semwait?1:0;
		subinfo[subcount].pWaitSemaphores = &wsem[subcount];
		wsem[subcount] = work->semwait;
		subinfo[subcount].pWaitDstStageMask = &wsemstageflags[subcount];
		wsemstageflags[subcount] = work->semwaitstagemask;
		subinfo[subcount].commandBufferCount = work->cmdbuf?1:0;
		subinfo[subcount].pCommandBuffers = &cbuf[subcount];
		cbuf[subcount] = work->cmdbuf;
		subinfo[subcount].signalSemaphoreCount = work->semsignal?1:0;
		subinfo[subcount].pSignalSemaphores = &ssem[subcount];
		ssem[subcount] = work->semsignal;
		waitfence = work->fencesignal;
		fencedwork = work->fencedwork;
		subqueue = work->queue;

		subcount++;

		present = work->present;

#ifdef VK_PRESENTER
		if (work->skipseq && vk.skip.timeline)
		{	//vk_presentskip frame: also signal the timeline, so the presenter knows when it's finished. (always the last in the batch)
			skipseq = work->skipseq;
			skipimage = work->skipimage;
			subinfo[subcount-1].signalSemaphoreCount = 1;
			subinfo[subcount-1].pSignalSemaphores = &vk.skip.timeline;	//(skip frames never have their own signal semaphore)
			tlinfo.signalSemaphoreValueCount = 1;
			tlinfo.pSignalSemaphoreValues = &skipseq;
			subinfo[subcount-1].pNext = &tlinfo;
		}
#endif

		vk.work = work->next;
		Z_Free(work);
	}

	Sys_UnlockConditional(vk.submitcondition);	//don't block people giving us work while we're occupied
	if (subcount || waitfence)
	{
		RSpeedMark();
#ifdef VK_PRESENTER
		if (vk.skip.shared && vk.skip.qlock)
		{
			Sys_LockMutex(vk.skip.qlock);
			err = vkQueueSubmit(subqueue, subcount, subinfo, waitfence);
			Sys_UnlockMutex(vk.skip.qlock);
		}
		else
#endif
			err = vkQueueSubmit(subqueue, subcount, subinfo, waitfence);
		if (err)
		{
			if (!vk.devicelost)
				Con_Printf(CON_ERROR "ERROR: vkQueueSubmit: %s\n", VK_VKErrorToString(err));
			errored = vk.neednewswapchain = true;
			vk.devicelost |= (err==VK_ERROR_DEVICE_LOST);
		}
		RSpeedEnd(RSPEED_SUBMIT);
	}

	if (present && !errored)
	{
		vk.dopresent(present);
	}
#ifdef VK_PRESENTER
	if (skipseq && !errored)
		VK_Skip_FrameSubmitted(skipimage, skipseq);
#endif
	
	Sys_LockConditional(vk.submitcondition);

	if (fencedwork)
	{	//this is used for loading and cleaning up things after the gpu has consumed it.
		if (vk.fencework_last)
		{
			vk.fencework_last->next = fencedwork;
			vk.fencework_last = fencedwork;
		}
		else
			vk.fencework_last = vk.fencework = fencedwork;
	}
}

#ifdef MULTITHREAD
//oh look. a thread.
//nvidia's drivers seem to like doing a lot of blocking in queuesubmit and queuepresent(despite the whole QUEUE thing).
//so thread this work so the main thread doesn't have to block so much.
int VK_Submit_Thread(void *arg)
{
	Sys_LockConditional(vk.submitcondition);
	while(!vk.neednewswapchain)
	{
		if (!vk.work)
			Sys_ConditionWait(vk.submitcondition);

		VK_Submit_DoWork();
	}
	Sys_UnlockConditional(vk.submitcondition);
	return true;
}
#endif

static void VK_Submit_Queue(struct vkwork_s *work);
void VK_Submit_Work(VkCommandBuffer cmdbuf, VkSemaphore semwait, VkPipelineStageFlags semwaitstagemask, VkSemaphore semsignal, VkFence fencesignal, struct vkframe *presentframe, struct vk_fencework *fencedwork)
{
	struct vkwork_s *work = Z_Malloc(sizeof(*work));

	work->queue = vk.queue_render;
	work->cmdbuf = cmdbuf;
	work->semwait = semwait;
	work->semwaitstagemask = semwaitstagemask;
	work->semsignal = semsignal;
	work->fencesignal = fencesignal;
	work->present = presentframe;
	work->fencedwork = fencedwork;
	work->skipseq = 0;
	work->skipimage = -1;
	VK_Submit_Queue(work);
}
//vk_presentskip frame: no swapchain involvement, just tell the presenter about it once it's been submitted.
static void VK_Submit_SkipFrame(VkCommandBuffer cmdbuf, VkFence fencesignal, struct vk_fencework *fencedwork, uint64_t skipseq, int skipimage)
{
	struct vkwork_s *work = Z_Malloc(sizeof(*work));

	work->queue = vk.queue_render;
	work->cmdbuf = cmdbuf;
	work->fencesignal = fencesignal;
	work->fencedwork = fencedwork;
	work->skipseq = skipseq;
	work->skipimage = skipimage;
	VK_Submit_Queue(work);
}
static void VK_Submit_Queue(struct vkwork_s *work)
{
	struct vkwork_s **link;

	Sys_LockConditional(vk.submitcondition);

#ifdef MULTITHREAD
	if (vk.neednewswapchain && vk.submitthread)
	{	//if we're trying to kill the submission thread, don't post work to it - instead wait for it to die cleanly then do it ourselves.
		Sys_ConditionSignal(vk.submitcondition);
		Sys_UnlockConditional(vk.submitcondition);
		Sys_WaitOnThread(vk.submitthread);
		vk.submitthread = NULL;
		Sys_LockConditional(vk.submitcondition);	//annoying, but required for it to be reliable with respect to other things.
	}
#endif

	//add it on the end in a lazy way.
	for (link = &vk.work; *link; link = &(*link)->next)
		;
	*link = work;

#ifdef MULTITHREAD
	if (vk.submitthread)
		Sys_ConditionSignal(vk.submitcondition);
	else
#endif
		VK_Submit_DoWork();
	Sys_UnlockConditional(vk.submitcondition);
}

void VK_Submit_Sync(void)
{
	Sys_LockConditional(vk.submitcondition);
	//FIXME: 
	if (vk.skip.qlock)
		Sys_LockMutex(vk.skip.qlock);	//(the presenter thread's queue must not be in use during this)
	vkDeviceWaitIdle(vk.device); //just in case
	if (vk.skip.qlock)
		Sys_UnlockMutex(vk.skip.qlock);
	Sys_UnlockConditional(vk.submitcondition);
}

void VK_CheckTextureFormats(void)
{
	struct {
		unsigned int pti;
		VkFormat vulkan;
		unsigned int needextra;
	} texfmt[] =
	{
		{PTI_RGBA8,				VK_FORMAT_R8G8B8A8_UNORM,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_RGBX8,				VK_FORMAT_R8G8B8A8_UNORM,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BGRA8,				VK_FORMAT_B8G8R8A8_UNORM,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BGRX8,				VK_FORMAT_B8G8R8A8_UNORM,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},

		{PTI_RGB8,				VK_FORMAT_R8G8B8_UNORM,				VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BGR8,				VK_FORMAT_B8G8R8_UNORM,				VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},

		{PTI_RGBA8_SRGB,		VK_FORMAT_R8G8B8A8_SRGB,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_RGBX8_SRGB,		VK_FORMAT_R8G8B8A8_SRGB,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_BGRA8_SRGB,		VK_FORMAT_B8G8R8A8_SRGB,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_BGRX8_SRGB,		VK_FORMAT_B8G8R8A8_SRGB,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},

		{PTI_E5BGR9,			VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_B10G11R11F,		VK_FORMAT_B10G11R11_UFLOAT_PACK32,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_A2BGR10,			VK_FORMAT_A2B10G10R10_UNORM_PACK32,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_RGB565,			VK_FORMAT_R5G6B5_UNORM_PACK16,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_RGBA4444,			VK_FORMAT_R4G4B4A4_UNORM_PACK16,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
#ifdef VK_EXT_4444_formats
		{PTI_ARGB4444,			VK_FORMAT_A4R4G4B4_UNORM_PACK16_EXT,VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
#endif
		{PTI_RGBA5551,			VK_FORMAT_R5G5B5A1_UNORM_PACK16,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ARGB1555,			VK_FORMAT_A1R5G5B5_UNORM_PACK16,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_RGBA16F,			VK_FORMAT_R16G16B16A16_SFLOAT,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT},
		{PTI_RGBA32F,			VK_FORMAT_R32G32B32A32_SFLOAT,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT},
		{PTI_RGB32F,			VK_FORMAT_R32G32B32_SFLOAT,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_L8,				VK_FORMAT_R8_UNORM,					VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_L8A8,				VK_FORMAT_R8G8_UNORM,				VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_L8_SRGB,			VK_FORMAT_R8_SRGB,					VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_R8,				VK_FORMAT_R8_UNORM,					VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_RG8,				VK_FORMAT_R8G8_UNORM,				VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_R8_SNORM,			VK_FORMAT_R8_SNORM,					VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_RG8_SNORM,			VK_FORMAT_R8G8_SNORM,				VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_R16,				VK_FORMAT_R16_UNORM,				VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_RGBA16,			VK_FORMAT_R16G16B16A16_UNORM,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_R16F,				VK_FORMAT_R16_SFLOAT,				VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
		{PTI_R32F,				VK_FORMAT_R32_SFLOAT,				VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},

		{PTI_DEPTH16,			VK_FORMAT_D16_UNORM,				VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT},
		{PTI_DEPTH24,			VK_FORMAT_X8_D24_UNORM_PACK32,		VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT},
		{PTI_DEPTH32,			VK_FORMAT_D32_SFLOAT,				VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT},
		{PTI_DEPTH24_8,			VK_FORMAT_D24_UNORM_S8_UINT,		VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT},

		{PTI_BC1_RGB,			VK_FORMAT_BC1_RGB_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC1_RGBA,			VK_FORMAT_BC1_RGBA_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC2_RGBA,			VK_FORMAT_BC2_UNORM_BLOCK,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC3_RGBA,			VK_FORMAT_BC3_UNORM_BLOCK,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC1_RGB_SRGB,		VK_FORMAT_BC1_RGB_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC1_RGBA_SRGB,		VK_FORMAT_BC1_RGBA_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC2_RGBA_SRGB,		VK_FORMAT_BC2_SRGB_BLOCK,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC3_RGBA_SRGB,		VK_FORMAT_BC3_SRGB_BLOCK,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC4_R,				VK_FORMAT_BC4_UNORM_BLOCK,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC4_R_SNORM,		VK_FORMAT_BC4_SNORM_BLOCK,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC5_RG,			VK_FORMAT_BC5_UNORM_BLOCK,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC5_RG_SNORM,		VK_FORMAT_BC5_SNORM_BLOCK,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC6_RGB_UFLOAT,	VK_FORMAT_BC6H_UFLOAT_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC6_RGB_SFLOAT,	VK_FORMAT_BC6H_SFLOAT_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC7_RGBA,			VK_FORMAT_BC7_UNORM_BLOCK,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_BC7_RGBA_SRGB,		VK_FORMAT_BC7_SRGB_BLOCK,			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ETC1_RGB8,			VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},	//vulkan doesn't support etc1 (but that's okay, because etc2 is a superset).
		{PTI_ETC2_RGB8,			VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ETC2_RGB8A1,		VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK,VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ETC2_RGB8A8,		VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ETC2_RGB8_SRGB,	VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ETC2_RGB8A1_SRGB,	VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ETC2_RGB8A8_SRGB,	VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_EAC_R11,			VK_FORMAT_EAC_R11_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_EAC_R11_SNORM,		VK_FORMAT_EAC_R11_SNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_EAC_RG11,			VK_FORMAT_EAC_R11G11_UNORM_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_EAC_RG11_SNORM,	VK_FORMAT_EAC_R11G11_SNORM_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_4X4_LDR,		VK_FORMAT_ASTC_4x4_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_5X4_LDR,		VK_FORMAT_ASTC_5x4_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_5X5_LDR,		VK_FORMAT_ASTC_5x5_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_6X5_LDR,		VK_FORMAT_ASTC_6x5_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_6X6_LDR,		VK_FORMAT_ASTC_6x6_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_8X5_LDR,		VK_FORMAT_ASTC_8x5_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_8X6_LDR,		VK_FORMAT_ASTC_8x6_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_8X8_LDR,		VK_FORMAT_ASTC_8x8_UNORM_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X5_LDR,		VK_FORMAT_ASTC_10x5_UNORM_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X6_LDR,		VK_FORMAT_ASTC_10x6_UNORM_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X8_LDR,		VK_FORMAT_ASTC_10x8_UNORM_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X10_LDR,	VK_FORMAT_ASTC_10x10_UNORM_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_12X10_LDR,	VK_FORMAT_ASTC_12x10_UNORM_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_12X12_LDR,	VK_FORMAT_ASTC_12x12_UNORM_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_4X4_SRGB,		VK_FORMAT_ASTC_4x4_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_5X4_SRGB,		VK_FORMAT_ASTC_5x4_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_5X5_SRGB,		VK_FORMAT_ASTC_5x5_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_6X5_SRGB,		VK_FORMAT_ASTC_6x5_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_6X6_SRGB,		VK_FORMAT_ASTC_6x6_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_8X5_SRGB,		VK_FORMAT_ASTC_8x5_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_8X6_SRGB,		VK_FORMAT_ASTC_8x6_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_8X8_SRGB,		VK_FORMAT_ASTC_8x8_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X5_SRGB,	VK_FORMAT_ASTC_10x5_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X6_SRGB,	VK_FORMAT_ASTC_10x6_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X8_SRGB,	VK_FORMAT_ASTC_10x8_SRGB_BLOCK,		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X10_SRGB,	VK_FORMAT_ASTC_10x10_SRGB_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_12X10_SRGB,	VK_FORMAT_ASTC_12x10_SRGB_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_12X12_SRGB,	VK_FORMAT_ASTC_12x12_SRGB_BLOCK,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},

#ifdef VK_EXT_texture_compression_astc_hdr
		{PTI_ASTC_4X4_HDR,		VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_5X4_HDR,		VK_FORMAT_ASTC_5x4_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_5X5_HDR,		VK_FORMAT_ASTC_5x5_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_6X5_HDR,		VK_FORMAT_ASTC_6x5_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_6X6_HDR,		VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_8X5_HDR,		VK_FORMAT_ASTC_8x5_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_8X6_HDR,		VK_FORMAT_ASTC_8x6_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_8X8_HDR,		VK_FORMAT_ASTC_8x8_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X5_HDR,		VK_FORMAT_ASTC_10x5_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X6_HDR,		VK_FORMAT_ASTC_10x6_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X8_HDR,		VK_FORMAT_ASTC_10x8_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_10X10_HDR,	VK_FORMAT_ASTC_10x10_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_12X10_HDR,	VK_FORMAT_ASTC_12x10_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
		{PTI_ASTC_12X12_HDR,	VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK_EXT,	VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
#endif
	};
	unsigned int i;
	VkPhysicalDeviceProperties props;

	vkGetPhysicalDeviceProperties(vk.gpu, &props);
	vk.limits = props.limits;

	sh_config.texture2d_maxsize = props.limits.maxImageDimension2D;
	sh_config.texturecube_maxsize = props.limits.maxImageDimensionCube;
	sh_config.texture2darray_maxlayers = props.limits.maxImageArrayLayers;

	for (i = 0; i < countof(texfmt); i++)
	{
		unsigned int need = /*VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |*/ texfmt[i].needextra;
		VkFormatProperties fmt;
		vkGetPhysicalDeviceFormatProperties(vk.gpu, texfmt[i].vulkan, &fmt);

		if ((fmt.optimalTilingFeatures & need) == need)
			sh_config.texfmt[texfmt[i].pti] = true;
	}

	if (sh_config.texfmt[PTI_BC1_RGBA] && sh_config.texfmt[PTI_BC2_RGBA] && sh_config.texfmt[PTI_BC3_RGBA] && sh_config.texfmt[PTI_BC5_RG] && sh_config.texfmt[PTI_BC7_RGBA])
		sh_config.hw_bc = 3;
	if (sh_config.texfmt[PTI_ETC2_RGB8] && sh_config.texfmt[PTI_ETC2_RGB8A1] && sh_config.texfmt[PTI_ETC2_RGB8A8] && sh_config.texfmt[PTI_EAC_RG11])
		sh_config.hw_etc = 2;
	if (sh_config.texfmt[PTI_ASTC_4X4_LDR])
		sh_config.hw_astc = 1;	//the core vulkan formats refer to the ldr profile. hdr is a separate extension, which is still not properly specified..
	if (sh_config.texfmt[PTI_ASTC_4X4_HDR])
		sh_config.hw_astc = 2;	//the core vulkan formats refer to the ldr profile. hdr is a separate extension, which is still not properly specified..
}

//creates a vulkan instance with the additional extensions, and hands a copy of the instance to the caller.
qboolean VK_CreateInstance(vrsetup_t *info, char *vrexts, void *result)
{
	VkInstanceCreateInfo inst_info = *(VkInstanceCreateInfo*)info->userctx;
	VkResult err;
	const char *ext[64];
	unsigned int numext = inst_info.enabledExtensionCount;
	memcpy(ext, inst_info.ppEnabledExtensionNames, numext*sizeof(*ext));
	while (vrexts && numext < countof(ext))
	{
		ext[numext++] = vrexts;
		vrexts = strchr(vrexts, ' ');
		if (!vrexts)
			break;
		*vrexts++ = 0;
	}

	err = vkCreateInstance(&inst_info, vkallocationcb, &vk.instance);
	if (err == VK_ERROR_LAYER_NOT_PRESENT && inst_info.enabledLayerCount>0 && !strcmp(inst_info.ppEnabledLayerNames[inst_info.enabledLayerCount-1], "VK_LAYER_KHRONOS_validation"))
	{	//if we can't do debugging then just try to create a context without it.
		Con_Printf(CON_WARNING"VK_ERROR_LAYER_NOT_PRESENT... trying again without debug layers\n");
		inst_info.enabledLayerCount--;
		err = vkCreateInstance(&inst_info, vkallocationcb, &vk.instance);
	}
	switch(err)
	{
	case VK_ERROR_INCOMPATIBLE_DRIVER:
		Con_Printf(CON_ERROR"VK_ERROR_INCOMPATIBLE_DRIVER: please install an appropriate vulkan driver\n");
		return false;
	case VK_ERROR_EXTENSION_NOT_PRESENT:
		Con_Printf(CON_ERROR"VK_ERROR_EXTENSION_NOT_PRESENT: something on a system level is probably misconfigured\n");
		return false;
	case VK_ERROR_LAYER_NOT_PRESENT:
		Con_Printf(CON_ERROR"VK_ERROR_LAYER_NOT_PRESENT: requested layer is not known/usable\n");
		return false;
	default:
		Con_Printf(CON_ERROR"Unknown vulkan instance creation error: %x\n", err);
		return false;
	case VK_SUCCESS:
		break;
	}

	if (result)
	{
		*(VkInstance*)result = vk.instance;
		((VkInstanceCreateInfo*)info->userctx)->enabledLayerCount = inst_info.enabledLayerCount;
	}
	return true;
}

qboolean VK_EnumerateDevices (void *usercontext, void(*callback)(void *context, const char *devicename, const char *outputname, const char *desc), const char *descprefix, PFN_vkGetInstanceProcAddr vk_GetInstanceProcAddr)
{
	VkInstance vk_instance;

	VkApplicationInfo app;
	VkInstanceCreateInfo inst_info;

	#if 0	//for quicky debugging...
		#define VKFunc(n) int vk##n;
			VKFuncs
		#undef VKFunc
	#endif

	#define VKFunc(n) PFN_vk##n vk_##n;
		VKFunc(CreateInstance)

		VKFunc(DestroyInstance)
		VKFunc(EnumeratePhysicalDevices)
		VKFunc(GetPhysicalDeviceProperties)
	#undef VKFunc

	//get second set of pointers... (instance-level)
#ifdef VK_NO_PROTOTYPES
	if (!vk_GetInstanceProcAddr)
		return false;
	#define VKFunc(n) vk_##n = (PFN_vk##n)vk_GetInstanceProcAddr(VK_NULL_HANDLE, "vk"#n);
		//VKFunc(EnumerateInstanceLayerProperties)
		//VKFunc(EnumerateInstanceExtensionProperties)
		VKFunc(CreateInstance)
	#undef VKFunc
#endif

	memset(&app, 0, sizeof(app));
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.pNext = NULL;
	app.pApplicationName = FULLENGINENAME;
	app.applicationVersion = revision_number(false);
	app.pEngineName = "FTE Quake";
	app.engineVersion = VK_MAKE_VERSION(FTE_VER_MAJOR, FTE_VER_MINOR, 0);
	app.apiVersion = VK_API_VERSION_1_0;	//make sure it works...

	memset(&inst_info, 0, sizeof(inst_info));
	inst_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	inst_info.pApplicationInfo = &app;
	inst_info.enabledLayerCount = vklayercount;
	inst_info.ppEnabledLayerNames = vklayerlist;
	inst_info.enabledExtensionCount = 0;
	inst_info.ppEnabledExtensionNames = NULL;

	if (vk_CreateInstance(&inst_info, vkallocationcb, &vk_instance) != VK_SUCCESS)
		return false;

	//third set of functions...
#ifdef VK_NO_PROTOTYPES
	//vk_GetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)vk_GetInstanceProcAddr(vk_instance, "vkGetInstanceProcAddr");
	#define VKFunc(n) vk_##n = (PFN_vk##n)vk_GetInstanceProcAddr(vk_instance, "vk"#n);
		VKFunc(DestroyInstance)
		VKFunc(EnumeratePhysicalDevices)
		VKFunc(GetPhysicalDeviceProperties)
	#undef VKFunc
#endif

	//enumerate the gpus
	{
		uint32_t gpucount = 0, i;
		VkPhysicalDevice *devs;
		char gpuname[64];

		vk_EnumeratePhysicalDevices(vk_instance, &gpucount, NULL);
		if (!gpucount)
			return false;
		devs = malloc(sizeof(VkPhysicalDevice)*gpucount);
		vk_EnumeratePhysicalDevices(vk_instance, &gpucount, devs);
		for (i = 0; i < gpucount; i++)
		{
			VkPhysicalDeviceProperties props;
			vk_GetPhysicalDeviceProperties(devs[i], &props);

			Q_snprintfz(gpuname, sizeof(gpuname), "GPU%u", i);
			//FIXME: make sure its not a number or GPU#...
			callback(usercontext, gpuname, "", va("%s%s", descprefix, props.deviceName));
		}
		free(devs);
	}

	vk_DestroyInstance(vk_instance, vkallocationcb);
	return true;
}

//initialise the vulkan instance, context, device, etc.
qboolean VK_Init(rendererstate_t *info, const char *const*sysextnames, unsigned int numsysext, qboolean (*createSurface)(void), void (*dopresent)(struct vkframe *theframe))
{
	VkQueueFamilyProperties *queueprops;
	VkResult err;
	VkApplicationInfo app;
	VkInstanceCreateInfo inst_info;
	qboolean portabilityenum = false;
	int gpuidx = 0;
	const char *extensions[16];
	uint32_t extensions_count = 0;

	qboolean	ignorequeuebugs = false;
	qboolean okay;
	vrsetup_t vrsetup = {sizeof(vrsetup)};

	//device extensions that want to enable
	//initialised in reverse order, so superseeded should name later extensions.
	struct
	{
		qboolean *flag;
		const char *name;
		cvar_t *var;
		qboolean def;				//default value when the cvar is empty.
		qboolean *superseeded;		//if this is set then the extension will not be enabled after all
		const char *warningtext;	//printed if the extension is requested but not supported by the device
		qboolean supported;
	} knowndevexts[] =
	{
		{&vk.khr_swapchain,					VK_KHR_SWAPCHAIN_EXTENSION_NAME,				NULL,							true, NULL, " Nothing will be drawn!"},
		{&vk.khr_portability_subset,		"VK_KHR_portability_subset",					NULL,							true, NULL, NULL},	//must be enabled when a device (MoltenVK) offers it.
		{&vk.khr_get_memory_requirements2,	VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,&vk_khr_get_memory_requirements2,true, NULL, NULL},
		{&vk.khr_dedicated_allocation,		VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,		&vk_khr_dedicated_allocation,	true, NULL, NULL},
		{&vk.khr_push_descriptor,			VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,			&vk_khr_push_descriptor,		true, NULL, NULL},
		{&vk.khr_present_id,				"VK_KHR_present_id",							NULL,							true, NULL, NULL},	//for vk_presentskip (filtered below)
		{&vk.khr_present_wait,				"VK_KHR_present_wait",							NULL,							true, NULL, NULL},
		{&vk.khr_present_id2,				"VK_KHR_present_id2",							NULL,							true, NULL, NULL},
		{&vk.khr_present_wait2,				"VK_KHR_present_wait2",							NULL,							true, NULL, NULL},
		{&vk.ext_hdr_metadata,				"VK_EXT_hdr_metadata",							NULL,							true, NULL, NULL},	//for vid_hdr
		{&vk.amd_rasterization_order,		VK_AMD_RASTERIZATION_ORDER_EXTENSION_NAME,		&vk_amd_rasterization_order,	false, NULL, NULL},
#ifdef VK_KHR_fragment_shading_rate
		{&vk.khr_fragment_shading_rate,		VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME,	&vK_khr_fragment_shading_rate,	true, NULL, NULL},
#endif
#ifdef VK_EXT_astc_decode_mode
		{&vk.ext_astc_decode_mode,			VK_EXT_ASTC_DECODE_MODE_EXTENSION_NAME,			&vk_ext_astc_decode_mode,		true,  NULL, NULL},
#endif
#ifdef VK_KHR_acceleration_structure
		{&vk.khr_deferred_host_operations,  VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,	&vk_khr_ray_query,				true,  NULL, NULL},	//dependancy of khr_acceleration_structure
		{&vk.khr_acceleration_structure,	VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,	&vk_khr_ray_query,				true,  NULL, NULL},
#endif
#ifdef VK_KHR_ray_query
		{&vk.khr_ray_query,					VK_KHR_RAY_QUERY_EXTENSION_NAME,				&vk_khr_ray_query,				true,  NULL, NULL},
#endif
	};
	size_t e;

	for (e = 0; e < countof(knowndevexts); e++)
		*knowndevexts[e].flag = false;
	vk.neednewswapchain = true;
	vk.triplebuffer = info->triplebuffer;
	vk.vsync = info->wait;
	vk.dopresent = dopresent?dopresent:VK_DoPresent;
	memset(&sh_config, 0, sizeof(sh_config));


	//get second set of pointers... (instance-level)
#ifdef VK_NO_PROTOTYPES
	if (!vkGetInstanceProcAddr)
	{
		Con_Printf(CON_ERROR"vkGetInstanceProcAddr is null\n");
		return false;
	}
#define VKFunc(n) vk##n = (PFN_vk##n)vkGetInstanceProcAddr(VK_NULL_HANDLE, "vk"#n);
	VKInstFuncs
#undef VKFunc
#endif

	//try and enable some instance extensions...
	{
		qboolean surfext = false;
		uint32_t count, i, j;
		portabilityenum = false;
		VkExtensionProperties *ext;
#ifdef VK_EXT_debug_utils
		qboolean havedebugutils = false;
#endif
#ifdef VK_EXT_debug_report
		qboolean havedebugreport = false;
#endif
		if (VK_SUCCESS!=vkEnumerateInstanceExtensionProperties(NULL, &count, NULL))
			count = 0;
		ext = malloc(sizeof(*ext)*count);
		if (!ext || VK_SUCCESS!=vkEnumerateInstanceExtensionProperties(NULL, &count, ext))
			count = 0;
		for (i = 0; i < count && extensions_count < countof(extensions); i++)
		{
			Con_DLPrintf(2, " vki: %s\n", ext[i].extensionName);
#ifdef VK_EXT_debug_utils
			if (!strcmp(ext[i].extensionName, VK_EXT_DEBUG_REPORT_EXTENSION_NAME))
				havedebugutils = true;
#endif
#ifdef VK_EXT_debug_report
			if (!strcmp(ext[i].extensionName, VK_EXT_DEBUG_REPORT_EXTENSION_NAME))
				havedebugreport = true;
#endif
			if (!strcmp(ext[i].extensionName, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
				extensions[extensions_count++] = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
#ifdef VK_KHR_present_wait
			else if (sysextnames && !strcmp(ext[i].extensionName, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME))
			{
				extensions[extensions_count++] = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
				vk_surfacecaps2 = true;
			}
#endif
			else if (!strcmp(ext[i].extensionName, "VK_KHR_portability_enumeration"))
			{	//newer vulkan loaders hide 'portability' drivers (MoltenVK on macOS) unless we ask for them.
				extensions[extensions_count++] = "VK_KHR_portability_enumeration";
				portabilityenum = true;
			}
			else if (sysextnames && !strcmp(ext[i].extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
				extensions[extensions_count++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;	//drivers (on windows, at least) don't mention hdr formats without it.
			else if (sysextnames && !strcmp(ext[i].extensionName, VK_KHR_SURFACE_EXTENSION_NAME))
			{
				extensions[extensions_count++] = VK_KHR_SURFACE_EXTENSION_NAME;
				surfext = true;
			}
			else if (sysextnames)
			{
				for (j = 0; j < numsysext; j++)
				{
					if (!sysextnames[j])
					{
						if (numsysext == UINT_MAX)
							break;
						continue;
					}
					if (!strcmp(ext[i].extensionName, sysextnames[j]))
					{
						extensions[extensions_count++] = sysextnames[j];
						vk.khr_swapchain = true;
					}
				}
			}
		}
		free(ext);

		if (!vk_debug.ival)
			;
#ifdef VK_EXT_debug_utils
		else if (havedebugutils)
			extensions[extensions_count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
#endif
#ifdef VK_EXT_debug_report
		else if (havedebugreport)
			extensions[extensions_count++] = VK_EXT_DEBUG_REPORT_EXTENSION_NAME;
#endif

		if (sysextnames && (!vk.khr_swapchain || !surfext))
		{
			Con_TPrintf(CON_ERROR"Vulkan instance lacks driver support for %s\n", sysextnames[0]);
			return false;
		}
	}

#define ENGINEVERSION 1
	memset(&app, 0, sizeof(app));
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.pNext = NULL;
	app.pApplicationName = FULLENGINENAME;
	app.applicationVersion = revision_number(false);
	app.pEngineName = "FTE Quake";
	app.engineVersion = VK_MAKE_VERSION(FTE_VER_MAJOR, FTE_VER_MINOR, 0);
	app.apiVersion = VK_API_VERSION_1_0;
	if (vkEnumerateInstanceVersion)
	{
		vkEnumerateInstanceVersion(&app.apiVersion);
#ifdef VK_API_VERSION_1_2
		if (app.apiVersion > VK_API_VERSION_1_2)
			app.apiVersion = VK_API_VERSION_1_2;
#else
		if (app.apiVersion > VK_API_VERSION_1_0)
			app.apiVersion = VK_API_VERSION_1_0;
#endif
	}

	memset(&inst_info, 0, sizeof(inst_info));
	inst_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	inst_info.pApplicationInfo = &app;
	inst_info.enabledLayerCount = vklayercount;
	inst_info.ppEnabledLayerNames = vklayerlist;
	inst_info.enabledExtensionCount = extensions_count;
	inst_info.ppEnabledExtensionNames = extensions;
	if (portabilityenum)
		inst_info.flags |= 0x00000001;	//VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR

	vrsetup.vrplatform = VR_VULKAN;
	vrsetup.userctx = &inst_info;
	vrsetup.createinstance = VK_CreateInstance;
	if (info->vr)
	{
		okay = info->vr->Prepare(&vrsetup);
		if (!okay)
		{
			info->vr->Shutdown();
			info->vr = NULL;
		}
	}
	else
		okay = false;
	if (!okay)
		okay = vrsetup.createinstance(&vrsetup, NULL, NULL);
	if (!okay)
	{
		Con_TPrintf(CON_ERROR"Unable to create vulkan instance\n");
		if (info->vr)
			info->vr->Shutdown();
		return false;
	}
	vid.vr = info->vr;

#ifdef MULTITHREAD
	vk.allowsubmissionthread = !vid.vr;
#endif

	//third set of functions...
#ifdef VK_NO_PROTOTYPES
	//vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)vkGetInstanceProcAddr(vk.instance, "vkGetInstanceProcAddr");
#define VKFunc(n) vk##n = (PFN_vk##n)vkGetInstanceProcAddr(vk.instance, "vk"#n);
	VKInst2Funcs
#undef VKFunc
#endif

	//set up debug callbacks
	if (vk_debug.ival)
	{
#ifdef VK_EXT_debug_utils
		vkCreateDebugUtilsMessengerEXT = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(vk.instance, "vkCreateDebugUtilsMessengerEXT");
		vkDestroyDebugUtilsMessengerEXT = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(vk.instance, "vkDestroyDebugUtilsMessengerEXT");
		if (vkCreateDebugUtilsMessengerEXT)
		{
			VkDebugUtilsMessengerCreateInfoEXT dbgCreateInfo;
			memset(&dbgCreateInfo, 0, sizeof(dbgCreateInfo));
			dbgCreateInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
			dbgCreateInfo.pfnUserCallback = mydebugutilsmessagecallback;
			dbgCreateInfo.pUserData = NULL;
			dbgCreateInfo.messageSeverity =	VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT	|
											VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT	|
											VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT	|
											VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT;
			dbgCreateInfo.messageType =	    VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
											VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
											VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
			vkCreateDebugUtilsMessengerEXT(vk.instance, &dbgCreateInfo, vkallocationcb, &vk_debugucallback);
		}
#endif
#ifdef VK_EXT_debug_report
		vkCreateDebugReportCallbackEXT = (PFN_vkCreateDebugReportCallbackEXT)vkGetInstanceProcAddr(vk.instance, "vkCreateDebugReportCallbackEXT");
		vkDestroyDebugReportCallbackEXT = (PFN_vkDestroyDebugReportCallbackEXT)vkGetInstanceProcAddr(vk.instance, "vkDestroyDebugReportCallbackEXT");
		if (vkCreateDebugReportCallbackEXT && vkDestroyDebugReportCallbackEXT)
		{
			VkDebugReportCallbackCreateInfoEXT dbgCreateInfo;
			memset(&dbgCreateInfo, 0, sizeof(dbgCreateInfo));
			dbgCreateInfo.sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CREATE_INFO_EXT;
			dbgCreateInfo.pfnCallback = mydebugreportcallback;
			dbgCreateInfo.pUserData = NULL;
			dbgCreateInfo.flags =	VK_DEBUG_REPORT_ERROR_BIT_EXT |
									VK_DEBUG_REPORT_WARNING_BIT_EXT	|
/*									VK_DEBUG_REPORT_INFORMATION_BIT_EXT	| */
									VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT |
									VK_DEBUG_REPORT_DEBUG_BIT_EXT;
			vkCreateDebugReportCallbackEXT(vk.instance, &dbgCreateInfo, vkallocationcb, &vk_debugcallback);
		}
#endif
	}

	//create the platform-specific surface
	createSurface();

	//figure out which gpu we're going to use
	{
		uint32_t gpucount = 0, i;
		uint32_t bestpri = ~0u, pri;
		VkPhysicalDevice *devs;
		char *s = info->subrenderer;
		int wantdev = -1;
		if (*s)
		{
			if (!Q_strncasecmp(s, "GPU", 3))
				s += 3;
			wantdev = strtoul(s, &s, 0);
			if (*s)	//its a named device.
				wantdev = -1;
		}

		vkEnumeratePhysicalDevices(vk.instance, &gpucount, NULL);
		if (!gpucount)
		{
			Con_Printf(CON_ERROR"vulkan: no devices known!\n");
			return false;
		}
		devs = malloc(sizeof(VkPhysicalDevice)*gpucount);
		vkEnumeratePhysicalDevices(vk.instance, &gpucount, devs);
		for (i = 0; i < gpucount; i++)
		{
			VkPhysicalDeviceProperties props;
			uint32_t j, queue_count = 0;
			vkGetPhysicalDeviceProperties(devs[i], &props);
			vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &queue_count, NULL);

			if (vk.khr_swapchain)
			{
				for (j = 0; j < queue_count; j++)
				{
					VkBool32 supportsPresent = false;
					VkAssert(vkGetPhysicalDeviceSurfaceSupportKHR(devs[i], j, vk.surface, &supportsPresent));
					if (supportsPresent)
						break;	//okay, this one should be usable
				}
				if (j == queue_count)
				{
					if ((wantdev >= 0 && i==wantdev) || (wantdev==-1 && *info->subrenderer && !Q_strcasecmp(props.deviceName, info->subrenderer)))
					{
						Con_Printf(CON_WARNING"vulkan: attempting to use device \"%s\" despite no device queues being able to present to window surface\n", props.deviceName);
						ignorequeuebugs = true;
					}
					else
					{
						//no queues can present to that surface, so I guess we can't use that device
						Con_DLPrintf((wantdev != i)?1:0, "vulkan: ignoring device \"%s\" as it can't present to window\n", props.deviceName);
						continue;
					}
				}
			}
			Con_DPrintf("Found Vulkan Device \"%s\"\n", props.deviceName);

			if (!vk.gpu)
			{
				gpuidx = i;
				vk.gpu = devs[i];
			}
			switch(props.deviceType)
			{
			default:
			case VK_PHYSICAL_DEVICE_TYPE_OTHER:
				pri = 5;
				break;
			case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
				pri = 2;
				break;
			case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
				pri = 1;
				break;
			case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
				pri = 3;
				break;
			case VK_PHYSICAL_DEVICE_TYPE_CPU:
				pri = 4;
				break;
			}
			if (vrsetup.vk.physicaldevice != VK_NULL_HANDLE)
			{	//if we're using vr, use the gpu our vr context requires.
				if (devs[i] == vrsetup.vk.physicaldevice)
					pri = 0;
			}
			else if (wantdev >= 0)
			{
				if (wantdev == i)
					pri = 0;
			}
			else
			{
				if (!Q_strcasecmp(props.deviceName, info->subrenderer))
					pri = 0;
			}

			if (pri < bestpri)
			{
				gpuidx = i;
				vk.gpu = devs[gpuidx];
				bestpri = pri;
			}
		}
		free(devs);

		if (!vk.gpu)
		{
			Con_Printf(CON_ERROR"vulkan: unable to pick a usable device\n");
			return false;
		}
	}

	{
		char *vendor, *type;
#ifdef VK_API_VERSION_1_2
		VkPhysicalDeviceVulkan12Properties props12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
		VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &props12};
#else
		struct {VkPhysicalDeviceProperties properties;} props;
#endif
		vkGetPhysicalDeviceProperties(vk.gpu, &props.properties);	//legacy

		vk.apiversion = props.properties.apiVersion;
		if (vk.apiversion > app.apiVersion)
			vk.apiversion = app.apiVersion;	//cap it to the instance version...

#ifdef VK_API_VERSION_1_2
		if (vk.apiversion >= VK_API_VERSION_1_2)
		{
			PFN_vkGetPhysicalDeviceProperties2 vkGetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(vk.instance, "vkGetPhysicalDeviceProperties2");
			if (vkGetPhysicalDeviceProperties2)
				vkGetPhysicalDeviceProperties2(vk.gpu, &props);
		}
	
		if (*props12.driverName)
			vendor = props12.driverName;
		else
#endif
		switch(props.properties.vendorID)
		{
		//explicit registered vendors
		case 0x10001: vendor = "Vivante";		break;
		case 0x10002: vendor = "VeriSilicon";	break;
		case 0x10003: vendor = "Kazan";		break;
		case 0x10004: vendor = "Codeplay";		break;
		case /*VK_VENDOR_ID_MESA*/0x10005: vendor = "MESA";	break;

		//pci vendor ids
		//there's a lot of pci vendors, some even still exist, but not all of them actually have 3d hardware.
		//many of these probably won't even be used... Oh well.
		//anyway, here's some of the ones that are listed
		case 0x1002: vendor = "AMD";		break;
		case 0x10DE: vendor = "NVIDIA";		break;
		case 0x8086: vendor = "Intel";		break; //cute
		case 0x13B5: vendor = "ARM";		break;
		case 0x5143: vendor = "Qualcomm";	break;
		case 0x1AEE: vendor = "Imagination";break;
		case 0x1957: vendor = "Freescale";	break;

		//I really have no idea who makes mobile gpus nowadays, but lets make some guesses.
		case 0x1AE0: vendor = "Google";		break;
		case 0x5333: vendor = "S3";			break;
		case 0xA200: vendor = "NEC";		break;
		case 0x0A5C: vendor = "Broadcom";	break;
		case 0x1131: vendor = "NXP";		break;
		case 0x1099: vendor = "Samsung";	break;
		case 0x10C3: vendor = "Samsung";	break;
		case 0x11E2: vendor = "Samsung";	break;
		case 0x1249: vendor = "Samsung";	break;
		
		default:	vendor = va("VEND_%x", props.properties.vendorID); break;
		}

		switch(props.properties.deviceType)
		{
		default:
		case VK_PHYSICAL_DEVICE_TYPE_OTHER:				type = "(other)"; break;
		case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:	type = "integrated"; break;
		case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:		type = "discrete"; break;
		case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:		type = "virtual"; break;
		case VK_PHYSICAL_DEVICE_TYPE_CPU:				type = "software"; break;
		}

#ifdef VK_API_VERSION_1_2
		if (*props12.driverInfo)
		{
			Con_TPrintf("Vulkan Driver Name: %s\n"
						"Vulkan Device (GPU%i): %s\n"
						"Vulkan Driver Info: %s\n",
						vendor,
						gpuidx, props.properties.deviceName,
						props12.driverInfo );
		}
		else
#endif
		{
			Con_TPrintf("Vulkan %u.%u.%u: GPU%i %s %s %s (%u.%u.%u)\n", VK_VERSION_MAJOR(props.properties.apiVersion), VK_VERSION_MINOR(props.properties.apiVersion), VK_VERSION_PATCH(props.properties.apiVersion),
				gpuidx, type, vendor, props.properties.deviceName,
				VK_VERSION_MAJOR(props.properties.driverVersion), VK_VERSION_MINOR(props.properties.driverVersion), VK_VERSION_PATCH(props.properties.driverVersion)
				);
		}
	}

	vk.profbits = 0;	//set below, once we know the queue
	//figure out which of the device's queue's we're going to use
	{
		uint32_t queue_count, i;
		vkGetPhysicalDeviceQueueFamilyProperties(vk.gpu, &queue_count, NULL);
		queueprops = malloc(sizeof(VkQueueFamilyProperties)*queue_count);	//Oh how I wish I was able to use C99.
		vkGetPhysicalDeviceQueueFamilyProperties(vk.gpu, &queue_count, queueprops);

		vk.queuefam[0] = ~0u;
		vk.queuefam[1] = ~0u;
		vk.queuenum[0] = 0;
		vk.queuenum[1] = 0;

		/*
		//try to find a 'dedicated' present queue
		for (i = 0; i < queue_count; i++)
		{
			VkBool32 supportsPresent = FALSE;
			VkAssert(vkGetPhysicalDeviceSurfaceSupportKHR(vk.gpu, i, vk.surface, &supportsPresent));

			if (supportsPresent && !(queueprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
			{
				vk.queuefam[1] = i;
				break;
			}
		}

		if (vk.queuefam[1] != ~0u)
		{	//try to find a good graphics queue
			for (i = 0; i < queue_count; i++)
			{
				if (queueprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
				{
					vk.queuefam[0] = i;
					break;
				}
			}
		}
		else*/
		{
			for (i = 0; i < queue_count; i++)
			{
				VkBool32 supportsPresent = false;
				if (!vk.khr_swapchain)
					supportsPresent = true;	//won't be used anyway.
				else
					VkAssert(vkGetPhysicalDeviceSurfaceSupportKHR(vk.gpu, i, vk.surface, &supportsPresent));

				if ((queueprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && supportsPresent)
				{
					vk.queuefam[0] = i;
					vk.queuefam[1] = i;
					break;
				}
				else if (vk.queuefam[0] == ~0u && (queueprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
					vk.queuefam[0] = i;
				else if (vk.queuefam[1] == ~0u && supportsPresent)
					vk.queuefam[1] = i;
			}
		}


		if (vk.queuefam[0] == ~0u || vk.queuefam[1] == ~0u)
		{
			if (ignorequeuebugs && queue_count>0)
			{
				vk.queuefam[0] = vk.queuefam[1] = 0;
			}
			else
			{
				free(queueprops);
				Con_Printf(CON_ERROR"vulkan: unable to find suitable queues\n");
				return false;
			}
		}
	}

	{
		uint32_t extcount = 0, i;
		VkExtensionProperties *ext;
		vkEnumerateDeviceExtensionProperties(vk.gpu, NULL, &extcount, NULL);
		ext = malloc(sizeof(*ext)*extcount);
		vkEnumerateDeviceExtensionProperties(vk.gpu, NULL, &extcount, ext);
		for (i = 0; i < extcount; i++)
			Con_DLPrintf(2, " vkd: %s\n", ext[i].extensionName);
		while (extcount --> 0)
		{
			for (e = 0; e < countof(knowndevexts); e++)
			{
				if (!strcmp(ext[extcount].extensionName, knowndevexts[e].name))
				{
					if (knowndevexts[e].var)
						*knowndevexts[e].flag = !!knowndevexts[e].var->ival || (!*knowndevexts[e].var->string && knowndevexts[e].def);
					else if (knowndevexts[e].flag != &vk.khr_swapchain)	//swapchain is decided separately (it depends on the surface).
						*knowndevexts[e].flag = knowndevexts[e].def;	//no cvar: just use the default (eg: portability_subset, which must be enabled when offered).
					knowndevexts[e].supported = true;
				}
			}
		}
		free(ext);
	}

#ifdef VK_KHR_ray_query
	if ((vk.khr_ray_query && !vk.khr_acceleration_structure) || vk.apiversion < VK_API_VERSION_1_2)
		vk.khr_ray_query = false;	//doesn't make sense.
#endif
#ifdef VK_KHR_acceleration_structure
	if ((vk.khr_acceleration_structure && !vk.khr_ray_query) || vk.apiversion < VK_API_VERSION_1_2)
		vk.khr_acceleration_structure = false;	//not useful.
#endif
#ifdef VK_KHR_fragment_shading_rate
	if (vk.apiversion < VK_API_VERSION_1_2)	//too lazy to check its requesite extensions. vk12 is enough.
		vk.khr_fragment_shading_rate = false;
#endif
#ifdef VK_KHR_present_wait
	if (vk.khr_present_id && vk.khr_present_wait && vk.apiversion >= VK_API_VERSION_1_2 && !vk.khr_portability_subset)	//moltenvk doesn't need it: its queue's as short as we ask for.
	{	//the driver having them doesn't mean that the gpu can.
		PFN_vkGetPhysicalDeviceFeatures2 func = (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(vk.instance, "vkGetPhysicalDeviceFeatures2");
		VkPhysicalDevicePresentIdFeaturesKHR hasid = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
		VkPhysicalDevicePresentWaitFeaturesKHR haswait = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR, &hasid};
		VkPhysicalDeviceFeatures2 has = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &haswait};
		if (func)
			func(vk.gpu, &has);
		vk.khr_present_id = vk.khr_present_wait = hasid.presentId && haswait.presentWait;
	}
	else
#endif
		vk.khr_present_id = vk.khr_present_wait = false;
#ifdef VK_KHR_present_wait
	if (vk.khr_present_id2 && vk.khr_present_wait2 && !vk.khr_present_wait && vk_surfacecaps2 && vk.apiversion >= VK_API_VERSION_1_2 && !vk.khr_portability_subset)
	{
		PFN_vkGetPhysicalDeviceFeatures2 func = (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(vk.instance, "vkGetPhysicalDeviceFeatures2");
		vkpresent2_bool_t hasid = {VKPRESENT2_FEATURES_ID};
		vkpresent2_bool_t haswait = {VKPRESENT2_FEATURES_WAIT, &hasid};
		VkPhysicalDeviceFeatures2 has = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &haswait};
		if (func)
			func(vk.gpu, &has);
		vk.khr_present_id2 = vk.khr_present_wait2 = hasid.supported && haswait.supported;
	}
	else
#endif
		vk.khr_present_id2 = vk.khr_present_wait2 = false;

	{
		const char *devextensions[1+countof(knowndevexts)];
		size_t numdevextensions = 0;
		float queue_priorities[3] = {0.8, 1.0, 1.0};
		VkDeviceQueueCreateInfo queueinf[3] = {{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO},{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO},{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}};
		VkDeviceCreateInfo devinf = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
		VkPhysicalDeviceFeatures features;
		VkPhysicalDeviceFeatures avail;
		void *next = NULL;
#ifdef VK_KHR_present_wait
		VkPhysicalDevicePresentIdFeaturesKHR presentidfeat = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
		VkPhysicalDevicePresentWaitFeaturesKHR presentwaitfeat = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
		vkpresent2_bool_t presentid2feat = {VKPRESENT2_FEATURES_ID, NULL, VK_TRUE};
		vkpresent2_bool_t presentwait2feat = {VKPRESENT2_FEATURES_WAIT, NULL, VK_TRUE};
#endif
#ifdef VK_KHR_fragment_shading_rate
		VkPhysicalDeviceFragmentShadingRateFeaturesKHR shadingrate = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR};
#endif
#ifdef VK_KHR_ray_query
		VkPhysicalDeviceRayQueryFeaturesKHR rayquery = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
#endif
#ifdef VK_KHR_acceleration_structure
		VkPhysicalDeviceAccelerationStructureFeaturesKHR accelstruct = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
#endif
#ifdef VK_API_VERSION_1_2
		VkPhysicalDeviceVulkan12Features vk12features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
#endif
		memset(&features, 0, sizeof(features));

		vkGetPhysicalDeviceFeatures(vk.gpu, &avail);

		//try to enable whatever we can use, if we can.
		features.robustBufferAccess			= avail.robustBufferAccess;
		features.textureCompressionBC		= avail.textureCompressionBC;
		features.textureCompressionETC2		= avail.textureCompressionETC2;
		features.textureCompressionASTC_LDR	= avail.textureCompressionASTC_LDR;
		features.samplerAnisotropy			= avail.samplerAnisotropy;
		features.geometryShader				= avail.geometryShader;
		features.tessellationShader			= avail.tessellationShader;
		features.independentBlend			= avail.independentBlend;	//lets mrt pipelines mask off targets a shader doesn't write.
		vk.independentblend					= avail.independentBlend;

		//Add in the extensions we support
		for (e = 0; e < countof(knowndevexts); e++)
		{	//prints are to let the user know what's going on. only warn if its explicitly enabled
			if (knowndevexts[e].superseeded && *knowndevexts[e].superseeded)
			{
				Con_DPrintf("Superseeded %s.\n", knowndevexts[e].name);
				*knowndevexts[e].flag = false;
			}
			else if (*knowndevexts[e].flag)
			{
				Con_DPrintf("Using %s.\n", knowndevexts[e].name);
				devextensions[numdevextensions++] = knowndevexts[e].name;
			}
			else if (knowndevexts[e].var && knowndevexts[e].var->ival)
				Con_Printf(CON_WARNING"unable to enable %s extension.%s\n", knowndevexts[e].name, knowndevexts[e].warningtext?knowndevexts[e].warningtext:"");
			else if (knowndevexts[e].supported)
				Con_DPrintf("Ignoring %s.\n", knowndevexts[e].name);
			else
				Con_DPrintf("Unavailable %s.\n", knowndevexts[e].name);
		}

		queueinf[0].pNext = NULL;
		queueinf[0].queueFamilyIndex = vk.queuefam[0];
		queueinf[0].queueCount = 1;
		queueinf[0].pQueuePriorities = &queue_priorities[0];
		queueinf[1].pNext = NULL;
		queueinf[1].queueFamilyIndex = vk.queuefam[1];
		queueinf[1].queueCount = 1;
		queueinf[1].pQueuePriorities = &queue_priorities[1];

		if (vk.queuefam[0] == vk.queuefam[1])
		{
			devinf.queueCreateInfoCount = 1;

			if (queueprops[queueinf[0].queueFamilyIndex].queueCount >= 2 && vk_dualqueue.ival)
			{
				queueinf[0].queueCount = 2;
				vk.queuenum[1] = 1; 
				Con_DPrintf("Using duel queue\n");
			}
			else
			{
				queueinf[0].queueCount = 1;
				if (vk.khr_swapchain)
					vk.dopresent = VK_DoPresent;	//can't split submit+present onto different queues, so do these on a single thread.
				Con_DPrintf("Using single queue\n");
			}
		}
		else
		{
			devinf.queueCreateInfoCount = 2;
			Con_DPrintf("Using separate queue families\n");
		}

#ifdef VK_PRESENTER
		//vk_presentskip's presenter thread needs a queue of its own that can present, so that waiting for the screen
		//never holds up the queue the game renders with. either a spare queue in the game's family, or (MoltenVK only
		//ever has one queue per family, but up to four families) the first queue of another family.
		vk.skip.queuefam = vk.skip.queuenum = ~0u;
		vk.skip.shared = false;
		//(always ask, so that vid_vsync 3 works without needing a vid_restart. an unused queue costs nothing.)
		if (vk.khr_swapchain && vk.apiversion >= VK_API_VERSION_1_2)
		{
			uint32_t qc, f;
			vkGetPhysicalDeviceQueueFamilyProperties(vk.gpu, &qc, NULL);
			if (vk.queuefam[0] == vk.queuefam[1] && queueprops[vk.queuefam[0]].queueCount > queueinf[0].queueCount)
			{
				vk.skip.queuefam = vk.queuefam[0];
				vk.skip.queuenum = queueinf[0].queueCount++;
			}
			else for (f = 0; f < qc; f++)
			{
				VkBool32 canpresent = false;
				if (f == vk.queuefam[0] || f == vk.queuefam[1])
					continue;	//already in use (and full)
				if (!(queueprops[f].queueFlags & (VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT|VK_QUEUE_TRANSFER_BIT)) || !queueprops[f].queueCount)
					continue;	//can't copy images.
				if (vkGetPhysicalDeviceSurfaceSupportKHR(vk.gpu, f, vk.surface, &canpresent) != VK_SUCCESS || !canpresent)
					continue;
				vk.skip.queuefam = f;
				vk.skip.queuenum = 0;
				queueinf[devinf.queueCreateInfoCount].pNext = NULL;
				queueinf[devinf.queueCreateInfoCount].flags = 0;
				queueinf[devinf.queueCreateInfoCount].queueFamilyIndex = f;
				queueinf[devinf.queueCreateInfoCount].queueCount = 1;
				queueinf[devinf.queueCreateInfoCount].pQueuePriorities = &queue_priorities[2];
				devinf.queueCreateInfoCount++;
				break;
			}

			if (vk.skip.queuenum == ~0u && (vk.khr_present_wait || vk.khr_present_wait2) && vk.queuefam[0] == vk.queuefam[1])
			{	//no spare, but we can share the game's as we'll never have to wait with it.
				vk.skip.queuefam = vk.queuefam[0];
				vk.skip.queuenum = vk.queuenum[0];
				vk.skip.shared = true;
			}

			if (vk.skip.queuenum != ~0u)
			{
				vk12features.timelineSemaphore = VK_TRUE;	//(core in 1.2)
				Con_DPrintf("vk_presentskip: can present from queue family %u, queue %u (rendering on family %u)\n", vk.skip.queuefam, vk.skip.queuenum, vk.queuefam[0]);
			}
			else if (vk_presentskip.ival)
			{
				Con_Printf(CON_WARNING"vk_presentskip: no spare queue available, disabled.\n");
				for (f = 0; f < qc; f++)
					Con_Printf("  queue family %u: %u queues, flags %#x\n", f, queueprops[f].queueCount, queueprops[f].queueFlags);
			}
		}
		else if (vk_presentskip.ival)
			Con_Printf(CON_WARNING"vk_presentskip: needs Vulkan 1.2 (device offers %u.%u), disabled.\n", VK_VERSION_MAJOR(vk.apiversion), VK_VERSION_MINOR(vk.apiversion));
#endif

		vk.profbits = queueprops[vk.queuefam[0]].timestampValidBits;
		free(queueprops);

		devinf.pQueueCreateInfos = queueinf;
		devinf.enabledLayerCount = inst_info.enabledLayerCount;//vklayercount;
		devinf.ppEnabledLayerNames = vklayerlist;
		devinf.enabledExtensionCount = numdevextensions;
		devinf.ppEnabledExtensionNames = devextensions;
		devinf.pEnabledFeatures = &features;

#ifdef VK_KHR_fragment_shading_rate
		if (vk.khr_fragment_shading_rate)
		{
			shadingrate.pNext = next;
			next = &shadingrate;	//now linked
			shadingrate.pipelineFragmentShadingRate = true;
			shadingrate.primitiveFragmentShadingRate = false;
			shadingrate.attachmentFragmentShadingRate = false;
		}
#endif
#ifdef VK_KHR_ray_query
		if (vk.khr_ray_query)
		{
			rayquery.pNext = next;
			next = &rayquery;	//now linked
			rayquery.rayQuery = true;
		}
#endif
#ifdef VK_KHR_acceleration_structure
		if (vk.khr_acceleration_structure)
		{
			accelstruct.pNext = next;
			next = &accelstruct;	//now linked
			accelstruct.accelerationStructure = true;
			accelstruct.accelerationStructureCaptureReplay = false;
			accelstruct.accelerationStructureIndirectBuild = false;
			accelstruct.accelerationStructureHostCommands = false;
			accelstruct.descriptorBindingAccelerationStructureUpdateAfterBind = false;

			vk12features.bufferDeviceAddress = true;	//we also need this feature.
		}
#endif
#ifdef VK_KHR_present_wait
		if (vk.khr_present_id2 && vk.khr_present_wait2)
		{
			presentid2feat.pNext = next;
			next = &presentid2feat;
			presentwait2feat.pNext = next;
			next = &presentwait2feat;
		}
		if (vk.khr_present_id && vk.khr_present_wait)
		{
			presentidfeat.pNext = next;
			presentidfeat.presentId = VK_TRUE;
			next = &presentidfeat;
			presentwaitfeat.pNext = next;
			presentwaitfeat.presentWait = VK_TRUE;
			next = &presentwaitfeat;
		}
#endif
#ifdef VK_API_VERSION_1_2
		if (vk.apiversion >= VK_API_VERSION_1_2)
		{
			vk12features.pNext = next;
			next = &vk12features;
		}
#endif
		devinf.pNext = next;

#if 0
		if (vkEnumeratePhysicalDeviceGroupsKHR && vk_afr.ival)
		{	
			//'Every physical device must be in exactly one device group'. So we can just use the first group that lists it and automatically get AFR.
			uint32_t gpugroups = 0;
			VkDeviceGroupDeviceCreateInfoKHX dgdci = {VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO_KHR};

			VkPhysicalDeviceGroupPropertiesKHR *groups;
			vkEnumeratePhysicalDeviceGroupsKHR(vk.instance, &gpugroups, NULL);
			groups = malloc(sizeof(*groups)*gpugroups);
			vkEnumeratePhysicalDeviceGroupsKHR(vk.instance, &gpugroups, groups);
			for (i = 0; i < gpugroups; i++)
			{
				for (j = 0; j < groups[i].physicalDeviceCount; j++)
					if (groups[i].physicalDevices[j] == vk.gpu)
					{
						dgdci.physicalDeviceCount = groups[i].physicalDeviceCount;
						dgdci.pPhysicalDevices = groups[i].physicalDevices;
						break;
					}
			}
			
			if (dgdci.physicalDeviceCount > 1)
			{
				vk.subdevices = dgdci.physicalDeviceCount;
				dgdci.pNext = devinf.pNext;
				devinf.pNext = &dgdci;
			}
		
			err = vkCreateDevice(vk.gpu, &devinf, NULL, &vk.device);

			free(groups);
		}
		else
#endif
			err = vkCreateDevice(vk.gpu, &devinf, NULL, &vk.device);

		switch(err)
		{
		case VK_ERROR_INCOMPATIBLE_DRIVER:
			Con_TPrintf(CON_ERROR"VK_ERROR_INCOMPATIBLE_DRIVER: please install an appropriate vulkan driver\n");
			return false;
		case VK_ERROR_EXTENSION_NOT_PRESENT:
		case VK_ERROR_FEATURE_NOT_PRESENT:
		case VK_ERROR_INITIALIZATION_FAILED:
		case VK_ERROR_DEVICE_LOST:
        case VK_ERROR_OUT_OF_HOST_MEMORY:
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
			Con_Printf(CON_ERROR"%s: something on a system level is probably misconfigured\n", VK_VKErrorToString(err));
			return false;
		default:
			Con_Printf(CON_ERROR"Unknown vulkan device creation error: %x\n", err);
			return false;
		case VK_SUCCESS:
			break;
		}
	}

#ifdef VK_NO_PROTOTYPES
	vkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)vkGetInstanceProcAddr(vk.instance, "vkGetDeviceProcAddr");
#define VKFunc(n) vk##n = (PFN_vk##n)vkGetDeviceProcAddr(vk.device, "vk"#n);
	VKDevFuncs
#ifdef VK_KHR_acceleration_structure
	if (vk.khr_acceleration_structure) { VKAccelStructFuncs }
#endif
#undef VKFunc
#endif
#ifdef VK_KHR_present_wait
	qvkWaitForPresentKHR = vk.khr_present_wait?(PFN_vkWaitForPresentKHR)vkGetDeviceProcAddr(vk.device, "vkWaitForPresentKHR"):NULL;
	if (!qvkWaitForPresentKHR)
		vk.khr_present_id = vk.khr_present_wait = false;
	qvkWaitForPresent2KHR = vk.khr_present_wait2?(vkpresent2_wait_t)vkGetDeviceProcAddr(vk.device, "vkWaitForPresent2KHR"):NULL;
	if (!qvkWaitForPresent2KHR)
		vk.khr_present_id2 = vk.khr_present_wait2 = false;
#endif

	vkGetDeviceQueue(vk.device, vk.queuefam[0], vk.queuenum[0], &vk.queue_render);
	vkGetDeviceQueue(vk.device, vk.queuefam[1], vk.queuenum[1], &vk.queue_present);
#ifdef VK_PRESENTER
	qvkWaitSemaphores = (vk.skip.queuenum != ~0u)?(PFN_vkWaitSemaphores)vkGetDeviceProcAddr(vk.device, "vkWaitSemaphores"):NULL;
	if (!qvkWaitSemaphores)
		vk.skip.queuenum = ~0u;
	if (vk.skip.queuenum != ~0u)
		vkGetDeviceQueue(vk.device, vk.skip.queuefam, vk.skip.queuenum, &vk.skip.queue);
#endif

	vrsetup.vk.instance = vk.instance;
	vrsetup.vk.device = vk.device;
	vrsetup.vk.physicaldevice = vk.gpu;
	vrsetup.vk.queuefamily = vk.queuefam[1];
	vrsetup.vk.queueindex = vk.queuenum[1];
	if (vid.vr)
	{
		if (!vid.vr->Init(&vrsetup, info))
		{
			vid.vr->Shutdown();
			vid.vr = NULL;
		}
	}

	vkGetPhysicalDeviceMemoryProperties(vk.gpu, &vk.memory_properties);

	{
		VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
		cpci.queueFamilyIndex = vk.queuefam[0];
		cpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT|VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		VkAssert(vkCreateCommandPool(vk.device, &cpci, vkallocationcb, &vk.cmdpool));
	}

	
	sh_config.progpath = "vulkan/%s.fvb";
	sh_config.blobpath = NULL;	//just use general pipeline cache instead.
	sh_config.shadernamefmt = NULL;//"_vulkan";

	sh_config.progs_supported = true;
	sh_config.progs_required = true;
	sh_config.minver = -1;
	sh_config.maxver = -1;

	sh_config.texture_allow_block_padding = true;
	sh_config.texture_non_power_of_two = true;	//is this always true?
	sh_config.texture_non_power_of_two_pic = true;	//probably true...
	sh_config.npot_rounddown = false;
	sh_config.tex_env_combine = false;		//fixme: figure out what this means...
	sh_config.nv_tex_env_combine4 = false;	//fixme: figure out what this means...
	sh_config.env_add = false;				//fixme: figure out what this means...

	sh_config.can_mipcap = true;
	sh_config.havecubemaps = true;

	VK_CheckTextureFormats();


	sh_config.pDeleteProg = NULL;
	sh_config.pPrecompile = NULL;
	sh_config.pLoadBlob = NULL;
	sh_config.pCreateProgram = NULL;
	sh_config.pValidateProgram = NULL;
	sh_config.pProgAutoFields = NULL;

	if (info->depthbits == 16 && sh_config.texfmt[PTI_DEPTH16])
		vk.depthformat = VK_FORMAT_D16_UNORM;
	else if (info->depthbits == 32 && sh_config.texfmt[PTI_DEPTH32])
		vk.depthformat = VK_FORMAT_D32_SFLOAT;
//	else if (info->depthbits == 32 && sh_config.texfmt[PTI_DEPTH32_8])
//		vk.depthformat = VK_FORMAT_D32_SFLOAT_S8_UINT;
	else if (info->depthbits == 24 && sh_config.texfmt[PTI_DEPTH24_8])
		vk.depthformat = VK_FORMAT_D24_UNORM_S8_UINT;
	else if (info->depthbits == 24 && sh_config.texfmt[PTI_DEPTH24])
		vk.depthformat = VK_FORMAT_X8_D24_UNORM_PACK32;

	else if (sh_config.texfmt[PTI_DEPTH24])
		vk.depthformat = VK_FORMAT_X8_D24_UNORM_PACK32;
	else if (sh_config.texfmt[PTI_DEPTH24_8])
		vk.depthformat = VK_FORMAT_D24_UNORM_S8_UINT;
	else if (sh_config.texfmt[PTI_DEPTH32])	//nvidia: "Don’t use 32-bit floating point depth formats, due to the performance cost, unless improved precision is actually required"
		vk.depthformat = VK_FORMAT_D32_SFLOAT;
	else	//16bit depth is guarenteed in vulkan
		vk.depthformat = VK_FORMAT_D16_UNORM;

#ifdef MULTITHREAD
	vk.submitcondition = Sys_CreateConditional();
#endif

	{
		VkPipelineCacheCreateInfo pci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
		qofs_t size = 0;
		pci.pInitialData = FS_MallocFile("vulkan.pcache", FS_ROOT, &size);
		pci.initialDataSize = size;
		VkAssert(vkCreatePipelineCache(vk.device, &pci, vkallocationcb, &vk.pipelinecache));
		FS_FreeFile((void*)pci.pInitialData);
	}

	if (VK_CreateSwapChain())
	{
		vk.neednewswapchain = false;

#ifdef MULTITHREAD
		if (vk.allowsubmissionthread && (vk_submissionthread.ival || !*vk_submissionthread.string))
		{
			vk.submitthread = Sys_CreateThread("vksubmission", VK_Submit_Thread, NULL, THREADP_HIGHEST, 0);
		}
#endif
	}
	if ((info->srgb > 0 || vk.hdr.mode) && (vid.flags & VID_SRGB_FB))
		vid.flags |= VID_SRGBAWARE;
	else	//this used to stay set after vid_srgb 0 + vid_restart, keeping linear lighting and hdr (e5bgr9) lightmaps.
		vid.flags &= ~VID_SRGBAWARE;

	Q_snprintfz(info->subrenderer, sizeof(info->subrenderer), "GPU%i", gpuidx);

	if (!vk.khr_fragment_shading_rate)
		Cvar_LockUnsupportedRendererCvar(&r_halfrate, "0");
	if (!vk.khr_ray_query)
		Cvar_LockUnsupportedRendererCvar(&r_shadow_raytrace, "0");
	return true;
}
void VK_Shutdown(void)
{
	uint32_t i;

	VK_DestroySwapChain();

	for (i = 0; i < countof(postproc); i++)
		VKBE_RT_Gen(&postproc[i], NULL, 0, 0, false, RT_IMAGEFLAGS);
	vk_queryhdrscreen = NULL;
	vid.hdr = VIDHDR_UNSUPPORTED;
	VKBE_RT_Gen_Cube(&vk_rt_cubemap, 0, false);
	VK_R_BloomShutdown();
	VK_R_SMAAShutdown();
	VKBE_WaterShutdown();

	if (vk.cmdpool)
		vkDestroyCommandPool(vk.device, vk.cmdpool, vkallocationcb);
	VK_DestroyRenderPasses();

	VKBE_Precompile_Save();
	if (vk.pipelinecache)
	{
		size_t size;
		if (VK_SUCCESS == vkGetPipelineCacheData(vk.device, vk.pipelinecache, &size, NULL))
		{
			void *ptr = Z_Malloc(size);	//valgrind says nvidia isn't initialising this.
			if (VK_SUCCESS == vkGetPipelineCacheData(vk.device, vk.pipelinecache, &size, ptr))
				FS_WriteFile("vulkan.pcache", ptr, size, FS_ROOT);
			Z_Free(ptr);
		}
		vkDestroyPipelineCache(vk.device, vk.pipelinecache, vkallocationcb);
		vk.pipelinecache = VK_NULL_HANDLE;
	}

	while (vk.numsparefences)
		vkDestroyFence(vk.device, vk.sparefences[--vk.numsparefences], vkallocationcb);

	while(vk.mempools)
	{
		struct vk_mempool_s *l = vk.mempools;
		vk.mempools = l->next;
		VK_FreePool(l);
	}

	if (vk.device)
		vkDestroyDevice(vk.device, vkallocationcb);
#ifdef VK_EXT_debug_utils
	if (vk_debugucallback)
	{
		vkDestroyDebugUtilsMessengerEXT(vk.instance, vk_debugucallback, vkallocationcb);
		vk_debugucallback = VK_NULL_HANDLE;
	}
#endif
#ifdef VK_EXT_debug_report
	if (vk_debugcallback)
	{
		vkDestroyDebugReportCallbackEXT(vk.instance, vk_debugcallback, vkallocationcb);
		vk_debugcallback = VK_NULL_HANDLE;
	}
#endif

	if (vk.surface)
		vkDestroySurfaceKHR(vk.instance, vk.surface, vkallocationcb);
	if (vk.instance)
		vkDestroyInstance(vk.instance, vkallocationcb);
#ifdef MULTITHREAD
	if (vk.submitcondition)
		Sys_DestroyConditional(vk.submitcondition);
#endif

	memset(&vk, 0, sizeof(vk));

#ifdef VK_NO_PROTOTYPES
	#define VKFunc(n) vk##n = NULL;
	VKFuncs
	#undef VKFunc
#endif

}
#endif
