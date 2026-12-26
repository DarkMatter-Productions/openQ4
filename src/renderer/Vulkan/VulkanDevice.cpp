// Copyright (C) 2026 DarkMatter Productions
//

/*
===============================================================================

	Persistent Vulkan device + swapchain context (Phase C).

	See VulkanDevice.h. All window/surface operations cross the engine's
	renderWindowServices_t; the module never links the windowing library.

===============================================================================
*/

#ifdef OPENQ4_RENDERER_VK_MODULE

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "../tr_local.h"
#include "../RenderModuleAPI.h"
#include "../../framework/RenderDoc.h"

// VMA consumption needs the CRT declarations the engine PCH poisons/undefs
#undef snprintf
#undef vsnprintf
#ifndef INT_MAX
#define INT_MAX		2147483647
#endif
#ifndef INT_MIN
#define INT_MIN		( -2147483647 - 1 )
#endif
#ifndef UINT_MAX
#define UINT_MAX	0xffffffffu
#endif
#include <cstdio>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#if defined( MACOS_X )
#include <dlfcn.h>
#endif
#include "volk.h"
#include "vk_mem_alloc.h"

#include "VulkanDevice.h"
#include "VulkanDiagnosticTelemetry.h"
#include "vk_ExecutorHooks.h"
#include "../RendererMetrics.h"
#include "../RendererModule.h"
#include "../RendererDeviceCatalog.h"
#include "VulkanBringup.h"

vkDeviceContext_t vkCtx;

bool VK_Device_QueryCatalog(renderDeviceCatalog_t* catalog) {
	if (!catalog) return false;
	*catalog = {};
	// Never create another instance or repoint volk on the live renderer.
	if (!vkCtx.initialized) return VK_Bringup_QueryCatalog(catalog);
	vkDeviceSelectionApi_t api = {};
	api.enumeratePhysicalDevices = vkEnumeratePhysicalDevices;
	api.getProperties = vkGetPhysicalDeviceProperties;
	api.getFeatures2 = vkGetPhysicalDeviceFeatures2;
	api.enumerateExtensions = vkEnumerateDeviceExtensionProperties;
	api.getQueueFamilies = vkGetPhysicalDeviceQueueFamilyProperties;
	api.getMemoryProperties = vkGetPhysicalDeviceMemoryProperties;
	api.getProperties2 = vkGetPhysicalDeviceProperties2;
	if (VK_QueryDeviceCatalog(api,vkCtx.instance,*catalog)!=VK_SUCCESS) return false;
	// The active identity belongs to the device we created, even if a later
	// driver enumeration changes order (for example after attaching an eGPU).
	idStr::Copynz(catalog->activeId,vkCtx.physicalDeviceId,sizeof(catalog->activeId));
	return true;
}

static idCVar r_vkGpuPipelineStatistics( "r_vkGpuPipelineStatistics", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_INIT,
	"enable optional projected-shadow pipeline counters in r_vkGpuPhaseProfile; set before renderer startup" );
static idCVar r_vkDedicatedTransferQueue( "r_vkDedicatedTransferQueue", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE,
	"opt-in: submit Vulkan whole-texture uploads on a dedicated DMA transfer queue when the GPU exposes one (0 uses the graphics queue, faster during idle-GPU level loads; applies on renderer restart)" );
static idCVar r_vkParallelRecord( "r_vkParallelRecord", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE,
	"enable multi-threaded Vulkan secondary command buffer recording on CORE-18 frame jobs (0 = primary-buffer rollback; VK-09)" );
static idCVar r_vkParallelRecordMinDraws( "r_vkParallelRecordMinDraws", "384", CVAR_RENDERER | CVAR_INTEGER,
	"minimum draw items in a pass before fanning out Vulkan secondary command buffer recording across worker pools (VK-09)", 2, 4096 );
static idCVar r_vkParallelRecordMaxWorkers( "r_vkParallelRecordMaxWorkers", "4", CVAR_RENDERER | CVAR_INTEGER,
	"maximum concurrent Vulkan secondary command buffer recording buckets per pass (1..16; clamped to job system workers; VK-09)", 1, 16 );
static idCVar r_vkAsyncCompute( "r_vkAsyncCompute", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE,
	"enable dedicated Vulkan async compute queue overlap via timeline semaphores when exposed by the adapter (0 = single graphics queue rollback; VK-09)" );
static idCVar r_vkAsyncComputeSSAO( "r_vkAsyncComputeSSAO", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE,
	"overlap GTAO/SSAO depth-pack, occlusion, and bilateral filter on the dedicated async compute queue while raster shadow/lighting passes run (VK-09)" );
static idCVar r_vkAsyncComputeSkinning( "r_vkAsyncComputeSkinning", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE,
	"dispatch Vulkan GPU skinning compute workloads on the dedicated async compute queue via timeline semaphores (VK-09)" );
static idCVar r_vkAsyncComputeRT( "r_vkAsyncComputeRT", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE,
	"dispatch Vulkan ray-tracing BLAS/TLAS builds/refits and light-grid compute on the dedicated async compute queue via timeline semaphores (VK-09)" );

static std::mutex vkProfilerStatsMutex;
static vkParallelRecordStats_t vkParallelStats;
static vkAsyncComputeStats_t vkAsyncStats;
static uint64_t vkLastGlobalSSAOComputeValue = 0;
static uint64_t vkLastWaitedGlobalSSAOValue = 0;
static uint64_t vkPendingPriorFrameSSAOWait = 0;
static idCVar r_vkDiagnosticCheckpoints( "r_vkDiagnosticCheckpoints", "0", CVAR_RENDERER | CVAR_BOOL,
	"diagnostic: record GPU command-buffer breadcrumbs (VK_NV_device_diagnostic_checkpoints) and dump active queue checkpoints on VK_ERROR_DEVICE_LOST; applies on Vulkan device restart (vid_restart)" );
static idCVar r_vkPipelineExecutableInfo( "r_vkPipelineExecutableInfo", "0", CVAR_RENDERER | CVAR_INTEGER,
	"diagnostic: capture Vulkan pipeline executable statistics (VK_KHR_pipeline_executable_properties): 0 off, 1 statistics only, 2 statistics + internal representations/ISA; bypasses disk pipeline cache writes while non-zero (vid_restart to recapture existing pipelines)", 0, 2 );

// Keep overflow outside the memset-reset device context. Resources referenced
// by the command buffer still being recorded cannot be retired by wait-idle.
static idList<vkDeferredDestroy_t> vkDeferredDestroyOverflow[ VK_FRAMES_IN_FLIGHT ];
static int vkDeferredDestroyPeakSlot = 0;
static uint64_t vkDeferredDestroyFlushedTotal = 0;

static const renderWindowServices_t *vkWindowServices = NULL;

void VK_Device_BlockPresentation( renderDisplayOutcome_t outcome, VkResult error, const char *operation ) {
	if ( vkCtx.presentationBlocked ) return;
	vkCtx.presentationBlocked = true;
	R_DisplayPresentationFailed( outcome, static_cast<int32_t>( error ) );
	R_DisplayPresentationShutdown();
	common->Warning( "Vulkan: %s failed (%d); presentation requires a full device restart", operation, (int)error );
	if ( error == VK_ERROR_DEVICE_LOST ) {
		VK_Checkpoint_DumpQueues( operation );
	}
}

// A latched device (device loss, or a submit/present/record failure that
// leaves semaphores and queue state unknown) cannot draw another frame. The
// full renderer restart vid_restart performs releases the whole device and
// builds a new one, so it is queued automatically. A device that keeps
// failing ends in the same next-launch OpenGL recovery a failed restart uses,
// instead of a frozen window. The budget is per process: the module, and
// this counter, survive renderer restarts.
static idCVar r_vkPresentationRecoveries( "r_vkPresentationRecoveries", "3", CVAR_RENDERER | CVAR_INTEGER,
	"automatic renderer restarts allowed per session when Vulkan presentation fails (device loss); 0 disables", 0, 16 );
static idCVar r_vkPresentationFailureTest( "r_vkPresentationFailureTest", "0", CVAR_RENDERER | CVAR_INTEGER,
	"diagnostic: 1 latches the next frame as a lost device, 2 reports the surface lost, 3 withholds every swapchain "
	"image until set back to 0 (as a display that is off does), to exercise Vulkan recovery", 0, 3 );
static idCVar r_vkHiddenWindowPresent( "r_vkHiddenWindowPresent", "0", CVAR_RENDERER | CVAR_BOOL,
	"diagnostic: 1 acquires and presents a hidden window's frames through its swapchain instead of rendering them "
	"offscreen; applies when the swapchain is next created (vid_restart)" );
static int vkPresentationRecoveries = 0;

/*
===============================================================================

	Presented-frame timing (HF-07/HF-08, r_vkPresentTiming)

	With VK_KHR_present_id and VK_KHR_present_wait every present carries an id,
	and a waiter thread blocks in vkWaitForPresentKHR until the presentation
	engine reports that id presented, then stamps the time. That is the cadence
	frames reach the display, and how long each waited after vkQueuePresentKHR
	returned, rather than when the engine drew them; it is what the frame-pacing
	budget is really about. Off by default (a diagnostic for reference runs).

	The waiter never touches a retired or destroyed swapchain: every swapchain
	transition first quiesces it (dropping pending ids and waiting out its
	current, short wait) and resumes it on the new swapchain. A wait that
	completes after a later id was presented (a replaced mailbox image) shares
	that later present's time and counts as replaced.

===============================================================================
*/

static idCVar r_vkPresentTiming( "r_vkPresentTiming", "0", CVAR_RENDERER | CVAR_BOOL,
	"diagnostic: measure when each frame reaches the display (VK_KHR_present_wait) for rendererPresentTiming; "
	"applies when the Vulkan device starts (vid_restart)" );

static const int VK_PRESENT_TIMING_PENDING = 64;
static const int VK_PRESENT_TIMING_HISTORY = 4096;
// one bounded wait; a swapchain transition waits at most this long for the waiter
static const uint64_t VK_PRESENT_TIMING_WAIT_NS = 4000000ull;

typedef struct vkPresentTimingPending_s {
	uint64_t	id;
	double		submittedMsec;		// when vkQueuePresentKHR returned
} vkPresentTimingPending_t;

static std::mutex vkPresentTimingMutex;
static std::condition_variable vkPresentTimingWake;
static std::thread vkPresentTimingThread;
static bool vkPresentTimingRunning = false;		// the device enabled both extensions
static bool vkPresentTimingStop = false;
static bool vkPresentTimingPaused = true;		// no swapchain the waiter may use
static bool vkPresentTimingWaiting = false;		// the waiter is inside vkWaitForPresentKHR
static VkDevice vkPresentTimingDevice = VK_NULL_HANDLE;
static VkSwapchainKHR vkPresentTimingSwapchain = VK_NULL_HANDLE;
static uint64_t vkPresentTimingNextId = 1;
static uint64_t vkLastPresentedId = 0;
static vkPresentTimingPending_t vkPresentTimingPending[ VK_PRESENT_TIMING_PENDING ];
static int vkPresentTimingPendingFirst = 0;
static int vkPresentTimingPendingCount = 0;
// results since rendererPresentTiming reset: presented-to-presented interval
// and submitted-to-presented wait, in ms
static float vkPresentTimingInterval[ VK_PRESENT_TIMING_HISTORY ];
static float vkPresentTimingQueueWait[ VK_PRESENT_TIMING_HISTORY ];
static int vkPresentTimingCount = 0;
static int vkPresentTimingNext = 0;
static int vkPresentTimingReplaced = 0;
static int vkPresentTimingDropped = 0;
static double vkPresentTimingLastPresentedMsec = -1.0;

static double VK_PresentTiming_NowMsec( void ) {
	return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now().time_since_epoch() ).count();
}

// called with the mutex held
static void VK_PresentTiming_DropPending( void ) {
	vkPresentTimingDropped += vkPresentTimingPendingCount;
	vkPresentTimingPendingFirst = 0;
	vkPresentTimingPendingCount = 0;
	vkPresentTimingLastPresentedMsec = -1.0;
}

static void VK_PresentTiming_Waiter( void ) {
	std::unique_lock<std::mutex> lock( vkPresentTimingMutex );
	while ( true ) {
		vkPresentTimingWake.wait( lock, [] {
			return vkPresentTimingStop || ( !vkPresentTimingPaused && vkPresentTimingPendingCount > 0 );
		} );
		if ( vkPresentTimingStop ) {
			return;
		}
		const vkPresentTimingPending_t pending = vkPresentTimingPending[ vkPresentTimingPendingFirst ];
		const VkDevice device = vkPresentTimingDevice;
		const VkSwapchainKHR swapchain = vkPresentTimingSwapchain;
		vkPresentTimingWaiting = true;
		lock.unlock();
		const VkResult result = vkWaitForPresentKHR( device, swapchain, pending.id, VK_PRESENT_TIMING_WAIT_NS );
		const double presentedMsec = VK_PresentTiming_NowMsec();
		lock.lock();
		vkPresentTimingWaiting = false;
		vkPresentTimingWake.notify_all();
		// a transition dropped this id while the wait ran; nothing to record
		if ( vkPresentTimingPaused || vkPresentTimingPendingCount == 0
				|| vkPresentTimingPending[ vkPresentTimingPendingFirst ].id != pending.id ) {
			continue;
		}
		if ( result == VK_TIMEOUT ) {
			continue;
		}
		vkPresentTimingPendingFirst = ( vkPresentTimingPendingFirst + 1 ) % VK_PRESENT_TIMING_PENDING;
		--vkPresentTimingPendingCount;
		if ( result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR ) {
			// out of date, surface or device lost: the frames will not be presented
			++vkPresentTimingDropped;
			VK_PresentTiming_DropPending();
			continue;
		}
		const double interval = vkPresentTimingLastPresentedMsec >= 0.0 ? presentedMsec - vkPresentTimingLastPresentedMsec : -1.0;
		vkPresentTimingLastPresentedMsec = presentedMsec;
		if ( interval < 0.0 ) {
			continue;
		}
		if ( interval < 0.05 ) {
			++vkPresentTimingReplaced;
		}
		vkPresentTimingInterval[ vkPresentTimingNext ] = static_cast<float>( interval );
		vkPresentTimingQueueWait[ vkPresentTimingNext ] = static_cast<float>( Max( 0.0, presentedMsec - pending.submittedMsec ) );
		vkPresentTimingNext = ( vkPresentTimingNext + 1 ) % VK_PRESENT_TIMING_HISTORY;
		vkPresentTimingCount = Min( vkPresentTimingCount + 1, VK_PRESENT_TIMING_HISTORY );
	}
}

static void VK_PresentTiming_Start( VkDevice device ) {
	std::lock_guard<std::mutex> lock( vkPresentTimingMutex );
	vkPresentTimingDevice = device;
	vkPresentTimingSwapchain = VK_NULL_HANDLE;
	vkPresentTimingStop = false;
	vkPresentTimingPaused = true;
	vkPresentTimingWaiting = false;
	vkPresentTimingNextId = 1;
	vkLastPresentedId = 0;
	vkPresentTimingPendingFirst = 0;
	vkPresentTimingPendingCount = 0;
	vkPresentTimingLastPresentedMsec = -1.0;
	vkPresentTimingThread = std::thread( VK_PresentTiming_Waiter );
	vkPresentTimingRunning = true;
}

static void VK_PresentTiming_Stop( void ) {
	{
		std::lock_guard<std::mutex> lock( vkPresentTimingMutex );
		if ( !vkPresentTimingRunning ) {
			return;
		}
		vkPresentTimingStop = true;
		vkPresentTimingRunning = false;
	}
	vkPresentTimingWake.notify_all();
	if ( vkPresentTimingThread.joinable() ) {
		vkPresentTimingThread.join();
	}
	std::lock_guard<std::mutex> lock( vkPresentTimingMutex );
	VK_PresentTiming_DropPending();
	vkPresentTimingDevice = VK_NULL_HANDLE;
	vkPresentTimingSwapchain = VK_NULL_HANDLE;
}

// Before a swapchain is retired or destroyed: the waiter lets go of it.
static void VK_PresentTiming_Quiesce( void ) {
	std::unique_lock<std::mutex> lock( vkPresentTimingMutex );
	vkLastPresentedId = 0;
	if ( !vkPresentTimingRunning ) {
		return;
	}
	vkPresentTimingPaused = true;
	VK_PresentTiming_DropPending();
	vkPresentTimingWake.wait( lock, [] { return !vkPresentTimingWaiting; } );
	vkPresentTimingSwapchain = VK_NULL_HANDLE;
}

static void VK_PresentTiming_Resume( VkSwapchainKHR swapchain ) {
	std::lock_guard<std::mutex> lock( vkPresentTimingMutex );
	if ( !vkPresentTimingRunning ) {
		return;
	}
	vkPresentTimingSwapchain = swapchain;
	vkPresentTimingPaused = swapchain == VK_NULL_HANDLE;
}

static uint64_t VK_PresentId_Allocate( void ) {
	std::lock_guard<std::mutex> lock( vkPresentTimingMutex );
	return vkPresentTimingNextId++;
}

static uint64_t VK_LowLatency_CurrentPresentId( void );

uint64_t VK_PresentTiming_NextId( void ) {
	const uint64_t lowLatencyId = VK_LowLatency_CurrentPresentId();
	std::lock_guard<std::mutex> lock( vkPresentTimingMutex );
	uint64_t id = 0;
	if ( lowLatencyId != 0 && lowLatencyId > vkLastPresentedId ) {
		id = lowLatencyId;
	} else if ( vkPresentTimingRunning && !vkPresentTimingPaused ) {
		id = vkPresentTimingNextId++;
	}
	if ( id != 0 ) {
		vkLastPresentedId = id;
	}
	return id;
}

void VK_PresentTiming_Presented( uint64_t id ) {
	if ( id == 0 ) {
		return;
	}
	const double submittedMsec = VK_PresentTiming_NowMsec();
	{
		std::lock_guard<std::mutex> lock( vkPresentTimingMutex );
		if ( !vkPresentTimingRunning || vkPresentTimingPaused ) {
			return;
		}
		if ( vkPresentTimingPendingCount == VK_PRESENT_TIMING_PENDING ) {
			// the waiter fell a whole ring behind; start its timeline again
			VK_PresentTiming_DropPending();
		}
		vkPresentTimingPending_t &pending =
			vkPresentTimingPending[ ( vkPresentTimingPendingFirst + vkPresentTimingPendingCount ) % VK_PRESENT_TIMING_PENDING ];
		pending.id = id;
		pending.submittedMsec = submittedMsec;
		++vkPresentTimingPendingCount;
	}
	vkPresentTimingWake.notify_all();
}

static idStr VK_PresentTiming_Percentiles( const float *values, int count ) {
	if ( count <= 0 ) {
		return "none";
	}
	idList<float> sorted;
	sorted.SetNum( count );
	for ( int i = 0; i < count; i++ ) {
		sorted[ i ] = values[ i ];
	}
	std::sort( sorted.Ptr(), sorted.Ptr() + count );
	const auto at = [&]( float fraction ) { return sorted[ Min( count - 1, static_cast<int>( fraction * ( count - 1 ) + 0.5f ) ) ]; };
	return va( "p50=%.3f p95=%.3f p99=%.3f max=%.3f ms", at( 0.5f ), at( 0.95f ), at( 0.99f ), sorted[ count - 1 ] );
}

/*
====================
R_RendererVulkanPresentTiming_f

rendererPresentTiming [reset | <reason>]: when frames reached the display since
the last reset, from VK_KHR_present_wait (r_vkPresentTiming 1).
====================
*/
void R_RendererVulkanPresentTiming_f( const idCmdArgs &args ) {
	idStr reason = args.Argc() > 1 ? args.Args( 1, -1 ) : "";
	std::lock_guard<std::mutex> lock( vkPresentTimingMutex );
	if ( reason.Icmp( "reset" ) == 0 ) {
		vkPresentTimingCount = 0;
		vkPresentTimingNext = 0;
		vkPresentTimingReplaced = 0;
		vkPresentTimingDropped = 0;
		common->Printf( "Presented frames reset\n" );
		return;
	}
	if ( !vkPresentTimingRunning ) {
		common->Printf( "Presented frames%s%s: unavailable (%s)\n", reason.Length() ? " " : "", reason.c_str(),
			r_vkPresentTiming.GetBool() ? "VK_KHR_present_wait unsupported by this device" : "r_vkPresentTiming 0" );
		return;
	}
	const int count = vkPresentTimingCount;
	common->Printf( "Presented frames%s%s: frames=%d interval %s; queue %s; replaced=%d dropped=%d\n",
		reason.Length() ? " " : "", reason.c_str(), count,
		VK_PresentTiming_Percentiles( vkPresentTimingInterval, count ).c_str(),
		VK_PresentTiming_Percentiles( vkPresentTimingQueueWait, count ).c_str(),
		vkPresentTimingReplaced, vkPresentTimingDropped );
}

/*
===============================================================================

	Low-latency frame pacing (VK_NV_low_latency2 / VK_AMD_anti_lag)

	Strictly opt-in (r_lowLatency 0 default). On NVIDIA Reflex devices
	(VK_NV_low_latency2), enabling r_lowLatency 1/2 (or r_lowLatencyStats 1)
	recreates the swapchain with VkSwapchainLatencyCreateInfoNV, sleeps right
	before Sys_GenerateEvents via vkLatencySleepNV + a Vulkan 1.2 timeline
	semaphore, and stamps the full simulation/input/submit/present marker
	pipeline with a monotonic presentID shared with VK_KHR_present_id.
	On AMD Anti-Lag devices (VK_AMD_anti_lag), updates INPUT before event
	polling and PRESENT right before vkQueuePresentKHR without recreating
	the swapchain.

===============================================================================
*/

struct vkLowLatencyTimingSample_t {
	bool		valid;
	uint64_t	presentId;
	uint32_t	reportCount;
	double		simMs;
	double		submitMs;
	double		presentMs;
	double		driverMs;
	double		osQueueMs;
	double		gpuMs;
	double		totalMs;
};

// Leaf mutex serializing host-synchronized VkSwapchainKHR operations across
// the main thread (low-latency sleep/markers/timings) and the pipelined render
// thread (acquire/present/markers). Never acquire any other lock while held.
static std::mutex vkSwapchainUseMutex;

void VK_Device_LockSwapchainUse( void ) {
	vkSwapchainUseMutex.lock();
}

void VK_Device_UnlockSwapchainUse( void ) {
	vkSwapchainUseMutex.unlock();
}

static std::mutex vkLowLatencyMutex;
static uint64_t vkLowLatencySleepValue = 0;
static uint64_t vkLowLatencySleepCount = 0;
static uint64_t vkLowLatencyActiveSimId = 0;
static bool vkLowLatencyActiveSimEnded = false;
static uint64_t vkLowLatencySubmittedId = 0;
static std::atomic<uint64_t> vkLowLatencyActivePresentId( 0 );
static uint64_t vkAntiLagNextFrameIndex = 1;
static uint64_t vkAntiLagActiveFrameIndex = 0;
static uint64_t vkAntiLagSubmittedFrameIndex = 0;
static uint64_t vkAntiLagFrameCount = 0;
static int vkLowLatencyLastStatsPrintMs = 0;
static vkLowLatencyTimingSample_t vkLowLatencyLastSample = {};
static bool vkLowLatencyPublishedValid = false;
static bool vkLowLatencyPublishedAvailable = false;
static int vkLowLatencyPublishedStatusCode = -1;

static const char *VK_LowLatency_ModeName( int mode ) {
	if ( mode >= 2 ) return "on+boost";
	if ( mode == 1 ) return "on";
	return "off";
}

static bool VK_LowLatency_WantReflexSwapchain( bool offscreenFrames ) {
	if ( !vkCtx.lowLatency2Supported || offscreenFrames || vkCtx.instanceFromVR || vkCtx.deviceFromVR ) {
		return false;
	}
	return r_lowLatency.GetInteger() > 0 || r_lowLatencyStats.GetBool();
}

void VK_LowLatency_PublishAvailabilityCVars( void ) {
	if ( R_RenderThread_OnRenderThread() || cvarSystem == NULL ) {
		return;
	}
	const bool available = vkCtx.initialized && ( vkCtx.lowLatency2Supported || vkCtx.antiLagSupported );
	const int statusCode = !vkCtx.initialized ? 0
		: ( vkCtx.lowLatency2Supported ? 1 : ( vkCtx.antiLagSupported ? 2 : 3 ) );
	if ( vkLowLatencyPublishedValid
			&& vkLowLatencyPublishedAvailable == available
			&& vkLowLatencyPublishedStatusCode == statusCode ) {
		return;
	}
	vkLowLatencyPublishedValid = true;
	vkLowLatencyPublishedAvailable = available;
	vkLowLatencyPublishedStatusCode = statusCode;
	static const char *const kStatusNames[ 4 ] = {
		"requires_vulkan",
		"reflex",
		"antilag",
		"unsupported"
	};
	cvarSystem->SetCVarBool( "r_lowLatencyAvailable", available, CVAR_ROM );
	cvarSystem->SetCVarString( "r_lowLatencyStatus", kStatusNames[ statusCode ], CVAR_ROM );
}

static void VK_LowLatency_ResetPublishedCVars( void ) {
	vkLowLatencyPublishedValid = false;
	vkLowLatencyPublishedAvailable = false;
	vkLowLatencyPublishedStatusCode = -1;
}

static bool VK_LowLatency_ApplySleepMode( VkSwapchainKHR swapchain, int mode ) {
	if ( !vkCtx.lowLatency2Supported || vkCtx.device == VK_NULL_HANDLE
			|| swapchain == VK_NULL_HANDLE || vkSetLatencySleepModeNV == NULL ) {
		return false;
	}
	const int clamped = idMath::ClampInt( 0, 2, mode );
	VkLatencySleepModeInfoNV sleepMode;
	memset( &sleepMode, 0, sizeof( sleepMode ) );
	sleepMode.sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_MODE_INFO_NV;
	sleepMode.lowLatencyMode = clamped >= 1 ? VK_TRUE : VK_FALSE;
	sleepMode.lowLatencyBoost = clamped >= 2 ? VK_TRUE : VK_FALSE;
	sleepMode.minimumIntervalUs = 0;
	VkResult res;
	{
		vkSwapchainUseLock_t swapLock;
		res = vkSetLatencySleepModeNV( vkCtx.device, swapchain, &sleepMode );
	}
	if ( res != VK_SUCCESS ) {
		common->Warning( "Vulkan low latency: vkSetLatencySleepModeNV(%s) failed (%d)",
				VK_LowLatency_ModeName( clamped ), (int)res );
		return false;
	}
	vkCtx.lowLatencyAppliedMode = clamped;
	return true;
}

static void VK_LowLatency_SetMarker( VkSwapchainKHR swapchain, uint64_t presentId, VkLatencyMarkerNV marker ) {
	if ( !vkCtx.lowLatency2Supported || vkCtx.device == VK_NULL_HANDLE
			|| swapchain == VK_NULL_HANDLE || presentId == 0 || vkSetLatencyMarkerNV == NULL ) {
		return;
	}
	VkSetLatencyMarkerInfoNV info;
	memset( &info, 0, sizeof( info ) );
	info.sType = VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV;
	info.presentID = presentId;
	info.marker = marker;
	vkSwapchainUseLock_t swapLock;
	vkSetLatencyMarkerNV( vkCtx.device, swapchain, &info );
}

static void VK_LowLatency_SendAntiLagOff( void ) {
	if ( !vkCtx.antiLagSupported || !vkCtx.antiLagActive
			|| vkCtx.device == VK_NULL_HANDLE || vkAntiLagUpdateAMD == NULL ) {
		vkCtx.antiLagActive = false;
		return;
	}
	VkAntiLagDataAMD data;
	memset( &data, 0, sizeof( data ) );
	data.sType = VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD;
	data.mode = VK_ANTI_LAG_MODE_OFF_AMD;
	data.maxFPS = 0;
	data.pPresentationInfo = NULL;
	vkAntiLagUpdateAMD( vkCtx.device, &data );
	vkCtx.antiLagActive = false;
}

static void VK_LowLatency_OnSwapchainDestroy( void ) {
	std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
	vkCtx.lowLatencySwapchainActive = false;
	vkCtx.lowLatencyAppliedMode = 0;
	vkLowLatencyActiveSimId = 0;
	vkLowLatencyActiveSimEnded = false;
	vkLowLatencySubmittedId = 0;
	vkLowLatencyActivePresentId.store( 0, std::memory_order_release );
	vkAntiLagActiveFrameIndex = 0;
	vkAntiLagSubmittedFrameIndex = 0;
	memset( &vkLowLatencyLastSample, 0, sizeof( vkLowLatencyLastSample ) );
}

static void VK_LowLatency_OnSwapchainCreated( VkSwapchainKHR swapchain, bool latencyEnabled ) {
	{
		std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
		vkCtx.lowLatencySwapchainActive = false;
		vkCtx.lowLatencyAppliedMode = 0;
		vkLowLatencyActiveSimId = 0;
		vkLowLatencyActiveSimEnded = false;
		vkLowLatencySubmittedId = 0;
		vkLowLatencyActivePresentId.store( 0, std::memory_order_release );
		memset( &vkLowLatencyLastSample, 0, sizeof( vkLowLatencyLastSample ) );
	}
	if ( !latencyEnabled || swapchain == VK_NULL_HANDLE ) {
		return;
	}
	const int requested = idMath::ClampInt( 0, 2, r_lowLatency.GetInteger() );
	if ( VK_LowLatency_ApplySleepMode( swapchain, requested ) ) {
		vkCtx.lowLatencySwapchainActive = true;
		common->Printf( "Vulkan: low-latency swapchain active (NVIDIA Reflex, mode=%s)\n",
				VK_LowLatency_ModeName( vkCtx.lowLatencyAppliedMode ) );
	}
}

static bool VK_LowLatency_QueryLatestTiming( vkLowLatencyTimingSample_t &outSample ) {
	memset( &outSample, 0, sizeof( outSample ) );
	if ( !vkCtx.initialized || !vkCtx.lowLatency2Supported || !vkCtx.lowLatencySwapchainActive
			|| vkCtx.device == VK_NULL_HANDLE || vkCtx.swapchain == VK_NULL_HANDLE
			|| vkGetLatencyTimingsNV == NULL ) {
		return false;
	}
	static const uint32_t MAX_REPORTS = 64u;
	VkLatencyTimingsFrameReportNV reports[ MAX_REPORTS ];
	uint32_t count = 0;
	VkGetLatencyMarkerInfoNV info;
	memset( &info, 0, sizeof( info ) );
	info.sType = VK_STRUCTURE_TYPE_GET_LATENCY_MARKER_INFO_NV;
	{
		vkSwapchainUseLock_t swapLock;
		vkGetLatencyTimingsNV( vkCtx.device, vkCtx.swapchain, &info );
		if ( info.timingCount == 0 ) {
			return false;
		}
		count = Min( info.timingCount, MAX_REPORTS );
		for ( uint32_t i = 0; i < count; ++i ) {
			memset( &reports[ i ], 0, sizeof( reports[ i ] ) );
			reports[ i ].sType = VK_STRUCTURE_TYPE_LATENCY_TIMINGS_FRAME_REPORT_NV;
		}
		info.timingCount = count;
		info.pTimings = reports;
		vkGetLatencyTimingsNV( vkCtx.device, vkCtx.swapchain, &info );
	}
	outSample.reportCount = info.timingCount;
	const auto deltaMs = []( uint64_t startUs, uint64_t endUs ) -> double {
		return ( startUs > 0 && endUs >= startUs ) ? static_cast<double>( endUs - startUs ) / 1000.0 : 0.0;
	};
	for ( int i = (int)Min( info.timingCount, count ) - 1; i >= 0; --i ) {
		const VkLatencyTimingsFrameReportNV &r = reports[ i ];
		if ( r.presentID == 0 || r.simStartTimeUs == 0 || r.gpuRenderEndTimeUs < r.simStartTimeUs ) {
			continue;
		}
		outSample.valid = true;
		outSample.presentId = r.presentID;
		outSample.simMs = deltaMs( r.simStartTimeUs, r.simEndTimeUs );
		outSample.submitMs = deltaMs( r.renderSubmitStartTimeUs, r.renderSubmitEndTimeUs );
		outSample.presentMs = deltaMs( r.presentStartTimeUs, r.presentEndTimeUs );
		outSample.driverMs = deltaMs( r.driverStartTimeUs, r.driverEndTimeUs );
		outSample.osQueueMs = deltaMs( r.osRenderQueueStartTimeUs, r.osRenderQueueEndTimeUs );
		outSample.gpuMs = deltaMs( r.gpuRenderStartTimeUs, r.gpuRenderEndTimeUs );
		const uint64_t originUs = r.inputSampleTimeUs > 0 && r.inputSampleTimeUs <= r.gpuRenderEndTimeUs
			? r.inputSampleTimeUs : r.simStartTimeUs;
		outSample.totalMs = deltaMs( originUs, r.gpuRenderEndTimeUs );
		return true;
	}
	return false;
}

bool VK_Device_LowLatencySwapchainChanged( void ) {
	if ( !vkCtx.initialized || !vkCtx.lowLatency2Supported || vkCtx.swapchain == VK_NULL_HANDLE ) {
		return false;
	}
	return VK_LowLatency_WantReflexSwapchain( vkCtx.offscreenFrames ) != vkCtx.lowLatencySwapchainActive;
}

static uint64_t VK_LowLatency_CurrentPresentId( void ) {
	return vkLowLatencyActivePresentId.load( std::memory_order_acquire );
}

void VK_LowLatency_BeginFrame( void ) {
	if ( R_RenderThread_OnRenderThread() ) {
		return;
	}
	if ( !vkCtx.initialized || vkCtx.device == VK_NULL_HANDLE || vkCtx.swapchain == VK_NULL_HANDLE
			|| vkCtx.presentationBlocked || vkCtx.offscreenFrames || vkCtx.surfaceExtentZero
			|| vkCtx.instanceFromVR || vkCtx.deviceFromVR || R_LoadingScreenActive() ) {
		if ( vkCtx.antiLagSupported && vkCtx.antiLagActive && !vkCtx.presentationBlocked ) {
			VK_LowLatency_SendAntiLagOff();
		}
		return;
	}

	const int requested = idMath::ClampInt( 0, 2, r_lowLatency.GetInteger() );

	// NVIDIA Reflex (VK_NV_low_latency2)
	if ( vkCtx.lowLatency2Supported ) {
		if ( !vkCtx.lowLatencySwapchainActive ) {
			return;
		}
		const bool wantStats = r_lowLatencyStats.GetBool();
		if ( requested != vkCtx.lowLatencyAppliedMode ) {
			if ( VK_LowLatency_ApplySleepMode( vkCtx.swapchain, requested ) ) {
				common->Printf( "Vulkan low latency: NVIDIA Reflex mode -> %s\n",
						VK_LowLatency_ModeName( vkCtx.lowLatencyAppliedMode ) );
			}
		}
		if ( requested == 0 && !wantStats ) {
			std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
			vkLowLatencyActiveSimId = 0;
			vkLowLatencyActiveSimEnded = false;
			return;
		}

		// Periodically report driver-measured pipeline latency when r_lowLatencyStats 1.
		if ( wantStats ) {
			const int nowMs = Sys_Milliseconds();
			if ( vkLowLatencyLastStatsPrintMs == 0 || ( nowMs - vkLowLatencyLastStatsPrintMs ) >= 1000 ) {
				vkLowLatencyLastStatsPrintMs = nowMs != 0 ? nowMs : 1;
				vkLowLatencyTimingSample_t sample;
				if ( VK_LowLatency_QueryLatestTiming( sample ) ) {
					{
						std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
						vkLowLatencyLastSample = sample;
					}
					common->Printf( "Vulkan low latency (Reflex %s): sim=%.2f submit=%.2f present=%.2f driver=%.2f osQueue=%.2f gpu=%.2f total=%.2f ms (id=%llu reports=%u)\n",
							VK_LowLatency_ModeName( vkCtx.lowLatencyAppliedMode ),
							sample.simMs, sample.submitMs, sample.presentMs,
							sample.driverMs, sample.osQueueMs, sample.gpuMs, sample.totalMs,
							static_cast<unsigned long long>( sample.presentId ), sample.reportCount );
				}
			}
		}

		if ( requested >= 1 && vkCtx.latencySleepSemaphore != VK_NULL_HANDLE
				&& vkLatencySleepNV != NULL && vkWaitSemaphores != NULL ) {
			const uint64_t sleepVal = ++vkLowLatencySleepValue;
			VkLatencySleepInfoNV sleepInfo;
			memset( &sleepInfo, 0, sizeof( sleepInfo ) );
			sleepInfo.sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_INFO_NV;
			sleepInfo.signalSemaphore = vkCtx.latencySleepSemaphore;
			sleepInfo.value = sleepVal;
			VkResult sleepRes;
			{
				// Release the swapchain lock before waiting on the timeline
				// semaphore so the render thread can acquire/present freely.
				vkSwapchainUseLock_t swapLock;
				sleepRes = vkLatencySleepNV( vkCtx.device, vkCtx.swapchain, &sleepInfo );
			}
			if ( sleepRes == VK_SUCCESS ) {
				VkSemaphoreWaitInfo waitInfo;
				memset( &waitInfo, 0, sizeof( waitInfo ) );
				waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
				waitInfo.semaphoreCount = 1;
				waitInfo.pSemaphores = &vkCtx.latencySleepSemaphore;
				waitInfo.pValues = &sleepVal;
				// Bounded 100 ms wait so a driver/display stall never hangs the frame loop.
				(void)vkWaitSemaphores( vkCtx.device, &waitInfo, 100000000ull );
				++vkLowLatencySleepCount;
			}
		}

		const uint64_t frameId = VK_PresentId_Allocate();
		{
			std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
			vkLowLatencyActiveSimId = frameId;
			vkLowLatencyActiveSimEnded = false;
		}
		VK_LowLatency_SetMarker( vkCtx.swapchain, frameId, VK_LATENCY_MARKER_SIMULATION_START_NV );
		VK_LowLatency_SetMarker( vkCtx.swapchain, frameId, VK_LATENCY_MARKER_INPUT_SAMPLE_NV );
		return;
	}

	// AMD Anti-Lag (VK_AMD_anti_lag)
	if ( vkCtx.antiLagSupported && vkAntiLagUpdateAMD != NULL ) {
		if ( requested == 0 ) {
			if ( vkCtx.antiLagActive ) {
				VK_LowLatency_SendAntiLagOff();
				common->Printf( "Vulkan low latency: AMD Anti-Lag -> off\n" );
			}
			std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
			vkAntiLagActiveFrameIndex = 0;
			return;
		}
		if ( !vkCtx.antiLagActive ) {
			common->Printf( "Vulkan low latency: AMD Anti-Lag -> on\n" );
		}
		const uint64_t frameIdx = vkAntiLagNextFrameIndex++;
		{
			std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
			vkAntiLagActiveFrameIndex = frameIdx;
		}
		VkAntiLagPresentationInfoAMD presInfo;
		memset( &presInfo, 0, sizeof( presInfo ) );
		presInfo.sType = VK_STRUCTURE_TYPE_ANTI_LAG_PRESENTATION_INFO_AMD;
		presInfo.stage = VK_ANTI_LAG_STAGE_INPUT_AMD;
		presInfo.frameIndex = frameIdx;
		VkAntiLagDataAMD data;
		memset( &data, 0, sizeof( data ) );
		data.sType = VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD;
		data.mode = VK_ANTI_LAG_MODE_ON_AMD;
		data.maxFPS = 0;
		data.pPresentationInfo = &presInfo;
		vkAntiLagUpdateAMD( vkCtx.device, &data );
		vkCtx.antiLagActive = true;
		++vkAntiLagFrameCount;
	}
}

void VK_LowLatency_MarkSimulationEnd( void ) {
	if ( R_RenderThread_OnRenderThread() || !vkCtx.lowLatencySwapchainActive ) {
		return;
	}
	uint64_t simId = 0;
	{
		std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
		if ( vkLowLatencyActiveSimId != 0 && !vkLowLatencyActiveSimEnded ) {
			simId = vkLowLatencyActiveSimId;
			vkLowLatencyActiveSimEnded = true;
		}
	}
	if ( simId != 0 ) {
		VK_LowLatency_SetMarker( vkCtx.swapchain, simId, VK_LATENCY_MARKER_SIMULATION_END_NV );
	}
}

void VK_LowLatency_PrepareSubmit( void ) {
	// Main thread only, called in EndFrame after R_RenderThread_Sync("handoff").
	uint64_t endSimId = 0;
	{
		std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
		if ( vkCtx.lowLatencySwapchainActive && vkLowLatencyActiveSimId != 0 ) {
			if ( !vkLowLatencyActiveSimEnded ) {
				endSimId = vkLowLatencyActiveSimId;
				vkLowLatencyActiveSimEnded = true;
			}
			vkLowLatencySubmittedId = vkLowLatencyActiveSimId;
			vkLowLatencyActiveSimId = 0;
		} else {
			vkLowLatencySubmittedId = 0;
		}
		if ( vkCtx.antiLagSupported && vkCtx.antiLagActive && vkAntiLagActiveFrameIndex != 0 ) {
			vkAntiLagSubmittedFrameIndex = vkAntiLagActiveFrameIndex;
			vkAntiLagActiveFrameIndex = 0;
		} else {
			vkAntiLagSubmittedFrameIndex = 0;
		}
	}
	if ( endSimId != 0 ) {
		VK_LowLatency_SetMarker( vkCtx.swapchain, endSimId, VK_LATENCY_MARKER_SIMULATION_END_NV );
	}
}

uint64_t VK_LowLatency_BeginRenderSubmit( void ) {
	if ( !vkCtx.lowLatencySwapchainActive || vkCtx.swapchain == VK_NULL_HANDLE ) {
		vkLowLatencyActivePresentId.store( 0, std::memory_order_release );
		return 0;
	}
	uint64_t id = 0;
	{
		std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
		id = vkLowLatencySubmittedId;
		vkLowLatencySubmittedId = 0;
	}
	if ( id != 0 ) {
		// An intermediate present without a simulation frame (e.g. loading or
		// restart under r_vkPresentTiming 1) can advance vkLastPresentedId past
		// a queued simulation id. Promote to a strictly greater id before
		// stamping RENDERSUBMIT_START and VkLatencySubmissionPresentIdNV so
		// VkPresentIdKHR always stays strictly monotonic on this swapchain.
		std::lock_guard<std::mutex> lock( vkPresentTimingMutex );
		if ( id <= vkLastPresentedId ) {
			id = vkPresentTimingNextId++;
		}
	}
	vkLowLatencyActivePresentId.store( id, std::memory_order_release );
	if ( id != 0 ) {
		VK_LowLatency_SetMarker( vkCtx.swapchain, id, VK_LATENCY_MARKER_RENDERSUBMIT_START_NV );
	}
	return id;
}

void VK_LowLatency_EndRenderSubmit( uint64_t presentId ) {
	if ( presentId != 0 && vkCtx.lowLatencySwapchainActive && vkCtx.swapchain != VK_NULL_HANDLE ) {
		VK_LowLatency_SetMarker( vkCtx.swapchain, presentId, VK_LATENCY_MARKER_RENDERSUBMIT_END_NV );
	}
}

void VK_LowLatency_BeginPresent( uint64_t presentId ) {
	if ( presentId != 0 && vkCtx.lowLatencySwapchainActive && vkCtx.swapchain != VK_NULL_HANDLE ) {
		VK_LowLatency_SetMarker( vkCtx.swapchain, presentId, VK_LATENCY_MARKER_PRESENT_START_NV );
		return;
	}
	if ( vkCtx.antiLagSupported && vkCtx.antiLagActive && vkAntiLagUpdateAMD != NULL
			&& vkCtx.device != VK_NULL_HANDLE ) {
		uint64_t frameIdx = 0;
		{
			std::lock_guard<std::mutex> lock( vkLowLatencyMutex );
			frameIdx = vkAntiLagSubmittedFrameIndex;
			vkAntiLagSubmittedFrameIndex = 0;
		}
		if ( frameIdx != 0 ) {
			VkAntiLagPresentationInfoAMD presInfo;
			memset( &presInfo, 0, sizeof( presInfo ) );
			presInfo.sType = VK_STRUCTURE_TYPE_ANTI_LAG_PRESENTATION_INFO_AMD;
			presInfo.stage = VK_ANTI_LAG_STAGE_PRESENT_AMD;
			presInfo.frameIndex = frameIdx;
			VkAntiLagDataAMD data;
			memset( &data, 0, sizeof( data ) );
			data.sType = VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD;
			data.mode = VK_ANTI_LAG_MODE_ON_AMD;
			data.maxFPS = 0;
			data.pPresentationInfo = &presInfo;
			vkAntiLagUpdateAMD( vkCtx.device, &data );
		}
	}
}

void VK_LowLatency_EndPresent( uint64_t presentId, bool succeeded ) {
	(void)succeeded;
	if ( presentId != 0 && vkCtx.lowLatencySwapchainActive && vkCtx.swapchain != VK_NULL_HANDLE ) {
		VK_LowLatency_SetMarker( vkCtx.swapchain, presentId, VK_LATENCY_MARKER_PRESENT_END_NV );
	}
	vkLowLatencyActivePresentId.store( 0, std::memory_order_release );
}

void VK_LowLatency_PrintInfo( void ) {
	R_RenderThread_Sync( "low latency info" );
	if ( !vkCtx.initialized ) {
		common->Printf( "Vulkan low latency: device not initialized\n" );
		return;
	}
	if ( vkCtx.lowLatency2Supported ) {
		common->Printf( "Vulkan low latency: backend=NVIDIA Reflex (VK_NV_low_latency2) requested=%d (%s) swapchain=%s appliedMode=%s sleeps=%llu stats=%d\n",
				r_lowLatency.GetInteger(),
				VK_LowLatency_ModeName( r_lowLatency.GetInteger() ),
				vkCtx.lowLatencySwapchainActive ? "enabled" : "disabled",
				VK_LowLatency_ModeName( vkCtx.lowLatencyAppliedMode ),
				static_cast<unsigned long long>( vkLowLatencySleepCount ),
				r_lowLatencyStats.GetBool() ? 1 : 0 );
		vkLowLatencyTimingSample_t sample;
		if ( VK_LowLatency_QueryLatestTiming( sample ) ) {
			common->Printf( "Vulkan low latency timings: sim=%.2f submit=%.2f present=%.2f driver=%.2f osQueue=%.2f gpu=%.2f total=%.2f ms (id=%llu reports=%u)\n",
					sample.simMs, sample.submitMs, sample.presentMs,
					sample.driverMs, sample.osQueueMs, sample.gpuMs, sample.totalMs,
					static_cast<unsigned long long>( sample.presentId ), sample.reportCount );
		}
	} else if ( vkCtx.antiLagSupported ) {
		common->Printf( "Vulkan low latency: backend=AMD Anti-Lag (VK_AMD_anti_lag) requested=%d (%s) active=%d frames=%llu\n",
				r_lowLatency.GetInteger(),
				VK_LowLatency_ModeName( r_lowLatency.GetInteger() ),
				vkCtx.antiLagActive ? 1 : 0,
				static_cast<unsigned long long>( vkAntiLagFrameCount ) );
	} else {
		common->Printf( "Vulkan low latency: unavailable (device lacks VK_NV_low_latency2 and VK_AMD_anti_lag)\n" );
	}
}

void VK_Device_ServicePresentationRecovery( void ) {
	if ( !vkCtx.initialized ) {
		return;
	}
	// Drill 3 is not one-shot; VK_Device_ServiceWithheldImages serves it.
	const int drill = r_vkPresentationFailureTest.GetInteger();
	if ( ( drill == 1 || drill == 2 ) && !vkCtx.presentationBlocked ) {
		r_vkPresentationFailureTest.SetInteger( 0 );
		if ( drill == 1 ) {
			VK_Device_BlockPresentation( RDP_SUBMIT_FAILED, VK_ERROR_DEVICE_LOST, "simulated device loss" );
		} else {
			// Serviced where a real loss is: before the next acquire.
			common->Printf( "Vulkan: simulated surface loss\n" );
			vkCtx.surfaceLost = true;
		}
	}
	if ( !vkCtx.presentationBlocked || vkCtx.presentationRecoveryQueued ) {
		return;
	}
	vkCtx.presentationRecoveryQueued = true;
	const int budget = r_vkPresentationRecoveries.GetInteger();
	if ( vkPresentationRecoveries < budget ) {
		++vkPresentationRecoveries;
		common->Warning( "Vulkan: restarting the renderer to recover presentation (%d of %d this session)",
			vkPresentationRecoveries, budget );
		// Ahead of anything already queued (a running script, a quit), so
		// rendering returns before the next queued command needs it.
		cmdSystem->BufferCommandText( CMD_EXEC_INSERT, "vid_restart\n" );
		return;
	}
	if ( budget <= 0 ) {
		common->Warning( "Vulkan: automatic presentation recovery is disabled (r_vkPresentationRecoveries 0); use vid_restart" );
		return;
	}
	const bool nextLaunchUsesGL = R_RendererModule_ResetApiAfterDeviceFailure();
	common->FatalError( "Vulkan presentation failed again after %d renderer restarts; %s", vkPresentationRecoveries,
		nextLaunchUsesGL ? "r_renderApi has been reset to gl, so the next launch uses OpenGL"
			: "launch with +set r_renderApi gl to use OpenGL" );
}

extern idCVar r_vkValidation;
extern idCVar r_vkDevice;
extern idCVar r_vkSampleLocations;
static idCVar r_vkDepthClipControl( "r_vkDepthClipControl", "1", CVAR_RENDERER | CVAR_BOOL,
	"clip-space depth in OpenGL's [-1, 1] convention through VK_EXT_depth_clip_control, so window depth rounds "
	"as OpenGL's does; 0 remaps every projection's depth row instead. Applies when the device is created." );
static idCVar r_vkDebugUtils( "r_vkDebugUtils", "-1", CVAR_RENDERER | CVAR_INTEGER,
	"enable VK_EXT_debug_utils object names and pass labels (-1=auto when validation or a GPU capture tool is active, 0=off, 1=force on). Applies when the device is created." );
extern idCVar r_swapInterval;

static bool VK_Device_WantDebugUtils( bool wantValidation ) {
	const int mode = r_vkDebugUtils.GetInteger();
	if ( mode == 0 ) {
		return false;
	}
	if ( mode > 0 || wantValidation || RenderDoc_IsInjected() ) {
		return true;
	}
	const char *explicitLayers = getenv( "VK_INSTANCE_LAYERS" );
	if ( explicitLayers != NULL && explicitLayers[ 0 ] != '\0' ) {
		return true;
	}
#if defined( _WIN32 )
	if ( GetModuleHandleA( "Nvda.Graphics.Interception.dll" ) != NULL
			|| GetModuleHandleA( "WinPixGpuCapturer.dll" ) != NULL
			|| GetModuleHandleA( "renderdoc.dll" ) != NULL ) {
		return true;
	}
#endif
	return false;
}

// Multisampled image attachments use GL window coordinates and a positive
// viewport height. Keep the standard sample indices in that same convention;
// barriers and depth resolves use these exact locations as well.
bool VK_Device_SampleLocations( VkSampleCountFlagBits samples, VkSampleLocationsInfoEXT &info ) {
	static const VkSampleLocationEXT locations2[] = { { .75f, .75f }, { .25f, .25f } };
	static const VkSampleLocationEXT locations4[] = {
		{ .375f, .125f }, { .875f, .375f }, { .125f, .625f }, { .625f, .875f }
	};
	static const VkSampleLocationEXT locations8[] = {
		{ .5625f, .3125f }, { .4375f, .6875f }, { .8125f, .5625f }, { .3125f, .1875f },
		{ .1875f, .8125f }, { .0625f, .4375f }, { .6875f, .9375f }, { .9375f, .0625f }
	};
	memset( &info, 0, sizeof( info ) );
	if ( ( vkCtx.sampleLocationCounts & samples ) == 0 ) { return false; }
	switch ( samples ) {
		case VK_SAMPLE_COUNT_2_BIT: info.pSampleLocations = locations2; break;
		case VK_SAMPLE_COUNT_4_BIT: info.pSampleLocations = locations4; break;
		case VK_SAMPLE_COUNT_8_BIT: info.pSampleLocations = locations8; break;
		default: return false;
	}
	info.sType = VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT;
	info.sampleLocationsPerPixel = samples;
	info.sampleLocationGridSize.width = info.sampleLocationGridSize.height = 1;
	info.sampleLocationsCount = (uint32_t)samples;
	return true;
}

static void VK_Device_RestrictSampleLocationDepthFormats( void ) {
	// Only enable counts for which every public depth format can preserve these
	// locations. Color and depth must never select different raster patterns.
	const VkFormat formats[] = { VK_FORMAT_D32_SFLOAT, vkCtx.depthFormat };
	for ( int i = 0; i < 2 && vkCtx.sampleLocationCounts != 0; ++i ) {
		VkFormatProperties properties;
		vkGetPhysicalDeviceFormatProperties( vkCtx.physicalDevice, formats[ i ], &properties );
		VkPhysicalDeviceImageFormatInfo2 query = {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
		query.format = formats[ i ];
		query.type = VK_IMAGE_TYPE_2D;
		query.tiling = VK_IMAGE_TILING_OPTIMAL;
		query.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
			| VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
		if ( ( properties.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT ) != 0 ) {
			query.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		}
		query.flags = VK_IMAGE_CREATE_SAMPLE_LOCATIONS_COMPATIBLE_DEPTH_BIT_EXT;
		VkImageFormatProperties2 result = {};
		result.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
		if ( vkGetPhysicalDeviceImageFormatProperties2( vkCtx.physicalDevice, &query, &result ) != VK_SUCCESS ) {
			vkCtx.sampleLocationCounts = 0;
		} else {
			vkCtx.sampleLocationCounts &= result.imageFormatProperties.sampleCounts;
		}
	}
	common->Printf( "Vulkan: MSAA sample locations lower-left-standard counts=0x%x native-standard=%d\n",
		(unsigned int)vkCtx.sampleLocationCounts, vkCtx.deviceProperties.limits.standardSampleLocations ? 1 : 0 );
}

int VK_Device_RequestedSwapInterval( void ) {
	if ( R_IsRecoverableRendererRestart() ) {
		const auto *request = R_GetRecoverableWindowRequest();
		if ( request != NULL ) return request->swapInterval;
	}
	// Compare source values, not IsModified: loading-screen bypass toggles the
	// modified flag without changing the player's setting. Same-value writes
	// are idCVar no-ops and do not relinquish a typed request's ownership.
	if ( vkCtx.strictSwapInterval && ( r_swapInterval.GetInteger() != vkCtx.strictSwapIntervalCvar || r_vrr.GetBool() != vkCtx.strictVrrCvar ) ) {
		vkCtx.strictSwapInterval = false;
	}
	return vkCtx.strictSwapInterval ? vkCtx.strictSwapIntervalValue : R_GetEffectiveSwapInterval();
}

static void VK_Device_RecordSwapInterval( int interval ) {
	vkCtx.swapInterval = interval;
	if ( R_IsRecoverableRendererRestart() ) {
		vkCtx.strictSwapInterval = true;
		vkCtx.strictSwapIntervalValue = interval;
		vkCtx.strictSwapIntervalCvar = r_swapInterval.GetInteger();
		vkCtx.strictVrrCvar = r_vrr.GetBool();
	}
}

/*
====================
VK_DebugMessengerCallback
====================
*/
static VKAPI_ATTR VkBool32 VKAPI_CALL VK_DebugMessengerCallback(
		VkDebugUtilsMessageSeverityFlagBitsEXT severity,
		VkDebugUtilsMessageTypeFlagsEXT types,
		const VkDebugUtilsMessengerCallbackDataEXT *callbackData,
		void *userData ) {
	(void)types;
	(void)userData;
	if ( callbackData == NULL || callbackData->pMessage == NULL ) {
		return VK_FALSE;
	}
	if ( severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ) {
		common->Warning( "Vulkan validation: %s", callbackData->pMessage );
	} else if ( severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT ) {
		common->Warning( "Vulkan validation: %s", callbackData->pMessage );
	} else {
		common->DPrintf( "Vulkan validation: %s\n", callbackData->pMessage );
	}
	return VK_FALSE;
}

#if !defined( OPENQ4_APPLE_MOBILE ) // Static MoltenVK uses VulkanMobileLoader.cpp.
/*
====================
VK_Device_InitLoader

volk resolves the loader itself on Windows and Linux. On macOS its Apple branch
dlopens bare leaf names (libvulkan.dylib, libMoltenVK.dylib, ...), which dyld
resolves against DYLD paths and /usr/local/lib but never against the app
bundle -- so a MoltenVK shipped in openQ4.app/Contents/Frameworks is invisible
to it, while SDL binds that same bundled copy because its own search list starts
at @executable_path/../Frameworks/libMoltenVK.dylib.

The engine creates the surface through SDL and the module creates the instance
through volk, so the two MUST resolve to the same image; two libraries behind
one VkInstance is undefined behavior. This mirrors SDL's precedence exactly:

  1. SDL_VULKAN_LIBRARY (the environment backing of SDL_HINT_VULKAN_LIBRARY)
  2. the bundled MoltenVK in an app bundle, a loose Frameworks directory,
     then beside the executable
  3. whatever volk finds on its own (a system Vulkan loader)

so every case lands on one library. Developers who want validation layers point
SDL_VULKAN_LIBRARY at an SDK loader and both halves follow.

The bring-up probe resolves its library through this function too, because the
engine runs that probe to decide whether to activate this module at all; a probe
that looked only where volk looks would find no MoltenVK inside the app bundle
and send every packaged Mac back to OpenGL.
====================
*/
#if defined( MACOS_X )
static bool VK_Device_AdoptLoaderAt( const char *path ) {
	void *handle = dlopen( path, RTLD_NOW | RTLD_LOCAL );
	if ( handle == NULL ) {
		return false;
	}
	PFN_vkGetInstanceProcAddr getInstanceProcAddr =
			(PFN_vkGetInstanceProcAddr)dlsym( handle, "vkGetInstanceProcAddr" );
	if ( getInstanceProcAddr == NULL ) {
		dlclose( handle );
		return false;
	}
	volkInitializeCustom( getInstanceProcAddr );
	common->Printf( "Vulkan: loader %s\n", path );
	return true;
}
#endif

bool VK_Device_InitLoader( void ) {
#if defined( MACOS_X )
	const char *pinned = getenv( "SDL_VULKAN_LIBRARY" );
	if ( pinned != NULL && pinned[ 0 ] != '\0' && VK_Device_AdoptLoaderAt( pinned ) ) {
		return true;
	}

	idStr exeDir = Sys_EXEPath();
	exeDir.StripFilename();

	// openQ4.app/Contents/MacOS/openQ4 -> openQ4.app/Contents/Frameworks, then
	// either supported loose package layout: Frameworks/ or executable-adjacent.
	const idStr bundled = exeDir + "/../Frameworks/libMoltenVK.dylib";
	if ( VK_Device_AdoptLoaderAt( bundled.c_str() ) ) {
		return true;
	}
	const idStr looseFramework = exeDir + "/Frameworks/libMoltenVK.dylib";
	if ( VK_Device_AdoptLoaderAt( looseFramework.c_str() ) ) {
		return true;
	}
	const idStr adjacent = exeDir + "/libMoltenVK.dylib";
	if ( VK_Device_AdoptLoaderAt( adjacent.c_str() ) ) {
		return true;
	}
#endif
	return volkInitialize() == VK_SUCCESS;
}
#endif

/*
====================
VK_Device_CreateInstance / VK_Device_CreateLogicalDevice

OpenXR on Vulkan (XR_KHR_vulkan_enable2): while VR wants this renderer, the
runtime creates the instance and the device from the renderer's create
infos, adding the extensions it needs, so the session can bind to them
(vk_VRPresentation.cpp). Otherwise the renderer creates them itself.
====================
*/
static VkResult VK_Device_CreateInstance( const VkInstanceCreateInfo &ici ) {
	void *created = NULL;
	int result = VK_SUCCESS;
	if ( R_RendererModule_CreateVulkanInstanceForVR( (void *)vkGetInstanceProcAddr, &ici, &created, &result ) ) {
		vkCtx.instance = (VkInstance)created;
		vkCtx.instanceFromVR = result == VK_SUCCESS && created != NULL;
		return (VkResult)result;
	}
	vkCtx.instanceFromVR = false;
	return vkCreateInstance( &ici, NULL, &vkCtx.instance );
}

static VkResult VK_Device_CreateLogicalDevice( const VkDeviceCreateInfo &dci, bool forVR ) {
	if ( forVR ) {
		void *created = NULL;
		int result = VK_SUCCESS;
		if ( R_RendererModule_CreateVulkanDeviceForVR( (void *)vkGetInstanceProcAddr, (void *)vkCtx.physicalDevice,
				&dci, &created, &result ) ) {
			vkCtx.device = (VkDevice)created;
			vkCtx.deviceFromVR = result == VK_SUCCESS && created != NULL;
			return (VkResult)result;
		}
	}
	vkCtx.deviceFromVR = false;
	return vkCreateDevice( vkCtx.physicalDevice, &dci, NULL, &vkCtx.device );
}

// The enumeration index of a physical device, -1 when it is not listed.
static int VK_Device_PhysicalDeviceIndex( VkPhysicalDevice physicalDevice ) {
	uint32_t count = 0;
	if ( vkEnumeratePhysicalDevices( vkCtx.instance, &count, NULL ) != VK_SUCCESS || count == 0 || count > 64 ) {
		return -1;
	}
	VkPhysicalDevice devices[64];
	if ( vkEnumeratePhysicalDevices( vkCtx.instance, &count, devices ) != VK_SUCCESS ) {
		return -1;
	}
	for ( uint32_t i = 0; i < count; i++ ) {
		if ( devices[i] == physicalDevice ) {
			return (int)i;
		}
	}
	return -1;
}

/*
====================
VK_Device_FindInstanceExtensions

Vulkan Portability negotiation. VK_KHR_portability_enumeration is a *loader*
extension: the Khronos loader advertises it and REQUIRES both the extension and
VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR before it will enumerate a
portability ICD such as MoltenVK (otherwise vkCreateInstance fails with
VK_ERROR_INCOMPATIBLE_DRIVER). A directly loaded libMoltenVK.dylib does NOT
advertise it, and requesting it there fails with VK_ERROR_EXTENSION_NOT_PRESENT.
Probing instead of hardcoding keeps one code path correct for both, and is a
no-op on native Windows/Linux drivers.

The inventory is complete or the start fails: a failed or still-changing list
must not read as "absent", which would hide a portability ICD.

VK_KHR_portability_subset, the device half, must be enabled whenever the device
advertises it (VUID-VkDeviceCreateInfo-pProperties-04451), and must NOT be
requested when it does not -- MoltenVK's advertiseExtensions configuration can
suppress it. Admission reads it from the same complete device-extension list it
checks the swapchain extension in (vkDeviceSelection_t::hasPortabilitySubset).
====================
*/
static bool VK_Device_FindInstanceExtensions( const char *layer, const char *const *names, uint32_t count, bool *found ) {
	const VkResult result = VK_FindInstanceExtensions( vkEnumerateInstanceExtensionProperties, layer, names, count, found );
	if ( result != VK_SUCCESS && layer == NULL ) {
		common->Warning( "Vulkan: instance-extension enumeration failed (%d)", (int)result );
	}
	return result == VK_SUCCESS;
}

/*
====================
VK_Device_DepthFormatHasStencil
====================
*/
static bool VK_Device_DepthFormatHasStencil( VkFormat format ) {
	switch ( format ) {
		case VK_FORMAT_D16_UNORM_S8_UINT:
		case VK_FORMAT_D24_UNORM_S8_UINT:
		case VK_FORMAT_D32_SFLOAT_S8_UINT:
			return true;
		default:
			return false;
	}
}

/*
====================
VK_Device_SelectShadowDepthFormat

Shadow maps are depth attachments and sampled compare images; projected-cache
reuse also copies depth tiles to and from the live atlas. Probe that combined
usage independently from the main depth/stencil attachment so a depth-only
format remains a valid fallback. Vulkan 1.3's comparison feature bit prevents
selecting a generally sampleable format that sampler*Shadow cannot use.
Preserve candidate priority within each tier, but prefer a linearly filterable
format before accepting the nearest-filter fallback.

Nothing reads a shadow map's stencil (VK_ShadowMap_UseStencilAttachment), so
a device without packed 24-bit depth (AMD, Apple) takes plain 32-bit float
depth before the stencil-carrying form of it: the same depth values in half
the memory, four bytes a texel instead of eight, which also restores the
point cache's full slot count under r_shadowMapPointCacheMegs.
====================
*/
static idCVar r_vkShadowDepthFormatTest( "r_vkShadowDepthFormatTest", "0", CVAR_RENDERER | CVAR_INTEGER,
	"qualification drill: 1 = choose the shadow depth format as a device without packed 24-bit depth does "
	"(AMD, Apple), 2 = that device's former stencil-carrying choice. Applies when the device is created.",
	0, 2, idCmdSystem::ArgCompletion_Integer<0,2> );

static void VK_Device_SelectShadowDepthFormat( void ) {
	vkCtx.shadowDepthFormat = VK_FORMAT_UNDEFINED;
	vkCtx.shadowDepthHasStencil = false;
	vkCtx.shadowDepthFilterLinear = false;

	static const VkFormat candidates[] = {
		VK_FORMAT_D24_UNORM_S8_UINT,
		VK_FORMAT_D32_SFLOAT,
		VK_FORMAT_D32_SFLOAT_S8_UINT,
		VK_FORMAT_X8_D24_UNORM_PACK32,
		VK_FORMAT_D16_UNORM,
		VK_FORMAT_D16_UNORM_S8_UINT
	};
	const int formatTest = r_vkShadowDepthFormatTest.GetInteger();
	const VkFormatFeatureFlags2 requiredFeatures =
			VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT |
			VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |
			VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT |
			VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT |
			VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT;
	VkFormat nearestFallback = VK_FORMAT_UNDEFINED;
	bool nearestFallbackHasStencil = false;

	for ( int i = 0; i < (int)( sizeof( candidates ) / sizeof( candidates[ 0 ] ) ); i++ ) {
		// The drill hides what such a device lacks; 2 also hides the format
		// it now prefers, which leaves its former choice.
		if ( formatTest != 0 && ( candidates[ i ] == VK_FORMAT_D24_UNORM_S8_UINT
				|| candidates[ i ] == VK_FORMAT_X8_D24_UNORM_PACK32
				|| ( formatTest == 2 && candidates[ i ] == VK_FORMAT_D32_SFLOAT ) ) ) {
			continue;
		}
		VkFormatProperties3 props3;
		memset( &props3, 0, sizeof( props3 ) );
		props3.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3;
		VkFormatProperties2 props2;
		memset( &props2, 0, sizeof( props2 ) );
		props2.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
		props2.pNext = &props3;
		vkGetPhysicalDeviceFormatProperties2( vkCtx.physicalDevice, candidates[ i ], &props2 );

		// VkFormatProperties3 is core 1.3 and every conformant implementation at
		// this renderer's API floor populates it (MoltenVK included, since 1.2.7).
		// If one ever leaves it zeroed, fall back to the 1.0 flags rather than
		// silently rejecting every candidate and disabling shadows: the depth
		// comparison bit has no 1.0 equivalent, so it is approximated by the
		// sampled-image + depth-attachment pair that implies it in practice.
		VkFormatFeatureFlags2 optimalFeatures = props3.optimalTilingFeatures;
		if ( optimalFeatures == 0 ) {
			const VkFormatFeatureFlags legacy = props2.formatProperties.optimalTilingFeatures;
			optimalFeatures = (VkFormatFeatureFlags2)legacy;
			const VkFormatFeatureFlags legacyCompareProxy =
					VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
			if ( ( legacy & legacyCompareProxy ) == legacyCompareProxy ) {
				optimalFeatures |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT;
			}
		}

		if ( ( optimalFeatures & requiredFeatures ) != requiredFeatures ) {
			continue;
		}

		const bool linearFilter =
				( optimalFeatures & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT ) != 0;
		if ( !linearFilter ) {
			if ( nearestFallback == VK_FORMAT_UNDEFINED ) {
				nearestFallback = candidates[ i ];
				nearestFallbackHasStencil = VK_Device_DepthFormatHasStencil( candidates[ i ] );
			}
			continue;
		}

		vkCtx.shadowDepthFormat = candidates[ i ];
		vkCtx.shadowDepthHasStencil = VK_Device_DepthFormatHasStencil( candidates[ i ] );
		vkCtx.shadowDepthFilterLinear = true;
		break;
	}

	if ( vkCtx.shadowDepthFormat == VK_FORMAT_UNDEFINED && nearestFallback != VK_FORMAT_UNDEFINED ) {
		vkCtx.shadowDepthFormat = nearestFallback;
		vkCtx.shadowDepthHasStencil = nearestFallbackHasStencil;
	}

	if ( vkCtx.shadowDepthFormat == VK_FORMAT_UNDEFINED ) {
		common->Warning( "Vulkan: no attachment+sampled+transfer compare-capable depth format available; shadow maps disabled" );
		return;
	}

	common->Printf( "Vulkan: shadow depth format=%d, compare filtering=%s\n",
			(int)vkCtx.shadowDepthFormat, vkCtx.shadowDepthFilterLinear ? "linear" : "nearest" );
}

// Swapchain images r_vkPresentationFailureTest 3 holds, one acquisition fence
// each. They return to the presentation engine with their swapchain.
static VkFence vkWithheldImageFences[ VK_MAX_SWAPCHAIN_IMAGES ];
static uint32_t vkNumWithheldImages = 0;

static void VK_Device_ReleaseWithheldImages( void ) {
	for ( uint32_t i = 0; i < vkNumWithheldImages; i++ ) {
		// Each fence signals once the engine has finished with its image.
		(void)vkWaitForFences( vkCtx.device, 1, &vkWithheldImageFences[ i ], VK_TRUE, 1000000000ull );
		vkDestroyFence( vkCtx.device, vkWithheldImageFences[ i ], NULL );
		vkWithheldImageFences[ i ] = VK_NULL_HANDLE;
	}
	vkNumWithheldImages = 0;
}

/*
====================
VK_Device_DestroySwapchainObjects
====================
*/
static void VK_Device_DestroySwapchainObjects( void ) {
	VK_PresentTiming_Quiesce();
	VK_LowLatency_OnSwapchainDestroy();
	VK_Device_ReleaseWithheldImages();
	for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
		if ( vkCtx.offscreenViews[ i ] != VK_NULL_HANDLE ) {
			vkDestroyImageView( vkCtx.device, vkCtx.offscreenViews[ i ], NULL );
			vkCtx.offscreenViews[ i ] = VK_NULL_HANDLE;
		}
		if ( vkCtx.offscreenImages[ i ] != VK_NULL_HANDLE ) {
			vmaDestroyImage( vkCtx.allocator, vkCtx.offscreenImages[ i ], vkCtx.offscreenAllocations[ i ] );
			vkCtx.offscreenImages[ i ] = VK_NULL_HANDLE;
			vkCtx.offscreenAllocations[ i ] = NULL;
		}
	}
	vkCtx.offscreenFrames = false;
	for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
		if ( vkCtx.compositionViews[ i ] != VK_NULL_HANDLE ) {
			vkDestroyImageView( vkCtx.device, vkCtx.compositionViews[ i ], NULL );
			vkCtx.compositionViews[ i ] = VK_NULL_HANDLE;
		}
		if ( vkCtx.compositionImages[ i ] != VK_NULL_HANDLE ) {
			vmaDestroyImage( vkCtx.allocator, vkCtx.compositionImages[ i ], vkCtx.compositionAllocations[ i ] );
			vkCtx.compositionImages[ i ] = VK_NULL_HANDLE;
			vkCtx.compositionAllocations[ i ] = NULL;
		}
		if ( vkCtx.hdrProbeViews[ i ] != VK_NULL_HANDLE ) {
			vkDestroyImageView( vkCtx.device, vkCtx.hdrProbeViews[ i ], NULL );
			vkCtx.hdrProbeViews[ i ] = VK_NULL_HANDLE;
		}
		if ( vkCtx.hdrProbeImages[ i ] != VK_NULL_HANDLE ) {
			vmaDestroyImage( vkCtx.allocator, vkCtx.hdrProbeImages[ i ], vkCtx.hdrProbeAllocations[ i ] );
			vkCtx.hdrProbeImages[ i ] = VK_NULL_HANDLE;
			vkCtx.hdrProbeAllocations[ i ] = NULL;
		}
	}
	vkCtx.hdrOutput = false;
	for ( uint32_t i = 0; i < vkCtx.swapchainImageCount; i++ ) {
		if ( vkCtx.swapchainViews[ i ] != VK_NULL_HANDLE ) {
			vkDestroyImageView( vkCtx.device, vkCtx.swapchainViews[ i ], NULL );
			vkCtx.swapchainViews[ i ] = VK_NULL_HANDLE;
		}
		if ( vkCtx.renderFinishedSemaphores[ i ] != VK_NULL_HANDLE ) {
			vkDestroySemaphore( vkCtx.device, vkCtx.renderFinishedSemaphores[ i ], NULL );
			vkCtx.renderFinishedSemaphores[ i ] = VK_NULL_HANDLE;
		}
	}
	if ( vkCtx.swapchain != VK_NULL_HANDLE ) {
		vkDestroySwapchainKHR( vkCtx.device, vkCtx.swapchain, NULL );
		vkCtx.swapchain = VK_NULL_HANDLE;
	}
	vkCtx.swapchainImageCount = 0;
	vkCtx.swapchainTransferSrc = false;
	vkCtx.swapchainTransferDst = false;
	vkCtx.suboptimalUnchangedCheckMs = 0;

	for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
		if ( vkCtx.depthViews[ i ] != VK_NULL_HANDLE ) {
			vkDestroyImageView( vkCtx.device, vkCtx.depthViews[ i ], NULL );
			vkCtx.depthViews[ i ] = VK_NULL_HANDLE;
		}
		if ( vkCtx.depthImages[ i ] != VK_NULL_HANDLE ) {
			vmaDestroyImage( vkCtx.allocator, vkCtx.depthImages[ i ], vkCtx.depthAllocations[ i ] );
			vkCtx.depthImages[ i ] = VK_NULL_HANDLE;
			vkCtx.depthAllocations[ i ] = NULL;
		}
	}
}

/*
====================
VK_Device_CreateDepthImages

Per-frame-slot depth/stencil attachments sized to the swapchain. Stencil is
carried now so the Phase G stencil-shadow work needs no format churn.
====================
*/
static bool VK_Device_CreateDepthImages( void ) {
	// The format and its copy support are probed together, once per device
	// (VK_Device_Init clears both); swapchain recreation keeps them.
	if ( vkCtx.depthFormat == VK_FORMAT_UNDEFINED ) {
		vkCtx.depthTransferSrc = false;
		const VkFormat candidates[ 2 ] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT };
		for ( int i = 0; i < 2; i++ ) {
			VkFormatProperties props;
			vkGetPhysicalDeviceFormatProperties( vkCtx.physicalDevice, candidates[ i ], &props );
			if ( ( props.optimalTilingFeatures & ( VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT ) )
					== ( VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT ) ) {
				vkCtx.depthFormat = candidates[ i ];
				vkCtx.depthTransferSrc = true;
				break;
			}
		}
		if ( vkCtx.depthFormat == VK_FORMAT_UNDEFINED ) {
			for ( int i = 0; i < 2; i++ ) {
				VkFormatProperties props;
				vkGetPhysicalDeviceFormatProperties( vkCtx.physicalDevice, candidates[ i ], &props );
				if ( props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT ) {
					vkCtx.depthFormat = candidates[ i ];
					vkCtx.depthTransferSrc = ( props.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT ) != 0;
					break;
				}
			}
		}
		if ( vkCtx.depthFormat == VK_FORMAT_UNDEFINED ) {
			common->Warning( "Vulkan: no depth/stencil attachment format available" );
			return false;
		}
	}

	for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
		VkImageCreateInfo ici;
		memset( &ici, 0, sizeof( ici ) );
		ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
		ici.imageType = VK_IMAGE_TYPE_2D;
		ici.format = vkCtx.depthFormat;
		ici.extent.width = vkCtx.swapchainExtent.width;
		ici.extent.height = vkCtx.swapchainExtent.height;
		ici.extent.depth = 1;
		ici.mipLevels = 1;
		ici.arrayLayers = 1;
		ici.samples = VK_SAMPLE_COUNT_1_BIT;
		ici.tiling = VK_IMAGE_TILING_OPTIMAL;
		ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
			| ( vkCtx.depthTransferSrc ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0 );

		VmaAllocationCreateInfo vaci;
		memset( &vaci, 0, sizeof( vaci ) );
		vaci.usage = VMA_MEMORY_USAGE_AUTO;

		if ( vmaCreateImage( vkCtx.allocator, &ici, &vaci, &vkCtx.depthImages[ i ],
				&vkCtx.depthAllocations[ i ], NULL ) != VK_SUCCESS ) {
			common->Warning( "Vulkan: depth image creation failed (%ux%u)",
					vkCtx.swapchainExtent.width, vkCtx.swapchainExtent.height );
			return false;
		}

		VkImageViewCreateInfo ivci;
		memset( &ivci, 0, sizeof( ivci ) );
		ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		ivci.image = vkCtx.depthImages[ i ];
		ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		ivci.format = vkCtx.depthFormat;
		ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
		ivci.subresourceRange.levelCount = 1;
		ivci.subresourceRange.layerCount = 1;
		if ( vkCreateImageView( vkCtx.device, &ivci, NULL, &vkCtx.depthViews[ i ] ) != VK_SUCCESS ) {
			common->Warning( "Vulkan: depth image view creation failed" );
			return false;
		}
		if ( vkCtx.debugUtilsEnabled ) {
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_IMAGE, (uint64_t)vkCtx.depthImages[ i ], va( "vk.depthImage[%d]", i ) );
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_IMAGE_VIEW, (uint64_t)vkCtx.depthViews[ i ], va( "vk.depthView[%d]", i ) );
		}
	}
	return true;
}

/*
====================
VK_Device_CreateOffscreenImages

A hidden window's per-frame-slot color images (vkDeviceContext_t::
offscreenFrames), standing in for swapchain images with the same format,
extent and usage. One per slot, like the depth images, so a frame never writes
an image the previous frame may still be rendering.
====================
*/
static bool VK_Device_CreateOffscreenImages( void ) {
	for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
		VkImageCreateInfo ici;
		memset( &ici, 0, sizeof( ici ) );
		ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
		ici.imageType = VK_IMAGE_TYPE_2D;
		ici.format = vkCtx.swapchainFormat;
		ici.extent.width = vkCtx.swapchainExtent.width;
		ici.extent.height = vkCtx.swapchainExtent.height;
		ici.extent.depth = 1;
		ici.mipLevels = 1;
		ici.arrayLayers = 1;
		ici.samples = VK_SAMPLE_COUNT_1_BIT;
		ici.tiling = VK_IMAGE_TILING_OPTIMAL;
		ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

		VmaAllocationCreateInfo vaci;
		memset( &vaci, 0, sizeof( vaci ) );
		vaci.usage = VMA_MEMORY_USAGE_AUTO;

		if ( vmaCreateImage( vkCtx.allocator, &ici, &vaci, &vkCtx.offscreenImages[ i ],
				&vkCtx.offscreenAllocations[ i ], NULL ) != VK_SUCCESS ) {
			common->Warning( "Vulkan: hidden-window frame image creation failed (%ux%u)",
					vkCtx.swapchainExtent.width, vkCtx.swapchainExtent.height );
			return false;
		}

		VkImageViewCreateInfo ivci;
		memset( &ivci, 0, sizeof( ivci ) );
		ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		ivci.image = vkCtx.offscreenImages[ i ];
		ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		ivci.format = vkCtx.swapchainFormat;
		ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		ivci.subresourceRange.levelCount = 1;
		ivci.subresourceRange.layerCount = 1;
		if ( vkCreateImageView( vkCtx.device, &ivci, NULL, &vkCtx.offscreenViews[ i ] ) != VK_SUCCESS ) {
			common->Warning( "Vulkan: hidden-window frame image view creation failed" );
			return false;
		}
		if ( vkCtx.debugUtilsEnabled ) {
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_IMAGE, (uint64_t)vkCtx.offscreenImages[ i ], va( "vk.offscreenImage[%d]", i ) );
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_IMAGE_VIEW, (uint64_t)vkCtx.offscreenViews[ i ], va( "vk.offscreenView[%d]", i ) );
		}
	}
	return true;
}

/*
===============================================================================

	HDR display output (VK-08)

	The frame is composed exactly as for an SDR swapchain: display-referred
	values in the SDR format, HUD and menus included. With HDR output the
	composition lands in a per-slot image instead of the swapchain image, and
	the executor's output pass (VK_HDROutput_Encode, vk_GuiExecutor.cpp) writes
	the presented image from it: SDR white at the paper-white level, tone-mapped
	scene highlights above it, encoded as HDR10 or scRGB. Nothing upstream of
	that pass changes, so r_hdrOutput 0 presents the unchanged SDR path and
	captures, which read the composition, are the SDR presentation.

===============================================================================
*/

static const float VK_HDR_DEFAULT_PAPER_WHITE_NITS = 200.0f;
static const float VK_HDR_DEFAULT_PEAK_NITS = 1000.0f;

// The surface listed an HDR format and the device could not provide the
// swapchain or its composition images. The request then presents SDR, with
// this reason, until it changes; vkHDRRetrySDR asks VK_Device_CreateSwapchain
// for the one immediate SDR attempt that keeps a start or a frame from failing.
static const char *vkHDRRefused = NULL;
static bool vkHDRRetrySDR = false;
// Diagnostic, off during normal rendering: 1 fails the composition images of an
// HDR swapchain, the way an allocation failure would.
static idCVar r_vkHDROutputFailure( "r_vkHDROutputFailure", "0", CVAR_RENDERER | CVAR_INTEGER,
	"fault injection for HDR output: 1 = the composition images of an HDR swapchain cannot be created, so output falls back to SDR", 0, 1 );

static bool VK_Device_QueryDisplayHDR( renderDisplayHDRState_t &state ) {
	memset( &state, 0, sizeof( state ) );
	return vkWindowServices != NULL && vkWindowServices->QueryDisplayHDRState != NULL
		&& vkWindowServices->QueryDisplayHDRState( &state );
}

// One image per frame slot in the given format, for the composition (the SDR
// format, sampled by the output pass) or the hidden window's stand-in for the
// presented image.
static bool VK_Device_CreateOutputImages( VkFormat format, VkImage *images, VkImageView *views,
		VmaAllocation *allocations ) {
	for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
		VkImageCreateInfo ici;
		memset( &ici, 0, sizeof( ici ) );
		ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
		ici.imageType = VK_IMAGE_TYPE_2D;
		ici.format = format;
		ici.extent.width = vkCtx.swapchainExtent.width;
		ici.extent.height = vkCtx.swapchainExtent.height;
		ici.extent.depth = 1;
		ici.mipLevels = 1;
		ici.arrayLayers = 1;
		ici.samples = VK_SAMPLE_COUNT_1_BIT;
		ici.tiling = VK_IMAGE_TILING_OPTIMAL;
		ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
			| VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

		VmaAllocationCreateInfo vaci;
		memset( &vaci, 0, sizeof( vaci ) );
		vaci.usage = VMA_MEMORY_USAGE_AUTO;
		if ( vmaCreateImage( vkCtx.allocator, &ici, &vaci, &images[ i ], &allocations[ i ], NULL ) != VK_SUCCESS ) {
			return false;
		}

		VkImageViewCreateInfo ivci;
		memset( &ivci, 0, sizeof( ivci ) );
		ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		ivci.image = images[ i ];
		ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		ivci.format = format;
		ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		ivci.subresourceRange.levelCount = 1;
		ivci.subresourceRange.layerCount = 1;
		if ( vkCreateImageView( vkCtx.device, &ivci, NULL, &views[ i ] ) != VK_SUCCESS ) {
			return false;
		}
		if ( vkCtx.debugUtilsEnabled ) {
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_IMAGE, (uint64_t)images[ i ], va( "vk.hdrOutputImage[%d]", i ) );
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_IMAGE_VIEW, (uint64_t)views[ i ], va( "vk.hdrOutputView[%d]", i ) );
		}
	}
	return true;
}

/*
====================
VK_Device_SelectHDROutput

Decides what the next swapchain presents and records why. False keeps the SDR
swapchain: the request is off, the surface lists no HDR colour space, the
display is not in HDR mode (automatic), or VR owns the device, whose headset
and mirror are SDR.
====================
*/
static bool VK_Device_SelectHDROutput( VkSurfaceFormatKHR &present, bool offscreenFrames ) {
	if ( vkCtx.hdrRequest != r_hdrOutput.GetInteger() || vkCtx.hdrFormatRequest != r_hdrOutputFormat.GetInteger() ) {
		// a changed request is tried afresh
		vkHDRRefused = NULL;
	}
	vkCtx.hdrRequest = r_hdrOutput.GetInteger();
	vkCtx.hdrFormatRequest = r_hdrOutputFormat.GetInteger();
	vkCtx.hdrSurfaceHDR10 = vkCtx.hdrSurfaceScRGB = false;
	vkCtx.hdrStandIn = false;
	renderDisplayHDRState_t display;
	const bool displayKnown = VK_Device_QueryDisplayHDR( display );
	vkCtx.hdrDisplayGeneration = display.generation;
	vkCtx.hdrDisplayOn = displayKnown && display.hdrEnabled;
	vkCtx.hdrDisplayWhiteNits = vkCtx.hdrDisplayOn ? display.sdrWhiteLevel * 80.0f : 0.0f;
	vkCtx.hdrDisplayPeakNits = vkCtx.hdrDisplayOn && display.hdrHeadroom > 1.0f
		? display.sdrWhiteLevel * 80.0f * display.hdrHeadroom : 0.0f;

	if ( vkCtx.instanceFromVR || vkCtx.deviceFromVR ) {
		vkCtx.hdrReason = "VR presents SDR";
		return false;
	}
	if ( !vkCtx.swapchainColorspace && !( vkCtx.hdrRequest == 2 && offscreenFrames ) ) {
		vkCtx.hdrReason = "no VK_EXT_swapchain_colorspace";
		return false;
	}
	// The complete list: an HDR format beyond a fixed array must not read as absent.
	uint32_t count = 0;
	idList<VkSurfaceFormatKHR> formats;
	VkResult result = VK_INCOMPLETE;
	for ( int attempt = 0; attempt < 4 && result == VK_INCOMPLETE; attempt++ ) {
		result = vkGetPhysicalDeviceSurfaceFormatsKHR( vkCtx.physicalDevice, vkCtx.surface, &count, NULL );
		if ( result != VK_SUCCESS || count == 0 ) { break; }
		formats.SetNum( (int)count );
		result = vkGetPhysicalDeviceSurfaceFormatsKHR( vkCtx.physicalDevice, vkCtx.surface, &count, formats.Ptr() );
	}
	if ( result != VK_SUCCESS ) {
		vkCtx.hdrReason = "surface formats unavailable";
		return false;
	}
	VkSurfaceFormatKHR hdr10 = {}, scRGB = {};
	for ( int i = 0; i < (int)count; i++ ) {
		const VkSurfaceFormatKHR &format = formats[ i ];
		if ( format.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT && !vkCtx.hdrSurfaceHDR10
				&& ( format.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32
					|| format.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32 ) ) {
			hdr10 = format;
			vkCtx.hdrSurfaceHDR10 = true;
		}
		if ( format.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT && !vkCtx.hdrSurfaceScRGB
				&& format.format == VK_FORMAT_R16G16B16A16_SFLOAT ) {
			scRGB = format;
			vkCtx.hdrSurfaceScRGB = true;
		}
	}
	if ( vkCtx.hdrRequest == 0 ) {
		vkCtx.hdrReason = "off (r_hdrOutput 0)";
		return false;
	}
	// this request was already refused by the device: SDR until it changes
	if ( vkHDRRefused != NULL ) {
		vkCtx.hdrReason = vkHDRRefused;
		return false;
	}
	const bool wantHDR10 = vkCtx.hdrFormatRequest != 2 && vkCtx.hdrSurfaceHDR10;
	const bool wantScRGB = vkCtx.hdrFormatRequest != 1 && vkCtx.hdrSurfaceScRGB;
	if ( !wantHDR10 && !wantScRGB ) {
		if ( vkCtx.hdrRequest == 2 && offscreenFrames ) {
			// Nothing of a hidden window is presented: encode for the requested
			// format into the stand-in images and leave the swapchain SDR.
			if ( vkCtx.hdrFormatRequest == 2 ) {
				present.format = VK_FORMAT_R16G16B16A16_SFLOAT;
				present.colorSpace = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
			} else {
				present.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
				present.colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT;
			}
			vkCtx.hdrStandIn = true;
			vkCtx.hdrReason = "active (hidden-window stand-in: the surface offers no such colour space)";
			return true;
		}
		vkCtx.hdrReason = !vkCtx.hdrSurfaceHDR10 && !vkCtx.hdrSurfaceScRGB
			? "the surface offers no HDR colour space"
			: "the surface does not offer the requested encoding (r_hdrOutputFormat)";
		return false;
	}
	if ( vkCtx.hdrRequest == 1 && !vkCtx.hdrDisplayOn ) {
		vkCtx.hdrReason = displayKnown ? "the display is not in HDR mode" : "the display's HDR state is unknown";
		return false;
	}
	present = wantHDR10 ? hdr10 : scRGB;
	vkCtx.hdrReason = "active";
	return true;
}

bool VK_Device_HDROutputChanged( void ) {
	if ( !vkCtx.initialized || vkCtx.swapchain == VK_NULL_HANDLE ) {
		return false;
	}
	if ( r_hdrOutput.GetInteger() != vkCtx.hdrRequest || r_hdrOutputFormat.GetInteger() != vkCtx.hdrFormatRequest ) {
		return true;
	}
	// A display change matters to a request that follows the display and to the
	// levels read from it; the next swapchain reads both again.
	renderDisplayHDRState_t display;
	if ( !VK_Device_QueryDisplayHDR( display ) || display.generation == vkCtx.hdrDisplayGeneration ) {
		return false;
	}
	if ( vkCtx.hdrRequest == 0 && !vkCtx.hdrOutput ) {
		// SDR output stays SDR regardless of display HDR toggles or monitor moves;
		// refresh the cached display state in place without recreating the swapchain.
		vkCtx.hdrDisplayGeneration = display.generation;
		vkCtx.hdrDisplayOn = display.hdrEnabled;
		vkCtx.hdrDisplayWhiteNits = vkCtx.hdrDisplayOn ? display.sdrWhiteLevel * 80.0f : 0.0f;
		vkCtx.hdrDisplayPeakNits = vkCtx.hdrDisplayOn && display.hdrHeadroom > 1.0f
			? display.sdrWhiteLevel * 80.0f * display.hdrHeadroom : 0.0f;
		return false;
	}
	return true;
}

void VK_Device_HDROutputLevels( float &paperWhiteNits, float &peakNits ) {
	const float paperSetting = r_hdrOutputPaperWhite.GetFloat();
	const float peakSetting = r_hdrOutputPeak.GetFloat();
	paperWhiteNits = paperSetting > 0.0f ? paperSetting
		: vkCtx.hdrDisplayWhiteNits > 0.0f ? vkCtx.hdrDisplayWhiteNits : VK_HDR_DEFAULT_PAPER_WHITE_NITS;
	paperWhiteNits = idMath::ClampFloat( 40.0f, 1000.0f, paperWhiteNits );
	peakNits = peakSetting > 0.0f ? peakSetting
		: vkCtx.hdrDisplayPeakNits > 0.0f ? vkCtx.hdrDisplayPeakNits : VK_HDR_DEFAULT_PEAK_NITS;
	// A peak below SDR white leaves no range above it; the output is then SDR
	// white at the display's peak.
	peakNits = idMath::ClampFloat( paperWhiteNits, 10000.0f, peakNits );
}

static const char *VK_Device_HDREncodingName( void ) {
	if ( !vkCtx.hdrOutput ) { return "SDR"; }
	return vkCtx.presentColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT ? "HDR10" : "scRGB";
}

void VK_Device_UpdateHDRMetadata( void ) {
	if ( !vkCtx.hdrOutput || vkCtx.hdrStandIn || !vkCtx.hdrMetadata || vkSetHdrMetadataEXT == NULL
			|| vkCtx.swapchain == VK_NULL_HANDLE ) {
		return;
	}
	float paperWhite, peak;
	VK_Device_HDROutputLevels( paperWhite, peak );
	if ( idMath::Fabs( peak - vkCtx.hdrMetadataPeakNits ) < 0.5f
			&& idMath::Fabs( paperWhite - vkCtx.hdrMetadataPaperWhiteNits ) < 0.5f ) {
		return;
	}
	// Rec. 2020 primaries and D65 for HDR10, Rec. 709 for scRGB; the levels
	// are what the output pass never exceeds.
	const bool hdr10 = vkCtx.presentColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
	VkHdrMetadataEXT metadata;
	memset( &metadata, 0, sizeof( metadata ) );
	metadata.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
	metadata.displayPrimaryRed.x = hdr10 ? 0.708f : 0.640f;
	metadata.displayPrimaryRed.y = hdr10 ? 0.292f : 0.330f;
	metadata.displayPrimaryGreen.x = hdr10 ? 0.170f : 0.300f;
	metadata.displayPrimaryGreen.y = hdr10 ? 0.797f : 0.600f;
	metadata.displayPrimaryBlue.x = hdr10 ? 0.131f : 0.150f;
	metadata.displayPrimaryBlue.y = hdr10 ? 0.046f : 0.060f;
	metadata.whitePoint.x = 0.3127f;
	metadata.whitePoint.y = 0.3290f;
	metadata.maxLuminance = peak;
	metadata.minLuminance = 0.0f;
	metadata.maxContentLightLevel = peak;
	metadata.maxFrameAverageLightLevel = paperWhite;
	{
		vkSwapchainUseLock_t swapLock;
		vkSetHdrMetadataEXT( vkCtx.device, 1, &vkCtx.swapchain, &metadata );
	}
	vkCtx.hdrMetadataPeakNits = peak;
	vkCtx.hdrMetadataPaperWhiteNits = paperWhite;
}

void VK_Device_PrintHDROutputInfo( void ) {
	float paperWhite, peak;
	VK_Device_HDROutputLevels( paperWhite, peak );
	common->Printf( "Vulkan HDR output: requested=%d active=%d encoding=%s reason=%s format=%d colorSpace=%d surfaceHDR10=%d surfaceScRGB=%d displayHDR=%d standIn=%d\n",
		r_hdrOutput.GetInteger(), vkCtx.hdrOutput ? 1 : 0, VK_Device_HDREncodingName(),
		vkCtx.hdrReason != NULL ? vkCtx.hdrReason : "no swapchain",
		(int)vkCtx.presentFormat, (int)vkCtx.presentColorSpace,
		vkCtx.hdrSurfaceHDR10 ? 1 : 0, vkCtx.hdrSurfaceScRGB ? 1 : 0, vkCtx.hdrDisplayOn ? 1 : 0,
		vkCtx.hdrStandIn ? 1 : 0 );
	common->Printf( "Vulkan HDR output levels: paperWhite=%.0f nits (%s) peak=%.0f nits (%s) displayWhite=%.0f displayPeak=%.0f metadata=%d\n",
		paperWhite, r_hdrOutputPaperWhite.GetFloat() > 0.0f ? "setting" : vkCtx.hdrDisplayWhiteNits > 0.0f ? "display" : "default",
		peak, r_hdrOutputPeak.GetFloat() > 0.0f ? "setting" : vkCtx.hdrDisplayPeakNits > 0.0f ? "display" : "default",
		vkCtx.hdrDisplayWhiteNits, vkCtx.hdrDisplayPeakNits, vkCtx.hdrMetadata ? 1 : 0 );
}

// The window's visibility comes from the request that placed it: a strict
// restart's own request, otherwise r_hiddenWindow, which window creation and
// every vid_restart hand to the window services. The window itself is
// created hidden and only shown afterwards, so its flags cannot tell.
static bool VK_Device_WindowHidden( void ) {
	if ( R_IsRecoverableRendererRestart() ) {
		const auto *request = R_GetRecoverableWindowRequest();
		if ( request != NULL ) return request->parms.hiddenWindow;
	}
	return r_hiddenWindow.GetBool();
}

/*
====================
VK_Device_CreateSwapchain
====================
*/
static bool VK_Device_SelectPresentMode( int requestedInterval, bool strict, VkPresentModeKHR &selected ) {
	VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
	if ( requestedInterval == 0 || requestedInterval == -1 ) {
		// The complete list, never a truncated or partial one: a mode beyond a
		// fixed array must not read as unsupported.
		uint32_t modes = 0;
		const VkResult modeResult = VK_QuerySurfacePresentModes( vkGetPhysicalDeviceSurfacePresentModesKHR,
				vkCtx.physicalDevice, vkCtx.surface, modes );
		if ( modeResult != VK_SUCCESS ) { R_DisplayPresentationFailed( RDP_RECREATE_FAILED, (int32_t)modeResult ); return false; }
		const auto supported = [modes]( VkPresentModeKHR mode ) { return ( modes & ( 1u << (uint32_t)mode ) ) != 0; };
		if ( requestedInterval == -1 ) {
			if ( supported( VK_PRESENT_MODE_FIFO_RELAXED_KHR ) ) presentMode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
		} else if ( supported( VK_PRESENT_MODE_IMMEDIATE_KHR ) ) {
			presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
		} else if ( supported( VK_PRESENT_MODE_MAILBOX_KHR ) ) {
			presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
		}
	}
	if ( strict && requestedInterval != 1 && presentMode == VK_PRESENT_MODE_FIFO_KHR ) {
		common->Warning( "Vulkan: requested swap interval %d has no supported present mode", requestedInterval );
		return false;
	}
	selected = presentMode;
	return true;
}

static bool VK_Device_CreateSwapchainOnce( void );

// An HDR swapchain the device refuses must not cost the frame, or the start:
// the same call then creates the SDR swapchain.
static bool VK_Device_CreateSwapchain( void ) {
	vkHDRRetrySDR = false;
	if ( VK_Device_CreateSwapchainOnce() ) {
		return true;
	}
	if ( !vkHDRRetrySDR ) {
		return false;
	}
	vkHDRRetrySDR = false;
	common->Warning( "Vulkan: HDR output is unavailable (%s); presenting SDR", vkHDRRefused );
	return VK_Device_CreateSwapchainOnce();
}

static bool VK_Device_CreateSwapchainOnce( void ) {
	VkSurfaceCapabilitiesKHR caps;
	const VkResult capsResult = vkGetPhysicalDeviceSurfaceCapabilitiesKHR( vkCtx.physicalDevice, vkCtx.surface, &caps );
	if ( capsResult != VK_SUCCESS ) {
		common->Warning( "Vulkan: vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed (%d)", (int)capsResult );
		if ( capsResult == VK_ERROR_SURFACE_LOST_KHR ) {
			vkCtx.surfaceLost = true;
		}
		return false;
	}

	// The legacy renderer already produces display-coded SDR values.  Use a
	// non-sRGB UNORM attachment with the standard nonlinear presentation colour
	// space so attachment writes do not encode those values a second time.
	VkSurfaceFormatKHR chosen = {};
	const VkResult formatResult = VK_SelectSurfaceFormat( vkGetPhysicalDeviceSurfaceFormatsKHR,
			vkCtx.physicalDevice, vkCtx.surface, chosen );
	if ( formatResult != VK_SUCCESS ) {
		if ( formatResult == VK_ERROR_FORMAT_NOT_SUPPORTED ) {
			common->Warning( "Vulkan: surface has no compatible legacy SDR UNORM + SRGB_NONLINEAR format" );
		} else {
			common->Warning( "Vulkan: surface-format enumeration failed (%d)", (int)formatResult );
		}
		return false;
	}
	// What is presented: the SDR format above, or an HDR format the output pass
	// encodes into while frames keep composing in the SDR format.
	// A hidden window's frames never reach the presentation engine
	// (vkDeviceContext_t::offscreenFrames).
	const bool offscreenFrames = VK_Device_WindowHidden() && !r_vkHiddenWindowPresent.GetBool();
	VkSurfaceFormatKHR present = chosen;
	const bool hdrOutput = VK_Device_SelectHDROutput( present, offscreenFrames );
	// what the swapchain itself is created with
	const VkSurfaceFormatKHR surfaceFormat = vkCtx.hdrStandIn ? chosen : present;

	// Keep the applied typed interval across resize/out-of-date recreation.
	// Legacy configuration resumes only when its source CVar value changes.
	const auto* strictRequest = R_GetRecoverableWindowRequest();
	if ( R_IsRecoverableRendererRestart() && ( strictRequest == NULL || strictRequest->swapInterval < -1 || strictRequest->swapInterval > 1 ) ) return false;
	const int requestedInterval = VK_Device_RequestedSwapInterval();
	const bool strict = R_IsRecoverableRendererRestart() || vkCtx.strictSwapInterval;
	VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
	if ( !VK_Device_SelectPresentMode( requestedInterval, strict, presentMode ) ) {
		// An explicit device request reports its unsupported interval. A typed
		// interval that a later display or surface change can no longer
		// provide must not stop every frame: present with FIFO, which every
		// surface supports. The request keeps ownership, so a later recreation
		// that finds its mode again resumes it.
		if ( R_IsRecoverableRendererRestart() || !vkCtx.strictSwapInterval ) return false;
		common->Warning( "Vulkan: swap interval %d is not available on this surface; presenting with vertical sync until it is", requestedInterval );
		presentMode = VK_PRESENT_MODE_FIFO_KHR;
	}

	VkExtent2D extent = caps.currentExtent;
	vkCtx.surfaceExtentWindowDriven = extent.width == 0xFFFFFFFFu;
	if ( extent.width == 0xFFFFFFFFu ) {
		// surface size is window-driven; poll the engine window
		renderModuleWindowInfo_t info;
		memset( &info, 0, sizeof( info ) );
		if ( vkWindowServices != NULL && vkWindowServices->RefreshNativeWindowHandles != NULL ) {
			vkWindowServices->RefreshNativeWindowHandles( &info );
		}
		extent.width = info.pixelWidth > 0 ? (uint32_t)info.pixelWidth : 640u;
		extent.height = info.pixelHeight > 0 ? (uint32_t)info.pixelHeight : 480u;
	}
	if ( extent.width < caps.minImageExtent.width ) {
		extent.width = caps.minImageExtent.width;
	}
	if ( extent.height < caps.minImageExtent.height ) {
		extent.height = caps.minImageExtent.height;
	}
	if ( caps.maxImageExtent.width > 0 && extent.width > caps.maxImageExtent.width ) {
		extent.width = caps.maxImageExtent.width;
	}
	if ( caps.maxImageExtent.height > 0 && extent.height > caps.maxImageExtent.height ) {
		extent.height = caps.maxImageExtent.height;
	}
	if ( extent.width == 0 || extent.height == 0 ) {
		// minimized window; keep the old swapchain until a real size shows up
		vkCtx.surfaceExtentZero = true;
		return false;
	}
	vkCtx.surfaceExtentZero = false;

	uint32_t imageCount = caps.minImageCount + 1;
	if ( caps.maxImageCount > 0 && imageCount > caps.maxImageCount ) {
		imageCount = caps.maxImageCount;
	}
	if ( imageCount > VK_MAX_SWAPCHAIN_IMAGES ) {
		imageCount = VK_MAX_SWAPCHAIN_IMAGES;
	}

	VkSwapchainCreateInfoKHR sci;
	memset( &sci, 0, sizeof( sci ) );
	sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
	sci.surface = vkCtx.surface;
	sci.minImageCount = imageCount;
	sci.imageFormat = surfaceFormat.format;
	sci.imageColorSpace = surfaceFormat.colorSpace;
	sci.imageExtent = extent;
	sci.imageArrayLayers = 1;
	sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	const bool transferDstSupported = ( caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT ) != 0;
	if ( transferDstSupported ) {
		sci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	}
	const bool transferSrcSupported = ( caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT ) != 0;
	if ( transferSrcSupported ) {
		sci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	}
	sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	sci.preTransform = caps.currentTransform;
	// Wayland and embedded compositors may not advertise OPAQUE; pick the first
	// supported mode in preference order to satisfy VUID-VkSwapchainCreateInfoKHR-compositeAlpha-01280.
	VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	static const VkCompositeAlphaFlagBitsKHR compositeAlphaOrder[] = {
		VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
		VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
		VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
		VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR
	};
	for ( VkCompositeAlphaFlagBitsKHR candidate : compositeAlphaOrder ) {
		if ( ( caps.supportedCompositeAlpha & candidate ) != 0 ) {
			compositeAlpha = candidate;
			break;
		}
	}
	sci.compositeAlpha = compositeAlpha;
	sci.presentMode = presentMode;
	sci.clipped = VK_TRUE;
	sci.oldSwapchain = vkCtx.swapchain;
#if defined( VK_USE_PLATFORM_WIN32_KHR )
	// Exclusive Fullscreen leaves the choice to the driver as before; every
	// other mode, a window that merely covers the display included, refuses
	// exclusive control so switching away stays instant. Read from the window
	// itself: the swapchain is rebuilt after every window-mode change.
	VkSurfaceFullScreenExclusiveInfoEXT fullScreenExclusive;
	memset( &fullScreenExclusive, 0, sizeof( fullScreenExclusive ) );
	if ( vkCtx.fullScreenExclusiveControl ) {
		renderWindowState_t windowState;
		memset( &windowState, 0, sizeof( windowState ) );
		const bool exclusiveWindow = vkWindowServices != NULL && vkWindowServices->QueryWindowState != NULL
				&& vkWindowServices->QueryWindowState( &windowState )
				&& windowState.fullscreen && !windowState.fullscreenDesktop;
		fullScreenExclusive.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT;
		fullScreenExclusive.fullScreenExclusive = exclusiveWindow
				? VK_FULL_SCREEN_EXCLUSIVE_DEFAULT_EXT : VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
		sci.pNext = &fullScreenExclusive;
	}
#endif

	const bool wantLatencySwapchain = VK_LowLatency_WantReflexSwapchain( offscreenFrames );
	VkSwapchainLatencyCreateInfoNV latencyCreateInfo;
	memset( &latencyCreateInfo, 0, sizeof( latencyCreateInfo ) );
	if ( wantLatencySwapchain ) {
		latencyCreateInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV;
		latencyCreateInfo.pNext = sci.pNext;
		latencyCreateInfo.latencyModeEnable = VK_TRUE;
		sci.pNext = &latencyCreateInfo;
	}

	VkSwapchainKHR newSwapchain = VK_NULL_HANDLE;
	// creating with oldSwapchain retires it: the present-timing waiter lets go first
	VK_PresentTiming_Quiesce();
	const VkResult res = vkCreateSwapchainKHR( vkCtx.device, &sci, NULL, &newSwapchain );
	if ( res != VK_SUCCESS ) {
		common->Warning( "Vulkan: vkCreateSwapchainKHR failed (%d)", (int)res );
		R_DisplayPresentationFailed( RDP_RECREATE_FAILED, (int32_t)res );
		// The old swapchain is retired even when the create fails, so it can
		// neither present nor be passed as oldSwapchain again. Callers only get
		// here with an idle device and no open frame; the next frame rebuilds.
		VK_Device_DestroySwapchainObjects();
		if ( res == VK_ERROR_SURFACE_LOST_KHR ) {
			vkCtx.surfaceLost = true;
		} else if ( hdrOutput && !vkCtx.hdrStandIn && res != VK_ERROR_DEVICE_LOST ) {
			vkHDRRefused = "the driver refused the HDR swapchain";
			vkHDRRetrySDR = true;
		}
		return false;
	}

	// the old swapchain (if any) is retired by the create; destroy our
	// per-image objects and the old handle
	VK_Device_DestroySwapchainObjects();
	vkCtx.swapchain = newSwapchain;
	vkCtx.swapchainFormat = chosen.format;
	vkCtx.presentFormat = present.format;
	vkCtx.presentColorSpace = present.colorSpace;
	vkCtx.hdrMetadataPeakNits = 0.0f;
	vkCtx.hdrMetadataPaperWhiteNits = 0.0f;
	vkCtx.swapchainExtent = extent;
	VK_PresentTiming_Resume( newSwapchain );
	VK_LowLatency_OnSwapchainCreated( newSwapchain, wantLatencySwapchain );
	vkCtx.presentMode = presentMode;
	vkCtx.swapchainTransferSrc = transferSrcSupported;
	vkCtx.swapchainTransferDst = transferDstSupported;
	vkCtx.suboptimalUnchangedCheckMs = 0;

	uint32_t count = 0;
	if ( vkGetSwapchainImagesKHR( vkCtx.device, vkCtx.swapchain, &count, NULL ) != VK_SUCCESS || count == 0 ) {
		common->Warning( "Vulkan: swapchain image count query failed" );
		VK_Device_DestroySwapchainObjects();
		return false;
	}
	if ( count > VK_MAX_SWAPCHAIN_IMAGES ) {
		// swapchainImages/Views/renderFinishedSemaphores are fixed arrays indexed
		// by the image index vkAcquireNextImageKHR returns, which can be any value
		// below the actual image count. An implementation that creates more than
		// requested would index them out of bounds, so fail closed rather than
		// clamp the count while the driver still owns more images.
		common->Warning( "Vulkan: swapchain created %u images, exceeding the supported maximum of %u", count,
				VK_MAX_SWAPCHAIN_IMAGES );
		VK_Device_DestroySwapchainObjects();
		return false;
	}
	if ( vkGetSwapchainImagesKHR( vkCtx.device, vkCtx.swapchain, &count, vkCtx.swapchainImages ) != VK_SUCCESS ) {
		common->Warning( "Vulkan: swapchain image retrieval failed" );
		VK_Device_DestroySwapchainObjects();
		return false;
	}
	vkCtx.swapchainImageCount = count;
	VK_Debug_SetObjectName( VK_OBJECT_TYPE_SWAPCHAIN_KHR, (uint64_t)vkCtx.swapchain, "vk.swapchain" );

	for ( uint32_t i = 0; i < count; i++ ) {
		VkImageViewCreateInfo ivci;
		memset( &ivci, 0, sizeof( ivci ) );
		ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		ivci.image = vkCtx.swapchainImages[ i ];
		ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		ivci.format = surfaceFormat.format;
		ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		ivci.subresourceRange.levelCount = 1;
		ivci.subresourceRange.layerCount = 1;
		if ( vkCreateImageView( vkCtx.device, &ivci, NULL, &vkCtx.swapchainViews[ i ] ) != VK_SUCCESS ) {
			common->Warning( "Vulkan: swapchain image view creation failed" );
			// no half-built swapchain may survive: the frame path uses the
			// per-image objects and depth images unconditionally
			VK_Device_DestroySwapchainObjects();
			return false;
		}

		VkSemaphoreCreateInfo semci;
		memset( &semci, 0, sizeof( semci ) );
		semci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		if ( vkCreateSemaphore( vkCtx.device, &semci, NULL, &vkCtx.renderFinishedSemaphores[ i ] ) != VK_SUCCESS ) {
			common->Warning( "Vulkan: render-finished semaphore creation failed" );
			VK_Device_DestroySwapchainObjects();
			return false;
		}
		if ( vkCtx.debugUtilsEnabled ) {
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_IMAGE, (uint64_t)vkCtx.swapchainImages[ i ], va( "vk.swapchainImage[%u]", i ) );
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_IMAGE_VIEW, (uint64_t)vkCtx.swapchainViews[ i ], va( "vk.swapchainView[%u]", i ) );
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)vkCtx.renderFinishedSemaphores[ i ], va( "vk.renderFinishedSem[%u]", i ) );
		}
	}

	if ( !VK_Device_CreateDepthImages() ) {
		VK_Device_DestroySwapchainObjects();
		return false;
	}
	// with HDR output the composition images take the offscreen images' place
	if ( offscreenFrames && !hdrOutput && !VK_Device_CreateOffscreenImages() ) {
		VK_Device_DestroySwapchainObjects();
		return false;
	}
	vkCtx.offscreenFrames = offscreenFrames;
	if ( hdrOutput ) {
		// Without these nothing can compose for the HDR swapchain: the creation
		// fails, and is tried again at once for SDR.
		if ( r_vkHDROutputFailure.GetInteger() == 1
				|| !VK_Device_CreateOutputImages( vkCtx.swapchainFormat, vkCtx.compositionImages,
					vkCtx.compositionViews, vkCtx.compositionAllocations )
				|| ( offscreenFrames && !VK_Device_CreateOutputImages( vkCtx.presentFormat, vkCtx.hdrProbeImages,
					vkCtx.hdrProbeViews, vkCtx.hdrProbeAllocations ) ) ) {
			common->Warning( "Vulkan: HDR output composition images could not be created (%ux%u)",
					extent.width, extent.height );
			VK_Device_DestroySwapchainObjects();
			vkHDRRefused = "the composition images could not be created";
			vkHDRRetrySDR = true;
			return false;
		}
		vkCtx.compositionGeneration++;
		vkCtx.hdrOutput = true;
		VK_Device_UpdateHDRMetadata();
	}

	common->Printf( "Vulkan: created swapchain %ux%u format=%d colorSpace=%d images=%u presentMode=%d\n",
			extent.width, extent.height, (int)surfaceFormat.format, (int)surfaceFormat.colorSpace,
			count, (int)presentMode );
	{
		float paperWhite, peak;
		VK_Device_HDROutputLevels( paperWhite, peak );
		if ( hdrOutput ) {
			common->Printf( "Vulkan: HDR output %s, SDR white %.0f nits, peak %.0f nits\n",
					VK_Device_HDREncodingName(), paperWhite, peak );
		} else if ( vkCtx.hdrRequest != 0 ) {
			common->Printf( "Vulkan: HDR output requested but presenting SDR: %s\n", vkCtx.hdrReason );
		}
	}
	if ( offscreenFrames ) {
		common->Printf( "Vulkan: hidden window renders offscreen and does not present (r_vkHiddenWindowPresent 0)\n" );
	}
	if ( !vkCtx.swapchainTransferSrc ) {
		common->Warning( "Vulkan: swapchain does not support transfer-source captures; screenshots and backbuffer feedback are unavailable" );
	}
	// Acquire/present recreation after a live resize happens inside the
	// executor; the front end sizes its views from glConfig, so publish the
	// new drawable size here for every recreation path.
	glConfig.vidWidth = (int)extent.width;
	glConfig.vidHeight = (int)extent.height;
	// a VR frame restores the window's extent when it finishes: keep that current
	R_VR_PublishWindowSize( (int)extent.width, (int)extent.height );
	const int actualInterval = presentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? -1 :
		presentMode == VK_PRESENT_MODE_FIFO_KHR ? 1 : 0;
	VK_Device_RecordSwapInterval( requestedInterval );
	R_DisplayPresentationParameters( 0, actualInterval, (int32_t)presentMode,
		RDP_PARAMETER_SAMPLES | RDP_PARAMETER_SWAP_INTERVAL | RDP_PARAMETER_PRESENT_MODE );
	return true;
}

/*
====================
VK_Device_CountDrawIndexed
====================
*/
void VK_Device_CountDrawIndexed( int indexCount, int vertexCount ) {
	backEnd.pc.c_drawElements++;
	backEnd.pc.c_drawIndexes += indexCount;
	backEnd.pc.c_drawVertexes += vertexCount;
}

uint32_t VK_Device_DrawIndexCount( int numIndexes ) {
	return static_cast<uint32_t>( r_singleTriangle.GetBool() && numIndexes > 3 ? 3 : numIndexes );
}

/*
====================
VK_Device_PrintMemoryInfo

gfxInfo and rendererVulkanMemoryInfo: VMA's view of every memory heap, the
usage against the driver's budget plus the live allocation count and bytes.
A long session that keeps growing allocations is leaking GPU resources.
====================
*/
void VK_Device_PrintMemoryInfo( void ) {
	if ( vkCtx.allocator == VK_NULL_HANDLE ) {
		common->Printf( "Vulkan memory: unavailable (no allocator)\n" );
		return;
	}
	const VkPhysicalDeviceMemoryProperties *properties = NULL;
	vmaGetMemoryProperties( vkCtx.allocator, &properties );
	if ( properties == NULL ) {
		return;
	}
	VmaBudget budgets[ VK_MAX_MEMORY_HEAPS ];
	memset( budgets, 0, sizeof( budgets ) );
	vmaGetHeapBudgets( vkCtx.allocator, budgets );
	const double mib = 1.0 / ( 1024.0 * 1024.0 );
	for ( uint32_t heap = 0 ; heap < properties->memoryHeapCount && heap < VK_MAX_MEMORY_HEAPS ; heap++ ) {
		const VmaBudget &budget = budgets[ heap ];
		common->Printf( "Vulkan memory: heap %u %s used=%.1f MiB budget=%.1f MiB blocks=%u (%.1f MiB) allocations=%u (%.1f MiB)\n",
			heap, ( properties->memoryHeaps[ heap ].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ) != 0 ? "device-local" : "host",
			(double)budget.usage * mib, (double)budget.budget * mib,
			budget.statistics.blockCount, (double)budget.statistics.blockBytes * mib,
			budget.statistics.allocationCount, (double)budget.statistics.allocationBytes * mib );
	}
	common->Printf( "Vulkan memory: heap budgets %s\n", vkCtx.memoryBudgetEnabled
			? "from the driver (VK_EXT_memory_budget)" : "estimated as 80% of each heap" );
	extern void VK_Image_PrintTextureBudget( void );
	VK_Image_PrintTextureBudget();
	int deferredPending = 0;
	int deferredOverflow = 0;
	for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
		deferredPending += vkCtx.numDeferredDestroys[ i ] + vkDeferredDestroyOverflow[ i ].Num();
		deferredOverflow += vkDeferredDestroyOverflow[ i ].Num();
	}
	common->Printf( "Vulkan deferred destroys: pending=%d overflow=%d peakSlot=%d flushed=%llu slotCapacity=%d\n",
			deferredPending, deferredOverflow, vkDeferredDestroyPeakSlot,
			(unsigned long long)vkDeferredDestroyFlushedTotal, VK_MAX_DEFERRED_DESTROYS );
}

/*
====================
Pipeline cache

The driver keeps its compiled pipelines in an opaque blob. Without one, every
session re-compiles every pipeline the moment its material/state combination is
first drawn, which shows up as first-encounter hitching rather than as a lower
average frame rate. The blob is a disposable generated cache under fs_savepath:
it is read from the savepath only, never from a PK4, and a blob that does not
match this device is discarded rather than handed to the driver. It is written
back at shutdown and before every level load, through a staged file and an
atomic replace. Measured 2026-10-06 (Intel Xe, airdefense1 plus a full camera
sweep): the whole session creates 33 pipelines, 49 ms in total with a slowest
creation of 11 ms from an empty cache, and 4 ms in total (slowest 0.5 ms) from
a restored one, so stock content needs no background or prewarmed compilation.
====================
*/
static const char *VK_PIPELINE_CACHE_FILE = "generated/vulkan/pipeline.cache";
static const char *VK_PIPELINE_CACHE_STAGED_FILE = "generated/vulkan/pipeline.cache.partial";
// a creation this slow is a visible hitch at any refresh rate
static const uint64 VK_PIPELINE_SLOW_CREATE_US = 4000;

// VkPipelineCacheHeaderVersionOne: 32 bytes, little-endian.
static const int VK_PIPELINE_CACHE_HEADER_BYTES = 32;

static bool VK_Device_PipelineCacheBlobMatchesDevice( const byte *blob, int blobBytes ) {
	if ( blob == NULL || blobBytes < VK_PIPELINE_CACHE_HEADER_BYTES ) {
		return false;
	}
	uint32_t headerSize = 0;
	uint32_t headerVersion = 0;
	uint32_t vendorID = 0;
	uint32_t deviceID = 0;
	memcpy( &headerSize, blob + 0, sizeof( headerSize ) );
	memcpy( &headerVersion, blob + 4, sizeof( headerVersion ) );
	memcpy( &vendorID, blob + 8, sizeof( vendorID ) );
	memcpy( &deviceID, blob + 12, sizeof( deviceID ) );
	if ( headerSize != (uint32_t)VK_PIPELINE_CACHE_HEADER_BYTES ||
			headerVersion != (uint32_t)VK_PIPELINE_CACHE_HEADER_VERSION_ONE ) {
		return false;
	}
	if ( vendorID != vkCtx.deviceProperties.vendorID ||
			deviceID != vkCtx.deviceProperties.deviceID ) {
		return false;
	}
	return memcmp( blob + 16, vkCtx.deviceProperties.pipelineCacheUUID, VK_UUID_SIZE ) == 0;
}

static bool VK_Device_CreatePipelineCache( void ) {
	VkPipelineCacheCreateInfo pcci;
	memset( &pcci, 0, sizeof( pcci ) );
	pcci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;

	byte *blob = NULL;
	int blobBytes = 0;
	const char *osPath = fileSystem->RelativePathToOSPath( VK_PIPELINE_CACHE_FILE, "fs_savepath" );
	idFile *file = osPath != NULL ? fileSystem->OpenExplicitFileRead( osPath ) : NULL;
	if ( file != NULL ) {
		const int length = file->Length();
		if ( length >= VK_PIPELINE_CACHE_HEADER_BYTES && length < ( 256 << 20 ) ) {
			blob = (byte *)Mem_Alloc( length );
			if ( file->Read( blob, length ) == length ) {
				blobBytes = length;
			} else {
				Mem_Free( blob );
				blob = NULL;
			}
		}
		fileSystem->CloseFile( file );
	}

	if ( blob != NULL && !VK_Device_PipelineCacheBlobMatchesDevice( blob, blobBytes ) ) {
		// a blob from another GPU or driver build: start empty rather than hand
		// the driver data the spec does not require it to reject
		common->Printf( "Vulkan: discarding pipeline cache written by a different device/driver\n" );
		Mem_Free( blob );
		blob = NULL;
		blobBytes = 0;
	}
	if ( blob != NULL ) {
		pcci.initialDataSize = (size_t)blobBytes;
		pcci.pInitialData = blob;
	}

	const VkResult res = vkCreatePipelineCache( vkCtx.device, &pcci, NULL, &vkCtx.pipelineCache );
	if ( blob != NULL ) {
		Mem_Free( blob );
	}
	if ( res != VK_SUCCESS ) {
		// not fatal: pipeline creation accepts VK_NULL_HANDLE
		vkCtx.pipelineCache = VK_NULL_HANDLE;
		common->Warning( "Vulkan: pipeline cache creation failed (%d); pipelines will not be cached",
				static_cast<int>( res ) );
		return false;
	}
	vkCtx.pipelineCacheBytes = blobBytes > 0 ? static_cast<size_t>( blobBytes ) : 0;
	common->Printf( "Vulkan: pipeline cache %s\n", blobBytes > 0 ? "restored" : "created empty" );
	return true;
}

static void VK_Device_SavePipelineCache( void ) {
	if ( vkCtx.device == VK_NULL_HANDLE || vkCtx.pipelineCache == VK_NULL_HANDLE ) {
		return;
	}
	if ( VK_PipelineExec_ShouldBypassCache() ) {
		return;	// never pollute the shipping pipeline cache with diagnostic capture metadata
	}
	size_t blobBytes = 0;
	if ( vkGetPipelineCacheData( vkCtx.device, vkCtx.pipelineCache, &blobBytes, NULL ) != VK_SUCCESS
			|| blobBytes < (size_t)VK_PIPELINE_CACHE_HEADER_BYTES ) {
		return;
	}
	if ( blobBytes >= static_cast<size_t>( 256 << 20 ) ) {
		return;	// the loader would refuse it anyway
	}
	byte *blob = (byte *)Mem_Alloc( (int)blobBytes );
	if ( vkGetPipelineCacheData( vkCtx.device, vkCtx.pipelineCache, &blobBytes, blob ) != VK_SUCCESS ) {
		Mem_Free( blob );
		return;
	}
	// Stage, then replace atomically: the loader only checks the header, and a
	// blob truncated by a crash mid-write would reach the driver behind a
	// valid one.
	if ( fileSystem->WriteFile( VK_PIPELINE_CACHE_STAGED_FILE, blob, (int)blobBytes, "fs_savepath" )
				== (int)blobBytes
			&& fileSystem->PromoteFile( VK_PIPELINE_CACHE_STAGED_FILE, VK_PIPELINE_CACHE_FILE,
				"fs_savepath" ) ) {
		vkCtx.pipelineCacheBytes = blobBytes;
	} else {
		fileSystem->RemoveFileChecked( VK_PIPELINE_CACHE_STAGED_FILE, "fs_savepath" );
		common->Warning( "Vulkan: could not write the pipeline cache" );
	}
	Mem_Free( blob );
}

void VK_Device_RecordPipelineCreation( uint64 microseconds ) {
	vkCtx.lastPipelineCreationMs = Sys_Milliseconds();
	vkCtx.pipelineCreationsSincePersist++;
	vkCtx.pipelineCreateMicrosecondsSincePersist += microseconds;
	vkCtx.pipelineCreateMaxMicrosecondsSincePersist =
			Max( vkCtx.pipelineCreateMaxMicrosecondsSincePersist, microseconds );
	vkCtx.pipelineCreations++;
	vkCtx.pipelineCreateMicroseconds += microseconds;
	vkCtx.pipelineCreateMaxMicroseconds = Max( vkCtx.pipelineCreateMaxMicroseconds, microseconds );
	if ( microseconds >= VK_PIPELINE_SLOW_CREATE_US ) {
		vkCtx.pipelineSlowCreationsSincePersist++;
		vkCtx.pipelineSlowCreations++;
	}
}

void VK_Device_PersistPipelineCache( const char *reason ) {
	if ( vkCtx.device == VK_NULL_HANDLE || vkCtx.pipelineCache == VK_NULL_HANDLE
			|| vkCtx.pipelineCreationsSincePersist <= 0 ) {
		return;	// nothing new to keep
	}
	common->Printf( "Vulkan: %d pipelines created %s (%.1f ms total, slowest %.1f ms, %d over %.0f ms)\n",
		vkCtx.pipelineCreationsSincePersist, reason != NULL ? reason : "",
		static_cast<double>( vkCtx.pipelineCreateMicrosecondsSincePersist ) / 1000.0,
		static_cast<double>( vkCtx.pipelineCreateMaxMicrosecondsSincePersist ) / 1000.0,
		vkCtx.pipelineSlowCreationsSincePersist,
		static_cast<double>( VK_PIPELINE_SLOW_CREATE_US ) / 1000.0 );
	VK_Device_SavePipelineCache();
	vkCtx.lastPipelineCachePersistMs = Sys_Milliseconds();
	vkCtx.pipelineCreationsSincePersist = 0;
	vkCtx.pipelineCreateMicrosecondsSincePersist = 0;
	vkCtx.pipelineCreateMaxMicrosecondsSincePersist = 0;
	vkCtx.pipelineSlowCreationsSincePersist = 0;
}

/*
====================
VK_Device_CheckpointPipelineCache

The blob used to be written only at shutdown and before a level load, so a
session that was killed (how Android and iOS end an app) lost every pipeline
its last map compiled, and the next launch compiled them again mid-play. Wait
for a few quiet seconds so a burst of compiles is written once, not once per
pipeline. From openQ4-ios, which checkpointed every 600 frames on the render
thread; this runs on the main thread with the render thread joined.
====================
*/
static const int VK_PIPELINE_CACHE_QUIET_MS = 3000;
static const int VK_PIPELINE_CACHE_CHECKPOINT_MS = 30000;

void VK_Device_CheckpointPipelineCache( void ) {
	extern void VK_GuiExecutor_PollAsyncPipelineWarmup( void );
	VK_GuiExecutor_PollAsyncPipelineWarmup();
	if ( vkCtx.pipelineCreationsSincePersist <= 0 ) {
		return;
	}
	const int now = Sys_Milliseconds();
	if ( now - vkCtx.lastPipelineCreationMs < VK_PIPELINE_CACHE_QUIET_MS
			|| now - vkCtx.lastPipelineCachePersistMs < VK_PIPELINE_CACHE_CHECKPOINT_MS ) {
		return;
	}
	VK_Device_PersistPipelineCache( "since the last checkpoint" );
}

void VK_Device_PrintPipelineInfo( void ) {
	const bool cacheBypassed = VK_PipelineExec_ShouldBypassCache();
	common->Printf( "Vulkan pipelines: created=%d totalMs=%.1f maxMs=%.1f slow=%d sincePersist=%d cache=%s (%llu KiB)\n",
		vkCtx.pipelineCreations,
		static_cast<double>( vkCtx.pipelineCreateMicroseconds ) / 1000.0,
		static_cast<double>( vkCtx.pipelineCreateMaxMicroseconds ) / 1000.0,
		vkCtx.pipelineSlowCreations, vkCtx.pipelineCreationsSincePersist,
		cacheBypassed ? "bypassed (r_vkPipelineExecutableInfo)"
			: ( vkCtx.pipelineCache != VK_NULL_HANDLE ? "active" : "unavailable" ),
		static_cast<unsigned long long>( vkCtx.pipelineCacheBytes / 1024 ) );
}

static vkRecreateAccounting_t vkRecreateAccounting;
static vkRecreateReason_t vkPendingRecreateReason = VK_RECREATE_OTHER;

void VK_Device_PrintSwapchainInfo( void ) {
	const uint64_t total = VK_RecreateAccounting_LifetimeTotal( vkRecreateAccounting );
	common->Printf( "Vulkan swapchain: extent=%ux%u recreates=%llu (poll=%llu acquire=%llu presentSuboptimal=%llu presentOutOfDate=%llu swapInterval=%llu hdr=%llu lowLatency=%llu other=%llu) surfaceRecoveries=%llu lastReason=%s\n",
		vkCtx.swapchainExtent.width, vkCtx.swapchainExtent.height,
		static_cast<unsigned long long>( total ),
		static_cast<unsigned long long>( vkRecreateAccounting.lifetimeCounts[ VK_RECREATE_POLL ] ),
		static_cast<unsigned long long>( vkRecreateAccounting.lifetimeCounts[ VK_RECREATE_ACQUIRE ] ),
		static_cast<unsigned long long>( vkRecreateAccounting.lifetimeCounts[ VK_RECREATE_PRESENT_SUBOPTIMAL ] ),
		static_cast<unsigned long long>( vkRecreateAccounting.lifetimeCounts[ VK_RECREATE_PRESENT_OUT_OF_DATE ] ),
		static_cast<unsigned long long>( vkRecreateAccounting.lifetimeCounts[ VK_RECREATE_SWAP_INTERVAL ] ),
		static_cast<unsigned long long>( vkRecreateAccounting.lifetimeCounts[ VK_RECREATE_HDR_OUTPUT ] ),
		static_cast<unsigned long long>( vkRecreateAccounting.lifetimeCounts[ VK_RECREATE_LOW_LATENCY ] ),
		static_cast<unsigned long long>( vkRecreateAccounting.lifetimeCounts[ VK_RECREATE_OTHER ] ),
		static_cast<unsigned long long>( vkRecreateAccounting.surfaceRecoveries ),
		vkRecreateAccounting.hasLast ? VK_RecreateAccounting_ReasonName( vkRecreateAccounting.lastReason ) : "none" );
}

uint64_t VK_Device_TakeRecreateCounts( uint64_t outCounts[ VK_RECREATE_REASON_COUNT ] ) {
	return VK_RecreateAccounting_TakeWindow( vkRecreateAccounting, outCounts );
}

void VK_Device_WaitIdleForTiming( void ) {
	R_RenderThread_Sync( "device" );
	if ( vkCtx.initialized && vkCtx.device != VK_NULL_HANDLE && !vkCtx.presentationBlocked ) {
		const VkResult waited = vkDeviceWaitIdle( vkCtx.device );
		if ( waited != VK_SUCCESS ) {
			VK_Device_BlockPresentation( RDP_WAIT_FAILED, waited, "timing idle wait" );
		}
	}
}

// The swapchain's extent, the size every recreation publishes to glConfig.
bool VK_Device_DrawableSize( int &width, int &height ) {
	if ( !vkCtx.initialized || vkCtx.swapchainExtent.width == 0 || vkCtx.swapchainExtent.height == 0 ) {
		return false;
	}
	width = (int)vkCtx.swapchainExtent.width;
	height = (int)vkCtx.swapchainExtent.height;
	return true;
}

bool VK_Device_SurfaceExtentChanged( void ) {
	if ( !vkCtx.initialized || vkCtx.surface == VK_NULL_HANDLE ) return false;
	// Wayland surfaces report currentExtent 0xFFFFFFFF and are reconciled by the
	// swap-time window poll (VulkanWindowReconcile.h). Skip the synchronous WSI
	// capability query on every VK_SUBOPTIMAL_KHR present (e.g. fractional scaling).
	if ( vkCtx.surfaceExtentWindowDriven ) return false;
	const int nowMs = Sys_Milliseconds();
	if ( vkCtx.suboptimalUnchangedCheckMs != 0 && ( nowMs - vkCtx.suboptimalUnchangedCheckMs ) < 250 ) {
		return false;
	}
	VkSurfaceCapabilitiesKHR caps;
	if ( vkGetPhysicalDeviceSurfaceCapabilitiesKHR( vkCtx.physicalDevice, vkCtx.surface, &caps ) != VK_SUCCESS ) return true;
	if ( caps.currentExtent.width == 0xFFFFFFFFu ) {
		vkCtx.surfaceExtentWindowDriven = true;
		return false;	// window-driven; the swap-time poll owns it
	}
	const bool changed = caps.currentExtent.width != vkCtx.swapchainExtent.width
		|| caps.currentExtent.height != vkCtx.swapchainExtent.height;
	vkCtx.suboptimalUnchangedCheckMs = changed ? 0 : ( nowMs != 0 ? nowMs : 1 );
	return changed;
}

/*
====================
VK_Device_RecreateSwapchain
====================
*/
// The worker may discover out-of-date/surface-loss during acquire or present.
// Window extent queries and surface creation belong to the main thread on
// SDL/Wayland/macOS. The unfinished frame is skipped and recovery runs after
// the main thread collects it, never by waiting back on that thread.
static bool vkThreadedRecreatePending = false;

bool VK_Device_RecreateSwapchainForReason( vkRecreateReason_t reason ) {
	// Collect the worker before naming the reason: a recreate it deferred
	// then records its own reason, and neither thread overwrites the other's.
	R_RenderThread_Sync( "device" );
	vkPendingRecreateReason = reason;
	return VK_Device_RecreateSwapchain();
}

bool VK_Device_RecreateSwapchain( void ) {
	R_RenderThread_Sync( "device" );
	if ( R_RenderThread_OnRenderThread() ) {
		// the reason stays pending for VK_Device_CompleteThreadedRecovery
		vkThreadedRecreatePending = true;
		return false;
	}
	const vkRecreateReason_t reason = vkPendingRecreateReason;
	vkPendingRecreateReason = VK_RECREATE_OTHER;
	if ( !vkCtx.initialized || vkCtx.presentationBlocked ) {
		return false;
	}
	if ( vkCtx.surfaceLost ) {
		return VK_Device_RecoverSurface();
	}
	// A minimized window keeps reporting a zero extent. Check that cheaply
	// before idling the device; each frame (and each view) would otherwise
	// repeat a full device wait for nothing.
	if ( vkCtx.surfaceExtentZero ) {
		VkSurfaceCapabilitiesKHR caps;
		if ( vkGetPhysicalDeviceSurfaceCapabilitiesKHR( vkCtx.physicalDevice, vkCtx.surface, &caps ) == VK_SUCCESS
				&& ( caps.currentExtent.width == 0 || caps.currentExtent.height == 0 ) ) {
			return false;
		}
	}
	// Waiting for the device only covers submitted work. Retiring attachment
	// views while an executor scope is still recording invalidates that
	// command buffer even when every queue is idle.
	if ( VK_GuiExecutor_FrameIsOpen() ) {
		common->Warning( "Vulkan: swapchain recreation requires a submitted frame" );
		return false;
	}
	renderDisplayChangeScope_t presentation( RDP_RECREATE_FAILED );
	const VkResult waited = vkDeviceWaitIdle( vkCtx.device );
	if ( waited != VK_SUCCESS ) { VK_Device_BlockPresentation( RDP_WAIT_FAILED, waited, "swapchain idle wait" ); return false; }
	R_RendererMetrics_ResetGpuFrameTiming( "Vulkan swapchain recreation" );
	if ( !VK_Device_CreateSwapchain() ) return false;
	VK_RecreateAccounting_Record( vkRecreateAccounting, reason, vkCtx.swapchainExtent.width, vkCtx.swapchainExtent.height );
	presentation.Succeeded(); return true;
}

/*
====================
VK_Device_RecoverSurface

VK_ERROR_SURFACE_LOST_KHR leaves the window but not its surface. The swapchain
belongs to the surface, so both are rebuilt; the device, its resources and
the game state survive. A window that cannot provide a new surface latches
presentation, which queues the full renderer restart.
====================
*/
bool VK_Device_RecoverSurface( void ) {
	R_RenderThread_Sync( "device" );
	if ( R_RenderThread_OnRenderThread() ) {
		vkCtx.surfaceLost = true;
		vkThreadedRecreatePending = true;
		return false;
	}
	if ( !vkCtx.initialized || vkCtx.presentationBlocked ) return false;
	if ( VK_GuiExecutor_FrameIsOpen() ) return false;
	if ( vkWindowServices == NULL || vkWindowServices->CreateVulkanSurface == NULL ) {
		VK_Device_BlockPresentation( RDP_RECREATE_FAILED, VK_ERROR_SURFACE_LOST_KHR, "surface recovery" );
		return false;
	}
	const VkResult waited = vkDeviceWaitIdle( vkCtx.device );
	if ( waited != VK_SUCCESS ) { VK_Device_BlockPresentation( RDP_WAIT_FAILED, waited, "surface recovery idle wait" ); return false; }
	VK_Device_DestroySwapchainObjects();
	if ( vkCtx.surface != VK_NULL_HANDLE ) {
		vkDestroySurfaceKHR( vkCtx.instance, vkCtx.surface, NULL );
		vkCtx.surface = VK_NULL_HANDLE;
	}
	unsigned long long surfaceHandle = 0;
	VkBool32 presentable = VK_FALSE;
	if ( !vkWindowServices->CreateVulkanSurface( (void *)vkCtx.instance, &surfaceHandle ) || surfaceHandle == 0 ) {
		VK_Device_BlockPresentation( RDP_RECREATE_FAILED, VK_ERROR_SURFACE_LOST_KHR, "surface recreation" );
		return false;
	}
	vkCtx.surface = (VkSurfaceKHR)surfaceHandle;
	if ( vkGetPhysicalDeviceSurfaceSupportKHR( vkCtx.physicalDevice, vkCtx.graphicsQueueFamily, vkCtx.surface, &presentable ) != VK_SUCCESS
			|| !presentable ) {
		VK_Device_BlockPresentation( RDP_RECREATE_FAILED, VK_ERROR_SURFACE_LOST_KHR, "recreated surface presentation support" );
		return false;
	}
	vkCtx.surfaceExtentZero = false;
	vkCtx.surfaceLost = false;
	VK_RecreateAccounting_RecordSurfaceRecovery( vkRecreateAccounting );
	common->Printf( "Vulkan: surface recreated after surface loss\n" );
	// A zero extent here is a minimized window; the next frame retries.
	return VK_Device_CreateSwapchain();
}

void VK_Device_CompleteThreadedRecovery( void ) {
	if ( !vkThreadedRecreatePending ) {
		return;
	}
	vkThreadedRecreatePending = false;
	(void)VK_Device_RecreateSwapchain();
}

/*
====================
VK_Device_ServiceWithheldImages

r_vkPresentationFailureTest 3 reproduces a presentation engine that hands out
no images, as one does while the display is off, without turning anything off:
before each acquisition it takes every image the engine will give, so the
frame's own acquisition finds none. Presenting is the only other way to hand
an acquired image back, and these were never rendered, so clearing the drill
returns them with a swapchain rebuild.
====================
*/
bool VK_Device_ServiceWithheldImages( void ) {
	if ( r_vkPresentationFailureTest.GetInteger() != 3 ) {
		return vkNumWithheldImages == 0 || VK_Device_RecreateSwapchain();
	}
	if ( vkCtx.swapchain == VK_NULL_HANDLE ) {
		return true;
	}
	if ( vkNumWithheldImages == 0 ) {
		common->Printf( "Vulkan: withholding swapchain images (r_vkPresentationFailureTest 3)\n" );
	}
	VkFenceCreateInfo fci;
	memset( &fci, 0, sizeof( fci ) );
	fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	while ( vkNumWithheldImages < vkCtx.swapchainImageCount ) {
		VkFence fence = VK_NULL_HANDLE;
		if ( vkCreateFence( vkCtx.device, &fci, NULL, &fence ) != VK_SUCCESS ) {
			break;
		}
		// A zero timeout only takes images that are free now; more than the
		// engine can spare is legal to request when the wait is bounded.
		uint32_t imageIndex = 0;
		VkResult res;
		{
			vkSwapchainUseLock_t swapLock;
			res = vkAcquireNextImageKHR( vkCtx.device, vkCtx.swapchain, 0,
					VK_NULL_HANDLE, fence, &imageIndex );
		}
		if ( res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR ) {
			vkDestroyFence( vkCtx.device, fence, NULL );
			break;
		}
		vkWithheldImageFences[ vkNumWithheldImages++ ] = fence;
	}
	return true;
}

/*
====================
VK_Device_Init
====================
*/
bool VK_Device_InjectStartupFailure( int stage ) {
	extern idCVar r_vkStartupFailure;
	extern idCVar r_vkStartupFailureDevice;
	static const char *names[] = { "off", "window", "surface", "swapchain", "renderer resources" };
	if ( stage <= 0 || stage >= (int)( sizeof( names ) / sizeof( names[ 0 ] ) )
			|| r_vkStartupFailure.GetInteger() != stage ) {
		return false;
	}
	// A device-specific drill fires only on the admitted device it names, so an
	// automatic start can be shown to resume on the next compatible adapter.
	// Window and surface failures precede admission and belong to no device.
	const int device = r_vkStartupFailureDevice.GetInteger();
	if ( device >= 0 ) {
		if ( stage < 3 || vkCtx.physicalDevice == VK_NULL_HANDLE || vkCtx.physicalDeviceIndex != (uint32_t)device ) {
			return false;
		}
		common->Printf( "Vulkan startup failure injected: %s on device %d\n", names[ stage ], device );
		return true;
	}
	common->Printf( "Vulkan startup failure injected: %s\n", names[ stage ] );
	return true;
}

bool VK_Device_Init( const renderWindowServices_s *windowServices, uint32_t firstCandidate,
		vkDeviceAttempt_t &attempt ) {
	renderDisplayChangeScope_t presentation( RDP_INIT_FAILED );
	memset( &vkCtx, 0, sizeof( vkCtx ) );
	VK_RecreateAccounting_Reset( vkRecreateAccounting );
	vkPendingRecreateReason = VK_RECREATE_OTHER;
	memset( &attempt, 0, sizeof( attempt ) );
	vkWindowServices = windowServices;

	if ( windowServices == NULL || windowServices->CreateVulkanSurface == NULL
			|| windowServices->GetVulkanInstanceExtensions == NULL ) {
		common->Warning( "Vulkan: window services carry no Vulkan surface support" );
		return false;
	}

	if ( !VK_Device_InitLoader() ) {
		common->Warning( "Vulkan: no Vulkan loader available (volkInitialize failed)" );
		return false;
	}

	// instance extensions: the window system's complete requirement list, read
	// at the size it reports, plus debug utils when validation is requested
	int windowExtensionCount = 0;
	if ( !windowServices->GetVulkanInstanceExtensions( NULL, 0, &windowExtensionCount ) || windowExtensionCount <= 0 ) {
		common->Warning( "Vulkan: window system reports no instance extensions" );
		return false;
	}
	idList<const char *> extensions;
	extensions.SetNum( windowExtensionCount );
	int reportedExtensionCount = 0;
	if ( !windowServices->GetVulkanInstanceExtensions( extensions.Ptr(), windowExtensionCount, &reportedExtensionCount )
			|| reportedExtensionCount != windowExtensionCount ) {
		common->Warning( "Vulkan: window-system instance extensions changed while being read (%d, then %d)",
				windowExtensionCount, reportedExtensionCount );
		return false;
	}

	// portability enumeration: required by the Khronos loader before it will
	// surface MoltenVK, rejected by a directly loaded MoltenVK, absent-but-
	// harmless nowhere -- so it is strictly presence-gated. The flag bit is
	// only ever set together with the extension
	// (VUID-VkInstanceCreateInfo-flags-06559).
	// VK_KHR_get_surface_capabilities2 is what VK_EXT_full_screen_exclusive
	// builds on; it is only wanted where that extension exists (Windows).
	static const char *const optionalInstanceExtensions[] = {
		VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME, VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
		VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME
	};
	bool loaderExtensions[ 4 ] = { false, false, false, false };
	if ( !VK_Device_FindInstanceExtensions( NULL, optionalInstanceExtensions, 4, loaderExtensions ) ) {
		return false;
	}
	const bool portabilityEnumeration = loaderExtensions[ 0 ];
	// HDR display output (VK-08): without this extension a surface lists only
	// its SDR colour space, and the swapchain stays SDR.
	if ( loaderExtensions[ 3 ] ) {
		bool listed = false;
		for ( int i = 0; i < extensions.Num(); i++ ) {
			if ( idStr::Cmp( extensions[ i ], VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME ) == 0 ) { listed = true; }
		}
		if ( !listed ) {
			extensions.Append( VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME );
		}
		vkCtx.swapchainColorspace = true;
	}
#if defined( VK_USE_PLATFORM_WIN32_KHR )
	if ( loaderExtensions[ 2 ] ) {
		bool listed = false;
		for ( int i = 0; i < extensions.Num(); i++ ) {
			if ( idStr::Cmp( extensions[ i ], VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME ) == 0 ) { listed = true; }
		}
		if ( !listed ) {
			extensions.Append( VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME );
		}
		vkCtx.surfaceCapabilities2 = true;
	}
#endif

	const char *validationLayer = "VK_LAYER_KHRONOS_validation";
	const bool wantValidation = r_vkValidation.GetBool();
	// Only enable VK_EXT_debug_utils when explicitly requested or when validation
	// / a GPU capture tool (RenderDoc, Nsight, PIX, VK_INSTANCE_LAYERS) is active,
	// avoiding per-frame debug-label dispatch through implicit Vulkan layers during
	// ordinary gameplay.
	const bool wantDebugUtils = VK_Device_WantDebugUtils( wantValidation );
	bool layerDebugUtils = false;
	if ( wantDebugUtils && wantValidation && !loaderExtensions[ 1 ] ) {
		const char *debugUtils = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
		VK_Device_FindInstanceExtensions( validationLayer, &debugUtils, 1, &layerDebugUtils );
	}
	int debugUtilsIndex = -1;
	if ( wantDebugUtils && ( loaderExtensions[ 1 ] || ( wantValidation && layerDebugUtils ) ) ) {
		debugUtilsIndex = extensions.Append( VK_EXT_DEBUG_UTILS_EXTENSION_NAME );
	}
	if ( portabilityEnumeration ) {
		extensions.Append( VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME );
	}

	VkApplicationInfo appInfo;
	memset( &appInfo, 0, sizeof( appInfo ) );
	appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	appInfo.pApplicationName = "openQ4";
	appInfo.pEngineName = "openQ4";
	appInfo.apiVersion = VK_API_VERSION_1_3;

	VkInstanceCreateInfo ici;
	memset( &ici, 0, sizeof( ici ) );
	ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	ici.pApplicationInfo = &appInfo;
	ici.enabledExtensionCount = (uint32_t)extensions.Num();
	ici.ppEnabledExtensionNames = extensions.Ptr();
	if ( portabilityEnumeration ) {
		ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
	}
	if ( wantValidation ) {
		ici.enabledLayerCount = 1;
		ici.ppEnabledLayerNames = &validationLayer;
	}

	VkResult res = VK_Device_CreateInstance( ici );
	if ( res != VK_SUCCESS && wantValidation ) {
		common->Warning( "Vulkan: instance creation with validation failed (%d); retrying without", (int)res );
		ici.enabledLayerCount = 0;
		ici.ppEnabledLayerNames = NULL;
		if ( layerDebugUtils && debugUtilsIndex >= 0 ) {
			extensions.RemoveIndex( debugUtilsIndex );
			debugUtilsIndex = -1;
			ici.enabledExtensionCount = (uint32_t)extensions.Num();
			ici.ppEnabledExtensionNames = extensions.Ptr();
		}
		res = VK_Device_CreateInstance( ici );
	}
	if ( res != VK_SUCCESS ) {
		common->Warning( "Vulkan: vkCreateInstance failed (%d)", (int)res );
		return false;
	}
	volkLoadInstance( vkCtx.instance );
	vkCtx.debugUtilsEnabled = ( debugUtilsIndex >= 0 );

	if ( wantValidation && debugUtilsIndex >= 0 && vkCreateDebugUtilsMessengerEXT != NULL ) {
		VkDebugUtilsMessengerCreateInfoEXT dmci;
		memset( &dmci, 0, sizeof( dmci ) );
		dmci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
		dmci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
		dmci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
				| VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
		dmci.pfnUserCallback = VK_DebugMessengerCallback;
		const VkResult debugResult = vkCreateDebugUtilsMessengerEXT( vkCtx.instance, &dmci, NULL, &vkCtx.debugMessenger );
		if ( debugResult != VK_SUCCESS ) {
			common->Warning( "Vulkan: validation debug messenger creation failed (%d)", (int)debugResult );
		}
	}
	if ( wantValidation ) {
		if ( ici.enabledLayerCount > 0 && vkCtx.debugMessenger != VK_NULL_HANDLE ) {
			common->Printf( "Vulkan: validation enabled (VK_LAYER_KHRONOS_validation, debug messenger active)\n" );
		} else {
			common->Warning( "Vulkan: requested validation is not active" );
		}
	}

	// surface through the engine's window services
	unsigned long long surfaceHandle = 0;
	if ( VK_Device_InjectStartupFailure( 2 )
			|| !windowServices->CreateVulkanSurface( (void *)vkCtx.instance, &surfaceHandle ) || surfaceHandle == 0 ) {
		common->Warning( "Vulkan: surface creation through the window services failed" );
		VK_Device_Shutdown();
		return false;
	}
	vkCtx.surface = (VkSurfaceKHR)surfaceHandle;

	// Admit each candidate before publishing it. A graphics/present queue alone
	// is insufficient: an earlier 1.2 or feature-limited adapter must not hide a
	// later usable one. An explicit r_vkDevice selection never substitutes GPUs.
	const vkDeviceSelectionApi_t selectionApi = {
		vkEnumeratePhysicalDevices, vkGetPhysicalDeviceProperties,
		vkGetPhysicalDeviceFeatures2, vkEnumerateDeviceExtensionProperties,
		vkGetPhysicalDeviceQueueFamilyProperties, vkGetPhysicalDeviceSurfaceSupportKHR,
		vkGetPhysicalDeviceSurfaceCapabilitiesKHR, vkGetPhysicalDeviceSurfaceFormatsKHR,
		vkGetPhysicalDeviceFormatProperties, vkGetPhysicalDeviceMemoryProperties, vkGetPhysicalDeviceProperties2
	};
	vkDeviceSelection_t selected = {};
	const vkDeviceRejection_t reportSkipped = []( uint32_t index, const VkPhysicalDeviceProperties &properties,
			const char *reason, VkResult result, void * ) {
		common->Printf( "Vulkan: skipping device %u '%s' (API %u.%u.%u, descriptor sets %u): %s (%d)\n",
				index, properties.deviceName, VK_API_VERSION_MAJOR( properties.apiVersion ),
				VK_API_VERSION_MINOR( properties.apiVersion ), VK_API_VERSION_PATCH( properties.apiVersion ),
				properties.limits.maxBoundDescriptorSets, reason, (int)result );
	};
	int forcedDevice = r_vkDevice.GetInteger();
	const char *preferredDevice = cvarSystem->GetCVarString("r_bootRenderDevice");
	// OpenXR: the headset renders with the GPU its runtime names
	int vrDevice = -1;
	if ( vkCtx.instanceFromVR ) {
		void *physical = NULL;
		if ( R_RendererModule_GetVulkanPhysicalDeviceForVR( (void *)vkCtx.instance, &physical ) && physical != NULL ) {
			vrDevice = VK_Device_PhysicalDeviceIndex( (VkPhysicalDevice)physical );
		}
		if ( vrDevice >= 0 ) {
			if ( forcedDevice >= 0 && forcedDevice != vrDevice ) {
				common->Printf( "Vulkan: r_vkDevice %d is ignored while VR runs on the headset's device %d\n", forcedDevice, vrDevice );
			}
			forcedDevice = vrDevice;
		} else {
			common->Warning( "Vulkan: the VR runtime named no usable device; VR stays off on the device chosen instead" );
		}
	}
	attempt.automatic = forcedDevice < 0 && idStr::Cmp(preferredDevice,"auto")==0;
	res = VK_SelectPhysicalDevice( selectionApi, vkCtx.instance, vkCtx.surface,
			forcedDevice, selected, reportSkipped, NULL, firstCandidate, preferredDevice );
	if ( res != VK_SUCCESS && vrDevice >= 0 ) {
		common->Warning( "Vulkan: the headset's device %d cannot run the renderer; VR stays off on the device chosen instead", vrDevice );
		vrDevice = -1;
		forcedDevice = r_vkDevice.GetInteger();
		attempt.automatic = forcedDevice < 0 && idStr::Cmp(preferredDevice,"auto")==0;
		res = VK_SelectPhysicalDevice( selectionApi, vkCtx.instance, vkCtx.surface,
				forcedDevice, selected, reportSkipped, NULL, firstCandidate, preferredDevice );
	}
	if ( res != VK_SUCCESS ) {
		if ( firstCandidate > 0 ) {
			common->Warning( "Vulkan: no further compatible physical device after rank %u (result=%d)",
					firstCandidate - 1, (int)res );
		} else {
			common->Warning( "Vulkan: no compatible physical device (r_vkDevice=%d, result=%d)", forcedDevice, (int)res );
		}
		VK_Device_Shutdown();
		return false;
	}
	vkCtx.physicalDevice = selected.device;
	vkCtx.physicalDeviceIndex = selected.index;
	idStr::Copynz(vkCtx.physicalDeviceId,selected.id,sizeof(vkCtx.physicalDeviceId));
	attempt.admitted = true;
	attempt.index = selected.index;
	idStr::Copynz( attempt.deviceName, selected.properties.deviceName, sizeof( attempt.deviceName ) );
	vkCtx.graphicsQueueFamily = selected.queueFamily;
	vkCtx.graphicsTimestampValidBits = selected.timestampValidBits;
	vkCtx.deviceProperties = selected.properties;
	{
		VkPhysicalDeviceMemoryProperties memProps;
		vkGetPhysicalDeviceMemoryProperties( vkCtx.physicalDevice, &memProps );
		VkDeviceSize maxHostVisibleDeviceLocal = 0;
		for ( uint32_t i = 0; i < memProps.memoryTypeCount; ++i ) {
			const VkMemoryPropertyFlags flags = memProps.memoryTypes[ i ].propertyFlags;
			if ( ( flags & ( VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ) )
					== ( VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ) ) {
				const uint32_t heapIndex = memProps.memoryTypes[ i ].heapIndex;
				if ( heapIndex < memProps.memoryHeapCount
						&& memProps.memoryHeaps[ heapIndex ].size > maxHostVisibleDeviceLocal ) {
					maxHostVisibleDeviceLocal = memProps.memoryHeaps[ heapIndex ].size;
				}
			}
		}
		// Discrete GPUs without Resizable BAR expose at most a ~214-256 MiB
		// host-visible VRAM window; UMA / ReBAR GPUs expose > 512 MiB.
		vkCtx.largeHostVisibleDeviceLocal =
				vkCtx.deviceProperties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
				|| maxHostVisibleDeviceLocal > ( 512ull << 20 );
		common->Printf( "Vulkan: host-visible device-local heap %.0f MiB (%s)\n",
				(double)maxHostVisibleDeviceLocal / ( 1024.0 * 1024.0 ),
				vkCtx.largeHostVisibleDeviceLocal ? "large/ReBAR/UMA" : "small-BAR/staged" );
	}
	common->Printf( "Vulkan: device %u '%s' (queue family %u, timestampValidBits=%u, timestampPeriod=%.6fns)\n",
			selected.index, vkCtx.deviceProperties.deviceName, selected.queueFamily,
			selected.timestampValidBits, vkCtx.deviceProperties.limits.timestampPeriod );

	// Qualification evidence names the exact driver a run used
	// (tools/tests/renderer_vulkan_qualification.py reads this line). Driver
	// properties are core in Vulkan 1.2, below the 1.3 floor checked above.
	{
		VkPhysicalDeviceDriverProperties driver = {};
		driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
		VkPhysicalDeviceProperties2 query = {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		query.pNext = &driver;
		vkGetPhysicalDeviceProperties2( vkCtx.physicalDevice, &query );
		driver.driverName[ VK_MAX_DRIVER_NAME_SIZE - 1 ] = '\0';
		driver.driverInfo[ VK_MAX_DRIVER_INFO_SIZE - 1 ] = '\0';
		vkCtx.driverID = (int)driver.driverID;
		common->Printf( "Vulkan: driver '%s' '%s' (driverID %d, driverVersion 0x%08x, vendorID 0x%04x, deviceID 0x%04x, deviceType %d, api %u.%u.%u)\n",
				driver.driverName, driver.driverInfo, (int)driver.driverID,
				(unsigned int)vkCtx.deviceProperties.driverVersion,
				(unsigned int)vkCtx.deviceProperties.vendorID,
				(unsigned int)vkCtx.deviceProperties.deviceID,
				(int)vkCtx.deviceProperties.deviceType,
				VK_API_VERSION_MAJOR( vkCtx.deviceProperties.apiVersion ),
				VK_API_VERSION_MINOR( vkCtx.deviceProperties.apiVersion ),
				VK_API_VERSION_PATCH( vkCtx.deviceProperties.apiVersion ) );
	}

	// light cookies are the only packed-16-bit users; widen them when the
	// implementation has no R5G6B5 (Metal exposes it on Apple GPUs only)
	{
		VkFormatProperties packedProps;
		memset( &packedProps, 0, sizeof( packedProps ) );
		vkGetPhysicalDeviceFormatProperties( vkCtx.physicalDevice,
				VK_FORMAT_R5G6B5_UNORM_PACK16, &packedProps );
		const VkFormatFeatureFlags needed =
				VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
				| VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT
				| VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
		vkCtx.packed565Supported = ( packedProps.optimalTilingFeatures & needed ) == needed;
		if ( !vkCtx.packed565Supported ) {
			common->Printf( "Vulkan: R5G6B5 unsupported; light cookies expand to RGBA8\n" );
		}
	}

	VK_Device_SelectShadowDepthFormat();

	// logical device: swapchain + the VK 1.3 dynamic-rendering/sync2 floor
	const float queuePriority = 1.0f;
	const bool wantDedicatedTransfer = r_vkDedicatedTransferQueue.GetBool()
			&& selected.hasDedicatedTransferQueue
			&& vrDevice < 0
			&& selected.transferQueueFamily != vkCtx.graphicsQueueFamily;
	const bool wantDedicatedCompute = selected.hasDedicatedComputeQueue
			&& selected.hasTimelineSemaphore
			&& vrDevice < 0
			&& selected.computeQueueFamily != vkCtx.graphicsQueueFamily
			&& ( !wantDedicatedTransfer || selected.computeQueueFamily != selected.transferQueueFamily );
	VkDeviceQueueCreateInfo qci[ 3 ];
	memset( qci, 0, sizeof( qci ) );
	uint32_t queueInfoCount = 0;
	qci[ queueInfoCount ].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	qci[ queueInfoCount ].queueFamilyIndex = vkCtx.graphicsQueueFamily;
	qci[ queueInfoCount ].queueCount = 1;
	qci[ queueInfoCount ].pQueuePriorities = &queuePriority;
	queueInfoCount++;
	if ( wantDedicatedTransfer ) {
		qci[ queueInfoCount ].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
		qci[ queueInfoCount ].queueFamilyIndex = selected.transferQueueFamily;
		qci[ queueInfoCount ].queueCount = 1;
		qci[ queueInfoCount ].pQueuePriorities = &queuePriority;
		queueInfoCount++;
	}
	if ( wantDedicatedCompute ) {
		qci[ queueInfoCount ].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
		qci[ queueInfoCount ].queueFamilyIndex = selected.computeQueueFamily;
		qci[ queueInfoCount ].queueCount = 1;
		qci[ queueInfoCount ].pQueuePriorities = &queuePriority;
		queueInfoCount++;
	}

	// Portability implementations (MoltenVK) must have VK_KHR_portability_subset
	// enabled when they advertise it, and their optional subset features read
	// back through the chained feature struct. Native drivers advertise neither,
	// and every portability capability then stays at its permissive default.
	const char *deviceExtensions[ 32 ];
	uint32_t deviceExtensionCount = 0;
	deviceExtensions[ deviceExtensionCount++ ] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
#if defined( VK_USE_PLATFORM_WIN32_KHR )
	// A borderless or desktop-fullscreen window covers the display, and some
	// drivers then take exclusive control of it on their own: Alt+Tab has to
	// give that back, which is slow and blanks the screen. With the extension
	// every swapchain says which kind of window it is (VK_Device_CreateSwapchain).
	vkCtx.fullScreenExclusiveControl = vkCtx.surfaceCapabilities2 && selected.hasFullScreenExclusive;
	if ( vkCtx.fullScreenExclusiveControl ) {
		deviceExtensions[ deviceExtensionCount++ ] = VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME;
	}
	common->Printf( "Vulkan: exclusive fullscreen %s\n", vkCtx.fullScreenExclusiveControl
			? "only in Exclusive Fullscreen (VK_EXT_full_screen_exclusive)"
			: "left to the driver (no VK_EXT_full_screen_exclusive)" );
#endif
	// A point shadow cube is drawn as one six-layer target where the caster
	// vertex shader may name the layer (r_shadowMapPointLayered). Prefer the
	// extension when present, and also accept Vulkan 1.2 core shaderOutputLayer
	// for drivers (Linux Mesa/portability) that expose core 1.2 without the EXT.
	vkCtx.shaderViewportIndexLayer = selected.hasShaderViewportIndexLayer;
	if ( vkCtx.shaderViewportIndexLayer ) {
		deviceExtensions[ deviceExtensionCount++ ] = VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME;
	}
	const bool enableCoreShaderOutputLayer = !vkCtx.shaderViewportIndexLayer && selected.hasShaderOutputLayer;
	if ( enableCoreShaderOutputLayer ) {
		vkCtx.shaderViewportIndexLayer = true;
	}
	common->Printf( "Vulkan: point shadow cubes %s\n",
			selected.hasShaderViewportIndexLayer
				? "draw as one layered target (VK_EXT_shader_viewport_index_layer)"
				: enableCoreShaderOutputLayer
					? "draw as one layered target (Vulkan 1.2 shaderOutputLayer)"
					: "draw one face at a time (no shaderOutputLayer)" );
	// HDR10 mastering metadata for an HDR swapchain (VK-08); optional, the
	// colour space alone already selects the display's HDR mode.
	vkCtx.hdrMetadata = vkCtx.swapchainColorspace && selected.hasHdrMetadata;
	if ( vkCtx.hdrMetadata ) {
		deviceExtensions[ deviceExtensionCount++ ] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
	}
	// The driver's real heap budgets, so textures are reduced before video
	// memory runs out rather than after (vk_Image.cpp, #217/#231).
	vkCtx.memoryBudgetEnabled = selected.hasMemoryBudget;
	if ( vkCtx.memoryBudgetEnabled ) {
		deviceExtensions[ deviceExtensionCount++ ] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
	}
	if ( r_vkSampleLocations.GetBool() && vkGetPhysicalDeviceMultisamplePropertiesEXT != NULL
			&& selected.hasSampleLocations ) {
		VkPhysicalDeviceSampleLocationsPropertiesEXT locations = {};
		locations.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT;
		VkPhysicalDeviceProperties2 query = {};
		query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		query.pNext = &locations;
		vkGetPhysicalDeviceProperties2( vkCtx.physicalDevice, &query );
		// Without variable sample locations, pipeline locations must match the
		// ones a render pass declared at begin (VUID 01525). Dynamic rendering
		// has no such declaration, so those devices keep their native pattern.
		const int maxShift = locations.variableSampleLocations == VK_TRUE ? 3 : 0;
		if ( maxShift == 0 ) {
			common->Printf( "Vulkan: MSAA sample locations stay native (no variableSampleLocations for dynamic rendering)\n" );
		}
		for ( int shift = 1; shift <= maxShift; ++shift ) {
			const VkSampleCountFlagBits samples = (VkSampleCountFlagBits)( 1u << shift );
			const unsigned int precision = shift + 1;
			const float minimum = 1.0f / (float)( 1u << precision );
			if ( ( locations.sampleLocationSampleCounts & samples ) == 0
					|| locations.sampleLocationSubPixelBits < precision
					|| locations.sampleLocationCoordinateRange[ 0 ] > minimum
					|| locations.sampleLocationCoordinateRange[ 1 ] < 1.0f - minimum ) { continue; }
			VkMultisamplePropertiesEXT grid = {};
			grid.sType = VK_STRUCTURE_TYPE_MULTISAMPLE_PROPERTIES_EXT;
			vkGetPhysicalDeviceMultisamplePropertiesEXT( vkCtx.physicalDevice, samples, &grid );
			if ( grid.maxSampleLocationGridSize.width > 0 && grid.maxSampleLocationGridSize.height > 0 ) {
				vkCtx.sampleLocationCounts |= samples;
			}
		}
		if ( vkCtx.sampleLocationCounts != 0 ) {
			deviceExtensions[ deviceExtensionCount++ ] = VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME;
		}
	}

	vkCtx.portabilitySubset = selected.hasPortabilitySubset;
	vkCtx.portabilityImageViewFormatSwizzle = true;
	vkCtx.portabilityMutableComparisonSamplers = true;

	VkPhysicalDevicePortabilitySubsetFeaturesKHR portabilityFeatures;
	memset( &portabilityFeatures, 0, sizeof( portabilityFeatures ) );
	portabilityFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR;
	if ( vkCtx.portabilitySubset ) {
		deviceExtensions[ deviceExtensionCount++ ] = VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME;

		VkPhysicalDeviceFeatures2 portabilityQuery;
		memset( &portabilityQuery, 0, sizeof( portabilityQuery ) );
		portabilityQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		portabilityQuery.pNext = &portabilityFeatures;
		vkGetPhysicalDeviceFeatures2( vkCtx.physicalDevice, &portabilityQuery );

		vkCtx.portabilityImageViewFormatSwizzle =
				portabilityFeatures.imageViewFormatSwizzle == VK_TRUE;
		vkCtx.portabilityMutableComparisonSamplers =
				portabilityFeatures.mutableComparisonSamplers == VK_TRUE;
		vkCtx.portabilitySamplerMipLodBias =
				portabilityFeatures.samplerMipLodBias == VK_TRUE;
		common->Printf( "Vulkan: portability subset active (imageViewFormatSwizzle=%d mutableComparisonSamplers=%d samplerMipLodBias=%d)\n",
				vkCtx.portabilityImageViewFormatSwizzle ? 1 : 0,
				vkCtx.portabilityMutableComparisonSamplers ? 1 : 0,
				vkCtx.portabilitySamplerMipLodBias ? 1 : 0 );
	}

	VkPhysicalDeviceVulkan12Features features12;
	memset( &features12, 0, sizeof( features12 ) );
	features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
	features12.shaderOutputLayer = enableCoreShaderOutputLayer ? VK_TRUE : VK_FALSE;

	// Vulkan ray tracing (RT-01 / RT-02): strictly optional at logical device
	// creation; devices without these extensions stay unaffected.
	VkPhysicalDeviceAccelerationStructureFeaturesKHR accelFeatures;
	memset( &accelFeatures, 0, sizeof( accelFeatures ) );
	accelFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
	VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures;
	memset( &rayQueryFeatures, 0, sizeof( rayQueryFeatures ) );
	rayQueryFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
	bool enableRayTracing = false;
	vkCtx.rtSubgroupBallotSupported = false;
	vkCtx.rtBlueNoiseFormat = VK_FORMAT_UNDEFINED;
	vkCtx.rtDepthFormat = VK_FORMAT_UNDEFINED;
	vkCtx.rtMaxGeometryCount = 0;
	vkCtx.rtMaxStorageBufferRange = vkCtx.deviceProperties.limits.maxStorageBufferRange;
	idStr::Copynz( vkCtx.rayTracingUnavailableReason, "not probed", sizeof( vkCtx.rayTracingUnavailableReason ) );
	if ( !selected.hasBufferDeviceAddress ) {
		idStr::Copynz( vkCtx.rayTracingUnavailableReason, "GPU lacks Vulkan 1.2 bufferDeviceAddress", sizeof( vkCtx.rayTracingUnavailableReason ) );
	} else if ( !selected.hasDescriptorIndexing ) {
		idStr::Copynz( vkCtx.rayTracingUnavailableReason, "GPU lacks Vulkan 1.2 descriptorIndexing update-after-bind", sizeof( vkCtx.rayTracingUnavailableReason ) );
	} else if ( !selected.hasAccelerationStructure || !selected.hasDeferredHostOperations || !selected.hasRayQuery ) {
		idStr::Copynz( vkCtx.rayTracingUnavailableReason, "GPU lacks VK_KHR_acceleration_structure / VK_KHR_ray_query", sizeof( vkCtx.rayTracingUnavailableReason ) );
	} else {
		accelFeatures.pNext = &rayQueryFeatures;
		VkPhysicalDeviceFeatures2 rtQuery;
		memset( &rtQuery, 0, sizeof( rtQuery ) );
		rtQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		rtQuery.pNext = &accelFeatures;
		vkGetPhysicalDeviceFeatures2( vkCtx.physicalDevice, &rtQuery );
		accelFeatures.pNext = NULL;
		rayQueryFeatures.pNext = NULL;
		if ( accelFeatures.accelerationStructure == VK_TRUE && rayQueryFeatures.rayQuery == VK_TRUE ) {
			VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps;
			memset( &asProps, 0, sizeof( asProps ) );
			asProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
			VkPhysicalDeviceDescriptorIndexingProperties diProps;
			memset( &diProps, 0, sizeof( diProps ) );
			diProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES;
			VkPhysicalDeviceSubgroupProperties sgProps;
			memset( &sgProps, 0, sizeof( sgProps ) );
			sgProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
			asProps.pNext = &diProps;
			diProps.pNext = &sgProps;
			VkPhysicalDeviceProperties2 rtPropsQuery;
			memset( &rtPropsQuery, 0, sizeof( rtPropsQuery ) );
			rtPropsQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
			rtPropsQuery.pNext = &asProps;
			vkGetPhysicalDeviceProperties2( vkCtx.physicalDevice, &rtPropsQuery );

			vkCtx.rtMinScratchAlignment = Max( 16u, asProps.minAccelerationStructureScratchOffsetAlignment );
			vkCtx.rtMaxInstanceCount = asProps.maxInstanceCount;
			vkCtx.rtMaxPrimitiveCount = asProps.maxPrimitiveCount;
			vkCtx.rtMaxGeometryCount = asProps.maxGeometryCount;
			vkCtx.rtSubgroupBallotSupported =
				( ( sgProps.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT ) != 0u ) &&
				( ( sgProps.supportedOperations & ( VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT ) )
					== ( VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT ) );

			// Probe optimal-tiling format capabilities required by RT passes (Vulkan 1.3 spec compliance).
			auto probeOptFormat = [&]( VkFormat fmt, VkFormatFeatureFlags req ) -> bool {
				VkFormatProperties fp;
				vkGetPhysicalDeviceFormatProperties( vkCtx.physicalDevice, fmt, &fp );
				return ( fp.optimalTilingFeatures & req ) == req;
			};
			const VkFormatFeatureFlags bnReq = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
			const VkFormat bnCandidates[] = {
				VK_FORMAT_R16G16B16A16_UNORM,
				VK_FORMAT_R16G16B16A16_SFLOAT,
				VK_FORMAT_R8G8B8A8_UNORM
			};
			for ( VkFormat cand : bnCandidates ) {
				if ( probeOptFormat( cand, bnReq ) ) {
					vkCtx.rtBlueNoiseFormat = cand;
					break;
				}
			}
			const VkFormatFeatureFlags depthReq = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
			const VkFormat depthCandidates[] = {
				VK_FORMAT_D32_SFLOAT,
				VK_FORMAT_X8_D24_UNORM_PACK32,
				VK_FORMAT_D24_UNORM_S8_UINT,
				VK_FORMAT_D32_SFLOAT_S8_UINT
			};
			for ( VkFormat cand : depthCandidates ) {
				if ( probeOptFormat( cand, depthReq ) ) {
					vkCtx.rtDepthFormat = cand;
					break;
				}
			}
			const bool hasRgba16f = probeOptFormat( VK_FORMAT_R16G16B16A16_SFLOAT,
				VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
				| VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT
				| VK_FORMAT_FEATURE_TRANSFER_DST_BIT );
			const bool hasRgba32f = probeOptFormat( VK_FORMAT_R32G32B32A32_SFLOAT,
				VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
				| VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT );

			const VkPhysicalDeviceLimits &lim = vkCtx.deviceProperties.limits;
			const bool limitsOk =
				lim.maxColorAttachments >= 5u &&
				lim.maxPerStageDescriptorStorageImages >= 5u &&
				lim.maxDescriptorSetStorageImages >= 5u &&
				lim.maxPerStageDescriptorStorageBuffers >= 13u &&
				lim.maxDescriptorSetStorageBuffers >= 13u &&
				lim.maxComputeWorkGroupInvocations >= 64u &&
				lim.maxComputeWorkGroupSize[ 0 ] >= 64u &&
				lim.maxComputeWorkGroupSize[ 1 ] >= 8u &&
				lim.maxComputeWorkGroupSize[ 2 ] >= 4u &&
				lim.maxComputeSharedMemorySize >= 12288u &&
				asProps.maxGeometryCount >= 1u &&
				asProps.maxPerStageDescriptorAccelerationStructures >= 1u &&
				asProps.maxDescriptorSetAccelerationStructures >= 1u;

			uint32_t maxBindless = Min( (uint32_t)4096u, diProps.maxDescriptorSetUpdateAfterBindSampledImages );
			maxBindless = Min( maxBindless, diProps.maxDescriptorSetUpdateAfterBindSamplers );
			maxBindless = Min( maxBindless, diProps.maxPerStageDescriptorUpdateAfterBindSampledImages );
			maxBindless = Min( maxBindless, diProps.maxPerStageDescriptorUpdateAfterBindSamplers );
			const uint32_t uabCap = maxBindless;
			// The RT scene descriptor set currently shares binding 10 (combined
			// image sampler array) with a dynamic UBO without UPDATE_AFTER_BIND,
			// so honor non-UAB per-stage, per-set, and total-resource limits too.
			const uint32_t reservedSamplers = 16u;
			const uint32_t reservedStageResources = 40u;
			const uint32_t nonUabCap = Min(
				Min( lim.maxPerStageDescriptorSamplers, lim.maxPerStageDescriptorSampledImages ),
				Min( lim.maxDescriptorSetSamplers, lim.maxDescriptorSetSampledImages ) );
			if ( nonUabCap > reservedSamplers ) {
				maxBindless = Min( maxBindless, nonUabCap - reservedSamplers );
			} else {
				maxBindless = 0u;
			}
			if ( lim.maxPerStageResources > reservedStageResources ) {
				maxBindless = Min( maxBindless, lim.maxPerStageResources - reservedStageResources );
			} else {
				maxBindless = 0u;
			}
			vkCtx.rtMaxBindlessImages = maxBindless;
			if ( !hasRgba16f || !hasRgba32f || vkCtx.rtDepthFormat == VK_FORMAT_UNDEFINED || vkCtx.rtBlueNoiseFormat == VK_FORMAT_UNDEFINED ) {
				idStr::Copynz( vkCtx.rayTracingUnavailableReason, "GPU lacks required RT image format features", sizeof( vkCtx.rayTracingUnavailableReason ) );
			} else if ( !limitsOk ) {
				idStr::Copynz( vkCtx.rayTracingUnavailableReason, "GPU descriptor, attachment, or compute limits below RT requirements", sizeof( vkCtx.rayTracingUnavailableReason ) );
			} else if ( vkCtx.rtMaxBindlessImages >= 512u ) {
				enableRayTracing = true;
				accelFeatures.accelerationStructureCaptureReplay = VK_FALSE;
				accelFeatures.accelerationStructureIndirectBuild = VK_FALSE;
				accelFeatures.accelerationStructureHostCommands = VK_FALSE;
				accelFeatures.descriptorBindingAccelerationStructureUpdateAfterBind = VK_FALSE;
				features12.bufferDeviceAddress = VK_TRUE;
				features12.descriptorIndexing = VK_TRUE;
				features12.runtimeDescriptorArray = VK_TRUE;
				features12.descriptorBindingPartiallyBound = VK_TRUE;
				features12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
				features12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
				if ( selected.hasScalarBlockLayout ) {
					features12.scalarBlockLayout = VK_TRUE;
				}
				deviceExtensions[ deviceExtensionCount++ ] = VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
				deviceExtensions[ deviceExtensionCount++ ] = VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME;
				deviceExtensions[ deviceExtensionCount++ ] = VK_KHR_RAY_QUERY_EXTENSION_NAME;
				vkCtx.rayTracingPipelineSupported = false;
				vkCtx.rayTracingMaintenance1Supported = false;
				vkCtx.rayTracingPositionFetchSupported = false;
				idStr::Copynz( vkCtx.rayTracingUnavailableReason, "available", sizeof( vkCtx.rayTracingUnavailableReason ) );
			} else {
				// report every cap: a reservation can bind on a device with 512+ images
				idStr::snPrintf( vkCtx.rayTracingUnavailableReason, sizeof( vkCtx.rayTracingUnavailableReason ),
					"GPU bindless image cap %u below 512 (UAB %u, non-UAB %u-%u, per-stage resources %u-%u)",
					maxBindless, uabCap, nonUabCap, reservedSamplers, lim.maxPerStageResources, reservedStageResources );
			}
		} else {
			idStr::Copynz( vkCtx.rayTracingUnavailableReason, "GPU reported accelerationStructure/rayQuery feature disabled", sizeof( vkCtx.rayTracingUnavailableReason ) );
		}
	}
	// r_vkPresentTiming (VK_KHR_present_wait) and NVIDIA Reflex (VK_NV_low_latency2)
	// both rely on VK_KHR_present_id. Probe presentId whenever either is eligible
	// so r_lowLatency can be toggled live without a device restart.
	VkPhysicalDevicePresentIdFeaturesKHR presentIdFeatures;
	memset( &presentIdFeatures, 0, sizeof( presentIdFeatures ) );
	presentIdFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
	VkPhysicalDevicePresentWaitFeaturesKHR presentWaitFeatures;
	memset( &presentWaitFeatures, 0, sizeof( presentWaitFeatures ) );
	presentWaitFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
	bool enablePresentId = false;
	bool presentTiming = false;
	const bool wantPresentTiming = r_vkPresentTiming.GetBool() && selected.hasPresentId && selected.hasPresentWait;
	const bool candidateLowLatency2 = vrDevice < 0 && selected.hasLowLatency2
			&& selected.hasPresentId && selected.hasTimelineSemaphore;
	if ( wantPresentTiming || candidateLowLatency2 ) {
		presentIdFeatures.pNext = wantPresentTiming ? &presentWaitFeatures : NULL;
		VkPhysicalDeviceFeatures2 presentQuery;
		memset( &presentQuery, 0, sizeof( presentQuery ) );
		presentQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		presentQuery.pNext = &presentIdFeatures;
		vkGetPhysicalDeviceFeatures2( vkCtx.physicalDevice, &presentQuery );
		presentIdFeatures.pNext = NULL;
		presentWaitFeatures.pNext = NULL;
		enablePresentId = presentIdFeatures.presentId == VK_TRUE;
		presentTiming = wantPresentTiming && enablePresentId && presentWaitFeatures.presentWait == VK_TRUE;
	}
	if ( r_vkPresentTiming.GetBool() ) {
		common->Printf( "Vulkan: presented-frame timing %s\n", presentTiming ? "enabled (VK_KHR_present_wait)" : "unavailable on this device" );
	}
	const bool enableLowLatency2 = candidateLowLatency2 && enablePresentId;
	const bool enableTimelineSemaphore = selected.hasTimelineSemaphore && ( enableLowLatency2 || wantDedicatedCompute );
	if ( enableTimelineSemaphore ) {
		features12.timelineSemaphore = VK_TRUE;
	}

	VkPhysicalDeviceAntiLagFeaturesAMD antiLagFeatures;
	memset( &antiLagFeatures, 0, sizeof( antiLagFeatures ) );
	antiLagFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ANTI_LAG_FEATURES_AMD;
	bool enableAntiLag = false;
	if ( !enableLowLatency2 && vrDevice < 0 && selected.hasAntiLag ) {
		VkPhysicalDeviceFeatures2 antiLagQuery;
		memset( &antiLagQuery, 0, sizeof( antiLagQuery ) );
		antiLagQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		antiLagQuery.pNext = &antiLagFeatures;
		vkGetPhysicalDeviceFeatures2( vkCtx.physicalDevice, &antiLagQuery );
		antiLagFeatures.pNext = NULL;
		enableAntiLag = antiLagFeatures.antiLag == VK_TRUE;
	}

	const bool enableFeatures12 = enableCoreShaderOutputLayer || enableRayTracing || enableTimelineSemaphore;
	if ( enableFeatures12 && selected.hasShaderViewportIndexLayer ) {
		// VUID-VkDeviceCreateInfo-ppEnabledExtensionNames-02835: when
		// VK_EXT_shader_viewport_index_layer is enabled alongside Vulkan12Features,
		// both Vulkan 1.2 feature bits must also be VK_TRUE.
		features12.shaderOutputViewportIndex = VK_TRUE;
		features12.shaderOutputLayer = VK_TRUE;
	}

	VkPhysicalDeviceVulkan13Features features13;
	memset( &features13, 0, sizeof( features13 ) );
	features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
	features13.dynamicRendering = VK_TRUE;
	features13.synchronization2 = VK_TRUE;
	if ( enableFeatures12 ) {
		features12.pNext = &features13;
	}
	void *tailPNext = NULL;
	if ( enableRayTracing ) {
		accelFeatures.pNext = &rayQueryFeatures;
		rayQueryFeatures.pNext = NULL;
		tailPNext = &accelFeatures;
	}
	if ( enablePresentId ) {
		deviceExtensions[ deviceExtensionCount++ ] = VK_KHR_PRESENT_ID_EXTENSION_NAME;
		if ( presentTiming ) {
			deviceExtensions[ deviceExtensionCount++ ] = VK_KHR_PRESENT_WAIT_EXTENSION_NAME;
			presentIdFeatures.pNext = &presentWaitFeatures;
			presentWaitFeatures.pNext = tailPNext;
		} else {
			presentIdFeatures.pNext = tailPNext;
		}
		tailPNext = &presentIdFeatures;
	}
	if ( enableLowLatency2 ) {
		deviceExtensions[ deviceExtensionCount++ ] = VK_NV_LOW_LATENCY_2_EXTENSION_NAME;
	}
	if ( enableAntiLag ) {
		deviceExtensions[ deviceExtensionCount++ ] = VK_AMD_ANTI_LAG_EXTENSION_NAME;
		antiLagFeatures.pNext = tailPNext;
		tailPNext = &antiLagFeatures;
	}

	// Optional GPU diagnostic checkpoints (VK_NV_device_diagnostic_checkpoints):
	// strictly opt-in (r_vkDiagnosticCheckpoints 1) to avoid driver overhead
	// during normal play. Query per-queue-family stage masks so vkCmdSetCheckpointNV
	// is only emitted on queue families that support it.
	vkCtx.diagnosticCheckpointsSupported = selected.hasDiagnosticCheckpoints;
	vkCtx.diagnosticCheckpointsEnabled = false;
	vkCtx.graphicsCheckpointStageMask = 0;
	vkCtx.transferCheckpointStageMask = 0;
	bool enableDiagnosticCheckpoints = false;
	if ( r_vkDiagnosticCheckpoints.GetBool() && vrDevice < 0 && selected.hasDiagnosticCheckpoints ) {
		uint32_t qfCount = 0;
		vkGetPhysicalDeviceQueueFamilyProperties2( vkCtx.physicalDevice, &qfCount, NULL );
		if ( qfCount > 0 ) {
			std::vector<VkQueueFamilyProperties2> qfProps2( qfCount );
			std::vector<VkQueueFamilyCheckpointProperties2NV> cpProps2( qfCount );
			for ( uint32_t i = 0; i < qfCount; ++i ) {
				memset( &qfProps2[ i ], 0, sizeof( qfProps2[ i ] ) );
				qfProps2[ i ].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
				memset( &cpProps2[ i ], 0, sizeof( cpProps2[ i ] ) );
				cpProps2[ i ].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_CHECKPOINT_PROPERTIES_2_NV;
				qfProps2[ i ].pNext = &cpProps2[ i ];
			}
			vkGetPhysicalDeviceQueueFamilyProperties2( vkCtx.physicalDevice, &qfCount, qfProps2.data() );
			if ( vkCtx.graphicsQueueFamily < qfCount ) {
				vkCtx.graphicsCheckpointStageMask = static_cast<uint64_t>(
						cpProps2[ vkCtx.graphicsQueueFamily ].checkpointExecutionStageMask );
			}
			if ( wantDedicatedTransfer && selected.transferQueueFamily < qfCount ) {
				vkCtx.transferCheckpointStageMask = static_cast<uint64_t>(
						cpProps2[ selected.transferQueueFamily ].checkpointExecutionStageMask );
			}
			// Fallback to specVersion 1 VkQueueFamilyCheckpointPropertiesNV if sync2 stages were zero.
			if ( vkCtx.graphicsCheckpointStageMask == 0 ) {
				std::vector<VkQueueFamilyCheckpointPropertiesNV> cpProps1( qfCount );
				for ( uint32_t i = 0; i < qfCount; ++i ) {
					memset( &qfProps2[ i ], 0, sizeof( qfProps2[ i ] ) );
					qfProps2[ i ].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
					memset( &cpProps1[ i ], 0, sizeof( cpProps1[ i ] ) );
					cpProps1[ i ].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_CHECKPOINT_PROPERTIES_NV;
					qfProps2[ i ].pNext = &cpProps1[ i ];
				}
				vkGetPhysicalDeviceQueueFamilyProperties2( vkCtx.physicalDevice, &qfCount, qfProps2.data() );
				if ( vkCtx.graphicsQueueFamily < qfCount ) {
					vkCtx.graphicsCheckpointStageMask = static_cast<uint64_t>(
							cpProps1[ vkCtx.graphicsQueueFamily ].checkpointExecutionStageMask );
				}
				if ( wantDedicatedTransfer && selected.transferQueueFamily < qfCount ) {
					vkCtx.transferCheckpointStageMask = static_cast<uint64_t>(
							cpProps1[ selected.transferQueueFamily ].checkpointExecutionStageMask );
				}
			}
		}
		if ( vkCtx.graphicsCheckpointStageMask != 0 || ( wantDedicatedTransfer && vkCtx.transferCheckpointStageMask != 0 ) ) {
			enableDiagnosticCheckpoints = true;
			deviceExtensions[ deviceExtensionCount++ ] = VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME;
		}
	}

	// Optional pipeline executable introspection (VK_KHR_pipeline_executable_properties):
	// enabling the device feature has zero runtime cost unless pipelines request
	// VK_PIPELINE_CREATE_CAPTURE_*_BIT_KHR (gated by r_vkPipelineExecutableInfo > 0).
	VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pipeExecFeatures;
	memset( &pipeExecFeatures, 0, sizeof( pipeExecFeatures ) );
	pipeExecFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR;
	bool enablePipelineExecProps = false;
	vkCtx.pipelineExecutablePropertiesSupported = false;
	vkCtx.pipelineExecutablePropertiesEnabled = false;
	if ( vrDevice < 0 && selected.hasPipelineExecutableProperties ) {
		VkPhysicalDeviceFeatures2 pipeExecQuery;
		memset( &pipeExecQuery, 0, sizeof( pipeExecQuery ) );
		pipeExecQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		pipeExecQuery.pNext = &pipeExecFeatures;
		vkGetPhysicalDeviceFeatures2( vkCtx.physicalDevice, &pipeExecQuery );
		pipeExecFeatures.pNext = NULL;
		if ( pipeExecFeatures.pipelineExecutableInfo == VK_TRUE ) {
			vkCtx.pipelineExecutablePropertiesSupported = true;
			enablePipelineExecProps = true;
			deviceExtensions[ deviceExtensionCount++ ] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
			pipeExecFeatures.pNext = tailPNext;
			tailPNext = &pipeExecFeatures;
		}
	}
	features13.pNext = tailPNext;
	void *coreFeaturesChain = enableFeatures12 ? (void *)&features12 : (void *)&features13;
	if ( vkCtx.portabilitySubset ) {
		// the subset feature struct must stay chained on device creation so the
		// implementation sees which optional behaviors the app relies on
		portabilityFeatures.pNext = coreFeaturesChain;
	}

	// Base features: anisotropic filtering for the sampler cache, depth clamp
	// for point-shadow casters, and depth bounds for stencil-volume fill
	// reduction. Every optional feature remains disabled when unsupported.
	VkPhysicalDeviceFeatures supported;
	vkGetPhysicalDeviceFeatures( vkCtx.physicalDevice, &supported );
	VkPhysicalDeviceFeatures2 features2;
	memset( &features2, 0, sizeof( features2 ) );
	features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	// With VK_KHR_portability_subset enabled, an omitted subset feature struct
	// leaves every optional portability behavior DISABLED, so the queried struct
	// (which already carries what the implementation supports) is chained ahead
	// of the 1.3 features to enable them back.
	features2.pNext = vkCtx.portabilitySubset ? (void *)&portabilityFeatures : coreFeaturesChain;
	features2.features.samplerAnisotropy = supported.samplerAnisotropy;
	vkCtx.samplerAnisotropySupported = supported.samplerAnisotropy == VK_TRUE;
	features2.features.depthClamp = supported.depthClamp;
	features2.features.depthBounds = supported.depthBounds;
	features2.features.pipelineStatisticsQuery = supported.pipelineStatisticsQuery && r_vkGpuPipelineStatistics.GetBool();
	vkCtx.pipelineStatisticsEnabled = features2.features.pipelineStatisticsQuery == VK_TRUE;
	if ( r_vkGpuPipelineStatistics.GetBool() ) {
		common->Printf( "Vulkan pipeline statistics: requested=1 enabled=%d\n", vkCtx.pipelineStatisticsEnabled ? 1 : 0 );
	}
	// Stock Quake 4 ships BC1/BC3/BC7 art and R_BinaryImageHeaderSupportedByRenderer
	// rejects generated .bimage files when the renderer denies compression, so the
	// feature is enabled whenever the device has it and reported honestly downstream.
	features2.features.textureCompressionBC = supported.textureCompressionBC;
	// the debug tools' glLineWidth / glPointSize; they draw at 1 without these
	features2.features.wideLines = supported.wideLines;
	features2.features.largePoints = supported.largePoints;
	// r_showShadows 1/3 draws the volumes as wireframe, like GLS_POLYMODE_LINE
	features2.features.fillModeNonSolid = supported.fillModeNonSolid;
	vkCtx.depthClampSupported = supported.depthClamp == VK_TRUE;

	// OpenGL-convention clip depth in hardware. Remapping each projection's
	// depth row reaches the same window depth but rounds differently, which
	// flipped single shadow-boundary and depth-equal pixels against OpenGL.
	VkPhysicalDeviceDepthClipControlFeaturesEXT depthClipFeatures;
	memset( &depthClipFeatures, 0, sizeof( depthClipFeatures ) );
	depthClipFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT;
	bool depthClipControl = false;
	if ( r_vkDepthClipControl.GetBool() && selected.hasDepthClipControl ) {
		VkPhysicalDeviceFeatures2 depthClipQuery;
		memset( &depthClipQuery, 0, sizeof( depthClipQuery ) );
		depthClipQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		depthClipQuery.pNext = &depthClipFeatures;
		vkGetPhysicalDeviceFeatures2( vkCtx.physicalDevice, &depthClipQuery );
		depthClipFeatures.pNext = NULL;
		depthClipControl = depthClipFeatures.depthClipControl == VK_TRUE;
	}
	if ( depthClipControl ) {
		deviceExtensions[ deviceExtensionCount++ ] = VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME;
		depthClipFeatures.pNext = features2.pNext;
		features2.pNext = &depthClipFeatures;
	}
	common->Printf( "Vulkan: clip-space depth %s\n", depthClipControl
			? "[-1, 1] (VK_EXT_depth_clip_control)" : "[0, 1] (remapped projections)" );

	// Every pipeline takes depth test enable, depth write enable, compare op,
	// cull mode, front face and stencil op as core 1.3 dynamic state, which
	// needs no feature. RADV still compiles a fragment shader that writes
	// gl_FragDepth under a dynamic depth test with a separate epilog (the
	// portal-sky mask and both shadow casters), but it creates the device's
	// epilog cache only when extendedDynamicState (or graphics pipeline
	// libraries, shader objects, some EDS3 features) is enabled. Without it
	// the first such draw dereferences a NULL cache (Mesa 26.3.1, #267).
	// Enabling the feature changes nothing else: the same core entry points
	// are called either way.
	VkPhysicalDeviceExtendedDynamicStateFeaturesEXT extendedDynamicStateFeatures;
	memset( &extendedDynamicStateFeatures, 0, sizeof( extendedDynamicStateFeatures ) );
	extendedDynamicStateFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT;
	bool extendedDynamicState = false;
	if ( selected.hasExtendedDynamicState ) {
		VkPhysicalDeviceFeatures2 extendedDynamicStateQuery;
		memset( &extendedDynamicStateQuery, 0, sizeof( extendedDynamicStateQuery ) );
		extendedDynamicStateQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		extendedDynamicStateQuery.pNext = &extendedDynamicStateFeatures;
		vkGetPhysicalDeviceFeatures2( vkCtx.physicalDevice, &extendedDynamicStateQuery );
		extendedDynamicStateFeatures.pNext = NULL;
		extendedDynamicState = extendedDynamicStateFeatures.extendedDynamicState == VK_TRUE;
	}
	if ( extendedDynamicState ) {
		deviceExtensions[ deviceExtensionCount++ ] = VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME;
		extendedDynamicStateFeatures.pNext = features2.pNext;
		features2.pNext = &extendedDynamicStateFeatures;
	}
	common->Printf( "Vulkan: extended dynamic state feature %s\n", extendedDynamicState
			? "enabled (VK_EXT_extended_dynamic_state)" : "unavailable (core 1.3 dynamic state only)" );
	vkCtx.depthBoundsSupported = supported.depthBounds == VK_TRUE;
	vkCtx.textureCompressionBCSupported = supported.textureCompressionBC == VK_TRUE;
	vkCtx.wideLinesSupported = supported.wideLines == VK_TRUE;
	vkCtx.fillModeNonSolidSupported = supported.fillModeNonSolid == VK_TRUE;
	vkCtx.largePointsSupported = supported.largePoints == VK_TRUE;
	common->Printf( "Vulkan: optional depth features clamp=%d bounds=%d, BC texture compression=%d\n",
			vkCtx.depthClampSupported ? 1 : 0,
			vkCtx.depthBoundsSupported ? 1 : 0,
			vkCtx.textureCompressionBCSupported ? 1 : 0 );

	VkDeviceCreateInfo dci;
	memset( &dci, 0, sizeof( dci ) );
	dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	dci.pNext = &features2;
	dci.queueCreateInfoCount = queueInfoCount;
	dci.pQueueCreateInfos = qci;
	dci.enabledExtensionCount = deviceExtensionCount;
	dci.ppEnabledExtensionNames = deviceExtensions;

	res = VK_Device_CreateLogicalDevice( dci, vrDevice >= 0 );
	if ( res != VK_SUCCESS ) {
		common->Warning( "Vulkan: vkCreateDevice failed (%d)", (int)res );
		VK_Device_Shutdown();
		return false;
	}
	volkLoadDevice( vkCtx.device );
	vkCtx.depthClipNegativeOneToOne = depthClipControl;
	vkCtx.bufferDeviceAddressEnabled = enableRayTracing;
	vkCtx.descriptorIndexingEnabled = enableRayTracing;
	vkCtx.scalarBlockLayoutEnabled = enableRayTracing && selected.hasScalarBlockLayout;
	vkCtx.rayTracingSupported = enableRayTracing
			&& vkCreateAccelerationStructureKHR != NULL
			&& vkDestroyAccelerationStructureKHR != NULL
			&& vkGetAccelerationStructureBuildSizesKHR != NULL
			&& vkGetAccelerationStructureDeviceAddressKHR != NULL
			&& vkCmdBuildAccelerationStructuresKHR != NULL
			&& vkCmdCopyAccelerationStructureKHR != NULL
			&& vkCmdWriteAccelerationStructuresPropertiesKHR != NULL;
	if ( enableRayTracing && !vkCtx.rayTracingSupported ) {
		idStr::Copynz( vkCtx.rayTracingUnavailableReason, "Vulkan loader did not resolve acceleration-structure entry points", sizeof( vkCtx.rayTracingUnavailableReason ) );
	}
	if ( vkCtx.rayTracingSupported ) {
		common->Printf( "Vulkan: ray tracing ready (VK_KHR_acceleration_structure, VK_KHR_ray_query, scratchAlign=%u, maxInstances=%llu, bindless=%u, rtPipeline=%d)\n",
				vkCtx.rtMinScratchAlignment,
				static_cast<unsigned long long>( vkCtx.rtMaxInstanceCount ),
				vkCtx.rtMaxBindlessImages,
				vkCtx.rayTracingPipelineSupported ? 1 : 0 );
	} else {
		common->Printf( "Vulkan: ray tracing unavailable (%s)\n", vkCtx.rayTracingUnavailableReason );
	}
	if ( presentTiming && vkWaitForPresentKHR != NULL ) {
		VK_PresentTiming_Start( vkCtx.device );
	}
	vkCtx.presentIdEnabled = enablePresentId;
	vkCtx.lowLatency2Supported = enableLowLatency2
			&& vkSetLatencySleepModeNV != NULL
			&& vkLatencySleepNV != NULL
			&& vkSetLatencyMarkerNV != NULL
			&& vkGetLatencyTimingsNV != NULL
			&& vkWaitSemaphores != NULL;
	vkCtx.antiLagSupported = !vkCtx.lowLatency2Supported && enableAntiLag && vkAntiLagUpdateAMD != NULL;
	vkCtx.latencySleepSemaphore = VK_NULL_HANDLE;
	if ( vkCtx.lowLatency2Supported ) {
		VkSemaphoreTypeCreateInfo timelineInfo;
		memset( &timelineInfo, 0, sizeof( timelineInfo ) );
		timelineInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
		timelineInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
		timelineInfo.initialValue = 0;
		VkSemaphoreCreateInfo semInfo;
		memset( &semInfo, 0, sizeof( semInfo ) );
		semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		semInfo.pNext = &timelineInfo;
		if ( vkCreateSemaphore( vkCtx.device, &semInfo, NULL, &vkCtx.latencySleepSemaphore ) == VK_SUCCESS ) {
			vkLowLatencySleepValue = 0;
			vkLowLatencySleepCount = 0;
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)vkCtx.latencySleepSemaphore, "openQ4.latencySleepSem" );
			common->Printf( "Vulkan: low latency ready (NVIDIA Reflex / VK_NV_low_latency2)\n" );
		} else {
			vkCtx.latencySleepSemaphore = VK_NULL_HANDLE;
			vkCtx.lowLatency2Supported = false;
			common->Warning( "Vulkan: low-latency timeline semaphore creation failed; VK_NV_low_latency2 disabled" );
		}
	} else if ( vkCtx.antiLagSupported ) {
		common->Printf( "Vulkan: low latency ready (AMD Anti-Lag / VK_AMD_anti_lag)\n" );
	} else {
		common->Printf( "Vulkan: low latency unavailable (no VK_NV_low_latency2 or VK_AMD_anti_lag)\n" );
	}
	vkCtx.diagnosticCheckpointsEnabled = enableDiagnosticCheckpoints
			&& vkCmdSetCheckpointNV != NULL
			&& ( vkGetQueueCheckpointData2NV != NULL || vkGetQueueCheckpointDataNV != NULL );
	if ( vkCtx.diagnosticCheckpointsEnabled ) {
		char gfxStages[ 256 ];
		VK_Checkpoint_StageFlags2ToString( vkCtx.graphicsCheckpointStageMask, gfxStages, sizeof( gfxStages ) );
		common->Printf( "Vulkan: diagnostic checkpoints enabled (VK_NV_device_diagnostic_checkpoints, gfxStages=%s [0x%llx], xferStages=0x%llx)\n",
				gfxStages,
				static_cast<unsigned long long>( vkCtx.graphicsCheckpointStageMask ),
				static_cast<unsigned long long>( vkCtx.transferCheckpointStageMask ) );
	} else if ( r_vkDiagnosticCheckpoints.GetBool() ) {
		common->Printf( "Vulkan: diagnostic checkpoints unavailable (%s)\n",
				selected.hasDiagnosticCheckpoints
					? "queue families reported zero checkpoint stage mask or missing entry points"
					: "device lacks VK_NV_device_diagnostic_checkpoints" );
	}
	vkCtx.pipelineExecutablePropertiesEnabled = enablePipelineExecProps
			&& vkGetPipelineExecutablePropertiesKHR != NULL
			&& vkGetPipelineExecutableStatisticsKHR != NULL;
	if ( vkCtx.pipelineExecutablePropertiesEnabled && r_vkPipelineExecutableInfo.GetInteger() > 0 ) {
		common->Printf( "Vulkan: pipeline executable introspection active (VK_KHR_pipeline_executable_properties, mode=%d, disk cache writes paused)\n",
				r_vkPipelineExecutableInfo.GetInteger() );
	} else if ( r_vkPipelineExecutableInfo.GetInteger() > 0 ) {
		common->Printf( "Vulkan: pipeline executable introspection unavailable (device lacks VK_KHR_pipeline_executable_properties)\n" );
	}
	vkGetDeviceQueue( vkCtx.device, vkCtx.graphicsQueueFamily, 0, &vkCtx.graphicsQueue );
	vkCtx.transferQueueFamily = wantDedicatedTransfer ? selected.transferQueueFamily : vkCtx.graphicsQueueFamily;
	vkCtx.transferQueue = VK_NULL_HANDLE;
	vkCtx.transferCommandPool = VK_NULL_HANDLE;
	vkCtx.dedicatedTransferQueueActive = false;
	if ( wantDedicatedTransfer ) {
		vkGetDeviceQueue( vkCtx.device, vkCtx.transferQueueFamily, 0, &vkCtx.transferQueue );
		if ( vkCtx.transferQueue != VK_NULL_HANDLE ) {
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_QUEUE, (uint64_t)vkCtx.transferQueue, "openQ4.transferQueue" );
		}
	}
	vkCtx.computeQueueFamily = wantDedicatedCompute ? selected.computeQueueFamily : vkCtx.graphicsQueueFamily;
	vkCtx.computeTimestampValidBits = wantDedicatedCompute ? selected.computeTimestampValidBits : vkCtx.graphicsTimestampValidBits;
	vkCtx.computeQueue = VK_NULL_HANDLE;
	vkCtx.timelineSemaphoreEnabled = enableTimelineSemaphore
			&& vkWaitSemaphores != NULL
			&& vkGetSemaphoreCounterValue != NULL;
	vkCtx.dedicatedComputeQueueActive = false;
	if ( wantDedicatedCompute && vkCtx.timelineSemaphoreEnabled ) {
		vkGetDeviceQueue( vkCtx.device, vkCtx.computeQueueFamily, 0, &vkCtx.computeQueue );
		if ( vkCtx.computeQueue != VK_NULL_HANDLE ) {
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_QUEUE, (uint64_t)vkCtx.computeQueue, "openQ4.computeQueue" );
		}
	}
	VK_Debug_SetObjectName( VK_OBJECT_TYPE_DEVICE, (uint64_t)vkCtx.device, "openQ4.device" );
	VK_Debug_SetObjectName( VK_OBJECT_TYPE_QUEUE, (uint64_t)vkCtx.graphicsQueue, "openQ4.graphicsQueue" );

	// command pool + per-slot sync
	VkCommandPoolCreateInfo cpci;
	memset( &cpci, 0, sizeof( cpci ) );
	cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	cpci.queueFamilyIndex = vkCtx.graphicsQueueFamily;
	if ( vkCreateCommandPool( vkCtx.device, &cpci, NULL, &vkCtx.commandPool ) != VK_SUCCESS ) {
		common->Warning( "Vulkan: command pool creation failed" );
		VK_Device_Shutdown();
		return false;
	}
	VK_Debug_SetObjectName( VK_OBJECT_TYPE_COMMAND_POOL, (uint64_t)vkCtx.commandPool, "openQ4.frameCommandPool" );

	VkCommandBufferAllocateInfo cbai;
	memset( &cbai, 0, sizeof( cbai ) );
	cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cbai.commandPool = vkCtx.commandPool;
	cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cbai.commandBufferCount = VK_FRAMES_IN_FLIGHT;
	if ( vkAllocateCommandBuffers( vkCtx.device, &cbai, vkCtx.commandBuffers ) != VK_SUCCESS ) {
		common->Warning( "Vulkan: command buffer allocation failed" );
		VK_Device_Shutdown();
		return false;
	}
	for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
		VK_Debug_SetObjectName( VK_OBJECT_TYPE_COMMAND_BUFFER, (uint64_t)vkCtx.commandBuffers[ i ], va( "openQ4.frameCmd[%d]", i ) );
	}

	// Pre-allocate bounded mid-frame split graphics primary command buffers
	// for async compute handoffs (VK-09).
	for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
		VkCommandBufferAllocateInfo splitAlloc;
		memset( &splitAlloc, 0, sizeof( splitAlloc ) );
		splitAlloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		splitAlloc.commandPool = vkCtx.commandPool;
		splitAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		splitAlloc.commandBufferCount = VK_MAX_GFX_SPLIT_SEGMENTS;
		if ( vkAllocateCommandBuffers( vkCtx.device, &splitAlloc, vkCtx.splitCommandBuffers[ i ] ) != VK_SUCCESS ) {
			memset( vkCtx.splitCommandBuffers[ i ], 0, sizeof( vkCtx.splitCommandBuffers[ i ] ) );
			common->Warning( "Vulkan: split graphics command buffer allocation failed; mid-frame async compute splits disabled" );
			break;
		}
		for ( uint32_t s = 0; s < VK_MAX_GFX_SPLIT_SEGMENTS; ++s ) {
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_COMMAND_BUFFER,
					(uint64_t)vkCtx.splitCommandBuffers[ i ][ s ], va( "openQ4.frameSplitCmd[%d][%u]", i, s ) );
		}
	}

	// Per-worker, per-frame-slot command pools for multi-threaded secondary
	// command buffer recording (VK-09). Secondary buffers themselves are lazily
	// allocated in small chunks up to VK_MAX_SECONDARY_CMDS_PER_WORKER and
	// reset via vkResetCommandPool once per slot fence retirement.
	vkParallelStats.Reset();
	vkParallelStats.totalSecondaryCmdsAllocated = 0;
	vkAsyncStats.Reset();
	vkLastGlobalSSAOComputeValue = 0;
	vkLastWaitedGlobalSSAOValue = 0;
	vkPendingPriorFrameSSAOWait = 0;
	{
		const uint32_t jobSlots = ( common != NULL ) ? common->GetMaxJobWorkerSlots() : 2u;
		const uint32_t poolCount = Min( VK_MAX_PARALLEL_RECORD_WORKERS, Max( 2u, jobSlots ) );
		bool poolsOk = true;
		for ( int slot = 0; slot < VK_FRAMES_IN_FLIGHT && poolsOk; ++slot ) {
			for ( uint32_t w = 0; w < poolCount; ++w ) {
				VkCommandPoolCreateInfo wcpci;
				memset( &wcpci, 0, sizeof( wcpci ) );
				wcpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
				wcpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
				wcpci.queueFamilyIndex = vkCtx.graphicsQueueFamily;
				if ( vkCreateCommandPool( vkCtx.device, &wcpci, NULL,
						&vkCtx.workerCommandPools[ slot ][ w ].pool ) != VK_SUCCESS ) {
					poolsOk = false;
					break;
				}
				VK_Debug_SetObjectName( VK_OBJECT_TYPE_COMMAND_POOL,
						(uint64_t)vkCtx.workerCommandPools[ slot ][ w ].pool,
						va( "openQ4.workerPool[%d][%u]", slot, w ) );
			}
		}
		if ( poolsOk ) {
			vkCtx.workerCommandPoolCount = poolCount;
			common->Printf( "Vulkan: parallel secondary recording ready (%u per-worker pools x %d slots, cap %u cmds/worker, r_vkParallelRecord=%d)\n",
					vkCtx.workerCommandPoolCount, VK_FRAMES_IN_FLIGHT, VK_MAX_SECONDARY_CMDS_PER_WORKER,
					r_vkParallelRecord.GetBool() ? 1 : 0 );
		} else {
			for ( int slot = 0; slot < VK_FRAMES_IN_FLIGHT; ++slot ) {
				for ( uint32_t w = 0; w < VK_MAX_PARALLEL_RECORD_WORKERS; ++w ) {
					if ( vkCtx.workerCommandPools[ slot ][ w ].pool != VK_NULL_HANDLE ) {
						vkDestroyCommandPool( vkCtx.device, vkCtx.workerCommandPools[ slot ][ w ].pool, NULL );
						vkCtx.workerCommandPools[ slot ][ w ].pool = VK_NULL_HANDLE;
					}
				}
			}
			vkCtx.workerCommandPoolCount = 0;
			common->Warning( "Vulkan: per-worker command pool creation failed; secondary recording disabled" );
		}
	}

	// Dedicated async compute queue pools + Vulkan 1.2 timeline semaphores (VK-09).
	if ( wantDedicatedCompute && vkCtx.computeQueue != VK_NULL_HANDLE && vkCtx.timelineSemaphoreEnabled ) {
		bool computeOk = true;
		VkSemaphoreTypeCreateInfo timelineType;
		memset( &timelineType, 0, sizeof( timelineType ) );
		timelineType.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
		timelineType.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
		timelineType.initialValue = 0;
		VkSemaphoreCreateInfo timelineInfo;
		memset( &timelineInfo, 0, sizeof( timelineInfo ) );
		timelineInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		timelineInfo.pNext = &timelineType;
		if ( vkCreateSemaphore( vkCtx.device, &timelineInfo, NULL, &vkCtx.ssaoTimeline ) != VK_SUCCESS
				|| vkCreateSemaphore( vkCtx.device, &timelineInfo, NULL, &vkCtx.graphicsTimeline ) != VK_SUCCESS ) {
			computeOk = false;
		} else {
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)vkCtx.ssaoTimeline, "openQ4.ssaoTimeline" );
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)vkCtx.graphicsTimeline, "openQ4.graphicsTimeline" );
		}
		for ( int slot = 0; slot < VK_FRAMES_IN_FLIGHT && computeOk; ++slot ) {
			if ( vkCreateSemaphore( vkCtx.device, &timelineInfo, NULL, &vkCtx.asyncComputeTimelines[ slot ] ) != VK_SUCCESS ) {
				computeOk = false;
				break;
			}
			vkCtx.asyncComputeTimelineValues[ slot ] = 0u;
			char semName[ 64 ];
			idStr::snPrintf( semName, sizeof( semName ), "openQ4.asyncComputeTimeline[%d]", slot );
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)vkCtx.asyncComputeTimelines[ slot ], semName );

			VkCommandPoolCreateInfo ccpci;
			memset( &ccpci, 0, sizeof( ccpci ) );
			ccpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
			ccpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
			ccpci.queueFamilyIndex = vkCtx.computeQueueFamily;
			if ( vkCreateCommandPool( vkCtx.device, &ccpci, NULL, &vkCtx.computeCommandPools[ slot ] ) != VK_SUCCESS ) {
				computeOk = false;
				break;
			}
			char poolName[ 64 ];
			idStr::snPrintf( poolName, sizeof( poolName ), "openQ4.asyncComputePool[%d]", slot );
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_COMMAND_POOL,
					(uint64_t)vkCtx.computeCommandPools[ slot ], poolName );
			VkCommandBufferAllocateInfo ccbai;
			memset( &ccbai, 0, sizeof( ccbai ) );
			ccbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
			ccbai.commandPool = vkCtx.computeCommandPools[ slot ];
			ccbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			ccbai.commandBufferCount = VK_MAX_ASYNC_COMPUTE_BATCHES;
			if ( vkAllocateCommandBuffers( vkCtx.device, &ccbai, vkCtx.computeCommandBuffers[ slot ] ) != VK_SUCCESS ) {
				computeOk = false;
				break;
			}
			for ( uint32_t b = 0; b < VK_MAX_ASYNC_COMPUTE_BATCHES; ++b ) {
				char cmdName[ 64 ];
				idStr::snPrintf( cmdName, sizeof( cmdName ), "openQ4.asyncComputeCmd[%d][%u]", slot, b );
				VK_Debug_SetObjectName( VK_OBJECT_TYPE_COMMAND_BUFFER,
						(uint64_t)vkCtx.computeCommandBuffers[ slot ][ b ], cmdName );
			}
			vkCtx.asyncComputeSlots[ slot ].Reset();
		}
		if ( computeOk ) {
			vkCtx.dedicatedComputeQueueActive = true;
			common->Printf( "Vulkan: dedicated async compute queue active (compute family %u <-> graphics family %u, timeline semaphores ready, r_vkAsyncCompute=%d)\n",
					vkCtx.computeQueueFamily, vkCtx.graphicsQueueFamily, r_vkAsyncCompute.GetBool() ? 1 : 0 );
		} else {
			if ( vkCtx.ssaoTimeline != VK_NULL_HANDLE ) {
				vkDestroySemaphore( vkCtx.device, vkCtx.ssaoTimeline, NULL );
				vkCtx.ssaoTimeline = VK_NULL_HANDLE;
			}
			if ( vkCtx.graphicsTimeline != VK_NULL_HANDLE ) {
				vkDestroySemaphore( vkCtx.device, vkCtx.graphicsTimeline, NULL );
				vkCtx.graphicsTimeline = VK_NULL_HANDLE;
			}
			for ( int slot = 0; slot < VK_FRAMES_IN_FLIGHT; ++slot ) {
				if ( vkCtx.asyncComputeTimelines[ slot ] != VK_NULL_HANDLE ) {
					vkDestroySemaphore( vkCtx.device, vkCtx.asyncComputeTimelines[ slot ], NULL );
					vkCtx.asyncComputeTimelines[ slot ] = VK_NULL_HANDLE;
				}
				vkCtx.asyncComputeTimelineValues[ slot ] = 0u;
				if ( vkCtx.computeCommandPools[ slot ] != VK_NULL_HANDLE ) {
					vkDestroyCommandPool( vkCtx.device, vkCtx.computeCommandPools[ slot ], NULL );
					vkCtx.computeCommandPools[ slot ] = VK_NULL_HANDLE;
				}
				memset( vkCtx.computeCommandBuffers[ slot ], 0, sizeof( vkCtx.computeCommandBuffers[ slot ] ) );
			}
			vkCtx.computeQueue = VK_NULL_HANDLE;
			vkCtx.computeQueueFamily = vkCtx.graphicsQueueFamily;
			vkCtx.dedicatedComputeQueueActive = false;
			common->Warning( "Vulkan: dedicated async compute setup failed; falling back to graphics queue" );
		}
	} else {
		common->Printf( "Vulkan: async compute using single-queue graphics fallback (dedicatedCompute=%d timelineSemaphore=%d vr=%d)\n",
				selected.hasDedicatedComputeQueue ? 1 : 0,
				vkCtx.timelineSemaphoreEnabled ? 1 : 0,
				vrDevice >= 0 ? 1 : 0 );
	}

	// VMA allocator over the volk-loaded entry points
	{
		VmaVulkanFunctions vmaFunctions;
		memset( &vmaFunctions, 0, sizeof( vmaFunctions ) );
		vmaFunctions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
		vmaFunctions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;

		VmaAllocatorCreateInfo aci;
		memset( &aci, 0, sizeof( aci ) );
		aci.physicalDevice = vkCtx.physicalDevice;
		aci.device = vkCtx.device;
		aci.instance = vkCtx.instance;
		aci.pVulkanFunctions = &vmaFunctions;
		aci.vulkanApiVersion = VK_API_VERSION_1_3;
		if ( vkCtx.memoryBudgetEnabled ) {
			aci.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
		}
		if ( vkCtx.bufferDeviceAddressEnabled ) {
			aci.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
		}
		if ( vmaCreateAllocator( &aci, &vkCtx.allocator ) != VK_SUCCESS ) {
			common->Warning( "Vulkan: VMA allocator creation failed" );
			VK_Device_Shutdown();
			return false;
		}
	}

	// double-buffered persistently mapped upload path (2 x 32 MiB)
	{
		VkCommandBuffer uploadCmds[ VK_UPLOAD_RING_SLOTS ];
		VkCommandBufferAllocateInfo ucbai;
		memset( &ucbai, 0, sizeof( ucbai ) );
		ucbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		ucbai.commandPool = vkCtx.commandPool;
		ucbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		ucbai.commandBufferCount = VK_UPLOAD_RING_SLOTS;
		if ( vkAllocateCommandBuffers( vkCtx.device, &ucbai, uploadCmds ) != VK_SUCCESS ) {
			common->Warning( "Vulkan: upload command buffer allocation failed" );
			VK_Device_Shutdown();
			return false;
		}
		VkFenceCreateInfo ufci;
		memset( &ufci, 0, sizeof( ufci ) );
		ufci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
		for ( int s = 0; s < VK_UPLOAD_RING_SLOTS; s++ ) {
			vkUploadSlot_t &slot = vkCtx.uploadSlots[ s ];
			slot.commandBuffer = uploadCmds[ s ];
			if ( vkCreateFence( vkCtx.device, &ufci, NULL, &slot.fence ) != VK_SUCCESS ) {
				common->Warning( "Vulkan: upload fence creation failed" );
				VK_Device_Shutdown();
				return false;
			}
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_COMMAND_BUFFER, (uint64_t)slot.commandBuffer, va( "openQ4.uploadCmd[%d]", s ) );
			VK_Debug_SetObjectName( VK_OBJECT_TYPE_FENCE, (uint64_t)slot.fence, va( "openQ4.uploadFence[%d]", s ) );

			VkBufferCreateInfo bci;
			memset( &bci, 0, sizeof( bci ) );
			bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
			bci.size = VK_UPLOAD_RING_SLOT_BYTES;
			bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
			VmaAllocationCreateInfo vaci;
			memset( &vaci, 0, sizeof( vaci ) );
			vaci.usage = VMA_MEMORY_USAGE_AUTO;
			vaci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
			VmaAllocationInfo allocInfo;
			memset( &allocInfo, 0, sizeof( allocInfo ) );
			if ( vmaCreateBuffer( vkCtx.allocator, &bci, &vaci, &slot.ringBuffer, &slot.ringAllocation, &allocInfo ) == VK_SUCCESS
					&& allocInfo.pMappedData != NULL ) {
				slot.ringMapped = allocInfo.pMappedData;
				slot.ringCapacity = VK_UPLOAD_RING_SLOT_BYTES;
				VK_Debug_SetObjectName( VK_OBJECT_TYPE_BUFFER, (uint64_t)slot.ringBuffer, va( "openQ4.uploadRing[%d]", s ) );
			} else {
				if ( slot.ringBuffer != VK_NULL_HANDLE ) {
					vmaDestroyBuffer( vkCtx.allocator, slot.ringBuffer, slot.ringAllocation );
				}
				slot.ringBuffer = VK_NULL_HANDLE;
				slot.ringAllocation = NULL;
				slot.ringMapped = NULL;
				slot.ringCapacity = 0;
			}
		}
		vkCtx.uploadActiveSlot = 0;

		if ( wantDedicatedTransfer && vkCtx.transferQueue != VK_NULL_HANDLE ) {
			VkCommandPoolCreateInfo tcpci;
			memset( &tcpci, 0, sizeof( tcpci ) );
			tcpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
			tcpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
			tcpci.queueFamilyIndex = vkCtx.transferQueueFamily;
			if ( vkCreateCommandPool( vkCtx.device, &tcpci, NULL, &vkCtx.transferCommandPool ) == VK_SUCCESS ) {
				VK_Debug_SetObjectName( VK_OBJECT_TYPE_COMMAND_POOL, (uint64_t)vkCtx.transferCommandPool, "openQ4.transferCommandPool" );
				VkCommandBuffer transferCmds[ VK_UPLOAD_RING_SLOTS ];
				VkCommandBufferAllocateInfo tcbai;
				memset( &tcbai, 0, sizeof( tcbai ) );
				tcbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
				tcbai.commandPool = vkCtx.transferCommandPool;
				tcbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
				tcbai.commandBufferCount = VK_UPLOAD_RING_SLOTS;
				bool transferSlotsOk = ( vkAllocateCommandBuffers( vkCtx.device, &tcbai, transferCmds ) == VK_SUCCESS );
				VkSemaphoreCreateInfo tsci;
				memset( &tsci, 0, sizeof( tsci ) );
				tsci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
				for ( int s = 0; transferSlotsOk && s < VK_UPLOAD_RING_SLOTS; s++ ) {
					vkUploadSlot_t &slot = vkCtx.uploadSlots[ s ];
					slot.transferCommandBuffer = transferCmds[ s ];
					if ( vkCreateFence( vkCtx.device, &ufci, NULL, &slot.transferFence ) != VK_SUCCESS
							|| vkCreateSemaphore( vkCtx.device, &tsci, NULL, &slot.transferDoneSemaphore ) != VK_SUCCESS ) {
						transferSlotsOk = false;
						break;
					}
					VK_Debug_SetObjectName( VK_OBJECT_TYPE_COMMAND_BUFFER, (uint64_t)slot.transferCommandBuffer, va( "openQ4.transferCmd[%d]", s ) );
					VK_Debug_SetObjectName( VK_OBJECT_TYPE_FENCE, (uint64_t)slot.transferFence, va( "openQ4.transferFence[%d]", s ) );
					VK_Debug_SetObjectName( VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)slot.transferDoneSemaphore, va( "openQ4.transferDoneSem[%d]", s ) );
				}
				if ( transferSlotsOk ) {
					vkCtx.dedicatedTransferQueueActive = true;
					common->Printf( "Vulkan: dedicated transfer queue active (family %u -> graphics family %u)\n",
							vkCtx.transferQueueFamily, vkCtx.graphicsQueueFamily );
				} else {
					common->Warning( "Vulkan: dedicated transfer queue sync setup failed; falling back to graphics queue" );
				}
			}
		} else {
			common->Printf( "Vulkan: texture uploads using graphics queue (family %u, dedicatedTransfer=%d, r_vkDedicatedTransferQueue=%d)\n",
					vkCtx.graphicsQueueFamily, selected.hasDedicatedTransferQueue ? 1 : 0,
					r_vkDedicatedTransferQueue.GetBool() ? 1 : 0 );
		}
	}

	for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
		VkSemaphoreCreateInfo semci;
		memset( &semci, 0, sizeof( semci ) );
		semci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		VkFenceCreateInfo fci;
		memset( &fci, 0, sizeof( fci ) );
		fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
		fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
		if ( vkCreateSemaphore( vkCtx.device, &semci, NULL, &vkCtx.acquireSemaphores[ i ] ) != VK_SUCCESS
				|| vkCreateFence( vkCtx.device, &fci, NULL, &vkCtx.frameFences[ i ] ) != VK_SUCCESS ) {
			common->Warning( "Vulkan: frame sync object creation failed" );
			VK_Device_Shutdown();
			return false;
		}
		VK_Debug_SetObjectName( VK_OBJECT_TYPE_SEMAPHORE, (uint64_t)vkCtx.acquireSemaphores[ i ], va( "openQ4.acquireSem[%d]", i ) );
		VK_Debug_SetObjectName( VK_OBJECT_TYPE_FENCE, (uint64_t)vkCtx.frameFences[ i ], va( "openQ4.frameFence[%d]", i ) );
	}

	if ( vkCtx.debugUtilsEnabled && vkSetDebugUtilsObjectNameEXT != NULL && vkCmdBeginDebugUtilsLabelEXT != NULL ) {
		common->Printf( "Vulkan: VK_EXT_debug_utils active (object names and command-buffer labels enabled)\n" );
	}

	// not fatal if it fails: pipeline creation accepts VK_NULL_HANDLE
	VK_Device_CreatePipelineCache();

	if ( VK_Device_InjectStartupFailure( 3 ) || !VK_Device_CreateSwapchain() ) {
		VK_Device_Shutdown();
		return false;
	}

	VK_Device_RestrictSampleLocationDepthFormats();
	vkCtx.initialized = true;
	VK_LowLatency_PublishAvailabilityCVars();
	presentation.Succeeded();
	return true;
}

/*
====================
VK_Device_Shutdown
====================
*/
void VK_Device_Shutdown( void ) {
	VK_Debug_CloseOpenLabels( VK_NULL_HANDLE );
	vkThreadedRecreatePending = false;
	R_DisplayPresentationShutdown();
	// before the swapchain and device it waits on go away
	VK_PresentTiming_Stop();
	if ( vkCtx.device != VK_NULL_HANDLE ) {
		extern void VK_GuiExecutor_StopAsyncPipelineWarmup( bool mergeBeforeStop );
		VK_GuiExecutor_StopAsyncPipelineWarmup( true );
		vkDeviceWaitIdle( vkCtx.device );
		extern void VK_GpuFrameTiming_Shutdown( void );
		VK_GpuFrameTiming_Shutdown();
	}
	if ( vkCtx.pipelineCache != VK_NULL_HANDLE ) {
		VK_Device_PersistPipelineCache( "this session" );
		vkDestroyPipelineCache( vkCtx.device, vkCtx.pipelineCache, NULL );
		vkCtx.pipelineCache = VK_NULL_HANDLE;
	}
	if ( vkCtx.device != VK_NULL_HANDLE && vkCtx.allocator != NULL ) {
		// the wait-idle above already retired any submitted upload slots; open
		// slots are abandoned because the images they target are destroyed below
		for ( int s = 0; s < VK_UPLOAD_RING_SLOTS; s++ ) {
			vkUploadSlot_t &slot = vkCtx.uploadSlots[ s ];
			for ( int i = 0; i < slot.numOverflow; i++ ) {
				vmaDestroyBuffer( vkCtx.allocator, slot.overflowBuffers[ i ], slot.overflowAllocations[ i ] );
			}
			slot.numOverflow = 0;
			slot.overflowBytes = 0;
			slot.ringUsed = 0;
			slot.ringAllocs = 0;
			slot.open = false;
			slot.inFlight = false;
			if ( slot.ringBuffer != VK_NULL_HANDLE ) {
				vmaDestroyBuffer( vkCtx.allocator, slot.ringBuffer, slot.ringAllocation );
				slot.ringBuffer = VK_NULL_HANDLE;
				slot.ringAllocation = NULL;
				slot.ringMapped = NULL;
				slot.ringCapacity = 0;
			}
		}
		vkCtx.numUploadBatchPending = 0;
		vkCtx.uploadBatchPendingBytes = 0;
		vkCtx.numUploadBatchInFlight = 0;
		vkCtx.uploadBatchOpen = false;
		vkCtx.uploadBatchInFlight = false;
	}
	if ( vkCtx.device != VK_NULL_HANDLE ) {
		// release the D-layer consumers first (images, executor, buffers)
		{
			extern void VK_Image_ShutdownAll( void );
			extern void VK_GuiExecutor_Shutdown( void );
			extern void VK_VertexCache_Shutdown( void );
			VK_GuiExecutor_Shutdown();
			VK_Image_ShutdownAll();
			VK_VertexCache_Shutdown();
		}
		for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
			VK_Device_FlushDeferredDestroys( i );
		}
		vkDeferredDestroyPeakSlot = 0;
		vkDeferredDestroyFlushedTotal = 0;
		VK_Device_DestroySwapchainObjects();
		VK_LowLatency_SendAntiLagOff();
		if ( vkCtx.latencySleepSemaphore != VK_NULL_HANDLE ) {
			vkDestroySemaphore( vkCtx.device, vkCtx.latencySleepSemaphore, NULL );
			vkCtx.latencySleepSemaphore = VK_NULL_HANDLE;
		}
		if ( vkCtx.ssaoTimeline != VK_NULL_HANDLE ) {
			vkDestroySemaphore( vkCtx.device, vkCtx.ssaoTimeline, NULL );
			vkCtx.ssaoTimeline = VK_NULL_HANDLE;
		}
		if ( vkCtx.graphicsTimeline != VK_NULL_HANDLE ) {
			vkDestroySemaphore( vkCtx.device, vkCtx.graphicsTimeline, NULL );
			vkCtx.graphicsTimeline = VK_NULL_HANDLE;
		}
		for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
			if ( vkCtx.asyncComputeTimelines[ i ] != VK_NULL_HANDLE ) {
				vkDestroySemaphore( vkCtx.device, vkCtx.asyncComputeTimelines[ i ], NULL );
				vkCtx.asyncComputeTimelines[ i ] = VK_NULL_HANDLE;
			}
			vkCtx.asyncComputeTimelineValues[ i ] = 0u;
			if ( vkCtx.computeCommandPools[ i ] != VK_NULL_HANDLE ) {
				vkDestroyCommandPool( vkCtx.device, vkCtx.computeCommandPools[ i ], NULL );
				vkCtx.computeCommandPools[ i ] = VK_NULL_HANDLE;
			}
			for ( uint32_t w = 0; w < VK_MAX_PARALLEL_RECORD_WORKERS; ++w ) {
				if ( vkCtx.workerCommandPools[ i ][ w ].pool != VK_NULL_HANDLE ) {
					vkDestroyCommandPool( vkCtx.device, vkCtx.workerCommandPools[ i ][ w ].pool, NULL );
					vkCtx.workerCommandPools[ i ][ w ].pool = VK_NULL_HANDLE;
				}
			}
		}
		vkParallelStats.totalSecondaryCmdsAllocated = 0;
		vkLastGlobalSSAOComputeValue = 0;
		vkLastWaitedGlobalSSAOValue = 0;
		vkPendingPriorFrameSSAOWait = 0;
		for ( int i = 0; i < VK_FRAMES_IN_FLIGHT; i++ ) {
			if ( vkCtx.acquireSemaphores[ i ] != VK_NULL_HANDLE ) {
				vkDestroySemaphore( vkCtx.device, vkCtx.acquireSemaphores[ i ], NULL );
			}
			if ( vkCtx.frameFences[ i ] != VK_NULL_HANDLE ) {
				vkDestroyFence( vkCtx.device, vkCtx.frameFences[ i ], NULL );
			}
		}
		for ( int s = 0; s < VK_UPLOAD_RING_SLOTS; s++ ) {
			if ( vkCtx.uploadSlots[ s ].fence != VK_NULL_HANDLE ) {
				vkDestroyFence( vkCtx.device, vkCtx.uploadSlots[ s ].fence, NULL );
				vkCtx.uploadSlots[ s ].fence = VK_NULL_HANDLE;
			}
			if ( vkCtx.uploadSlots[ s ].transferFence != VK_NULL_HANDLE ) {
				vkDestroyFence( vkCtx.device, vkCtx.uploadSlots[ s ].transferFence, NULL );
				vkCtx.uploadSlots[ s ].transferFence = VK_NULL_HANDLE;
			}
			if ( vkCtx.uploadSlots[ s ].transferDoneSemaphore != VK_NULL_HANDLE ) {
				vkDestroySemaphore( vkCtx.device, vkCtx.uploadSlots[ s ].transferDoneSemaphore, NULL );
				vkCtx.uploadSlots[ s ].transferDoneSemaphore = VK_NULL_HANDLE;
			}
		}
		if ( vkCtx.allocator != NULL ) {
			vmaDestroyAllocator( vkCtx.allocator );
		}
		if ( vkCtx.transferCommandPool != VK_NULL_HANDLE ) {
			vkDestroyCommandPool( vkCtx.device, vkCtx.transferCommandPool, NULL );
			vkCtx.transferCommandPool = VK_NULL_HANDLE;
		}
		if ( vkCtx.commandPool != VK_NULL_HANDLE ) {
			vkDestroyCommandPool( vkCtx.device, vkCtx.commandPool, NULL );
		}
		vkDestroyDevice( vkCtx.device, NULL );
	}
	if ( vkCtx.instance != VK_NULL_HANDLE ) {
		if ( vkCtx.surface != VK_NULL_HANDLE ) {
			vkDestroySurfaceKHR( vkCtx.instance, vkCtx.surface, NULL );
		}
		if ( vkCtx.debugMessenger != VK_NULL_HANDLE && vkDestroyDebugUtilsMessengerEXT != NULL ) {
			vkDestroyDebugUtilsMessengerEXT( vkCtx.instance, vkCtx.debugMessenger, NULL );
		}
		vkDestroyInstance( vkCtx.instance, NULL );
	}
	memset( &vkCtx, 0, sizeof( vkCtx ) );
	VK_PipelineExec_Reset();
	{
		extern void VK_Checkpoint_ResetState( void );
		VK_Checkpoint_ResetState();
	}
	VK_LowLatency_ResetPublishedCVars();
	VK_LowLatency_PublishAvailabilityCVars();
}

/*
====================
VK_Device_AbandonAdapter

Startup's adapter retry. Pipelines a failed adapter compiled are not worth
keeping, and writing them would replace the one cache file with a blob that
the adapter about to be tried discards as foreign.
====================
*/
void VK_Device_AbandonAdapter( void ) {
	vkCtx.pipelineCreationsSincePersist = 0;
	VK_Device_Shutdown();
}

/*
====================
VK_Device_WaitUploadBatch / VK_Device_FlushUploadBatch / VK_Device_BatchedUpload
====================
*/

// staging bytes a single upload batch may own before it is force-flushed
static const VkDeviceSize VK_UPLOAD_BATCH_BYTE_BUDGET = 64u << 20;

static ID_INLINE VkDeviceSize VK_AlignUpSize( VkDeviceSize value, VkDeviceSize align ) {
	if ( align <= 1 ) {
		return value;
	}
	return ( ( value + align - 1 ) / align ) * align;
}

static void VK_Device_SyncUploadSummary( void ) {
	const vkUploadSlot_t &active = vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ];
	vkCtx.uploadBatchOpen = active.open;
	vkCtx.numUploadBatchPending = active.open ? ( active.numOverflow + active.ringAllocs ) : 0;
	vkCtx.uploadBatchPendingBytes = active.open ? ( active.overflowBytes + active.ringUsed ) : 0;

	bool anyInFlight = false;
	int inFlightOverflow = 0;
	for ( int s = 0; s < VK_UPLOAD_RING_SLOTS; s++ ) {
		if ( vkCtx.uploadSlots[ s ].inFlight ) {
			anyInFlight = true;
			inFlightOverflow += vkCtx.uploadSlots[ s ].numOverflow;
		}
	}
	vkCtx.uploadBatchInFlight = anyInFlight;
	vkCtx.numUploadBatchInFlight = inFlightOverflow;
}

static int VK_Device_FindOldestInFlightSlot( void ) {
	int oldest = -1;
	for ( int s = 0; s < VK_UPLOAD_RING_SLOTS; s++ ) {
		if ( !vkCtx.uploadSlots[ s ].inFlight ) {
			continue;
		}
		if ( oldest < 0 || vkCtx.uploadSlots[ s ].serial < vkCtx.uploadSlots[ oldest ].serial ) {
			oldest = s;
		}
	}
	return oldest;
}

static bool VK_Device_RetireUploadSlot( int slotIdx ) {
	vkUploadSlot_t &slot = vkCtx.uploadSlots[ slotIdx ];
	if ( !slot.inFlight || vkCtx.presentationBlocked ) {
		return !vkCtx.presentationBlocked;
	}
	const uint64_t completedBatch = slot.serial;
	const VkDevice completedDevice = vkCtx.device;
	VkFence waitFences[ 2 ];
	uint32_t waitFenceCount = 0;
	waitFences[ waitFenceCount++ ] = slot.fence;
	if ( slot.transferUsed && slot.transferFence != VK_NULL_HANDLE ) {
		waitFences[ waitFenceCount++ ] = slot.transferFence;
	}
	VkResult res = vkWaitForFences( vkCtx.device, waitFenceCount, waitFences, VK_TRUE, UINT64_MAX );
	if ( res != VK_SUCCESS ) { VK_Device_BlockPresentation( RDP_WAIT_FAILED, res, "upload fence wait" ); return false; }
	if ( !completedBatch || slot.serial != completedBatch || vkCtx.device != completedDevice
			|| !slot.inFlight || vkCtx.presentationBlocked ) {
		VK_Device_BlockPresentation( RDP_WAIT_FAILED, VK_ERROR_UNKNOWN, "upload completion identity changed" );
		return false;
	}
	res = vkResetFences( vkCtx.device, waitFenceCount, waitFences );
	if ( res != VK_SUCCESS ) { VK_Device_BlockPresentation( RDP_WAIT_FAILED, res, "upload fence reset" ); return false; }
	if ( !completedBatch || slot.serial != completedBatch || vkCtx.device != completedDevice
			|| !slot.inFlight || vkCtx.presentationBlocked ) {
		VK_Device_BlockPresentation( RDP_WAIT_FAILED, VK_ERROR_UNKNOWN, "upload completion identity changed" );
		return false;
	}
	for ( int i = 0; i < slot.numOverflow; i++ ) {
		vmaDestroyBuffer( vkCtx.allocator, slot.overflowBuffers[ i ], slot.overflowAllocations[ i ] );
	}
	if ( !completedBatch || slot.serial != completedBatch || vkCtx.device != completedDevice
			|| !slot.inFlight || vkCtx.presentationBlocked ) {
		VK_Device_BlockPresentation( RDP_WAIT_FAILED, VK_ERROR_UNKNOWN, "upload completion identity changed" );
		return false;
	}
	slot.numOverflow = 0;
	slot.overflowBytes = 0;
	slot.ringUsed = 0;
	slot.ringAllocs = 0;
	slot.transferUsed = false;
	slot.inFlight = false;
	if ( completedBatch > vkCtx.uploadBatchCompletedSerial ) {
		vkCtx.uploadBatchCompletedSerial = completedBatch;
	}
	VK_Device_SyncUploadSummary();
	return true;
}

static bool VK_Device_EnsureOpenUploadSlot( void ) {
	if ( vkCtx.device == VK_NULL_HANDLE || vkCtx.presentationBlocked ) {
		return false;
	}
	vkUploadSlot_t &cur = vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ];
	if ( cur.commandBuffer == VK_NULL_HANDLE ) {
		return false;
	}
	if ( cur.open ) {
		return true;
	}
	if ( cur.inFlight ) {
		// Prefer switching to a free alternate slot without blocking.
		int target = -1;
		for ( int s = 0; s < VK_UPLOAD_RING_SLOTS; s++ ) {
			if ( !vkCtx.uploadSlots[ s ].inFlight && !vkCtx.uploadSlots[ s ].open
					&& vkCtx.uploadSlots[ s ].commandBuffer != VK_NULL_HANDLE ) {
				target = s;
				break;
			}
		}
		if ( target >= 0 ) {
			vkCtx.uploadActiveSlot = target;
		} else {
			// All slots are in flight: retire the oldest one in FIFO order so
			// uploadBatchCompletedSerial advances monotonically.
			const int oldest = VK_Device_FindOldestInFlightSlot();
			if ( oldest < 0 || !VK_Device_RetireUploadSlot( oldest ) ) {
				return false;
			}
			vkCtx.uploadActiveSlot = oldest;
		}
	}

	vkUploadSlot_t &slot = vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ];
	const uint64_t nextBatch = R_ImagePolicyNewResourceIdentity();
	if ( !nextBatch ) {
		VK_Device_BlockPresentation( RDP_RECORD_FAILED, VK_ERROR_UNKNOWN, "upload observation serial exhausted" );
		return false;
	}
	VkResult res = vkResetCommandBuffer( slot.commandBuffer, 0 );
	if ( res != VK_SUCCESS ) { VK_Device_BlockPresentation( RDP_RECORD_FAILED, res, "upload command reset" ); return false; }
	VkCommandBufferBeginInfo cbbi;
	memset( &cbbi, 0, sizeof( cbbi ) );
	cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	res = vkBeginCommandBuffer( slot.commandBuffer, &cbbi );
	if ( res != VK_SUCCESS ) {
		VK_Device_BlockPresentation( RDP_RECORD_FAILED, res, "upload command begin" );
		return false;
	}
	VK_Checkpoint_Set( slot.commandBuffer, "upload.batch", false, -1, false );
	slot.serial = nextBatch;
	slot.ringUsed = 0;
	slot.ringAllocs = 0;
	slot.numOverflow = 0;
	slot.overflowBytes = 0;
	slot.transferUsed = false;
	slot.open = true;
	vkCtx.uploadBatchSerial = nextBatch;
	VK_Device_SyncUploadSummary();
	return true;
}

bool VK_Device_UploadReady( void ) {
	return vkCtx.device != VK_NULL_HANDLE && !vkCtx.presentationBlocked
		&& vkCtx.uploadSlots[ 0 ].commandBuffer != VK_NULL_HANDLE;
}

void VK_Device_WaitUploadBatch( void ) {
	// the queue and upload command buffers belong to the render thread while a frame is in flight
	R_RenderThread_Sync( "device" );
	if ( !vkCtx.uploadBatchInFlight || vkCtx.presentationBlocked ) {
		return;
	}
	while ( !vkCtx.presentationBlocked ) {
		const int oldest = VK_Device_FindOldestInFlightSlot();
		if ( oldest < 0 ) {
			break;
		}
		if ( !VK_Device_RetireUploadSlot( oldest ) ) {
			break;
		}
	}
}

void VK_Device_PollUploadBatch( void ) {
	R_RenderThread_Sync( "device" );
	if ( !vkCtx.uploadBatchInFlight || vkCtx.presentationBlocked ) {
		return;
	}
	// Retire completed slots strictly in FIFO serial order so uploadBatchCompletedSerial
	// never skips an older unretired batch.
	for ( int iter = 0; iter < VK_UPLOAD_RING_SLOTS && !vkCtx.presentationBlocked; iter++ ) {
		const int oldest = VK_Device_FindOldestInFlightSlot();
		if ( oldest < 0 ) {
			break;
		}
		const VkResult status = vkGetFenceStatus( vkCtx.device, vkCtx.uploadSlots[ oldest ].fence );
		if ( status == VK_NOT_READY ) {
			break;
		}
		if ( status == VK_SUCCESS && vkCtx.uploadSlots[ oldest ].transferUsed
				&& vkCtx.uploadSlots[ oldest ].transferFence != VK_NULL_HANDLE ) {
			const VkResult tStatus = vkGetFenceStatus( vkCtx.device, vkCtx.uploadSlots[ oldest ].transferFence );
			if ( tStatus == VK_NOT_READY ) {
				break;
			}
		}
		// Signaled (VK_SUCCESS) or error (e.g. VK_ERROR_DEVICE_LOST): hand off to
		// RetireUploadSlot so retirement or presentation latching runs in one place.
		if ( !VK_Device_RetireUploadSlot( oldest ) ) {
			break;
		}
	}
}

bool VK_Device_IsUploadBatchComplete( uint64_t batch ) {
	if ( batch == 0 ) {
		return true;
	}
	for ( int s = 0; s < VK_UPLOAD_RING_SLOTS; s++ ) {
		const vkUploadSlot_t &slot = vkCtx.uploadSlots[ s ];
		if ( slot.serial == batch && ( slot.open || slot.inFlight ) ) {
			return false;
		}
	}
	return batch <= vkCtx.uploadBatchCompletedSerial;
}

bool VK_Device_WaitUploadBatchSerial( uint64_t batch ) {
	R_RenderThread_Sync( "device" );
	if ( vkCtx.presentationBlocked ) {
		return false;
	}
	if ( VK_Device_IsUploadBatchComplete( batch ) ) {
		return true;
	}
	// If this batch is still open in the active slot, submit it first.
	if ( vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ].open
			&& vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ].serial == batch ) {
		VK_Device_FlushUploadBatch();
		if ( vkCtx.presentationBlocked ) {
			return false;
		}
	}
	while ( !vkCtx.presentationBlocked && !VK_Device_IsUploadBatchComplete( batch ) ) {
		const int oldest = VK_Device_FindOldestInFlightSlot();
		if ( oldest < 0 ) {
			break;
		}
		if ( !VK_Device_RetireUploadSlot( oldest ) ) {
			return false;
		}
	}
	return !vkCtx.presentationBlocked && VK_Device_IsUploadBatchComplete( batch );
}

void VK_Device_FlushUploadBatch( void ) {
	R_RenderThread_Sync( "device" );
	vkUploadSlot_t &slot = vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ];
	if ( !slot.open || vkCtx.presentationBlocked ) {
		return;
	}
	if ( slot.ringUsed > 0 && slot.ringAllocation != NULL ) {
		const VkResult flushRes = vmaFlushAllocation( vkCtx.allocator, slot.ringAllocation, 0, slot.ringUsed );
		if ( flushRes != VK_SUCCESS ) {
			slot.open = false;
			VK_Device_SyncUploadSummary();
			VK_Device_BlockPresentation( RDP_SUBMIT_FAILED, flushRes, "upload ring flush" );
			return;
		}
	}
	VK_Checkpoint_Set( slot.commandBuffer, "upload.batch", true, -1, false );
	VkResult res = vkEndCommandBuffer( slot.commandBuffer );
	if ( res == VK_SUCCESS && slot.transferUsed ) {
		VK_Checkpoint_Set( slot.transferCommandBuffer, "transfer.batch", true, -1, true );
		res = vkEndCommandBuffer( slot.transferCommandBuffer );
	}
	slot.open = false;
	if ( res != VK_SUCCESS ) {
		VK_Device_SyncUploadSummary();
		VK_Device_BlockPresentation( RDP_RECORD_FAILED, res, "upload command end" );
		return;
	}

	if ( slot.transferUsed ) {
		VkSubmitInfo tsi;
		memset( &tsi, 0, sizeof( tsi ) );
		tsi.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		tsi.commandBufferCount = 1;
		tsi.pCommandBuffers = &slot.transferCommandBuffer;
		tsi.signalSemaphoreCount = 1;
		tsi.pSignalSemaphores = &slot.transferDoneSemaphore;
		res = vkQueueSubmit( vkCtx.transferQueue, 1, &tsi, slot.transferFence );
		if ( res != VK_SUCCESS ) {
			VK_Device_SyncUploadSummary();
			VK_Device_BlockPresentation( RDP_SUBMIT_FAILED, res, "transfer upload batch submit" );
			return;
		}
	}

	const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT
			| VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
			| VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
			| VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
	VkSubmitInfo si;
	memset( &si, 0, sizeof( si ) );
	si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	si.commandBufferCount = 1;
	si.pCommandBuffers = &slot.commandBuffer;
	if ( slot.transferUsed ) {
		si.waitSemaphoreCount = 1;
		si.pWaitSemaphores = &slot.transferDoneSemaphore;
		si.pWaitDstStageMask = &waitStage;
	}
	res = vkQueueSubmit( vkCtx.graphicsQueue, 1, &si, slot.fence );
	if ( res != VK_SUCCESS ) {
		// Device loss does not prove no work was enqueued. Keep staging owned
		// until full shutdown has retired the device instead of freeing it here.
		VK_Device_SyncUploadSummary();
		VK_Device_BlockPresentation( RDP_SUBMIT_FAILED, res, "upload batch submit" );
		return;
	}
	slot.inFlight = true;
	vkCtx.uploadActiveSlot = ( vkCtx.uploadActiveSlot + 1 ) % VK_UPLOAD_RING_SLOTS;
	VK_Device_SyncUploadSummary();
}

bool VK_Device_AllocUploadStaging( VkDeviceSize bytes, VkDeviceSize alignment,
		VkBuffer &outBuffer, VkDeviceSize &outOffset, void *&outMapped ) {
	outBuffer = VK_NULL_HANDLE;
	outOffset = 0;
	outMapped = NULL;
	R_RenderThread_Sync( "device" );
	if ( !VK_Device_UploadReady() || bytes == 0 ) {
		return false;
	}
	const VkDeviceSize align = Max( alignment, (VkDeviceSize)16 );
	vkUploadSlot_t &cur = vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ];
	if ( cur.open ) {
		if ( cur.ringCapacity > 0 && cur.ringBuffer != VK_NULL_HANDLE ) {
			const VkDeviceSize off = VK_AlignUpSize( cur.ringUsed, align );
			if ( off + bytes <= cur.ringCapacity ) {
				cur.ringUsed = off + bytes;
				cur.ringAllocs++;
				outBuffer = cur.ringBuffer;
				outOffset = off;
				outMapped = static_cast<byte *>( cur.ringMapped ) + off;
				VK_Device_SyncUploadSummary();
				return true;
			}
			// Flush the full active slot without waiting and rotate to the alternate slot.
			if ( bytes <= cur.ringCapacity ) {
				VK_Device_FlushUploadBatch();
				if ( vkCtx.presentationBlocked ) {
					return false;
				}
			} else {
				return false;
			}
		} else {
			return false;
		}
	}
	if ( !VK_Device_EnsureOpenUploadSlot() ) {
		return false;
	}
	vkUploadSlot_t &slot = vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ];
	if ( slot.ringBuffer == VK_NULL_HANDLE || slot.ringMapped == NULL || bytes > slot.ringCapacity ) {
		return false;
	}
	const VkDeviceSize off = VK_AlignUpSize( slot.ringUsed, align );
	if ( off + bytes > slot.ringCapacity ) {
		return false;
	}
	slot.ringUsed = off + bytes;
	slot.ringAllocs++;
	outBuffer = slot.ringBuffer;
	outOffset = off;
	outMapped = static_cast<byte *>( slot.ringMapped ) + off;
	VK_Device_SyncUploadSummary();
	return true;
}

static bool VK_Device_EnsureOpenTransferCmd( vkUploadSlot_t &slot ) {
	if ( slot.transferUsed ) {
		return true;
	}
	if ( !vkCtx.dedicatedTransferQueueActive || slot.transferCommandBuffer == VK_NULL_HANDLE ) {
		return false;
	}
	VkResult res = vkResetCommandBuffer( slot.transferCommandBuffer, 0 );
	if ( res != VK_SUCCESS ) {
		VK_Device_BlockPresentation( RDP_RECORD_FAILED, res, "transfer command reset" );
		return false;
	}
	VkCommandBufferBeginInfo cbbi;
	memset( &cbbi, 0, sizeof( cbbi ) );
	cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	res = vkBeginCommandBuffer( slot.transferCommandBuffer, &cbbi );
	if ( res != VK_SUCCESS ) {
		VK_Device_BlockPresentation( RDP_RECORD_FAILED, res, "transfer command begin" );
		return false;
	}
	VK_Checkpoint_Set( slot.transferCommandBuffer, "transfer.batch", false, -1, true );
	slot.transferUsed = true;
	return true;
}

bool VK_Device_RecordTransferUpload( vkImmediateRecord_t recordTransfer,
		vkImmediateRecord_t recordAcquire, void *user, uint64_t *acceptedBatch ) {
	R_RenderThread_Sync( "device" );
	if ( !VK_Device_EnsureOpenUploadSlot() ) {
		return false;
	}
	vkUploadSlot_t &slot = vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ];
	if ( !VK_Device_EnsureOpenTransferCmd( slot ) ) {
		return false;
	}
	recordTransfer( slot.transferCommandBuffer, user );
	recordAcquire( slot.commandBuffer, user );
	if ( acceptedBatch ) {
		*acceptedBatch = slot.serial;
	}
	if ( slot.ringUsed >= slot.ringCapacity
			|| slot.numOverflow >= VK_MAX_UPLOAD_BATCH_STAGING
			|| ( slot.ringUsed + slot.overflowBytes ) >= VK_UPLOAD_BATCH_BYTE_BUDGET ) {
		VK_Device_FlushUploadBatch();
	}
	return true;
}

bool VK_Device_BatchedTransferUpload( vkImmediateRecord_t recordTransfer,
		vkImmediateRecord_t recordAcquire, void *user,
		VkBuffer staging, VmaAllocation stagingAllocation, VkDeviceSize stagingBytes, uint64_t* acceptedBatch ) {
	R_RenderThread_Sync( "device" );
	if ( !VK_Device_EnsureOpenUploadSlot() ) {
		return false;
	}
	vkUploadSlot_t &slot = vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ];
	if ( !VK_Device_EnsureOpenTransferCmd( slot ) ) {
		return false;
	}
	recordTransfer( slot.transferCommandBuffer, user );
	recordAcquire( slot.commandBuffer, user );
	if ( acceptedBatch ) {
		*acceptedBatch = slot.serial;
	}
	if ( staging != VK_NULL_HANDLE ) {
		slot.overflowBuffers[ slot.numOverflow ] = staging;
		slot.overflowAllocations[ slot.numOverflow ] = stagingAllocation;
		slot.numOverflow++;
		slot.overflowBytes += stagingBytes;
		VK_Device_SyncUploadSummary();
	}
	if ( slot.numOverflow >= VK_MAX_UPLOAD_BATCH_STAGING
			|| ( slot.ringUsed + slot.overflowBytes ) >= VK_UPLOAD_BATCH_BYTE_BUDGET ) {
		VK_Device_FlushUploadBatch();
	}
	return true;
}

bool VK_Device_RecordUpload( vkImmediateRecord_t record, void *user, uint64_t *acceptedBatch ) {
	R_RenderThread_Sync( "device" );
	if ( !VK_Device_EnsureOpenUploadSlot() ) {
		return false;
	}
	vkUploadSlot_t &slot = vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ];
	record( slot.commandBuffer, user );
	if ( acceptedBatch ) {
		*acceptedBatch = slot.serial;
	}
	if ( slot.ringUsed >= slot.ringCapacity
			|| slot.numOverflow >= VK_MAX_UPLOAD_BATCH_STAGING
			|| ( slot.ringUsed + slot.overflowBytes ) >= VK_UPLOAD_BATCH_BYTE_BUDGET ) {
		VK_Device_FlushUploadBatch();
	}
	return true;
}

bool VK_Device_BatchedUpload( vkImmediateRecord_t record, void *user,
		VkBuffer staging, VmaAllocation stagingAllocation, VkDeviceSize stagingBytes, uint64_t* acceptedBatch ) {
	R_RenderThread_Sync( "device" );
	if ( !VK_Device_EnsureOpenUploadSlot() ) {
		return false;
	}
	vkUploadSlot_t &slot = vkCtx.uploadSlots[ vkCtx.uploadActiveSlot ];
	record( slot.commandBuffer, user );
	if ( acceptedBatch ) {
		*acceptedBatch = slot.serial;
	}

	if ( staging != VK_NULL_HANDLE ) {
		slot.overflowBuffers[ slot.numOverflow ] = staging;
		slot.overflowAllocations[ slot.numOverflow ] = stagingAllocation;
		slot.numOverflow++;
		slot.overflowBytes += stagingBytes;
		VK_Device_SyncUploadSummary();
	}
	if ( slot.numOverflow >= VK_MAX_UPLOAD_BATCH_STAGING
			|| ( slot.ringUsed + slot.overflowBytes ) >= VK_UPLOAD_BATCH_BYTE_BUDGET ) {
		VK_Device_FlushUploadBatch();
	}
	return true;
}

/*
====================
VK_Device_DeferDestroy / VK_Device_FlushDeferredDestroys
====================
*/
void VK_Device_DeferDestroy( VkImage image, VkImageView view, VkBuffer buffer, VmaAllocation allocation,
		VkImageView secondaryView ) {
	R_RenderThread_Sync( "device" );
	if ( image == VK_NULL_HANDLE && view == VK_NULL_HANDLE && secondaryView == VK_NULL_HANDLE
			&& buffer == VK_NULL_HANDLE && allocation == NULL ) {
		return;
	}
	const int slot = vkCtx.recordingSlot;
	vkDeferredDestroy_t entry;
	entry.image = image;
	entry.view = view;
	entry.secondaryView = secondaryView;
	entry.buffer = buffer;
	entry.allocation = allocation;
	if ( vkCtx.numDeferredDestroys[ slot ] < VK_MAX_DEFERRED_DESTROYS ) {
		vkCtx.deferredDestroys[ slot ][ vkCtx.numDeferredDestroys[ slot ]++ ] = entry;
	} else {
		// Overflow follows the same slot fence as the fixed queue. Waiting for
		// the device here would not submit or protect the current frame.
		vkDeferredDestroyOverflow[ slot ].Append( entry );
	}
	const int slotTotal = vkCtx.numDeferredDestroys[ slot ] + vkDeferredDestroyOverflow[ slot ].Num();
	if ( slotTotal > vkDeferredDestroyPeakSlot ) {
		vkDeferredDestroyPeakSlot = slotTotal;
	}
}

void VK_Device_FlushDeferredDestroys( int slot ) {
	// An open or still-in-flight upload batch may reference images this slot
	// is about to release; the slot fence does not cover it, because an open
	// batch is not submitted yet and a polled in-flight batch may still be
	// executing on the GPU. Submit and retire it before destroying anything.
	if ( vkCtx.numDeferredDestroys[ slot ] > 0
			|| vkDeferredDestroyOverflow[ slot ].Num() > 0 ) {
		if ( vkCtx.uploadBatchOpen ) {
			VK_Device_FlushUploadBatch();
		}
		if ( vkCtx.uploadBatchInFlight ) {
			VK_Device_WaitUploadBatch();
		}
	}
	const int fixedCount = vkCtx.numDeferredDestroys[ slot ];
	const int totalCount = fixedCount + vkDeferredDestroyOverflow[ slot ].Num();
	for ( int i = 0; i < totalCount; i++ ) {
		const vkDeferredDestroy_t &entry = i < fixedCount
				? vkCtx.deferredDestroys[ slot ][ i ] : vkDeferredDestroyOverflow[ slot ][ i - fixedCount ];
		if ( entry.view != VK_NULL_HANDLE ) {
			vkDestroyImageView( vkCtx.device, entry.view, NULL );
		}
		if ( entry.secondaryView != VK_NULL_HANDLE && entry.secondaryView != entry.view ) {
			vkDestroyImageView( vkCtx.device, entry.secondaryView, NULL );
		}
		if ( entry.image != VK_NULL_HANDLE && vkCtx.allocator != NULL ) {
			vmaDestroyImage( vkCtx.allocator, entry.image, entry.allocation );
		} else if ( entry.buffer != VK_NULL_HANDLE && vkCtx.allocator != NULL ) {
			vmaDestroyBuffer( vkCtx.allocator, entry.buffer, entry.allocation );
		}
	}
	vkDeferredDestroyFlushedTotal += (uint64_t)totalCount;
	vkCtx.numDeferredDestroys[ slot ] = 0;
	vkDeferredDestroyOverflow[ slot ].Clear();
}

static int vkDebugLabelDepth = 0;

void VK_Debug_SetObjectName( VkObjectType type, uint64_t handle, const char *name ) {
	if ( !vkCtx.debugUtilsEnabled || vkCtx.device == VK_NULL_HANDLE || handle == 0
			|| name == NULL || name[ 0 ] == '\0' || vkSetDebugUtilsObjectNameEXT == NULL ) {
		return;
	}
	VkDebugUtilsObjectNameInfoEXT info;
	memset( &info, 0, sizeof( info ) );
	info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
	info.objectType = type;
	info.objectHandle = handle;
	info.pObjectName = name;
	vkSetDebugUtilsObjectNameEXT( vkCtx.device, &info );
}

bool VK_Debug_BeginLabel( VkCommandBuffer cmd, const char *name, float r, float g, float b, float a ) {
	if ( !vkCtx.debugUtilsEnabled || cmd == VK_NULL_HANDLE || name == NULL || name[ 0 ] == '\0'
			|| vkCmdBeginDebugUtilsLabelEXT == NULL || vkCmdEndDebugUtilsLabelEXT == NULL ) {
		return false;
	}
	VkDebugUtilsLabelEXT label;
	memset( &label, 0, sizeof( label ) );
	label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
	label.pLabelName = name;
	label.color[ 0 ] = r;
	label.color[ 1 ] = g;
	label.color[ 2 ] = b;
	label.color[ 3 ] = a;
	vkCmdBeginDebugUtilsLabelEXT( cmd, &label );
	++vkDebugLabelDepth;
	return true;
}

void VK_Debug_EndLabel( VkCommandBuffer cmd ) {
	if ( vkDebugLabelDepth <= 0 || !vkCtx.debugUtilsEnabled || cmd == VK_NULL_HANDLE
			|| vkCmdEndDebugUtilsLabelEXT == NULL ) {
		return;
	}
	vkCmdEndDebugUtilsLabelEXT( cmd );
	--vkDebugLabelDepth;
}

void VK_Debug_InsertLabel( VkCommandBuffer cmd, const char *name, float r, float g, float b, float a ) {
	if ( !vkCtx.debugUtilsEnabled || cmd == VK_NULL_HANDLE || name == NULL || name[ 0 ] == '\0'
			|| vkCmdInsertDebugUtilsLabelEXT == NULL ) {
		return;
	}
	VkDebugUtilsLabelEXT label;
	memset( &label, 0, sizeof( label ) );
	label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
	label.pLabelName = name;
	label.color[ 0 ] = r;
	label.color[ 1 ] = g;
	label.color[ 2 ] = b;
	label.color[ 3 ] = a;
	vkCmdInsertDebugUtilsLabelEXT( cmd, &label );
}

void VK_Debug_CloseOpenLabels( VkCommandBuffer cmd ) {
	if ( !vkCtx.debugUtilsEnabled || cmd == VK_NULL_HANDLE || vkCmdEndDebugUtilsLabelEXT == NULL ) {
		vkDebugLabelDepth = 0;
		return;
	}
	while ( vkDebugLabelDepth > 0 ) {
		vkCmdEndDebugUtilsLabelEXT( cmd );
		--vkDebugLabelDepth;
	}
}

/*
===============================================================================

	GPU diagnostic checkpoints (VK_NV_device_diagnostic_checkpoints)

	Fixed-capacity POD ring of recent breadcrumbs passed as marker pointers to
	vkCmdSetCheckpointNV. Every marker returned by vkGetQueueCheckpointData2NV
	or vkGetQueueCheckpointDataNV is bounds- and stride-checked against the ring
	before dereferencing so a wrapped or corrupted driver pointer can never
	crash the fault handler.

===============================================================================
*/

static std::mutex vkCheckpointMutex;
static std::mutex vkCheckpointDumpMutex;
static vkCheckpointRing_t vkCheckpointRing;
static bool vkCheckpointRingInitialized = false;

static void VK_Checkpoint_EnsureRingInitLocked( void ) {
	if ( !vkCheckpointRingInitialized ) {
		VK_CheckpointRing_Reset( vkCheckpointRing );
		vkCheckpointRingInitialized = true;
	}
}

void VK_Checkpoint_ResetState( void ) {
	std::lock_guard<std::mutex> lock( vkCheckpointMutex );
	VK_CheckpointRing_Reset( vkCheckpointRing );
	vkCheckpointRingInitialized = true;
}

void VK_Checkpoint_Set( VkCommandBuffer cmd, const char *label,
		bool isEnd, int phase, bool isTransferQueue ) {
	if ( !vkCtx.diagnosticCheckpointsEnabled || vkCtx.presentationBlocked
			|| cmd == VK_NULL_HANDLE || vkCmdSetCheckpointNV == NULL ) {
		return;
	}
	const uint64_t stageMask = isTransferQueue
			? vkCtx.transferCheckpointStageMask
			: vkCtx.graphicsCheckpointStageMask;
	if ( stageMask == 0 ) {
		return;
	}
	const vkCheckpointRecord_t *marker = NULL;
	{
		std::lock_guard<std::mutex> lock( vkCheckpointMutex );
		VK_Checkpoint_EnsureRingInitLocked();
		marker = VK_CheckpointRing_Push( vkCheckpointRing,
				static_cast<int32_t>( backEnd.frameCount ),
				label, isEnd, static_cast<int16_t>( phase ),
				isTransferQueue ? VK_CHECKPOINT_QUEUE_TRANSFER : VK_CHECKPOINT_QUEUE_GRAPHICS );
	}
	if ( marker != NULL ) {
		vkCmdSetCheckpointNV( cmd, marker );
	}
}

static void VK_Checkpoint_DumpSingleQueue( const char *queueName, VkQueue queue, uint64_t stageMask, bool asWarning ) {
	if ( queue == VK_NULL_HANDLE || stageMask == 0 ) {
		return;
	}
	struct queriedMarker_t {
		uint64_t stage;
		const void *marker;
	};
	std::vector<queriedMarker_t> queried;
	bool usedSync2 = false;
	if ( vkGetQueueCheckpointData2NV != NULL ) {
		usedSync2 = true;
		uint32_t count = 0;
		vkGetQueueCheckpointData2NV( queue, &count, NULL );
		if ( count > 0 ) {
			std::vector<VkCheckpointData2NV> data( count );
			for ( uint32_t i = 0; i < count; ++i ) {
				memset( &data[ i ], 0, sizeof( data[ i ] ) );
				data[ i ].sType = VK_STRUCTURE_TYPE_CHECKPOINT_DATA_2_NV;
			}
			vkGetQueueCheckpointData2NV( queue, &count, data.data() );
			queried.reserve( count );
			for ( uint32_t i = 0; i < count; ++i ) {
				queried.push_back( { static_cast<uint64_t>( data[ i ].stage ), data[ i ].pCheckpointMarker } );
			}
		}
	} else if ( vkGetQueueCheckpointDataNV != NULL ) {
		uint32_t count = 0;
		vkGetQueueCheckpointDataNV( queue, &count, NULL );
		if ( count > 0 ) {
			std::vector<VkCheckpointDataNV> data( count );
			for ( uint32_t i = 0; i < count; ++i ) {
				memset( &data[ i ], 0, sizeof( data[ i ] ) );
				data[ i ].sType = VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV;
			}
			vkGetQueueCheckpointDataNV( queue, &count, data.data() );
			queried.reserve( count );
			for ( uint32_t i = 0; i < count; ++i ) {
				queried.push_back( { static_cast<uint64_t>( data[ i ].stage ), data[ i ].pCheckpointMarker } );
			}
		}
	}

	if ( queried.empty() ) {
		if ( asWarning ) {
			common->Warning( "Vulkan checkpoints [%s]: driver reported 0 active checkpoints (%s)",
					queueName, usedSync2 ? "sync2" : "legacy" );
		} else {
			common->Printf( "  queue %s: 0 active checkpoints (%s)\n",
					queueName, usedSync2 ? "sync2" : "legacy" );
		}
		return;
	}

	std::lock_guard<std::mutex> ringLock( vkCheckpointMutex );
	VK_Checkpoint_EnsureRingInitLocked();
	for ( size_t i = 0; i < queried.size(); ++i ) {
		char stageBuf[ 128 ];
		VK_Checkpoint_StageFlags2ToString( queried[ i ].stage, stageBuf, sizeof( stageBuf ) );
		const vkCheckpointRecord_t *rec = VK_CheckpointRing_ResolveMarker( vkCheckpointRing, queried[ i ].marker );
		if ( rec != NULL ) {
			if ( asWarning ) {
				common->Warning( "Vulkan checkpoint [%s #%u]: stage=%s seq=%llu frame=%d %s '%s'",
						queueName, static_cast<unsigned int>( i ), stageBuf,
						static_cast<unsigned long long>( rec->sequence ), rec->frameNumber,
						rec->isEnd ? "END" : "BEGIN", rec->label );
			} else {
				common->Printf( "  queue %s [#%u]: stage=%s seq=%llu frame=%d %s '%s'\n",
						queueName, static_cast<unsigned int>( i ), stageBuf,
						static_cast<unsigned long long>( rec->sequence ), rec->frameNumber,
						rec->isEnd ? "END" : "BEGIN", rec->label );
			}
		} else {
			if ( asWarning ) {
				common->Warning( "Vulkan checkpoint [%s #%u]: stage=%s marker=%p (untracked/wrapped)",
						queueName, static_cast<unsigned int>( i ), stageBuf, queried[ i ].marker );
			} else {
				common->Printf( "  queue %s [#%u]: stage=%s marker=%p (untracked/wrapped)\n",
						queueName, static_cast<unsigned int>( i ), stageBuf, queried[ i ].marker );
			}
		}
	}
}

void VK_Checkpoint_DumpQueues( const char *reason ) {
	if ( !vkCtx.diagnosticCheckpointsEnabled || vkCtx.device == VK_NULL_HANDLE ) {
		return;
	}
	// External synchronization on VkQueue: join the render thread if called from main thread.
	if ( !R_RenderThread_OnRenderThread() ) {
		R_RenderThread_Sync( "vulkan checkpoints" );
	}
	std::lock_guard<std::mutex> dumpLock( vkCheckpointDumpMutex );
	common->Warning( "Vulkan diagnostic checkpoints dump (reason: %s):",
			( reason != NULL && reason[ 0 ] != '\0' ) ? reason : "device lost" );
	VK_Checkpoint_DumpSingleQueue( "graphics", vkCtx.graphicsQueue, vkCtx.graphicsCheckpointStageMask, true );
	if ( vkCtx.dedicatedTransferQueueActive && vkCtx.transferQueue != VK_NULL_HANDLE ) {
		VK_Checkpoint_DumpSingleQueue( "transfer", vkCtx.transferQueue, vkCtx.transferCheckpointStageMask, true );
	}
	vkCheckpointRecord_t recent[ 16 ];
	int count = 0;
	{
		std::lock_guard<std::mutex> ringLock( vkCheckpointMutex );
		VK_Checkpoint_EnsureRingInitLocked();
		count = VK_CheckpointRing_CopyRecent( vkCheckpointRing, recent, 16 );
	}
	common->Printf( "Vulkan diagnostic checkpoints: last %d recorded CPU-side breadcrumbs:\n", count );
	for ( int i = 0; i < count; ++i ) {
		common->Printf( "  #%llu frame=%d queue=%s %-5s %s\n",
				static_cast<unsigned long long>( recent[ i ].sequence ),
				recent[ i ].frameNumber,
				recent[ i ].queueKind == VK_CHECKPOINT_QUEUE_TRANSFER ? "xfer" : "gfx",
				recent[ i ].isEnd ? "END" : "BEGIN",
				recent[ i ].label );
	}
}

void VK_Checkpoint_PrintInfo( int recentCount ) {
	if ( !R_RenderThread_OnRenderThread() ) {
		R_RenderThread_Sync( "vulkan checkpoints" );
	}
	if ( recentCount < 1 ) recentCount = 1;
	if ( recentCount > 128 ) recentCount = 128;

	char gfxStages[ 256 ];
	char xferStages[ 256 ];
	VK_Checkpoint_StageFlags2ToString( vkCtx.graphicsCheckpointStageMask, gfxStages, sizeof( gfxStages ) );
	VK_Checkpoint_StageFlags2ToString( vkCtx.transferCheckpointStageMask, xferStages, sizeof( xferStages ) );

	uint64_t totalRecorded = 0;
	vkCheckpointRecord_t recent[ 128 ];
	int copied = 0;
	{
		std::lock_guard<std::mutex> ringLock( vkCheckpointMutex );
		VK_Checkpoint_EnsureRingInitLocked();
		totalRecorded = vkCheckpointRing.totalRecorded;
		copied = VK_CheckpointRing_CopyRecent( vkCheckpointRing, recent, recentCount );
	}

	common->Printf( "Vulkan diagnostic checkpoints (VK_NV_device_diagnostic_checkpoints): supported=%d enabled=%d r_vkDiagnosticCheckpoints=%d recorded=%llu\n",
			vkCtx.diagnosticCheckpointsSupported ? 1 : 0,
			vkCtx.diagnosticCheckpointsEnabled ? 1 : 0,
			r_vkDiagnosticCheckpoints.GetBool() ? 1 : 0,
			static_cast<unsigned long long>( totalRecorded ) );
	if ( !vkCtx.diagnosticCheckpointsSupported ) {
		common->Printf( "  Extension unavailable on this GPU/driver.\n" );
		return;
	}
	if ( !vkCtx.diagnosticCheckpointsEnabled ) {
		common->Printf( "  Disabled on active device. Set 'r_vkDiagnosticCheckpoints 1' and run 'vid_restart' to activate.\n" );
		return;
	}
	common->Printf( "  gfxStages=%s (0x%llx) xferStages=%s (0x%llx)\n",
			gfxStages, static_cast<unsigned long long>( vkCtx.graphicsCheckpointStageMask ),
			xferStages, static_cast<unsigned long long>( vkCtx.transferCheckpointStageMask ) );
	{
		std::lock_guard<std::mutex> dumpLock( vkCheckpointDumpMutex );
		VK_Checkpoint_DumpSingleQueue( "graphics", vkCtx.graphicsQueue, vkCtx.graphicsCheckpointStageMask, false );
		if ( vkCtx.dedicatedTransferQueueActive && vkCtx.transferQueue != VK_NULL_HANDLE ) {
			VK_Checkpoint_DumpSingleQueue( "transfer", vkCtx.transferQueue, vkCtx.transferCheckpointStageMask, false );
		}
	}
	common->Printf( "  Recent recorded breadcrumbs (showing %d of %llu):\n",
			copied, static_cast<unsigned long long>( totalRecorded ) );
	for ( int i = 0; i < copied; ++i ) {
		common->Printf( "    seq=%llu frame=%d queue=%s %-5s %s\n",
				static_cast<unsigned long long>( recent[ i ].sequence ),
				recent[ i ].frameNumber,
				recent[ i ].queueKind == VK_CHECKPOINT_QUEUE_TRANSFER ? "xfer" : "gfx",
				recent[ i ].isEnd ? "END" : "BEGIN",
				recent[ i ].label );
	}
}

/*
===============================================================================

	Pipeline executable properties (VK_KHR_pipeline_executable_properties)

	Snapshots driver-reported executable stages, subgroup sizes, compiler
	statistics (register usage, spills, instruction counts, occupancy), and
	optional internal representations / ISA immediately at pipeline creation so
	destroyed or recreated pipelines can never leave dangling handles.

===============================================================================
*/

static const size_t VK_PIPE_EXEC_MAX_PIPELINES = 1024;
static const size_t VK_PIPE_EXEC_MAX_IR_BYTES_PER_ENTRY = 256u * 1024u;
static const size_t VK_PIPE_EXEC_MAX_IR_TOTAL_BYTES = 16u * 1024u * 1024u;

struct vkPipeExecStatSnapshot_t {
	std::string name;
	std::string description;
	vkPipelineExecStatFormat_t format;
	uint32_t b32;
	int64_t i64;
	uint64_t u64;
	double f64;
};

struct vkPipeExecIRSnapshot_t {
	std::string name;
	std::string description;
	bool isText;
	bool truncated;
	size_t originalBytes;
	std::string text;
};

struct vkPipeExecExecutableSnapshot_t {
	std::string name;
	std::string description;
	uint32_t stages;
	uint32_t subgroupSize;
	std::vector<vkPipeExecStatSnapshot_t> stats;
	std::vector<vkPipeExecIRSnapshot_t> irs;
};

struct vkPipeExecPipelineSnapshot_t {
	std::string name;
	bool isCompute;
	uint64 createUs;
	bool capturedIR;
	std::vector<vkPipeExecExecutableSnapshot_t> executables;
};

static std::mutex vkPipelineExecMutex;
static std::vector<vkPipeExecPipelineSnapshot_t> vkPipelineExecSnapshots;
static size_t vkPipelineExecStoredIRBytes = 0;
static uint32_t vkPipelineExecDroppedCount = 0;

VkPipelineCreateFlags VK_PipelineExec_CreateFlags( bool isWarmup ) {
	if ( isWarmup || !vkCtx.pipelineExecutablePropertiesEnabled ) {
		return 0;
	}
	const int mode = r_vkPipelineExecutableInfo.GetInteger();
	if ( mode <= 0 ) {
		return 0;
	}
	VkPipelineCreateFlags flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
	if ( mode >= 2 ) {
		flags |= VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
	}
	return flags;
}

bool VK_PipelineExec_ShouldBypassCache( void ) {
	return vkCtx.pipelineExecutablePropertiesEnabled && r_vkPipelineExecutableInfo.GetInteger() > 0;
}

void VK_PipelineExec_Reset( void ) {
	std::lock_guard<std::mutex> lock( vkPipelineExecMutex );
	vkPipelineExecSnapshots.clear();
	vkPipelineExecStoredIRBytes = 0;
	vkPipelineExecDroppedCount = 0;
}

void VK_PipelineExec_Capture( VkPipeline pipeline, const char *name,
		bool isCompute, uint64 createUs, VkPipelineCreateFlags usedFlags ) {
	if ( pipeline == VK_NULL_HANDLE || vkCtx.device == VK_NULL_HANDLE ) {
		return;
	}
	if ( name != NULL && name[ 0 ] != '\0' ) {
		VK_Debug_SetObjectName( VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>( pipeline ), name );
	}
	if ( !vkCtx.pipelineExecutablePropertiesEnabled
			|| ( usedFlags & VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR ) == 0
			|| vkGetPipelineExecutablePropertiesKHR == NULL ) {
		return;
	}

	VkPipelineInfoKHR pipeInfo;
	memset( &pipeInfo, 0, sizeof( pipeInfo ) );
	pipeInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR;
	pipeInfo.pipeline = pipeline;

	uint32_t execCount = 0;
	if ( vkGetPipelineExecutablePropertiesKHR( vkCtx.device, &pipeInfo, &execCount, NULL ) != VK_SUCCESS
			|| execCount == 0 ) {
		return;
	}
	std::vector<VkPipelineExecutablePropertiesKHR> props( execCount );
	for ( uint32_t i = 0; i < execCount; ++i ) {
		memset( &props[ i ], 0, sizeof( props[ i ] ) );
		props[ i ].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
	}
	const VkResult propRes = vkGetPipelineExecutablePropertiesKHR( vkCtx.device, &pipeInfo, &execCount, props.data() );
	if ( propRes != VK_SUCCESS && propRes != VK_INCOMPLETE ) {
		return;
	}

	const bool wantIR = ( ( usedFlags & VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR ) != 0 )
			&& vkGetPipelineExecutableInternalRepresentationsKHR != NULL;

	vkPipeExecPipelineSnapshot_t snap;
	snap.name = ( name != NULL && name[ 0 ] != '\0' ) ? name : ( isCompute ? "comp/unnamed" : "gfx/unnamed" );
	snap.isCompute = isCompute;
	snap.createUs = createUs;
	snap.capturedIR = wantIR;
	snap.executables.reserve( execCount );

	size_t localIRBudget = 0;
	{
		std::lock_guard<std::mutex> lock( vkPipelineExecMutex );
		if ( vkPipelineExecSnapshots.size() >= VK_PIPE_EXEC_MAX_PIPELINES ) {
			++vkPipelineExecDroppedCount;
			return;
		}
		if ( vkPipelineExecStoredIRBytes < VK_PIPE_EXEC_MAX_IR_TOTAL_BYTES ) {
			localIRBudget = VK_PIPE_EXEC_MAX_IR_TOTAL_BYTES - vkPipelineExecStoredIRBytes;
		}
	}

	size_t addedIRBytes = 0;
	for ( uint32_t e = 0; e < execCount; ++e ) {
		vkPipeExecExecutableSnapshot_t execSnap;
		props[ e ].name[ VK_MAX_DESCRIPTION_SIZE - 1 ] = '\0';
		props[ e ].description[ VK_MAX_DESCRIPTION_SIZE - 1 ] = '\0';
		execSnap.name = props[ e ].name;
		execSnap.description = props[ e ].description;
		execSnap.stages = static_cast<uint32_t>( props[ e ].stages );
		execSnap.subgroupSize = props[ e ].subgroupSize;

		VkPipelineExecutableInfoKHR execInfo;
		memset( &execInfo, 0, sizeof( execInfo ) );
		execInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR;
		execInfo.pipeline = pipeline;
		execInfo.executableIndex = e;

		if ( vkGetPipelineExecutableStatisticsKHR != NULL ) {
			uint32_t statCount = 0;
			if ( vkGetPipelineExecutableStatisticsKHR( vkCtx.device, &execInfo, &statCount, NULL ) == VK_SUCCESS
					&& statCount > 0 ) {
				std::vector<VkPipelineExecutableStatisticKHR> stats( statCount );
				for ( uint32_t s = 0; s < statCount; ++s ) {
					memset( &stats[ s ], 0, sizeof( stats[ s ] ) );
					stats[ s ].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
				}
				const VkResult statRes = vkGetPipelineExecutableStatisticsKHR(
						vkCtx.device, &execInfo, &statCount, stats.data() );
				if ( statRes == VK_SUCCESS || statRes == VK_INCOMPLETE ) {
					execSnap.stats.reserve( statCount );
					for ( uint32_t s = 0; s < statCount; ++s ) {
						stats[ s ].name[ VK_MAX_DESCRIPTION_SIZE - 1 ] = '\0';
						stats[ s ].description[ VK_MAX_DESCRIPTION_SIZE - 1 ] = '\0';
						vkPipeExecStatSnapshot_t st = {};
						st.name = stats[ s ].name;
						st.description = stats[ s ].description;
						st.format = static_cast<vkPipelineExecStatFormat_t>( stats[ s ].format );
						switch ( stats[ s ].format ) {
							case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
								st.b32 = stats[ s ].value.b32;
								break;
							case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
								st.i64 = stats[ s ].value.i64;
								break;
							case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
								st.u64 = stats[ s ].value.u64;
								break;
							case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR:
								st.f64 = stats[ s ].value.f64;
								break;
							default:
								break;
						}
						execSnap.stats.push_back( std::move( st ) );
					}
				}
			}
		}

		if ( wantIR ) {
			uint32_t irCount = 0;
			if ( vkGetPipelineExecutableInternalRepresentationsKHR( vkCtx.device, &execInfo, &irCount, NULL ) == VK_SUCCESS
					&& irCount > 0 ) {
				std::vector<VkPipelineExecutableInternalRepresentationKHR> irs( irCount );
				for ( uint32_t r = 0; r < irCount; ++r ) {
					memset( &irs[ r ], 0, sizeof( irs[ r ] ) );
					irs[ r ].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR;
				}
				// Pass 1: query names, text flags, and required byte sizes (pData == NULL).
				const VkResult metaRes = vkGetPipelineExecutableInternalRepresentationsKHR(
						vkCtx.device, &execInfo, &irCount, irs.data() );
				if ( metaRes == VK_SUCCESS || metaRes == VK_INCOMPLETE ) {
					std::vector<std::string> textBuffers( irCount );
					std::vector<size_t> origSizes( irCount, 0 );
					std::vector<bool> truncatedFlags( irCount, false );
					bool needPayloadFetch = false;
					for ( uint32_t r = 0; r < irCount; ++r ) {
						origSizes[ r ] = irs[ r ].dataSize;
						irs[ r ].pData = NULL;
						if ( irs[ r ].isText == VK_TRUE && origSizes[ r ] > 0 && addedIRBytes < localIRBudget ) {
							const size_t remaining = localIRBudget - addedIRBytes;
							size_t allocBytes = origSizes[ r ];
							if ( allocBytes > VK_PIPE_EXEC_MAX_IR_BYTES_PER_ENTRY ) {
								allocBytes = VK_PIPE_EXEC_MAX_IR_BYTES_PER_ENTRY;
								truncatedFlags[ r ] = true;
							}
							if ( allocBytes > remaining ) {
								allocBytes = remaining;
								truncatedFlags[ r ] = true;
							}
							if ( allocBytes > 0 ) {
								textBuffers[ r ].assign( allocBytes, '\0' );
								irs[ r ].dataSize = allocBytes;
								irs[ r ].pData = &textBuffers[ r ][ 0 ];
								addedIRBytes += allocBytes;
								needPayloadFetch = true;
							} else {
								irs[ r ].dataSize = 0;
								truncatedFlags[ r ] = true;
							}
						} else {
							irs[ r ].dataSize = 0;
						}
					}
					if ( needPayloadFetch ) {
						(void)vkGetPipelineExecutableInternalRepresentationsKHR(
								vkCtx.device, &execInfo, &irCount, irs.data() );
					}
					execSnap.irs.reserve( irCount );
					for ( uint32_t r = 0; r < irCount; ++r ) {
						irs[ r ].name[ VK_MAX_DESCRIPTION_SIZE - 1 ] = '\0';
						irs[ r ].description[ VK_MAX_DESCRIPTION_SIZE - 1 ] = '\0';
						vkPipeExecIRSnapshot_t irSnap;
						irSnap.name = irs[ r ].name;
						irSnap.description = irs[ r ].description;
						irSnap.isText = irs[ r ].isText == VK_TRUE;
						irSnap.truncated = truncatedFlags[ r ];
						irSnap.originalBytes = origSizes[ r ];
						if ( !textBuffers[ r ].empty() ) {
							const size_t validLen = irs[ r ].dataSize < textBuffers[ r ].size()
									? irs[ r ].dataSize : textBuffers[ r ].size();
							textBuffers[ r ].resize( validLen );
							while ( !textBuffers[ r ].empty() && textBuffers[ r ].back() == '\0' ) {
								textBuffers[ r ].pop_back();
							}
							irSnap.text = std::move( textBuffers[ r ] );
						}
						execSnap.irs.push_back( std::move( irSnap ) );
					}
				}
			}
		}

		snap.executables.push_back( std::move( execSnap ) );
	}

	std::lock_guard<std::mutex> lock( vkPipelineExecMutex );
	if ( vkPipelineExecSnapshots.size() < VK_PIPE_EXEC_MAX_PIPELINES ) {
		vkPipelineExecSnapshots.push_back( std::move( snap ) );
		vkPipelineExecStoredIRBytes += addedIRBytes;
	} else {
		++vkPipelineExecDroppedCount;
	}
}

static bool VK_PipeExec_ContainsCaseInsensitive( const std::string &haystack, const char *needle ) {
	if ( needle == NULL || needle[ 0 ] == '\0' ) {
		return true;
	}
	return idStr::FindText( haystack.c_str(), needle, false ) >= 0;
}

static uint64_t VK_PipeExec_ExtractRegisterMetric( const vkPipeExecExecutableSnapshot_t &exec, std::string &outLabel ) {
	for ( size_t i = 0; i < exec.stats.size(); ++i ) {
		const vkPipeExecStatSnapshot_t &st = exec.stats[ i ];
		if ( idStr::FindText( st.name.c_str(), "register", false ) >= 0
				|| idStr::FindText( st.name.c_str(), "vgpr", false ) >= 0
				|| idStr::FindText( st.name.c_str(), "grf", false ) >= 0 ) {
			outLabel = st.name;
			if ( st.format == VK_PIPE_STAT_UINT64 ) return st.u64;
			if ( st.format == VK_PIPE_STAT_INT64 && st.i64 > 0 ) return static_cast<uint64_t>( st.i64 );
		}
	}
	return 0;
}

static uint64_t VK_PipeExec_ExtractInstructionMetric( const vkPipeExecExecutableSnapshot_t &exec, std::string &outLabel ) {
	for ( size_t i = 0; i < exec.stats.size(); ++i ) {
		const vkPipeExecStatSnapshot_t &st = exec.stats[ i ];
		if ( idStr::FindText( st.name.c_str(), "instruction", false ) >= 0 ) {
			outLabel = st.name;
			if ( st.format == VK_PIPE_STAT_UINT64 ) return st.u64;
			if ( st.format == VK_PIPE_STAT_INT64 && st.i64 > 0 ) return static_cast<uint64_t>( st.i64 );
		}
	}
	return 0;
}

void VK_PipelineExec_PrintStats( const char *filter, bool dumpIR ) {
	if ( !R_RenderThread_OnRenderThread() ) {
		R_RenderThread_Sync( "vulkan pipeline stats" );
	}
	std::vector<vkPipeExecPipelineSnapshot_t> snapshotCopy;
	size_t storedIRBytes = 0;
	uint32_t droppedCount = 0;
	{
		std::lock_guard<std::mutex> lock( vkPipelineExecMutex );
		snapshotCopy = vkPipelineExecSnapshots;
		storedIRBytes = vkPipelineExecStoredIRBytes;
		droppedCount = vkPipelineExecDroppedCount;
	}

	size_t totalExecs = 0;
	for ( size_t i = 0; i < snapshotCopy.size(); ++i ) {
		totalExecs += snapshotCopy[ i ].executables.size();
	}

	common->Printf( "Vulkan pipeline executables (VK_KHR_pipeline_executable_properties): supported=%d enabled=%d mode=%d pipelines=%u execs=%u irBytes=%llu KiB dropped=%u cache=%s\n",
			vkCtx.pipelineExecutablePropertiesSupported ? 1 : 0,
			vkCtx.pipelineExecutablePropertiesEnabled ? 1 : 0,
			r_vkPipelineExecutableInfo.GetInteger(),
			static_cast<unsigned int>( snapshotCopy.size() ),
			static_cast<unsigned int>( totalExecs ),
			static_cast<unsigned long long>( storedIRBytes / 1024u ),
			droppedCount,
			VK_PipelineExec_ShouldBypassCache() ? "bypassed" : "active" );

	if ( !vkCtx.pipelineExecutablePropertiesSupported || !vkCtx.pipelineExecutablePropertiesEnabled ) {
		common->Printf( "  Extension unavailable on this GPU/driver.\n" );
		return;
	}
	if ( snapshotCopy.empty() ) {
		if ( r_vkPipelineExecutableInfo.GetInteger() <= 0 ) {
			common->Printf( "  Capture is off. Set 'r_vkPipelineExecutableInfo 1' (stats) or '2' (stats+IR) and run 'vid_restart' (or trigger new pipelines).\n" );
		} else {
			common->Printf( "  No pipelines captured yet. Run 'vid_restart' to recapture existing pipelines or load a map.\n" );
		}
		return;
	}

	const bool hasFilter = ( filter != NULL && filter[ 0 ] != '\0' );
	std::vector<size_t> matched;
	for ( size_t i = 0; i < snapshotCopy.size(); ++i ) {
		if ( !hasFilter || VK_PipeExec_ContainsCaseInsensitive( snapshotCopy[ i ].name, filter ) ) {
			matched.push_back( i );
		}
	}
	if ( matched.empty() ) {
		common->Printf( "  No captured pipelines match filter '%s'.\n", filter );
		return;
	}

	if ( dumpIR ) {
		std::string report;
		size_t dumpedTextIRs = 0;
		for ( size_t m = 0; m < matched.size(); ++m ) {
			const vkPipeExecPipelineSnapshot_t &p = snapshotCopy[ matched[ m ] ];
			char header[ 512 ];
			std::snprintf( header, sizeof( header ), "================================================================\nPipeline: %s (%s, %.2f ms)\n================================================================\n",
					p.name.c_str(), p.isCompute ? "compute" : "graphics",
					static_cast<double>( p.createUs ) / 1000.0 );
			report += header;
			for ( size_t e = 0; e < p.executables.size(); ++e ) {
				const vkPipeExecExecutableSnapshot_t &ex = p.executables[ e ];
				char stageBuf[ 64 ];
				VK_PipelineExec_ShaderStageFlagsToString( ex.stages, stageBuf, sizeof( stageBuf ) );
				char exHdr[ 512 ];
				std::snprintf( exHdr, sizeof( exHdr ), "--- Executable [%u] %s (stages=%s subgroup=%u) ---\n",
						static_cast<unsigned int>( e ), ex.name.c_str(), stageBuf, ex.subgroupSize );
				report += exHdr;
				for ( size_t s = 0; s < ex.stats.size(); ++s ) {
					char valBuf[ 64 ];
					VK_PipelineExec_FormatStatValue( ex.stats[ s ].format, ex.stats[ s ].b32,
							ex.stats[ s ].i64, ex.stats[ s ].u64, ex.stats[ s ].f64, valBuf, sizeof( valBuf ) );
					char line[ 512 ];
					std::snprintf( line, sizeof( line ), "  stat %-32s = %s\n", ex.stats[ s ].name.c_str(), valBuf );
					report += line;
				}
				for ( size_t r = 0; r < ex.irs.size(); ++r ) {
					const vkPipeExecIRSnapshot_t &ir = ex.irs[ r ];
					char irHdr[ 512 ];
					std::snprintf( irHdr, sizeof( irHdr ), "  [IR: %s (%s, %llu bytes%s)]\n",
							ir.name.c_str(), ir.isText ? "text" : "binary",
							static_cast<unsigned long long>( ir.originalBytes ),
							ir.truncated ? ", truncated" : "" );
					report += irHdr;
					if ( ir.isText && !ir.text.empty() ) {
						report += ir.text;
						if ( report.back() != '\n' ) {
							report.push_back( '\n' );
						}
						++dumpedTextIRs;
					}
				}
			}
		}
		if ( dumpedTextIRs == 0 ) {
			bool anyCapturedWithIRFlag = false;
			for ( size_t m = 0; m < matched.size(); ++m ) {
				if ( snapshotCopy[ matched[ m ] ].capturedIR ) {
					anyCapturedWithIRFlag = true;
					break;
				}
			}
			if ( anyCapturedWithIRFlag ) {
				common->Printf( "  Driver exposed 0 text internal representations for %u matched pipeline(s) (mode=2 active; some proprietary drivers only expose statistics).\n",
						static_cast<unsigned int>( matched.size() ) );
			} else {
				common->Printf( "  No text internal representations captured for %u matched pipeline(s). Set 'r_vkPipelineExecutableInfo 2' and run 'vid_restart' first.\n",
						static_cast<unsigned int>( matched.size() ) );
			}
			return;
		}
		char token[ 48 ];
		VK_PipelineExec_SanitizeFileToken( hasFilter ? filter : "all", token, sizeof( token ) );
		char relPath[ 128 ];
		std::snprintf( relPath, sizeof( relPath ), "logs/vk_pipeline_ir_%s.txt", token );
		const int written = fileSystem->WriteFile( relPath, report.data(), static_cast<int>( report.size() ), "fs_savepath" );
		if ( written == static_cast<int>( report.size() ) ) {
			common->Printf( "  Wrote %u text IR(s) across %u pipeline(s) (%llu KiB) to %s\n",
					static_cast<unsigned int>( dumpedTextIRs ),
					static_cast<unsigned int>( matched.size() ),
					static_cast<unsigned long long>( ( report.size() + 1023u ) / 1024u ),
					relPath );
		} else {
			common->Warning( "Vulkan pipeline stats: failed writing IR dump to %s", relPath );
		}
		return;
	}

	if ( hasFilter ) {
		common->Printf( "  Detailed view for %u pipeline(s) matching '%s':\n",
				static_cast<unsigned int>( matched.size() ), filter );
		for ( size_t m = 0; m < matched.size(); ++m ) {
			const vkPipeExecPipelineSnapshot_t &p = snapshotCopy[ matched[ m ] ];
			common->Printf( "  [%u] %s (%s, %.2f ms, execs=%u)\n",
					static_cast<unsigned int>( m ), p.name.c_str(),
					p.isCompute ? "compute" : "graphics",
					static_cast<double>( p.createUs ) / 1000.0,
					static_cast<unsigned int>( p.executables.size() ) );
			for ( size_t e = 0; e < p.executables.size(); ++e ) {
				const vkPipeExecExecutableSnapshot_t &ex = p.executables[ e ];
				char stageBuf[ 64 ];
				VK_PipelineExec_ShaderStageFlagsToString( ex.stages, stageBuf, sizeof( stageBuf ) );
				common->Printf( "    exec[%u] stages=%s subgroup=%u name='%s'\n",
						static_cast<unsigned int>( e ), stageBuf, ex.subgroupSize, ex.name.c_str() );
				for ( size_t s = 0; s < ex.stats.size(); ++s ) {
					char valBuf[ 64 ];
					VK_PipelineExec_FormatStatValue( ex.stats[ s ].format, ex.stats[ s ].b32,
							ex.stats[ s ].i64, ex.stats[ s ].u64, ex.stats[ s ].f64, valBuf, sizeof( valBuf ) );
					common->Printf( "      %-32s = %-12s (%s)\n",
							ex.stats[ s ].name.c_str(), valBuf, ex.stats[ s ].description.c_str() );
				}
				for ( size_t r = 0; r < ex.irs.size(); ++r ) {
					const vkPipeExecIRSnapshot_t &ir = ex.irs[ r ];
					common->Printf( "      IR: %-28s type=%-6s bytes=%llu%s\n",
							ir.name.c_str(), ir.isText ? "text" : "binary",
							static_cast<unsigned long long>( ir.originalBytes ),
							ir.truncated ? " (truncated)" : "" );
				}
			}
		}
		return;
	}

	// Compact overview of all captured pipelines + top pressure / compile-time summary.
	struct pressureRow_t {
		std::string pipeline;
		std::string stage;
		std::string statName;
		uint64_t value;
	};
	std::vector<pressureRow_t> pressureRows;
	std::vector<pressureRow_t> instructionRows;
	std::vector<size_t> byCompileTime = matched;

	for ( size_t m = 0; m < matched.size(); ++m ) {
		const vkPipeExecPipelineSnapshot_t &p = snapshotCopy[ matched[ m ] ];
		std::string summary;
		for ( size_t e = 0; e < p.executables.size(); ++e ) {
			const vkPipeExecExecutableSnapshot_t &ex = p.executables[ e ];
			char stageBuf[ 64 ];
			VK_PipelineExec_ShaderStageFlagsToString( ex.stages, stageBuf, sizeof( stageBuf ) );
			if ( !summary.empty() ) summary += " | ";
			summary += stageBuf;
			char sgBuf[ 32 ];
			std::snprintf( sgBuf, sizeof( sgBuf ), "(sg=%u", ex.subgroupSize );
			summary += sgBuf;
			const size_t maxInline = ex.stats.size() < 3u ? ex.stats.size() : 3u;
			for ( size_t s = 0; s < maxInline; ++s ) {
				char valBuf[ 64 ];
				VK_PipelineExec_FormatStatValue( ex.stats[ s ].format, ex.stats[ s ].b32,
						ex.stats[ s ].i64, ex.stats[ s ].u64, ex.stats[ s ].f64, valBuf, sizeof( valBuf ) );
				summary += " ";
				summary += ex.stats[ s ].name;
				summary += "=";
				summary += valBuf;
			}
			if ( !ex.irs.empty() ) {
				char irBuf[ 32 ];
				std::snprintf( irBuf, sizeof( irBuf ), " irs=%u", static_cast<unsigned int>( ex.irs.size() ) );
				summary += irBuf;
			}
			summary += ")";

			std::string regLabel;
			const uint64_t regVal = VK_PipeExec_ExtractRegisterMetric( ex, regLabel );
			if ( regVal > 0 ) {
				pressureRows.push_back( { p.name, stageBuf, regLabel, regVal } );
			}
			std::string instLabel;
			const uint64_t instVal = VK_PipeExec_ExtractInstructionMetric( ex, instLabel );
			if ( instVal > 0 ) {
				instructionRows.push_back( { p.name, stageBuf, instLabel, instVal } );
			}
		}
		common->Printf( "  [%02u] %-40s %6.2f ms  %s\n",
				static_cast<unsigned int>( m ), p.name.c_str(),
				static_cast<double>( p.createUs ) / 1000.0, summary.c_str() );
	}

	if ( !pressureRows.empty() ) {
		std::sort( pressureRows.begin(), pressureRows.end(),
				[]( const pressureRow_t &a, const pressureRow_t &b ) { return a.value > b.value; } );
		const size_t topN = pressureRows.size() < 5u ? pressureRows.size() : 5u;
		common->Printf( "  Top register pressure:\n" );
		for ( size_t i = 0; i < topN; ++i ) {
			common->Printf( "    %u. %-40s [%s] %s=%llu\n",
					static_cast<unsigned int>( i + 1u ), pressureRows[ i ].pipeline.c_str(),
					pressureRows[ i ].stage.c_str(), pressureRows[ i ].statName.c_str(),
					static_cast<unsigned long long>( pressureRows[ i ].value ) );
		}
	}
	if ( !instructionRows.empty() ) {
		std::sort( instructionRows.begin(), instructionRows.end(),
				[]( const pressureRow_t &a, const pressureRow_t &b ) { return a.value > b.value; } );
		const size_t topN = instructionRows.size() < 5u ? instructionRows.size() : 5u;
		common->Printf( "  Top instruction count:\n" );
		for ( size_t i = 0; i < topN; ++i ) {
			common->Printf( "    %u. %-40s [%s] %s=%llu\n",
					static_cast<unsigned int>( i + 1u ), instructionRows[ i ].pipeline.c_str(),
					instructionRows[ i ].stage.c_str(), instructionRows[ i ].statName.c_str(),
					static_cast<unsigned long long>( instructionRows[ i ].value ) );
		}
	}
	std::sort( byCompileTime.begin(), byCompileTime.end(),
			[&]( size_t a, size_t b ) { return snapshotCopy[ a ].createUs > snapshotCopy[ b ].createUs; } );
	const size_t slowN = byCompileTime.size() < 5u ? byCompileTime.size() : 5u;
	common->Printf( "  Slowest pipeline compiles:\n" );
	for ( size_t i = 0; i < slowN; ++i ) {
		const vkPipeExecPipelineSnapshot_t &p = snapshotCopy[ byCompileTime[ i ] ];
		common->Printf( "    %u. %-40s %.2f ms (%s)\n",
				static_cast<unsigned int>( i + 1u ), p.name.c_str(),
				static_cast<double>( p.createUs ) / 1000.0,
				p.isCompute ? "compute" : "graphics" );
	}
}

void VK_Diagnostics_PrintSummary( void ) {
	uint64_t recordedCheckpoints = 0;
	{
		std::lock_guard<std::mutex> lock( vkCheckpointMutex );
		VK_Checkpoint_EnsureRingInitLocked();
		recordedCheckpoints = vkCheckpointRing.totalRecorded;
	}
	size_t pipeCount = 0;
	size_t execCount = 0;
	{
		std::lock_guard<std::mutex> lock( vkPipelineExecMutex );
		pipeCount = vkPipelineExecSnapshots.size();
		for ( size_t i = 0; i < pipeCount; ++i ) {
			execCount += vkPipelineExecSnapshots[ i ].executables.size();
		}
	}
	common->Printf( "Vulkan diagnostics: checkpoints=%s (cvar=%d, recorded=%llu) pipelineExecProps=%s (mode=%d, captured=%u pipelines / %u execs)\n",
			vkCtx.diagnosticCheckpointsEnabled ? "enabled"
				: ( vkCtx.diagnosticCheckpointsSupported ? "supported/off" : "unavailable" ),
			r_vkDiagnosticCheckpoints.GetBool() ? 1 : 0,
			static_cast<unsigned long long>( recordedCheckpoints ),
			vkCtx.pipelineExecutablePropertiesEnabled ? "supported" : "unavailable",
			r_vkPipelineExecutableInfo.GetInteger(),
			static_cast<unsigned int>( pipeCount ),
			static_cast<unsigned int>( execCount ) );
}

/*
===============================================================================

	Multi-threaded secondary command buffer pools & async compute queue (VK-09)

===============================================================================
*/

bool VK_Device_ParallelRecordActive( void ) {
	return vkCtx.initialized
			&& vkCtx.device != VK_NULL_HANDLE
			&& vkCtx.workerCommandPoolCount >= 2u
			&& r_vkParallelRecord.GetBool()
			&& common != NULL
			&& common->GetParallelWorkerCountForLane( JOB_LANE_FOREGROUND ) >= 1;
}

int VK_Device_ParallelRecordMinDraws( void ) {
	return Max( 2, r_vkParallelRecordMinDraws.GetInteger() );
}

int VK_Device_ParallelRecordMaxWorkers( void ) {
	const int req = idMath::ClampInt( 1, static_cast<int>( VK_MAX_PARALLEL_RECORD_WORKERS ),
			r_vkParallelRecordMaxWorkers.GetInteger() );
	const int poolCap = static_cast<int>( vkCtx.workerCommandPoolCount );
	return Min( req, poolCap );
}

bool VK_Device_AcquireWorkerSecondaryCmds( int slot, int bucketCount, VkCommandBuffer *outCmds ) {
	if ( !vkCtx.initialized || vkCtx.device == VK_NULL_HANDLE || outCmds == NULL
			|| slot < 0 || slot >= VK_FRAMES_IN_FLIGHT
			|| bucketCount < 2 || bucketCount > static_cast<int>( vkCtx.workerCommandPoolCount ) ) {
		return false;
	}
	for ( int b = 0; b < bucketCount; ++b ) {
		const vkWorkerCommandPool_t &pool = vkCtx.workerCommandPools[ slot ][ b ];
		if ( pool.pool == VK_NULL_HANDLE || pool.usedCount >= VK_MAX_SECONDARY_CMDS_PER_WORKER ) {
			++vkParallelStats.fallbacksCapacity;
			return false;
		}
	}
	for ( int b = 0; b < bucketCount; ++b ) {
		vkWorkerCommandPool_t &pool = vkCtx.workerCommandPools[ slot ][ b ];
		if ( pool.usedCount >= pool.allocatedCount ) {
			const uint32_t remaining = VK_MAX_SECONDARY_CMDS_PER_WORKER - pool.allocatedCount;
			const uint32_t chunk = Min( VK_SECONDARY_CMD_ALLOC_CHUNK, remaining );
			if ( chunk == 0u ) {
				++vkParallelStats.fallbacksCapacity;
				return false;
			}
			VkCommandBufferAllocateInfo cbai;
			memset( &cbai, 0, sizeof( cbai ) );
			cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
			cbai.commandPool = pool.pool;
			cbai.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
			cbai.commandBufferCount = chunk;
			if ( vkAllocateCommandBuffers( vkCtx.device, &cbai, &pool.cmds[ pool.allocatedCount ] ) != VK_SUCCESS ) {
				++vkParallelStats.fallbacksCapacity;
				return false;
			}
			for ( uint32_t k = 0; k < chunk; ++k ) {
				// Not va(): its shared ring is not thread-safe and this runs on the render thread.
				char secName[ 64 ];
				idStr::snPrintf( secName, sizeof( secName ), "openQ4.workerSecCmd[%d][%d][%u]",
						slot, b, pool.allocatedCount + k );
				VK_Debug_SetObjectName( VK_OBJECT_TYPE_COMMAND_BUFFER,
						(uint64_t)pool.cmds[ pool.allocatedCount + k ], secName );
			}
			pool.allocatedCount += chunk;
			vkParallelStats.totalSecondaryCmdsAllocated += chunk;
		}
		outCmds[ b ] = pool.cmds[ pool.usedCount ];
	}
	// Commit reservations only after every bucket succeeded.
	for ( int b = 0; b < bucketCount; ++b ) {
		vkWorkerCommandPool_t &pool = vkCtx.workerCommandPools[ slot ][ b ];
		pool.usedCount++;
		if ( pool.usedCount > vkParallelStats.peakCmdsPerWorkerInSlot ) {
			vkParallelStats.peakCmdsPerWorkerInSlot = pool.usedCount;
		}
	}
	return true;
}

void VK_Device_ResetWorkerCommandPools( int slot ) {
	if ( !vkCtx.initialized || vkCtx.device == VK_NULL_HANDLE
			|| slot < 0 || slot >= VK_FRAMES_IN_FLIGHT ) {
		return;
	}
	for ( uint32_t w = 0; w < vkCtx.workerCommandPoolCount; ++w ) {
		vkWorkerCommandPool_t &pool = vkCtx.workerCommandPools[ slot ][ w ];
		if ( pool.pool != VK_NULL_HANDLE && pool.usedCount > 0u ) {
			const VkResult res = vkResetCommandPool( vkCtx.device, pool.pool, 0 );
			if ( res != VK_SUCCESS ) {
				common->Warning( "Vulkan: vkResetCommandPool failed on worker pool[%d][%u] (%d)",
						slot, w, static_cast<int>( res ) );
			}
			pool.usedCount = 0u;
		}
	}
}

void VK_Device_RecordParallelPassStats( vkParallelPassKind_t kind, int secondaryCount, int drawCount ) {
	std::lock_guard<std::mutex> lock( vkProfilerStatsMutex );
	if ( kind >= 0 && kind < VK_PARALLEL_PASS_KIND_COUNT ) {
		vkParallelStats.passesRecorded[ kind ]++;
	}
	if ( secondaryCount > 0 ) {
		vkParallelStats.secondaryCmdsRecorded += static_cast<uint64_t>( secondaryCount );
	}
	if ( drawCount > 0 ) {
		vkParallelStats.secondaryDrawsRecorded += static_cast<uint64_t>( drawCount );
	}
}

void VK_Device_NoteParallelFallback( bool capacity ) {
	std::lock_guard<std::mutex> lock( vkProfilerStatsMutex );
	if ( capacity ) {
		vkParallelStats.fallbacksCapacity++;
	} else {
		vkParallelStats.fallbacksThreshold++;
	}
}

void VK_Device_SeedSecondaryDynamicState( VkCommandBuffer cmd, VkFrontFace frontFace,
		VkCullModeFlags cullMode, VkBool32 depthTest, VkBool32 depthWrite, VkCompareOp depthCompare ) {
	vkCmdSetDepthTestEnable( cmd, depthTest );
	vkCmdSetDepthWriteEnable( cmd, depthWrite );
	vkCmdSetDepthCompareOp( cmd, depthCompare );
	vkCmdSetCullMode( cmd, cullMode );
	vkCmdSetFrontFace( cmd, frontFace );
	vkCmdSetDepthBiasEnable( cmd, VK_FALSE );
	vkCmdSetDepthBias( cmd, 0.0f, 0.0f, 0.0f );
	if ( vkCtx.depthBoundsSupported ) {
		vkCmdSetDepthBoundsTestEnable( cmd, VK_FALSE );
		vkCmdSetDepthBounds( cmd, 0.0f, 1.0f );
	}
	vkCmdSetStencilTestEnable( cmd, VK_FALSE );
	vkCmdSetStencilOp( cmd, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP,
			VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS );
	vkCmdSetStencilCompareMask( cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 255u );
	vkCmdSetStencilWriteMask( cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 255u );
	vkCmdSetStencilReference( cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 128u );
}

bool VK_Device_AsyncComputeActive( void ) {
	return vkCtx.initialized
			&& vkCtx.dedicatedComputeQueueActive
			&& vkCtx.timelineSemaphoreEnabled
			&& vkCtx.computeQueue != VK_NULL_HANDLE
			&& vkCtx.asyncComputeTimelines[ 0 ] != VK_NULL_HANDLE
			&& vkCtx.ssaoTimeline != VK_NULL_HANDLE
			&& vkCtx.graphicsTimeline != VK_NULL_HANDLE
			&& r_vkAsyncCompute.GetBool();
}

bool VK_Device_AsyncComputeSSAOEnabled( void ) {
	return VK_Device_AsyncComputeActive() && r_vkAsyncComputeSSAO.GetBool();
}

bool VK_Device_AsyncComputeSkinningEnabled( void ) {
	return VK_Device_AsyncComputeActive() && r_vkAsyncComputeSkinning.GetBool();
}

bool VK_Device_AsyncComputeRTEnabled( void ) {
	return VK_Device_AsyncComputeActive() && r_vkAsyncComputeRT.GetBool();
}

void VK_Device_ApplyAsyncComputeBufferSharing( VkBufferCreateInfo &bci, uint32_t queueFamilies[ 2 ] ) {
	if ( !vkCtx.dedicatedComputeQueueActive
			|| vkCtx.computeQueueFamily == vkCtx.graphicsQueueFamily ) {
		return;
	}
	queueFamilies[ 0 ] = vkCtx.graphicsQueueFamily;
	queueFamilies[ 1 ] = vkCtx.computeQueueFamily;
	bci.sharingMode = VK_SHARING_MODE_CONCURRENT;
	bci.queueFamilyIndexCount = 2u;
	bci.pQueueFamilyIndices = queueFamilies;
}

void VK_Device_ApplyAsyncComputeImageSharing( VkImageCreateInfo &ici, uint32_t queueFamilies[ 2 ] ) {
	if ( !vkCtx.dedicatedComputeQueueActive
			|| vkCtx.computeQueueFamily == vkCtx.graphicsQueueFamily ) {
		return;
	}
	queueFamilies[ 0 ] = vkCtx.graphicsQueueFamily;
	queueFamilies[ 1 ] = vkCtx.computeQueueFamily;
	ici.sharingMode = VK_SHARING_MODE_CONCURRENT;
	ici.queueFamilyIndexCount = 2u;
	ici.pQueueFamilyIndices = queueFamilies;
}

VkCommandBuffer VK_Device_BeginAsyncComputeCmd( int slot ) {
	if ( !VK_Device_AsyncComputeActive() || vkCtx.presentationBlocked
			|| slot < 0 || slot >= VK_FRAMES_IN_FLIGHT ) {
		++vkAsyncStats.fallbacksNoQueue;
		return VK_NULL_HANDLE;
	}
	vkAsyncComputeSlotState_t &state = vkCtx.asyncComputeSlots[ slot ];
	if ( state.computeCmdUsed >= VK_MAX_ASYNC_COMPUTE_BATCHES ) {
		++vkAsyncStats.fallbacksBudget;
		return VK_NULL_HANDLE;
	}
	VkCommandBuffer cmd = vkCtx.computeCommandBuffers[ slot ][ state.computeCmdUsed ];
	if ( cmd == VK_NULL_HANDLE ) {
		return VK_NULL_HANDLE;
	}
	VkCommandBufferBeginInfo cbbi;
	memset( &cbbi, 0, sizeof( cbbi ) );
	cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if ( vkBeginCommandBuffer( cmd, &cbbi ) != VK_SUCCESS ) {
		return VK_NULL_HANDLE;
	}
	state.computeCmdUsed++;
	return cmd;
}

uint64_t VK_Device_SubmitAsyncComputeCmd( int slot, VkCommandBuffer computeCmd,
		uint64_t waitGfxTimelineValue, VkPipelineStageFlags2 waitGfxStage,
		VkPipelineStageFlags2 signalComputeStage, VkPipelineStageFlags2 gfxConsumeStage,
		const char *workloadTag, bool waitPriorSlotCompute,
		VkPipelineStageFlags2 waitPriorComputeStage, bool useSSAOTimeline ) {
	if ( computeCmd == VK_NULL_HANDLE || !VK_Device_AsyncComputeActive()
			|| vkCtx.presentationBlocked || slot < 0 || slot >= VK_FRAMES_IN_FLIGHT ) {
		return 0;
	}
	VkSemaphore targetTimeline = useSSAOTimeline
			? vkCtx.ssaoTimeline : vkCtx.asyncComputeTimelines[ slot ];
	if ( targetTimeline == VK_NULL_HANDLE ) {
		return 0;
	}
	const VkResult endRes = vkEndCommandBuffer( computeCmd );
	if ( endRes != VK_SUCCESS ) {
		VK_Device_BlockPresentation( RDP_RECORD_FAILED, endRes,
				workloadTag != NULL ? workloadTag : "async compute command end" );
		return 0;
	}

	const uint64_t priorComputeVal = ( waitPriorSlotCompute && !useSSAOTimeline )
			? vkCtx.asyncComputeSlots[ slot ].submittedComputeValue : 0u;
	const uint64_t signalValue = useSSAOTimeline
			? VK_AsyncCompute_AdvanceTimeline( vkCtx.ssaoTimelineValue )
			: VK_AsyncCompute_AdvanceTimeline( vkCtx.asyncComputeTimelineValues[ slot ] );

	VkSemaphoreSubmitInfo waitInfos[ 2 ];
	memset( waitInfos, 0, sizeof( waitInfos ) );
	uint32_t waitCount = 0u;
	if ( waitGfxTimelineValue > 0u ) {
		waitInfos[ waitCount ].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
		waitInfos[ waitCount ].semaphore = vkCtx.graphicsTimeline;
		waitInfos[ waitCount ].value = waitGfxTimelineValue;
		waitInfos[ waitCount ].stageMask = ( waitGfxStage != 0 ) ? waitGfxStage : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		++waitCount;
	}
	if ( priorComputeVal > 0u ) {
		waitInfos[ waitCount ].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
		waitInfos[ waitCount ].semaphore = vkCtx.asyncComputeTimelines[ slot ];
		waitInfos[ waitCount ].value = priorComputeVal;
		waitInfos[ waitCount ].stageMask = ( waitPriorComputeStage != 0 )
				? waitPriorComputeStage : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		++waitCount;
	}

	VkSemaphoreSubmitInfo signalInfo;
	memset( &signalInfo, 0, sizeof( signalInfo ) );
	signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
	signalInfo.semaphore = targetTimeline;
	signalInfo.value = signalValue;
	signalInfo.stageMask = ( signalComputeStage != 0 ) ? signalComputeStage : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;

	VkCommandBufferSubmitInfo cmdInfo;
	memset( &cmdInfo, 0, sizeof( cmdInfo ) );
	cmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
	cmdInfo.commandBuffer = computeCmd;

	VkSubmitInfo2 si;
	memset( &si, 0, sizeof( si ) );
	si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
	si.waitSemaphoreInfoCount = waitCount;
	si.pWaitSemaphoreInfos = ( waitCount > 0u ) ? waitInfos : NULL;
	si.commandBufferInfoCount = 1u;
	si.pCommandBufferInfos = &cmdInfo;
	si.signalSemaphoreInfoCount = 1u;
	si.pSignalSemaphoreInfos = &signalInfo;

	VkResult subRes = VK_SUCCESS;
	{
		idScopedJobTimeline asyncSubScope(
			( workloadTag != NULL && workloadTag[ 0 ] != '\0' ) ? workloadTag : "VkAsyncCompute",
			JOB_TRACE_CAT_VULKAN, JOB_TRACE_FLAG_ASYNC_GPU );
		subRes = vkQueueSubmit2( vkCtx.computeQueue, 1u, &si, VK_NULL_HANDLE );
	}
	if ( subRes != VK_SUCCESS ) {
		VK_Device_BlockPresentation( RDP_SUBMIT_FAILED, subRes,
				workloadTag != NULL ? workloadTag : "async compute queue submit" );
		return 0;
	}
	if ( useSSAOTimeline ) {
		VK_AsyncCompute_NoteSSAOSubmit( vkCtx.asyncComputeSlots[ slot ], signalValue, gfxConsumeStage );
	} else {
		VK_AsyncCompute_NoteComputeSubmit( vkCtx.asyncComputeSlots[ slot ], signalValue, gfxConsumeStage );
	}
	{
		std::lock_guard<std::mutex> lock( vkProfilerStatsMutex );
		vkAsyncStats.computeSubmits++;
		vkAsyncStats.timelineSignals++;
		if ( waitCount > 0u ) {
			vkAsyncStats.timelineWaits += waitCount;
		}
	}
	return signalValue;
}

void VK_Device_QueueGfxAsyncComputeWait( int slot, uint64_t computeValue,
		VkPipelineStageFlags2 gfxStage, bool isSSAOTimeline ) {
	if ( slot < 0 || slot >= VK_FRAMES_IN_FLIGHT || computeValue == 0u || gfxStage == 0u ) {
		return;
	}
	if ( isSSAOTimeline ) {
		VK_AsyncCompute_NoteSSAOSubmit( vkCtx.asyncComputeSlots[ slot ], computeValue, gfxStage );
	} else {
		VK_AsyncCompute_NoteComputeSubmit( vkCtx.asyncComputeSlots[ slot ], computeValue, gfxStage );
	}
}

bool VK_Device_WaitSlotAsyncComputeIdle( int slot ) {
	if ( !vkCtx.initialized || !vkCtx.dedicatedComputeQueueActive
			|| slot < 0 || slot >= VK_FRAMES_IN_FLIGHT ) {
		return true;
	}
	const vkAsyncComputeSlotState_t &state = vkCtx.asyncComputeSlots[ slot ];
	VkSemaphore waitSems[ 2 ];
	uint64_t waitVals[ 2 ];
	uint32_t waitCount = 0u;
	if ( state.submittedComputeValue > 0u && vkCtx.asyncComputeTimelines[ slot ] != VK_NULL_HANDLE ) {
		uint64_t curVal = 0u;
		const bool alreadyDone = vkGetSemaphoreCounterValue != NULL
				&& vkGetSemaphoreCounterValue( vkCtx.device, vkCtx.asyncComputeTimelines[ slot ], &curVal ) == VK_SUCCESS
				&& curVal >= state.submittedComputeValue;
		if ( !alreadyDone ) {
			waitSems[ waitCount ] = vkCtx.asyncComputeTimelines[ slot ];
			waitVals[ waitCount ] = state.submittedComputeValue;
			++waitCount;
		}
	}
	if ( state.submittedSSAOValue > 0u && vkCtx.ssaoTimeline != VK_NULL_HANDLE ) {
		uint64_t curVal = 0u;
		const bool alreadyDone = vkGetSemaphoreCounterValue != NULL
				&& vkGetSemaphoreCounterValue( vkCtx.device, vkCtx.ssaoTimeline, &curVal ) == VK_SUCCESS
				&& curVal >= state.submittedSSAOValue;
		if ( !alreadyDone ) {
			waitSems[ waitCount ] = vkCtx.ssaoTimeline;
			waitVals[ waitCount ] = state.submittedSSAOValue;
			++waitCount;
		} else if ( state.submittedSSAOValue > vkLastWaitedGlobalSSAOValue ) {
			vkLastWaitedGlobalSSAOValue = state.submittedSSAOValue;
		}
	}
	if ( waitCount == 0u ) {
		return true;
	}
	VkSemaphoreWaitInfo wi;
	memset( &wi, 0, sizeof( wi ) );
	wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	wi.semaphoreCount = waitCount;
	wi.pSemaphores = waitSems;
	wi.pValues = waitVals;
	const VkResult waitRes = vkWaitSemaphores( vkCtx.device, &wi, UINT64_MAX );
	if ( waitRes != VK_SUCCESS ) {
		VK_Device_BlockPresentation( RDP_WAIT_FAILED, waitRes, "async compute timeline wait" );
		return false;
	}
	if ( state.submittedSSAOValue > vkLastWaitedGlobalSSAOValue ) {
		vkLastWaitedGlobalSSAOValue = state.submittedSSAOValue;
	}
	return true;
}

void VK_Device_ResetAsyncComputeSlot( int slot ) {
	if ( !vkCtx.initialized || vkCtx.device == VK_NULL_HANDLE
			|| slot < 0 || slot >= VK_FRAMES_IN_FLIGHT ) {
		return;
	}
	vkAsyncComputeSlotState_t &state = vkCtx.asyncComputeSlots[ slot ];
	if ( vkCtx.computeCommandPools[ slot ] != VK_NULL_HANDLE && state.computeCmdUsed > 0u ) {
		const VkResult res = vkResetCommandPool( vkCtx.device, vkCtx.computeCommandPools[ slot ], 0 );
		if ( res != VK_SUCCESS ) {
			common->Warning( "Vulkan: vkResetCommandPool failed on async compute pool[%d] (%d)",
					slot, static_cast<int>( res ) );
		}
	}
	state.Reset();
}

void VK_Device_NoteAsyncComputeStat( int kind ) {
	std::lock_guard<std::mutex> lock( vkProfilerStatsMutex );
	switch ( kind ) {
		case 0: vkAsyncStats.ssaoDispatches++; break;
		case 1: vkAsyncStats.ssaoDepthDirtyInvalidations++; break;
		case 2: vkAsyncStats.skinningDispatches++; break;
		case 3: vkAsyncStats.rtPrepareDispatches++; break;
		case 4: vkAsyncStats.splitGraphicsSubmits++; break;
		case 5: vkAsyncStats.timelineWaits++; break;
		case 6: vkAsyncStats.timelineSignals++; break;
		default: break;
	}
}

void VK_Device_ArmPriorFrameSSAOWait( void ) {
	// Only arm a prior-frame depth-overwrite guard when an async SSAO dispatch
	// has not yet been waited on by graphicsQueue or retired on the CPU.
	if ( vkLastGlobalSSAOComputeValue > vkLastWaitedGlobalSSAOValue
			&& vkLastGlobalSSAOComputeValue > vkPendingPriorFrameSSAOWait ) {
		vkPendingPriorFrameSSAOWait = vkLastGlobalSSAOComputeValue;
	}
}

bool VK_Device_ConsumePriorFrameSSAOWait( uint64_t &outValue ) {
	if ( vkPendingPriorFrameSSAOWait == 0u
			|| vkPendingPriorFrameSSAOWait <= vkLastWaitedGlobalSSAOValue ) {
		vkPendingPriorFrameSSAOWait = 0u;
		outValue = 0u;
		return false;
	}
	outValue = vkPendingPriorFrameSSAOWait;
	vkPendingPriorFrameSSAOWait = 0u;
	return true;
}

void VK_Device_NoteSSAOComputeWaited( uint64_t value ) {
	if ( value > vkLastWaitedGlobalSSAOValue ) {
		vkLastWaitedGlobalSSAOValue = value;
	}
	if ( vkPendingPriorFrameSSAOWait <= vkLastWaitedGlobalSSAOValue ) {
		vkPendingPriorFrameSSAOWait = 0u;
	}
}

bool VK_Device_HasUnwaitedSSAOCompute( uint64_t &outValue ) {
	if ( vkLastGlobalSSAOComputeValue > vkLastWaitedGlobalSSAOValue ) {
		outValue = vkLastGlobalSSAOComputeValue;
		return true;
	}
	outValue = 0u;
	return false;
}

uint64_t VK_Device_LastSSAOComputeValue( void ) {
	return vkLastGlobalSSAOComputeValue;
}

void VK_Device_SetLastSSAOComputeValue( int slot, uint64_t value ) {
	if ( slot >= 0 && slot < VK_FRAMES_IN_FLIGHT && value > vkCtx.asyncComputeSlots[ slot ].submittedSSAOValue ) {
		vkCtx.asyncComputeSlots[ slot ].submittedSSAOValue = value;
	}
	if ( value > vkLastGlobalSSAOComputeValue ) {
		vkLastGlobalSSAOComputeValue = value;
	}
}

void VK_Device_PrintParallelAndAsyncComputeInfo( bool reset ) {
	vkParallelRecordStats_t parallelCopy;
	vkAsyncComputeStats_t asyncCopy;
	{
		std::lock_guard<std::mutex> lock( vkProfilerStatsMutex );
		parallelCopy = vkParallelStats;
		asyncCopy = vkAsyncStats;
		if ( reset ) {
			vkParallelStats.Reset();
			vkAsyncStats.Reset();
		}
	}
	common->Printf( "Vulkan parallel secondary recording: active=%d cvar=%d minDraws=%d maxWorkers=%d pools=%u allocCmds=%u peakPerWorker=%u/%u passes(shProj=%llu shPoint=%llu depth=%llu inter=%llu) secCmds=%llu secDraws=%llu fallbacks(cap=%llu thr=%llu)\n",
			VK_Device_ParallelRecordActive() ? 1 : 0,
			r_vkParallelRecord.GetBool() ? 1 : 0,
			VK_Device_ParallelRecordMinDraws(),
			VK_Device_ParallelRecordMaxWorkers(),
			vkCtx.workerCommandPoolCount,
			parallelCopy.totalSecondaryCmdsAllocated,
			parallelCopy.peakCmdsPerWorkerInSlot,
			VK_MAX_SECONDARY_CMDS_PER_WORKER,
			static_cast<unsigned long long>( parallelCopy.passesRecorded[ VK_PARALLEL_PASS_SHADOW_PROJECTED ] ),
			static_cast<unsigned long long>( parallelCopy.passesRecorded[ VK_PARALLEL_PASS_SHADOW_POINT ] ),
			static_cast<unsigned long long>( parallelCopy.passesRecorded[ VK_PARALLEL_PASS_DEPTH_FILL ] ),
			static_cast<unsigned long long>( parallelCopy.passesRecorded[ VK_PARALLEL_PASS_INTERACTIONS ] ),
			static_cast<unsigned long long>( parallelCopy.secondaryCmdsRecorded ),
			static_cast<unsigned long long>( parallelCopy.secondaryDrawsRecorded ),
			static_cast<unsigned long long>( parallelCopy.fallbacksCapacity ),
			static_cast<unsigned long long>( parallelCopy.fallbacksThreshold ) );
	common->Printf( "Vulkan async compute: active=%d dedicatedQueue=%d family=%u (gfx=%u) timeline=%d cvars(all=%d ssao=%d skin=%d rt=%d) submits=%llu splits=%llu ssao=%llu(dirty=%llu) skin=%llu rt=%llu timeline(sig=%llu wait=%llu) fallbacks(noq=%llu cap=%llu)\n",
			VK_Device_AsyncComputeActive() ? 1 : 0,
			vkCtx.dedicatedComputeQueueActive ? 1 : 0,
			vkCtx.computeQueueFamily,
			vkCtx.graphicsQueueFamily,
			vkCtx.timelineSemaphoreEnabled ? 1 : 0,
			r_vkAsyncCompute.GetBool() ? 1 : 0,
			r_vkAsyncComputeSSAO.GetBool() ? 1 : 0,
			r_vkAsyncComputeSkinning.GetBool() ? 1 : 0,
			r_vkAsyncComputeRT.GetBool() ? 1 : 0,
			static_cast<unsigned long long>( asyncCopy.computeSubmits ),
			static_cast<unsigned long long>( asyncCopy.splitGraphicsSubmits ),
			static_cast<unsigned long long>( asyncCopy.ssaoDispatches ),
			static_cast<unsigned long long>( asyncCopy.ssaoDepthDirtyInvalidations ),
			static_cast<unsigned long long>( asyncCopy.skinningDispatches ),
			static_cast<unsigned long long>( asyncCopy.rtPrepareDispatches ),
			static_cast<unsigned long long>( asyncCopy.timelineSignals ),
			static_cast<unsigned long long>( asyncCopy.timelineWaits ),
			static_cast<unsigned long long>( asyncCopy.fallbacksNoQueue ),
			static_cast<unsigned long long>( asyncCopy.fallbacksBudget ) );
}

void VK_Device_FillProfilerSnapshot( renderProfilerSnapshot_t &out ) {
	std::lock_guard<std::mutex> lock( vkProfilerStatsMutex );
	out.isVulkan = true;
	out.vkParallelRecordActive = VK_Device_ParallelRecordActive();
	out.vkSecondaryCmdsTotal = vkParallelStats.secondaryCmdsRecorded;
	out.vkSecondaryDrawsTotal = vkParallelStats.secondaryDrawsRecorded;
	out.vkParallelPassesProj = vkParallelStats.passesRecorded[ VK_PARALLEL_PASS_SHADOW_PROJECTED ];
	out.vkParallelPassesPoint = vkParallelStats.passesRecorded[ VK_PARALLEL_PASS_SHADOW_POINT ];
	out.vkParallelPassesDepth = vkParallelStats.passesRecorded[ VK_PARALLEL_PASS_DEPTH_FILL ];
	out.vkParallelPassesInter = vkParallelStats.passesRecorded[ VK_PARALLEL_PASS_INTERACTIONS ];
	out.vkAsyncComputeActive = VK_Device_AsyncComputeActive();
	out.vkDedicatedComputeQueue = vkCtx.dedicatedComputeQueueActive;
	out.vkComputeQueueFamily = static_cast<int>( vkCtx.computeQueueFamily );
	out.vkGraphicsQueueFamily = static_cast<int>( vkCtx.graphicsQueueFamily );
	out.vkAsyncComputeSubmits = vkAsyncStats.computeSubmits;
	out.vkAsyncSSAODispatches = vkAsyncStats.ssaoDispatches;
	out.vkAsyncSkinDispatches = vkAsyncStats.skinningDispatches;
	out.vkAsyncRTDispatches = vkAsyncStats.rtPrepareDispatches;
}

#endif /* OPENQ4_RENDERER_VK_MODULE */
