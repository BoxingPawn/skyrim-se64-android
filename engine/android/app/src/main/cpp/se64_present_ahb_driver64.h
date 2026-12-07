/* SE64_PRESENT_AHB driver hook (R21 present2, pure option A). Inlined into the
 * generated driver by present_ahb_recipe64.py; called from the guest Present
 * thread AFTER the bridge Present dispatch (which flushed the frame), so the
 * submit below is ordered behind the frame's own work on DXVK's graphics
 * queue. Plain C, no TLS, no constructors, no weak-undefined references
 * (driver start gates), no Vulkan/COM headers: the frozen DXVK guest bridge
 * exports SeD3D11GuestProvider whose first member is Object objects[kinds]
 * with Object = {IUnknown* native; u32 references; u32 bytes; IUnknown*
 * parent; u32 role; u32 parent_slot; float min_lod} (40 bytes), so
 * objects[k].native == *(void**)((char*)provider + 40*k). The layout is
 * VALIDATED at arm time (QueryInterface identity + GetBuffer + GetImmediate-
 * Context pointer equality); any mismatch disarms the hook loudly and leaves
 * today's shm path active.
 *
 * GPU path: at arm the hook takes IDXGIVkInteropDevice (QI on the D3D11
 * device; the wrapper QI returns a SEPARATE object, so unlike the plain COM
 * objects the returned pointer is kept with its own reference) and resolves
 * DXVK's VkInstance/VkPhysicalDevice/VkDevice/graphics queue, plus the
 * backbuffer VkImage via IDXGIVkInteropSurface on swapchain GetBuffer(0).
 * The patched providers enable VK_ANDROID_external_memory_android_hardware_
 * buffer + VK_KHR_external_semaphore_fd on that device only when
 * SE64_PRESENT_AHB=1; the resolved device-level entry points are non-NULL
 * exactly then (checked at arm; a NULL disarms loudly).
 *
 * Per Present: submit one command buffer on DXVK's queue (under
 * LockSubmissionQueue) that does a global memory barrier
 * (color-attachment/transfer writes -> transfer read/write; both images stay
 * in GENERAL layout the whole time, so no layout transition is recorded) and
 * vkCmdCopyImage backbuffer -> AHB image, signalling an exportable SYNC_FD
 * semaphore; the exported fd travels to the app on the FRAME message
 * (SCM_RIGHTS) exactly like present1's CPU-fill unlock fence. A release fence
 * the app sends back on RELEASED (SCM_RIGHTS, from
 * ASurfaceTransactionStats_getPreviousReleaseFenceFd) is imported as a
 * temporary binary semaphore and waited on before the NEXT blit into that
 * slot, closing the compositor-read-before-GPU-write race properly.
 *
 * Native vtable slots (double-verified against the private donor's headers;
 * HOST contract re-checks them by parsing the donor interfaces):
 *   IUnknown            QueryInterface=0 AddRef=1 Release=2
 *   ID3D11Device        CreateTexture2D=5 CreateQuery=24
 *                       GetDeviceRemovedReason=39 GetImmediateContext=40
 *   ID3D11DeviceContext Map=14 Unmap=15 End=28 GetData=29 CopyResource=47
 *   ID3D11Texture2D     GetDesc=10
 *   IDXGISwapChain      Present=8 GetBuffer=9
 *   IDXGIVkInteropDevice1 (d3d11_interop.h declaration order):
 *       3=GetVulkanHandles 4=GetSubmissionQueue 5=TransitionSurfaceLayout
 *       6=FlushRenderingCommands 7=LockSubmissionQueue 8=ReleaseSubmissionQueue
 *   IDXGIVkInteropSurface: 3=GetDevice 4=GetVulkanImageInfo
 * GUIDs (byte-verified in the HOST contract against the donor headers):
 *   IID_IDXGIVkInteropDevice   e2ef5fa5-dc21-4af7-90c4-f67ef6a09323
 *   IID_IDXGIVkInteropSurface  5546cf8c-77e7-4341-b05d-8d4d5000e77d
 *
 * pacsblit (presentasync, opt-in, see the Se64AhbHook comment): the record +
 * submit + export + send part moves to DXVK's CS thread as a stream-ordered
 * host callback; the Present thread only picks a slot, Flushes and queues it.
 *
 * Threading: Present thread = pick + record + submit + export + send (all
 * non-blocking); worker thread = socket service (RELEASED/MODE fds), watchdog,
 * STATUS. All shared state under se64_ahb.mutex; bridge_lock is never taken
 * while holding se64_ahb.mutex (no inversion). FlushRenderingCommands (a D3D
 * call) runs under bridge_lock; the queue lock is taken outside it. */
#ifndef SE64_PRESENT_AHB_DRIVER64_H
#define SE64_PRESENT_AHB_DRIVER64_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <pthread.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include "se64_perf_ctl64.h"
#include <time.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <dlfcn.h>
#include <android/hardware_buffer.h>

#include "present_ahb64.h" /* inlined verbatim by the recipe */

typedef int32_t HRESULT32;
typedef struct Se64AhbObj { void** vt; } Se64AhbObj;
typedef struct Se64AhbTex Se64AhbTex; /* incomplete: only the pointer travels */

static const unsigned char se64_ahb_iid_iunknown[16]  = {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xc0,0x00,0x00,0x00,0x00,0x00,0x00,0x46};
static const unsigned char se64_ahb_iid_swapchain[16] = {0xa0,0x36,0x0d,0x31,0xe7,0xd2,0x0a,0x4c,0xaa,0x04,0x6a,0x9d,0x23,0xb8,0x88,0x6a};
static const unsigned char se64_ahb_iid_texture2d[16] = {0xf2,0xaa,0x15,0x6f,0x08,0xd2,0x89,0x4e,0x9a,0xb4,0x48,0x95,0x35,0xd3,0x4f,0x9c};
/* ID3D11Device db6f6ddb-ac77-4e88-8253-819df9bbf140 (present3 had Data1 db6f6ddb in byte order + wrong Data4 6eda d824 c074 -> device_qi_failed on arm P3) */
static const unsigned char se64_ahb_iid_device[16]    = {0xdb,0x6d,0x6f,0xdb,0x77,0xac,0x88,0x4e,0x82,0x53,0x81,0x9d,0xf9,0xbb,0xf1,0x40};
/* MIDL_INTERFACE("e2ef5fa5-dc21-4af7-90c4-f67ef6a09323"): Data1/2/3 little-endian. */
static const unsigned char se64_ahb_iid_interop_device[16] = {0xa5,0x5f,0xef,0xe2,0x21,0xdc,0xf7,0x4a,0x90,0xc4,0xf6,0x7e,0xf6,0xa0,0x93,0x23};
/* MIDL_INTERFACE("5546cf8c-77e7-4341-b05d-8d4d5000e77d") */
static const unsigned char se64_ahb_iid_interop_surface[16] = {0x8c,0xcf,0x46,0x55,0xe7,0x77,0x41,0x43,0xb0,0x5d,0x8d,0x4d,0x50,0x00,0xe7,0x7d};

#define SE64_AHB_S_OK ((HRESULT32)0)
#define SE64_AHB_FORMAT_RGBA8 28u
#define SE64_AHB_QUERY_EVENT 0u
#define SE64_AHB_DEV_GET_DEVICE_REMOVED_REASON 39
#define SE64_AHB_DEV_GET_IMMEDIATE_CONTEXT 40
#define SE64_AHB_CTX_FLUSH 111 /* ID3D11DeviceContext::Flush (d3d11.h vtable order; Map=14 End=28 GetData=29 CopyResource=47 Flush=111) */
#define SE64_AHB_TEX_GET_DESC 10
#define SE64_AHB_SC_GET_BUFFER 9

/* interop vtable slots (see the header comment for the derivation) */
#define SE64_AHB_IOP_GET_HANDLES 3
#define SE64_AHB_IOP_GET_QUEUE 4
#define SE64_AHB_IOP_FLUSH 6
#define SE64_AHB_IOP_LOCK_QUEUE 7
#define SE64_AHB_IOP_UNLOCK_QUEUE 8
#define SE64_AHB_SURF_GET_IMAGE_INFO 4

/* Vulkan ABI constants (donor vulkan_core.h values; HOST contract re-checks) */
#define SE64_AHB_VK_FORMAT_R8G8B8A8_UNORM 37u
#define SE64_AHB_VK_IMAGE_TYPE_2D 1u
#define SE64_AHB_VK_IMAGE_TILING_OPTIMAL 0u
#define SE64_AHB_VK_IMAGE_LAYOUT_GENERAL 1u
#define SE64_AHB_VK_IMAGE_LAYOUT_COLOR_ATTACHMENT 2u
#define SE64_AHB_VK_IMAGE_LAYOUT_SHADER_READ_ONLY 5u
#define SE64_AHB_VK_IMAGE_LAYOUT_TRANSFER_SRC 6u
#define SE64_AHB_VK_IMAGE_LAYOUT_PRESENT_SRC 1000001002u
#define SE64_AHB_VK_ACCESS_SHADER_READ 0x20u
#define SE64_AHB_VK_QUEUE_FAMILY_IGNORED 0xffffffffu
#define SE64_AHB_VK_IMAGE_USAGE_TRANSFER_SRC 0x1u
#define SE64_AHB_VK_IMAGE_USAGE_TRANSFER_DST 0x2u
#define SE64_AHB_VK_QUEUE_GRAPHICS 0x1u
#define SE64_AHB_VK_MEM_DEVICE_LOCAL 0x1u
#define SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE 0x100u
#define SE64_AHB_VK_ACCESS_TRANSFER_READ 0x800u
#define SE64_AHB_VK_ACCESS_TRANSFER_WRITE 0x1000u
#define SE64_AHB_VK_STAGE_COLOR_ATTACHMENT_OUTPUT 0x400u
#define SE64_AHB_VK_STAGE_TRANSFER 0x1000u
#define SE64_AHB_VK_STAGE_ALL_COMMANDS 0x10000u
#define SE64_AHB_VK_ASPECT_COLOR 0x1u
#define SE64_AHB_VK_CMDPOOL_RESET 0x2u
#define SE64_AHB_VK_CMDBUF_ONE_TIME 0x1u
#define SE64_AHB_VK_EXT_SEM_SYNC_FD 0x10u
#define SE64_AHB_VK_EXT_MEM_AHB 0x400u
#define SE64_AHB_VK_SEMAPHORE_IMPORT_TEMPORARY 0x1u
#define SE64_AHB_VK_ST_SUBMIT 4u
#define SE64_AHB_VK_ST_MEM_ALLOC 5u
#define SE64_AHB_VK_ST_FENCE_CREATE 8u
#define SE64_AHB_VK_ST_SEM_CREATE 9u
#define SE64_AHB_VK_ST_IMAGE_CREATE 14u
#define SE64_AHB_VK_ST_CMDPOOL 39u
#define SE64_AHB_VK_ST_CMDBUF_ALLOC 40u
#define SE64_AHB_VK_ST_CMDBUF_BEGIN 42u
#define SE64_AHB_VK_ST_MEM_BARRIER 46u
#define SE64_AHB_VK_ST_IMAGE_BARRIER 45u
#define SE64_AHB_VK_ST_EXPORT_SEM 1000077000u
#define SE64_AHB_VK_ST_IMPORT_SEM_FD 1000079000u
#define SE64_AHB_VK_ST_GET_SEM_FD 1000079001u
#define SE64_AHB_VK_ST_AHB_PROPS 1000129001u
#define SE64_AHB_VK_ST_IMPORT_AHB 1000129003u
#define SE64_AHB_VK_ST_EXT_MEM_IMAGE 1000072001u
#define SE64_AHB_VK_ST_DEDICATED_ALLOC 1000127001u
#define SE64_AHB_VK_SUCCESS 0

/* Minimal Vulkan wire structs, member order + natural alignment exactly as
 * the ABI defines them (Vulkan structures contain no hidden padding). */
typedef struct { uint32_t sType; void* pNext; uint64_t allocationSize; uint32_t memoryTypeBits; } Se64VkAhbProps;
typedef struct { uint32_t sType; void* pNext; void* buffer; } Se64VkImportAhb;
typedef struct { uint32_t sType; void* pNext; uint64_t allocationSize; uint32_t memoryTypeIndex; } Se64VkMemAlloc;
typedef struct { uint32_t sType; void* pNext; uint32_t handleTypes; } Se64VkExportSem;
typedef struct { uint32_t sType; void* pNext; uint32_t flags; } Se64VkFenceCreate;
typedef struct { uint32_t sType; void* pNext; uint32_t flags; } Se64VkSemCreate;
typedef struct { uint32_t sType; void* pNext; uint64_t semaphore; uint32_t handleType; } Se64VkSemGetFd;
typedef struct { uint32_t sType; void* pNext; uint64_t semaphore; uint32_t flags; uint32_t handleType; int fd; } Se64VkImportSemFd;
typedef struct { uint32_t aspectMask, mipLevel, baseArrayLayer, layerCount; } Se64VkSubresLayers;
typedef struct { int32_t x, y, z; } Se64VkOffset3;
typedef struct { uint32_t width, height, depth; } Se64VkExtent3;
typedef struct { Se64VkSubresLayers srcSubresource; Se64VkOffset3 srcOffset; Se64VkSubresLayers dstSubresource; Se64VkOffset3 dstOffset; Se64VkExtent3 extent; } Se64VkImageCopy;
typedef struct { uint32_t aspectMask, baseMipLevel, levelCount, baseArrayLayer, layerCount; } Se64VkSubresRange;
typedef struct { uint32_t sType; void* pNext; uint32_t srcAccessMask, dstAccessMask; } Se64VkMemoryBarrierWire; /* VkMemoryBarrier ABI */
/* VkImageMemoryBarrier ABI (present4: the DXVK backbuffer is NOT in GENERAL on device - arm P4 saw layout 5) */
typedef struct { uint32_t sType; void* pNext; uint32_t srcAccessMask, dstAccessMask, oldLayout, newLayout, srcQueueFamilyIndex, dstQueueFamilyIndex; uint64_t image; Se64VkSubresRange subresourceRange; } Se64VkImageBarrierWire;
_Static_assert(sizeof(Se64VkImageBarrierWire) == 72 && offsetof(Se64VkImageBarrierWire, image) == 40, "VkImageMemoryBarrier ABI");
typedef struct { uint32_t sType; void* pNext; uint32_t waitSemaphoreCount; const uint64_t* pWaitSemaphores; const uint32_t* pWaitDstStageMask; uint32_t commandBufferCount; const uint64_t* pCommandBuffers; uint32_t signalSemaphoreCount; const uint64_t* pSignalSemaphores; } Se64VkSubmitInfo;
typedef struct { uint32_t sType; void* pNext; uint32_t flags; uint32_t queueFamilyIndex; } Se64VkCmdPoolInfo;
typedef struct { uint32_t sType; void* pNext; uint64_t commandPool; uint32_t level; uint32_t commandBufferCount; } Se64VkCmdBufAlloc; /* VkCommandBufferAllocateInfo (32 B) */
typedef struct { uint32_t sType; void* pNext; uint64_t image; uint64_t buffer; } Se64VkDedicatedAlloc; /* VkMemoryDedicatedAllocateInfo */
typedef struct { uint32_t sType; void* pNext; uint32_t flags; const void* pInheritanceInfo; } Se64VkCmdBufBegin;
typedef struct { uint32_t sType; void* pNext; uint32_t handleTypes; } Se64VkExtMemImage;
typedef struct { uint32_t sType; void* pNext; uint32_t flags; uint32_t imageType; uint32_t format; Se64VkExtent3 extent; uint32_t mipLevels; uint32_t arrayLayers; uint32_t samples; uint32_t tiling; uint32_t usage; uint32_t sharingMode; uint32_t queueFamilyIndexCount; const uint32_t* pQueueFamilyIndices; uint32_t initialLayout; } Se64VkImageCreateInfo;

typedef struct { uint32_t memoryTypeCount; struct { uint32_t propertyFlags; uint32_t heapIndex; } memoryTypes[32]; uint32_t memoryHeapCount; struct { uint64_t size; uint32_t flags; } memoryHeaps[16]; } Se64VkMemProps;
/* present6: ABI sizes of every hand-written Vulkan wire struct (aarch64 LP64, Vulkan 1.1 headers) */
_Static_assert(sizeof(Se64VkAhbProps) == 32 && offsetof(Se64VkAhbProps, allocationSize) == 16, "VkAndroidHardwareBufferPropertiesANDROID ABI");
_Static_assert(sizeof(Se64VkImportAhb) == 24, "VkImportAndroidHardwareBufferInfoANDROID ABI");
_Static_assert(sizeof(Se64VkMemAlloc) == 32 && offsetof(Se64VkMemAlloc, memoryTypeIndex) == 24, "VkMemoryAllocateInfo ABI");
_Static_assert(sizeof(Se64VkCmdBufAlloc) == 32 && offsetof(Se64VkCmdBufAlloc, commandBufferCount) == 28, "VkCommandBufferAllocateInfo ABI");
_Static_assert(sizeof(Se64VkDedicatedAlloc) == 32 && offsetof(Se64VkDedicatedAlloc, image) == 16, "VkMemoryDedicatedAllocateInfo ABI");
_Static_assert(sizeof(Se64VkSubmitInfo) == 72 && offsetof(Se64VkSubmitInfo, pSignalSemaphores) == 64, "VkSubmitInfo ABI");
_Static_assert(sizeof(Se64VkImageCreateInfo) == 88 && offsetof(Se64VkImageCreateInfo, initialLayout) == 80, "VkImageCreateInfo ABI");
_Static_assert(sizeof(Se64VkImageCopy) == 68, "VkImageCopy ABI");
_Static_assert(sizeof(Se64VkImportSemFd) == 40 && offsetof(Se64VkImportSemFd, fd) == 32, "VkImportSemaphoreFdInfoKHR ABI");
_Static_assert(sizeof(Se64VkSemGetFd) == 32 && offsetof(Se64VkSemGetFd, handleType) == 24, "VkSemaphoreGetFdInfoKHR ABI");
_Static_assert(sizeof(Se64VkFenceCreate) == 24 && offsetof(Se64VkFenceCreate, flags) == 16, "VkFenceCreateInfo ABI");

/* device-level entry points (u64 handles; dispatchable objects never touched) */
typedef int (*Se64VkAhbPropsFn)(uint64_t, void*, Se64VkAhbProps*);
typedef int (*Se64VkMemAllocFn)(uint64_t, const Se64VkMemAlloc*, const void*, uint64_t*);
typedef int (*Se64VkImageCreateFn)(uint64_t, const Se64VkImageCreateInfo*, const void*, uint64_t*);
typedef int (*Se64VkFenceCreateFn)(uint64_t, const Se64VkFenceCreate*, const void*, uint64_t*);
typedef int (*Se64VkWaitFencesFn)(uint64_t, uint32_t, const uint64_t*, uint32_t, uint64_t);
typedef int (*Se64VkResetFencesFn)(uint64_t, uint32_t, const uint64_t*);
typedef int (*Se64VkSemCreateFn)(uint64_t, const Se64VkSemCreate*, const void*, uint64_t*);
typedef int (*Se64VkSemGetFdFn)(uint64_t, const Se64VkSemGetFd*, int*);
typedef int (*Se64VkImportSemFdFn)(uint64_t, const Se64VkImportSemFd*);
typedef int (*Se64VkCmdPoolFn)(uint64_t, const Se64VkCmdPoolInfo*, const void*, uint64_t*);
typedef int (*Se64VkCmdBufAllocFn)(uint64_t, const Se64VkCmdBufAlloc*, uint64_t*); /* present6: pCommandBuffers is the 3rd ARGUMENT (arm P5 SIGSEGV in vkAllocateCommandBuffers) */
typedef int (*Se64VkQueueSubmitFn)(uint64_t, uint32_t, const Se64VkSubmitInfo*, uint64_t);
typedef int (*Se64VkBindMemFn)(uint64_t, uint64_t, uint64_t, uint64_t);
typedef void (*Se64VkDestroy2Fn)(uint64_t, uint64_t, const void*); /* vkDestroy{Image,Semaphore,CommandPool}, vkFreeMemory: (device, handle, pAllocator=NULL) */
typedef int (*Se64VkResultFn1u64)(uint64_t);          /* vkBegin/vkEndCommandBuffer, vkQueueWaitIdle */
typedef int (*Se64VkResultFn1u64u32)(uint64_t, uint32_t); /* vkResetCommandBuffer */
typedef int (*Se64VkGetMemPropsFn)(uint64_t, Se64VkMemProps*);
typedef void (*Se64VkCmdBarrierFn)(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, const Se64VkMemoryBarrierWire*, uint32_t, const void*, uint32_t, const void*);
typedef void (*Se64VkCmdCopyImageFn)(uint64_t, uint64_t, uint32_t, uint64_t, uint32_t, uint32_t, const Se64VkImageCopy*);
typedef void* (*Se64VkProcAddrFn)(uint64_t, const char*); /* instance/device loader form */

static void* se64_ahb_vt(Se64AhbObj* o, uint32_t slot) { return o->vt[slot]; }
static void se64_ahb_release(Se64AhbObj* o) { ((void (*)(Se64AhbObj*))o->vt[2])(o); }

/* ---- SE64_PRESENT_AHB_PREROT: rotating pass (prerot1) ---------------------
 * Opt-in (app env SE64_PRESENT_AHB_PREROT, versioned CONFIG tag "ROT1"): the
 * app allocates the AHBs in the panel's native orientation (bb_h x bb_w) and
 * sets ASurfaceTransaction_setBufferTransform(inverse(hint)), so SurfaceFlinger
 * needs no rotation and HWC can scan the layer out (DEVICE composition). The
 * driver then replaces the vkCmdCopyImage with one fullscreen-triangle draw
 * that texelFetch()es the backbuffer (exact 1:1 texel mapping, no sampler, no
 * filtering) into the AHB as colour attachment. mode 0 = old copy path,
 * byte-for-byte the same recorded commands as before.
 *
 * Texel mapping (dst pixel (x,y) of the dst_w x dst_h = bb_h x bb_w AHB):
 *   mode  90 (content rotated 90 deg clockwise): src = (y, bb_h-1-x)
 *   mode 270 (content rotated 90 deg counter-cw): src = (bb_w-1-y, x)
 * The shader is generic: src = (a.x*x + a.y*y + a.z, b.x*x + b.y*y + b.z)
 * with the integer affine coefficients pushed as constants, so the mapping is
 * decided here in C (HOST contract: check_present_ahb_prerot64.c, lavapipe).
 *
 * SPIR-V below = glslc (shaderc 2026.1, --target-env=vulkan1.0 -O) of:
 *   vs: #version 450
 *       void main(){ vec2 p = vec2(float((gl_VertexIndex<<1)&2), float(gl_VertexIndex&2));
 *                    gl_Position = vec4(p*2.0-1.0, 0.0, 1.0); }
 *   fs: #version 450
 *       #extension GL_EXT_samplerless_texture_functions : require
 *       layout(set=0,binding=0) uniform texture2D src;
 *       layout(push_constant) uniform P { ivec4 a; ivec4 b; } pc;
 *       layout(location=0) out vec4 o;
 *       void main(){ ivec2 d = ivec2(gl_FragCoord.xy);
 *         ivec2 s = ivec2(pc.a.x*d.x + pc.a.y*d.y + pc.a.z, pc.b.x*d.x + pc.b.y*d.y + pc.b.z);
 *         o = texelFetch(src, s, 0); }
 * (regenerate: present_ahb_rot_spirv64.py; sha256 vs b7ff2133..., fs 0ed69fdb...) */
static const uint32_t se64_ahb_rot_vs_spv[213] = {
    0x07230203u, 0x00010000u, 0x000d000bu, 0x0000002cu, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0007000fu, 0x00000000u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000cu, 0x0000001du, 0x00040047u,
    0x0000000cu, 0x0000000bu, 0x0000002au, 0x00030047u, 0x0000001bu, 0x00000002u, 0x00050048u, 0x0000001bu,
    0x00000000u, 0x0000000bu, 0x00000000u, 0x00050048u, 0x0000001bu, 0x00000001u, 0x0000000bu, 0x00000001u,
    0x00050048u, 0x0000001bu, 0x00000002u, 0x0000000bu, 0x00000003u, 0x00050048u, 0x0000001bu, 0x00000003u,
    0x0000000bu, 0x00000004u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u,
    0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000002u, 0x00040015u, 0x0000000au,
    0x00000020u, 0x00000001u, 0x00040020u, 0x0000000bu, 0x00000001u, 0x0000000au, 0x0004003bu, 0x0000000bu,
    0x0000000cu, 0x00000001u, 0x0004002bu, 0x0000000au, 0x0000000eu, 0x00000001u, 0x0004002bu, 0x0000000au,
    0x00000010u, 0x00000002u, 0x00040017u, 0x00000017u, 0x00000006u, 0x00000004u, 0x00040015u, 0x00000018u,
    0x00000020u, 0x00000000u, 0x0004002bu, 0x00000018u, 0x00000019u, 0x00000001u, 0x0004001cu, 0x0000001au,
    0x00000006u, 0x00000019u, 0x0006001eu, 0x0000001bu, 0x00000017u, 0x00000006u, 0x0000001au, 0x0000001au,
    0x00040020u, 0x0000001cu, 0x00000003u, 0x0000001bu, 0x0004003bu, 0x0000001cu, 0x0000001du, 0x00000003u,
    0x0004002bu, 0x0000000au, 0x0000001eu, 0x00000000u, 0x0004002bu, 0x00000006u, 0x00000020u, 0x40000000u,
    0x0004002bu, 0x00000006u, 0x00000022u, 0x3f800000u, 0x0004002bu, 0x00000006u, 0x00000025u, 0x00000000u,
    0x00040020u, 0x00000029u, 0x00000003u, 0x00000017u, 0x0005002cu, 0x00000007u, 0x0000002bu, 0x00000022u,
    0x00000022u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u,
    0x0004003du, 0x0000000au, 0x0000000du, 0x0000000cu, 0x000500c4u, 0x0000000au, 0x0000000fu, 0x0000000du,
    0x0000000eu, 0x000500c7u, 0x0000000au, 0x00000011u, 0x0000000fu, 0x00000010u, 0x0004006fu, 0x00000006u,
    0x00000012u, 0x00000011u, 0x000500c7u, 0x0000000au, 0x00000014u, 0x0000000du, 0x00000010u, 0x0004006fu,
    0x00000006u, 0x00000015u, 0x00000014u, 0x00050050u, 0x00000007u, 0x00000016u, 0x00000012u, 0x00000015u,
    0x0005008eu, 0x00000007u, 0x00000021u, 0x00000016u, 0x00000020u, 0x00050083u, 0x00000007u, 0x00000024u,
    0x00000021u, 0x0000002bu, 0x00050051u, 0x00000006u, 0x00000026u, 0x00000024u, 0x00000000u, 0x00050051u,
    0x00000006u, 0x00000027u, 0x00000024u, 0x00000001u, 0x00070050u, 0x00000017u, 0x00000028u, 0x00000026u,
    0x00000027u, 0x00000025u, 0x00000022u, 0x00050041u, 0x00000029u, 0x0000002au, 0x0000001du, 0x0000001eu,
    0x0003003eu, 0x0000002au, 0x00000028u, 0x000100fdu, 0x00010038u,
};
static const uint32_t se64_ahb_rot_fs_spv[309] = {
    0x07230203u, 0x00010000u, 0x000d000bu, 0x00000044u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000du, 0x0000003du, 0x00030010u,
    0x00000004u, 0x00000007u, 0x00040047u, 0x0000000du, 0x0000000bu, 0x0000000fu, 0x00030047u, 0x00000014u,
    0x00000002u, 0x00050048u, 0x00000014u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00050048u, 0x00000014u,
    0x00000001u, 0x00000023u, 0x00000010u, 0x00040047u, 0x0000003du, 0x0000001eu, 0x00000000u, 0x00040047u,
    0x00000040u, 0x00000021u, 0x00000000u, 0x00040047u, 0x00000040u, 0x00000022u, 0x00000000u, 0x00020013u,
    0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u, 0x00000001u,
    0x00040017u, 0x00000007u, 0x00000006u, 0x00000002u, 0x00030016u, 0x0000000au, 0x00000020u, 0x00040017u,
    0x0000000bu, 0x0000000au, 0x00000004u, 0x00040020u, 0x0000000cu, 0x00000001u, 0x0000000bu, 0x0004003bu,
    0x0000000cu, 0x0000000du, 0x00000001u, 0x00040017u, 0x0000000eu, 0x0000000au, 0x00000002u, 0x00040017u,
    0x00000013u, 0x00000006u, 0x00000004u, 0x0004001eu, 0x00000014u, 0x00000013u, 0x00000013u, 0x00040020u,
    0x00000015u, 0x00000009u, 0x00000014u, 0x0004003bu, 0x00000015u, 0x00000016u, 0x00000009u, 0x0004002bu,
    0x00000006u, 0x00000017u, 0x00000000u, 0x00040015u, 0x00000018u, 0x00000020u, 0x00000000u, 0x0004002bu,
    0x00000018u, 0x00000019u, 0x00000000u, 0x00040020u, 0x0000001au, 0x00000009u, 0x00000006u, 0x0004002bu,
    0x00000018u, 0x00000021u, 0x00000001u, 0x0004002bu, 0x00000018u, 0x00000028u, 0x00000002u, 0x0004002bu,
    0x00000006u, 0x0000002cu, 0x00000001u, 0x00040020u, 0x0000003cu, 0x00000003u, 0x0000000bu, 0x0004003bu,
    0x0000003cu, 0x0000003du, 0x00000003u, 0x00090019u, 0x0000003eu, 0x0000000au, 0x00000001u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00040020u, 0x0000003fu, 0x00000000u, 0x0000003eu,
    0x0004003bu, 0x0000003fu, 0x00000040u, 0x00000000u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
    0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003du, 0x0000000bu, 0x0000000fu, 0x0000000du, 0x0007004fu,
    0x0000000eu, 0x00000010u, 0x0000000fu, 0x0000000fu, 0x00000000u, 0x00000001u, 0x0004006eu, 0x00000007u,
    0x00000011u, 0x00000010u, 0x00060041u, 0x0000001au, 0x0000001bu, 0x00000016u, 0x00000017u, 0x00000019u,
    0x0004003du, 0x00000006u, 0x0000001cu, 0x0000001bu, 0x00050051u, 0x00000006u, 0x0000001fu, 0x00000011u,
    0x00000000u, 0x00050084u, 0x00000006u, 0x00000020u, 0x0000001cu, 0x0000001fu, 0x00060041u, 0x0000001au,
    0x00000022u, 0x00000016u, 0x00000017u, 0x00000021u, 0x0004003du, 0x00000006u, 0x00000023u, 0x00000022u,
    0x00050051u, 0x00000006u, 0x00000025u, 0x00000011u, 0x00000001u, 0x00050084u, 0x00000006u, 0x00000026u,
    0x00000023u, 0x00000025u, 0x00050080u, 0x00000006u, 0x00000027u, 0x00000020u, 0x00000026u, 0x00060041u,
    0x0000001au, 0x00000029u, 0x00000016u, 0x00000017u, 0x00000028u, 0x0004003du, 0x00000006u, 0x0000002au,
    0x00000029u, 0x00050080u, 0x00000006u, 0x0000002bu, 0x00000027u, 0x0000002au, 0x00060041u, 0x0000001au,
    0x0000002du, 0x00000016u, 0x0000002cu, 0x00000019u, 0x0004003du, 0x00000006u, 0x0000002eu, 0x0000002du,
    0x00050084u, 0x00000006u, 0x00000031u, 0x0000002eu, 0x0000001fu, 0x00060041u, 0x0000001au, 0x00000032u,
    0x00000016u, 0x0000002cu, 0x00000021u, 0x0004003du, 0x00000006u, 0x00000033u, 0x00000032u, 0x00050084u,
    0x00000006u, 0x00000036u, 0x00000033u, 0x00000025u, 0x00050080u, 0x00000006u, 0x00000037u, 0x00000031u,
    0x00000036u, 0x00060041u, 0x0000001au, 0x00000038u, 0x00000016u, 0x0000002cu, 0x00000028u, 0x0004003du,
    0x00000006u, 0x00000039u, 0x00000038u, 0x00050080u, 0x00000006u, 0x0000003au, 0x00000037u, 0x00000039u,
    0x00050050u, 0x00000007u, 0x0000003bu, 0x0000002bu, 0x0000003au, 0x0004003du, 0x0000003eu, 0x00000041u,
    0x00000040u, 0x0007005fu, 0x0000000bu, 0x00000043u, 0x00000041u, 0x0000003bu, 0x00000002u, 0x00000017u,
    0x0003003eu, 0x0000003du, 0x00000043u, 0x000100fdu, 0x00010038u,
};
#define SE64_AHB_VK_ST_IMAGE_VIEW 15u
#define SE64_AHB_VK_ST_SHADER_MODULE 16u
#define SE64_AHB_VK_ST_PIPE_STAGE 18u
#define SE64_AHB_VK_ST_PIPE_VERTEX_INPUT 19u
#define SE64_AHB_VK_ST_PIPE_INPUT_ASSEMBLY 20u
#define SE64_AHB_VK_ST_PIPE_VIEWPORT 22u
#define SE64_AHB_VK_ST_PIPE_RASTER 23u
#define SE64_AHB_VK_ST_PIPE_MULTISAMPLE 24u
#define SE64_AHB_VK_ST_PIPE_BLEND 26u
#define SE64_AHB_VK_ST_GRAPHICS_PIPE 28u
#define SE64_AHB_VK_ST_PIPE_LAYOUT 30u
#define SE64_AHB_VK_ST_DSL 32u
#define SE64_AHB_VK_ST_DPOOL 33u
#define SE64_AHB_VK_ST_DSET_ALLOC 34u
#define SE64_AHB_VK_ST_WRITE_DSET 35u
#define SE64_AHB_VK_ST_FRAMEBUFFER 37u
#define SE64_AHB_VK_ST_RENDER_PASS 38u
#define SE64_AHB_VK_ST_RENDER_PASS_BEGIN 43u
#define SE64_AHB_VK_IMAGE_USAGE_SAMPLED 0x4u
#define SE64_AHB_VK_IMAGE_USAGE_COLOR_ATTACHMENT 0x10u
#define SE64_AHB_VK_IMAGE_VIEW_2D 1u
#define SE64_AHB_VK_DESC_SAMPLED_IMAGE 2u
#define SE64_AHB_VK_SHADER_VERTEX 0x1u
#define SE64_AHB_VK_SHADER_FRAGMENT 0x10u
#define SE64_AHB_VK_STAGE_FRAGMENT_SHADER 0x80u
#define SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_READ 0x80u
#define SE64_AHB_VK_SUBPASS_EXTERNAL 0xffffffffu
#define SE64_AHB_ROT_PC_BYTES 32u

typedef struct { uint32_t sType; void* pNext; uint32_t flags; uint64_t image; uint32_t viewType, format; uint32_t components[4]; Se64VkSubresRange subresourceRange; } Se64VkImageViewInfo;
typedef struct { uint32_t sType; void* pNext; uint32_t flags; size_t codeSize; const uint32_t* pCode; } Se64VkShaderModuleInfo;
typedef struct { uint32_t binding, descriptorType, descriptorCount, stageFlags; const void* pImmutableSamplers; } Se64VkDslBinding;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, bindingCount; const Se64VkDslBinding* pBindings; } Se64VkDslInfo;
typedef struct { uint32_t type, descriptorCount; } Se64VkPoolSize;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, maxSets, poolSizeCount; const Se64VkPoolSize* pPoolSizes; } Se64VkDpoolInfo;
typedef struct { uint32_t sType; void* pNext; uint64_t descriptorPool; uint32_t descriptorSetCount; const uint64_t* pSetLayouts; } Se64VkDsetAlloc;
typedef struct { uint64_t sampler, imageView; uint32_t imageLayout; } Se64VkDescImageInfo;
typedef struct { uint32_t sType; void* pNext; uint64_t dstSet; uint32_t dstBinding, dstArrayElement, descriptorCount, descriptorType; const Se64VkDescImageInfo* pImageInfo; const void* pBufferInfo; const void* pTexelBufferView; } Se64VkWriteDset;
typedef struct { uint32_t stageFlags, offset, size; } Se64VkPushRange;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, setLayoutCount; const uint64_t* pSetLayouts; uint32_t pushConstantRangeCount; const Se64VkPushRange* pPushConstantRanges; } Se64VkPipeLayoutInfo;
typedef struct { uint32_t flags, format, samples, loadOp, storeOp, stencilLoadOp, stencilStoreOp, initialLayout, finalLayout; } Se64VkAttachDesc;
typedef struct { uint32_t attachment, layout; } Se64VkAttachRef;
typedef struct { uint32_t flags, pipelineBindPoint, inputAttachmentCount; const Se64VkAttachRef* pInputAttachments; uint32_t colorAttachmentCount; const Se64VkAttachRef* pColorAttachments; const Se64VkAttachRef* pResolveAttachments; const Se64VkAttachRef* pDepthStencilAttachment; uint32_t preserveAttachmentCount; const uint32_t* pPreserveAttachments; } Se64VkSubpassDesc;
typedef struct { uint32_t srcSubpass, dstSubpass, srcStageMask, dstStageMask, srcAccessMask, dstAccessMask, dependencyFlags; } Se64VkSubpassDep;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, attachmentCount; const Se64VkAttachDesc* pAttachments; uint32_t subpassCount; const Se64VkSubpassDesc* pSubpasses; uint32_t dependencyCount; const Se64VkSubpassDep* pDependencies; } Se64VkRenderPassInfo;
typedef struct { uint32_t sType; void* pNext; uint32_t flags; uint64_t renderPass; uint32_t attachmentCount; const uint64_t* pAttachments; uint32_t width, height, layers; } Se64VkFramebufferInfo;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, stage; uint64_t module; const char* pName; const void* pSpecializationInfo; } Se64VkPipeStage;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, vertexBindingDescriptionCount; const void* pVertexBindingDescriptions; uint32_t vertexAttributeDescriptionCount; const void* pVertexAttributeDescriptions; } Se64VkPipeVertexInput;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, topology, primitiveRestartEnable; } Se64VkPipeInputAssembly;
typedef struct { float x, y, width, height, minDepth, maxDepth; } Se64VkViewport;
typedef struct { int32_t x, y; uint32_t width, height; } Se64VkRect2D;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, viewportCount; const Se64VkViewport* pViewports; uint32_t scissorCount; const Se64VkRect2D* pScissors; } Se64VkPipeViewport;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, depthClampEnable, rasterizerDiscardEnable, polygonMode, cullMode, frontFace, depthBiasEnable; float depthBiasConstantFactor, depthBiasClamp, depthBiasSlopeFactor, lineWidth; } Se64VkPipeRaster;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, rasterizationSamples, sampleShadingEnable; float minSampleShading; const uint32_t* pSampleMask; uint32_t alphaToCoverageEnable, alphaToOneEnable; } Se64VkPipeMultisample;
typedef struct { uint32_t blendEnable, srcColorBlendFactor, dstColorBlendFactor, colorBlendOp, srcAlphaBlendFactor, dstAlphaBlendFactor, alphaBlendOp, colorWriteMask; } Se64VkBlendAttach;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, logicOpEnable, logicOp, attachmentCount; const Se64VkBlendAttach* pAttachments; float blendConstants[4]; } Se64VkPipeBlend;
typedef struct { uint32_t sType; void* pNext; uint32_t flags, stageCount; const Se64VkPipeStage* pStages; const Se64VkPipeVertexInput* pVertexInputState; const Se64VkPipeInputAssembly* pInputAssemblyState; const void* pTessellationState; const Se64VkPipeViewport* pViewportState; const Se64VkPipeRaster* pRasterizationState; const Se64VkPipeMultisample* pMultisampleState; const void* pDepthStencilState; const Se64VkPipeBlend* pColorBlendState; const void* pDynamicState; uint64_t layout, renderPass; uint32_t subpass; uint64_t basePipelineHandle; int32_t basePipelineIndex; } Se64VkGraphicsPipeInfo;
typedef struct { uint32_t sType; void* pNext; uint64_t renderPass, framebuffer; Se64VkRect2D renderArea; uint32_t clearValueCount; const void* pClearValues; } Se64VkRenderPassBegin;
_Static_assert(sizeof(Se64VkImageViewInfo) == 80 && offsetof(Se64VkImageViewInfo, subresourceRange) == 56, "VkImageViewCreateInfo ABI");
_Static_assert(sizeof(Se64VkShaderModuleInfo) == 40 && offsetof(Se64VkShaderModuleInfo, pCode) == 32, "VkShaderModuleCreateInfo ABI");
_Static_assert(sizeof(Se64VkWriteDset) == 64 && offsetof(Se64VkWriteDset, pImageInfo) == 40, "VkWriteDescriptorSet ABI");
_Static_assert(sizeof(Se64VkPipeLayoutInfo) == 48 && offsetof(Se64VkPipeLayoutInfo, pPushConstantRanges) == 40, "VkPipelineLayoutCreateInfo ABI");
_Static_assert(sizeof(Se64VkSubpassDesc) == 72 && offsetof(Se64VkSubpassDesc, pPreserveAttachments) == 64, "VkSubpassDescription ABI");
_Static_assert(sizeof(Se64VkRenderPassInfo) == 64 && offsetof(Se64VkRenderPassInfo, pDependencies) == 56, "VkRenderPassCreateInfo ABI");
_Static_assert(sizeof(Se64VkFramebufferInfo) == 64 && offsetof(Se64VkFramebufferInfo, layers) == 56, "VkFramebufferCreateInfo ABI");
_Static_assert(sizeof(Se64VkPipeRaster) == 64 && offsetof(Se64VkPipeRaster, lineWidth) == 56, "VkPipelineRasterizationStateCreateInfo ABI");
_Static_assert(sizeof(Se64VkPipeMultisample) == 48 && offsetof(Se64VkPipeMultisample, alphaToOneEnable) == 44, "VkPipelineMultisampleStateCreateInfo ABI");
_Static_assert(sizeof(Se64VkPipeBlend) == 56 && offsetof(Se64VkPipeBlend, blendConstants) == 40, "VkPipelineColorBlendStateCreateInfo ABI");
_Static_assert(sizeof(Se64VkGraphicsPipeInfo) == 144 && offsetof(Se64VkGraphicsPipeInfo, layout) == 104 && offsetof(Se64VkGraphicsPipeInfo, basePipelineIndex) == 136, "VkGraphicsPipelineCreateInfo ABI");
_Static_assert(sizeof(Se64VkRenderPassBegin) == 64 && offsetof(Se64VkRenderPassBegin, renderArea) == 32, "VkRenderPassBeginInfo ABI");

typedef int (*Se64VkCreate4Fn)(uint64_t, const void*, const void*, uint64_t*); /* vkCreate{ImageView,ShaderModule,DescriptorSetLayout,DescriptorPool,PipelineLayout,RenderPass,Framebuffer} */
typedef int (*Se64VkAllocDsetsFn)(uint64_t, const Se64VkDsetAlloc*, uint64_t*);
typedef void (*Se64VkUpdateDsetsFn)(uint64_t, uint32_t, const Se64VkWriteDset*, uint32_t, const void*);
typedef int (*Se64VkCreatePipesFn)(uint64_t, uint64_t, uint32_t, const Se64VkGraphicsPipeInfo*, const void*, uint64_t*);
typedef void (*Se64VkCmdBeginRpFn)(uint64_t, const Se64VkRenderPassBegin*, uint32_t);
typedef void (*Se64VkCmd1Fn)(uint64_t);
typedef void (*Se64VkCmdBindPipeFn)(uint64_t, uint32_t, uint64_t);
typedef void (*Se64VkCmdBindDsetsFn)(uint64_t, uint32_t, uint64_t, uint32_t, uint32_t, const uint64_t*, uint32_t, const uint32_t*);
typedef void (*Se64VkCmdPushFn)(uint64_t, uint64_t, uint32_t, uint32_t, uint32_t, const void*);
typedef void (*Se64VkCmdDrawFn)(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t);

typedef struct {
    uint32_t mode; /* 0 = copy path; 90 / 270 = rotating pass */
    uint32_t src_w, src_h, dst_w, dst_h;
    uint32_t sample_layout; /* backbuffer layout while it is sampled */
    int32_t pc[8];          /* push constants: a.xyzw, b.xyzw */
    unsigned nslots;
    Se64VkCreate4Fn vkCreateImageView, vkCreateShaderModule, vkCreateDescriptorSetLayout, vkCreateDescriptorPool,
        vkCreatePipelineLayout, vkCreateRenderPass, vkCreateFramebuffer;
    Se64VkDestroy2Fn vkDestroyImageView, vkDestroyShaderModule, vkDestroyDescriptorSetLayout, vkDestroyDescriptorPool,
        vkDestroyPipelineLayout, vkDestroyRenderPass, vkDestroyFramebuffer, vkDestroyPipeline;
    Se64VkAllocDsetsFn vkAllocateDescriptorSets;
    Se64VkUpdateDsetsFn vkUpdateDescriptorSets;
    Se64VkCreatePipesFn vkCreateGraphicsPipelines;
    Se64VkCmdBeginRpFn vkCmdBeginRenderPass;
    Se64VkCmd1Fn vkCmdEndRenderPass;
    Se64VkCmdBindPipeFn vkCmdBindPipeline;
    Se64VkCmdBindDsetsFn vkCmdBindDescriptorSets;
    Se64VkCmdPushFn vkCmdPushConstants;
    Se64VkCmdDrawFn vkCmdDraw;
    Se64VkCmdBarrierFn vkCmdPipelineBarrier;
    uint64_t src_view, vs, fs, dsl, dpool, dset, playout, rp, pipe;
    uint64_t dst_view[SE64_PRESENT_AHB_SLOTS], fb[SE64_PRESENT_AHB_SLOTS];
} Se64AhbRot;

/* Pure mapping decision: dst size + affine push constants for one mode.
 * 0 = ok, -1 = unsupported mode/size (caller stays fail-closed). */
static int se64_ahb_rot_params(uint32_t mode, uint32_t sw, uint32_t sh, uint32_t* dw, uint32_t* dh, int32_t pc[8]) {
    memset(pc, 0, 8 * sizeof pc[0]);
    if (!sw || !sh || sw > 16384u || sh > 16384u) return -1;
    if (mode == 90u) {        /* src = (y, sh-1-x) */
        pc[0] = 0; pc[1] = 1; pc[2] = 0;
        pc[4] = -1; pc[5] = 0; pc[6] = (int32_t)sh - 1;
    } else if (mode == 270u) { /* src = (sw-1-y, x) */
        pc[0] = 0; pc[1] = -1; pc[2] = (int32_t)sw - 1;
        pc[4] = 1; pc[5] = 0; pc[6] = 0;
    } else {
        return -1;
    }
    *dw = sh;
    *dh = sw;
    return 0;
}

#define SE64_AHB_ROT_RESOLVE(field, name) \
    do { rot->field = (__typeof__(rot->field))gdpa(dev, name); if (!rot->field) { fprintf(stderr, "se64_present_ahb prerot_resolve_failed %s\n", name); return -1; } } while (0)
static int se64_ahb_rot_resolve(Se64AhbRot* rot, Se64VkProcAddrFn gdpa, uint64_t dev) {
    if (!gdpa) return -1;
    SE64_AHB_ROT_RESOLVE(vkCreateImageView, "vkCreateImageView");
    SE64_AHB_ROT_RESOLVE(vkDestroyImageView, "vkDestroyImageView");
    SE64_AHB_ROT_RESOLVE(vkCreateShaderModule, "vkCreateShaderModule");
    SE64_AHB_ROT_RESOLVE(vkDestroyShaderModule, "vkDestroyShaderModule");
    SE64_AHB_ROT_RESOLVE(vkCreateDescriptorSetLayout, "vkCreateDescriptorSetLayout");
    SE64_AHB_ROT_RESOLVE(vkDestroyDescriptorSetLayout, "vkDestroyDescriptorSetLayout");
    SE64_AHB_ROT_RESOLVE(vkCreateDescriptorPool, "vkCreateDescriptorPool");
    SE64_AHB_ROT_RESOLVE(vkDestroyDescriptorPool, "vkDestroyDescriptorPool");
    SE64_AHB_ROT_RESOLVE(vkAllocateDescriptorSets, "vkAllocateDescriptorSets");
    SE64_AHB_ROT_RESOLVE(vkUpdateDescriptorSets, "vkUpdateDescriptorSets");
    SE64_AHB_ROT_RESOLVE(vkCreatePipelineLayout, "vkCreatePipelineLayout");
    SE64_AHB_ROT_RESOLVE(vkDestroyPipelineLayout, "vkDestroyPipelineLayout");
    SE64_AHB_ROT_RESOLVE(vkCreateRenderPass, "vkCreateRenderPass");
    SE64_AHB_ROT_RESOLVE(vkDestroyRenderPass, "vkDestroyRenderPass");
    SE64_AHB_ROT_RESOLVE(vkCreateFramebuffer, "vkCreateFramebuffer");
    SE64_AHB_ROT_RESOLVE(vkDestroyFramebuffer, "vkDestroyFramebuffer");
    SE64_AHB_ROT_RESOLVE(vkCreateGraphicsPipelines, "vkCreateGraphicsPipelines");
    SE64_AHB_ROT_RESOLVE(vkDestroyPipeline, "vkDestroyPipeline");
    SE64_AHB_ROT_RESOLVE(vkCmdBeginRenderPass, "vkCmdBeginRenderPass");
    SE64_AHB_ROT_RESOLVE(vkCmdEndRenderPass, "vkCmdEndRenderPass");
    SE64_AHB_ROT_RESOLVE(vkCmdBindPipeline, "vkCmdBindPipeline");
    SE64_AHB_ROT_RESOLVE(vkCmdBindDescriptorSets, "vkCmdBindDescriptorSets");
    SE64_AHB_ROT_RESOLVE(vkCmdPushConstants, "vkCmdPushConstants");
    SE64_AHB_ROT_RESOLVE(vkCmdDraw, "vkCmdDraw");
    SE64_AHB_ROT_RESOLVE(vkCmdPipelineBarrier, "vkCmdPipelineBarrier");
    return 0;
}
#undef SE64_AHB_ROT_RESOLVE

static void se64_ahb_rot_destroy(Se64AhbRot* rot, uint64_t dev) {
    unsigned i;
    for (i = 0; i < SE64_PRESENT_AHB_SLOTS; ++i) {
        if (rot->fb[i]) { rot->vkDestroyFramebuffer(dev, rot->fb[i], NULL); rot->fb[i] = 0; }
        if (rot->dst_view[i]) { rot->vkDestroyImageView(dev, rot->dst_view[i], NULL); rot->dst_view[i] = 0; }
    }
    if (rot->pipe) { rot->vkDestroyPipeline(dev, rot->pipe, NULL); rot->pipe = 0; }
    if (rot->rp) { rot->vkDestroyRenderPass(dev, rot->rp, NULL); rot->rp = 0; }
    if (rot->playout) { rot->vkDestroyPipelineLayout(dev, rot->playout, NULL); rot->playout = 0; }
    if (rot->dpool) { rot->vkDestroyDescriptorPool(dev, rot->dpool, NULL); rot->dpool = 0; rot->dset = 0; }
    if (rot->dsl) { rot->vkDestroyDescriptorSetLayout(dev, rot->dsl, NULL); rot->dsl = 0; }
    if (rot->fs) { rot->vkDestroyShaderModule(dev, rot->fs, NULL); rot->fs = 0; }
    if (rot->vs) { rot->vkDestroyShaderModule(dev, rot->vs, NULL); rot->vs = 0; }
    if (rot->src_view) { rot->vkDestroyImageView(dev, rot->src_view, NULL); rot->src_view = 0; }
}

static uint64_t se64_ahb_rot_view(Se64AhbRot* rot, uint64_t dev, uint64_t image) {
    Se64VkImageViewInfo vi;
    uint64_t v = 0;
    memset(&vi, 0, sizeof vi);
    vi.sType = SE64_AHB_VK_ST_IMAGE_VIEW;
    vi.image = image;
    vi.viewType = SE64_AHB_VK_IMAGE_VIEW_2D;
    vi.format = SE64_AHB_VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange.aspectMask = SE64_AHB_VK_ASPECT_COLOR;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    if (rot->vkCreateImageView(dev, &vi, NULL, &v) != SE64_AHB_VK_SUCCESS) return 0;
    return v;
}

/* Build every object of the rotating pass. src_layout = the backbuffer's
 * resting layout (DXVK default, restored after every pass). Fails closed:
 * on -1 everything created so far is destroyed again. */
static int se64_ahb_rot_setup(Se64AhbRot* rot, uint64_t dev, uint32_t mode, uint64_t src_image, uint32_t src_w, uint32_t src_h,
                              uint32_t src_layout, const uint64_t* dst_images, unsigned nslots, const char** why) {
    unsigned i;
    *why = "params";
    if (nslots > SE64_PRESENT_AHB_SLOTS || se64_ahb_rot_params(mode, src_w, src_h, &rot->dst_w, &rot->dst_h, rot->pc) != 0) return -1;
    se64_ahb_rot_destroy(rot, dev);
    rot->mode = mode;
    rot->src_w = src_w;
    rot->src_h = src_h;
    rot->nslots = nslots;
    rot->sample_layout = src_layout == SE64_AHB_VK_IMAGE_LAYOUT_GENERAL ? SE64_AHB_VK_IMAGE_LAYOUT_GENERAL : SE64_AHB_VK_IMAGE_LAYOUT_SHADER_READ_ONLY;
    *why = "src_view";
    if (!(rot->src_view = se64_ahb_rot_view(rot, dev, src_image))) goto fail;
    {
        Se64VkShaderModuleInfo sm;
        memset(&sm, 0, sizeof sm);
        sm.sType = SE64_AHB_VK_ST_SHADER_MODULE;
        sm.codeSize = sizeof se64_ahb_rot_vs_spv;
        sm.pCode = se64_ahb_rot_vs_spv;
        *why = "vs";
        if (rot->vkCreateShaderModule(dev, &sm, NULL, &rot->vs) != SE64_AHB_VK_SUCCESS) goto fail;
        sm.codeSize = sizeof se64_ahb_rot_fs_spv;
        sm.pCode = se64_ahb_rot_fs_spv;
        *why = "fs";
        if (rot->vkCreateShaderModule(dev, &sm, NULL, &rot->fs) != SE64_AHB_VK_SUCCESS) goto fail;
    }
    {
        Se64VkDslBinding b;
        Se64VkDslInfo dl;
        Se64VkPoolSize ps;
        Se64VkDpoolInfo dp;
        Se64VkDsetAlloc da;
        Se64VkDescImageInfo ii;
        Se64VkWriteDset w;
        Se64VkPushRange pr;
        Se64VkPipeLayoutInfo pl;
        memset(&b, 0, sizeof b);
        b.binding = 0;
        b.descriptorType = SE64_AHB_VK_DESC_SAMPLED_IMAGE;
        b.descriptorCount = 1;
        b.stageFlags = SE64_AHB_VK_SHADER_FRAGMENT;
        memset(&dl, 0, sizeof dl);
        dl.sType = SE64_AHB_VK_ST_DSL;
        dl.bindingCount = 1;
        dl.pBindings = &b;
        *why = "dsl";
        if (rot->vkCreateDescriptorSetLayout(dev, &dl, NULL, &rot->dsl) != SE64_AHB_VK_SUCCESS) goto fail;
        ps.type = SE64_AHB_VK_DESC_SAMPLED_IMAGE;
        ps.descriptorCount = 1;
        memset(&dp, 0, sizeof dp);
        dp.sType = SE64_AHB_VK_ST_DPOOL;
        dp.maxSets = 1;
        dp.poolSizeCount = 1;
        dp.pPoolSizes = &ps;
        *why = "dpool";
        if (rot->vkCreateDescriptorPool(dev, &dp, NULL, &rot->dpool) != SE64_AHB_VK_SUCCESS) goto fail;
        memset(&da, 0, sizeof da);
        da.sType = SE64_AHB_VK_ST_DSET_ALLOC;
        da.descriptorPool = rot->dpool;
        da.descriptorSetCount = 1;
        da.pSetLayouts = &rot->dsl;
        *why = "dset";
        if (rot->vkAllocateDescriptorSets(dev, &da, &rot->dset) != SE64_AHB_VK_SUCCESS) goto fail;
        memset(&ii, 0, sizeof ii);
        ii.imageView = rot->src_view;
        ii.imageLayout = rot->sample_layout;
        memset(&w, 0, sizeof w);
        w.sType = SE64_AHB_VK_ST_WRITE_DSET;
        w.dstSet = rot->dset;
        w.descriptorCount = 1;
        w.descriptorType = SE64_AHB_VK_DESC_SAMPLED_IMAGE;
        w.pImageInfo = &ii;
        rot->vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
        pr.stageFlags = SE64_AHB_VK_SHADER_FRAGMENT;
        pr.offset = 0;
        pr.size = SE64_AHB_ROT_PC_BYTES;
        memset(&pl, 0, sizeof pl);
        pl.sType = SE64_AHB_VK_ST_PIPE_LAYOUT;
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &rot->dsl;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &pr;
        *why = "playout";
        if (rot->vkCreatePipelineLayout(dev, &pl, NULL, &rot->playout) != SE64_AHB_VK_SUCCESS) goto fail;
    }
    {
        Se64VkAttachDesc ad;
        Se64VkAttachRef ar;
        Se64VkSubpassDesc sd;
        Se64VkSubpassDep dep;
        Se64VkRenderPassInfo rp;
        memset(&ad, 0, sizeof ad);
        ad.format = SE64_AHB_VK_FORMAT_R8G8B8A8_UNORM;
        ad.samples = 1;
        ad.loadOp = 2;        /* DONT_CARE: every texel is written */
        ad.storeOp = 0;       /* STORE */
        ad.stencilLoadOp = 2; /* DONT_CARE */
        ad.stencilStoreOp = 1; /* DONT_CARE */
        ad.initialLayout = 0; /* UNDEFINED: old contents are never read */
        ad.finalLayout = SE64_AHB_VK_IMAGE_LAYOUT_GENERAL; /* same resting layout as the copy path */
        ar.attachment = 0;
        ar.layout = SE64_AHB_VK_IMAGE_LAYOUT_COLOR_ATTACHMENT;
        memset(&sd, 0, sizeof sd);
        sd.pipelineBindPoint = 0; /* GRAPHICS */
        sd.colorAttachmentCount = 1;
        sd.pColorAttachments = &ar;
        /* WAW vs. the previous pass into the same slot (and the acquire
         * semaphore wait, which is at ALL_COMMANDS) */
        memset(&dep, 0, sizeof dep);
        dep.srcSubpass = SE64_AHB_VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = SE64_AHB_VK_STAGE_COLOR_ATTACHMENT_OUTPUT | SE64_AHB_VK_STAGE_TRANSFER;
        dep.dstStageMask = SE64_AHB_VK_STAGE_COLOR_ATTACHMENT_OUTPUT;
        dep.srcAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_TRANSFER_WRITE;
        dep.dstAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_READ;
        memset(&rp, 0, sizeof rp);
        rp.sType = SE64_AHB_VK_ST_RENDER_PASS;
        rp.attachmentCount = 1;
        rp.pAttachments = &ad;
        rp.subpassCount = 1;
        rp.pSubpasses = &sd;
        rp.dependencyCount = 1;
        rp.pDependencies = &dep;
        *why = "render_pass";
        if (rot->vkCreateRenderPass(dev, &rp, NULL, &rot->rp) != SE64_AHB_VK_SUCCESS) goto fail;
    }
    {
        Se64VkPipeStage st[2];
        Se64VkPipeVertexInput vin;
        Se64VkPipeInputAssembly ia;
        Se64VkViewport vp;
        Se64VkRect2D sc;
        Se64VkPipeViewport vps;
        Se64VkPipeRaster rs;
        Se64VkPipeMultisample ms;
        Se64VkBlendAttach ba;
        Se64VkPipeBlend bs;
        Se64VkGraphicsPipeInfo gp;
        memset(st, 0, sizeof st);
        st[0].sType = st[1].sType = SE64_AHB_VK_ST_PIPE_STAGE;
        st[0].stage = SE64_AHB_VK_SHADER_VERTEX;
        st[0].module = rot->vs;
        st[0].pName = "main";
        st[1].stage = SE64_AHB_VK_SHADER_FRAGMENT;
        st[1].module = rot->fs;
        st[1].pName = "main";
        memset(&vin, 0, sizeof vin);
        vin.sType = SE64_AHB_VK_ST_PIPE_VERTEX_INPUT;
        memset(&ia, 0, sizeof ia);
        ia.sType = SE64_AHB_VK_ST_PIPE_INPUT_ASSEMBLY;
        ia.topology = 3; /* TRIANGLE_LIST */
        vp.x = 0.0f; vp.y = 0.0f;
        vp.width = (float)rot->dst_w; vp.height = (float)rot->dst_h;
        vp.minDepth = 0.0f; vp.maxDepth = 1.0f;
        sc.x = 0; sc.y = 0; sc.width = rot->dst_w; sc.height = rot->dst_h;
        memset(&vps, 0, sizeof vps);
        vps.sType = SE64_AHB_VK_ST_PIPE_VIEWPORT;
        vps.viewportCount = 1; vps.pViewports = &vp;
        vps.scissorCount = 1; vps.pScissors = &sc;
        memset(&rs, 0, sizeof rs);
        rs.sType = SE64_AHB_VK_ST_PIPE_RASTER;
        rs.polygonMode = 0; /* FILL */
        rs.cullMode = 0;    /* NONE */
        rs.frontFace = 0;
        rs.lineWidth = 1.0f;
        memset(&ms, 0, sizeof ms);
        ms.sType = SE64_AHB_VK_ST_PIPE_MULTISAMPLE;
        ms.rasterizationSamples = 1;
        memset(&ba, 0, sizeof ba);
        ba.colorWriteMask = 0xFu;
        memset(&bs, 0, sizeof bs);
        bs.sType = SE64_AHB_VK_ST_PIPE_BLEND;
        bs.attachmentCount = 1;
        bs.pAttachments = &ba;
        memset(&gp, 0, sizeof gp);
        gp.sType = SE64_AHB_VK_ST_GRAPHICS_PIPE;
        gp.stageCount = 2;
        gp.pStages = st;
        gp.pVertexInputState = &vin;
        gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vps;
        gp.pRasterizationState = &rs;
        gp.pMultisampleState = &ms;
        gp.pColorBlendState = &bs;
        gp.layout = rot->playout;
        gp.renderPass = rot->rp;
        gp.basePipelineIndex = -1;
        *why = "pipeline";
        if (rot->vkCreateGraphicsPipelines(dev, 0, 1, &gp, NULL, &rot->pipe) != SE64_AHB_VK_SUCCESS) goto fail;
    }
    for (i = 0; i < nslots; ++i) {
        Se64VkFramebufferInfo fi;
        *why = "dst_view";
        if (!(rot->dst_view[i] = se64_ahb_rot_view(rot, dev, dst_images[i]))) goto fail;
        memset(&fi, 0, sizeof fi);
        fi.sType = SE64_AHB_VK_ST_FRAMEBUFFER;
        fi.renderPass = rot->rp;
        fi.attachmentCount = 1;
        fi.pAttachments = &rot->dst_view[i];
        fi.width = rot->dst_w;
        fi.height = rot->dst_h;
        fi.layers = 1;
        *why = "framebuffer";
        if (rot->vkCreateFramebuffer(dev, &fi, NULL, &rot->fb[i]) != SE64_AHB_VK_SUCCESS) goto fail;
    }
    *why = "ok";
    return 0;
fail:
    se64_ahb_rot_destroy(rot, dev);
    rot->mode = 0;
    return -1;
}

/* Record the rotating pass for one slot into an open command buffer. The
 * backbuffer goes resting layout -> sample layout (barrier also makes DXVK's
 * frame writes visible) -> back, inside this command buffer, exactly like the
 * copy path keeps DXVK's layout tracking intact. */
static void se64_ahb_rot_record(Se64AhbRot* rot, uint64_t cmd, unsigned slot, uint64_t src_image, uint32_t src_layout) {
    Se64VkImageBarrierWire ib;
    Se64VkRenderPassBegin rb;
    memset(&ib, 0, sizeof ib);
    ib.sType = SE64_AHB_VK_ST_IMAGE_BARRIER;
    ib.srcAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_TRANSFER_WRITE;
    ib.dstAccessMask = SE64_AHB_VK_ACCESS_SHADER_READ;
    ib.oldLayout = src_layout;
    ib.newLayout = rot->sample_layout;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = SE64_AHB_VK_QUEUE_FAMILY_IGNORED;
    ib.image = src_image;
    ib.subresourceRange.aspectMask = SE64_AHB_VK_ASPECT_COLOR;
    ib.subresourceRange.levelCount = 1;
    ib.subresourceRange.layerCount = 1;
    rot->vkCmdPipelineBarrier(cmd, SE64_AHB_VK_STAGE_ALL_COMMANDS, SE64_AHB_VK_STAGE_FRAGMENT_SHADER, 0, 0, NULL, 0, NULL, 1, &ib);
    memset(&rb, 0, sizeof rb);
    rb.sType = SE64_AHB_VK_ST_RENDER_PASS_BEGIN;
    rb.renderPass = rot->rp;
    rb.framebuffer = rot->fb[slot];
    rb.renderArea.width = rot->dst_w;
    rb.renderArea.height = rot->dst_h;
    rot->vkCmdBeginRenderPass(cmd, &rb, 0 /* INLINE */);
    rot->vkCmdBindPipeline(cmd, 0, rot->pipe);
    rot->vkCmdBindDescriptorSets(cmd, 0, rot->playout, 0, 1, &rot->dset, 0, NULL);
    rot->vkCmdPushConstants(cmd, rot->playout, SE64_AHB_VK_SHADER_FRAGMENT, 0, SE64_AHB_ROT_PC_BYTES, rot->pc);
    rot->vkCmdDraw(cmd, 3, 1, 0, 0);
    rot->vkCmdEndRenderPass(cmd);
    if (src_layout != rot->sample_layout) {
        ib.srcAccessMask = SE64_AHB_VK_ACCESS_SHADER_READ;
        ib.dstAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_SHADER_READ | SE64_AHB_VK_ACCESS_TRANSFER_WRITE;
        ib.oldLayout = rot->sample_layout;
        ib.newLayout = src_layout;
        rot->vkCmdPipelineBarrier(cmd, SE64_AHB_VK_STAGE_FRAGMENT_SHADER, SE64_AHB_VK_STAGE_ALL_COMMANDS, 0, 0, NULL, 0, NULL, 1, &ib);
    }
}
/* ---- end prerot1 ---------------------------------------------------------- */

/* ---- SE64_PRESENT_AHB_FSR: AMD FSR 1.0 (EASU + RCAS) + bilinear upscale ---
 * Opt-in ("FSR1" CONFIG tag): spatial upscaling from guest backbuffer
 * src_w x src_h to landscape out_w x out_h, optionally combined with
 * pre-rotation (rot = 0 / 90 / 270) into the final dst_w x dst_h AHB image.
 *   fsr_mode 1: Pass 1 EASU (12-tap directional Lanczos-2) -> intermediate
 *               out_w x out_h RGBA8 image; Pass 2 RCAS (5-tap contrast-
 *               adaptive sharpening) + rot -> AHB slot image.
 *   fsr_mode 2: Single-pass EASU + rot directly into AHB (zero intermediate).
 *   fsr_mode 0: Single-pass bilinear + rot directly into AHB (when OUT_SIZE
 *               != src_size; when OUT_SIZE is unset/==src and FSR=0, the
 *               unchanged legacy copy / ROT1 path runs instead).
 * Sharpness convention (AMD FidelityFX FSR 1.0 FsrRcasCon stops):
 *   SE64_PRESENT_AHB_FSR_SHARP in [0.0, 2.0], default 0.2;
 *   0.0 = max sharpening (scale = 1.0), 2.0 = minimal (scale = 0.25).
 * Regenerate SPIR-V: present_ahb_fsr_spirv64.py [--check]. */
static const uint32_t se64_ahb_fsr_easu_fs_spv[6441] = {
    0x07230203u, 0x00010000u, 0x000d000bu, 0x00000a98u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x000000dau, 0x00000414u, 0x00030010u,
    0x00000004u, 0x00000007u, 0x00040047u, 0x000000dau, 0x0000000bu, 0x0000000fu, 0x00030047u, 0x000000e0u,
    0x00000002u, 0x00050048u, 0x000000e0u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00050048u, 0x000000e0u,
    0x00000001u, 0x00000023u, 0x00000010u, 0x00050048u, 0x000000e0u, 0x00000002u, 0x00000023u, 0x00000020u,
    0x00030047u, 0x00000128u, 0x00000000u, 0x00040047u, 0x00000128u, 0x00000021u, 0x00000000u, 0x00040047u,
    0x00000128u, 0x00000022u, 0x00000000u, 0x00030047u, 0x00000129u, 0x00000000u, 0x00030047u, 0x00000131u,
    0x00000000u, 0x00030047u, 0x00000133u, 0x00000000u, 0x00030047u, 0x00000139u, 0x00000000u, 0x00030047u,
    0x0000013bu, 0x00000000u, 0x00030047u, 0x00000141u, 0x00000000u, 0x00030047u, 0x00000143u, 0x00000000u,
    0x00030047u, 0x00000148u, 0x00000000u, 0x00030047u, 0x0000014au, 0x00000000u, 0x00030047u, 0x00000150u,
    0x00000000u, 0x00030047u, 0x00000152u, 0x00000000u, 0x00030047u, 0x00000158u, 0x00000000u, 0x00030047u,
    0x0000015au, 0x00000000u, 0x00030047u, 0x00000160u, 0x00000000u, 0x00030047u, 0x00000162u, 0x00000000u,
    0x00030047u, 0x00000168u, 0x00000000u, 0x00030047u, 0x0000016au, 0x00000000u, 0x00030047u, 0x00000170u,
    0x00000000u, 0x00030047u, 0x00000172u, 0x00000000u, 0x00030047u, 0x00000178u, 0x00000000u, 0x00030047u,
    0x0000017au, 0x00000000u, 0x00030047u, 0x00000180u, 0x00000000u, 0x00030047u, 0x00000182u, 0x00000000u,
    0x00030047u, 0x00000188u, 0x00000000u, 0x00030047u, 0x0000018cu, 0x00000000u, 0x00030047u, 0x00000191u,
    0x00000000u, 0x00030047u, 0x00000196u, 0x00000000u, 0x00030047u, 0x0000019bu, 0x00000000u, 0x00030047u,
    0x000001a0u, 0x00000000u, 0x00030047u, 0x000001a5u, 0x00000000u, 0x00030047u, 0x000001aau, 0x00000000u,
    0x00030047u, 0x000001afu, 0x00000000u, 0x00030047u, 0x000001b4u, 0x00000000u, 0x00030047u, 0x000001b9u,
    0x00000000u, 0x00030047u, 0x000001beu, 0x00000000u, 0x00030047u, 0x000001c3u, 0x00000000u, 0x00030047u,
    0x000001c7u, 0x00000000u, 0x00030047u, 0x000001c8u, 0x00000000u, 0x00030047u, 0x000001cbu, 0x00000000u,
    0x00030047u, 0x000001ccu, 0x00000000u, 0x00030047u, 0x000001d2u, 0x00000000u, 0x00030047u, 0x000001e8u,
    0x00000000u, 0x00030047u, 0x000001feu, 0x00000000u, 0x00030047u, 0x00000215u, 0x00000000u, 0x00030047u,
    0x0000022bu, 0x00000000u, 0x00030047u, 0x00000235u, 0x00000000u, 0x00030047u, 0x00000237u, 0x00000000u,
    0x00030047u, 0x00000239u, 0x00000000u, 0x00030047u, 0x0000023cu, 0x00000000u, 0x00030047u, 0x0000023fu,
    0x00000000u, 0x00030047u, 0x00000240u, 0x00000000u, 0x00030047u, 0x00000242u, 0x00000000u, 0x00030047u,
    0x00000243u, 0x00000000u, 0x00030047u, 0x00000244u, 0x00000000u, 0x00030047u, 0x00000245u, 0x00000000u,
    0x00030047u, 0x00000248u, 0x00000000u, 0x00030047u, 0x0000024au, 0x00000000u, 0x00030047u, 0x0000024bu,
    0x00000000u, 0x00030047u, 0x0000024du, 0x00000000u, 0x00030047u, 0x0000024eu, 0x00000000u, 0x00030047u,
    0x0000024fu, 0x00000000u, 0x00030047u, 0x00000253u, 0x00000000u, 0x00030047u, 0x00000254u, 0x00000000u,
    0x00030047u, 0x00000257u, 0x00000000u, 0x00030047u, 0x0000025du, 0x00000000u, 0x00030047u, 0x00000262u,
    0x00000000u, 0x00030047u, 0x00000263u, 0x00000000u, 0x00030047u, 0x00000269u, 0x00000000u, 0x00030047u,
    0x0000026eu, 0x00000000u, 0x00030047u, 0x0000026fu, 0x00000000u, 0x00030047u, 0x00000276u, 0x00000000u,
    0x00030047u, 0x0000028cu, 0x00000000u, 0x00030047u, 0x000002a2u, 0x00000000u, 0x00030047u, 0x000002b7u,
    0x00000000u, 0x00030047u, 0x000002ccu, 0x00000000u, 0x00030047u, 0x000002e3u, 0x00000000u, 0x00030047u,
    0x000002f9u, 0x00000000u, 0x00030047u, 0x0000030fu, 0x00000000u, 0x00030047u, 0x00000325u, 0x00000000u,
    0x00030047u, 0x0000033bu, 0x00000000u, 0x00030047u, 0x00000351u, 0x00000000u, 0x00030047u, 0x00000367u,
    0x00000000u, 0x00030047u, 0x0000037eu, 0x00000000u, 0x00030047u, 0x0000037fu, 0x00000000u, 0x00030047u,
    0x00000380u, 0x00000000u, 0x00030047u, 0x00000383u, 0x00000000u, 0x00030047u, 0x000003bbu, 0x00000000u,
    0x00030047u, 0x000003beu, 0x00000000u, 0x00030047u, 0x000003c0u, 0x00000000u, 0x00030047u, 0x000003c1u,
    0x00000000u, 0x00030047u, 0x000003c5u, 0x00000000u, 0x00030047u, 0x000003c6u, 0x00000000u, 0x00030047u,
    0x000003cdu, 0x00000000u, 0x00030047u, 0x000003d1u, 0x00000000u, 0x00030047u, 0x000003d3u, 0x00000000u,
    0x00030047u, 0x000003d4u, 0x00000000u, 0x00030047u, 0x000003d7u, 0x00000000u, 0x00030047u, 0x000003d8u,
    0x00000000u, 0x00030047u, 0x000003d9u, 0x00000000u, 0x00030047u, 0x000003dbu, 0x00000000u, 0x00030047u,
    0x000003deu, 0x00000000u, 0x00030047u, 0x000003dfu, 0x00000000u, 0x00030047u, 0x000003e0u, 0x00000000u,
    0x00030047u, 0x000003e2u, 0x00000000u, 0x00030047u, 0x000003e5u, 0x00000000u, 0x00030047u, 0x000003e9u,
    0x00000000u, 0x00030047u, 0x000003ecu, 0x00000000u, 0x00030047u, 0x000003f1u, 0x00000000u, 0x00030047u,
    0x000003f2u, 0x00000000u, 0x00030047u, 0x000003f4u, 0x00000000u, 0x00030047u, 0x000003f7u, 0x00000000u,
    0x00030047u, 0x000003f9u, 0x00000000u, 0x00030047u, 0x000003fcu, 0x00000000u, 0x00030047u, 0x000003fdu,
    0x00000000u, 0x00030047u, 0x00000400u, 0x00000000u, 0x00030047u, 0x00000403u, 0x00000000u, 0x00030047u,
    0x00000405u, 0x00000000u, 0x00030047u, 0x00000408u, 0x00000000u, 0x00030047u, 0x0000040au, 0x00000000u,
    0x00030047u, 0x0000040cu, 0x00000000u, 0x00030047u, 0x0000040fu, 0x00000000u, 0x00030047u, 0x00000412u,
    0x00000000u, 0x00030047u, 0x00000414u, 0x00000000u, 0x00040047u, 0x00000414u, 0x0000001eu, 0x00000000u,
    0x00030047u, 0x00000417u, 0x00000000u, 0x00030047u, 0x00000418u, 0x00000000u, 0x00030047u, 0x00000419u,
    0x00000000u, 0x00030047u, 0x0000041au, 0x00000000u, 0x00030047u, 0x0000041eu, 0x00000000u, 0x00030047u,
    0x0000041fu, 0x00000000u, 0x00030047u, 0x00000421u, 0x00000000u, 0x00030047u, 0x00000422u, 0x00000000u,
    0x00030047u, 0x00000424u, 0x00000000u, 0x00030047u, 0x00000425u, 0x00000000u, 0x00030047u, 0x00000426u,
    0x00000000u, 0x00030047u, 0x0000042au, 0x00000000u, 0x00030047u, 0x0000042bu, 0x00000000u, 0x00030047u,
    0x0000042du, 0x00000000u, 0x00030047u, 0x0000042eu, 0x00000000u, 0x00030047u, 0x00000430u, 0x00000000u,
    0x00030047u, 0x00000431u, 0x00000000u, 0x00030047u, 0x00000432u, 0x00000000u, 0x00030047u, 0x00000436u,
    0x00000000u, 0x00030047u, 0x00000437u, 0x00000000u, 0x00030047u, 0x00000439u, 0x00000000u, 0x00030047u,
    0x0000043au, 0x00000000u, 0x00030047u, 0x0000043cu, 0x00000000u, 0x00030047u, 0x0000043du, 0x00000000u,
    0x00030047u, 0x0000043eu, 0x00000000u, 0x00030047u, 0x00000442u, 0x00000000u, 0x00030047u, 0x00000443u,
    0x00000000u, 0x00030047u, 0x00000445u, 0x00000000u, 0x00030047u, 0x00000446u, 0x00000000u, 0x00030047u,
    0x00000448u, 0x00000000u, 0x00030047u, 0x00000449u, 0x00000000u, 0x00030047u, 0x0000044au, 0x00000000u,
    0x00030047u, 0x0000044eu, 0x00000000u, 0x00030047u, 0x0000044fu, 0x00000000u, 0x00030047u, 0x00000451u,
    0x00000000u, 0x00030047u, 0x00000452u, 0x00000000u, 0x00030047u, 0x00000454u, 0x00000000u, 0x00030047u,
    0x00000455u, 0x00000000u, 0x00030047u, 0x00000456u, 0x00000000u, 0x00030047u, 0x0000045au, 0x00000000u,
    0x00030047u, 0x0000045bu, 0x00000000u, 0x00030047u, 0x0000045du, 0x00000000u, 0x00030047u, 0x0000045eu,
    0x00000000u, 0x00030047u, 0x00000460u, 0x00000000u, 0x00030047u, 0x00000461u, 0x00000000u, 0x00030047u,
    0x00000462u, 0x00000000u, 0x00030047u, 0x00000466u, 0x00000000u, 0x00030047u, 0x00000467u, 0x00000000u,
    0x00030047u, 0x00000469u, 0x00000000u, 0x00030047u, 0x0000046au, 0x00000000u, 0x00030047u, 0x0000046cu,
    0x00000000u, 0x00030047u, 0x0000046du, 0x00000000u, 0x00030047u, 0x0000046eu, 0x00000000u, 0x00030047u,
    0x00000472u, 0x00000000u, 0x00030047u, 0x00000473u, 0x00000000u, 0x00030047u, 0x00000475u, 0x00000000u,
    0x00030047u, 0x00000476u, 0x00000000u, 0x00030047u, 0x00000478u, 0x00000000u, 0x00030047u, 0x00000479u,
    0x00000000u, 0x00030047u, 0x0000047au, 0x00000000u, 0x00030047u, 0x0000047eu, 0x00000000u, 0x00030047u,
    0x0000047fu, 0x00000000u, 0x00030047u, 0x00000481u, 0x00000000u, 0x00030047u, 0x00000482u, 0x00000000u,
    0x00030047u, 0x00000484u, 0x00000000u, 0x00030047u, 0x00000485u, 0x00000000u, 0x00030047u, 0x00000486u,
    0x00000000u, 0x00030047u, 0x0000048au, 0x00000000u, 0x00030047u, 0x0000048bu, 0x00000000u, 0x00030047u,
    0x0000048du, 0x00000000u, 0x00030047u, 0x0000048eu, 0x00000000u, 0x00030047u, 0x00000490u, 0x00000000u,
    0x00030047u, 0x00000491u, 0x00000000u, 0x00030047u, 0x00000492u, 0x00000000u, 0x00030047u, 0x00000496u,
    0x00000000u, 0x00030047u, 0x00000497u, 0x00000000u, 0x00030047u, 0x00000499u, 0x00000000u, 0x00030047u,
    0x0000049au, 0x00000000u, 0x00030047u, 0x0000049cu, 0x00000000u, 0x00030047u, 0x0000049du, 0x00000000u,
    0x00030047u, 0x0000049eu, 0x00000000u, 0x00030047u, 0x000004a2u, 0x00000000u, 0x00030047u, 0x000004a3u,
    0x00000000u, 0x00030047u, 0x000004a5u, 0x00000000u, 0x00030047u, 0x000004a6u, 0x00000000u, 0x00030047u,
    0x000004a8u, 0x00000000u, 0x00030047u, 0x000004a9u, 0x00000000u, 0x00030047u, 0x000004aau, 0x00000000u,
    0x00030047u, 0x000004b6u, 0x00000000u, 0x00030047u, 0x000004b9u, 0x00000000u, 0x00030047u, 0x000004bbu,
    0x00000000u, 0x00030047u, 0x000004bdu, 0x00000000u, 0x00030047u, 0x000004beu, 0x00000000u, 0x00030047u,
    0x000004c1u, 0x00000000u, 0x00030047u, 0x000004c4u, 0x00000000u, 0x00030047u, 0x000004cau, 0x00000000u,
    0x00030047u, 0x000004ccu, 0x00000000u, 0x00030047u, 0x000004cdu, 0x00000000u, 0x00030047u, 0x000004ceu,
    0x00000000u, 0x00030047u, 0x000004d1u, 0x00000000u, 0x00030047u, 0x000004d4u, 0x00000000u, 0x00030047u,
    0x000004d9u, 0x00000000u, 0x00030047u, 0x000004dcu, 0x00000000u, 0x00030047u, 0x000004deu, 0x00000000u,
    0x00030047u, 0x000004e0u, 0x00000000u, 0x00030047u, 0x000004e1u, 0x00000000u, 0x00030047u, 0x000004e4u,
    0x00000000u, 0x00030047u, 0x000004e7u, 0x00000000u, 0x00030047u, 0x000004edu, 0x00000000u, 0x00030047u,
    0x000004efu, 0x00000000u, 0x00030047u, 0x000004f0u, 0x00000000u, 0x00030047u, 0x000004f1u, 0x00000000u,
    0x00030047u, 0x000004f4u, 0x00000000u, 0x00030047u, 0x000004f7u, 0x00000000u, 0x00030047u, 0x000004f9u,
    0x00000000u, 0x00030047u, 0x00000505u, 0x00000000u, 0x00030047u, 0x0000050au, 0x00000000u, 0x00030047u,
    0x0000050du, 0x00000000u, 0x00030047u, 0x00000510u, 0x00000000u, 0x00030047u, 0x00000513u, 0x00000000u,
    0x00030047u, 0x00000516u, 0x00000000u, 0x00030047u, 0x00000519u, 0x00000000u, 0x00030047u, 0x0000051bu,
    0x00000000u, 0x00030047u, 0x0000051cu, 0x00000000u, 0x00030047u, 0x0000051du, 0x00000000u, 0x00030047u,
    0x00000520u, 0x00000000u, 0x00030047u, 0x00000523u, 0x00000000u, 0x00030047u, 0x00000525u, 0x00000000u,
    0x00030047u, 0x00000528u, 0x00000000u, 0x00030047u, 0x0000052bu, 0x00000000u, 0x00030047u, 0x0000052du,
    0x00000000u, 0x00030047u, 0x0000052fu, 0x00000000u, 0x00030047u, 0x00000530u, 0x00000000u, 0x00030047u,
    0x00000533u, 0x00000000u, 0x00030047u, 0x00000536u, 0x00000000u, 0x00030047u, 0x00000539u, 0x00000000u,
    0x00030047u, 0x0000053cu, 0x00000000u, 0x00030047u, 0x0000053eu, 0x00000000u, 0x00030047u, 0x0000053fu,
    0x00000000u, 0x00030047u, 0x00000540u, 0x00000000u, 0x00030047u, 0x00000543u, 0x00000000u, 0x00030047u,
    0x00000546u, 0x00000000u, 0x00030047u, 0x00000548u, 0x00000000u, 0x00030047u, 0x00000554u, 0x00000000u,
    0x00030047u, 0x00000557u, 0x00000000u, 0x00030047u, 0x00000559u, 0x00000000u, 0x00030047u, 0x0000055bu,
    0x00000000u, 0x00030047u, 0x0000055cu, 0x00000000u, 0x00030047u, 0x0000055fu, 0x00000000u, 0x00030047u,
    0x00000562u, 0x00000000u, 0x00030047u, 0x00000565u, 0x00000000u, 0x00030047u, 0x00000568u, 0x00000000u,
    0x00030047u, 0x0000056au, 0x00000000u, 0x00030047u, 0x0000056bu, 0x00000000u, 0x00030047u, 0x0000056cu,
    0x00000000u, 0x00030047u, 0x0000056fu, 0x00000000u, 0x00030047u, 0x00000572u, 0x00000000u, 0x00030047u,
    0x00000574u, 0x00000000u, 0x00030047u, 0x00000577u, 0x00000000u, 0x00030047u, 0x0000057cu, 0x00000000u,
    0x00030047u, 0x0000057fu, 0x00000000u, 0x00030047u, 0x00000582u, 0x00000000u, 0x00030047u, 0x00000585u,
    0x00000000u, 0x00030047u, 0x00000588u, 0x00000000u, 0x00030047u, 0x0000058bu, 0x00000000u, 0x00030047u,
    0x0000058du, 0x00000000u, 0x00030047u, 0x0000058eu, 0x00000000u, 0x00030047u, 0x0000058fu, 0x00000000u,
    0x00030047u, 0x00000592u, 0x00000000u, 0x00030047u, 0x00000595u, 0x00000000u, 0x00030047u, 0x00000597u,
    0x00000000u, 0x00030047u, 0x000005a3u, 0x00000000u, 0x00030047u, 0x000005a8u, 0x00000000u, 0x00030047u,
    0x000005abu, 0x00000000u, 0x00030047u, 0x000005aeu, 0x00000000u, 0x00030047u, 0x000005b1u, 0x00000000u,
    0x00030047u, 0x000005b4u, 0x00000000u, 0x00030047u, 0x000005b7u, 0x00000000u, 0x00030047u, 0x000005b9u,
    0x00000000u, 0x00030047u, 0x000005bau, 0x00000000u, 0x00030047u, 0x000005bbu, 0x00000000u, 0x00030047u,
    0x000005beu, 0x00000000u, 0x00030047u, 0x000005c1u, 0x00000000u, 0x00030047u, 0x000005c3u, 0x00000000u,
    0x00030047u, 0x000005c6u, 0x00000000u, 0x00030047u, 0x000005cbu, 0x00000000u, 0x00030047u, 0x000005ceu,
    0x00000000u, 0x00030047u, 0x000005d1u, 0x00000000u, 0x00030047u, 0x000005d4u, 0x00000000u, 0x00030047u,
    0x000005d7u, 0x00000000u, 0x00030047u, 0x000005dau, 0x00000000u, 0x00030047u, 0x000005dcu, 0x00000000u,
    0x00030047u, 0x000005ddu, 0x00000000u, 0x00030047u, 0x000005deu, 0x00000000u, 0x00030047u, 0x000005e1u,
    0x00000000u, 0x00030047u, 0x000005e4u, 0x00000000u, 0x00030047u, 0x000005e6u, 0x00000000u, 0x00030047u,
    0x000005eeu, 0x00000000u, 0x00030047u, 0x000005f1u, 0x00000000u, 0x00030047u, 0x000005f3u, 0x00000000u,
    0x00030047u, 0x000005f6u, 0x00000000u, 0x00030047u, 0x000005f7u, 0x00000000u, 0x00030047u, 0x000005fdu,
    0x00000000u, 0x00030047u, 0x000005feu, 0x00000000u, 0x00030047u, 0x00000603u, 0x00000000u, 0x00030047u,
    0x00000604u, 0x00000000u, 0x00030047u, 0x00000608u, 0x00000000u, 0x00030047u, 0x0000060au, 0x00000000u,
    0x00030047u, 0x0000060du, 0x00000000u, 0x00030047u, 0x0000060fu, 0x00000000u, 0x00030047u, 0x00000612u,
    0x00000000u, 0x00030047u, 0x00000613u, 0x00000000u, 0x00030047u, 0x00000615u, 0x00000000u, 0x00030047u,
    0x00000617u, 0x00000000u, 0x00030047u, 0x00000618u, 0x00000000u, 0x00030047u, 0x0000061bu, 0x00000000u,
    0x00030047u, 0x0000061cu, 0x00000000u, 0x00030047u, 0x0000061fu, 0x00000000u, 0x00030047u, 0x00000622u,
    0x00000000u, 0x00030047u, 0x00000624u, 0x00000000u, 0x00030047u, 0x00000625u, 0x00000000u, 0x00030047u,
    0x00000628u, 0x00000000u, 0x00030047u, 0x0000062bu, 0x00000000u, 0x00030047u, 0x00000638u, 0x00000000u,
    0x00030047u, 0x0000063bu, 0x00000000u, 0x00030047u, 0x0000063du, 0x00000000u, 0x00030047u, 0x00000640u,
    0x00000000u, 0x00030047u, 0x00000641u, 0x00000000u, 0x00030047u, 0x00000648u, 0x00000000u, 0x00030047u,
    0x0000064du, 0x00000000u, 0x00030047u, 0x0000064eu, 0x00000000u, 0x00030047u, 0x00000652u, 0x00000000u,
    0x00030047u, 0x00000654u, 0x00000000u, 0x00030047u, 0x00000657u, 0x00000000u, 0x00030047u, 0x00000659u,
    0x00000000u, 0x00030047u, 0x0000065cu, 0x00000000u, 0x00030047u, 0x0000065du, 0x00000000u, 0x00030047u,
    0x0000065fu, 0x00000000u, 0x00030047u, 0x00000661u, 0x00000000u, 0x00030047u, 0x00000662u, 0x00000000u,
    0x00030047u, 0x00000665u, 0x00000000u, 0x00030047u, 0x00000666u, 0x00000000u, 0x00030047u, 0x00000669u,
    0x00000000u, 0x00030047u, 0x0000066cu, 0x00000000u, 0x00030047u, 0x0000066eu, 0x00000000u, 0x00030047u,
    0x0000066fu, 0x00000000u, 0x00030047u, 0x00000672u, 0x00000000u, 0x00030047u, 0x00000675u, 0x00000000u,
    0x00030047u, 0x00000677u, 0x00000000u, 0x00030047u, 0x0000067au, 0x00000000u, 0x00030047u, 0x00000682u,
    0x00000000u, 0x00030047u, 0x00000685u, 0x00000000u, 0x00030047u, 0x00000687u, 0x00000000u, 0x00030047u,
    0x0000068au, 0x00000000u, 0x00030047u, 0x0000068bu, 0x00000000u, 0x00030047u, 0x00000692u, 0x00000000u,
    0x00030047u, 0x00000697u, 0x00000000u, 0x00030047u, 0x00000698u, 0x00000000u, 0x00030047u, 0x0000069cu,
    0x00000000u, 0x00030047u, 0x0000069eu, 0x00000000u, 0x00030047u, 0x000006a1u, 0x00000000u, 0x00030047u,
    0x000006a3u, 0x00000000u, 0x00030047u, 0x000006a6u, 0x00000000u, 0x00030047u, 0x000006a7u, 0x00000000u,
    0x00030047u, 0x000006a9u, 0x00000000u, 0x00030047u, 0x000006abu, 0x00000000u, 0x00030047u, 0x000006acu,
    0x00000000u, 0x00030047u, 0x000006afu, 0x00000000u, 0x00030047u, 0x000006b0u, 0x00000000u, 0x00030047u,
    0x000006b3u, 0x00000000u, 0x00030047u, 0x000006b6u, 0x00000000u, 0x00030047u, 0x000006b8u, 0x00000000u,
    0x00030047u, 0x000006b9u, 0x00000000u, 0x00030047u, 0x000006bcu, 0x00000000u, 0x00030047u, 0x000006bfu,
    0x00000000u, 0x00030047u, 0x000006c1u, 0x00000000u, 0x00030047u, 0x000006c4u, 0x00000000u, 0x00030047u,
    0x000006ccu, 0x00000000u, 0x00030047u, 0x000006cfu, 0x00000000u, 0x00030047u, 0x000006d1u, 0x00000000u,
    0x00030047u, 0x000006d4u, 0x00000000u, 0x00030047u, 0x000006d5u, 0x00000000u, 0x00030047u, 0x000006dcu,
    0x00000000u, 0x00030047u, 0x000006e1u, 0x00000000u, 0x00030047u, 0x000006e2u, 0x00000000u, 0x00030047u,
    0x000006e6u, 0x00000000u, 0x00030047u, 0x000006e8u, 0x00000000u, 0x00030047u, 0x000006ebu, 0x00000000u,
    0x00030047u, 0x000006edu, 0x00000000u, 0x00030047u, 0x000006f0u, 0x00000000u, 0x00030047u, 0x000006f1u,
    0x00000000u, 0x00030047u, 0x000006f3u, 0x00000000u, 0x00030047u, 0x000006f5u, 0x00000000u, 0x00030047u,
    0x000006f6u, 0x00000000u, 0x00030047u, 0x000006f9u, 0x00000000u, 0x00030047u, 0x000006fau, 0x00000000u,
    0x00030047u, 0x000006fdu, 0x00000000u, 0x00030047u, 0x00000700u, 0x00000000u, 0x00030047u, 0x00000702u,
    0x00000000u, 0x00030047u, 0x00000703u, 0x00000000u, 0x00030047u, 0x00000706u, 0x00000000u, 0x00030047u,
    0x00000709u, 0x00000000u, 0x00030047u, 0x0000070bu, 0x00000000u, 0x00030047u, 0x0000070eu, 0x00000000u,
    0x00030047u, 0x00000716u, 0x00000000u, 0x00030047u, 0x00000719u, 0x00000000u, 0x00030047u, 0x0000071bu,
    0x00000000u, 0x00030047u, 0x0000071eu, 0x00000000u, 0x00030047u, 0x0000071fu, 0x00000000u, 0x00030047u,
    0x00000726u, 0x00000000u, 0x00030047u, 0x0000072bu, 0x00000000u, 0x00030047u, 0x0000072cu, 0x00000000u,
    0x00030047u, 0x00000730u, 0x00000000u, 0x00030047u, 0x00000732u, 0x00000000u, 0x00030047u, 0x00000735u,
    0x00000000u, 0x00030047u, 0x00000737u, 0x00000000u, 0x00030047u, 0x0000073au, 0x00000000u, 0x00030047u,
    0x0000073bu, 0x00000000u, 0x00030047u, 0x0000073du, 0x00000000u, 0x00030047u, 0x0000073fu, 0x00000000u,
    0x00030047u, 0x00000740u, 0x00000000u, 0x00030047u, 0x00000743u, 0x00000000u, 0x00030047u, 0x00000744u,
    0x00000000u, 0x00030047u, 0x00000747u, 0x00000000u, 0x00030047u, 0x0000074au, 0x00000000u, 0x00030047u,
    0x0000074cu, 0x00000000u, 0x00030047u, 0x0000074du, 0x00000000u, 0x00030047u, 0x00000750u, 0x00000000u,
    0x00030047u, 0x00000753u, 0x00000000u, 0x00030047u, 0x00000755u, 0x00000000u, 0x00030047u, 0x00000758u,
    0x00000000u, 0x00030047u, 0x00000760u, 0x00000000u, 0x00030047u, 0x00000763u, 0x00000000u, 0x00030047u,
    0x00000765u, 0x00000000u, 0x00030047u, 0x00000768u, 0x00000000u, 0x00030047u, 0x00000769u, 0x00000000u,
    0x00030047u, 0x00000770u, 0x00000000u, 0x00030047u, 0x00000775u, 0x00000000u, 0x00030047u, 0x00000776u,
    0x00000000u, 0x00030047u, 0x0000077au, 0x00000000u, 0x00030047u, 0x0000077cu, 0x00000000u, 0x00030047u,
    0x0000077fu, 0x00000000u, 0x00030047u, 0x00000781u, 0x00000000u, 0x00030047u, 0x00000784u, 0x00000000u,
    0x00030047u, 0x00000785u, 0x00000000u, 0x00030047u, 0x00000787u, 0x00000000u, 0x00030047u, 0x00000789u,
    0x00000000u, 0x00030047u, 0x0000078au, 0x00000000u, 0x00030047u, 0x0000078du, 0x00000000u, 0x00030047u,
    0x0000078eu, 0x00000000u, 0x00030047u, 0x00000791u, 0x00000000u, 0x00030047u, 0x00000794u, 0x00000000u,
    0x00030047u, 0x00000796u, 0x00000000u, 0x00030047u, 0x00000797u, 0x00000000u, 0x00030047u, 0x0000079au,
    0x00000000u, 0x00030047u, 0x0000079du, 0x00000000u, 0x00030047u, 0x0000079fu, 0x00000000u, 0x00030047u,
    0x000007a2u, 0x00000000u, 0x00030047u, 0x000007aau, 0x00000000u, 0x00030047u, 0x000007adu, 0x00000000u,
    0x00030047u, 0x000007afu, 0x00000000u, 0x00030047u, 0x000007b2u, 0x00000000u, 0x00030047u, 0x000007b3u,
    0x00000000u, 0x00030047u, 0x000007bau, 0x00000000u, 0x00030047u, 0x000007bfu, 0x00000000u, 0x00030047u,
    0x000007c0u, 0x00000000u, 0x00030047u, 0x000007c4u, 0x00000000u, 0x00030047u, 0x000007c6u, 0x00000000u,
    0x00030047u, 0x000007c9u, 0x00000000u, 0x00030047u, 0x000007cbu, 0x00000000u, 0x00030047u, 0x000007ceu,
    0x00000000u, 0x00030047u, 0x000007cfu, 0x00000000u, 0x00030047u, 0x000007d1u, 0x00000000u, 0x00030047u,
    0x000007d3u, 0x00000000u, 0x00030047u, 0x000007d4u, 0x00000000u, 0x00030047u, 0x000007d7u, 0x00000000u,
    0x00030047u, 0x000007d8u, 0x00000000u, 0x00030047u, 0x000007dbu, 0x00000000u, 0x00030047u, 0x000007deu,
    0x00000000u, 0x00030047u, 0x000007e0u, 0x00000000u, 0x00030047u, 0x000007e1u, 0x00000000u, 0x00030047u,
    0x000007e4u, 0x00000000u, 0x00030047u, 0x000007e7u, 0x00000000u, 0x00030047u, 0x000007e9u, 0x00000000u,
    0x00030047u, 0x000007ecu, 0x00000000u, 0x00030047u, 0x000007f4u, 0x00000000u, 0x00030047u, 0x000007f7u,
    0x00000000u, 0x00030047u, 0x000007f9u, 0x00000000u, 0x00030047u, 0x000007fcu, 0x00000000u, 0x00030047u,
    0x000007fdu, 0x00000000u, 0x00030047u, 0x00000804u, 0x00000000u, 0x00030047u, 0x00000809u, 0x00000000u,
    0x00030047u, 0x0000080au, 0x00000000u, 0x00030047u, 0x0000080eu, 0x00000000u, 0x00030047u, 0x00000810u,
    0x00000000u, 0x00030047u, 0x00000813u, 0x00000000u, 0x00030047u, 0x00000815u, 0x00000000u, 0x00030047u,
    0x00000818u, 0x00000000u, 0x00030047u, 0x00000819u, 0x00000000u, 0x00030047u, 0x0000081bu, 0x00000000u,
    0x00030047u, 0x0000081du, 0x00000000u, 0x00030047u, 0x0000081eu, 0x00000000u, 0x00030047u, 0x00000821u,
    0x00000000u, 0x00030047u, 0x00000822u, 0x00000000u, 0x00030047u, 0x00000825u, 0x00000000u, 0x00030047u,
    0x00000828u, 0x00000000u, 0x00030047u, 0x0000082au, 0x00000000u, 0x00030047u, 0x0000082bu, 0x00000000u,
    0x00030047u, 0x0000082eu, 0x00000000u, 0x00030047u, 0x00000831u, 0x00000000u, 0x00030047u, 0x00000833u,
    0x00000000u, 0x00030047u, 0x00000836u, 0x00000000u, 0x00030047u, 0x0000083eu, 0x00000000u, 0x00030047u,
    0x00000841u, 0x00000000u, 0x00030047u, 0x00000843u, 0x00000000u, 0x00030047u, 0x00000846u, 0x00000000u,
    0x00030047u, 0x00000847u, 0x00000000u, 0x00030047u, 0x0000084eu, 0x00000000u, 0x00030047u, 0x00000853u,
    0x00000000u, 0x00030047u, 0x00000854u, 0x00000000u, 0x00030047u, 0x00000858u, 0x00000000u, 0x00030047u,
    0x0000085au, 0x00000000u, 0x00030047u, 0x0000085du, 0x00000000u, 0x00030047u, 0x0000085fu, 0x00000000u,
    0x00030047u, 0x00000862u, 0x00000000u, 0x00030047u, 0x00000863u, 0x00000000u, 0x00030047u, 0x00000865u,
    0x00000000u, 0x00030047u, 0x00000867u, 0x00000000u, 0x00030047u, 0x00000868u, 0x00000000u, 0x00030047u,
    0x0000086bu, 0x00000000u, 0x00030047u, 0x0000086cu, 0x00000000u, 0x00030047u, 0x0000086fu, 0x00000000u,
    0x00030047u, 0x00000872u, 0x00000000u, 0x00030047u, 0x00000874u, 0x00000000u, 0x00030047u, 0x00000875u,
    0x00000000u, 0x00030047u, 0x00000878u, 0x00000000u, 0x00030047u, 0x0000087bu, 0x00000000u, 0x00030047u,
    0x0000087du, 0x00000000u, 0x00030047u, 0x00000880u, 0x00000000u, 0x00030047u, 0x00000888u, 0x00000000u,
    0x00030047u, 0x0000088bu, 0x00000000u, 0x00030047u, 0x0000088du, 0x00000000u, 0x00030047u, 0x00000890u,
    0x00000000u, 0x00030047u, 0x00000891u, 0x00000000u, 0x00030047u, 0x00000898u, 0x00000000u, 0x00030047u,
    0x0000089du, 0x00000000u, 0x00030047u, 0x0000089eu, 0x00000000u, 0x00030047u, 0x000008a2u, 0x00000000u,
    0x00030047u, 0x000008a4u, 0x00000000u, 0x00030047u, 0x000008a7u, 0x00000000u, 0x00030047u, 0x000008a9u,
    0x00000000u, 0x00030047u, 0x000008acu, 0x00000000u, 0x00030047u, 0x000008adu, 0x00000000u, 0x00030047u,
    0x000008afu, 0x00000000u, 0x00030047u, 0x000008b1u, 0x00000000u, 0x00030047u, 0x000008b2u, 0x00000000u,
    0x00030047u, 0x000008b5u, 0x00000000u, 0x00030047u, 0x000008b6u, 0x00000000u, 0x00030047u, 0x000008b9u,
    0x00000000u, 0x00030047u, 0x000008bcu, 0x00000000u, 0x00030047u, 0x000008beu, 0x00000000u, 0x00030047u,
    0x000008bfu, 0x00000000u, 0x00030047u, 0x000008c2u, 0x00000000u, 0x00030047u, 0x000008c5u, 0x00000000u,
    0x00030047u, 0x000008c7u, 0x00000000u, 0x00030047u, 0x000008cau, 0x00000000u, 0x00030047u, 0x000008d2u,
    0x00000000u, 0x00030047u, 0x000008d5u, 0x00000000u, 0x00030047u, 0x000008d7u, 0x00000000u, 0x00030047u,
    0x000008dau, 0x00000000u, 0x00030047u, 0x000008dbu, 0x00000000u, 0x00030047u, 0x000008e2u, 0x00000000u,
    0x00030047u, 0x000008e7u, 0x00000000u, 0x00030047u, 0x000008e8u, 0x00000000u, 0x00030047u, 0x000008ecu,
    0x00000000u, 0x00030047u, 0x000008eeu, 0x00000000u, 0x00030047u, 0x000008f1u, 0x00000000u, 0x00030047u,
    0x000008f3u, 0x00000000u, 0x00030047u, 0x000008f6u, 0x00000000u, 0x00030047u, 0x000008f7u, 0x00000000u,
    0x00030047u, 0x000008f9u, 0x00000000u, 0x00030047u, 0x000008fbu, 0x00000000u, 0x00030047u, 0x000008fcu,
    0x00000000u, 0x00030047u, 0x000008ffu, 0x00000000u, 0x00030047u, 0x00000900u, 0x00000000u, 0x00030047u,
    0x00000903u, 0x00000000u, 0x00030047u, 0x00000906u, 0x00000000u, 0x00030047u, 0x00000908u, 0x00000000u,
    0x00030047u, 0x00000909u, 0x00000000u, 0x00030047u, 0x0000090cu, 0x00000000u, 0x00030047u, 0x0000090fu,
    0x00000000u, 0x00030047u, 0x00000911u, 0x00000000u, 0x00030047u, 0x00000914u, 0x00000000u, 0x00030047u,
    0x0000091cu, 0x00000000u, 0x00030047u, 0x0000091fu, 0x00000000u, 0x00030047u, 0x00000921u, 0x00000000u,
    0x00030047u, 0x00000924u, 0x00000000u, 0x00030047u, 0x00000925u, 0x00000000u, 0x00030047u, 0x0000092cu,
    0x00000000u, 0x00030047u, 0x00000931u, 0x00000000u, 0x00030047u, 0x00000932u, 0x00000000u, 0x00030047u,
    0x00000936u, 0x00000000u, 0x00030047u, 0x00000938u, 0x00000000u, 0x00030047u, 0x0000093bu, 0x00000000u,
    0x00030047u, 0x0000093du, 0x00000000u, 0x00030047u, 0x00000940u, 0x00000000u, 0x00030047u, 0x00000941u,
    0x00000000u, 0x00030047u, 0x00000943u, 0x00000000u, 0x00030047u, 0x00000945u, 0x00000000u, 0x00030047u,
    0x00000946u, 0x00000000u, 0x00030047u, 0x00000949u, 0x00000000u, 0x00030047u, 0x0000094au, 0x00000000u,
    0x00030047u, 0x0000094du, 0x00000000u, 0x00030047u, 0x00000950u, 0x00000000u, 0x00030047u, 0x00000952u,
    0x00000000u, 0x00030047u, 0x00000953u, 0x00000000u, 0x00030047u, 0x00000956u, 0x00000000u, 0x00030047u,
    0x00000959u, 0x00000000u, 0x00030047u, 0x0000095bu, 0x00000000u, 0x00030047u, 0x0000095eu, 0x00000000u,
    0x00030047u, 0x00000a97u, 0x00000000u, 0x00030047u, 0x00000a6fu, 0x00000000u, 0x00030047u, 0x00000a7du,
    0x00000000u, 0x00030047u, 0x00000a7eu, 0x00000000u, 0x00030047u, 0x00000a7fu, 0x00000000u, 0x00030047u,
    0x00000a83u, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u,
    0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000003u, 0x00040017u, 0x0000000du,
    0x00000006u, 0x00000002u, 0x00040015u, 0x00000026u, 0x00000020u, 0x00000000u, 0x0004002bu, 0x00000026u,
    0x00000027u, 0x00000002u, 0x0004002bu, 0x00000006u, 0x0000002au, 0x3f000000u, 0x0004002bu, 0x00000026u,
    0x0000002cu, 0x00000000u, 0x0004002bu, 0x00000026u, 0x00000030u, 0x00000001u, 0x0004002bu, 0x00000006u,
    0x00000053u, 0x38d1b717u, 0x0004002bu, 0x00000006u, 0x00000056u, 0x00000000u, 0x0004002bu, 0x00000006u,
    0x00000057u, 0x3f800000u, 0x0004002bu, 0x00000006u, 0x000000b4u, 0x3ecccccdu, 0x0004002bu, 0x00000006u,
    0x000000c3u, 0x3fc80000u, 0x0004002bu, 0x00000006u, 0x000000c6u, 0x3f100000u, 0x00040015u, 0x000000d4u,
    0x00000020u, 0x00000001u, 0x00040017u, 0x000000d5u, 0x000000d4u, 0x00000002u, 0x00040017u, 0x000000d8u,
    0x00000006u, 0x00000004u, 0x00040020u, 0x000000d9u, 0x00000001u, 0x000000d8u, 0x0004003bu, 0x000000d9u,
    0x000000dau, 0x00000001u, 0x00040017u, 0x000000dfu, 0x000000d4u, 0x00000004u, 0x0005001eu, 0x000000e0u,
    0x000000dfu, 0x000000dfu, 0x000000d8u, 0x00040020u, 0x000000e1u, 0x00000009u, 0x000000e0u, 0x0004003bu,
    0x000000e1u, 0x000000e2u, 0x00000009u, 0x0004002bu, 0x000000d4u, 0x000000e3u, 0x00000000u, 0x00040020u,
    0x000000e4u, 0x00000009u, 0x000000d4u, 0x0004002bu, 0x000000d4u, 0x000000f4u, 0x00000001u, 0x0004002bu,
    0x00000026u, 0x00000105u, 0x00000003u, 0x0004002bu, 0x000000d4u, 0x00000112u, 0x00000002u, 0x00040020u,
    0x00000113u, 0x00000009u, 0x000000d8u, 0x00090019u, 0x00000126u, 0x00000006u, 0x00000001u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00040020u, 0x00000127u, 0x00000000u, 0x00000126u,
    0x0004003bu, 0x00000127u, 0x00000128u, 0x00000000u, 0x0004002bu, 0x000000d4u, 0x0000012bu, 0xffffffffu,
    0x0005002cu, 0x000000d5u, 0x0000012cu, 0x000000e3u, 0x0000012bu, 0x0005002cu, 0x000000d5u, 0x0000012eu,
    0x000000e3u, 0x000000e3u, 0x0005002cu, 0x000000d5u, 0x00000135u, 0x000000f4u, 0x0000012bu, 0x0005002cu,
    0x000000d5u, 0x0000013du, 0x0000012bu, 0x000000e3u, 0x0005002cu, 0x000000d5u, 0x0000014cu, 0x000000f4u,
    0x000000e3u, 0x0005002cu, 0x000000d5u, 0x00000154u, 0x00000112u, 0x000000e3u, 0x0005002cu, 0x000000d5u,
    0x0000015cu, 0x0000012bu, 0x000000f4u, 0x0005002cu, 0x000000d5u, 0x00000164u, 0x000000e3u, 0x000000f4u,
    0x0005002cu, 0x000000d5u, 0x0000016cu, 0x000000f4u, 0x000000f4u, 0x0005002cu, 0x000000d5u, 0x00000174u,
    0x00000112u, 0x000000f4u, 0x0005002cu, 0x000000d5u, 0x0000017cu, 0x000000e3u, 0x00000112u, 0x0005002cu,
    0x000000d5u, 0x00000184u, 0x000000f4u, 0x00000112u, 0x0004002bu, 0x00000006u, 0x0000022du, 0x38800000u,
    0x00020014u, 0x0000022eu, 0x0005002cu, 0x0000000du, 0x00000232u, 0x00000057u, 0x00000056u, 0x0004002bu,
    0x00000006u, 0x00000251u, 0xbe947ae1u, 0x0006002cu, 0x00000007u, 0x00000271u, 0x00000056u, 0x00000056u,
    0x00000056u, 0x0004002bu, 0x00000006u, 0x00000273u, 0xbf800000u, 0x0005002cu, 0x0000000du, 0x00000274u,
    0x00000056u, 0x00000273u, 0x0005002cu, 0x0000000du, 0x0000028au, 0x00000057u, 0x00000273u, 0x0005002cu,
    0x0000000du, 0x000002a0u, 0x00000273u, 0x00000056u, 0x0004002bu, 0x00000006u, 0x000002e0u, 0x40000000u,
    0x0005002cu, 0x0000000du, 0x000002e1u, 0x000002e0u, 0x00000056u, 0x0005002cu, 0x0000000du, 0x000002f7u,
    0x00000273u, 0x00000057u, 0x0005002cu, 0x0000000du, 0x0000030du, 0x00000056u, 0x00000057u, 0x0005002cu,
    0x0000000du, 0x00000323u, 0x00000057u, 0x00000057u, 0x0005002cu, 0x0000000du, 0x00000339u, 0x000002e0u,
    0x00000057u, 0x0005002cu, 0x0000000du, 0x0000034fu, 0x00000056u, 0x000002e0u, 0x0005002cu, 0x0000000du,
    0x00000365u, 0x00000057u, 0x000002e0u, 0x00040020u, 0x00000385u, 0x00000009u, 0x00000006u, 0x0004002bu,
    0x00000006u, 0x0000038eu, 0x3fc00000u, 0x0004002bu, 0x00000006u, 0x00000393u, 0x3e0f5c29u, 0x0004002bu,
    0x00000006u, 0x00000396u, 0x40200000u, 0x0004002bu, 0x00000006u, 0x00000398u, 0x3e851eb8u, 0x0004002bu,
    0x00000006u, 0x00000399u, 0x3ea3d70au, 0x0004002bu, 0x00000006u, 0x000003a2u, 0x3f8ccccdu, 0x0004002bu,
    0x00000006u, 0x000003a6u, 0x3f947ae1u, 0x0004002bu, 0x00000006u, 0x000003a7u, 0x3fa3d70au, 0x0004002bu,
    0x00000006u, 0x000003b0u, 0x3ccccccdu, 0x0004002bu, 0x00000006u, 0x000003b4u, 0x3d6147aeu, 0x0004002bu,
    0x00000006u, 0x000003b5u, 0x3d3851ecu, 0x0004002bu, 0x00000006u, 0x000003bcu, 0x40400000u, 0x0004002bu,
    0x00000006u, 0x000003c9u, 0x3e59b3d0u, 0x0004002bu, 0x00000006u, 0x000003cau, 0x3f371759u, 0x0004002bu,
    0x00000006u, 0x000003cbu, 0x3d93dd98u, 0x0006002cu, 0x00000007u, 0x000003ccu, 0x000003c9u, 0x000003cau,
    0x000003cbu, 0x0004002bu, 0x00000006u, 0x000003cfu, 0x40800000u, 0x0004002bu, 0x00000006u, 0x000003e6u,
    0x3eb33333u, 0x0004002bu, 0x00000006u, 0x000003e7u, 0xbf59999au, 0x0006002cu, 0x00000007u, 0x000003e8u,
    0x00000057u, 0x000003e6u, 0x000003e7u, 0x0004002bu, 0x00000006u, 0x000003edu, 0xbf400000u, 0x0004002bu,
    0x00000006u, 0x000003eeu, 0x3e19999au, 0x0004002bu, 0x00000006u, 0x000003efu, 0x3f733333u, 0x0006002cu,
    0x00000007u, 0x000003f0u, 0x000003edu, 0x000003eeu, 0x000003efu, 0x00040020u, 0x00000413u, 0x00000003u,
    0x000000d8u, 0x0004003bu, 0x00000413u, 0x00000414u, 0x00000003u, 0x0005002cu, 0x0000000du, 0x00000a84u,
    0x0000002au, 0x0000002au, 0x0006002cu, 0x00000007u, 0x00000a85u, 0x000003bcu, 0x000003bcu, 0x000003bcu,
    0x0006002cu, 0x00000007u, 0x00000a86u, 0x00000057u, 0x00000057u, 0x00000057u, 0x00050036u, 0x00000002u,
    0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003du, 0x000000d8u, 0x000000dbu,
    0x000000dau, 0x0007004fu, 0x0000000du, 0x000000dcu, 0x000000dbu, 0x000000dbu, 0x00000000u, 0x00000001u,
    0x0004006eu, 0x000000d5u, 0x000000ddu, 0x000000dcu, 0x00060041u, 0x000000e4u, 0x000000e5u, 0x000000e2u,
    0x000000e3u, 0x0000002cu, 0x0004003du, 0x000000d4u, 0x000000e6u, 0x000000e5u, 0x00050051u, 0x000000d4u,
    0x000000e9u, 0x000000ddu, 0x00000000u, 0x00050084u, 0x000000d4u, 0x000000eau, 0x000000e6u, 0x000000e9u,
    0x00060041u, 0x000000e4u, 0x000000ebu, 0x000000e2u, 0x000000e3u, 0x00000030u, 0x0004003du, 0x000000d4u,
    0x000000ecu, 0x000000ebu, 0x00050051u, 0x000000d4u, 0x000000eeu, 0x000000ddu, 0x00000001u, 0x00050084u,
    0x000000d4u, 0x000000efu, 0x000000ecu, 0x000000eeu, 0x00050080u, 0x000000d4u, 0x000000f0u, 0x000000eau,
    0x000000efu, 0x00060041u, 0x000000e4u, 0x000000f1u, 0x000000e2u, 0x000000e3u, 0x00000027u, 0x0004003du,
    0x000000d4u, 0x000000f2u, 0x000000f1u, 0x00050080u, 0x000000d4u, 0x000000f3u, 0x000000f0u, 0x000000f2u,
    0x00060041u, 0x000000e4u, 0x000000f5u, 0x000000e2u, 0x000000f4u, 0x0000002cu, 0x0004003du, 0x000000d4u,
    0x000000f6u, 0x000000f5u, 0x00050084u, 0x000000d4u, 0x000000f9u, 0x000000f6u, 0x000000e9u, 0x00060041u,
    0x000000e4u, 0x000000fau, 0x000000e2u, 0x000000f4u, 0x00000030u, 0x0004003du, 0x000000d4u, 0x000000fbu,
    0x000000fau, 0x00050084u, 0x000000d4u, 0x000000feu, 0x000000fbu, 0x000000eeu, 0x00050080u, 0x000000d4u,
    0x000000ffu, 0x000000f9u, 0x000000feu, 0x00060041u, 0x000000e4u, 0x00000100u, 0x000000e2u, 0x000000f4u,
    0x00000027u, 0x0004003du, 0x000000d4u, 0x00000101u, 0x00000100u, 0x00050080u, 0x000000d4u, 0x00000102u,
    0x000000ffu, 0x00000101u, 0x00050050u, 0x000000d5u, 0x00000103u, 0x000000f3u, 0x00000102u, 0x00060041u,
    0x000000e4u, 0x00000106u, 0x000000e2u, 0x000000e3u, 0x00000105u, 0x0004003du, 0x000000d4u, 0x00000107u,
    0x00000106u, 0x00060041u, 0x000000e4u, 0x00000108u, 0x000000e2u, 0x000000f4u, 0x00000105u, 0x0004003du,
    0x000000d4u, 0x00000109u, 0x00000108u, 0x00050050u, 0x000000d5u, 0x0000010au, 0x00000107u, 0x00000109u,
    0x0004006fu, 0x0000000du, 0x0000010du, 0x00000103u, 0x00050081u, 0x0000000du, 0x00000111u, 0x0000010du,
    0x00000a84u, 0x00050041u, 0x00000113u, 0x00000114u, 0x000000e2u, 0x00000112u, 0x0004003du, 0x000000d8u,
    0x00000115u, 0x00000114u, 0x0007004fu, 0x0000000du, 0x00000116u, 0x00000115u, 0x00000115u, 0x00000000u,
    0x00000001u, 0x00050085u, 0x0000000du, 0x00000117u, 0x00000111u, 0x00000116u, 0x00050083u, 0x0000000du,
    0x00000119u, 0x00000117u, 0x00000a84u, 0x0006000cu, 0x0000000du, 0x0000011cu, 0x00000001u, 0x00000008u,
    0x00000119u, 0x0004006eu, 0x000000d5u, 0x0000011fu, 0x0000011cu, 0x00050083u, 0x0000000du, 0x00000123u,
    0x00000119u, 0x0000011cu, 0x0004003du, 0x00000126u, 0x00000129u, 0x00000128u, 0x00050080u, 0x000000d5u,
    0x0000012du, 0x0000011fu, 0x0000012cu, 0x0008000cu, 0x000000d5u, 0x00000130u, 0x00000001u, 0x0000002du,
    0x0000012du, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u, 0x00000131u, 0x00000129u, 0x00000130u,
    0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x00000133u, 0x00000128u, 0x00050080u, 0x000000d5u,
    0x00000136u, 0x0000011fu, 0x00000135u, 0x0008000cu, 0x000000d5u, 0x00000138u, 0x00000001u, 0x0000002du,
    0x00000136u, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u, 0x00000139u, 0x00000133u, 0x00000138u,
    0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x0000013bu, 0x00000128u, 0x00050080u, 0x000000d5u,
    0x0000013eu, 0x0000011fu, 0x0000013du, 0x0008000cu, 0x000000d5u, 0x00000140u, 0x00000001u, 0x0000002du,
    0x0000013eu, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u, 0x00000141u, 0x0000013bu, 0x00000140u,
    0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x00000143u, 0x00000128u, 0x0008000cu, 0x000000d5u,
    0x00000147u, 0x00000001u, 0x0000002du, 0x0000011fu, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u,
    0x00000148u, 0x00000143u, 0x00000147u, 0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x0000014au,
    0x00000128u, 0x00050080u, 0x000000d5u, 0x0000014du, 0x0000011fu, 0x0000014cu, 0x0008000cu, 0x000000d5u,
    0x0000014fu, 0x00000001u, 0x0000002du, 0x0000014du, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u,
    0x00000150u, 0x0000014au, 0x0000014fu, 0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x00000152u,
    0x00000128u, 0x00050080u, 0x000000d5u, 0x00000155u, 0x0000011fu, 0x00000154u, 0x0008000cu, 0x000000d5u,
    0x00000157u, 0x00000001u, 0x0000002du, 0x00000155u, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u,
    0x00000158u, 0x00000152u, 0x00000157u, 0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x0000015au,
    0x00000128u, 0x00050080u, 0x000000d5u, 0x0000015du, 0x0000011fu, 0x0000015cu, 0x0008000cu, 0x000000d5u,
    0x0000015fu, 0x00000001u, 0x0000002du, 0x0000015du, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u,
    0x00000160u, 0x0000015au, 0x0000015fu, 0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x00000162u,
    0x00000128u, 0x00050080u, 0x000000d5u, 0x00000165u, 0x0000011fu, 0x00000164u, 0x0008000cu, 0x000000d5u,
    0x00000167u, 0x00000001u, 0x0000002du, 0x00000165u, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u,
    0x00000168u, 0x00000162u, 0x00000167u, 0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x0000016au,
    0x00000128u, 0x00050080u, 0x000000d5u, 0x0000016du, 0x0000011fu, 0x0000016cu, 0x0008000cu, 0x000000d5u,
    0x0000016fu, 0x00000001u, 0x0000002du, 0x0000016du, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u,
    0x00000170u, 0x0000016au, 0x0000016fu, 0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x00000172u,
    0x00000128u, 0x00050080u, 0x000000d5u, 0x00000175u, 0x0000011fu, 0x00000174u, 0x0008000cu, 0x000000d5u,
    0x00000177u, 0x00000001u, 0x0000002du, 0x00000175u, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u,
    0x00000178u, 0x00000172u, 0x00000177u, 0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x0000017au,
    0x00000128u, 0x00050080u, 0x000000d5u, 0x0000017du, 0x0000011fu, 0x0000017cu, 0x0008000cu, 0x000000d5u,
    0x0000017fu, 0x00000001u, 0x0000002du, 0x0000017du, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u,
    0x00000180u, 0x0000017au, 0x0000017fu, 0x00000002u, 0x000000e3u, 0x0004003du, 0x00000126u, 0x00000182u,
    0x00000128u, 0x00050080u, 0x000000d5u, 0x00000185u, 0x0000011fu, 0x00000184u, 0x0008000cu, 0x000000d5u,
    0x00000187u, 0x00000001u, 0x0000002du, 0x00000185u, 0x0000012eu, 0x0000010au, 0x0007005fu, 0x000000d8u,
    0x00000188u, 0x00000182u, 0x00000187u, 0x00000002u, 0x000000e3u, 0x0008004fu, 0x00000007u, 0x0000018cu,
    0x00000131u, 0x00000131u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u, 0x00000006u, 0x0000041eu,
    0x00000131u, 0x00000002u, 0x00050085u, 0x00000006u, 0x0000041fu, 0x0000041eu, 0x0000002au, 0x00050051u,
    0x00000006u, 0x00000421u, 0x00000131u, 0x00000000u, 0x00050085u, 0x00000006u, 0x00000422u, 0x00000421u,
    0x0000002au, 0x00050051u, 0x00000006u, 0x00000424u, 0x00000131u, 0x00000001u, 0x00050081u, 0x00000006u,
    0x00000425u, 0x00000422u, 0x00000424u, 0x00050081u, 0x00000006u, 0x00000426u, 0x0000041fu, 0x00000425u,
    0x0008004fu, 0x00000007u, 0x00000191u, 0x00000139u, 0x00000139u, 0x00000000u, 0x00000001u, 0x00000002u,
    0x00050051u, 0x00000006u, 0x0000042au, 0x00000139u, 0x00000002u, 0x00050085u, 0x00000006u, 0x0000042bu,
    0x0000042au, 0x0000002au, 0x00050051u, 0x00000006u, 0x0000042du, 0x00000139u, 0x00000000u, 0x00050085u,
    0x00000006u, 0x0000042eu, 0x0000042du, 0x0000002au, 0x00050051u, 0x00000006u, 0x00000430u, 0x00000139u,
    0x00000001u, 0x00050081u, 0x00000006u, 0x00000431u, 0x0000042eu, 0x00000430u, 0x00050081u, 0x00000006u,
    0x00000432u, 0x0000042bu, 0x00000431u, 0x0008004fu, 0x00000007u, 0x00000196u, 0x00000141u, 0x00000141u,
    0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u, 0x00000006u, 0x00000436u, 0x00000141u, 0x00000002u,
    0x00050085u, 0x00000006u, 0x00000437u, 0x00000436u, 0x0000002au, 0x00050051u, 0x00000006u, 0x00000439u,
    0x00000141u, 0x00000000u, 0x00050085u, 0x00000006u, 0x0000043au, 0x00000439u, 0x0000002au, 0x00050051u,
    0x00000006u, 0x0000043cu, 0x00000141u, 0x00000001u, 0x00050081u, 0x00000006u, 0x0000043du, 0x0000043au,
    0x0000043cu, 0x00050081u, 0x00000006u, 0x0000043eu, 0x00000437u, 0x0000043du, 0x0008004fu, 0x00000007u,
    0x0000019bu, 0x00000148u, 0x00000148u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u, 0x00000006u,
    0x00000442u, 0x00000148u, 0x00000002u, 0x00050085u, 0x00000006u, 0x00000443u, 0x00000442u, 0x0000002au,
    0x00050051u, 0x00000006u, 0x00000445u, 0x00000148u, 0x00000000u, 0x00050085u, 0x00000006u, 0x00000446u,
    0x00000445u, 0x0000002au, 0x00050051u, 0x00000006u, 0x00000448u, 0x00000148u, 0x00000001u, 0x00050081u,
    0x00000006u, 0x00000449u, 0x00000446u, 0x00000448u, 0x00050081u, 0x00000006u, 0x0000044au, 0x00000443u,
    0x00000449u, 0x0008004fu, 0x00000007u, 0x000001a0u, 0x00000150u, 0x00000150u, 0x00000000u, 0x00000001u,
    0x00000002u, 0x00050051u, 0x00000006u, 0x0000044eu, 0x00000150u, 0x00000002u, 0x00050085u, 0x00000006u,
    0x0000044fu, 0x0000044eu, 0x0000002au, 0x00050051u, 0x00000006u, 0x00000451u, 0x00000150u, 0x00000000u,
    0x00050085u, 0x00000006u, 0x00000452u, 0x00000451u, 0x0000002au, 0x00050051u, 0x00000006u, 0x00000454u,
    0x00000150u, 0x00000001u, 0x00050081u, 0x00000006u, 0x00000455u, 0x00000452u, 0x00000454u, 0x00050081u,
    0x00000006u, 0x00000456u, 0x0000044fu, 0x00000455u, 0x0008004fu, 0x00000007u, 0x000001a5u, 0x00000158u,
    0x00000158u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u, 0x00000006u, 0x0000045au, 0x00000158u,
    0x00000002u, 0x00050085u, 0x00000006u, 0x0000045bu, 0x0000045au, 0x0000002au, 0x00050051u, 0x00000006u,
    0x0000045du, 0x00000158u, 0x00000000u, 0x00050085u, 0x00000006u, 0x0000045eu, 0x0000045du, 0x0000002au,
    0x00050051u, 0x00000006u, 0x00000460u, 0x00000158u, 0x00000001u, 0x00050081u, 0x00000006u, 0x00000461u,
    0x0000045eu, 0x00000460u, 0x00050081u, 0x00000006u, 0x00000462u, 0x0000045bu, 0x00000461u, 0x0008004fu,
    0x00000007u, 0x000001aau, 0x00000160u, 0x00000160u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u,
    0x00000006u, 0x00000466u, 0x00000160u, 0x00000002u, 0x00050085u, 0x00000006u, 0x00000467u, 0x00000466u,
    0x0000002au, 0x00050051u, 0x00000006u, 0x00000469u, 0x00000160u, 0x00000000u, 0x00050085u, 0x00000006u,
    0x0000046au, 0x00000469u, 0x0000002au, 0x00050051u, 0x00000006u, 0x0000046cu, 0x00000160u, 0x00000001u,
    0x00050081u, 0x00000006u, 0x0000046du, 0x0000046au, 0x0000046cu, 0x00050081u, 0x00000006u, 0x0000046eu,
    0x00000467u, 0x0000046du, 0x0008004fu, 0x00000007u, 0x000001afu, 0x00000168u, 0x00000168u, 0x00000000u,
    0x00000001u, 0x00000002u, 0x00050051u, 0x00000006u, 0x00000472u, 0x00000168u, 0x00000002u, 0x00050085u,
    0x00000006u, 0x00000473u, 0x00000472u, 0x0000002au, 0x00050051u, 0x00000006u, 0x00000475u, 0x00000168u,
    0x00000000u, 0x00050085u, 0x00000006u, 0x00000476u, 0x00000475u, 0x0000002au, 0x00050051u, 0x00000006u,
    0x00000478u, 0x00000168u, 0x00000001u, 0x00050081u, 0x00000006u, 0x00000479u, 0x00000476u, 0x00000478u,
    0x00050081u, 0x00000006u, 0x0000047au, 0x00000473u, 0x00000479u, 0x0008004fu, 0x00000007u, 0x000001b4u,
    0x00000170u, 0x00000170u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u, 0x00000006u, 0x0000047eu,
    0x00000170u, 0x00000002u, 0x00050085u, 0x00000006u, 0x0000047fu, 0x0000047eu, 0x0000002au, 0x00050051u,
    0x00000006u, 0x00000481u, 0x00000170u, 0x00000000u, 0x00050085u, 0x00000006u, 0x00000482u, 0x00000481u,
    0x0000002au, 0x00050051u, 0x00000006u, 0x00000484u, 0x00000170u, 0x00000001u, 0x00050081u, 0x00000006u,
    0x00000485u, 0x00000482u, 0x00000484u, 0x00050081u, 0x00000006u, 0x00000486u, 0x0000047fu, 0x00000485u,
    0x0008004fu, 0x00000007u, 0x000001b9u, 0x00000178u, 0x00000178u, 0x00000000u, 0x00000001u, 0x00000002u,
    0x00050051u, 0x00000006u, 0x0000048au, 0x00000178u, 0x00000002u, 0x00050085u, 0x00000006u, 0x0000048bu,
    0x0000048au, 0x0000002au, 0x00050051u, 0x00000006u, 0x0000048du, 0x00000178u, 0x00000000u, 0x00050085u,
    0x00000006u, 0x0000048eu, 0x0000048du, 0x0000002au, 0x00050051u, 0x00000006u, 0x00000490u, 0x00000178u,
    0x00000001u, 0x00050081u, 0x00000006u, 0x00000491u, 0x0000048eu, 0x00000490u, 0x00050081u, 0x00000006u,
    0x00000492u, 0x0000048bu, 0x00000491u, 0x0008004fu, 0x00000007u, 0x000001beu, 0x00000180u, 0x00000180u,
    0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u, 0x00000006u, 0x00000496u, 0x00000180u, 0x00000002u,
    0x00050085u, 0x00000006u, 0x00000497u, 0x00000496u, 0x0000002au, 0x00050051u, 0x00000006u, 0x00000499u,
    0x00000180u, 0x00000000u, 0x00050085u, 0x00000006u, 0x0000049au, 0x00000499u, 0x0000002au, 0x00050051u,
    0x00000006u, 0x0000049cu, 0x00000180u, 0x00000001u, 0x00050081u, 0x00000006u, 0x0000049du, 0x0000049au,
    0x0000049cu, 0x00050081u, 0x00000006u, 0x0000049eu, 0x00000497u, 0x0000049du, 0x0008004fu, 0x00000007u,
    0x000001c3u, 0x00000188u, 0x00000188u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u, 0x00000006u,
    0x000004a2u, 0x00000188u, 0x00000002u, 0x00050085u, 0x00000006u, 0x000004a3u, 0x000004a2u, 0x0000002au,
    0x00050051u, 0x00000006u, 0x000004a5u, 0x00000188u, 0x00000000u, 0x00050085u, 0x00000006u, 0x000004a6u,
    0x000004a5u, 0x0000002au, 0x00050051u, 0x00000006u, 0x000004a8u, 0x00000188u, 0x00000001u, 0x00050081u,
    0x00000006u, 0x000004a9u, 0x000004a6u, 0x000004a8u, 0x00050081u, 0x00000006u, 0x000004aau, 0x000004a3u,
    0x000004a9u, 0x00050051u, 0x00000006u, 0x000001c7u, 0x00000123u, 0x00000000u, 0x00050083u, 0x00000006u,
    0x000001c8u, 0x00000057u, 0x000001c7u, 0x00050051u, 0x00000006u, 0x000001cbu, 0x00000123u, 0x00000001u,
    0x00050083u, 0x00000006u, 0x000001ccu, 0x00000057u, 0x000001cbu, 0x00050085u, 0x00000006u, 0x000001d2u,
    0x000001c8u, 0x000001ccu, 0x00050083u, 0x00000006u, 0x000004b6u, 0x00000456u, 0x0000044au, 0x00050083u,
    0x00000006u, 0x000004b9u, 0x0000044au, 0x0000043eu, 0x0006000cu, 0x00000006u, 0x000004bbu, 0x00000001u,
    0x00000004u, 0x000004b6u, 0x0006000cu, 0x00000006u, 0x000004bdu, 0x00000001u, 0x00000004u, 0x000004b9u,
    0x0007000cu, 0x00000006u, 0x000004beu, 0x00000001u, 0x00000028u, 0x000004bbu, 0x000004bdu, 0x00050083u,
    0x00000006u, 0x000004c1u, 0x00000456u, 0x0000043eu, 0x00050085u, 0x00000006u, 0x000004c4u, 0x000004c1u,
    0x000001d2u, 0x0006000cu, 0x00000006u, 0x000004cau, 0x00000001u, 0x00000004u, 0x000004c1u, 0x0007000cu,
    0x00000006u, 0x000004ccu, 0x00000001u, 0x00000028u, 0x000004beu, 0x00000053u, 0x00050088u, 0x00000006u,
    0x000004cdu, 0x000004cau, 0x000004ccu, 0x0008000cu, 0x00000006u, 0x000004ceu, 0x00000001u, 0x0000002bu,
    0x000004cdu, 0x00000056u, 0x00000057u, 0x00050085u, 0x00000006u, 0x000004d1u, 0x000004ceu, 0x000004ceu,
    0x00050085u, 0x00000006u, 0x000004d4u, 0x000004d1u, 0x000001d2u, 0x00050083u, 0x00000006u, 0x000004d9u,
    0x0000047au, 0x0000044au, 0x00050083u, 0x00000006u, 0x000004dcu, 0x0000044au, 0x00000426u, 0x0006000cu,
    0x00000006u, 0x000004deu, 0x00000001u, 0x00000004u, 0x000004d9u, 0x0006000cu, 0x00000006u, 0x000004e0u,
    0x00000001u, 0x00000004u, 0x000004dcu, 0x0007000cu, 0x00000006u, 0x000004e1u, 0x00000001u, 0x00000028u,
    0x000004deu, 0x000004e0u, 0x00050083u, 0x00000006u, 0x000004e4u, 0x0000047au, 0x00000426u, 0x00050085u,
    0x00000006u, 0x000004e7u, 0x000004e4u, 0x000001d2u, 0x0006000cu, 0x00000006u, 0x000004edu, 0x00000001u,
    0x00000004u, 0x000004e4u, 0x0007000cu, 0x00000006u, 0x000004efu, 0x00000001u, 0x00000028u, 0x000004e1u,
    0x00000053u, 0x00050088u, 0x00000006u, 0x000004f0u, 0x000004edu, 0x000004efu, 0x0008000cu, 0x00000006u,
    0x000004f1u, 0x00000001u, 0x0000002bu, 0x000004f0u, 0x00000056u, 0x00000057u, 0x00050085u, 0x00000006u,
    0x000004f4u, 0x000004f1u, 0x000004f1u, 0x00050085u, 0x00000006u, 0x000004f7u, 0x000004f4u, 0x000001d2u,
    0x00050081u, 0x00000006u, 0x000004f9u, 0x000004d4u, 0x000004f7u, 0x00050085u, 0x00000006u, 0x000001e8u,
    0x000001c7u, 0x000001ccu, 0x00050083u, 0x00000006u, 0x00000505u, 0x00000462u, 0x00000456u, 0x0006000cu,
    0x00000006u, 0x0000050au, 0x00000001u, 0x00000004u, 0x00000505u, 0x0007000cu, 0x00000006u, 0x0000050du,
    0x00000001u, 0x00000028u, 0x0000050au, 0x000004bbu, 0x00050083u, 0x00000006u, 0x00000510u, 0x00000462u,
    0x0000044au, 0x00050085u, 0x00000006u, 0x00000513u, 0x00000510u, 0x000001e8u, 0x00050081u, 0x00000006u,
    0x00000516u, 0x000004c4u, 0x00000513u, 0x0006000cu, 0x00000006u, 0x00000519u, 0x00000001u, 0x00000004u,
    0x00000510u, 0x0007000cu, 0x00000006u, 0x0000051bu, 0x00000001u, 0x00000028u, 0x0000050du, 0x00000053u,
    0x00050088u, 0x00000006u, 0x0000051cu, 0x00000519u, 0x0000051bu, 0x0008000cu, 0x00000006u, 0x0000051du,
    0x00000001u, 0x0000002bu, 0x0000051cu, 0x00000056u, 0x00000057u, 0x00050085u, 0x00000006u, 0x00000520u,
    0x0000051du, 0x0000051du, 0x00050085u, 0x00000006u, 0x00000523u, 0x00000520u, 0x000001e8u, 0x00050081u,
    0x00000006u, 0x00000525u, 0x000004f9u, 0x00000523u, 0x00050083u, 0x00000006u, 0x00000528u, 0x00000486u,
    0x00000456u, 0x00050083u, 0x00000006u, 0x0000052bu, 0x00000456u, 0x00000432u, 0x0006000cu, 0x00000006u,
    0x0000052du, 0x00000001u, 0x00000004u, 0x00000528u, 0x0006000cu, 0x00000006u, 0x0000052fu, 0x00000001u,
    0x00000004u, 0x0000052bu, 0x0007000cu, 0x00000006u, 0x00000530u, 0x00000001u, 0x00000028u, 0x0000052du,
    0x0000052fu, 0x00050083u, 0x00000006u, 0x00000533u, 0x00000486u, 0x00000432u, 0x00050085u, 0x00000006u,
    0x00000536u, 0x00000533u, 0x000001e8u, 0x00050081u, 0x00000006u, 0x00000539u, 0x000004e7u, 0x00000536u,
    0x0006000cu, 0x00000006u, 0x0000053cu, 0x00000001u, 0x00000004u, 0x00000533u, 0x0007000cu, 0x00000006u,
    0x0000053eu, 0x00000001u, 0x00000028u, 0x00000530u, 0x00000053u, 0x00050088u, 0x00000006u, 0x0000053fu,
    0x0000053cu, 0x0000053eu, 0x0008000cu, 0x00000006u, 0x00000540u, 0x00000001u, 0x0000002bu, 0x0000053fu,
    0x00000056u, 0x00000057u, 0x00050085u, 0x00000006u, 0x00000543u, 0x00000540u, 0x00000540u, 0x00050085u,
    0x00000006u, 0x00000546u, 0x00000543u, 0x000001e8u, 0x00050081u, 0x00000006u, 0x00000548u, 0x00000525u,
    0x00000546u, 0x00050085u, 0x00000006u, 0x000001feu, 0x000001c8u, 0x000001cbu, 0x00050083u, 0x00000006u,
    0x00000554u, 0x00000486u, 0x0000047au, 0x00050083u, 0x00000006u, 0x00000557u, 0x0000047au, 0x0000046eu,
    0x0006000cu, 0x00000006u, 0x00000559u, 0x00000001u, 0x00000004u, 0x00000554u, 0x0006000cu, 0x00000006u,
    0x0000055bu, 0x00000001u, 0x00000004u, 0x00000557u, 0x0007000cu, 0x00000006u, 0x0000055cu, 0x00000001u,
    0x00000028u, 0x00000559u, 0x0000055bu, 0x00050083u, 0x00000006u, 0x0000055fu, 0x00000486u, 0x0000046eu,
    0x00050085u, 0x00000006u, 0x00000562u, 0x0000055fu, 0x000001feu, 0x00050081u, 0x00000006u, 0x00000565u,
    0x00000516u, 0x00000562u, 0x0006000cu, 0x00000006u, 0x00000568u, 0x00000001u, 0x00000004u, 0x0000055fu,
    0x0007000cu, 0x00000006u, 0x0000056au, 0x00000001u, 0x00000028u, 0x0000055cu, 0x00000053u, 0x00050088u,
    0x00000006u, 0x0000056bu, 0x00000568u, 0x0000056au, 0x0008000cu, 0x00000006u, 0x0000056cu, 0x00000001u,
    0x0000002bu, 0x0000056bu, 0x00000056u, 0x00000057u, 0x00050085u, 0x00000006u, 0x0000056fu, 0x0000056cu,
    0x0000056cu, 0x00050085u, 0x00000006u, 0x00000572u, 0x0000056fu, 0x000001feu, 0x00050081u, 0x00000006u,
    0x00000574u, 0x00000548u, 0x00000572u, 0x00050083u, 0x00000006u, 0x00000577u, 0x0000049eu, 0x0000047au,
    0x0006000cu, 0x00000006u, 0x0000057cu, 0x00000001u, 0x00000004u, 0x00000577u, 0x0007000cu, 0x00000006u,
    0x0000057fu, 0x00000001u, 0x00000028u, 0x0000057cu, 0x000004deu, 0x00050083u, 0x00000006u, 0x00000582u,
    0x0000049eu, 0x0000044au, 0x00050085u, 0x00000006u, 0x00000585u, 0x00000582u, 0x000001feu, 0x00050081u,
    0x00000006u, 0x00000588u, 0x00000539u, 0x00000585u, 0x0006000cu, 0x00000006u, 0x0000058bu, 0x00000001u,
    0x00000004u, 0x00000582u, 0x0007000cu, 0x00000006u, 0x0000058du, 0x00000001u, 0x00000028u, 0x0000057fu,
    0x00000053u, 0x00050088u, 0x00000006u, 0x0000058eu, 0x0000058bu, 0x0000058du, 0x0008000cu, 0x00000006u,
    0x0000058fu, 0x00000001u, 0x0000002bu, 0x0000058eu, 0x00000056u, 0x00000057u, 0x00050085u, 0x00000006u,
    0x00000592u, 0x0000058fu, 0x0000058fu, 0x00050085u, 0x00000006u, 0x00000595u, 0x00000592u, 0x000001feu,
    0x00050081u, 0x00000006u, 0x00000597u, 0x00000574u, 0x00000595u, 0x00050085u, 0x00000006u, 0x00000215u,
    0x000001c7u, 0x000001cbu, 0x00050083u, 0x00000006u, 0x000005a3u, 0x00000492u, 0x00000486u, 0x0006000cu,
    0x00000006u, 0x000005a8u, 0x00000001u, 0x00000004u, 0x000005a3u, 0x0007000cu, 0x00000006u, 0x000005abu,
    0x00000001u, 0x00000028u, 0x000005a8u, 0x00000559u, 0x00050083u, 0x00000006u, 0x000005aeu, 0x00000492u,
    0x0000047au, 0x00050085u, 0x00000006u, 0x000005b1u, 0x000005aeu, 0x00000215u, 0x00050081u, 0x00000006u,
    0x000005b4u, 0x00000565u, 0x000005b1u, 0x0006000cu, 0x00000006u, 0x000005b7u, 0x00000001u, 0x00000004u,
    0x000005aeu, 0x0007000cu, 0x00000006u, 0x000005b9u, 0x00000001u, 0x00000028u, 0x000005abu, 0x00000053u,
    0x00050088u, 0x00000006u, 0x000005bau, 0x000005b7u, 0x000005b9u, 0x0008000cu, 0x00000006u, 0x000005bbu,
    0x00000001u, 0x0000002bu, 0x000005bau, 0x00000056u, 0x00000057u, 0x00050085u, 0x00000006u, 0x000005beu,
    0x000005bbu, 0x000005bbu, 0x00050085u, 0x00000006u, 0x000005c1u, 0x000005beu, 0x00000215u, 0x00050081u,
    0x00000006u, 0x000005c3u, 0x00000597u, 0x000005c1u, 0x00050083u, 0x00000006u, 0x000005c6u, 0x000004aau,
    0x00000486u, 0x0006000cu, 0x00000006u, 0x000005cbu, 0x00000001u, 0x00000004u, 0x000005c6u, 0x0007000cu,
    0x00000006u, 0x000005ceu, 0x00000001u, 0x00000028u, 0x000005cbu, 0x0000052du, 0x00050083u, 0x00000006u,
    0x000005d1u, 0x000004aau, 0x00000456u, 0x00050085u, 0x00000006u, 0x000005d4u, 0x000005d1u, 0x00000215u,
    0x00050081u, 0x00000006u, 0x000005d7u, 0x00000588u, 0x000005d4u, 0x00050050u, 0x0000000du, 0x00000a8au,
    0x000005b4u, 0x000005d7u, 0x0006000cu, 0x00000006u, 0x000005dau, 0x00000001u, 0x00000004u, 0x000005d1u,
    0x0007000cu, 0x00000006u, 0x000005dcu, 0x00000001u, 0x00000028u, 0x000005ceu, 0x00000053u, 0x00050088u,
    0x00000006u, 0x000005ddu, 0x000005dau, 0x000005dcu, 0x0008000cu, 0x00000006u, 0x000005deu, 0x00000001u,
    0x0000002bu, 0x000005ddu, 0x00000056u, 0x00000057u, 0x00050085u, 0x00000006u, 0x000005e1u, 0x000005deu,
    0x000005deu, 0x00050085u, 0x00000006u, 0x000005e4u, 0x000005e1u, 0x00000215u, 0x00050081u, 0x00000006u,
    0x000005e6u, 0x000005c3u, 0x000005e4u, 0x00050094u, 0x00000006u, 0x0000022bu, 0x00000a8au, 0x00000a8au,
    0x000500b8u, 0x0000022eu, 0x0000022fu, 0x0000022bu, 0x0000022du, 0x000300f7u, 0x00000231u, 0x00000000u,
    0x000400fau, 0x0000022fu, 0x00000230u, 0x00000233u, 0x000200f8u, 0x00000230u, 0x000200f9u, 0x00000231u,
    0x000200f8u, 0x00000233u, 0x0006000cu, 0x00000006u, 0x00000235u, 0x00000001u, 0x00000020u, 0x0000022bu,
    0x0005008eu, 0x0000000du, 0x00000237u, 0x00000a8au, 0x00000235u, 0x000200f9u, 0x00000231u, 0x000200f8u,
    0x00000231u, 0x000700f5u, 0x0000000du, 0x00000a6fu, 0x00000232u, 0x00000230u, 0x00000237u, 0x00000233u,
    0x000600a9u, 0x00000006u, 0x00000a97u, 0x0000022fu, 0x00000056u, 0x000005e6u, 0x00050085u, 0x00000006u,
    0x00000239u, 0x00000a97u, 0x0000002au, 0x00050085u, 0x00000006u, 0x0000023cu, 0x00000239u, 0x00000239u,
    0x00050051u, 0x00000006u, 0x0000023fu, 0x00000a6fu, 0x00000000u, 0x0006000cu, 0x00000006u, 0x00000240u,
    0x00000001u, 0x00000004u, 0x0000023fu, 0x00050051u, 0x00000006u, 0x00000242u, 0x00000a6fu, 0x00000001u,
    0x0006000cu, 0x00000006u, 0x00000243u, 0x00000001u, 0x00000004u, 0x00000242u, 0x0007000cu, 0x00000006u,
    0x00000244u, 0x00000001u, 0x00000028u, 0x00000240u, 0x00000243u, 0x00050088u, 0x00000006u, 0x00000245u,
    0x00000057u, 0x00000244u, 0x00050083u, 0x00000006u, 0x00000248u, 0x00000245u, 0x00000057u, 0x00050085u,
    0x00000006u, 0x0000024au, 0x00000248u, 0x0000023cu, 0x00050081u, 0x00000006u, 0x0000024bu, 0x00000057u,
    0x0000024au, 0x00050085u, 0x00000006u, 0x0000024du, 0x0000002au, 0x0000023cu, 0x00050083u, 0x00000006u,
    0x0000024eu, 0x00000057u, 0x0000024du, 0x00050050u, 0x0000000du, 0x0000024fu, 0x0000024bu, 0x0000024eu,
    0x00050085u, 0x00000006u, 0x00000253u, 0x00000251u, 0x0000023cu, 0x00050081u, 0x00000006u, 0x00000254u,
    0x0000002au, 0x00000253u, 0x00050088u, 0x00000006u, 0x00000257u, 0x00000057u, 0x00000254u, 0x0007000cu,
    0x00000007u, 0x0000025du, 0x00000001u, 0x00000025u, 0x0000019bu, 0x000001a0u, 0x0007000cu, 0x00000007u,
    0x00000262u, 0x00000001u, 0x00000025u, 0x000001afu, 0x000001b4u, 0x0007000cu, 0x00000007u, 0x00000263u,
    0x00000001u, 0x00000025u, 0x0000025du, 0x00000262u, 0x0007000cu, 0x00000007u, 0x00000269u, 0x00000001u,
    0x00000028u, 0x0000019bu, 0x000001a0u, 0x0007000cu, 0x00000007u, 0x0000026eu, 0x00000001u, 0x00000028u,
    0x000001afu, 0x000001b4u, 0x0007000cu, 0x00000007u, 0x0000026fu, 0x00000001u, 0x00000028u, 0x00000269u,
    0x0000026eu, 0x00050083u, 0x0000000du, 0x00000276u, 0x00000274u, 0x00000123u, 0x00050051u, 0x00000006u,
    0x000005eeu, 0x00000276u, 0x00000000u, 0x00050085u, 0x00000006u, 0x000005f1u, 0x000005eeu, 0x0000023fu,
    0x00050051u, 0x00000006u, 0x000005f3u, 0x00000276u, 0x00000001u, 0x00050085u, 0x00000006u, 0x000005f6u,
    0x000005f3u, 0x00000242u, 0x00050081u, 0x00000006u, 0x000005f7u, 0x000005f1u, 0x000005f6u, 0x0004007fu,
    0x00000006u, 0x000005fdu, 0x00000242u, 0x00050085u, 0x00000006u, 0x000005feu, 0x000005eeu, 0x000005fdu,
    0x00050085u, 0x00000006u, 0x00000603u, 0x000005f3u, 0x0000023fu, 0x00050081u, 0x00000006u, 0x00000604u,
    0x000005feu, 0x00000603u, 0x00050050u, 0x0000000du, 0x00000a8bu, 0x000005f7u, 0x00000604u, 0x00050085u,
    0x0000000du, 0x00000608u, 0x00000a8bu, 0x0000024fu, 0x00050051u, 0x00000006u, 0x0000060au, 0x00000608u,
    0x00000000u, 0x00050085u, 0x00000006u, 0x0000060du, 0x0000060au, 0x0000060au, 0x00050051u, 0x00000006u,
    0x0000060fu, 0x00000608u, 0x00000001u, 0x00050085u, 0x00000006u, 0x00000612u, 0x0000060fu, 0x0000060fu,
    0x00050081u, 0x00000006u, 0x00000613u, 0x0000060du, 0x00000612u, 0x0007000cu, 0x00000006u, 0x00000615u,
    0x00000001u, 0x00000025u, 0x00000613u, 0x00000257u, 0x00050085u, 0x00000006u, 0x00000617u, 0x000000b4u,
    0x00000615u, 0x00050083u, 0x00000006u, 0x00000618u, 0x00000617u, 0x00000057u, 0x00050085u, 0x00000006u,
    0x0000061bu, 0x00000254u, 0x00000615u, 0x00050083u, 0x00000006u, 0x0000061cu, 0x0000061bu, 0x00000057u,
    0x00050085u, 0x00000006u, 0x0000061fu, 0x00000618u, 0x00000618u, 0x00050085u, 0x00000006u, 0x00000622u,
    0x0000061cu, 0x0000061cu, 0x00050085u, 0x00000006u, 0x00000624u, 0x000000c3u, 0x0000061fu, 0x00050083u,
    0x00000006u, 0x00000625u, 0x00000624u, 0x000000c6u, 0x00050085u, 0x00000006u, 0x00000628u, 0x00000625u,
    0x00000622u, 0x0005008eu, 0x00000007u, 0x0000062bu, 0x0000018cu, 0x00000628u, 0x00050083u, 0x0000000du,
    0x0000028cu, 0x0000028au, 0x00000123u, 0x00050051u, 0x00000006u, 0x00000638u, 0x0000028cu, 0x00000000u,
    0x00050085u, 0x00000006u, 0x0000063bu, 0x00000638u, 0x0000023fu, 0x00050051u, 0x00000006u, 0x0000063du,
    0x0000028cu, 0x00000001u, 0x00050085u, 0x00000006u, 0x00000640u, 0x0000063du, 0x00000242u, 0x00050081u,
    0x00000006u, 0x00000641u, 0x0000063bu, 0x00000640u, 0x00050085u, 0x00000006u, 0x00000648u, 0x00000638u,
    0x000005fdu, 0x00050085u, 0x00000006u, 0x0000064du, 0x0000063du, 0x0000023fu, 0x00050081u, 0x00000006u,
    0x0000064eu, 0x00000648u, 0x0000064du, 0x00050050u, 0x0000000du, 0x00000a8cu, 0x00000641u, 0x0000064eu,
    0x00050085u, 0x0000000du, 0x00000652u, 0x00000a8cu, 0x0000024fu, 0x00050051u, 0x00000006u, 0x00000654u,
    0x00000652u, 0x00000000u, 0x00050085u, 0x00000006u, 0x00000657u, 0x00000654u, 0x00000654u, 0x00050051u,
    0x00000006u, 0x00000659u, 0x00000652u, 0x00000001u, 0x00050085u, 0x00000006u, 0x0000065cu, 0x00000659u,
    0x00000659u, 0x00050081u, 0x00000006u, 0x0000065du, 0x00000657u, 0x0000065cu, 0x0007000cu, 0x00000006u,
    0x0000065fu, 0x00000001u, 0x00000025u, 0x0000065du, 0x00000257u, 0x00050085u, 0x00000006u, 0x00000661u,
    0x000000b4u, 0x0000065fu, 0x00050083u, 0x00000006u, 0x00000662u, 0x00000661u, 0x00000057u, 0x00050085u,
    0x00000006u, 0x00000665u, 0x00000254u, 0x0000065fu, 0x00050083u, 0x00000006u, 0x00000666u, 0x00000665u,
    0x00000057u, 0x00050085u, 0x00000006u, 0x00000669u, 0x00000662u, 0x00000662u, 0x00050085u, 0x00000006u,
    0x0000066cu, 0x00000666u, 0x00000666u, 0x00050085u, 0x00000006u, 0x0000066eu, 0x000000c3u, 0x00000669u,
    0x00050083u, 0x00000006u, 0x0000066fu, 0x0000066eu, 0x000000c6u, 0x00050085u, 0x00000006u, 0x00000672u,
    0x0000066fu, 0x0000066cu, 0x0005008eu, 0x00000007u, 0x00000675u, 0x00000191u, 0x00000672u, 0x00050081u,
    0x00000007u, 0x00000677u, 0x0000062bu, 0x00000675u, 0x00050081u, 0x00000006u, 0x0000067au, 0x00000628u,
    0x00000672u, 0x00050083u, 0x0000000du, 0x000002a2u, 0x000002a0u, 0x00000123u, 0x00050051u, 0x00000006u,
    0x00000682u, 0x000002a2u, 0x00000000u, 0x00050085u, 0x00000006u, 0x00000685u, 0x00000682u, 0x0000023fu,
    0x00050051u, 0x00000006u, 0x00000687u, 0x000002a2u, 0x00000001u, 0x00050085u, 0x00000006u, 0x0000068au,
    0x00000687u, 0x00000242u, 0x00050081u, 0x00000006u, 0x0000068bu, 0x00000685u, 0x0000068au, 0x00050085u,
    0x00000006u, 0x00000692u, 0x00000682u, 0x000005fdu, 0x00050085u, 0x00000006u, 0x00000697u, 0x00000687u,
    0x0000023fu, 0x00050081u, 0x00000006u, 0x00000698u, 0x00000692u, 0x00000697u, 0x00050050u, 0x0000000du,
    0x00000a8du, 0x0000068bu, 0x00000698u, 0x00050085u, 0x0000000du, 0x0000069cu, 0x00000a8du, 0x0000024fu,
    0x00050051u, 0x00000006u, 0x0000069eu, 0x0000069cu, 0x00000000u, 0x00050085u, 0x00000006u, 0x000006a1u,
    0x0000069eu, 0x0000069eu, 0x00050051u, 0x00000006u, 0x000006a3u, 0x0000069cu, 0x00000001u, 0x00050085u,
    0x00000006u, 0x000006a6u, 0x000006a3u, 0x000006a3u, 0x00050081u, 0x00000006u, 0x000006a7u, 0x000006a1u,
    0x000006a6u, 0x0007000cu, 0x00000006u, 0x000006a9u, 0x00000001u, 0x00000025u, 0x000006a7u, 0x00000257u,
    0x00050085u, 0x00000006u, 0x000006abu, 0x000000b4u, 0x000006a9u, 0x00050083u, 0x00000006u, 0x000006acu,
    0x000006abu, 0x00000057u, 0x00050085u, 0x00000006u, 0x000006afu, 0x00000254u, 0x000006a9u, 0x00050083u,
    0x00000006u, 0x000006b0u, 0x000006afu, 0x00000057u, 0x00050085u, 0x00000006u, 0x000006b3u, 0x000006acu,
    0x000006acu, 0x00050085u, 0x00000006u, 0x000006b6u, 0x000006b0u, 0x000006b0u, 0x00050085u, 0x00000006u,
    0x000006b8u, 0x000000c3u, 0x000006b3u, 0x00050083u, 0x00000006u, 0x000006b9u, 0x000006b8u, 0x000000c6u,
    0x00050085u, 0x00000006u, 0x000006bcu, 0x000006b9u, 0x000006b6u, 0x0005008eu, 0x00000007u, 0x000006bfu,
    0x00000196u, 0x000006bcu, 0x00050081u, 0x00000007u, 0x000006c1u, 0x00000677u, 0x000006bfu, 0x00050081u,
    0x00000006u, 0x000006c4u, 0x0000067au, 0x000006bcu, 0x0004007fu, 0x0000000du, 0x000002b7u, 0x00000123u,
    0x00050051u, 0x00000006u, 0x000006ccu, 0x000002b7u, 0x00000000u, 0x00050085u, 0x00000006u, 0x000006cfu,
    0x000006ccu, 0x0000023fu, 0x00050051u, 0x00000006u, 0x000006d1u, 0x000002b7u, 0x00000001u, 0x00050085u,
    0x00000006u, 0x000006d4u, 0x000006d1u, 0x00000242u, 0x00050081u, 0x00000006u, 0x000006d5u, 0x000006cfu,
    0x000006d4u, 0x00050085u, 0x00000006u, 0x000006dcu, 0x000006ccu, 0x000005fdu, 0x00050085u, 0x00000006u,
    0x000006e1u, 0x000006d1u, 0x0000023fu, 0x00050081u, 0x00000006u, 0x000006e2u, 0x000006dcu, 0x000006e1u,
    0x00050050u, 0x0000000du, 0x00000a8eu, 0x000006d5u, 0x000006e2u, 0x00050085u, 0x0000000du, 0x000006e6u,
    0x00000a8eu, 0x0000024fu, 0x00050051u, 0x00000006u, 0x000006e8u, 0x000006e6u, 0x00000000u, 0x00050085u,
    0x00000006u, 0x000006ebu, 0x000006e8u, 0x000006e8u, 0x00050051u, 0x00000006u, 0x000006edu, 0x000006e6u,
    0x00000001u, 0x00050085u, 0x00000006u, 0x000006f0u, 0x000006edu, 0x000006edu, 0x00050081u, 0x00000006u,
    0x000006f1u, 0x000006ebu, 0x000006f0u, 0x0007000cu, 0x00000006u, 0x000006f3u, 0x00000001u, 0x00000025u,
    0x000006f1u, 0x00000257u, 0x00050085u, 0x00000006u, 0x000006f5u, 0x000000b4u, 0x000006f3u, 0x00050083u,
    0x00000006u, 0x000006f6u, 0x000006f5u, 0x00000057u, 0x00050085u, 0x00000006u, 0x000006f9u, 0x00000254u,
    0x000006f3u, 0x00050083u, 0x00000006u, 0x000006fau, 0x000006f9u, 0x00000057u, 0x00050085u, 0x00000006u,
    0x000006fdu, 0x000006f6u, 0x000006f6u, 0x00050085u, 0x00000006u, 0x00000700u, 0x000006fau, 0x000006fau,
    0x00050085u, 0x00000006u, 0x00000702u, 0x000000c3u, 0x000006fdu, 0x00050083u, 0x00000006u, 0x00000703u,
    0x00000702u, 0x000000c6u, 0x00050085u, 0x00000006u, 0x00000706u, 0x00000703u, 0x00000700u, 0x0005008eu,
    0x00000007u, 0x00000709u, 0x0000019bu, 0x00000706u, 0x00050081u, 0x00000007u, 0x0000070bu, 0x000006c1u,
    0x00000709u, 0x00050081u, 0x00000006u, 0x0000070eu, 0x000006c4u, 0x00000706u, 0x00050083u, 0x0000000du,
    0x000002ccu, 0x00000232u, 0x00000123u, 0x00050051u, 0x00000006u, 0x00000716u, 0x000002ccu, 0x00000000u,
    0x00050085u, 0x00000006u, 0x00000719u, 0x00000716u, 0x0000023fu, 0x00050051u, 0x00000006u, 0x0000071bu,
    0x000002ccu, 0x00000001u, 0x00050085u, 0x00000006u, 0x0000071eu, 0x0000071bu, 0x00000242u, 0x00050081u,
    0x00000006u, 0x0000071fu, 0x00000719u, 0x0000071eu, 0x00050085u, 0x00000006u, 0x00000726u, 0x00000716u,
    0x000005fdu, 0x00050085u, 0x00000006u, 0x0000072bu, 0x0000071bu, 0x0000023fu, 0x00050081u, 0x00000006u,
    0x0000072cu, 0x00000726u, 0x0000072bu, 0x00050050u, 0x0000000du, 0x00000a8fu, 0x0000071fu, 0x0000072cu,
    0x00050085u, 0x0000000du, 0x00000730u, 0x00000a8fu, 0x0000024fu, 0x00050051u, 0x00000006u, 0x00000732u,
    0x00000730u, 0x00000000u, 0x00050085u, 0x00000006u, 0x00000735u, 0x00000732u, 0x00000732u, 0x00050051u,
    0x00000006u, 0x00000737u, 0x00000730u, 0x00000001u, 0x00050085u, 0x00000006u, 0x0000073au, 0x00000737u,
    0x00000737u, 0x00050081u, 0x00000006u, 0x0000073bu, 0x00000735u, 0x0000073au, 0x0007000cu, 0x00000006u,
    0x0000073du, 0x00000001u, 0x00000025u, 0x0000073bu, 0x00000257u, 0x00050085u, 0x00000006u, 0x0000073fu,
    0x000000b4u, 0x0000073du, 0x00050083u, 0x00000006u, 0x00000740u, 0x0000073fu, 0x00000057u, 0x00050085u,
    0x00000006u, 0x00000743u, 0x00000254u, 0x0000073du, 0x00050083u, 0x00000006u, 0x00000744u, 0x00000743u,
    0x00000057u, 0x00050085u, 0x00000006u, 0x00000747u, 0x00000740u, 0x00000740u, 0x00050085u, 0x00000006u,
    0x0000074au, 0x00000744u, 0x00000744u, 0x00050085u, 0x00000006u, 0x0000074cu, 0x000000c3u, 0x00000747u,
    0x00050083u, 0x00000006u, 0x0000074du, 0x0000074cu, 0x000000c6u, 0x00050085u, 0x00000006u, 0x00000750u,
    0x0000074du, 0x0000074au, 0x0005008eu, 0x00000007u, 0x00000753u, 0x000001a0u, 0x00000750u, 0x00050081u,
    0x00000007u, 0x00000755u, 0x0000070bu, 0x00000753u, 0x00050081u, 0x00000006u, 0x00000758u, 0x0000070eu,
    0x00000750u, 0x00050083u, 0x0000000du, 0x000002e3u, 0x000002e1u, 0x00000123u, 0x00050051u, 0x00000006u,
    0x00000760u, 0x000002e3u, 0x00000000u, 0x00050085u, 0x00000006u, 0x00000763u, 0x00000760u, 0x0000023fu,
    0x00050051u, 0x00000006u, 0x00000765u, 0x000002e3u, 0x00000001u, 0x00050085u, 0x00000006u, 0x00000768u,
    0x00000765u, 0x00000242u, 0x00050081u, 0x00000006u, 0x00000769u, 0x00000763u, 0x00000768u, 0x00050085u,
    0x00000006u, 0x00000770u, 0x00000760u, 0x000005fdu, 0x00050085u, 0x00000006u, 0x00000775u, 0x00000765u,
    0x0000023fu, 0x00050081u, 0x00000006u, 0x00000776u, 0x00000770u, 0x00000775u, 0x00050050u, 0x0000000du,
    0x00000a90u, 0x00000769u, 0x00000776u, 0x00050085u, 0x0000000du, 0x0000077au, 0x00000a90u, 0x0000024fu,
    0x00050051u, 0x00000006u, 0x0000077cu, 0x0000077au, 0x00000000u, 0x00050085u, 0x00000006u, 0x0000077fu,
    0x0000077cu, 0x0000077cu, 0x00050051u, 0x00000006u, 0x00000781u, 0x0000077au, 0x00000001u, 0x00050085u,
    0x00000006u, 0x00000784u, 0x00000781u, 0x00000781u, 0x00050081u, 0x00000006u, 0x00000785u, 0x0000077fu,
    0x00000784u, 0x0007000cu, 0x00000006u, 0x00000787u, 0x00000001u, 0x00000025u, 0x00000785u, 0x00000257u,
    0x00050085u, 0x00000006u, 0x00000789u, 0x000000b4u, 0x00000787u, 0x00050083u, 0x00000006u, 0x0000078au,
    0x00000789u, 0x00000057u, 0x00050085u, 0x00000006u, 0x0000078du, 0x00000254u, 0x00000787u, 0x00050083u,
    0x00000006u, 0x0000078eu, 0x0000078du, 0x00000057u, 0x00050085u, 0x00000006u, 0x00000791u, 0x0000078au,
    0x0000078au, 0x00050085u, 0x00000006u, 0x00000794u, 0x0000078eu, 0x0000078eu, 0x00050085u, 0x00000006u,
    0x00000796u, 0x000000c3u, 0x00000791u, 0x00050083u, 0x00000006u, 0x00000797u, 0x00000796u, 0x000000c6u,
    0x00050085u, 0x00000006u, 0x0000079au, 0x00000797u, 0x00000794u, 0x0005008eu, 0x00000007u, 0x0000079du,
    0x000001a5u, 0x0000079au, 0x00050081u, 0x00000007u, 0x0000079fu, 0x00000755u, 0x0000079du, 0x00050081u,
    0x00000006u, 0x000007a2u, 0x00000758u, 0x0000079au, 0x00050083u, 0x0000000du, 0x000002f9u, 0x000002f7u,
    0x00000123u, 0x00050051u, 0x00000006u, 0x000007aau, 0x000002f9u, 0x00000000u, 0x00050085u, 0x00000006u,
    0x000007adu, 0x000007aau, 0x0000023fu, 0x00050051u, 0x00000006u, 0x000007afu, 0x000002f9u, 0x00000001u,
    0x00050085u, 0x00000006u, 0x000007b2u, 0x000007afu, 0x00000242u, 0x00050081u, 0x00000006u, 0x000007b3u,
    0x000007adu, 0x000007b2u, 0x00050085u, 0x00000006u, 0x000007bau, 0x000007aau, 0x000005fdu, 0x00050085u,
    0x00000006u, 0x000007bfu, 0x000007afu, 0x0000023fu, 0x00050081u, 0x00000006u, 0x000007c0u, 0x000007bau,
    0x000007bfu, 0x00050050u, 0x0000000du, 0x00000a91u, 0x000007b3u, 0x000007c0u, 0x00050085u, 0x0000000du,
    0x000007c4u, 0x00000a91u, 0x0000024fu, 0x00050051u, 0x00000006u, 0x000007c6u, 0x000007c4u, 0x00000000u,
    0x00050085u, 0x00000006u, 0x000007c9u, 0x000007c6u, 0x000007c6u, 0x00050051u, 0x00000006u, 0x000007cbu,
    0x000007c4u, 0x00000001u, 0x00050085u, 0x00000006u, 0x000007ceu, 0x000007cbu, 0x000007cbu, 0x00050081u,
    0x00000006u, 0x000007cfu, 0x000007c9u, 0x000007ceu, 0x0007000cu, 0x00000006u, 0x000007d1u, 0x00000001u,
    0x00000025u, 0x000007cfu, 0x00000257u, 0x00050085u, 0x00000006u, 0x000007d3u, 0x000000b4u, 0x000007d1u,
    0x00050083u, 0x00000006u, 0x000007d4u, 0x000007d3u, 0x00000057u, 0x00050085u, 0x00000006u, 0x000007d7u,
    0x00000254u, 0x000007d1u, 0x00050083u, 0x00000006u, 0x000007d8u, 0x000007d7u, 0x00000057u, 0x00050085u,
    0x00000006u, 0x000007dbu, 0x000007d4u, 0x000007d4u, 0x00050085u, 0x00000006u, 0x000007deu, 0x000007d8u,
    0x000007d8u, 0x00050085u, 0x00000006u, 0x000007e0u, 0x000000c3u, 0x000007dbu, 0x00050083u, 0x00000006u,
    0x000007e1u, 0x000007e0u, 0x000000c6u, 0x00050085u, 0x00000006u, 0x000007e4u, 0x000007e1u, 0x000007deu,
    0x0005008eu, 0x00000007u, 0x000007e7u, 0x000001aau, 0x000007e4u, 0x00050081u, 0x00000007u, 0x000007e9u,
    0x0000079fu, 0x000007e7u, 0x00050081u, 0x00000006u, 0x000007ecu, 0x000007a2u, 0x000007e4u, 0x00050083u,
    0x0000000du, 0x0000030fu, 0x0000030du, 0x00000123u, 0x00050051u, 0x00000006u, 0x000007f4u, 0x0000030fu,
    0x00000000u, 0x00050085u, 0x00000006u, 0x000007f7u, 0x000007f4u, 0x0000023fu, 0x00050051u, 0x00000006u,
    0x000007f9u, 0x0000030fu, 0x00000001u, 0x00050085u, 0x00000006u, 0x000007fcu, 0x000007f9u, 0x00000242u,
    0x00050081u, 0x00000006u, 0x000007fdu, 0x000007f7u, 0x000007fcu, 0x00050085u, 0x00000006u, 0x00000804u,
    0x000007f4u, 0x000005fdu, 0x00050085u, 0x00000006u, 0x00000809u, 0x000007f9u, 0x0000023fu, 0x00050081u,
    0x00000006u, 0x0000080au, 0x00000804u, 0x00000809u, 0x00050050u, 0x0000000du, 0x00000a92u, 0x000007fdu,
    0x0000080au, 0x00050085u, 0x0000000du, 0x0000080eu, 0x00000a92u, 0x0000024fu, 0x00050051u, 0x00000006u,
    0x00000810u, 0x0000080eu, 0x00000000u, 0x00050085u, 0x00000006u, 0x00000813u, 0x00000810u, 0x00000810u,
    0x00050051u, 0x00000006u, 0x00000815u, 0x0000080eu, 0x00000001u, 0x00050085u, 0x00000006u, 0x00000818u,
    0x00000815u, 0x00000815u, 0x00050081u, 0x00000006u, 0x00000819u, 0x00000813u, 0x00000818u, 0x0007000cu,
    0x00000006u, 0x0000081bu, 0x00000001u, 0x00000025u, 0x00000819u, 0x00000257u, 0x00050085u, 0x00000006u,
    0x0000081du, 0x000000b4u, 0x0000081bu, 0x00050083u, 0x00000006u, 0x0000081eu, 0x0000081du, 0x00000057u,
    0x00050085u, 0x00000006u, 0x00000821u, 0x00000254u, 0x0000081bu, 0x00050083u, 0x00000006u, 0x00000822u,
    0x00000821u, 0x00000057u, 0x00050085u, 0x00000006u, 0x00000825u, 0x0000081eu, 0x0000081eu, 0x00050085u,
    0x00000006u, 0x00000828u, 0x00000822u, 0x00000822u, 0x00050085u, 0x00000006u, 0x0000082au, 0x000000c3u,
    0x00000825u, 0x00050083u, 0x00000006u, 0x0000082bu, 0x0000082au, 0x000000c6u, 0x00050085u, 0x00000006u,
    0x0000082eu, 0x0000082bu, 0x00000828u, 0x0005008eu, 0x00000007u, 0x00000831u, 0x000001afu, 0x0000082eu,
    0x00050081u, 0x00000007u, 0x00000833u, 0x000007e9u, 0x00000831u, 0x00050081u, 0x00000006u, 0x00000836u,
    0x000007ecu, 0x0000082eu, 0x00050083u, 0x0000000du, 0x00000325u, 0x00000323u, 0x00000123u, 0x00050051u,
    0x00000006u, 0x0000083eu, 0x00000325u, 0x00000000u, 0x00050085u, 0x00000006u, 0x00000841u, 0x0000083eu,
    0x0000023fu, 0x00050051u, 0x00000006u, 0x00000843u, 0x00000325u, 0x00000001u, 0x00050085u, 0x00000006u,
    0x00000846u, 0x00000843u, 0x00000242u, 0x00050081u, 0x00000006u, 0x00000847u, 0x00000841u, 0x00000846u,
    0x00050085u, 0x00000006u, 0x0000084eu, 0x0000083eu, 0x000005fdu, 0x00050085u, 0x00000006u, 0x00000853u,
    0x00000843u, 0x0000023fu, 0x00050081u, 0x00000006u, 0x00000854u, 0x0000084eu, 0x00000853u, 0x00050050u,
    0x0000000du, 0x00000a93u, 0x00000847u, 0x00000854u, 0x00050085u, 0x0000000du, 0x00000858u, 0x00000a93u,
    0x0000024fu, 0x00050051u, 0x00000006u, 0x0000085au, 0x00000858u, 0x00000000u, 0x00050085u, 0x00000006u,
    0x0000085du, 0x0000085au, 0x0000085au, 0x00050051u, 0x00000006u, 0x0000085fu, 0x00000858u, 0x00000001u,
    0x00050085u, 0x00000006u, 0x00000862u, 0x0000085fu, 0x0000085fu, 0x00050081u, 0x00000006u, 0x00000863u,
    0x0000085du, 0x00000862u, 0x0007000cu, 0x00000006u, 0x00000865u, 0x00000001u, 0x00000025u, 0x00000863u,
    0x00000257u, 0x00050085u, 0x00000006u, 0x00000867u, 0x000000b4u, 0x00000865u, 0x00050083u, 0x00000006u,
    0x00000868u, 0x00000867u, 0x00000057u, 0x00050085u, 0x00000006u, 0x0000086bu, 0x00000254u, 0x00000865u,
    0x00050083u, 0x00000006u, 0x0000086cu, 0x0000086bu, 0x00000057u, 0x00050085u, 0x00000006u, 0x0000086fu,
    0x00000868u, 0x00000868u, 0x00050085u, 0x00000006u, 0x00000872u, 0x0000086cu, 0x0000086cu, 0x00050085u,
    0x00000006u, 0x00000874u, 0x000000c3u, 0x0000086fu, 0x00050083u, 0x00000006u, 0x00000875u, 0x00000874u,
    0x000000c6u, 0x00050085u, 0x00000006u, 0x00000878u, 0x00000875u, 0x00000872u, 0x0005008eu, 0x00000007u,
    0x0000087bu, 0x000001b4u, 0x00000878u, 0x00050081u, 0x00000007u, 0x0000087du, 0x00000833u, 0x0000087bu,
    0x00050081u, 0x00000006u, 0x00000880u, 0x00000836u, 0x00000878u, 0x00050083u, 0x0000000du, 0x0000033bu,
    0x00000339u, 0x00000123u, 0x00050051u, 0x00000006u, 0x00000888u, 0x0000033bu, 0x00000000u, 0x00050085u,
    0x00000006u, 0x0000088bu, 0x00000888u, 0x0000023fu, 0x00050051u, 0x00000006u, 0x0000088du, 0x0000033bu,
    0x00000001u, 0x00050085u, 0x00000006u, 0x00000890u, 0x0000088du, 0x00000242u, 0x00050081u, 0x00000006u,
    0x00000891u, 0x0000088bu, 0x00000890u, 0x00050085u, 0x00000006u, 0x00000898u, 0x00000888u, 0x000005fdu,
    0x00050085u, 0x00000006u, 0x0000089du, 0x0000088du, 0x0000023fu, 0x00050081u, 0x00000006u, 0x0000089eu,
    0x00000898u, 0x0000089du, 0x00050050u, 0x0000000du, 0x00000a94u, 0x00000891u, 0x0000089eu, 0x00050085u,
    0x0000000du, 0x000008a2u, 0x00000a94u, 0x0000024fu, 0x00050051u, 0x00000006u, 0x000008a4u, 0x000008a2u,
    0x00000000u, 0x00050085u, 0x00000006u, 0x000008a7u, 0x000008a4u, 0x000008a4u, 0x00050051u, 0x00000006u,
    0x000008a9u, 0x000008a2u, 0x00000001u, 0x00050085u, 0x00000006u, 0x000008acu, 0x000008a9u, 0x000008a9u,
    0x00050081u, 0x00000006u, 0x000008adu, 0x000008a7u, 0x000008acu, 0x0007000cu, 0x00000006u, 0x000008afu,
    0x00000001u, 0x00000025u, 0x000008adu, 0x00000257u, 0x00050085u, 0x00000006u, 0x000008b1u, 0x000000b4u,
    0x000008afu, 0x00050083u, 0x00000006u, 0x000008b2u, 0x000008b1u, 0x00000057u, 0x00050085u, 0x00000006u,
    0x000008b5u, 0x00000254u, 0x000008afu, 0x00050083u, 0x00000006u, 0x000008b6u, 0x000008b5u, 0x00000057u,
    0x00050085u, 0x00000006u, 0x000008b9u, 0x000008b2u, 0x000008b2u, 0x00050085u, 0x00000006u, 0x000008bcu,
    0x000008b6u, 0x000008b6u, 0x00050085u, 0x00000006u, 0x000008beu, 0x000000c3u, 0x000008b9u, 0x00050083u,
    0x00000006u, 0x000008bfu, 0x000008beu, 0x000000c6u, 0x00050085u, 0x00000006u, 0x000008c2u, 0x000008bfu,
    0x000008bcu, 0x0005008eu, 0x00000007u, 0x000008c5u, 0x000001b9u, 0x000008c2u, 0x00050081u, 0x00000007u,
    0x000008c7u, 0x0000087du, 0x000008c5u, 0x00050081u, 0x00000006u, 0x000008cau, 0x00000880u, 0x000008c2u,
    0x00050083u, 0x0000000du, 0x00000351u, 0x0000034fu, 0x00000123u, 0x00050051u, 0x00000006u, 0x000008d2u,
    0x00000351u, 0x00000000u, 0x00050085u, 0x00000006u, 0x000008d5u, 0x000008d2u, 0x0000023fu, 0x00050051u,
    0x00000006u, 0x000008d7u, 0x00000351u, 0x00000001u, 0x00050085u, 0x00000006u, 0x000008dau, 0x000008d7u,
    0x00000242u, 0x00050081u, 0x00000006u, 0x000008dbu, 0x000008d5u, 0x000008dau, 0x00050085u, 0x00000006u,
    0x000008e2u, 0x000008d2u, 0x000005fdu, 0x00050085u, 0x00000006u, 0x000008e7u, 0x000008d7u, 0x0000023fu,
    0x00050081u, 0x00000006u, 0x000008e8u, 0x000008e2u, 0x000008e7u, 0x00050050u, 0x0000000du, 0x00000a95u,
    0x000008dbu, 0x000008e8u, 0x00050085u, 0x0000000du, 0x000008ecu, 0x00000a95u, 0x0000024fu, 0x00050051u,
    0x00000006u, 0x000008eeu, 0x000008ecu, 0x00000000u, 0x00050085u, 0x00000006u, 0x000008f1u, 0x000008eeu,
    0x000008eeu, 0x00050051u, 0x00000006u, 0x000008f3u, 0x000008ecu, 0x00000001u, 0x00050085u, 0x00000006u,
    0x000008f6u, 0x000008f3u, 0x000008f3u, 0x00050081u, 0x00000006u, 0x000008f7u, 0x000008f1u, 0x000008f6u,
    0x0007000cu, 0x00000006u, 0x000008f9u, 0x00000001u, 0x00000025u, 0x000008f7u, 0x00000257u, 0x00050085u,
    0x00000006u, 0x000008fbu, 0x000000b4u, 0x000008f9u, 0x00050083u, 0x00000006u, 0x000008fcu, 0x000008fbu,
    0x00000057u, 0x00050085u, 0x00000006u, 0x000008ffu, 0x00000254u, 0x000008f9u, 0x00050083u, 0x00000006u,
    0x00000900u, 0x000008ffu, 0x00000057u, 0x00050085u, 0x00000006u, 0x00000903u, 0x000008fcu, 0x000008fcu,
    0x00050085u, 0x00000006u, 0x00000906u, 0x00000900u, 0x00000900u, 0x00050085u, 0x00000006u, 0x00000908u,
    0x000000c3u, 0x00000903u, 0x00050083u, 0x00000006u, 0x00000909u, 0x00000908u, 0x000000c6u, 0x00050085u,
    0x00000006u, 0x0000090cu, 0x00000909u, 0x00000906u, 0x0005008eu, 0x00000007u, 0x0000090fu, 0x000001beu,
    0x0000090cu, 0x00050081u, 0x00000007u, 0x00000911u, 0x000008c7u, 0x0000090fu, 0x00050081u, 0x00000006u,
    0x00000914u, 0x000008cau, 0x0000090cu, 0x00050083u, 0x0000000du, 0x00000367u, 0x00000365u, 0x00000123u,
    0x00050051u, 0x00000006u, 0x0000091cu, 0x00000367u, 0x00000000u, 0x00050085u, 0x00000006u, 0x0000091fu,
    0x0000091cu, 0x0000023fu, 0x00050051u, 0x00000006u, 0x00000921u, 0x00000367u, 0x00000001u, 0x00050085u,
    0x00000006u, 0x00000924u, 0x00000921u, 0x00000242u, 0x00050081u, 0x00000006u, 0x00000925u, 0x0000091fu,
    0x00000924u, 0x00050085u, 0x00000006u, 0x0000092cu, 0x0000091cu, 0x000005fdu, 0x00050085u, 0x00000006u,
    0x00000931u, 0x00000921u, 0x0000023fu, 0x00050081u, 0x00000006u, 0x00000932u, 0x0000092cu, 0x00000931u,
    0x00050050u, 0x0000000du, 0x00000a96u, 0x00000925u, 0x00000932u, 0x00050085u, 0x0000000du, 0x00000936u,
    0x00000a96u, 0x0000024fu, 0x00050051u, 0x00000006u, 0x00000938u, 0x00000936u, 0x00000000u, 0x00050085u,
    0x00000006u, 0x0000093bu, 0x00000938u, 0x00000938u, 0x00050051u, 0x00000006u, 0x0000093du, 0x00000936u,
    0x00000001u, 0x00050085u, 0x00000006u, 0x00000940u, 0x0000093du, 0x0000093du, 0x00050081u, 0x00000006u,
    0x00000941u, 0x0000093bu, 0x00000940u, 0x0007000cu, 0x00000006u, 0x00000943u, 0x00000001u, 0x00000025u,
    0x00000941u, 0x00000257u, 0x00050085u, 0x00000006u, 0x00000945u, 0x000000b4u, 0x00000943u, 0x00050083u,
    0x00000006u, 0x00000946u, 0x00000945u, 0x00000057u, 0x00050085u, 0x00000006u, 0x00000949u, 0x00000254u,
    0x00000943u, 0x00050083u, 0x00000006u, 0x0000094au, 0x00000949u, 0x00000057u, 0x00050085u, 0x00000006u,
    0x0000094du, 0x00000946u, 0x00000946u, 0x00050085u, 0x00000006u, 0x00000950u, 0x0000094au, 0x0000094au,
    0x00050085u, 0x00000006u, 0x00000952u, 0x000000c3u, 0x0000094du, 0x00050083u, 0x00000006u, 0x00000953u,
    0x00000952u, 0x000000c6u, 0x00050085u, 0x00000006u, 0x00000956u, 0x00000953u, 0x00000950u, 0x0005008eu,
    0x00000007u, 0x00000959u, 0x000001c3u, 0x00000956u, 0x00050081u, 0x00000007u, 0x0000095bu, 0x00000911u,
    0x00000959u, 0x00050081u, 0x00000006u, 0x0000095eu, 0x00000914u, 0x00000956u, 0x0007000cu, 0x00000006u,
    0x0000037eu, 0x00000001u, 0x00000028u, 0x0000095eu, 0x00000053u, 0x00060050u, 0x00000007u, 0x0000037fu,
    0x0000037eu, 0x0000037eu, 0x0000037eu, 0x00050088u, 0x00000007u, 0x00000380u, 0x0000095bu, 0x0000037fu,
    0x0008000cu, 0x00000007u, 0x00000383u, 0x00000001u, 0x0000002bu, 0x00000380u, 0x00000263u, 0x0000026fu,
    0x00060041u, 0x00000385u, 0x00000386u, 0x000000e2u, 0x00000112u, 0x00000027u, 0x0004003du, 0x00000006u,
    0x00000387u, 0x00000386u, 0x000500bau, 0x0000022eu, 0x00000389u, 0x00000387u, 0x0000002au, 0x000300f7u,
    0x0000038bu, 0x00000000u, 0x000400fau, 0x00000389u, 0x0000038au, 0x0000038bu, 0x000200f8u, 0x0000038au,
    0x000500b8u, 0x0000022eu, 0x0000038fu, 0x00000387u, 0x0000038eu, 0x000300f7u, 0x00000392u, 0x00000000u,
    0x000400fau, 0x0000038fu, 0x00000391u, 0x00000394u, 0x000200f8u, 0x00000391u, 0x000200f9u, 0x00000392u,
    0x000200f8u, 0x00000394u, 0x000500b8u, 0x0000022eu, 0x00000397u, 0x00000387u, 0x00000396u, 0x000600a9u,
    0x00000006u, 0x0000039au, 0x00000397u, 0x00000398u, 0x00000399u, 0x000200f9u, 0x00000392u, 0x000200f8u,
    0x00000392u, 0x000700f5u, 0x00000006u, 0x00000a7du, 0x00000393u, 0x00000391u, 0x0000039au, 0x00000394u,
    0x000300f7u, 0x000003a1u, 0x00000000u, 0x000400fau, 0x0000038fu, 0x000003a0u, 0x000003a3u, 0x000200f8u,
    0x000003a0u, 0x000200f9u, 0x000003a1u, 0x000200f8u, 0x000003a3u, 0x000500b8u, 0x0000022eu, 0x000003a5u,
    0x00000387u, 0x00000396u, 0x000600a9u, 0x00000006u, 0x000003a8u, 0x000003a5u, 0x000003a6u, 0x000003a7u,
    0x000200f9u, 0x000003a1u, 0x000200f8u, 0x000003a1u, 0x000700f5u, 0x00000006u, 0x00000a7eu, 0x000003a2u,
    0x000003a0u, 0x000003a8u, 0x000003a3u, 0x000300f7u, 0x000003afu, 0x00000000u, 0x000400fau, 0x0000038fu,
    0x000003aeu, 0x000003b1u, 0x000200f8u, 0x000003aeu, 0x000200f9u, 0x000003afu, 0x000200f8u, 0x000003b1u,
    0x000500b8u, 0x0000022eu, 0x000003b3u, 0x00000387u, 0x00000396u, 0x000600a9u, 0x00000006u, 0x000003b6u,
    0x000003b3u, 0x000003b4u, 0x000003b5u, 0x000200f9u, 0x000003afu, 0x000200f8u, 0x000003afu, 0x000700f5u,
    0x00000006u, 0x00000a7fu, 0x000003b0u, 0x000003aeu, 0x000003b6u, 0x000003b1u, 0x00050085u, 0x00000007u,
    0x000003bbu, 0x00000383u, 0x00000383u, 0x0005008eu, 0x00000007u, 0x000003beu, 0x00000383u, 0x000002e0u,
    0x00050083u, 0x00000007u, 0x000003c0u, 0x00000a85u, 0x000003beu, 0x00050085u, 0x00000007u, 0x000003c1u,
    0x000003bbu, 0x000003c0u, 0x00060050u, 0x00000007u, 0x000003c5u, 0x00000a7du, 0x00000a7du, 0x00000a7du,
    0x0008000cu, 0x00000007u, 0x000003c6u, 0x00000001u, 0x0000002eu, 0x00000383u, 0x000003c1u, 0x000003c5u,
    0x00050094u, 0x00000006u, 0x000003cdu, 0x000003c6u, 0x000003ccu, 0x00050085u, 0x00000006u, 0x000003d1u,
    0x000003cfu, 0x000003cdu, 0x00050083u, 0x00000006u, 0x000003d3u, 0x00000057u, 0x000003cdu, 0x00050085u,
    0x00000006u, 0x000003d4u, 0x000003d1u, 0x000003d3u, 0x00050083u, 0x00000006u, 0x000003d7u, 0x000003cdu,
    0x0000002au, 0x0007000cu, 0x00000006u, 0x000003d8u, 0x00000001u, 0x00000028u, 0x000003d7u, 0x00000056u,
    0x00050085u, 0x00000006u, 0x000003d9u, 0x000003d8u, 0x000002e0u, 0x00050085u, 0x00000006u, 0x000003dbu,
    0x000003d9u, 0x000003d4u, 0x00050083u, 0x00000006u, 0x000003deu, 0x0000002au, 0x000003cdu, 0x0007000cu,
    0x00000006u, 0x000003dfu, 0x00000001u, 0x00000028u, 0x000003deu, 0x00000056u, 0x00050085u, 0x00000006u,
    0x000003e0u, 0x000003dfu, 0x000002e0u, 0x00050085u, 0x00000006u, 0x000003e2u, 0x000003e0u, 0x000003d4u,
    0x00050085u, 0x00000006u, 0x000003e5u, 0x000003dbu, 0x00000a7fu, 0x0005008eu, 0x00000007u, 0x000003e9u,
    0x000003e8u, 0x000003e5u, 0x00050085u, 0x00000006u, 0x000003ecu, 0x000003e2u, 0x00000a7fu, 0x0005008eu,
    0x00000007u, 0x000003f1u, 0x000003f0u, 0x000003ecu, 0x00050081u, 0x00000007u, 0x000003f2u, 0x000003e9u,
    0x000003f1u, 0x00050081u, 0x00000007u, 0x000003f4u, 0x000003c6u, 0x000003f2u, 0x00050094u, 0x00000006u,
    0x000003f7u, 0x000003f4u, 0x000003ccu, 0x00060050u, 0x00000007u, 0x000003f9u, 0x000003f7u, 0x000003f7u,
    0x000003f7u, 0x00060050u, 0x00000007u, 0x000003fcu, 0x00000a7eu, 0x00000a7eu, 0x00000a7eu, 0x0008000cu,
    0x00000007u, 0x000003fdu, 0x00000001u, 0x0000002eu, 0x000003f9u, 0x000003f4u, 0x000003fcu, 0x0008000cu,
    0x00000007u, 0x00000400u, 0x00000001u, 0x0000002bu, 0x000003fdu, 0x00000271u, 0x00000a86u, 0x000200f9u,
    0x0000038bu, 0x000200f8u, 0x0000038bu, 0x000700f5u, 0x00000007u, 0x00000a83u, 0x00000383u, 0x00000231u,
    0x00000400u, 0x000003afu, 0x00050051u, 0x00000006u, 0x00000403u, 0x00000148u, 0x00000003u, 0x00050051u,
    0x00000006u, 0x00000405u, 0x00000150u, 0x00000003u, 0x0008000cu, 0x00000006u, 0x00000408u, 0x00000001u,
    0x0000002eu, 0x00000403u, 0x00000405u, 0x000001c7u, 0x00050051u, 0x00000006u, 0x0000040au, 0x00000168u,
    0x00000003u, 0x00050051u, 0x00000006u, 0x0000040cu, 0x00000170u, 0x00000003u, 0x0008000cu, 0x00000006u,
    0x0000040fu, 0x00000001u, 0x0000002eu, 0x0000040au, 0x0000040cu, 0x000001c7u, 0x0008000cu, 0x00000006u,
    0x00000412u, 0x00000001u, 0x0000002eu, 0x00000408u, 0x0000040fu, 0x000001cbu, 0x00050051u, 0x00000006u,
    0x00000417u, 0x00000a83u, 0x00000000u, 0x00050051u, 0x00000006u, 0x00000418u, 0x00000a83u, 0x00000001u,
    0x00050051u, 0x00000006u, 0x00000419u, 0x00000a83u, 0x00000002u, 0x00070050u, 0x000000d8u, 0x0000041au,
    0x00000417u, 0x00000418u, 0x00000419u, 0x00000412u, 0x0003003eu, 0x00000414u, 0x0000041au, 0x000100fdu,
    0x00010038u,
};
static const uint32_t se64_ahb_fsr_rcas_fs_spv[1994] = {
    0x07230203u, 0x00010000u, 0x000d000bu, 0x00000206u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000025u, 0x000001a1u, 0x00030010u,
    0x00000004u, 0x00000007u, 0x00040047u, 0x00000025u, 0x0000000bu, 0x0000000fu, 0x00030047u, 0x0000002cu,
    0x00000002u, 0x00050048u, 0x0000002cu, 0x00000000u, 0x00000023u, 0x00000000u, 0x00050048u, 0x0000002cu,
    0x00000001u, 0x00000023u, 0x00000010u, 0x00050048u, 0x0000002cu, 0x00000002u, 0x00000023u, 0x00000020u,
    0x00030047u, 0x0000005au, 0x00000000u, 0x00040047u, 0x0000005au, 0x00000021u, 0x00000000u, 0x00040047u,
    0x0000005au, 0x00000022u, 0x00000000u, 0x00030047u, 0x0000005bu, 0x00000000u, 0x00030047u, 0x00000063u,
    0x00000000u, 0x00030047u, 0x00000064u, 0x00000000u, 0x00030047u, 0x00000066u, 0x00000000u, 0x00030047u,
    0x0000006cu, 0x00000000u, 0x00030047u, 0x0000006du, 0x00000000u, 0x00030047u, 0x00000070u, 0x00000000u,
    0x00030047u, 0x00000074u, 0x00000000u, 0x00030047u, 0x00000076u, 0x00000000u, 0x00030047u, 0x0000007cu,
    0x00000000u, 0x00030047u, 0x0000007du, 0x00000000u, 0x00030047u, 0x0000007fu, 0x00000000u, 0x00030047u,
    0x00000085u, 0x00000000u, 0x00030047u, 0x00000086u, 0x00000000u, 0x00030047u, 0x00000092u, 0x00000000u,
    0x00030047u, 0x000000a0u, 0x00000000u, 0x00030047u, 0x000000a2u, 0x00000000u, 0x00030047u, 0x000000a4u,
    0x00000000u, 0x00030047u, 0x000000a5u, 0x00000000u, 0x00030047u, 0x000000a7u, 0x00000000u, 0x00030047u,
    0x000000abu, 0x00000000u, 0x00030047u, 0x000000aeu, 0x00000000u, 0x00030047u, 0x000000afu, 0x00000000u,
    0x00030047u, 0x000000b1u, 0x00000000u, 0x00030047u, 0x000000b5u, 0x00000000u, 0x00030047u, 0x000000b8u,
    0x00000000u, 0x00030047u, 0x000000b9u, 0x00000000u, 0x00030047u, 0x000000bbu, 0x00000000u, 0x00030047u,
    0x000000bdu, 0x00000000u, 0x00030047u, 0x000000c0u, 0x00000000u, 0x00030047u, 0x000000c2u, 0x00000000u,
    0x00030047u, 0x000000c3u, 0x00000000u, 0x00030047u, 0x000000c6u, 0x00000000u, 0x00030047u, 0x000000c9u,
    0x00000000u, 0x00030047u, 0x000000cau, 0x00000000u, 0x00030047u, 0x000000ceu, 0x00000000u, 0x00030047u,
    0x000000d1u, 0x00000000u, 0x00030047u, 0x000000d2u, 0x00000000u, 0x00030047u, 0x000000d6u, 0x00000000u,
    0x00030047u, 0x000000d9u, 0x00000000u, 0x00030047u, 0x000000dau, 0x00000000u, 0x00030047u, 0x000000dfu,
    0x00000000u, 0x00030047u, 0x000000e2u, 0x00000000u, 0x00030047u, 0x000000e4u, 0x00000000u, 0x00030047u,
    0x000000e5u, 0x00000000u, 0x00030047u, 0x000000eau, 0x00000000u, 0x00030047u, 0x000000ecu, 0x00000000u,
    0x00030047u, 0x000000efu, 0x00000000u, 0x00030047u, 0x000000f0u, 0x00000000u, 0x00030047u, 0x000000f1u,
    0x00000000u, 0x00030047u, 0x000000f2u, 0x00000000u, 0x00030047u, 0x000000f5u, 0x00000000u, 0x00030047u,
    0x000000f7u, 0x00000000u, 0x00030047u, 0x000000f8u, 0x00000000u, 0x00030047u, 0x000000fcu, 0x00000000u,
    0x00030047u, 0x000000feu, 0x00000000u, 0x00030047u, 0x00000100u, 0x00000000u, 0x00030047u, 0x00000101u,
    0x00000000u, 0x00030047u, 0x00000102u, 0x00000000u, 0x00030047u, 0x00000103u, 0x00000000u, 0x00030047u,
    0x00000104u, 0x00000000u, 0x00030047u, 0x00000109u, 0x00000000u, 0x00030047u, 0x0000010bu, 0x00000000u,
    0x00030047u, 0x0000010eu, 0x00000000u, 0x00030047u, 0x0000010fu, 0x00000000u, 0x00030047u, 0x00000110u,
    0x00000000u, 0x00030047u, 0x00000115u, 0x00000000u, 0x00030047u, 0x00000117u, 0x00000000u, 0x00030047u,
    0x00000119u, 0x00000000u, 0x00030047u, 0x0000011au, 0x00000000u, 0x00030047u, 0x0000011du, 0x00000000u,
    0x00030047u, 0x0000011fu, 0x00000000u, 0x00030047u, 0x00000122u, 0x00000000u, 0x00030047u, 0x0000015au,
    0x00000000u, 0x00030047u, 0x0000015eu, 0x00000000u, 0x00030047u, 0x00000160u, 0x00000000u, 0x00030047u,
    0x00000161u, 0x00000000u, 0x00030047u, 0x00000165u, 0x00000000u, 0x00030047u, 0x00000166u, 0x00000000u,
    0x00030047u, 0x0000016du, 0x00000000u, 0x00030047u, 0x00000170u, 0x00000000u, 0x00030047u, 0x00000172u,
    0x00000000u, 0x00030047u, 0x00000173u, 0x00000000u, 0x00030047u, 0x00000176u, 0x00000000u, 0x00030047u,
    0x00000177u, 0x00000000u, 0x00030047u, 0x00000178u, 0x00000000u, 0x00030047u, 0x0000017au, 0x00000000u,
    0x00030047u, 0x0000017du, 0x00000000u, 0x00030047u, 0x0000017eu, 0x00000000u, 0x00030047u, 0x0000017fu,
    0x00000000u, 0x00030047u, 0x00000181u, 0x00000000u, 0x00030047u, 0x00000184u, 0x00000000u, 0x00030047u,
    0x00000188u, 0x00000000u, 0x00030047u, 0x0000018bu, 0x00000000u, 0x00030047u, 0x00000190u, 0x00000000u,
    0x00030047u, 0x00000191u, 0x00000000u, 0x00030047u, 0x00000193u, 0x00000000u, 0x00030047u, 0x00000196u,
    0x00000000u, 0x00030047u, 0x00000198u, 0x00000000u, 0x00030047u, 0x0000019bu, 0x00000000u, 0x00030047u,
    0x0000019cu, 0x00000000u, 0x00030047u, 0x0000019fu, 0x00000000u, 0x00030047u, 0x000001a1u, 0x00000000u,
    0x00040047u, 0x000001a1u, 0x0000001eu, 0x00000000u, 0x00030047u, 0x000001a4u, 0x00000000u, 0x00030047u,
    0x000001a5u, 0x00000000u, 0x00030047u, 0x000001a6u, 0x00000000u, 0x00030047u, 0x000001a7u, 0x00000000u,
    0x00030047u, 0x000001a8u, 0x00000000u, 0x00030047u, 0x000001acu, 0x00000000u, 0x00030047u, 0x000001adu,
    0x00000000u, 0x00030047u, 0x000001afu, 0x00000000u, 0x00030047u, 0x000001b0u, 0x00000000u, 0x00030047u,
    0x000001b2u, 0x00000000u, 0x00030047u, 0x000001b3u, 0x00000000u, 0x00030047u, 0x000001b4u, 0x00000000u,
    0x00030047u, 0x000001b8u, 0x00000000u, 0x00030047u, 0x000001b9u, 0x00000000u, 0x00030047u, 0x000001bbu,
    0x00000000u, 0x00030047u, 0x000001bcu, 0x00000000u, 0x00030047u, 0x000001beu, 0x00000000u, 0x00030047u,
    0x000001bfu, 0x00000000u, 0x00030047u, 0x000001c0u, 0x00000000u, 0x00030047u, 0x000001c4u, 0x00000000u,
    0x00030047u, 0x000001c5u, 0x00000000u, 0x00030047u, 0x000001c7u, 0x00000000u, 0x00030047u, 0x000001c8u,
    0x00000000u, 0x00030047u, 0x000001cau, 0x00000000u, 0x00030047u, 0x000001cbu, 0x00000000u, 0x00030047u,
    0x000001ccu, 0x00000000u, 0x00030047u, 0x000001d0u, 0x00000000u, 0x00030047u, 0x000001d1u, 0x00000000u,
    0x00030047u, 0x000001d3u, 0x00000000u, 0x00030047u, 0x000001d4u, 0x00000000u, 0x00030047u, 0x000001d6u,
    0x00000000u, 0x00030047u, 0x000001d7u, 0x00000000u, 0x00030047u, 0x000001d8u, 0x00000000u, 0x00030047u,
    0x000001dcu, 0x00000000u, 0x00030047u, 0x000001ddu, 0x00000000u, 0x00030047u, 0x000001dfu, 0x00000000u,
    0x00030047u, 0x000001e0u, 0x00000000u, 0x00030047u, 0x000001e2u, 0x00000000u, 0x00030047u, 0x000001e3u,
    0x00000000u, 0x00030047u, 0x000001e4u, 0x00000000u, 0x00030047u, 0x000001fcu, 0x00000000u, 0x00030047u,
    0x000001fdu, 0x00000000u, 0x00030047u, 0x000001feu, 0x00000000u, 0x00030047u, 0x00000202u, 0x00000000u,
    0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u,
    0x00040017u, 0x00000007u, 0x00000006u, 0x00000003u, 0x00040015u, 0x0000000du, 0x00000020u, 0x00000000u,
    0x0004002bu, 0x0000000du, 0x0000000eu, 0x00000002u, 0x0004002bu, 0x00000006u, 0x00000012u, 0x3f000000u,
    0x0004002bu, 0x0000000du, 0x00000014u, 0x00000000u, 0x0004002bu, 0x0000000du, 0x00000018u, 0x00000001u,
    0x00040015u, 0x0000001fu, 0x00000020u, 0x00000001u, 0x00040017u, 0x00000020u, 0x0000001fu, 0x00000002u,
    0x00040017u, 0x00000023u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000024u, 0x00000001u, 0x00000023u,
    0x0004003bu, 0x00000024u, 0x00000025u, 0x00000001u, 0x00040017u, 0x00000026u, 0x00000006u, 0x00000002u,
    0x00040017u, 0x0000002bu, 0x0000001fu, 0x00000004u, 0x0005001eu, 0x0000002cu, 0x0000002bu, 0x0000002bu,
    0x00000023u, 0x00040020u, 0x0000002du, 0x00000009u, 0x0000002cu, 0x0004003bu, 0x0000002du, 0x0000002eu,
    0x00000009u, 0x0004002bu, 0x0000001fu, 0x0000002fu, 0x00000000u, 0x00040020u, 0x00000030u, 0x00000009u,
    0x0000001fu, 0x0004002bu, 0x0000001fu, 0x00000040u, 0x00000001u, 0x0004002bu, 0x0000000du, 0x00000051u,
    0x00000003u, 0x00090019u, 0x00000058u, 0x00000006u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x00000001u, 0x00000000u, 0x00040020u, 0x00000059u, 0x00000000u, 0x00000058u, 0x0004003bu, 0x00000059u,
    0x0000005au, 0x00000000u, 0x0004002bu, 0x0000001fu, 0x0000005du, 0xffffffffu, 0x0005002cu, 0x00000020u,
    0x0000005eu, 0x0000002fu, 0x0000005du, 0x0005002cu, 0x00000020u, 0x00000060u, 0x0000002fu, 0x0000002fu,
    0x0005002cu, 0x00000020u, 0x00000068u, 0x0000005du, 0x0000002fu, 0x0005002cu, 0x00000020u, 0x00000078u,
    0x00000040u, 0x0000002fu, 0x0005002cu, 0x00000020u, 0x00000081u, 0x0000002fu, 0x00000040u, 0x0004002bu,
    0x00000006u, 0x0000009du, 0x3e800000u, 0x0004002bu, 0x00000006u, 0x000000c1u, 0x38d1b717u, 0x0004002bu,
    0x00000006u, 0x000000c4u, 0x00000000u, 0x0004002bu, 0x00000006u, 0x000000c5u, 0x3f800000u, 0x0004002bu,
    0x00000006u, 0x000000c7u, 0xbf000000u, 0x0004002bu, 0x00000006u, 0x000000e0u, 0x40800000u, 0x0006002cu,
    0x00000007u, 0x000000e3u, 0x000000c1u, 0x000000c1u, 0x000000c1u, 0x0004002bu, 0x00000006u, 0x000000fau,
    0xbe400000u, 0x0004002bu, 0x0000001fu, 0x00000105u, 0x00000002u, 0x00040020u, 0x00000106u, 0x00000009u,
    0x00000006u, 0x00020014u, 0x00000127u, 0x0004002bu, 0x00000006u, 0x0000012du, 0x3fc00000u, 0x0004002bu,
    0x00000006u, 0x00000132u, 0x3e0f5c29u, 0x0004002bu, 0x00000006u, 0x00000135u, 0x40200000u, 0x0004002bu,
    0x00000006u, 0x00000137u, 0x3e851eb8u, 0x0004002bu, 0x00000006u, 0x00000138u, 0x3ea3d70au, 0x0004002bu,
    0x00000006u, 0x00000141u, 0x3f8ccccdu, 0x0004002bu, 0x00000006u, 0x00000145u, 0x3f947ae1u, 0x0004002bu,
    0x00000006u, 0x00000146u, 0x3fa3d70au, 0x0004002bu, 0x00000006u, 0x0000014fu, 0x3ccccccdu, 0x0004002bu,
    0x00000006u, 0x00000153u, 0x3d6147aeu, 0x0004002bu, 0x00000006u, 0x00000154u, 0x3d3851ecu, 0x0004002bu,
    0x00000006u, 0x0000015bu, 0x40400000u, 0x0004002bu, 0x00000006u, 0x0000015cu, 0x40000000u, 0x0004002bu,
    0x00000006u, 0x00000169u, 0x3e59b3d0u, 0x0004002bu, 0x00000006u, 0x0000016au, 0x3f371759u, 0x0004002bu,
    0x00000006u, 0x0000016bu, 0x3d93dd98u, 0x0006002cu, 0x00000007u, 0x0000016cu, 0x00000169u, 0x0000016au,
    0x0000016bu, 0x0004002bu, 0x00000006u, 0x00000185u, 0x3eb33333u, 0x0004002bu, 0x00000006u, 0x00000186u,
    0xbf59999au, 0x0006002cu, 0x00000007u, 0x00000187u, 0x000000c5u, 0x00000185u, 0x00000186u, 0x0004002bu,
    0x00000006u, 0x0000018cu, 0xbf400000u, 0x0004002bu, 0x00000006u, 0x0000018du, 0x3e19999au, 0x0004002bu,
    0x00000006u, 0x0000018eu, 0x3f733333u, 0x0006002cu, 0x00000007u, 0x0000018fu, 0x0000018cu, 0x0000018du,
    0x0000018eu, 0x00040020u, 0x000001a0u, 0x00000003u, 0x00000023u, 0x0004003bu, 0x000001a0u, 0x000001a1u,
    0x00000003u, 0x0006002cu, 0x00000007u, 0x00000203u, 0x000000c5u, 0x000000c5u, 0x000000c5u, 0x0006002cu,
    0x00000007u, 0x00000204u, 0x000000c4u, 0x000000c4u, 0x000000c4u, 0x0006002cu, 0x00000007u, 0x00000205u,
    0x0000015bu, 0x0000015bu, 0x0000015bu, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u,
    0x000200f8u, 0x00000005u, 0x0004003du, 0x00000023u, 0x00000027u, 0x00000025u, 0x0007004fu, 0x00000026u,
    0x00000028u, 0x00000027u, 0x00000027u, 0x00000000u, 0x00000001u, 0x0004006eu, 0x00000020u, 0x00000029u,
    0x00000028u, 0x00060041u, 0x00000030u, 0x00000031u, 0x0000002eu, 0x0000002fu, 0x00000014u, 0x0004003du,
    0x0000001fu, 0x00000032u, 0x00000031u, 0x00050051u, 0x0000001fu, 0x00000035u, 0x00000029u, 0x00000000u,
    0x00050084u, 0x0000001fu, 0x00000036u, 0x00000032u, 0x00000035u, 0x00060041u, 0x00000030u, 0x00000037u,
    0x0000002eu, 0x0000002fu, 0x00000018u, 0x0004003du, 0x0000001fu, 0x00000038u, 0x00000037u, 0x00050051u,
    0x0000001fu, 0x0000003au, 0x00000029u, 0x00000001u, 0x00050084u, 0x0000001fu, 0x0000003bu, 0x00000038u,
    0x0000003au, 0x00050080u, 0x0000001fu, 0x0000003cu, 0x00000036u, 0x0000003bu, 0x00060041u, 0x00000030u,
    0x0000003du, 0x0000002eu, 0x0000002fu, 0x0000000eu, 0x0004003du, 0x0000001fu, 0x0000003eu, 0x0000003du,
    0x00050080u, 0x0000001fu, 0x0000003fu, 0x0000003cu, 0x0000003eu, 0x00060041u, 0x00000030u, 0x00000041u,
    0x0000002eu, 0x00000040u, 0x00000014u, 0x0004003du, 0x0000001fu, 0x00000042u, 0x00000041u, 0x00050084u,
    0x0000001fu, 0x00000045u, 0x00000042u, 0x00000035u, 0x00060041u, 0x00000030u, 0x00000046u, 0x0000002eu,
    0x00000040u, 0x00000018u, 0x0004003du, 0x0000001fu, 0x00000047u, 0x00000046u, 0x00050084u, 0x0000001fu,
    0x0000004au, 0x00000047u, 0x0000003au, 0x00050080u, 0x0000001fu, 0x0000004bu, 0x00000045u, 0x0000004au,
    0x00060041u, 0x00000030u, 0x0000004cu, 0x0000002eu, 0x00000040u, 0x0000000eu, 0x0004003du, 0x0000001fu,
    0x0000004du, 0x0000004cu, 0x00050080u, 0x0000001fu, 0x0000004eu, 0x0000004bu, 0x0000004du, 0x00050050u,
    0x00000020u, 0x0000004fu, 0x0000003fu, 0x0000004eu, 0x00060041u, 0x00000030u, 0x00000052u, 0x0000002eu,
    0x0000002fu, 0x00000051u, 0x0004003du, 0x0000001fu, 0x00000053u, 0x00000052u, 0x00060041u, 0x00000030u,
    0x00000054u, 0x0000002eu, 0x00000040u, 0x00000051u, 0x0004003du, 0x0000001fu, 0x00000055u, 0x00000054u,
    0x00050050u, 0x00000020u, 0x00000056u, 0x00000053u, 0x00000055u, 0x0004003du, 0x00000058u, 0x0000005bu,
    0x0000005au, 0x00050080u, 0x00000020u, 0x0000005fu, 0x0000004fu, 0x0000005eu, 0x0008000cu, 0x00000020u,
    0x00000062u, 0x00000001u, 0x0000002du, 0x0000005fu, 0x00000060u, 0x00000056u, 0x0007005fu, 0x00000023u,
    0x00000063u, 0x0000005bu, 0x00000062u, 0x00000002u, 0x0000002fu, 0x0008004fu, 0x00000007u, 0x00000064u,
    0x00000063u, 0x00000063u, 0x00000000u, 0x00000001u, 0x00000002u, 0x0004003du, 0x00000058u, 0x00000066u,
    0x0000005au, 0x00050080u, 0x00000020u, 0x00000069u, 0x0000004fu, 0x00000068u, 0x0008000cu, 0x00000020u,
    0x0000006bu, 0x00000001u, 0x0000002du, 0x00000069u, 0x00000060u, 0x00000056u, 0x0007005fu, 0x00000023u,
    0x0000006cu, 0x00000066u, 0x0000006bu, 0x00000002u, 0x0000002fu, 0x0008004fu, 0x00000007u, 0x0000006du,
    0x0000006cu, 0x0000006cu, 0x00000000u, 0x00000001u, 0x00000002u, 0x0004003du, 0x00000058u, 0x00000070u,
    0x0000005au, 0x0008000cu, 0x00000020u, 0x00000073u, 0x00000001u, 0x0000002du, 0x0000004fu, 0x00000060u,
    0x00000056u, 0x0007005fu, 0x00000023u, 0x00000074u, 0x00000070u, 0x00000073u, 0x00000002u, 0x0000002fu,
    0x0004003du, 0x00000058u, 0x00000076u, 0x0000005au, 0x00050080u, 0x00000020u, 0x00000079u, 0x0000004fu,
    0x00000078u, 0x0008000cu, 0x00000020u, 0x0000007bu, 0x00000001u, 0x0000002du, 0x00000079u, 0x00000060u,
    0x00000056u, 0x0007005fu, 0x00000023u, 0x0000007cu, 0x00000076u, 0x0000007bu, 0x00000002u, 0x0000002fu,
    0x0008004fu, 0x00000007u, 0x0000007du, 0x0000007cu, 0x0000007cu, 0x00000000u, 0x00000001u, 0x00000002u,
    0x0004003du, 0x00000058u, 0x0000007fu, 0x0000005au, 0x00050080u, 0x00000020u, 0x00000082u, 0x0000004fu,
    0x00000081u, 0x0008000cu, 0x00000020u, 0x00000084u, 0x00000001u, 0x0000002du, 0x00000082u, 0x00000060u,
    0x00000056u, 0x0007005fu, 0x00000023u, 0x00000085u, 0x0000007fu, 0x00000084u, 0x00000002u, 0x0000002fu,
    0x0008004fu, 0x00000007u, 0x00000086u, 0x00000085u, 0x00000085u, 0x00000000u, 0x00000001u, 0x00000002u,
    0x00050051u, 0x00000006u, 0x000001acu, 0x00000063u, 0x00000002u, 0x00050085u, 0x00000006u, 0x000001adu,
    0x000001acu, 0x00000012u, 0x00050051u, 0x00000006u, 0x000001afu, 0x00000063u, 0x00000000u, 0x00050085u,
    0x00000006u, 0x000001b0u, 0x000001afu, 0x00000012u, 0x00050051u, 0x00000006u, 0x000001b2u, 0x00000063u,
    0x00000001u, 0x00050081u, 0x00000006u, 0x000001b3u, 0x000001b0u, 0x000001b2u, 0x00050081u, 0x00000006u,
    0x000001b4u, 0x000001adu, 0x000001b3u, 0x00050051u, 0x00000006u, 0x000001b8u, 0x0000006cu, 0x00000002u,
    0x00050085u, 0x00000006u, 0x000001b9u, 0x000001b8u, 0x00000012u, 0x00050051u, 0x00000006u, 0x000001bbu,
    0x0000006cu, 0x00000000u, 0x00050085u, 0x00000006u, 0x000001bcu, 0x000001bbu, 0x00000012u, 0x00050051u,
    0x00000006u, 0x000001beu, 0x0000006cu, 0x00000001u, 0x00050081u, 0x00000006u, 0x000001bfu, 0x000001bcu,
    0x000001beu, 0x00050081u, 0x00000006u, 0x000001c0u, 0x000001b9u, 0x000001bfu, 0x0008004fu, 0x00000007u,
    0x00000092u, 0x00000074u, 0x00000074u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u, 0x00000006u,
    0x000001c4u, 0x00000074u, 0x00000002u, 0x00050085u, 0x00000006u, 0x000001c5u, 0x000001c4u, 0x00000012u,
    0x00050051u, 0x00000006u, 0x000001c7u, 0x00000074u, 0x00000000u, 0x00050085u, 0x00000006u, 0x000001c8u,
    0x000001c7u, 0x00000012u, 0x00050051u, 0x00000006u, 0x000001cau, 0x00000074u, 0x00000001u, 0x00050081u,
    0x00000006u, 0x000001cbu, 0x000001c8u, 0x000001cau, 0x00050081u, 0x00000006u, 0x000001ccu, 0x000001c5u,
    0x000001cbu, 0x00050051u, 0x00000006u, 0x000001d0u, 0x0000007cu, 0x00000002u, 0x00050085u, 0x00000006u,
    0x000001d1u, 0x000001d0u, 0x00000012u, 0x00050051u, 0x00000006u, 0x000001d3u, 0x0000007cu, 0x00000000u,
    0x00050085u, 0x00000006u, 0x000001d4u, 0x000001d3u, 0x00000012u, 0x00050051u, 0x00000006u, 0x000001d6u,
    0x0000007cu, 0x00000001u, 0x00050081u, 0x00000006u, 0x000001d7u, 0x000001d4u, 0x000001d6u, 0x00050081u,
    0x00000006u, 0x000001d8u, 0x000001d1u, 0x000001d7u, 0x00050051u, 0x00000006u, 0x000001dcu, 0x00000085u,
    0x00000002u, 0x00050085u, 0x00000006u, 0x000001ddu, 0x000001dcu, 0x00000012u, 0x00050051u, 0x00000006u,
    0x000001dfu, 0x00000085u, 0x00000000u, 0x00050085u, 0x00000006u, 0x000001e0u, 0x000001dfu, 0x00000012u,
    0x00050051u, 0x00000006u, 0x000001e2u, 0x00000085u, 0x00000001u, 0x00050081u, 0x00000006u, 0x000001e3u,
    0x000001e0u, 0x000001e2u, 0x00050081u, 0x00000006u, 0x000001e4u, 0x000001ddu, 0x000001e3u, 0x00050081u,
    0x00000006u, 0x000000a0u, 0x000001b4u, 0x000001c0u, 0x00050081u, 0x00000006u, 0x000000a2u, 0x000000a0u,
    0x000001d8u, 0x00050081u, 0x00000006u, 0x000000a4u, 0x000000a2u, 0x000001e4u, 0x00050085u, 0x00000006u,
    0x000000a5u, 0x0000009du, 0x000000a4u, 0x00050083u, 0x00000006u, 0x000000a7u, 0x000000a5u, 0x000001ccu,
    0x0007000cu, 0x00000006u, 0x000000abu, 0x00000001u, 0x00000028u, 0x000001b4u, 0x000001c0u, 0x0007000cu,
    0x00000006u, 0x000000aeu, 0x00000001u, 0x00000028u, 0x000001ccu, 0x000001d8u, 0x0007000cu, 0x00000006u,
    0x000000afu, 0x00000001u, 0x00000028u, 0x000000abu, 0x000000aeu, 0x0007000cu, 0x00000006u, 0x000000b1u,
    0x00000001u, 0x00000028u, 0x000000afu, 0x000001e4u, 0x0007000cu, 0x00000006u, 0x000000b5u, 0x00000001u,
    0x00000025u, 0x000001b4u, 0x000001c0u, 0x0007000cu, 0x00000006u, 0x000000b8u, 0x00000001u, 0x00000025u,
    0x000001ccu, 0x000001d8u, 0x0007000cu, 0x00000006u, 0x000000b9u, 0x00000001u, 0x00000025u, 0x000000b5u,
    0x000000b8u, 0x0007000cu, 0x00000006u, 0x000000bbu, 0x00000001u, 0x00000025u, 0x000000b9u, 0x000001e4u,
    0x0006000cu, 0x00000006u, 0x000000bdu, 0x00000001u, 0x00000004u, 0x000000a7u, 0x00050083u, 0x00000006u,
    0x000000c0u, 0x000000b1u, 0x000000bbu, 0x0007000cu, 0x00000006u, 0x000000c2u, 0x00000001u, 0x00000028u,
    0x000000c0u, 0x000000c1u, 0x00050088u, 0x00000006u, 0x000000c3u, 0x000000bdu, 0x000000c2u, 0x0008000cu,
    0x00000006u, 0x000000c6u, 0x00000001u, 0x0000002bu, 0x000000c3u, 0x000000c4u, 0x000000c5u, 0x00050085u,
    0x00000006u, 0x000000c9u, 0x000000c7u, 0x000000c6u, 0x00050081u, 0x00000006u, 0x000000cau, 0x000000c9u,
    0x000000c5u, 0x0007000cu, 0x00000007u, 0x000000ceu, 0x00000001u, 0x00000025u, 0x00000064u, 0x0000006du,
    0x0007000cu, 0x00000007u, 0x000000d1u, 0x00000001u, 0x00000025u, 0x0000007du, 0x00000086u, 0x0007000cu,
    0x00000007u, 0x000000d2u, 0x00000001u, 0x00000025u, 0x000000ceu, 0x000000d1u, 0x0007000cu, 0x00000007u,
    0x000000d6u, 0x00000001u, 0x00000028u, 0x00000064u, 0x0000006du, 0x0007000cu, 0x00000007u, 0x000000d9u,
    0x00000001u, 0x00000028u, 0x0000007du, 0x00000086u, 0x0007000cu, 0x00000007u, 0x000000dau, 0x00000001u,
    0x00000028u, 0x000000d6u, 0x000000d9u, 0x0007000cu, 0x00000007u, 0x000000dfu, 0x00000001u, 0x00000025u,
    0x000000d2u, 0x00000092u, 0x0005008eu, 0x00000007u, 0x000000e2u, 0x000000dau, 0x000000e0u, 0x0007000cu,
    0x00000007u, 0x000000e4u, 0x00000001u, 0x00000028u, 0x000000e2u, 0x000000e3u, 0x00050088u, 0x00000007u,
    0x000000e5u, 0x000000dfu, 0x000000e4u, 0x0007000cu, 0x00000007u, 0x000000eau, 0x00000001u, 0x00000028u,
    0x000000dau, 0x00000092u, 0x00050083u, 0x00000007u, 0x000000ecu, 0x00000203u, 0x000000eau, 0x00050083u,
    0x00000007u, 0x000000efu, 0x00000203u, 0x000000d2u, 0x0005008eu, 0x00000007u, 0x000000f0u, 0x000000efu,
    0x000000e0u, 0x0007000cu, 0x00000007u, 0x000000f1u, 0x00000001u, 0x00000028u, 0x000000f0u, 0x000000e3u,
    0x00050088u, 0x00000007u, 0x000000f2u, 0x000000ecu, 0x000000f1u, 0x0004007fu, 0x00000007u, 0x000000f5u,
    0x000000e5u, 0x0004007fu, 0x00000007u, 0x000000f7u, 0x000000f2u, 0x0007000cu, 0x00000007u, 0x000000f8u,
    0x00000001u, 0x00000028u, 0x000000f5u, 0x000000f7u, 0x00050051u, 0x00000006u, 0x000000fcu, 0x000000f8u,
    0x00000000u, 0x00050051u, 0x00000006u, 0x000000feu, 0x000000f8u, 0x00000001u, 0x00050051u, 0x00000006u,
    0x00000100u, 0x000000f8u, 0x00000002u, 0x0007000cu, 0x00000006u, 0x00000101u, 0x00000001u, 0x00000028u,
    0x000000feu, 0x00000100u, 0x0007000cu, 0x00000006u, 0x00000102u, 0x00000001u, 0x00000028u, 0x000000fcu,
    0x00000101u, 0x0007000cu, 0x00000006u, 0x00000103u, 0x00000001u, 0x00000025u, 0x00000102u, 0x000000c4u,
    0x0007000cu, 0x00000006u, 0x00000104u, 0x00000001u, 0x00000028u, 0x000000fau, 0x00000103u, 0x00060041u,
    0x00000106u, 0x00000107u, 0x0000002eu, 0x00000105u, 0x00000014u, 0x0004003du, 0x00000006u, 0x00000108u,
    0x00000107u, 0x00050085u, 0x00000006u, 0x00000109u, 0x00000104u, 0x00000108u, 0x00050085u, 0x00000006u,
    0x0000010bu, 0x00000109u, 0x000000cau, 0x00050085u, 0x00000006u, 0x0000010eu, 0x000000e0u, 0x0000010bu,
    0x00050081u, 0x00000006u, 0x0000010fu, 0x0000010eu, 0x000000c5u, 0x00050088u, 0x00000006u, 0x00000110u,
    0x000000c5u, 0x0000010fu, 0x00050081u, 0x00000007u, 0x00000115u, 0x00000064u, 0x0000006du, 0x00050081u,
    0x00000007u, 0x00000117u, 0x00000115u, 0x0000007du, 0x00050081u, 0x00000007u, 0x00000119u, 0x00000117u,
    0x00000086u, 0x0005008eu, 0x00000007u, 0x0000011au, 0x00000119u, 0x0000010bu, 0x00050081u, 0x00000007u,
    0x0000011du, 0x0000011au, 0x00000092u, 0x0005008eu, 0x00000007u, 0x0000011fu, 0x0000011du, 0x00000110u,
    0x0008000cu, 0x00000007u, 0x00000122u, 0x00000001u, 0x0000002bu, 0x0000011fu, 0x00000204u, 0x00000203u,
    0x00060041u, 0x00000106u, 0x00000124u, 0x0000002eu, 0x00000105u, 0x0000000eu, 0x0004003du, 0x00000006u,
    0x00000125u, 0x00000124u, 0x000500bau, 0x00000127u, 0x00000128u, 0x00000125u, 0x00000012u, 0x000300f7u,
    0x0000012au, 0x00000000u, 0x000400fau, 0x00000128u, 0x00000129u, 0x0000012au, 0x000200f8u, 0x00000129u,
    0x000500b8u, 0x00000127u, 0x0000012eu, 0x00000125u, 0x0000012du, 0x000300f7u, 0x00000131u, 0x00000000u,
    0x000400fau, 0x0000012eu, 0x00000130u, 0x00000133u, 0x000200f8u, 0x00000130u, 0x000200f9u, 0x00000131u,
    0x000200f8u, 0x00000133u, 0x000500b8u, 0x00000127u, 0x00000136u, 0x00000125u, 0x00000135u, 0x000600a9u,
    0x00000006u, 0x00000139u, 0x00000136u, 0x00000137u, 0x00000138u, 0x000200f9u, 0x00000131u, 0x000200f8u,
    0x00000131u, 0x000700f5u, 0x00000006u, 0x000001fcu, 0x00000132u, 0x00000130u, 0x00000139u, 0x00000133u,
    0x000300f7u, 0x00000140u, 0x00000000u, 0x000400fau, 0x0000012eu, 0x0000013fu, 0x00000142u, 0x000200f8u,
    0x0000013fu, 0x000200f9u, 0x00000140u, 0x000200f8u, 0x00000142u, 0x000500b8u, 0x00000127u, 0x00000144u,
    0x00000125u, 0x00000135u, 0x000600a9u, 0x00000006u, 0x00000147u, 0x00000144u, 0x00000145u, 0x00000146u,
    0x000200f9u, 0x00000140u, 0x000200f8u, 0x00000140u, 0x000700f5u, 0x00000006u, 0x000001fdu, 0x00000141u,
    0x0000013fu, 0x00000147u, 0x00000142u, 0x000300f7u, 0x0000014eu, 0x00000000u, 0x000400fau, 0x0000012eu,
    0x0000014du, 0x00000150u, 0x000200f8u, 0x0000014du, 0x000200f9u, 0x0000014eu, 0x000200f8u, 0x00000150u,
    0x000500b8u, 0x00000127u, 0x00000152u, 0x00000125u, 0x00000135u, 0x000600a9u, 0x00000006u, 0x00000155u,
    0x00000152u, 0x00000153u, 0x00000154u, 0x000200f9u, 0x0000014eu, 0x000200f8u, 0x0000014eu, 0x000700f5u,
    0x00000006u, 0x000001feu, 0x0000014fu, 0x0000014du, 0x00000155u, 0x00000150u, 0x00050085u, 0x00000007u,
    0x0000015au, 0x00000122u, 0x00000122u, 0x0005008eu, 0x00000007u, 0x0000015eu, 0x00000122u, 0x0000015cu,
    0x00050083u, 0x00000007u, 0x00000160u, 0x00000205u, 0x0000015eu, 0x00050085u, 0x00000007u, 0x00000161u,
    0x0000015au, 0x00000160u, 0x00060050u, 0x00000007u, 0x00000165u, 0x000001fcu, 0x000001fcu, 0x000001fcu,
    0x0008000cu, 0x00000007u, 0x00000166u, 0x00000001u, 0x0000002eu, 0x00000122u, 0x00000161u, 0x00000165u,
    0x00050094u, 0x00000006u, 0x0000016du, 0x00000166u, 0x0000016cu, 0x00050085u, 0x00000006u, 0x00000170u,
    0x000000e0u, 0x0000016du, 0x00050083u, 0x00000006u, 0x00000172u, 0x000000c5u, 0x0000016du, 0x00050085u,
    0x00000006u, 0x00000173u, 0x00000170u, 0x00000172u, 0x00050083u, 0x00000006u, 0x00000176u, 0x0000016du,
    0x00000012u, 0x0007000cu, 0x00000006u, 0x00000177u, 0x00000001u, 0x00000028u, 0x00000176u, 0x000000c4u,
    0x00050085u, 0x00000006u, 0x00000178u, 0x00000177u, 0x0000015cu, 0x00050085u, 0x00000006u, 0x0000017au,
    0x00000178u, 0x00000173u, 0x00050083u, 0x00000006u, 0x0000017du, 0x00000012u, 0x0000016du, 0x0007000cu,
    0x00000006u, 0x0000017eu, 0x00000001u, 0x00000028u, 0x0000017du, 0x000000c4u, 0x00050085u, 0x00000006u,
    0x0000017fu, 0x0000017eu, 0x0000015cu, 0x00050085u, 0x00000006u, 0x00000181u, 0x0000017fu, 0x00000173u,
    0x00050085u, 0x00000006u, 0x00000184u, 0x0000017au, 0x000001feu, 0x0005008eu, 0x00000007u, 0x00000188u,
    0x00000187u, 0x00000184u, 0x00050085u, 0x00000006u, 0x0000018bu, 0x00000181u, 0x000001feu, 0x0005008eu,
    0x00000007u, 0x00000190u, 0x0000018fu, 0x0000018bu, 0x00050081u, 0x00000007u, 0x00000191u, 0x00000188u,
    0x00000190u, 0x00050081u, 0x00000007u, 0x00000193u, 0x00000166u, 0x00000191u, 0x00050094u, 0x00000006u,
    0x00000196u, 0x00000193u, 0x0000016cu, 0x00060050u, 0x00000007u, 0x00000198u, 0x00000196u, 0x00000196u,
    0x00000196u, 0x00060050u, 0x00000007u, 0x0000019bu, 0x000001fdu, 0x000001fdu, 0x000001fdu, 0x0008000cu,
    0x00000007u, 0x0000019cu, 0x00000001u, 0x0000002eu, 0x00000198u, 0x00000193u, 0x0000019bu, 0x0008000cu,
    0x00000007u, 0x0000019fu, 0x00000001u, 0x0000002bu, 0x0000019cu, 0x00000204u, 0x00000203u, 0x000200f9u,
    0x0000012au, 0x000200f8u, 0x0000012au, 0x000700f5u, 0x00000007u, 0x00000202u, 0x00000122u, 0x00000005u,
    0x0000019fu, 0x0000014eu, 0x00050051u, 0x00000006u, 0x000001a4u, 0x00000074u, 0x00000003u, 0x00050051u,
    0x00000006u, 0x000001a5u, 0x00000202u, 0x00000000u, 0x00050051u, 0x00000006u, 0x000001a6u, 0x00000202u,
    0x00000001u, 0x00050051u, 0x00000006u, 0x000001a7u, 0x00000202u, 0x00000002u, 0x00070050u, 0x00000023u,
    0x000001a8u, 0x000001a5u, 0x000001a6u, 0x000001a7u, 0x000001a4u, 0x0003003eu, 0x000001a1u, 0x000001a8u,
    0x000100fdu, 0x00010038u,
};
static const uint32_t se64_ahb_fsr_bilin_fs_spv[1210] = {
    0x07230203u, 0x00010000u, 0x000d000bu, 0x0000013eu, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000du, 0x00000121u, 0x00030010u,
    0x00000004u, 0x00000007u, 0x00040047u, 0x0000000du, 0x0000000bu, 0x0000000fu, 0x00030047u, 0x00000014u,
    0x00000002u, 0x00050048u, 0x00000014u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00050048u, 0x00000014u,
    0x00000001u, 0x00000023u, 0x00000010u, 0x00050048u, 0x00000014u, 0x00000002u, 0x00000023u, 0x00000020u,
    0x00030047u, 0x00000062u, 0x00000000u, 0x00040047u, 0x00000062u, 0x00000021u, 0x00000000u, 0x00040047u,
    0x00000062u, 0x00000022u, 0x00000000u, 0x00030047u, 0x00000063u, 0x00000000u, 0x00030047u, 0x00000069u,
    0x00000000u, 0x00030047u, 0x0000006bu, 0x00000000u, 0x00030047u, 0x00000071u, 0x00000000u, 0x00030047u,
    0x00000073u, 0x00000000u, 0x00030047u, 0x00000079u, 0x00000000u, 0x00030047u, 0x0000007bu, 0x00000000u,
    0x00030047u, 0x00000081u, 0x00000000u, 0x00030047u, 0x00000087u, 0x00000000u, 0x00030047u, 0x00000088u,
    0x00000000u, 0x00030047u, 0x00000089u, 0x00000000u, 0x00030047u, 0x0000008fu, 0x00000000u, 0x00030047u,
    0x00000091u, 0x00000000u, 0x00030047u, 0x00000092u, 0x00000000u, 0x00030047u, 0x00000093u, 0x00000000u,
    0x00030047u, 0x000000a1u, 0x00000000u, 0x00030047u, 0x000000d1u, 0x00000000u, 0x00030047u, 0x000000d5u,
    0x00000000u, 0x00030047u, 0x000000d7u, 0x00000000u, 0x00030047u, 0x000000d8u, 0x00000000u, 0x00030047u,
    0x000000dcu, 0x00000000u, 0x00030047u, 0x000000ddu, 0x00000000u, 0x00030047u, 0x000000e4u, 0x00000000u,
    0x00030047u, 0x000000e8u, 0x00000000u, 0x00030047u, 0x000000ebu, 0x00000000u, 0x00030047u, 0x000000ecu,
    0x00000000u, 0x00030047u, 0x000000efu, 0x00000000u, 0x00030047u, 0x000000f1u, 0x00000000u, 0x00030047u,
    0x000000f2u, 0x00000000u, 0x00030047u, 0x000000f4u, 0x00000000u, 0x00030047u, 0x000000f7u, 0x00000000u,
    0x00030047u, 0x000000f8u, 0x00000000u, 0x00030047u, 0x000000f9u, 0x00000000u, 0x00030047u, 0x000000fbu,
    0x00000000u, 0x00030047u, 0x000000feu, 0x00000000u, 0x00030047u, 0x00000102u, 0x00000000u, 0x00030047u,
    0x00000105u, 0x00000000u, 0x00030047u, 0x0000010au, 0x00000000u, 0x00030047u, 0x0000010bu, 0x00000000u,
    0x00030047u, 0x0000010du, 0x00000000u, 0x00030047u, 0x00000110u, 0x00000000u, 0x00030047u, 0x00000112u,
    0x00000000u, 0x00030047u, 0x00000115u, 0x00000000u, 0x00030047u, 0x00000116u, 0x00000000u, 0x00030047u,
    0x00000119u, 0x00000000u, 0x00030047u, 0x00000121u, 0x00000000u, 0x00040047u, 0x00000121u, 0x0000001eu,
    0x00000000u, 0x00030047u, 0x0000012bu, 0x00000000u, 0x00030047u, 0x0000012du, 0x00000000u, 0x00030047u,
    0x0000012fu, 0x00000000u, 0x00030047u, 0x00000130u, 0x00000000u, 0x00030047u, 0x00000131u, 0x00000000u,
    0x00030047u, 0x00000132u, 0x00000000u, 0x00030047u, 0x00000139u, 0x00000000u, 0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u, 0x00000001u, 0x00040017u,
    0x00000007u, 0x00000006u, 0x00000002u, 0x00030016u, 0x0000000au, 0x00000020u, 0x00040017u, 0x0000000bu,
    0x0000000au, 0x00000004u, 0x00040020u, 0x0000000cu, 0x00000001u, 0x0000000bu, 0x0004003bu, 0x0000000cu,
    0x0000000du, 0x00000001u, 0x00040017u, 0x0000000eu, 0x0000000au, 0x00000002u, 0x00040017u, 0x00000013u,
    0x00000006u, 0x00000004u, 0x0005001eu, 0x00000014u, 0x00000013u, 0x00000013u, 0x0000000bu, 0x00040020u,
    0x00000015u, 0x00000009u, 0x00000014u, 0x0004003bu, 0x00000015u, 0x00000016u, 0x00000009u, 0x0004002bu,
    0x00000006u, 0x00000017u, 0x00000000u, 0x00040015u, 0x00000018u, 0x00000020u, 0x00000000u, 0x0004002bu,
    0x00000018u, 0x00000019u, 0x00000000u, 0x00040020u, 0x0000001au, 0x00000009u, 0x00000006u, 0x0004002bu,
    0x00000018u, 0x00000021u, 0x00000001u, 0x0004002bu, 0x00000018u, 0x00000028u, 0x00000002u, 0x0004002bu,
    0x00000006u, 0x0000002cu, 0x00000001u, 0x0004002bu, 0x00000018u, 0x0000003du, 0x00000003u, 0x0004002bu,
    0x0000000au, 0x00000049u, 0x3f000000u, 0x0004002bu, 0x00000006u, 0x0000004cu, 0x00000002u, 0x00040020u,
    0x0000004du, 0x00000009u, 0x0000000bu, 0x00090019u, 0x00000060u, 0x0000000au, 0x00000001u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00040020u, 0x00000061u, 0x00000000u, 0x00000060u,
    0x0004003bu, 0x00000061u, 0x00000062u, 0x00000000u, 0x0005002cu, 0x00000007u, 0x00000065u, 0x00000017u,
    0x00000017u, 0x0005002cu, 0x00000007u, 0x0000006du, 0x0000002cu, 0x00000017u, 0x0005002cu, 0x00000007u,
    0x00000075u, 0x00000017u, 0x0000002cu, 0x0005002cu, 0x00000007u, 0x0000007du, 0x0000002cu, 0x0000002cu,
    0x00040020u, 0x00000095u, 0x00000009u, 0x0000000au, 0x00020014u, 0x00000099u, 0x00040017u, 0x0000009du,
    0x0000000au, 0x00000003u, 0x0004002bu, 0x0000000au, 0x000000a4u, 0x3fc00000u, 0x0004002bu, 0x0000000au,
    0x000000a9u, 0x3e0f5c29u, 0x0004002bu, 0x0000000au, 0x000000acu, 0x40200000u, 0x0004002bu, 0x0000000au,
    0x000000aeu, 0x3e851eb8u, 0x0004002bu, 0x0000000au, 0x000000afu, 0x3ea3d70au, 0x0004002bu, 0x0000000au,
    0x000000b8u, 0x3f8ccccdu, 0x0004002bu, 0x0000000au, 0x000000bcu, 0x3f947ae1u, 0x0004002bu, 0x0000000au,
    0x000000bdu, 0x3fa3d70au, 0x0004002bu, 0x0000000au, 0x000000c6u, 0x3ccccccdu, 0x0004002bu, 0x0000000au,
    0x000000cau, 0x3d6147aeu, 0x0004002bu, 0x0000000au, 0x000000cbu, 0x3d3851ecu, 0x0004002bu, 0x0000000au,
    0x000000d2u, 0x40400000u, 0x0004002bu, 0x0000000au, 0x000000d3u, 0x40000000u, 0x0004002bu, 0x0000000au,
    0x000000e0u, 0x3e59b3d0u, 0x0004002bu, 0x0000000au, 0x000000e1u, 0x3f371759u, 0x0004002bu, 0x0000000au,
    0x000000e2u, 0x3d93dd98u, 0x0006002cu, 0x0000009du, 0x000000e3u, 0x000000e0u, 0x000000e1u, 0x000000e2u,
    0x0004002bu, 0x0000000au, 0x000000e6u, 0x40800000u, 0x0004002bu, 0x0000000au, 0x000000e9u, 0x3f800000u,
    0x0004002bu, 0x0000000au, 0x000000f0u, 0x00000000u, 0x0004002bu, 0x0000000au, 0x000000ffu, 0x3eb33333u,
    0x0004002bu, 0x0000000au, 0x00000100u, 0xbf59999au, 0x0006002cu, 0x0000009du, 0x00000101u, 0x000000e9u,
    0x000000ffu, 0x00000100u, 0x0004002bu, 0x0000000au, 0x00000106u, 0xbf400000u, 0x0004002bu, 0x0000000au,
    0x00000107u, 0x3e19999au, 0x0004002bu, 0x0000000au, 0x00000108u, 0x3f733333u, 0x0006002cu, 0x0000009du,
    0x00000109u, 0x00000106u, 0x00000107u, 0x00000108u, 0x00040020u, 0x00000120u, 0x00000003u, 0x0000000bu,
    0x0004003bu, 0x00000120u, 0x00000121u, 0x00000003u, 0x0005002cu, 0x0000000eu, 0x0000013au, 0x00000049u,
    0x00000049u, 0x0006002cu, 0x0000009du, 0x0000013bu, 0x000000d2u, 0x000000d2u, 0x000000d2u, 0x0006002cu,
    0x0000009du, 0x0000013cu, 0x000000f0u, 0x000000f0u, 0x000000f0u, 0x0006002cu, 0x0000009du, 0x0000013du,
    0x000000e9u, 0x000000e9u, 0x000000e9u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u,
    0x000200f8u, 0x00000005u, 0x0004003du, 0x0000000bu, 0x0000000fu, 0x0000000du, 0x0007004fu, 0x0000000eu,
    0x00000010u, 0x0000000fu, 0x0000000fu, 0x00000000u, 0x00000001u, 0x0004006eu, 0x00000007u, 0x00000011u,
    0x00000010u, 0x00060041u, 0x0000001au, 0x0000001bu, 0x00000016u, 0x00000017u, 0x00000019u, 0x0004003du,
    0x00000006u, 0x0000001cu, 0x0000001bu, 0x00050051u, 0x00000006u, 0x0000001fu, 0x00000011u, 0x00000000u,
    0x00050084u, 0x00000006u, 0x00000020u, 0x0000001cu, 0x0000001fu, 0x00060041u, 0x0000001au, 0x00000022u,
    0x00000016u, 0x00000017u, 0x00000021u, 0x0004003du, 0x00000006u, 0x00000023u, 0x00000022u, 0x00050051u,
    0x00000006u, 0x00000025u, 0x00000011u, 0x00000001u, 0x00050084u, 0x00000006u, 0x00000026u, 0x00000023u,
    0x00000025u, 0x00050080u, 0x00000006u, 0x00000027u, 0x00000020u, 0x00000026u, 0x00060041u, 0x0000001au,
    0x00000029u, 0x00000016u, 0x00000017u, 0x00000028u, 0x0004003du, 0x00000006u, 0x0000002au, 0x00000029u,
    0x00050080u, 0x00000006u, 0x0000002bu, 0x00000027u, 0x0000002au, 0x00060041u, 0x0000001au, 0x0000002du,
    0x00000016u, 0x0000002cu, 0x00000019u, 0x0004003du, 0x00000006u, 0x0000002eu, 0x0000002du, 0x00050084u,
    0x00000006u, 0x00000031u, 0x0000002eu, 0x0000001fu, 0x00060041u, 0x0000001au, 0x00000032u, 0x00000016u,
    0x0000002cu, 0x00000021u, 0x0004003du, 0x00000006u, 0x00000033u, 0x00000032u, 0x00050084u, 0x00000006u,
    0x00000036u, 0x00000033u, 0x00000025u, 0x00050080u, 0x00000006u, 0x00000037u, 0x00000031u, 0x00000036u,
    0x00060041u, 0x0000001au, 0x00000038u, 0x00000016u, 0x0000002cu, 0x00000028u, 0x0004003du, 0x00000006u,
    0x00000039u, 0x00000038u, 0x00050080u, 0x00000006u, 0x0000003au, 0x00000037u, 0x00000039u, 0x00050050u,
    0x00000007u, 0x0000003bu, 0x0000002bu, 0x0000003au, 0x00060041u, 0x0000001au, 0x0000003eu, 0x00000016u,
    0x00000017u, 0x0000003du, 0x0004003du, 0x00000006u, 0x0000003fu, 0x0000003eu, 0x00060041u, 0x0000001au,
    0x00000040u, 0x00000016u, 0x0000002cu, 0x0000003du, 0x0004003du, 0x00000006u, 0x00000041u, 0x00000040u,
    0x00050050u, 0x00000007u, 0x00000042u, 0x0000003fu, 0x00000041u, 0x0004006fu, 0x0000000eu, 0x00000046u,
    0x0000003bu, 0x00050081u, 0x0000000eu, 0x0000004bu, 0x00000046u, 0x0000013au, 0x00050041u, 0x0000004du,
    0x0000004eu, 0x00000016u, 0x0000004cu, 0x0004003du, 0x0000000bu, 0x0000004fu, 0x0000004eu, 0x0007004fu,
    0x0000000eu, 0x00000050u, 0x0000004fu, 0x0000004fu, 0x00000000u, 0x00000001u, 0x00050085u, 0x0000000eu,
    0x00000051u, 0x0000004bu, 0x00000050u, 0x00050083u, 0x0000000eu, 0x00000053u, 0x00000051u, 0x0000013au,
    0x0006000cu, 0x0000000eu, 0x00000056u, 0x00000001u, 0x00000008u, 0x00000053u, 0x0004006eu, 0x00000007u,
    0x00000059u, 0x00000056u, 0x00050083u, 0x0000000eu, 0x0000005du, 0x00000053u, 0x00000056u, 0x0004003du,
    0x00000060u, 0x00000063u, 0x00000062u, 0x0008000cu, 0x00000007u, 0x00000068u, 0x00000001u, 0x0000002du,
    0x00000059u, 0x00000065u, 0x00000042u, 0x0007005fu, 0x0000000bu, 0x00000069u, 0x00000063u, 0x00000068u,
    0x00000002u, 0x00000017u, 0x0004003du, 0x00000060u, 0x0000006bu, 0x00000062u, 0x00050080u, 0x00000007u,
    0x0000006eu, 0x00000059u, 0x0000006du, 0x0008000cu, 0x00000007u, 0x00000070u, 0x00000001u, 0x0000002du,
    0x0000006eu, 0x00000065u, 0x00000042u, 0x0007005fu, 0x0000000bu, 0x00000071u, 0x0000006bu, 0x00000070u,
    0x00000002u, 0x00000017u, 0x0004003du, 0x00000060u, 0x00000073u, 0x00000062u, 0x00050080u, 0x00000007u,
    0x00000076u, 0x00000059u, 0x00000075u, 0x0008000cu, 0x00000007u, 0x00000078u, 0x00000001u, 0x0000002du,
    0x00000076u, 0x00000065u, 0x00000042u, 0x0007005fu, 0x0000000bu, 0x00000079u, 0x00000073u, 0x00000078u,
    0x00000002u, 0x00000017u, 0x0004003du, 0x00000060u, 0x0000007bu, 0x00000062u, 0x00050080u, 0x00000007u,
    0x0000007eu, 0x00000059u, 0x0000007du, 0x0008000cu, 0x00000007u, 0x00000080u, 0x00000001u, 0x0000002du,
    0x0000007eu, 0x00000065u, 0x00000042u, 0x0007005fu, 0x0000000bu, 0x00000081u, 0x0000007bu, 0x00000080u,
    0x00000002u, 0x00000017u, 0x00050051u, 0x0000000au, 0x00000087u, 0x0000005du, 0x00000000u, 0x00070050u,
    0x0000000bu, 0x00000088u, 0x00000087u, 0x00000087u, 0x00000087u, 0x00000087u, 0x0008000cu, 0x0000000bu,
    0x00000089u, 0x00000001u, 0x0000002eu, 0x00000069u, 0x00000071u, 0x00000088u, 0x0008000cu, 0x0000000bu,
    0x0000008fu, 0x00000001u, 0x0000002eu, 0x00000079u, 0x00000081u, 0x00000088u, 0x00050051u, 0x0000000au,
    0x00000091u, 0x0000005du, 0x00000001u, 0x00070050u, 0x0000000bu, 0x00000092u, 0x00000091u, 0x00000091u,
    0x00000091u, 0x00000091u, 0x0008000cu, 0x0000000bu, 0x00000093u, 0x00000001u, 0x0000002eu, 0x00000089u,
    0x0000008fu, 0x00000092u, 0x00060041u, 0x00000095u, 0x00000096u, 0x00000016u, 0x0000004cu, 0x00000028u,
    0x0004003du, 0x0000000au, 0x00000097u, 0x00000096u, 0x000500bau, 0x00000099u, 0x0000009au, 0x00000097u,
    0x00000049u, 0x000300f7u, 0x0000009cu, 0x00000000u, 0x000400fau, 0x0000009au, 0x0000009bu, 0x0000009cu,
    0x000200f8u, 0x0000009bu, 0x0008004fu, 0x0000009du, 0x000000a1u, 0x00000093u, 0x00000093u, 0x00000000u,
    0x00000001u, 0x00000002u, 0x000500b8u, 0x00000099u, 0x000000a5u, 0x00000097u, 0x000000a4u, 0x000300f7u,
    0x000000a8u, 0x00000000u, 0x000400fau, 0x000000a5u, 0x000000a7u, 0x000000aau, 0x000200f8u, 0x000000a7u,
    0x000200f9u, 0x000000a8u, 0x000200f8u, 0x000000aau, 0x000500b8u, 0x00000099u, 0x000000adu, 0x00000097u,
    0x000000acu, 0x000600a9u, 0x0000000au, 0x000000b0u, 0x000000adu, 0x000000aeu, 0x000000afu, 0x000200f9u,
    0x000000a8u, 0x000200f8u, 0x000000a8u, 0x000700f5u, 0x0000000au, 0x00000130u, 0x000000a9u, 0x000000a7u,
    0x000000b0u, 0x000000aau, 0x000300f7u, 0x000000b7u, 0x00000000u, 0x000400fau, 0x000000a5u, 0x000000b6u,
    0x000000b9u, 0x000200f8u, 0x000000b6u, 0x000200f9u, 0x000000b7u, 0x000200f8u, 0x000000b9u, 0x000500b8u,
    0x00000099u, 0x000000bbu, 0x00000097u, 0x000000acu, 0x000600a9u, 0x0000000au, 0x000000beu, 0x000000bbu,
    0x000000bcu, 0x000000bdu, 0x000200f9u, 0x000000b7u, 0x000200f8u, 0x000000b7u, 0x000700f5u, 0x0000000au,
    0x00000131u, 0x000000b8u, 0x000000b6u, 0x000000beu, 0x000000b9u, 0x000300f7u, 0x000000c5u, 0x00000000u,
    0x000400fau, 0x000000a5u, 0x000000c4u, 0x000000c7u, 0x000200f8u, 0x000000c4u, 0x000200f9u, 0x000000c5u,
    0x000200f8u, 0x000000c7u, 0x000500b8u, 0x00000099u, 0x000000c9u, 0x00000097u, 0x000000acu, 0x000600a9u,
    0x0000000au, 0x000000ccu, 0x000000c9u, 0x000000cau, 0x000000cbu, 0x000200f9u, 0x000000c5u, 0x000200f8u,
    0x000000c5u, 0x000700f5u, 0x0000000au, 0x00000132u, 0x000000c6u, 0x000000c4u, 0x000000ccu, 0x000000c7u,
    0x00050085u, 0x0000009du, 0x000000d1u, 0x000000a1u, 0x000000a1u, 0x0005008eu, 0x0000009du, 0x000000d5u,
    0x000000a1u, 0x000000d3u, 0x00050083u, 0x0000009du, 0x000000d7u, 0x0000013bu, 0x000000d5u, 0x00050085u,
    0x0000009du, 0x000000d8u, 0x000000d1u, 0x000000d7u, 0x00060050u, 0x0000009du, 0x000000dcu, 0x00000130u,
    0x00000130u, 0x00000130u, 0x0008000cu, 0x0000009du, 0x000000ddu, 0x00000001u, 0x0000002eu, 0x000000a1u,
    0x000000d8u, 0x000000dcu, 0x00050094u, 0x0000000au, 0x000000e4u, 0x000000ddu, 0x000000e3u, 0x00050085u,
    0x0000000au, 0x000000e8u, 0x000000e6u, 0x000000e4u, 0x00050083u, 0x0000000au, 0x000000ebu, 0x000000e9u,
    0x000000e4u, 0x00050085u, 0x0000000au, 0x000000ecu, 0x000000e8u, 0x000000ebu, 0x00050083u, 0x0000000au,
    0x000000efu, 0x000000e4u, 0x00000049u, 0x0007000cu, 0x0000000au, 0x000000f1u, 0x00000001u, 0x00000028u,
    0x000000efu, 0x000000f0u, 0x00050085u, 0x0000000au, 0x000000f2u, 0x000000f1u, 0x000000d3u, 0x00050085u,
    0x0000000au, 0x000000f4u, 0x000000f2u, 0x000000ecu, 0x00050083u, 0x0000000au, 0x000000f7u, 0x00000049u,
    0x000000e4u, 0x0007000cu, 0x0000000au, 0x000000f8u, 0x00000001u, 0x00000028u, 0x000000f7u, 0x000000f0u,
    0x00050085u, 0x0000000au, 0x000000f9u, 0x000000f8u, 0x000000d3u, 0x00050085u, 0x0000000au, 0x000000fbu,
    0x000000f9u, 0x000000ecu, 0x00050085u, 0x0000000au, 0x000000feu, 0x000000f4u, 0x00000132u, 0x0005008eu,
    0x0000009du, 0x00000102u, 0x00000101u, 0x000000feu, 0x00050085u, 0x0000000au, 0x00000105u, 0x000000fbu,
    0x00000132u, 0x0005008eu, 0x0000009du, 0x0000010au, 0x00000109u, 0x00000105u, 0x00050081u, 0x0000009du,
    0x0000010bu, 0x00000102u, 0x0000010au, 0x00050081u, 0x0000009du, 0x0000010du, 0x000000ddu, 0x0000010bu,
    0x00050094u, 0x0000000au, 0x00000110u, 0x0000010du, 0x000000e3u, 0x00060050u, 0x0000009du, 0x00000112u,
    0x00000110u, 0x00000110u, 0x00000110u, 0x00060050u, 0x0000009du, 0x00000115u, 0x00000131u, 0x00000131u,
    0x00000131u, 0x0008000cu, 0x0000009du, 0x00000116u, 0x00000001u, 0x0000002eu, 0x00000112u, 0x0000010du,
    0x00000115u, 0x0008000cu, 0x0000009du, 0x00000119u, 0x00000001u, 0x0000002bu, 0x00000116u, 0x0000013cu,
    0x0000013du, 0x00050051u, 0x0000000au, 0x0000011bu, 0x00000119u, 0x00000000u, 0x00060052u, 0x0000000bu,
    0x0000012bu, 0x0000011bu, 0x00000093u, 0x00000000u, 0x00050051u, 0x0000000au, 0x0000011du, 0x00000119u,
    0x00000001u, 0x00060052u, 0x0000000bu, 0x0000012du, 0x0000011du, 0x0000012bu, 0x00000001u, 0x00050051u,
    0x0000000au, 0x0000011fu, 0x00000119u, 0x00000002u, 0x00060052u, 0x0000000bu, 0x0000012fu, 0x0000011fu,
    0x0000012du, 0x00000002u, 0x000200f9u, 0x0000009cu, 0x000200f8u, 0x0000009cu, 0x000700f5u, 0x0000000bu,
    0x00000139u, 0x00000093u, 0x00000005u, 0x0000012fu, 0x000000c5u, 0x0003003eu, 0x00000121u, 0x00000139u,
    0x000100fdu, 0x00010038u,
};

#define SE64_AHB_FSR_PC_BYTES 48u

typedef struct { uint64_t size, alignment; uint32_t memoryTypeBits; } Se64VkMemReqs;
_Static_assert(sizeof(Se64VkMemReqs) == 24 && offsetof(Se64VkMemReqs, memoryTypeBits) == 16, "VkMemoryRequirements ABI");
typedef void (*Se64VkGetImgMemReqsFn)(uint64_t, uint64_t, Se64VkMemReqs*);

typedef struct {
    int32_t rot_a[4];
    int32_t rot_b[4];
    float   param[4];
} Se64AhbFsrPc;
_Static_assert(sizeof(Se64AhbFsrPc) == SE64_AHB_FSR_PC_BYTES, "Se64AhbFsrPc ABI");

typedef struct {
    int active;
    uint32_t fsr_mode; /* 0 = bilinear, 1 = EASU+RCAS, 2 = EASU-only */
    uint32_t rot;      /* 0, 90, 270 */
    float sharp_stops, sharp_scale;
    uint32_t src_w, src_h, land_w, land_h, dst_w, dst_h;
    uint32_t sample_layout;
    Se64AhbFsrPc pc_pass1, pc_pass2;
    unsigned nslots;
    Se64VkCreate4Fn vkCreateImageView, vkCreateShaderModule, vkCreateDescriptorSetLayout, vkCreateDescriptorPool,
        vkCreatePipelineLayout, vkCreateRenderPass, vkCreateFramebuffer;
    Se64VkDestroy2Fn vkDestroyImageView, vkDestroyShaderModule, vkDestroyDescriptorSetLayout, vkDestroyDescriptorPool,
        vkDestroyPipelineLayout, vkDestroyRenderPass, vkDestroyFramebuffer, vkDestroyPipeline;
    Se64VkAllocDsetsFn vkAllocateDescriptorSets;
    Se64VkUpdateDsetsFn vkUpdateDescriptorSets;
    Se64VkCreatePipesFn vkCreateGraphicsPipelines;
    Se64VkCmdBeginRpFn vkCmdBeginRenderPass;
    Se64VkCmd1Fn vkCmdEndRenderPass;
    Se64VkCmdBindPipeFn vkCmdBindPipeline;
    Se64VkCmdBindDsetsFn vkCmdBindDescriptorSets;
    Se64VkCmdPushFn vkCmdPushConstants;
    Se64VkCmdDrawFn vkCmdDraw;
    Se64VkCmdBarrierFn vkCmdPipelineBarrier;
    Se64VkImageCreateFn vkCreateImage;
    Se64VkDestroy2Fn vkDestroyImage;
    Se64VkGetImgMemReqsFn vkGetImageMemoryRequirements;
    Se64VkMemAllocFn vkAllocateMemory;
    Se64VkDestroy2Fn vkFreeMemory;
    Se64VkBindMemFn vkBindImageMemory;
    uint64_t src_view, vs, fs_pass1, fs_pass2, dsl, dpool, dset_src, dset_mid, playout;
    uint64_t mid_image, mid_mem, mid_view, rp_mid, fb_mid, pipe_pass1;
    uint64_t rp_dst, pipe_dst;
    uint64_t dst_view[SE64_PRESENT_AHB_SLOTS], fb_dst[SE64_PRESENT_AHB_SLOTS];
} Se64AhbFsr;

/* Pure C exp2(-stops) for stops in [0.0, 2.0] (no libm dependency, < 1e-7 err). */
static float se64_ahb_fsr_exp2_neg(float stops) {
    float scale = 1.0f, t, e;
    if (stops <= 0.0f) return 1.0f;
    if (stops >= 2.0f) return 0.25f;
    if (stops >= 1.0f) { stops -= 1.0f; scale = 0.5f; }
    t = -stops * 0.6931471805599453f;
    e = 1.0f + t * (1.0f + t * (0.5f + t * (0.16666667f + t * (0.041666668f +
        t * (0.008333334f + t * (0.0013888889f + t * 0.00019841270f))))));
    return scale * e;
}

/* Parse SE64_PRESENT_AHB_FSR_SHARP: unset/empty -> 0.2f default; non-negative
 * decimal clamped to [0.0f, 2.0f]. Returns 1 on valid/default, 0 on malformed
 * (sets default 0.2f either way). */
static int se64_ahb_fsr_parse_sharp(const char* s, float* out_stops) {
    float v = 0.0f, frac = 0.1f;
    int seen_digit = 0;
    if (out_stops) *out_stops = 0.2f;
    if (!s || !*s) return 1;
    while (*s >= '0' && *s <= '9') {
        v = v * 10.0f + (float)(*s++ - '0');
        seen_digit = 1;
        if (v > 100.0f) v = 100.0f;
    }
    if (!seen_digit) return 0;
    if (*s == '.') {
        int frac_digits = 0;
        ++s;
        while (*s >= '0' && *s <= '9') {
            v += (float)(*s++ - '0') * frac;
            frac *= 0.1f;
            ++frac_digits;
        }
        if (!frac_digits) return 0;
    }
    if (*s) return 0;
    if (v < 0.0f) v = 0.0f;
    if (v > 2.0f) v = 2.0f;
    if (out_stops) *out_stops = v;
    return 1;
}

/* Pure affine rotation mapping: dst pixel (dx,dy) -> landscape pixel (px,py)
 * in [0..land_w-1] x [0..land_h-1]. Matches se64_ahb_rot_params exactly for
 * rot 90/270 and identity for rot 0. */
static int se64_ahb_fsr_rot_coeffs(uint32_t rot, uint32_t land_w, uint32_t land_h,
                                   uint32_t* dst_w, uint32_t* dst_h, int32_t rot_a[4], int32_t rot_b[4]) {
    memset(rot_a, 0, 4 * sizeof rot_a[0]);
    memset(rot_b, 0, 4 * sizeof rot_b[0]);
    if (!land_w || !land_h || land_w > 16384u || land_h > 16384u) return -1;
    if (rot == 0u) {
        rot_a[0] = 1; rot_a[1] = 0; rot_a[2] = 0;
        rot_b[0] = 0; rot_b[1] = 1; rot_b[2] = 0;
        *dst_w = land_w;
        *dst_h = land_h;
    } else if (rot == 90u) {
        rot_a[0] = 0;  rot_a[1] = 1; rot_a[2] = 0;
        rot_b[0] = -1; rot_b[1] = 0; rot_b[2] = (int32_t)land_h - 1;
        *dst_w = land_h;
        *dst_h = land_w;
    } else if (rot == 270u) {
        rot_a[0] = 0; rot_a[1] = -1; rot_a[2] = (int32_t)land_w - 1;
        rot_b[0] = 1; rot_b[1] = 0;  rot_b[2] = 0;
        *dst_w = land_h;
        *dst_h = land_w;
    } else {
        return -1;
    }
    return 0;
}

#define SE64_AHB_FSR_RESOLVE(field, name) \
    do { fsr->field = (__typeof__(fsr->field))gdpa(dev, name); if (!fsr->field) { fprintf(stderr, "se64_present_ahb fsr_resolve_failed %s\n", name); return -1; } } while (0)
static int se64_ahb_fsr_resolve(Se64AhbFsr* fsr, Se64VkProcAddrFn gdpa, uint64_t dev) {
    if (!gdpa) return -1;
    SE64_AHB_FSR_RESOLVE(vkCreateImageView, "vkCreateImageView");
    SE64_AHB_FSR_RESOLVE(vkDestroyImageView, "vkDestroyImageView");
    SE64_AHB_FSR_RESOLVE(vkCreateShaderModule, "vkCreateShaderModule");
    SE64_AHB_FSR_RESOLVE(vkDestroyShaderModule, "vkDestroyShaderModule");
    SE64_AHB_FSR_RESOLVE(vkCreateDescriptorSetLayout, "vkCreateDescriptorSetLayout");
    SE64_AHB_FSR_RESOLVE(vkDestroyDescriptorSetLayout, "vkDestroyDescriptorSetLayout");
    SE64_AHB_FSR_RESOLVE(vkCreateDescriptorPool, "vkCreateDescriptorPool");
    SE64_AHB_FSR_RESOLVE(vkDestroyDescriptorPool, "vkDestroyDescriptorPool");
    SE64_AHB_FSR_RESOLVE(vkAllocateDescriptorSets, "vkAllocateDescriptorSets");
    SE64_AHB_FSR_RESOLVE(vkUpdateDescriptorSets, "vkUpdateDescriptorSets");
    SE64_AHB_FSR_RESOLVE(vkCreatePipelineLayout, "vkCreatePipelineLayout");
    SE64_AHB_FSR_RESOLVE(vkDestroyPipelineLayout, "vkDestroyPipelineLayout");
    SE64_AHB_FSR_RESOLVE(vkCreateRenderPass, "vkCreateRenderPass");
    SE64_AHB_FSR_RESOLVE(vkDestroyRenderPass, "vkDestroyRenderPass");
    SE64_AHB_FSR_RESOLVE(vkCreateFramebuffer, "vkCreateFramebuffer");
    SE64_AHB_FSR_RESOLVE(vkDestroyFramebuffer, "vkDestroyFramebuffer");
    SE64_AHB_FSR_RESOLVE(vkCreateGraphicsPipelines, "vkCreateGraphicsPipelines");
    SE64_AHB_FSR_RESOLVE(vkDestroyPipeline, "vkDestroyPipeline");
    SE64_AHB_FSR_RESOLVE(vkCmdBeginRenderPass, "vkCmdBeginRenderPass");
    SE64_AHB_FSR_RESOLVE(vkCmdEndRenderPass, "vkCmdEndRenderPass");
    SE64_AHB_FSR_RESOLVE(vkCmdBindPipeline, "vkCmdBindPipeline");
    SE64_AHB_FSR_RESOLVE(vkCmdBindDescriptorSets, "vkCmdBindDescriptorSets");
    SE64_AHB_FSR_RESOLVE(vkCmdPushConstants, "vkCmdPushConstants");
    SE64_AHB_FSR_RESOLVE(vkCmdDraw, "vkCmdDraw");
    SE64_AHB_FSR_RESOLVE(vkCmdPipelineBarrier, "vkCmdPipelineBarrier");
    SE64_AHB_FSR_RESOLVE(vkCreateImage, "vkCreateImage");
    SE64_AHB_FSR_RESOLVE(vkDestroyImage, "vkDestroyImage");
    SE64_AHB_FSR_RESOLVE(vkGetImageMemoryRequirements, "vkGetImageMemoryRequirements");
    SE64_AHB_FSR_RESOLVE(vkAllocateMemory, "vkAllocateMemory");
    SE64_AHB_FSR_RESOLVE(vkFreeMemory, "vkFreeMemory");
    SE64_AHB_FSR_RESOLVE(vkBindImageMemory, "vkBindImageMemory");
    return 0;
}
#undef SE64_AHB_FSR_RESOLVE

static void se64_ahb_fsr_destroy(Se64AhbFsr* fsr, uint64_t dev) {
    unsigned i;
    for (i = 0; i < SE64_PRESENT_AHB_SLOTS; ++i) {
        if (fsr->fb_dst[i]) { fsr->vkDestroyFramebuffer(dev, fsr->fb_dst[i], NULL); fsr->fb_dst[i] = 0; }
        if (fsr->dst_view[i]) { fsr->vkDestroyImageView(dev, fsr->dst_view[i], NULL); fsr->dst_view[i] = 0; }
    }
    if (fsr->pipe_dst) { fsr->vkDestroyPipeline(dev, fsr->pipe_dst, NULL); fsr->pipe_dst = 0; }
    if (fsr->pipe_pass1) { fsr->vkDestroyPipeline(dev, fsr->pipe_pass1, NULL); fsr->pipe_pass1 = 0; }
    if (fsr->fb_mid) { fsr->vkDestroyFramebuffer(dev, fsr->fb_mid, NULL); fsr->fb_mid = 0; }
    if (fsr->rp_dst) { fsr->vkDestroyRenderPass(dev, fsr->rp_dst, NULL); fsr->rp_dst = 0; }
    if (fsr->rp_mid) { fsr->vkDestroyRenderPass(dev, fsr->rp_mid, NULL); fsr->rp_mid = 0; }
    if (fsr->playout) { fsr->vkDestroyPipelineLayout(dev, fsr->playout, NULL); fsr->playout = 0; }
    if (fsr->dpool) { fsr->vkDestroyDescriptorPool(dev, fsr->dpool, NULL); fsr->dpool = 0; fsr->dset_src = fsr->dset_mid = 0; }
    if (fsr->dsl) { fsr->vkDestroyDescriptorSetLayout(dev, fsr->dsl, NULL); fsr->dsl = 0; }
    if (fsr->fs_pass2) { fsr->vkDestroyShaderModule(dev, fsr->fs_pass2, NULL); fsr->fs_pass2 = 0; }
    if (fsr->fs_pass1) { fsr->vkDestroyShaderModule(dev, fsr->fs_pass1, NULL); fsr->fs_pass1 = 0; }
    if (fsr->vs) { fsr->vkDestroyShaderModule(dev, fsr->vs, NULL); fsr->vs = 0; }
    if (fsr->mid_view) { fsr->vkDestroyImageView(dev, fsr->mid_view, NULL); fsr->mid_view = 0; }
    if (fsr->mid_image) { fsr->vkDestroyImage(dev, fsr->mid_image, NULL); fsr->mid_image = 0; }
    if (fsr->mid_mem) { fsr->vkFreeMemory(dev, fsr->mid_mem, NULL); fsr->mid_mem = 0; }
    if (fsr->src_view) { fsr->vkDestroyImageView(dev, fsr->src_view, NULL); fsr->src_view = 0; }
    fsr->active = 0;
}

static uint64_t se64_ahb_fsr_view(Se64AhbFsr* fsr, uint64_t dev, uint64_t image) {
    Se64VkImageViewInfo vi;
    uint64_t v = 0;
    memset(&vi, 0, sizeof vi);
    vi.sType = SE64_AHB_VK_ST_IMAGE_VIEW;
    vi.image = image;
    vi.viewType = SE64_AHB_VK_IMAGE_VIEW_2D;
    vi.format = SE64_AHB_VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange.aspectMask = SE64_AHB_VK_ASPECT_COLOR;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    if (fsr->vkCreateImageView(dev, &vi, NULL, &v) != SE64_AHB_VK_SUCCESS) return 0;
    return v;
}

static uint64_t se64_ahb_fsr_make_pipe(Se64AhbFsr* fsr, uint64_t dev, uint64_t fs_mod, uint64_t rp, uint32_t w, uint32_t h) {
    Se64VkPipeStage st[2];
    Se64VkPipeVertexInput vin;
    Se64VkPipeInputAssembly ia;
    Se64VkViewport vp;
    Se64VkRect2D sc;
    Se64VkPipeViewport vps;
    Se64VkPipeRaster rs;
    Se64VkPipeMultisample ms;
    Se64VkBlendAttach ba;
    Se64VkPipeBlend bs;
    Se64VkGraphicsPipeInfo gp;
    uint64_t pipe = 0;
    memset(st, 0, sizeof st);
    st[0].sType = st[1].sType = SE64_AHB_VK_ST_PIPE_STAGE;
    st[0].stage = SE64_AHB_VK_SHADER_VERTEX;   st[0].module = fsr->vs;   st[0].pName = "main";
    st[1].stage = SE64_AHB_VK_SHADER_FRAGMENT; st[1].module = fs_mod;    st[1].pName = "main";
    memset(&vin, 0, sizeof vin); vin.sType = SE64_AHB_VK_ST_PIPE_VERTEX_INPUT;
    memset(&ia, 0, sizeof ia);   ia.sType = SE64_AHB_VK_ST_PIPE_INPUT_ASSEMBLY; ia.topology = 3;
    vp.x = 0.0f; vp.y = 0.0f; vp.width = (float)w; vp.height = (float)h; vp.minDepth = 0.0f; vp.maxDepth = 1.0f;
    sc.x = 0; sc.y = 0; sc.width = w; sc.height = h;
    memset(&vps, 0, sizeof vps); vps.sType = SE64_AHB_VK_ST_PIPE_VIEWPORT; vps.viewportCount = 1; vps.pViewports = &vp; vps.scissorCount = 1; vps.pScissors = &sc;
    memset(&rs, 0, sizeof rs);   rs.sType = SE64_AHB_VK_ST_PIPE_RASTER; rs.lineWidth = 1.0f;
    memset(&ms, 0, sizeof ms);   ms.sType = SE64_AHB_VK_ST_PIPE_MULTISAMPLE; ms.rasterizationSamples = 1;
    memset(&ba, 0, sizeof ba);   ba.colorWriteMask = 0xFu;
    memset(&bs, 0, sizeof bs);   bs.sType = SE64_AHB_VK_ST_PIPE_BLEND; bs.attachmentCount = 1; bs.pAttachments = &ba;
    memset(&gp, 0, sizeof gp);
    gp.sType = SE64_AHB_VK_ST_GRAPHICS_PIPE;
    gp.stageCount = 2; gp.pStages = st;
    gp.pVertexInputState = &vin; gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vps; gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms; gp.pColorBlendState = &bs;
    gp.layout = fsr->playout; gp.renderPass = rp; gp.basePipelineIndex = -1;
    if (fsr->vkCreateGraphicsPipelines(dev, 0, 1, &gp, NULL, &pipe) != SE64_AHB_VK_SUCCESS) return 0;
    return pipe;
}

static int se64_ahb_fsr_setup(Se64AhbFsr* fsr, uint64_t dev, uint64_t physdev, Se64VkGetMemPropsFn get_mem_props,
                              uint32_t fsr_mode, uint32_t rot, float sharp_stops,
                              uint64_t src_image, uint32_t src_w, uint32_t src_h, uint32_t src_layout,
                              uint32_t land_w, uint32_t land_h,
                              const uint64_t* dst_images, unsigned nslots, const char** why) {
    unsigned i;
    int two_pass = (fsr_mode == SE64_PRESENT_AHB_FSR_EASU_RCAS);
    uint32_t tmp_w = 0, tmp_h = 0;
    *why = "params";
    if (nslots > SE64_PRESENT_AHB_SLOTS || fsr_mode > SE64_PRESENT_AHB_FSR_EASU_ONLY) return -1;
    if (!src_w || !src_h || src_w > 16384u || src_h > 16384u) return -1;
    if (land_w < src_w || land_h < src_h || land_w > 16384u || land_h > 16384u) return -1;
    if (sharp_stops < 0.0f) sharp_stops = 0.0f;
    if (sharp_stops > 2.0f) sharp_stops = 2.0f;
    if (se64_ahb_fsr_rot_coeffs(rot, land_w, land_h, &fsr->dst_w, &fsr->dst_h, fsr->pc_pass2.rot_a, fsr->pc_pass2.rot_b) != 0)
        return -1;
    se64_ahb_fsr_destroy(fsr, dev);

    fsr->fsr_mode = fsr_mode;
    fsr->rot = rot;
    fsr->sharp_stops = sharp_stops;
    fsr->sharp_scale = se64_ahb_fsr_exp2_neg(sharp_stops);
    fsr->src_w = src_w;
    fsr->src_h = src_h;
    fsr->land_w = land_w;
    fsr->land_h = land_h;
    fsr->nslots = nslots;
    fsr->sample_layout = src_layout == SE64_AHB_VK_IMAGE_LAYOUT_GENERAL ? SE64_AHB_VK_IMAGE_LAYOUT_GENERAL : SE64_AHB_VK_IMAGE_LAYOUT_SHADER_READ_ONLY;

    memset(&fsr->pc_pass1, 0, sizeof fsr->pc_pass1);
    memset(fsr->pc_pass2.param, 0, sizeof fsr->pc_pass2.param);
    if (two_pass) {
        if (se64_ahb_fsr_rot_coeffs(0u, land_w, land_h, &tmp_w, &tmp_h, fsr->pc_pass1.rot_a, fsr->pc_pass1.rot_b) != 0)
            return -1;
        fsr->pc_pass1.rot_a[3] = (int32_t)src_w - 1;
        fsr->pc_pass1.rot_b[3] = (int32_t)src_h - 1;
        fsr->pc_pass1.param[0] = (float)src_w / (float)land_w;
        fsr->pc_pass1.param[1] = (float)src_h / (float)land_h;
        fsr->pc_pass2.rot_a[3] = (int32_t)land_w - 1;
        fsr->pc_pass2.rot_b[3] = (int32_t)land_h - 1;
        fsr->pc_pass2.param[0] = fsr->sharp_scale;
    } else {
        fsr->pc_pass2.rot_a[3] = (int32_t)src_w - 1;
        fsr->pc_pass2.rot_b[3] = (int32_t)src_h - 1;
        fsr->pc_pass2.param[0] = (float)src_w / (float)land_w;
        fsr->pc_pass2.param[1] = (float)src_h / (float)land_h;
    }

    *why = "src_view";
    if (!(fsr->src_view = se64_ahb_fsr_view(fsr, dev, src_image))) goto fail;

    if (two_pass) {
        Se64VkImageCreateInfo ci;
        Se64VkMemReqs mr;
        Se64VkMemProps mp;
        Se64VkMemAlloc ai;
        uint32_t type = 0xFFFFFFFFu;
        memset(&ci, 0, sizeof ci);
        ci.sType = SE64_AHB_VK_ST_IMAGE_CREATE;
        ci.imageType = SE64_AHB_VK_IMAGE_TYPE_2D;
        ci.format = SE64_AHB_VK_FORMAT_R8G8B8A8_UNORM;
        ci.extent.width = land_w;
        ci.extent.height = land_h;
        ci.extent.depth = 1;
        ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = 1;
        ci.tiling = SE64_AHB_VK_IMAGE_TILING_OPTIMAL;
        ci.usage = SE64_AHB_VK_IMAGE_USAGE_COLOR_ATTACHMENT | SE64_AHB_VK_IMAGE_USAGE_SAMPLED;
        *why = "mid_image";
        if (fsr->vkCreateImage(dev, &ci, NULL, &fsr->mid_image) != SE64_AHB_VK_SUCCESS) goto fail;
        memset(&mr, 0, sizeof mr);
        fsr->vkGetImageMemoryRequirements(dev, fsr->mid_image, &mr);
        if (!mr.size || !mr.memoryTypeBits) goto fail;
        if (get_mem_props && physdev) {
            memset(&mp, 0, sizeof mp);
            ((void (*)(uint64_t, Se64VkMemProps*))get_mem_props)(physdev, &mp);
            for (i = 0; i < 32u && i < mp.memoryTypeCount; ++i)
                if ((mr.memoryTypeBits >> i) & 1u) {
                    type = i;
                    if (mp.memoryTypes[i].propertyFlags & SE64_AHB_VK_MEM_DEVICE_LOCAL) break;
                }
        }
        if (type == 0xFFFFFFFFu) {
            for (i = 0; i < 32u; ++i)
                if ((mr.memoryTypeBits >> i) & 1u) { type = i; break; }
        }
        if (type == 0xFFFFFFFFu) { *why = "mid_mem_type"; goto fail; }
        memset(&ai, 0, sizeof ai);
        ai.sType = SE64_AHB_VK_ST_MEM_ALLOC;
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex = type;
        *why = "mid_mem";
        if (fsr->vkAllocateMemory(dev, &ai, NULL, &fsr->mid_mem) != SE64_AHB_VK_SUCCESS) goto fail;
        *why = "mid_bind";
        if (fsr->vkBindImageMemory(dev, fsr->mid_image, fsr->mid_mem, 0) != SE64_AHB_VK_SUCCESS) goto fail;
        *why = "mid_view";
        if (!(fsr->mid_view = se64_ahb_fsr_view(fsr, dev, fsr->mid_image))) goto fail;
    }

    {
        Se64VkShaderModuleInfo sm;
        memset(&sm, 0, sizeof sm);
        sm.sType = SE64_AHB_VK_ST_SHADER_MODULE;
        sm.codeSize = sizeof se64_ahb_rot_vs_spv;
        sm.pCode = se64_ahb_rot_vs_spv;
        *why = "vs";
        if (fsr->vkCreateShaderModule(dev, &sm, NULL, &fsr->vs) != SE64_AHB_VK_SUCCESS) goto fail;
        if (two_pass) {
            sm.codeSize = sizeof se64_ahb_fsr_easu_fs_spv;
            sm.pCode = se64_ahb_fsr_easu_fs_spv;
            *why = "fs_easu";
            if (fsr->vkCreateShaderModule(dev, &sm, NULL, &fsr->fs_pass1) != SE64_AHB_VK_SUCCESS) goto fail;
            sm.codeSize = sizeof se64_ahb_fsr_rcas_fs_spv;
            sm.pCode = se64_ahb_fsr_rcas_fs_spv;
            *why = "fs_rcas";
            if (fsr->vkCreateShaderModule(dev, &sm, NULL, &fsr->fs_pass2) != SE64_AHB_VK_SUCCESS) goto fail;
        } else if (fsr_mode == SE64_PRESENT_AHB_FSR_EASU_ONLY) {
            sm.codeSize = sizeof se64_ahb_fsr_easu_fs_spv;
            sm.pCode = se64_ahb_fsr_easu_fs_spv;
            *why = "fs_easu";
            if (fsr->vkCreateShaderModule(dev, &sm, NULL, &fsr->fs_pass2) != SE64_AHB_VK_SUCCESS) goto fail;
        } else {
            sm.codeSize = sizeof se64_ahb_fsr_bilin_fs_spv;
            sm.pCode = se64_ahb_fsr_bilin_fs_spv;
            *why = "fs_bilin";
            if (fsr->vkCreateShaderModule(dev, &sm, NULL, &fsr->fs_pass2) != SE64_AHB_VK_SUCCESS) goto fail;
        }
    }

    {
        Se64VkDslBinding b;
        Se64VkDslInfo dl;
        Se64VkPoolSize ps;
        Se64VkDpoolInfo dp;
        Se64VkDsetAlloc da;
        uint64_t layouts[2];
        uint64_t sets[2] = { 0, 0 };
        Se64VkDescImageInfo ii[2];
        Se64VkWriteDset w[2];
        Se64VkPushRange pr;
        Se64VkPipeLayoutInfo pl;
        uint32_t nsets = two_pass ? 2u : 1u;

        memset(&b, 0, sizeof b);
        b.binding = 0; b.descriptorType = SE64_AHB_VK_DESC_SAMPLED_IMAGE; b.descriptorCount = 1; b.stageFlags = SE64_AHB_VK_SHADER_FRAGMENT;
        memset(&dl, 0, sizeof dl);
        dl.sType = SE64_AHB_VK_ST_DSL; dl.bindingCount = 1; dl.pBindings = &b;
        *why = "dsl";
        if (fsr->vkCreateDescriptorSetLayout(dev, &dl, NULL, &fsr->dsl) != SE64_AHB_VK_SUCCESS) goto fail;
        ps.type = SE64_AHB_VK_DESC_SAMPLED_IMAGE;
        ps.descriptorCount = nsets;
        memset(&dp, 0, sizeof dp);
        dp.sType = SE64_AHB_VK_ST_DPOOL; dp.maxSets = nsets; dp.poolSizeCount = 1; dp.pPoolSizes = &ps;
        *why = "dpool";
        if (fsr->vkCreateDescriptorPool(dev, &dp, NULL, &fsr->dpool) != SE64_AHB_VK_SUCCESS) goto fail;
        layouts[0] = fsr->dsl; layouts[1] = fsr->dsl;
        memset(&da, 0, sizeof da);
        da.sType = SE64_AHB_VK_ST_DSET_ALLOC; da.descriptorPool = fsr->dpool; da.descriptorSetCount = nsets; da.pSetLayouts = layouts;
        *why = "dset";
        if (fsr->vkAllocateDescriptorSets(dev, &da, sets) != SE64_AHB_VK_SUCCESS) goto fail;
        fsr->dset_src = sets[0];
        fsr->dset_mid = two_pass ? sets[1] : 0;

        memset(ii, 0, sizeof ii);
        memset(w, 0, sizeof w);
        ii[0].imageView = fsr->src_view;
        ii[0].imageLayout = fsr->sample_layout;
        w[0].sType = SE64_AHB_VK_ST_WRITE_DSET; w[0].dstSet = fsr->dset_src; w[0].descriptorCount = 1;
        w[0].descriptorType = SE64_AHB_VK_DESC_SAMPLED_IMAGE; w[0].pImageInfo = &ii[0];
        if (two_pass) {
            ii[1].imageView = fsr->mid_view;
            ii[1].imageLayout = SE64_AHB_VK_IMAGE_LAYOUT_SHADER_READ_ONLY;
            w[1].sType = SE64_AHB_VK_ST_WRITE_DSET; w[1].dstSet = fsr->dset_mid; w[1].descriptorCount = 1;
            w[1].descriptorType = SE64_AHB_VK_DESC_SAMPLED_IMAGE; w[1].pImageInfo = &ii[1];
        }
        fsr->vkUpdateDescriptorSets(dev, nsets, w, 0, NULL);

        pr.stageFlags = SE64_AHB_VK_SHADER_FRAGMENT; pr.offset = 0; pr.size = SE64_AHB_FSR_PC_BYTES;
        memset(&pl, 0, sizeof pl);
        pl.sType = SE64_AHB_VK_ST_PIPE_LAYOUT; pl.setLayoutCount = 1; pl.pSetLayouts = &fsr->dsl;
        pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pr;
        *why = "playout";
        if (fsr->vkCreatePipelineLayout(dev, &pl, NULL, &fsr->playout) != SE64_AHB_VK_SUCCESS) goto fail;
    }

    if (two_pass) {
        Se64VkAttachDesc ad;
        Se64VkAttachRef ar;
        Se64VkSubpassDesc sd;
        Se64VkSubpassDep deps[2];
        Se64VkRenderPassInfo rp;
        Se64VkFramebufferInfo fi;
        memset(&ad, 0, sizeof ad);
        ad.format = SE64_AHB_VK_FORMAT_R8G8B8A8_UNORM; ad.samples = 1;
        ad.loadOp = 2; ad.storeOp = 0; ad.stencilLoadOp = 2; ad.stencilStoreOp = 1;
        ad.initialLayout = 0; /* UNDEFINED */
        ad.finalLayout = SE64_AHB_VK_IMAGE_LAYOUT_SHADER_READ_ONLY;
        ar.attachment = 0; ar.layout = SE64_AHB_VK_IMAGE_LAYOUT_COLOR_ATTACHMENT;
        memset(&sd, 0, sizeof sd);
        sd.colorAttachmentCount = 1; sd.pColorAttachments = &ar;
        memset(deps, 0, sizeof deps);
        deps[0].srcSubpass = SE64_AHB_VK_SUBPASS_EXTERNAL; deps[0].dstSubpass = 0;
        deps[0].srcStageMask = SE64_AHB_VK_STAGE_FRAGMENT_SHADER;
        deps[0].dstStageMask = SE64_AHB_VK_STAGE_COLOR_ATTACHMENT_OUTPUT;
        deps[0].srcAccessMask = SE64_AHB_VK_ACCESS_SHADER_READ;
        deps[0].dstAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE;
        deps[1].srcSubpass = 0; deps[1].dstSubpass = SE64_AHB_VK_SUBPASS_EXTERNAL;
        deps[1].srcStageMask = SE64_AHB_VK_STAGE_COLOR_ATTACHMENT_OUTPUT;
        deps[1].dstStageMask = SE64_AHB_VK_STAGE_FRAGMENT_SHADER;
        deps[1].srcAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE;
        deps[1].dstAccessMask = SE64_AHB_VK_ACCESS_SHADER_READ;
        memset(&rp, 0, sizeof rp);
        rp.sType = SE64_AHB_VK_ST_RENDER_PASS; rp.attachmentCount = 1; rp.pAttachments = &ad;
        rp.subpassCount = 1; rp.pSubpasses = &sd; rp.dependencyCount = 2; rp.pDependencies = deps;
        *why = "rp_mid";
        if (fsr->vkCreateRenderPass(dev, &rp, NULL, &fsr->rp_mid) != SE64_AHB_VK_SUCCESS) goto fail;
        memset(&fi, 0, sizeof fi);
        fi.sType = SE64_AHB_VK_ST_FRAMEBUFFER; fi.renderPass = fsr->rp_mid; fi.attachmentCount = 1;
        fi.pAttachments = &fsr->mid_view; fi.width = land_w; fi.height = land_h; fi.layers = 1;
        *why = "fb_mid";
        if (fsr->vkCreateFramebuffer(dev, &fi, NULL, &fsr->fb_mid) != SE64_AHB_VK_SUCCESS) goto fail;
        *why = "pipe_easu";
        if (!(fsr->pipe_pass1 = se64_ahb_fsr_make_pipe(fsr, dev, fsr->fs_pass1, fsr->rp_mid, land_w, land_h))) goto fail;
    }

    {
        Se64VkAttachDesc ad;
        Se64VkAttachRef ar;
        Se64VkSubpassDesc sd;
        Se64VkSubpassDep dep;
        Se64VkRenderPassInfo rp;
        memset(&ad, 0, sizeof ad);
        ad.format = SE64_AHB_VK_FORMAT_R8G8B8A8_UNORM; ad.samples = 1;
        ad.loadOp = 2; ad.storeOp = 0; ad.stencilLoadOp = 2; ad.stencilStoreOp = 1;
        ad.initialLayout = 0;
        ad.finalLayout = SE64_AHB_VK_IMAGE_LAYOUT_GENERAL;
        ar.attachment = 0; ar.layout = SE64_AHB_VK_IMAGE_LAYOUT_COLOR_ATTACHMENT;
        memset(&sd, 0, sizeof sd);
        sd.colorAttachmentCount = 1; sd.pColorAttachments = &ar;
        memset(&dep, 0, sizeof dep);
        dep.srcSubpass = SE64_AHB_VK_SUBPASS_EXTERNAL; dep.dstSubpass = 0;
        dep.srcStageMask = SE64_AHB_VK_STAGE_COLOR_ATTACHMENT_OUTPUT | SE64_AHB_VK_STAGE_TRANSFER;
        dep.dstStageMask = SE64_AHB_VK_STAGE_COLOR_ATTACHMENT_OUTPUT;
        dep.srcAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_TRANSFER_WRITE;
        dep.dstAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_READ;
        memset(&rp, 0, sizeof rp);
        rp.sType = SE64_AHB_VK_ST_RENDER_PASS; rp.attachmentCount = 1; rp.pAttachments = &ad;
        rp.subpassCount = 1; rp.pSubpasses = &sd; rp.dependencyCount = 1; rp.pDependencies = &dep;
        *why = "rp_dst";
        if (fsr->vkCreateRenderPass(dev, &rp, NULL, &fsr->rp_dst) != SE64_AHB_VK_SUCCESS) goto fail;
        *why = "pipe_dst";
        if (!(fsr->pipe_dst = se64_ahb_fsr_make_pipe(fsr, dev, fsr->fs_pass2, fsr->rp_dst, fsr->dst_w, fsr->dst_h))) goto fail;
    }

    for (i = 0; i < nslots; ++i) {
        Se64VkFramebufferInfo fi;
        *why = "dst_view";
        if (!(fsr->dst_view[i] = se64_ahb_fsr_view(fsr, dev, dst_images[i]))) goto fail;
        memset(&fi, 0, sizeof fi);
        fi.sType = SE64_AHB_VK_ST_FRAMEBUFFER; fi.renderPass = fsr->rp_dst; fi.attachmentCount = 1;
        fi.pAttachments = &fsr->dst_view[i]; fi.width = fsr->dst_w; fi.height = fsr->dst_h; fi.layers = 1;
        *why = "fb_dst";
        if (fsr->vkCreateFramebuffer(dev, &fi, NULL, &fsr->fb_dst[i]) != SE64_AHB_VK_SUCCESS) goto fail;
    }
    fsr->active = 1;
    *why = "ok";
    return 0;
fail:
    se64_ahb_fsr_destroy(fsr, dev);
    return -1;
}

static void se64_ahb_fsr_record(Se64AhbFsr* fsr, uint64_t cmd, unsigned slot, uint64_t src_image, uint32_t src_layout) {
    Se64VkImageBarrierWire ib;
    Se64VkRenderPassBegin rb;
    memset(&ib, 0, sizeof ib);
    ib.sType = SE64_AHB_VK_ST_IMAGE_BARRIER;
    ib.srcAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_TRANSFER_WRITE;
    ib.dstAccessMask = SE64_AHB_VK_ACCESS_SHADER_READ;
    ib.oldLayout = src_layout;
    ib.newLayout = fsr->sample_layout;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = SE64_AHB_VK_QUEUE_FAMILY_IGNORED;
    ib.image = src_image;
    ib.subresourceRange.aspectMask = SE64_AHB_VK_ASPECT_COLOR;
    ib.subresourceRange.levelCount = 1;
    ib.subresourceRange.layerCount = 1;
    fsr->vkCmdPipelineBarrier(cmd, SE64_AHB_VK_STAGE_ALL_COMMANDS, SE64_AHB_VK_STAGE_FRAGMENT_SHADER, 0, 0, NULL, 0, NULL, 1, &ib);

    if (fsr->fsr_mode == SE64_PRESENT_AHB_FSR_EASU_RCAS) {
        fsr->pc_pass1.param[2] = 0.0f; /* color grade runs ONCE on final output pass */
        memset(&rb, 0, sizeof rb);
        rb.sType = SE64_AHB_VK_ST_RENDER_PASS_BEGIN;
        rb.renderPass = fsr->rp_mid;
        rb.framebuffer = fsr->fb_mid;
        rb.renderArea.width = fsr->land_w;
        rb.renderArea.height = fsr->land_h;
        fsr->vkCmdBeginRenderPass(cmd, &rb, 0);
        fsr->vkCmdBindPipeline(cmd, 0, fsr->pipe_pass1);
        fsr->vkCmdBindDescriptorSets(cmd, 0, fsr->playout, 0, 1, &fsr->dset_src, 0, NULL);
        fsr->vkCmdPushConstants(cmd, fsr->playout, SE64_AHB_VK_SHADER_FRAGMENT, 0, SE64_AHB_FSR_PC_BYTES, &fsr->pc_pass1);
        fsr->vkCmdDraw(cmd, 3, 1, 0, 0);
        fsr->vkCmdEndRenderPass(cmd);
    }

    fsr->pc_pass2.param[2] = (float)se64_perf_ctl_read_color_grade();
    memset(&rb, 0, sizeof rb);
    rb.sType = SE64_AHB_VK_ST_RENDER_PASS_BEGIN;
    rb.renderPass = fsr->rp_dst;
    rb.framebuffer = fsr->fb_dst[slot];
    rb.renderArea.width = fsr->dst_w;
    rb.renderArea.height = fsr->dst_h;
    fsr->vkCmdBeginRenderPass(cmd, &rb, 0);
    fsr->vkCmdBindPipeline(cmd, 0, fsr->pipe_dst);
    {
        uint64_t dset = (fsr->fsr_mode == SE64_PRESENT_AHB_FSR_EASU_RCAS) ? fsr->dset_mid : fsr->dset_src;
        fsr->vkCmdBindDescriptorSets(cmd, 0, fsr->playout, 0, 1, &dset, 0, NULL);
    }
    fsr->vkCmdPushConstants(cmd, fsr->playout, SE64_AHB_VK_SHADER_FRAGMENT, 0, SE64_AHB_FSR_PC_BYTES, &fsr->pc_pass2);
    fsr->vkCmdDraw(cmd, 3, 1, 0, 0);
    fsr->vkCmdEndRenderPass(cmd);

    if (src_layout != fsr->sample_layout) {
        ib.srcAccessMask = SE64_AHB_VK_ACCESS_SHADER_READ;
        ib.dstAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_SHADER_READ | SE64_AHB_VK_ACCESS_TRANSFER_WRITE;
        ib.oldLayout = fsr->sample_layout;
        ib.newLayout = src_layout;
        fsr->vkCmdPipelineBarrier(cmd, SE64_AHB_VK_STAGE_FRAGMENT_SHADER, SE64_AHB_VK_STAGE_ALL_COMMANDS, 0, 0, NULL, 0, NULL, 1, &ib);
    }
}
/* ---- end fsr1 ------------------------------------------------------------- */

typedef struct { uint32_t width, height, mip_levels, array_size, format, sample_count, sample_quality, usage, bind_flags, cpu_access_flags, misc_flags; } Se64AhbTexDesc;

typedef struct {
    pthread_mutex_t mutex;
    pthread_t worker;
    int worker_started;
    int sock;             /* driver end of the socketpair; -1 = disarmed */
    int kick[2];          /* self-pipe: Present thread kicks the worker */
    int armed;            /* CONFIG acked + AHB images imported */
    int failed;           /* permanent: hook off, shm fallback */
    int display_active;   /* app consumer active (MODE) */
    int want_shm, shm_current; /* desired/applied SE64_FRAME_SHM state */
    uint32_t width, height;
    char shm_path[512];
    int shm_saved;
    Se64AhbObj *device, *context, *swapchain;
    Se64AhbObj* interop;  /* IDXGIVkInteropDevice1 wrapper (own reference) */
    /* resolved Vulkan state (immutable after arm) */
    void* vklib;
    uint64_t vkinstance, vkphysdev, vkdevice, vkqueue;
    uint32_t queue_family;
    Se64VkAhbPropsFn vkGetAndroidHardwareBufferPropertiesANDROID;
    Se64VkMemAllocFn vkAllocateMemory;
    Se64VkDestroy2Fn vkFreeMemory;
    Se64VkImageCreateFn vkCreateImage;
    Se64VkDestroy2Fn vkDestroyImage;
    Se64VkSemCreateFn vkCreateSemaphore;
    Se64VkDestroy2Fn vkDestroySemaphore;
    Se64VkSemGetFdFn vkGetSemaphoreFdKHR;
    Se64VkImportSemFdFn vkImportSemaphoreFdKHR;
    Se64VkCmdPoolFn vkCreateCommandPool;
    Se64VkDestroy2Fn vkDestroyCommandPool;
    Se64VkCmdBufAllocFn vkAllocateCommandBuffers;
    Se64VkQueueSubmitFn vkQueueSubmit;
    Se64VkResultFn1u64 vkQueueWaitIdle;
    Se64VkResultFn1u64u32 vkResetCommandBuffer;
    Se64VkResultFn1u64 vkEndCommandBuffer;
    int (*vkBeginCommandBuffer)(uint64_t, const Se64VkCmdBufBegin*);
    Se64VkCmdBarrierFn vkCmdPipelineBarrier;
    Se64VkCmdCopyImageFn vkCmdCopyImage;
    Se64VkBindMemFn vkBindImageMemory;
    Se64VkGetMemPropsFn vkGetPhysicalDeviceMemoryProperties;
    uint64_t backbuffer_image;  /* DXVK backbuffer VkImage (TRANSFER_SRC usage) */
    uint32_t backbuffer_layout; /* DXVK default layout of the backbuffer (restored after every copy) */
    /* per-slot GPU state */
    AHardwareBuffer* ahb[SE64_PRESENT_AHB_SLOTS];
    uint64_t image[SE64_PRESENT_AHB_SLOTS];
    uint64_t memory[SE64_PRESENT_AHB_SLOTS];
    uint64_t acquire_sem[SE64_PRESENT_AHB_SLOTS];
    int acquire_valid[SE64_PRESENT_AHB_SLOTS]; /* acquire_sem holds a temporary payload */
    int release_fd[SE64_PRESENT_AHB_SLOTS];    /* app release fd, not yet imported */
    uint64_t pool;
    uint64_t cmdbuf[SE64_PRESENT_AHB_SLOTS];
    Se64PresentAhbRing ring;
    pthread_mutex_t* bridge_lock;
    uint64_t status_every;
    uint64_t blit_ns, blit_max_ns; /* Present-thread submit cost (diagnostics) */
    uint64_t release_fd_drops;     /* imported release fences that failed */
    /* prerot1 (SE64_PRESENT_AHB_PREROT): AHB image size + rotating pass; rot.mode 0 = copy path */
    uint32_t dst_w, dst_h;
    Se64VkProcAddrFn gdpa;
    Se64AhbRot rot;
    Se64AhbFsr fsr;
    uint32_t fsr_req_mode, fsr_req_rot, fsr_req_land_w, fsr_req_land_h;
    /* ahbfence (opt-in SE64_PRESENT_AHB_ASYNC_FENCE=1; default 0 = legacy):
     * per-slot completion fences (waited ONLY when reusing slot i from 2..3
     * frames ago, never on the current frame), pre-allocated exportable signal
     * semaphores (zero per-frame vkCreateSemaphore/vkDestroySemaphore churn),
     * and guaranteed post-blit WAR execution barrier on DXVK's single
     * offscreen backbuffer. */
    int async_fence;
    Se64VkFenceCreateFn vkCreateFence;
    Se64VkDestroy2Fn vkDestroyFence;
    Se64VkWaitFencesFn vkWaitForFences;
    Se64VkResetFencesFn vkResetFences;
    uint64_t slot_fence[SE64_PRESENT_AHB_SLOTS];
    int slot_fence_pending[SE64_PRESENT_AHB_SLOTS];
    uint64_t signal_sem[SE64_PRESENT_AHB_SLOTS];
    uint64_t slot_fence_waits;
    /* pacsblit (presentasync, opt-in, live): instead of FlushRenderingCommands
     * (= D3D11ImmediateContext::SynchronizeCsThread: the Present thread waits
     * until DXVK's CS thread drained the whole frame) the Present thread only
     * Flushes (non-blocking) and appends se64_ahb_cs_callback to DXVK's CS
     * stream via se64_dxvk_emit_host_callback64 (dxvk-se64-presentcb.patch).
     * The callback runs ON THE CS THREAD after the frame's flushCommandList
     * and BEFORE any later command, so its LockSubmissionQueue (= wait until
     * DXVK's submit thread has submitted that frame) + vkQueueSubmit lands in
     * exactly the queue position today's synchronous submit lands in: behind
     * frame N, ahead of frame N+1 (whose writes to the single offscreen
     * backbuffer wait on the trailing WAR barrier). At most csq (1..2)
     * callbacks are in flight; the Present thread waits only when the CS
     * thread is a whole frame behind. Switch: env SE64_PRESENT_AHB_CSBLIT=1|0
     * (fixed) or the run-dir file se64.pacsblit next to se64.ctl (polled every
     * 64 presents, both directions). Without the patched provider the entry
     * point is absent and the legacy path runs. */
    int (*cs_emit)(void*, void (*)(void*, uint64_t), void*, uint64_t);
    int csblit_env;         /* -1 = live file, 0 = forced off, 1 = forced on */
    int csblit_want;        /* current mode request */
    uint32_t csblit_poll;   /* presents until the next live-file probe */
    uint32_t csq;           /* max CS callbacks in flight (SE64_PRESENT_AHB_CSQ, 1..2, default 1) */
    char csblit_path[512];
    pthread_cond_t cs_cond; /* cs_done advanced / cs_busy cleared / disarm */
    int sync_inited;        /* mutex + cs_cond initialized (once per process) */
    uint64_t cs_emitted, cs_done;
    int cs_busy;            /* a callback is using the GPU objects */
    pthread_t cs_thread;    /* valid while cs_busy */
    uint64_t cs_frames, cs_noop, cs_emit_fail, cs_switches;
    uint64_t cs_blit_ns, cs_blit_max_ns; /* CS-thread callback cost */
    uint64_t cs_waits, cs_wait_ns;       /* Present-thread backpressure waits */
    uint64_t hook_ns, hook_max_ns, hook_calls; /* Present-thread hook cost (both modes) */
    /* coolgpu gpupace (opt-in live switch se64.gpupace or SE64_PRESENT_AHB_GPU_PACE=1, default off):
     * bounded (<=40 ms) wait for a free AHB slot before ring_pick so GPU saturation paces the guest
     * instead of dropping post-Flush frames and piling up 100+ ms latency in SurfaceFlinger. */
    int gpupace_env;
    int gpupace_want;
    char gpupace_path[512];
    uint64_t gpupace_waits, gpupace_wait_ns;
} Se64AhbHook;

static int se64_ahb_async_fence_request(const char* v) {
    return (v && v[0] == '1' && v[1] == '\0') ? 1 : 0;
}

/* pacsblit switch parse: "1" -> 1, "0" -> 0, anything else (incl. unset) -> -1 = live file */
static int se64_ahb_csblit_env(const char* v) {
    if (v && v[0] == '1' && v[1] == '\0') return 1;
    if (v && v[0] == '0' && v[1] == '\0') return 0;
    return -1;
}

/* SE64_PRESENT_AHB_CSQ: callbacks in flight, "1" or "2"; default 1 (the CS
 * thread may lag by at most one frame boundary: same ring/drop behaviour as
 * the synchronous path, whose slot is SENT before the next Present) */
static uint32_t se64_ahb_csq_parse(const char* v) {
    return (v && v[0] == '2' && v[1] == '\0') ? 2u : 1u;
}

/* run-dir file se64.pacsblit next to se64.ctl (SE64_LIVECTL_FILE[_ALT]); 0 = no path */
static int se64_ahb_csblit_path(char* out, size_t cap) {
    static const char* const names[2] = { "SE64_LIVECTL_FILE", "SE64_LIVECTL_FILE_ALT" };
    unsigned i;
    for (i = 0; i < 2; ++i) {
        const char* p = getenv(names[i]);
        size_t n = p ? strlen(p) : 0;
        if (n < 8 || n + 8 > cap || strcmp(p + n - 8, "se64.ctl")) continue;
        memcpy(out, p, n - 8);
        memcpy(out + n - 8, "se64.pacsblit", 14);
        return 1;
    }
    out[0] = '\0';
    return 0;
}

static Se64AhbHook se64_ahb = {
    .sock = -1, .kick = { -1, -1 }, .release_fd = { -1, -1, -1 },
}; /* everything else zero; fds are -1 so a stray fd 0 is never 'valid' */

static int64_t se64_ahb_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void se64_ahb_log(const char* what, unsigned long long a, unsigned long long b, unsigned long long c) {
    fprintf(stderr, "se64_present_ahb %s a=%llu b=%llu c=%llu\n", what, a, b, c);
}

static void se64_ahb_kick_worker(void) {
    char byte = 1;
    ssize_t n;
    if (se64_ahb.kick[1] <= 0) return; /* pipe exists only after a good arm */
    do { n = write(se64_ahb.kick[1], &byte, 1); } while (n < 0 && errno == EINTR);
    (void)n; /* EAGAIN = pipe full = worker already kicked */
}

static int se64_ahb_send_msg(int sock, const Se64PresentAhbMessage* m, int fd_to_pass) {
    struct iovec iov;
    struct msghdr msg;
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } u;
    ssize_t n;
    memset(&msg, 0, sizeof msg);
    iov.iov_base = (void*)m;
    iov.iov_len = SE64_PRESENT_AHB_MSG_BYTES;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (fd_to_pass >= 0) {
        memset(&u, 0, sizeof u);
        msg.msg_control = u.b;
        msg.msg_controllen = sizeof u.b;
        {
            struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
            c->cmsg_len = CMSG_LEN(sizeof(int));
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            memcpy(CMSG_DATA(c), &fd_to_pass, sizeof(int));
        }
    }
    n = sendmsg(sock, &msg, MSG_DONTWAIT);
    if (n == (ssize_t)SE64_PRESENT_AHB_MSG_BYTES) return 1;
    if (n >= 0 || errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
    return -1;
}

/* strict identity: the interface pointer must be the object itself (used only
 * for the frozen bridge objects, NOT for the interop wrappers) */
static int se64_ahb_qi_is(Se64AhbObj* obj, const unsigned char iid[16]) {
    void* got = NULL;
    Se64AhbObj* other;
    HRESULT32 hr = ((HRESULT32 (*)(Se64AhbObj*, const void*, void**))obj->vt[0])(obj, iid, &got);
    if (hr != SE64_AHB_S_OK || !got) return 0;
    if (got == (void*)obj) { se64_ahb_release(obj); return 1; }
    other = (Se64AhbObj*)got;
    se64_ahb_release(other);
    return 0;
}

/* QI that KEEPS the returned wrapper (IDXGIVkInteropDevice returns a separate
 * object with its own container reference). NULL on any failure. */
static Se64AhbObj* se64_ahb_qi_keep(Se64AhbObj* obj, const unsigned char iid[16]) {
    void* got = NULL;
    HRESULT32 hr = ((HRESULT32 (*)(Se64AhbObj*, const void*, void**))obj->vt[0])(obj, iid, &got);
    if (hr != SE64_AHB_S_OK || !got) return NULL;
    return (Se64AhbObj*)got;
}

/* destroy the per-slot GPU objects; queue must already be idle */
static void se64_ahb_gpu_destroy_locked(void) {
    unsigned i;
    if (se64_ahb.vkdevice && (se64_ahb.rot.mode || se64_ahb.rot.src_view)) se64_ahb_rot_destroy(&se64_ahb.rot, se64_ahb.vkdevice);
    se64_ahb.rot.mode = 0;
    if (se64_ahb.vkdevice && (se64_ahb.fsr.active || se64_ahb.fsr.src_view)) se64_ahb_fsr_destroy(&se64_ahb.fsr, se64_ahb.vkdevice);
    se64_ahb.fsr.active = 0;
    for (i = 0; i < SE64_PRESENT_AHB_SLOTS; ++i) {
        if (se64_ahb.release_fd[i] >= 0) { close(se64_ahb.release_fd[i]); se64_ahb.release_fd[i] = -1; }
        if (se64_ahb.acquire_sem[i] && se64_ahb.vkdevice && se64_ahb.vkDestroySemaphore) { se64_ahb.vkDestroySemaphore(se64_ahb.vkdevice, se64_ahb.acquire_sem[i], NULL); se64_ahb.acquire_sem[i] = 0; }
        if (se64_ahb.signal_sem[i] && se64_ahb.vkdevice && se64_ahb.vkDestroySemaphore) { se64_ahb.vkDestroySemaphore(se64_ahb.vkdevice, se64_ahb.signal_sem[i], NULL); se64_ahb.signal_sem[i] = 0; }
        if (se64_ahb.slot_fence[i] && se64_ahb.vkdevice && se64_ahb.vkDestroyFence) { se64_ahb.vkDestroyFence(se64_ahb.vkdevice, se64_ahb.slot_fence[i], NULL); se64_ahb.slot_fence[i] = 0; }
        se64_ahb.slot_fence_pending[i] = 0;
        se64_ahb.acquire_valid[i] = 0;
        if (se64_ahb.image[i] && se64_ahb.vkdevice && se64_ahb.vkDestroyImage) { se64_ahb.vkDestroyImage(se64_ahb.vkdevice, se64_ahb.image[i], NULL); se64_ahb.image[i] = 0; }
        if (se64_ahb.memory[i] && se64_ahb.vkdevice && se64_ahb.vkFreeMemory) { se64_ahb.vkFreeMemory(se64_ahb.vkdevice, se64_ahb.memory[i], NULL); se64_ahb.memory[i] = 0; }
        if (se64_ahb.ahb[i]) { AHardwareBuffer_release(se64_ahb.ahb[i]); se64_ahb.ahb[i] = NULL; }
    }
    if (se64_ahb.pool && se64_ahb.vkdevice && se64_ahb.vkDestroyCommandPool) { se64_ahb.vkDestroyCommandPool(se64_ahb.vkdevice, se64_ahb.pool, NULL); se64_ahb.pool = 0; memset(se64_ahb.cmdbuf, 0, sizeof se64_ahb.cmdbuf); }
    se64_ahb.backbuffer_image = 0;
}

/* takes se64_ahb.mutex itself; never called with the mutex held */
static void se64_ahb_disarm(int send_bye, const char* why, unsigned long long a) {
    int wait_ok = 0;
    pthread_mutex_lock(&se64_ahb.mutex);
    if (se64_ahb.sock >= 0) {
        if (send_bye) {
            Se64PresentAhbMessage m;
            se64_present_ahb_encode(&m, SE64_PRESENT_AHB_OP_BYE);
            (void)se64_ahb_send_msg(se64_ahb.sock, &m, -1);
        }
        close(se64_ahb.sock);
        se64_ahb.sock = -1;
    }
    se64_ahb.armed = 0;
    se64_ahb.failed = 1;
    se64_ahb.want_shm = 1; /* Present thread re-arms the bridge shm path */
    /* pacsblit: a CS callback that already passed its armed check is still
     * using the GPU objects - let it finish (it re-checks armed before it
     * sends). A callback that disarms itself (error path) must not wait on
     * itself. Callbacks still queued in DXVK's CS stream see armed == 0 and
     * touch nothing. Wakes a Present thread blocked in the backpressure wait. */
    pthread_cond_broadcast(&se64_ahb.cs_cond);
    while (se64_ahb.cs_busy && !pthread_equal(se64_ahb.cs_thread, pthread_self()))
        pthread_cond_wait(&se64_ahb.cs_cond, &se64_ahb.mutex);
    if (se64_ahb.interop && se64_ahb.vkqueue && se64_ahb.vkQueueWaitIdle) {
        /* pending copies must finish before their images/memories die */
        ((void (*)(Se64AhbObj*))se64_ahb.interop->vt[SE64_AHB_IOP_LOCK_QUEUE])(se64_ahb.interop);
        if (se64_ahb.vkQueueWaitIdle(se64_ahb.vkqueue) == SE64_AHB_VK_SUCCESS) wait_ok = 1;
        ((void (*)(Se64AhbObj*))se64_ahb.interop->vt[SE64_AHB_IOP_UNLOCK_QUEUE])(se64_ahb.interop);
        se64_ahb.vkqueue = 0;
    }
    se64_ahb_gpu_destroy_locked();
    if (se64_ahb.interop) { se64_ahb_release(se64_ahb.interop); se64_ahb.interop = NULL; }
    se64_ahb_kick_worker();
    pthread_mutex_unlock(&se64_ahb.mutex);
    se64_ahb_log(why, a, (unsigned long long)wait_ok, 0);
}

static int se64_ahb_recv_ahb_timeout(int ms) {
    struct pollfd pfd;
    int rc;
    do {
        pfd.fd = se64_ahb.sock;
        pfd.events = POLLIN;
        rc = poll(&pfd, 1, ms);
    } while (rc < 0 && errno == EINTR);
    return rc > 0 && (pfd.revents & POLLIN);
}

/* import one app-allocated AHardwareBuffer as a TRANSFER_DST VkImage bound to
 * the AHB's memory on DXVK's device; 0 on success */
static int se64_ahb_import_slot(unsigned slot) {
    Se64VkAhbProps props;
    Se64VkMemAlloc alloc;
    Se64VkImportAhb imp;
    Se64VkExtMemImage ext;
    Se64VkImageCreateInfo info;
    Se64VkSemCreate sem;
    Se64VkMemProps memprops;
    uint64_t img = 0, mem = 0, semh = 0;
    uint32_t type = 0xFFFFFFFFu, i;
    int have_props = 0;

    memset(&props, 0, sizeof props);
    props.sType = SE64_AHB_VK_ST_AHB_PROPS;
    if (se64_ahb.vkGetAndroidHardwareBufferPropertiesANDROID(se64_ahb.vkdevice, se64_ahb.ahb[slot], &props) != SE64_AHB_VK_SUCCESS) return -1;
    if (!props.allocationSize || !props.memoryTypeBits) return -1;

    /* prefer a device-local type among the reported bits (AHB gralloc memory
     * is device local on the play profile; fall back to the first bit) */
    if (se64_ahb.vkGetPhysicalDeviceMemoryProperties)
    { memset(&memprops, 0, sizeof memprops); ((void (*)(uint64_t, Se64VkMemProps*))se64_ahb.vkGetPhysicalDeviceMemoryProperties)(se64_ahb.vkphysdev, &memprops); have_props = memprops.memoryTypeCount != 0; }
    if (have_props) {
        for (i = 0; i < 32 && i < memprops.memoryTypeCount; ++i)
            if ((props.memoryTypeBits >> i) & 1u) { type = i; if (memprops.memoryTypes[i].propertyFlags & SE64_AHB_VK_MEM_DEVICE_LOCAL) break; }
    }
    if (type == 0xFFFFFFFFu) {
        for (i = 0; i < 32; ++i)
            if ((props.memoryTypeBits >> i) & 1u) { type = i; break; }
    }
    if (type == 0xFFFFFFFFu) return -1;

    /* present6: VUID-VkMemoryAllocateInfo-pNext-02386 - a non-BLOB AHardwareBuffer import MUST be a dedicated
     * allocation of the image it backs: create the image first, then allocate (import + dedicated), then bind. */
    memset(&ext, 0, sizeof ext);
    ext.sType = SE64_AHB_VK_ST_EXT_MEM_IMAGE;
    ext.handleTypes = SE64_AHB_VK_EXT_MEM_AHB;
    memset(&info, 0, sizeof info);
    info.sType = SE64_AHB_VK_ST_IMAGE_CREATE;
    info.pNext = &ext;
    info.imageType = SE64_AHB_VK_IMAGE_TYPE_2D;
    info.format = SE64_AHB_VK_FORMAT_R8G8B8A8_UNORM;
    info.extent.width = se64_ahb.dst_w;   /* = width/height unless prerot swapped them */
    info.extent.height = se64_ahb.dst_h;
    info.extent.depth = 1;
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = 1;
    info.tiling = SE64_AHB_VK_IMAGE_TILING_OPTIMAL;
    info.usage = SE64_AHB_VK_IMAGE_USAGE_TRANSFER_DST;
    if (se64_ahb.rot.mode || se64_ahb.fsr.active) info.usage |= SE64_AHB_VK_IMAGE_USAGE_COLOR_ATTACHMENT; /* AHB has GPU_COLOR_OUTPUT */
    info.sharingMode = 0; /* EXCLUSIVE */
    info.initialLayout = 0; /* UNDEFINED */
    if (se64_ahb.vkCreateImage(se64_ahb.vkdevice, &info, NULL, &img) != SE64_AHB_VK_SUCCESS) {
        se64_ahb_log("vk_ahb_image_failed", slot, 0, 0);
        return -1;
    }
    {
        Se64VkDedicatedAlloc ded;
        memset(&ded, 0, sizeof ded);
        ded.sType = SE64_AHB_VK_ST_DEDICATED_ALLOC;
        ded.image = img;
        memset(&imp, 0, sizeof imp);
        imp.sType = SE64_AHB_VK_ST_IMPORT_AHB;
        imp.pNext = &ded;
        imp.buffer = (void*)se64_ahb.ahb[slot];
        memset(&alloc, 0, sizeof alloc);
        alloc.sType = SE64_AHB_VK_ST_MEM_ALLOC;
        alloc.pNext = &imp;
        alloc.allocationSize = props.allocationSize;
        alloc.memoryTypeIndex = type;
        if (se64_ahb.vkAllocateMemory(se64_ahb.vkdevice, &alloc, NULL, &mem) != SE64_AHB_VK_SUCCESS) {
            se64_ahb.vkDestroyImage(se64_ahb.vkdevice, img, NULL);
            se64_ahb_log("vk_ahb_alloc_failed", slot, props.allocationSize, type);
            return -1;
        }
    }
    if (se64_ahb.vkBindImageMemory(se64_ahb.vkdevice, img, mem, 0) != SE64_AHB_VK_SUCCESS) {
        se64_ahb.vkDestroyImage(se64_ahb.vkdevice, img, NULL);
        se64_ahb.vkFreeMemory(se64_ahb.vkdevice, mem, NULL);
        se64_ahb_log("vk_ahb_bind_failed", slot, 0, 0);
        return -1;
    }

    memset(&sem, 0, sizeof sem);
    sem.sType = SE64_AHB_VK_ST_SEM_CREATE;
    if (se64_ahb.vkCreateSemaphore(se64_ahb.vkdevice, &sem, NULL, &semh) != SE64_AHB_VK_SUCCESS) {
        se64_ahb.vkDestroyImage(se64_ahb.vkdevice, img, NULL);
        se64_ahb.vkFreeMemory(se64_ahb.vkdevice, mem, NULL);
        return -1;
    }

    if (se64_ahb.async_fence) {
        Se64VkFenceCreate fci;
        Se64VkExportSem exp;
        Se64VkSemCreate sigsc;
        uint64_t fenceh = 0, sigsemh = 0;
        memset(&fci, 0, sizeof fci);
        fci.sType = SE64_AHB_VK_ST_FENCE_CREATE;
        if (se64_ahb.vkCreateFence(se64_ahb.vkdevice, &fci, NULL, &fenceh) != SE64_AHB_VK_SUCCESS) {
            se64_ahb.vkDestroySemaphore(se64_ahb.vkdevice, semh, NULL);
            se64_ahb.vkDestroyImage(se64_ahb.vkdevice, img, NULL);
            se64_ahb.vkFreeMemory(se64_ahb.vkdevice, mem, NULL);
            return -1;
        }
        memset(&exp, 0, sizeof exp);
        exp.sType = SE64_AHB_VK_ST_EXPORT_SEM;
        exp.handleTypes = SE64_AHB_VK_EXT_SEM_SYNC_FD;
        memset(&sigsc, 0, sizeof sigsc);
        sigsc.sType = SE64_AHB_VK_ST_SEM_CREATE;
        sigsc.pNext = &exp;
        if (se64_ahb.vkCreateSemaphore(se64_ahb.vkdevice, &sigsc, NULL, &sigsemh) != SE64_AHB_VK_SUCCESS) {
            se64_ahb.vkDestroyFence(se64_ahb.vkdevice, fenceh, NULL);
            se64_ahb.vkDestroySemaphore(se64_ahb.vkdevice, semh, NULL);
            se64_ahb.vkDestroyImage(se64_ahb.vkdevice, img, NULL);
            se64_ahb.vkFreeMemory(se64_ahb.vkdevice, mem, NULL);
            return -1;
        }
        se64_ahb.slot_fence[slot] = fenceh;
        se64_ahb.slot_fence_pending[slot] = 0;
        se64_ahb.signal_sem[slot] = sigsemh;
    }

    se64_ahb.image[slot] = img;
    se64_ahb.memory[slot] = mem;
    se64_ahb.acquire_sem[slot] = semh;
    se64_ahb.acquire_valid[slot] = 0;
    return 0;
}

static void se64_ahb_handle_msg(Se64PresentAhbMessage* m, int fd) {
    if (m->op != SE64_PRESENT_AHB_OP_RELEASED && fd >= 0) {
        close(fd);
        fd = -1;
    }
    if (m->op == SE64_PRESENT_AHB_OP_RELEASED) {
        pthread_mutex_lock(&se64_ahb.mutex);
        if (fd >= 0) {
            if (se64_ahb.release_fd[m->slot] >= 0) close(se64_ahb.release_fd[m->slot]);
            se64_ahb.release_fd[m->slot] = fd;
            fd = -1; /* ownership moved */
        }
        se64_present_ahb_ring_release(&se64_ahb.ring, m->slot, 0);
        pthread_cond_broadcast(&se64_ahb.cs_cond);
        pthread_mutex_unlock(&se64_ahb.mutex);
    } else if (m->op == SE64_PRESENT_AHB_OP_MODE) {
        pthread_mutex_lock(&se64_ahb.mutex);
        se64_ahb.display_active = m->active ? 1 : 0;
        se64_ahb.want_shm = se64_ahb.display_active ? 0 : 1;
        pthread_cond_broadcast(&se64_ahb.cs_cond);
        pthread_mutex_unlock(&se64_ahb.mutex);
        se64_ahb_log("mode", m->active, se64_ahb.ring.presents, se64_ahb.ring.drops_ring + se64_ahb.ring.drops_send);
    } else if (m->op == SE64_PRESENT_AHB_OP_CONFIG) {
        unsigned i;
        /* Guard against duplicate OP_CONFIG overwriting live AHB/Vulkan handles. */
        if (se64_ahb.armed || se64_ahb.pool || se64_ahb.ahb[0]) {
            se64_ahb_disarm(1, "duplicate_config", 0);
            return;
        }
        /* prerot1: untagged CONFIG = old copy path (dst = backbuffer size);
         * tagged "ROT1" CONFIG must name exactly the swapped size and 90/270,
         * anything else disarms with BYE (app falls back to frame-shm). */
        uint32_t fsr_rot = 0, fsr_mode = 0, land_w = 0, land_h = 0;
        int is_fsr = se64_present_ahb_config_fsr(m, se64_ahb.width, se64_ahb.height, &fsr_rot, &fsr_mode, &land_w, &land_h);
        if (is_fsr < 0) {
            se64_ahb_log("fsr_config_rejected", m->width, m->height, m->reserved[1]);
            se64_ahb_disarm(1, "fsr_config_rejected", 0);
            return;
        }
        se64_ahb.dst_w = se64_ahb.width;
        se64_ahb.dst_h = se64_ahb.height;
        se64_ahb.rot.mode = 0;
        se64_ahb.fsr.active = 0;
        if (is_fsr > 0) {
            if (se64_ahb_fsr_resolve(&se64_ahb.fsr, se64_ahb.gdpa, se64_ahb.vkdevice) != 0) {
                se64_ahb_disarm(1, "fsr_resolve_failed", fsr_mode);
                return;
            }
            se64_ahb.fsr.active = 1; /* import_slot: COLOR_ATTACHMENT usage */
            se64_ahb.fsr_req_mode = fsr_mode;
            se64_ahb.fsr_req_rot = fsr_rot;
            se64_ahb.fsr_req_land_w = land_w;
            se64_ahb.fsr_req_land_h = land_h;
            se64_ahb.dst_w = m->width;
            se64_ahb.dst_h = m->height;
        } else {
            int rot = se64_present_ahb_config_rot(m, se64_ahb.width, se64_ahb.height);
            if (rot < 0) {
                se64_ahb_log("prerot_config_rejected", m->width, m->height, m->reserved[1]);
                se64_ahb_disarm(1, "prerot_config_rejected", 0);
                return;
            }
            if (rot) {
                if (se64_ahb_rot_resolve(&se64_ahb.rot, se64_ahb.gdpa, se64_ahb.vkdevice) != 0) {
                    se64_ahb_disarm(1, "prerot_resolve_failed", (unsigned)rot);
                    return;
                }
                se64_ahb.rot.mode = (uint32_t)rot; /* import_slot: COLOR_ATTACHMENT usage */
                se64_ahb.dst_w = se64_ahb.height;
                se64_ahb.dst_h = se64_ahb.width;
            }
        }
        for (i = 0; i < SE64_PRESENT_AHB_SLOTS; ++i) {
            AHardwareBuffer* buf = NULL;
            if (!se64_ahb_recv_ahb_timeout(500) || AHardwareBuffer_recvHandleFromUnixSocket(se64_ahb.sock, &buf) != 0 || !buf) {
                if (buf) AHardwareBuffer_release(buf);
                se64_ahb_disarm(0, "ahb_import_failed", i);
                return;
            }
            se64_ahb.ahb[i] = buf;
        }
        {
            Se64VkCmdPoolInfo pool;
            Se64VkCmdBufAlloc ca;
            memset(&pool, 0, sizeof pool);
            pool.sType = SE64_AHB_VK_ST_CMDPOOL;
            pool.flags = SE64_AHB_VK_CMDPOOL_RESET;
            pool.queueFamilyIndex = se64_ahb.queue_family;
            if (se64_ahb.vkCreateCommandPool(se64_ahb.vkdevice, &pool, NULL, &se64_ahb.pool) != SE64_AHB_VK_SUCCESS) {
                se64_ahb_disarm(0, "cmdpool_failed", 0);
                return;
            }
            memset(&ca, 0, sizeof ca);
            ca.sType = SE64_AHB_VK_ST_CMDBUF_ALLOC;
            ca.commandPool = se64_ahb.pool;
            ca.level = 0; /* PRIMARY */
            ca.commandBufferCount = SE64_PRESENT_AHB_SLOTS;
            if (se64_ahb.vkAllocateCommandBuffers(se64_ahb.vkdevice, &ca, se64_ahb.cmdbuf) != SE64_AHB_VK_SUCCESS) {
                se64_ahb_disarm(0, "cmdbuf_alloc_failed", 0);
                return;
            }
        }
        for (i = 0; i < SE64_PRESENT_AHB_SLOTS; ++i) {
            if (se64_ahb_import_slot(i) != 0) {
                se64_ahb_disarm(0, "vk_ahb_import_failed", i);
                return;
            }
        }
        if (se64_ahb.fsr.active) {
            const char* why = "";
            float sharp = 0.2f;
            (void)se64_ahb_fsr_parse_sharp(getenv("SE64_PRESENT_AHB_FSR_SHARP"), &sharp);
            if (se64_ahb_fsr_setup(&se64_ahb.fsr, se64_ahb.vkdevice, se64_ahb.vkphysdev,
                                   se64_ahb.vkGetPhysicalDeviceMemoryProperties,
                                   se64_ahb.fsr_req_mode, se64_ahb.fsr_req_rot, sharp,
                                   se64_ahb.backbuffer_image, se64_ahb.width, se64_ahb.height,
                                   se64_ahb.backbuffer_layout, se64_ahb.fsr_req_land_w, se64_ahb.fsr_req_land_h,
                                   se64_ahb.image, SE64_PRESENT_AHB_SLOTS, &why) != 0) {
                fprintf(stderr, "se64_present_ahb fsr_setup_failed step=%s mode=%u\n", why, se64_ahb.fsr_req_mode);
                se64_ahb_disarm(1, "fsr_setup_failed", se64_ahb.fsr_req_mode);
                return;
            }
            fprintf(stderr, "se64_present_ahb fsr mode=%u sharp=%.3f src=%ux%u out=%ux%u dst=%ux%u rot=%u sample_layout=%u\n",
                    se64_ahb.fsr.fsr_mode, (double)se64_ahb.fsr.sharp_stops,
                    se64_ahb.width, se64_ahb.height, se64_ahb.fsr.land_w, se64_ahb.fsr.land_h,
                    se64_ahb.fsr.dst_w, se64_ahb.fsr.dst_h, se64_ahb.fsr.rot, se64_ahb.fsr.sample_layout);
        } else if (se64_ahb.rot.mode) {
            const char* why = "";
            uint32_t mode = se64_ahb.rot.mode;
            if (se64_ahb_rot_setup(&se64_ahb.rot, se64_ahb.vkdevice, mode, se64_ahb.backbuffer_image, se64_ahb.width, se64_ahb.height,
                                   se64_ahb.backbuffer_layout, se64_ahb.image, SE64_PRESENT_AHB_SLOTS, &why) != 0) {
                fprintf(stderr, "se64_present_ahb prerot_setup_failed step=%s mode=%u\n", why, mode);
                se64_ahb_disarm(1, "prerot_setup_failed", mode);
                return;
            }
            fprintf(stderr, "se64_present_ahb prerot mode=%u src=%ux%u dst=%ux%u sample_layout=%u\n", mode,
                    se64_ahb.width, se64_ahb.height, se64_ahb.rot.dst_w, se64_ahb.rot.dst_h, se64_ahb.rot.sample_layout);
        }
        pthread_mutex_lock(&se64_ahb.mutex);
        se64_ahb.armed = 1;
        se64_ahb.want_shm = 0;
        se64_ahb.ring.display_active = 1;
        {
            Se64PresentAhbMessage ready;
            se64_present_ahb_encode(&ready, SE64_PRESENT_AHB_OP_READY);
            ready.width = se64_ahb.width;
            ready.height = se64_ahb.height;
            if (se64_ahb_send_msg(se64_ahb.sock, &ready, -1) < 0) {
                pthread_mutex_unlock(&se64_ahb.mutex);
                se64_ahb_disarm(0, "send_ready_error", 0);
                return;
            }
        }
        se64_ahb_log("ready", se64_ahb.width, se64_ahb.height, SE64_PRESENT_AHB_SLOTS);
        pthread_mutex_unlock(&se64_ahb.mutex);
    }
}

static void* se64_ahb_worker(void* arg) {
    (void)arg;
    for (;;) {
        struct pollfd pfd[2];
        int rc;
        int sock;
        pthread_mutex_lock(&se64_ahb.mutex);
        sock = se64_ahb.sock;
        pthread_mutex_unlock(&se64_ahb.mutex);
        if (sock < 0) break;

        /* drain the kick pipe (level-triggered poll would spin otherwise) */
        {
            char sink[64];
            ssize_t n;
            do { n = read(se64_ahb.kick[0], sink, sizeof sink); } while (n > 0);
        }

        pfd[0].fd = sock;
        pfd[0].events = POLLIN;
        pfd[1].fd = se64_ahb.kick[0];
        pfd[1].events = POLLIN;
        rc = poll(pfd, 2, 250);
        if (rc < 0) {
            if (errno == EINTR) continue;
            se64_ahb_disarm(0, "poll_error", 0);
            break;
        }
        if (pfd[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            Se64PresentAhbMessage m, d;
            char cbuf[CMSG_SPACE(sizeof(int))];
            struct iovec iov;
            struct msghdr msg;
            ssize_t n;
            int fd = -1;
            memset(&msg, 0, sizeof msg);
            iov.iov_base = &m;
            iov.iov_len = sizeof m;
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = cbuf;
            msg.msg_controllen = sizeof cbuf;
            do { n = recvmsg(sock, &msg, MSG_DONTWAIT); } while (n < 0 && errno == EINTR);
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                se64_ahb_disarm(0, "socket_closed", n < 0 ? (unsigned long long)errno : 0);
                break;
            }
            if (n > 0) {
                if (msg.msg_controllen) {
                    struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
                    for (; c; c = CMSG_NXTHDR(&msg, c))
                        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS && c->cmsg_len >= CMSG_LEN(sizeof(int))) {
                            memcpy(&fd, CMSG_DATA(c), sizeof(int));
                            break;
                        }
                }
                if (msg.msg_flags & MSG_TRUNC) {
                    if (fd >= 0) close(fd);
                    se64_ahb_log("oversize_datagram", (unsigned long long)n, 0, 0);
                } else if (n == (ssize_t)SE64_PRESENT_AHB_MSG_BYTES) {
                    if (se64_present_ahb_decode(&d, &m, (uint32_t)n, 0)) {
                        se64_ahb_handle_msg(&d, fd);
                        fd = -1; /* handle_msg took ownership when it kept it */
                    } else {
                        se64_ahb_log("protocol_error", m.op, (unsigned long long)n, 0);
                    }
                } else if (fd >= 0) {
                    close(fd);
                }
                if (fd >= 0) close(fd); /* unclaimed attachment */
            }
        }
        {
            int64_t now = se64_ahb_now_ms();
            pthread_mutex_lock(&se64_ahb.mutex);
            if (se64_ahb.armed) {
                int w = se64_present_ahb_ring_watchdog(&se64_ahb.ring, (uint64_t)now, 2000);
                if (w >= 0) se64_ahb_log("slot_watchdog", (unsigned)w, se64_ahb.ring.late_release, 0);
            }
            if (se64_ahb.ring.presents >= se64_ahb.status_every) {
                Se64PresentAhbMessage s;
                se64_ahb.status_every = se64_ahb.ring.presents + 500;
                se64_present_ahb_encode(&s, SE64_PRESENT_AHB_OP_STATUS);
                s.presents = se64_ahb.ring.presents;
                s.drops_ring = se64_ahb.ring.drops_ring;
                s.drops_send = se64_ahb.ring.drops_send;
                s.sent = se64_ahb.ring.sent;
                s.retired = se64_ahb.ring.retired;
                s.late_release = se64_ahb.ring.late_release;
                if (se64_ahb.sock >= 0 && se64_ahb_send_msg(se64_ahb.sock, &s, -1) >= 0) {
                    fprintf(stderr, "se64_present_ahb status presents=%llu drops_ring=%llu drops_send=%llu sent=%llu retired=%llu late=%llu blit_us_avg=%llu blit_us_max=%llu relfd_drops=%llu rot=%u fsr=%u af=%d fwait=%llu\n",
                            (unsigned long long)s.presents, (unsigned long long)s.drops_ring, (unsigned long long)s.drops_send,
                            (unsigned long long)s.sent, (unsigned long long)s.retired, (unsigned long long)s.late_release,
                            s.sent ? (unsigned long long)((se64_ahb.blit_ns / 1000u) / s.sent) : 0u,
                            (unsigned long long)(se64_ahb.blit_max_ns / 1000u),
                            (unsigned long long)se64_ahb.release_fd_drops,
                            (unsigned)(se64_ahb.fsr.active ? se64_ahb.fsr.rot : se64_ahb.rot.mode),
                            (unsigned)(se64_ahb.fsr.active ? se64_ahb.fsr.fsr_mode : 0u),
                            se64_ahb.async_fence,
                            (unsigned long long)se64_ahb.slot_fence_waits);
                    /* pacsblit / presentasync: Present-thread hook cost in both modes + CS-callback stats */
                    fprintf(stderr, "se64_present_ahb csblit want=%d avail=%d csq=%u frames=%llu noop=%llu emit_fail=%llu switches=%llu cs_us_avg=%llu cs_us_max=%llu waits=%llu wait_us=%llu hook_us_avg=%llu hook_us_max=%llu inflight=%llu\n",
                            se64_ahb.csblit_want, se64_ahb.cs_emit != NULL, se64_ahb.csq,
                            (unsigned long long)se64_ahb.cs_frames, (unsigned long long)se64_ahb.cs_noop,
                            (unsigned long long)se64_ahb.cs_emit_fail, (unsigned long long)se64_ahb.cs_switches,
                            se64_ahb.cs_frames ? (unsigned long long)((se64_ahb.cs_blit_ns / 1000u) / se64_ahb.cs_frames) : 0u,
                            (unsigned long long)(se64_ahb.cs_blit_max_ns / 1000u),
                            (unsigned long long)se64_ahb.cs_waits, (unsigned long long)(se64_ahb.cs_wait_ns / 1000u),
                            se64_ahb.hook_calls ? (unsigned long long)((se64_ahb.hook_ns / 1000u) / se64_ahb.hook_calls) : 0u,
                            (unsigned long long)(se64_ahb.hook_max_ns / 1000u),
                            (unsigned long long)(se64_ahb.cs_emitted - se64_ahb.cs_done));
                    se64_ahb.hook_max_ns = 0; se64_ahb.cs_blit_max_ns = 0; /* per-interval maxima */
                }
            }
            pthread_mutex_unlock(&se64_ahb.mutex);
        }
    }
    pthread_mutex_lock(&se64_ahb.mutex);
    if (se64_ahb.kick[0] >= 0) { close(se64_ahb.kick[0]); se64_ahb.kick[0] = -1; }
    if (se64_ahb.kick[1] >= 0) { close(se64_ahb.kick[1]); se64_ahb.kick[1] = -1; }
    se64_ahb.worker_started = 0;
    pthread_mutex_unlock(&se64_ahb.mutex);
    return NULL;
}

/* Header-only frame ring: while the AHB display path is active the bridge's
 * publish path is disabled (SE64_FRAME_SHM unset), so frame-shm.bin would
 * never appear. The Java Se64FrameView opens that file every 33 ms while
 * active: with a valid all-zero header it (a) reports the guest frame size to
 * the touch overlay exactly as today and (b) shows nothing (nativeCopyFrame
 * returns -1 while no slot has a nonzero frame_no, so no bitmap is ever drawn
 * and the view stays transparent above the AHB layer). Sizes use the bridge's
 * own downsample formula ((w+1)/2) so the later fallback re-open by
 * open_frame_shm() maps the same byte count. */
static void se64_ahb_write_shm_header_stub(const char* path, uint32_t w, uint32_t h) {
    uint32_t dw = (w + 1u) / 2u, dh = (h + 1u) / 2u;
    uint64_t frame_bytes = (uint64_t)dw * dh * 4u;
    uint64_t slot_stride = 16u + frame_bytes;
    uint64_t bytes = 64u + 3u * slot_stride;
    unsigned char header[64];
    int fd;
    unsigned char zero[4096];
    uint64_t written;
    if (!path || !*path || !dw || !dh || bytes > (UINT64_C(1) << 31)) return;
    memset(header, 0, sizeof header);
    {
        uint32_t magic = 0x5346524du, version = 1u, slots = 3u;
        uint64_t data_offset = 64u;
        memcpy(header + 0, &magic, 4);
        memcpy(header + 4, &version, 4);
        memcpy(header + 8, &dw, 4);
        memcpy(header + 12, &dh, 4);
        {
            uint32_t stride = dw * 4u;
            memcpy(header + 16, &stride, 4);
        }
        memcpy(header + 20, &slots, 4);
        memcpy(header + 24, &frame_bytes, 8);
        memcpy(header + 32, &data_offset, 8);
        memcpy(header + 40, &slot_stride, 8);
        /* header+56..63 stay zero (reserved); magic is stored last by the
         * producer, matching the bridge's release-store ordering */
    }
    fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) { se64_ahb_log("shm_stub_open_failed", errno, 0, 0); return; }
    if (ftruncate(fd, (off_t)bytes) != 0) { close(fd); se64_ahb_log("shm_stub_truncate_failed", errno, 0, 0); return; }
    if (write(fd, header, sizeof header) != (ssize_t)sizeof header) { close(fd); se64_ahb_log("shm_stub_write_failed", errno, 0, 0); return; }
    memset(zero, 0, sizeof zero);
    for (written = 0; written < bytes - sizeof header; ) {
        uint64_t chunk = bytes - sizeof header - written;
        ssize_t n = write(fd, zero, chunk < sizeof zero ? (size_t)chunk : sizeof zero);
        if (n <= 0) { close(fd); se64_ahb_log("shm_stub_zero_failed", errno, written, 0); return; }
        written += (uint64_t)n;
    }
    close(fd);
    se64_ahb_log("shm_stub_written", dw, dh, bytes);
}

/* resolve one device-level entry point; a NULL means the extension was not
 * enabled (profile without SE64_PRESENT_AHB=1) or the loader hid the name -
 * either way the hook stays off and today's path renders */
#define SE64_AHB_RESOLVE(field, name) \
    do { void* se64_sym_ = gdpa(se64_ahb.vkdevice, name); \
         if (!se64_sym_) { se64_ahb_log("vk_resolve_failed", (unsigned long long)__LINE__, 0, 0); goto arm_fail; } \
         *(void**)&se64_ahb.field = se64_sym_; } while (0)

/* ---- Present-thread entry (recipe call site) ------------------------------- */
static int se64_ahb_arm(void* provider, pthread_mutex_t* bridge_lock) {
    const char* fd_env = getenv("SE64_PRESENT_AHB_FD");
    char* end = NULL;
    long fd = -1;
    int flags;
    Se64AhbObj *swapchain, *device, *context;
    void* ctx_check = NULL;
    Se64AhbTex* backbuffer = NULL;
    Se64AhbTexDesc desc;
    Se64AhbObj* interop = NULL;
    Se64AhbObj* surf = NULL;
    uint64_t bb_image = 0, bb_layout = 0;
    void* gipa_sym = NULL;
    Se64VkProcAddrFn gdpa = NULL, gipa = NULL, getmemprops = NULL;
    unsigned i;
    Se64PresentAhbMessage hello;

    if (!fd_env || !*fd_env) return 0;
    fd = strtol(fd_env, &end, 10);
    if (end == fd_env || *end || fd < 0 || fd > 1023) { se64_ahb_log("bad_fd_env", 0, 0, 0); return 0; }

    device = *(Se64AhbObj**)((char*)provider + 40 * 0);
    context = *(Se64AhbObj**)((char*)provider + 40 * 1);
    swapchain = *(Se64AhbObj**)((char*)provider + 40 * 8);
    if (!device || !context || !swapchain) { se64_ahb_log("provider_objects_null", 0, 0, 0); return 0; }

    pthread_mutex_lock(bridge_lock);
    if (!se64_ahb_qi_is(device, se64_ahb_iid_device)) { pthread_mutex_unlock(bridge_lock); se64_ahb_log("device_qi_failed", 0, 0, 0); return 0; }
    if (!se64_ahb_qi_is(swapchain, se64_ahb_iid_swapchain)) { pthread_mutex_unlock(bridge_lock); se64_ahb_log("swapchain_qi_failed", 0, 0, 0); return 0; }
    ((void (*)(Se64AhbObj*, void**))se64_ahb_vt(device, SE64_AHB_DEV_GET_IMMEDIATE_CONTEXT))(device, &ctx_check);
    if (ctx_check != (void*)context) { pthread_mutex_unlock(bridge_lock); se64_ahb_log("context_mismatch", (unsigned long long)(uintptr_t)ctx_check, (unsigned long long)(uintptr_t)(void*)context, 0); return 0; }
    if (((HRESULT32 (*)(Se64AhbObj*))se64_ahb_vt(device, SE64_AHB_DEV_GET_DEVICE_REMOVED_REASON))(device) != SE64_AHB_S_OK) { pthread_mutex_unlock(bridge_lock); se64_ahb_log("device_removed", 0, 0, 0); return 0; }
    if (((HRESULT32 (*)(Se64AhbObj*, uint32_t, const void*, Se64AhbTex**))se64_ahb_vt(swapchain, SE64_AHB_SC_GET_BUFFER))(swapchain, 0, se64_ahb_iid_texture2d, &backbuffer) != SE64_AHB_S_OK || !backbuffer) { pthread_mutex_unlock(bridge_lock); se64_ahb_log("get_buffer_failed", 0, 0, 0); return 0; }
    ((void (*)(Se64AhbTex*, void*))se64_ahb_vt((Se64AhbObj*)backbuffer, SE64_AHB_TEX_GET_DESC))(backbuffer, &desc);
    if (desc.format != SE64_AHB_FORMAT_RGBA8 || desc.sample_count != 1u || !desc.width || !desc.height || desc.width > 16384u || desc.height > 16384u) {
        se64_ahb_release((Se64AhbObj*)backbuffer);
        pthread_mutex_unlock(bridge_lock);
        se64_ahb_log("backbuffer_unsupported", desc.format, desc.width, desc.height);
        return 0;
    }
    /* interop wrappers: QI returns SEPARATE objects that hold their own refs */
    interop = se64_ahb_qi_keep(device, se64_ahb_iid_interop_device);
    surf = backbuffer ? se64_ahb_qi_keep((Se64AhbObj*)backbuffer, se64_ahb_iid_interop_surface) : NULL;
    se64_ahb_release((Se64AhbObj*)backbuffer);
    if (!interop || !surf) {
        if (surf) se64_ahb_release(surf);
        if (interop) se64_ahb_release(interop);
        pthread_mutex_unlock(bridge_lock);
        se64_ahb_log("interop_qi_failed", interop != NULL, surf != NULL, 0);
        return 0;
    }
    /* backbuffer VkImage: layout must be GENERAL (DXVK keeps its render
     * targets in GENERAL; anything else would need per-frame transitions we
     * do not record) and it must be transfer-readable. */
    {
        HRESULT32 hr = ((HRESULT32 (*)(Se64AhbObj*, uint64_t*, uint64_t*, void*))se64_ahb_vt(surf, SE64_AHB_SURF_GET_IMAGE_INFO))(surf, &bb_image, &bb_layout, NULL);
        se64_ahb_release(surf);
        if (hr != SE64_AHB_S_OK || !bb_image) { pthread_mutex_unlock(bridge_lock); se64_ahb_log("backbuffer_vkinfo_failed", hr, 0, 0); se64_ahb_release(interop); return 0; }
        bb_layout &= 0xffffffffull; /* VkImageLayout is 32-bit; the out pointer only fills the low half */
        if (bb_layout != SE64_AHB_VK_IMAGE_LAYOUT_GENERAL && bb_layout != SE64_AHB_VK_IMAGE_LAYOUT_COLOR_ATTACHMENT &&
            bb_layout != SE64_AHB_VK_IMAGE_LAYOUT_SHADER_READ_ONLY && bb_layout != SE64_AHB_VK_IMAGE_LAYOUT_TRANSFER_SRC &&
            bb_layout != SE64_AHB_VK_IMAGE_LAYOUT_PRESENT_SRC) { pthread_mutex_unlock(bridge_lock); se64_ahb_log("backbuffer_layout_unsupported", bb_layout, 0, 0); se64_ahb_release(interop); return 0; }
        se64_ahb_log("backbuffer_layout", bb_layout, 0, 0);
    }
    {
        void *vki = NULL, *vkp = NULL, *vkd = NULL;
        ((void (*)(Se64AhbObj*, void**, void**, void**))se64_ahb_vt(interop, SE64_AHB_IOP_GET_HANDLES))(interop, &vki, &vkp, &vkd);
        pthread_mutex_unlock(bridge_lock);
        se64_ahb.vkinstance = (uint64_t)(uintptr_t)vki;
        se64_ahb.vkphysdev = (uint64_t)(uintptr_t)vkp;
        se64_ahb.vkdevice = (uint64_t)(uintptr_t)vkd;
    }
    ((void (*)(Se64AhbObj*, uint64_t*, uint32_t*))se64_ahb_vt(interop, SE64_AHB_IOP_GET_QUEUE))(interop, &se64_ahb.vkqueue, &se64_ahb.queue_family);
    if (!se64_ahb.vkinstance || !se64_ahb.vkphysdev || !se64_ahb.vkdevice || !se64_ahb.vkqueue) { se64_ahb_log("vk_handles_null", se64_ahb.vkqueue != 0, se64_ahb.queue_family, 0); goto arm_fail; }

    gipa_sym = dlsym(RTLD_DEFAULT, "vkGetInstanceProcAddr");
    if (!gipa_sym) {
        se64_ahb.vklib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (!se64_ahb.vklib) { se64_ahb_log("dlopen_libvulkan_failed", 0, 0, 0); goto arm_fail; }
        gipa_sym = dlsym(se64_ahb.vklib, "vkGetInstanceProcAddr");
    }
    if (!gipa_sym) { se64_ahb_log("dlsym_gipa_failed", 0, 0, 0); goto arm_fail; }
    gipa = (Se64VkProcAddrFn)gipa_sym;
    gdpa = (Se64VkProcAddrFn)gipa(se64_ahb.vkinstance, "vkGetDeviceProcAddr");
    getmemprops = (Se64VkProcAddrFn)gipa(se64_ahb.vkinstance, "vkGetPhysicalDeviceMemoryProperties");
    if (!gdpa || !getmemprops) { se64_ahb_log("vk_instance_resolve_failed", gdpa != NULL, getmemprops != NULL, 0); goto arm_fail; }
    se64_ahb.vkGetPhysicalDeviceMemoryProperties = (Se64VkGetMemPropsFn)getmemprops;

    /* the patched providers enable the AHB + semaphore-fd extensions only
     * under SE64_PRESENT_AHB=1; the device-level entry points exist exactly
     * then (a disabled extension yields NULL). */
    SE64_AHB_RESOLVE(vkGetAndroidHardwareBufferPropertiesANDROID, "vkGetAndroidHardwareBufferPropertiesANDROID");
    if (!se64_ahb.vkGetAndroidHardwareBufferPropertiesANDROID) { /* resolved above; NULL check redundant but explicit */ }
    SE64_AHB_RESOLVE(vkAllocateMemory, "vkAllocateMemory");
    SE64_AHB_RESOLVE(vkFreeMemory, "vkFreeMemory");
    SE64_AHB_RESOLVE(vkCreateImage, "vkCreateImage");
    SE64_AHB_RESOLVE(vkDestroyImage, "vkDestroyImage");
    SE64_AHB_RESOLVE(vkBindImageMemory, "vkBindImageMemory");
    SE64_AHB_RESOLVE(vkCreateSemaphore, "vkCreateSemaphore");
    SE64_AHB_RESOLVE(vkDestroySemaphore, "vkDestroySemaphore");
    SE64_AHB_RESOLVE(vkGetSemaphoreFdKHR, "vkGetSemaphoreFdKHR");
    SE64_AHB_RESOLVE(vkImportSemaphoreFdKHR, "vkImportSemaphoreFdKHR");
    SE64_AHB_RESOLVE(vkCreateCommandPool, "vkCreateCommandPool");
    SE64_AHB_RESOLVE(vkDestroyCommandPool, "vkDestroyCommandPool");
    SE64_AHB_RESOLVE(vkAllocateCommandBuffers, "vkAllocateCommandBuffers");
    SE64_AHB_RESOLVE(vkQueueSubmit, "vkQueueSubmit");
    SE64_AHB_RESOLVE(vkQueueWaitIdle, "vkQueueWaitIdle");
    SE64_AHB_RESOLVE(vkResetCommandBuffer, "vkResetCommandBuffer");
    SE64_AHB_RESOLVE(vkBeginCommandBuffer, "vkBeginCommandBuffer");
    SE64_AHB_RESOLVE(vkEndCommandBuffer, "vkEndCommandBuffer");
    SE64_AHB_RESOLVE(vkCmdPipelineBarrier, "vkCmdPipelineBarrier");
    SE64_AHB_RESOLVE(vkCmdCopyImage, "vkCmdCopyImage");

    se64_ahb.async_fence = 0;
    if (se64_ahb_async_fence_request(getenv("SE64_PRESENT_AHB_ASYNC_FENCE"))) {
        Se64VkFenceCreateFn cf = (Se64VkFenceCreateFn)gdpa(se64_ahb.vkdevice, "vkCreateFence");
        Se64VkDestroy2Fn df = (Se64VkDestroy2Fn)gdpa(se64_ahb.vkdevice, "vkDestroyFence");
        Se64VkWaitFencesFn wf = (Se64VkWaitFencesFn)gdpa(se64_ahb.vkdevice, "vkWaitForFences");
        Se64VkResetFencesFn rf = (Se64VkResetFencesFn)gdpa(se64_ahb.vkdevice, "vkResetFences");
        if (cf && df && wf && rf) {
            se64_ahb.vkCreateFence = cf;
            se64_ahb.vkDestroyFence = df;
            se64_ahb.vkWaitForFences = wf;
            se64_ahb.vkResetFences = rf;
            se64_ahb.async_fence = 1;
            se64_ahb_log("async_fence_armed", 1, 0, 0);
        } else {
            se64_ahb_log("async_fence_unavailable", cf != NULL, wf != NULL, rf != NULL);
        }
    }

    if (pipe(se64_ahb.kick) != 0) { se64_ahb_log("pipe_failed", errno, 0, 0); se64_ahb.kick[0] = se64_ahb.kick[1] = -1; goto arm_fail; }
    flags = fcntl(se64_ahb.kick[0], F_GETFL, 0); (void)fcntl(se64_ahb.kick[0], F_SETFL, flags | O_NONBLOCK);
    flags = fcntl(se64_ahb.kick[1], F_GETFL, 0); (void)fcntl(se64_ahb.kick[1], F_SETFL, flags | O_NONBLOCK);
    flags = fcntl((int)fd, F_GETFL, 0); (void)fcntl((int)fd, F_SETFL, flags | O_NONBLOCK);

    /* pacsblit: a later re-arm (the hook re-runs arm whenever the worker has
     * exited) must not re-initialize a mutex/cond that a queued CS callback
     * of the previous arm may still lock; initialize them once per process. */
    if (!se64_ahb.sync_inited) {
        pthread_condattr_t ca;
        pthread_mutex_init(&se64_ahb.mutex, NULL);
        pthread_condattr_init(&ca);
        (void)pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_init(&se64_ahb.cs_cond, &ca);
        pthread_condattr_destroy(&ca);
        se64_ahb.sync_inited = 1;
    }
    /* pacsblit: the entry point exists only in a provider built with
     * dxvk-se64-presentcb.patch; the bridge loaded it (DT_NEEDED) before the
     * first Present, so RTLD_NOLOAD finds it by soname (bionic skips
     * RTLD_LOCAL libraries for RTLD_DEFAULT, hence the handle first). */
    se64_ahb.cs_emit = NULL;
    {
        void* prov = dlopen("libse64_d3d11.so", RTLD_NOW | RTLD_NOLOAD);
        void* sym = prov ? dlsym(prov, "se64_dxvk_emit_host_callback64") : NULL;
#ifdef RTLD_DEFAULT
        if (!sym) sym = dlsym(RTLD_DEFAULT, "se64_dxvk_emit_host_callback64");
#endif
        *(void**)&se64_ahb.cs_emit = sym; /* prov stays referenced (never unloaded) */
    }
    se64_ahb.csblit_env = se64_ahb_csblit_env(getenv("SE64_PRESENT_AHB_CSBLIT"));
    se64_ahb.csq = se64_ahb_csq_parse(getenv("SE64_PRESENT_AHB_CSQ"));
    se64_ahb.csblit_want = se64_ahb.csblit_env > 0;
    se64_ahb.csblit_poll = 0;
    if (se64_ahb.csblit_env < 0) (void)se64_ahb_csblit_path(se64_ahb.csblit_path, sizeof se64_ahb.csblit_path);
    se64_ahb.gpupace_env = se64_ahb_csblit_env(getenv("SE64_PRESENT_AHB_GPU_PACE"));
    se64_ahb.gpupace_want = se64_ahb.gpupace_env > 0;
    se64_ahb.gpupace_path[0] = '\0';
    if (se64_ahb.gpupace_env < 0) {
        char tmp_p[512];
        if (se64_ahb_csblit_path(tmp_p, sizeof tmp_p)) {
            size_t tn = strlen(tmp_p);
            if (tn >= 13 && !strcmp(tmp_p + tn - 13, "se64.pacsblit") && tn - 13 + 13 < sizeof se64_ahb.gpupace_path) {
                memcpy(se64_ahb.gpupace_path, tmp_p, tn - 13);
                memcpy(se64_ahb.gpupace_path + tn - 13, "se64.gpupace", 13);
            }
        }
    }
    se64_ahb_log("csblit_config", se64_ahb.cs_emit != NULL, (unsigned long long)(se64_ahb.csblit_env + 1), se64_ahb.csq);
    se64_ahb.sock = (int)fd;
    se64_ahb.bridge_lock = bridge_lock;
    se64_ahb.device = device;
    se64_ahb.context = context;
    se64_ahb.swapchain = swapchain;
    se64_ahb.interop = interop; /* keeps its own reference */
    se64_ahb.backbuffer_image = bb_image;
    se64_ahb.backbuffer_layout = (uint32_t)bb_layout;
    se64_ahb.width = desc.width;
    se64_ahb.height = desc.height;
    se64_ahb.dst_w = desc.width;
    se64_ahb.dst_h = desc.height;
    se64_ahb.gdpa = gdpa;
    se64_present_ahb_ring_init(&se64_ahb.ring, desc.width, desc.height);
    for (i = 0; i < SE64_PRESENT_AHB_SLOTS; ++i) se64_ahb.release_fd[i] = -1;
    se64_ahb.shm_current = 1; /* the app set SE64_FRAME_SHM before exec */
    se64_ahb.want_shm = 0;    /* first hook Present unsets it before the bridge runs */
    {
        const char* shm = getenv("SE64_FRAME_SHM");
        if (shm && *shm && strlen(shm) < sizeof se64_ahb.shm_path) {
            snprintf(se64_ahb.shm_path, sizeof se64_ahb.shm_path, "%s", shm);
            se64_ahb.shm_saved = 1;
        }
    }
    if (pthread_create(&se64_ahb.worker, NULL, se64_ahb_worker, NULL) != 0) {
        se64_ahb_log("worker_start_failed", 0, 0, 0);
        close(se64_ahb.kick[0]); se64_ahb.kick[0] = -1;
        close(se64_ahb.kick[1]); se64_ahb.kick[1] = -1;
        se64_ahb.sock = -1;
        se64_ahb.interop = NULL;
        /* pacsblit: mutex/cs_cond stay initialized (sync_inited) for a later arm */
        goto arm_fail;
    }
    pthread_detach(se64_ahb.worker);
    se64_ahb.worker_started = 1;
    if (se64_ahb.shm_saved) se64_ahb_write_shm_header_stub(se64_ahb.shm_path, desc.width, desc.height);
    se64_present_ahb_encode(&hello, SE64_PRESENT_AHB_OP_HELLO);
    hello.width = desc.width;
    hello.height = desc.height;
    if (se64_ahb_send_msg(se64_ahb.sock, &hello, -1) < 0) { se64_ahb_disarm(0, "send_hello_error", 0); return 0; }
    se64_ahb_log("armed", desc.width, desc.height, (unsigned long long)(uintptr_t)provider);
    return 1;

arm_fail:
    if (se64_ahb.vklib) { dlclose(se64_ahb.vklib); se64_ahb.vklib = NULL; }
    se64_ahb_release(interop);
    return 0;
}

/* Record + submit the blit for one slot on DXVK's graphics queue. Present
 * thread (legacy) or DXVK's CS thread (cs_mode, from se64_ahb_cs_callback;
 * never both at once: the Present thread drains every outstanding callback
 * before a legacy blit, so the command pool and the per-slot objects keep a
 * single user); returns 0 on success (fd written to *out_fd).
 * cs_mode: no FlushRenderingCommands (the callback already runs behind the
 * frame's flushCommandList on the CS thread, so a CS drain is both useless and
 * a self-deadlock), and the post-blit WAR execution barrier on the single
 * offscreen backbuffer is always recorded. */
static int se64_ahb_blit_submit(uint32_t slot, uint64_t frame, int* out_fd, int cs_mode) {
    Se64VkExportSem exp;
    Se64VkSemCreate sc;
    Se64VkSemGetFd gf;
    Se64VkImportSemFd isf;
    Se64VkCmdBufBegin begin;
    Se64VkMemoryBarrierWire barrier;
    Se64VkImageCopy copy;
    Se64VkSubmitInfo submit;
    uint64_t sig_sem = 0;
    uint64_t wait_sems[1];
    uint32_t wait_stages[1];
    uint64_t cmd_sems[1];
    uint64_t signal_sems[1];
    int fd = -1, wait_valid = 0;
    struct timespec t0, t1;
    uint64_t dt;

    *out_fd = -1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    /* ahbfence: when reusing slot i, wait ONLY on slot i's PREVIOUS submission
     * (from 2..3 frames ago, already released by SurfaceFlinger) before
     * re-importing acquire_sem[i], resetting cmdbuf[i], or reusing
     * signal_sem[i]. NEVER waits on the current frame's GPU work! */
    if (se64_ahb.async_fence && se64_ahb.slot_fence_pending[slot]) {
        if (se64_ahb.vkWaitForFences(se64_ahb.vkdevice, 1u, &se64_ahb.slot_fence[slot], 1u, UINT64_C(2000000000)) != SE64_AHB_VK_SUCCESS ||
            se64_ahb.vkResetFences(se64_ahb.vkdevice, 1u, &se64_ahb.slot_fence[slot]) != SE64_AHB_VK_SUCCESS) {
            se64_ahb_disarm(0, "slot_fence_wait_failed", slot);
            return -1;
        }
        se64_ahb.slot_fence_pending[slot] = 0;
        pthread_mutex_lock(&se64_ahb.mutex);
        ++se64_ahb.slot_fence_waits;
        pthread_mutex_unlock(&se64_ahb.mutex);
    }

    /* import the compositor release fence for this slot, if the app sent one */
    pthread_mutex_lock(&se64_ahb.mutex);
    if (se64_ahb.release_fd[slot] >= 0) {
        int rfd = se64_ahb.release_fd[slot];
        se64_ahb.release_fd[slot] = -1;
        pthread_mutex_unlock(&se64_ahb.mutex);
        memset(&isf, 0, sizeof isf);
        isf.sType = SE64_AHB_VK_ST_IMPORT_SEM_FD;
        isf.semaphore = se64_ahb.acquire_sem[slot];
        isf.flags = SE64_AHB_VK_SEMAPHORE_IMPORT_TEMPORARY;
        isf.handleType = SE64_AHB_VK_EXT_SEM_SYNC_FD;
        isf.fd = rfd;
        if (se64_ahb.vkImportSemaphoreFdKHR(se64_ahb.vkdevice, &isf) == SE64_AHB_VK_SUCCESS) {
            wait_valid = 1;
        } else {
            close(rfd);
            pthread_mutex_lock(&se64_ahb.mutex);
            ++se64_ahb.release_fd_drops;
            pthread_mutex_unlock(&se64_ahb.mutex);
        }
    } else {
        pthread_mutex_unlock(&se64_ahb.mutex);
    }

    /* exportable binary semaphore signalled by the submit: persistent per-slot
     * under async_fence (zero per-frame alloc/destroy & no VUID-05149), or
     * legacy per-frame create/destroy when OFF */
    if (se64_ahb.async_fence) {
        sig_sem = se64_ahb.signal_sem[slot];
    } else {
        memset(&exp, 0, sizeof exp);
        exp.sType = SE64_AHB_VK_ST_EXPORT_SEM;
        exp.handleTypes = SE64_AHB_VK_EXT_SEM_SYNC_FD;
        memset(&sc, 0, sizeof sc);
        sc.sType = SE64_AHB_VK_ST_SEM_CREATE;
        sc.pNext = &exp;
        if (se64_ahb.vkCreateSemaphore(se64_ahb.vkdevice, &sc, NULL, &sig_sem) != SE64_AHB_VK_SUCCESS) {
            se64_ahb_log("signal_sem_create_failed", slot, frame, 0);
            return -1;
        }
    }

    memset(&begin, 0, sizeof begin);
    begin.sType = SE64_AHB_VK_ST_CMDBUF_BEGIN;
    begin.flags = SE64_AHB_VK_CMDBUF_ONE_TIME;
    if (se64_ahb.vkResetCommandBuffer(se64_ahb.cmdbuf[slot], 0) != SE64_AHB_VK_SUCCESS ||
        se64_ahb.vkBeginCommandBuffer(se64_ahb.cmdbuf[slot], &begin) != SE64_AHB_VK_SUCCESS) {
        if (!se64_ahb.async_fence) se64_ahb.vkDestroySemaphore(se64_ahb.vkdevice, sig_sem, NULL);
        se64_ahb_disarm(0, "cmdbuf_begin_failed", slot);
        return -1;
    }
    /* memory visibility only: copy path uses TRANSFER; fsr/rot record their own image barrier */
    if (!se64_ahb.fsr.active && !se64_ahb.rot.mode) {
        memset(&barrier, 0, sizeof barrier);
        barrier.sType = SE64_AHB_VK_ST_MEM_BARRIER;
        barrier.srcAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_TRANSFER_WRITE;
        barrier.dstAccessMask = SE64_AHB_VK_ACCESS_TRANSFER_READ | SE64_AHB_VK_ACCESS_TRANSFER_WRITE;
        se64_ahb.vkCmdPipelineBarrier(se64_ahb.cmdbuf[slot],
            SE64_AHB_VK_STAGE_COLOR_ATTACHMENT_OUTPUT | SE64_AHB_VK_STAGE_TRANSFER,
            SE64_AHB_VK_STAGE_TRANSFER, 0 /* dependency flags */,
            1, &barrier, 0, NULL, 0, NULL);
    }
    memset(&copy, 0, sizeof copy);
    copy.srcSubresource.aspectMask = SE64_AHB_VK_ASPECT_COLOR;
    copy.srcSubresource.layerCount = 1;
    copy.dstSubresource.aspectMask = SE64_AHB_VK_ASPECT_COLOR;
    copy.dstSubresource.layerCount = 1;
    copy.extent.width = se64_ahb.width;
    copy.extent.height = se64_ahb.height;
    copy.extent.depth = 1;
    if (se64_ahb.fsr.active) {
        se64_ahb_fsr_record(&se64_ahb.fsr, se64_ahb.cmdbuf[slot], slot, se64_ahb.backbuffer_image, se64_ahb.backbuffer_layout);
        if ((se64_ahb.async_fence || cs_mode) && se64_ahb.backbuffer_layout == se64_ahb.fsr.sample_layout) {
            /* WAR execution barrier: order FSR fragment reads before Frame N+1 writes to DXVK's single backbuffer */
            se64_ahb.vkCmdPipelineBarrier(se64_ahb.cmdbuf[slot], SE64_AHB_VK_STAGE_FRAGMENT_SHADER, SE64_AHB_VK_STAGE_ALL_COMMANDS, 0, 0, NULL, 0, NULL, 0, NULL);
        }
    } else if (se64_ahb.rot.mode) {
        se64_ahb_rot_record(&se64_ahb.rot, se64_ahb.cmdbuf[slot], slot, se64_ahb.backbuffer_image, se64_ahb.backbuffer_layout);
        if ((se64_ahb.async_fence || cs_mode) && se64_ahb.backbuffer_layout == se64_ahb.rot.sample_layout) {
            /* WAR execution barrier: order ROT fragment reads before Frame N+1 writes to DXVK's single backbuffer */
            se64_ahb.vkCmdPipelineBarrier(se64_ahb.cmdbuf[slot], SE64_AHB_VK_STAGE_FRAGMENT_SHADER, SE64_AHB_VK_STAGE_ALL_COMMANDS, 0, 0, NULL, 0, NULL, 0, NULL);
        }
    } else {
        /* present4: DXVK keeps the backbuffer in its own default layout (arm P4: 5 = SHADER_READ_ONLY).
         * Transition default -> TRANSFER_SRC, copy, transition back to the default layout inside THIS
         * submission, so DXVK's layout tracking is unchanged when its next command list runs. */
        uint32_t L = se64_ahb.backbuffer_layout;
        int tr = (L != SE64_AHB_VK_IMAGE_LAYOUT_GENERAL && L != SE64_AHB_VK_IMAGE_LAYOUT_TRANSFER_SRC);
        Se64VkImageBarrierWire ib;
        uint32_t src_layout = tr ? SE64_AHB_VK_IMAGE_LAYOUT_TRANSFER_SRC : L;
        if (tr) {
            memset(&ib, 0, sizeof ib);
            ib.sType = SE64_AHB_VK_ST_IMAGE_BARRIER;
            ib.srcAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_TRANSFER_WRITE;
            ib.dstAccessMask = SE64_AHB_VK_ACCESS_TRANSFER_READ;
            ib.oldLayout = L; ib.newLayout = SE64_AHB_VK_IMAGE_LAYOUT_TRANSFER_SRC;
            ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = SE64_AHB_VK_QUEUE_FAMILY_IGNORED;
            ib.image = se64_ahb.backbuffer_image;
            ib.subresourceRange.aspectMask = SE64_AHB_VK_ASPECT_COLOR;
            ib.subresourceRange.levelCount = 1; ib.subresourceRange.layerCount = 1;
            se64_ahb.vkCmdPipelineBarrier(se64_ahb.cmdbuf[slot], SE64_AHB_VK_STAGE_ALL_COMMANDS, SE64_AHB_VK_STAGE_TRANSFER, 0,
                0, NULL, 0, NULL, 1, &ib);
        }
        se64_ahb.vkCmdCopyImage(se64_ahb.cmdbuf[slot],
            se64_ahb.backbuffer_image, src_layout,
            se64_ahb.image[slot], SE64_AHB_VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        if (tr) {
            ib.srcAccessMask = SE64_AHB_VK_ACCESS_TRANSFER_READ;
            ib.dstAccessMask = SE64_AHB_VK_ACCESS_COLOR_ATTACHMENT_WRITE | SE64_AHB_VK_ACCESS_SHADER_READ | SE64_AHB_VK_ACCESS_TRANSFER_WRITE;
            ib.oldLayout = SE64_AHB_VK_IMAGE_LAYOUT_TRANSFER_SRC; ib.newLayout = L;
            se64_ahb.vkCmdPipelineBarrier(se64_ahb.cmdbuf[slot], SE64_AHB_VK_STAGE_TRANSFER, SE64_AHB_VK_STAGE_ALL_COMMANDS, 0,
                0, NULL, 0, NULL, 1, &ib);
        } else if (se64_ahb.async_fence || cs_mode) {
            /* WAR execution barrier when backbuffer stays in GENERAL/TRANSFER_SRC */
            se64_ahb.vkCmdPipelineBarrier(se64_ahb.cmdbuf[slot], SE64_AHB_VK_STAGE_TRANSFER, SE64_AHB_VK_STAGE_ALL_COMMANDS, 0,
                0, NULL, 0, NULL, 0, NULL);
        }
    }
    if (se64_ahb.vkEndCommandBuffer(se64_ahb.cmdbuf[slot]) != SE64_AHB_VK_SUCCESS) {
        if (!se64_ahb.async_fence) se64_ahb.vkDestroySemaphore(se64_ahb.vkdevice, sig_sem, NULL);
        se64_ahb_disarm(0, "cmdbuf_end_failed", slot);
        return -1;
    }

    /* the interop contract: flush D3D (under the bridge lock) so this frame's
     * work is submitted, then lock the queue while we submit our own */
    if (!cs_mode) {
        pthread_mutex_lock(se64_ahb.bridge_lock);
        ((void (*)(Se64AhbObj*))se64_ahb.interop->vt[SE64_AHB_IOP_FLUSH])(se64_ahb.interop);
        pthread_mutex_unlock(se64_ahb.bridge_lock);
    }
    /* cs_mode: LockSubmissionQueue = DxvkSubmissionQueue::synchronize (the
     * submit thread has vkQueueSubmit-ed every command list the CS thread
     * handed it, i.e. frame N) + the device queue lock */
    ((void (*)(Se64AhbObj*))se64_ahb.interop->vt[SE64_AHB_IOP_LOCK_QUEUE])(se64_ahb.interop);
    {
        uint64_t submit_fence = se64_ahb.async_fence ? se64_ahb.slot_fence[slot] : 0;
        memset(&submit, 0, sizeof submit);
        submit.sType = SE64_AHB_VK_ST_SUBMIT;
        if (wait_valid) {
            wait_sems[0] = se64_ahb.acquire_sem[slot];
            wait_stages[0] = SE64_AHB_VK_STAGE_ALL_COMMANDS;
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = wait_sems;
            submit.pWaitDstStageMask = wait_stages;
        }
        cmd_sems[0] = se64_ahb.cmdbuf[slot];
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = cmd_sems;
        signal_sems[0] = sig_sem;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = signal_sems;
        if (se64_ahb.vkQueueSubmit(se64_ahb.vkqueue, 1, &submit, submit_fence) != SE64_AHB_VK_SUCCESS) {
            ((void (*)(Se64AhbObj*))se64_ahb.interop->vt[SE64_AHB_IOP_UNLOCK_QUEUE])(se64_ahb.interop);
            if (!se64_ahb.async_fence) se64_ahb.vkDestroySemaphore(se64_ahb.vkdevice, sig_sem, NULL);
            se64_ahb_disarm(0, "queue_submit_failed", slot);
            return -1;
        }
        if (se64_ahb.async_fence) se64_ahb.slot_fence_pending[slot] = 1;
    }
    ((void (*)(Se64AhbObj*))se64_ahb.interop->vt[SE64_AHB_IOP_UNLOCK_QUEUE])(se64_ahb.interop);

    memset(&gf, 0, sizeof gf);
    gf.sType = SE64_AHB_VK_ST_GET_SEM_FD;
    gf.semaphore = sig_sem;
    gf.handleType = SE64_AHB_VK_EXT_SEM_SYNC_FD;
    if (se64_ahb.vkGetSemaphoreFdKHR(se64_ahb.vkdevice, &gf, &fd) != SE64_AHB_VK_SUCCESS || fd < 0) {
        if (!se64_ahb.async_fence) se64_ahb.vkDestroySemaphore(se64_ahb.vkdevice, sig_sem, NULL);
        se64_ahb_disarm(0, "sem_fd_export_failed", slot);
        return -1;
    }
    /* Legacy OFF destroys sig_sem immediately; async_fence retains the
     * persistent per-slot signal_sem[slot] (reused only after slot_fence[slot]
     * completes, eliminating VUID-vkDestroySemaphore-semaphore-05149). */
    if (!se64_ahb.async_fence) se64_ahb.vkDestroySemaphore(se64_ahb.vkdevice, sig_sem, NULL);

    clock_gettime(CLOCK_MONOTONIC, &t1);
    dt = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000u + (uint64_t)(t1.tv_nsec - t0.tv_nsec);
    pthread_mutex_lock(&se64_ahb.mutex);
    se64_ahb.blit_ns += dt;
    if (dt > se64_ahb.blit_max_ns) se64_ahb.blit_max_ns = dt;
    se64_ahb.acquire_valid[slot] = wait_valid;
    pthread_mutex_unlock(&se64_ahb.mutex);
    *out_fd = fd;
    return 0;
}

static uint64_t se64_ahb_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

/* send FRAME for a finished blit + advance the ring. Caller holds
 * se64_ahb.mutex; returns -1 on a socket error (caller disarms after
 * unlocking). Closes fd in every case. */
static int se64_ahb_deliver_locked(uint32_t slot, uint64_t frame, int fd) {
    int delivered = 0, err = 0;
    if (se64_ahb.armed && se64_ahb.display_active && se64_ahb.sock >= 0) {
        Se64PresentAhbMessage m;
        int rc;
        se64_present_ahb_encode(&m, SE64_PRESENT_AHB_OP_FRAME);
        m.slot = slot;
        m.frame = frame;
        if (fd >= 0) m.fence = 0; /* an fd accompanies this message */
        rc = se64_ahb_send_msg(se64_ahb.sock, &m, fd);
        if (rc < 0) err = 1;
        else if (rc == 1) delivered = 1;
        /* POSIX SCM_RIGHTS duplicates fd to the peer; sender MUST still close(fd) below. */
    }
    if (fd >= 0) close(fd);
    if (err) return -1;
    se64_present_ahb_ring_sent(&se64_ahb.ring, slot, frame, (uint64_t)se64_ahb_now_ms(), delivered);
    return 0;
}

/* pacsblit: runs ON DXVK's CS THREAD, in CS-stream order, right behind the
 * Present's flushCommandList. Never takes bridge_lock (the Present thread may
 * hold it while DXVK waits for this thread); takes se64_ahb.mutex only while
 * holding no queue lock (disarm order: mutex -> queue lock). */
static void se64_ahb_cs_callback(void* user, uint64_t token) {
    uint32_t slot = (uint32_t)(token & 0xffu);
    uint64_t frame = token >> 8;
    uint64_t t0 = se64_ahb_now_ns(), dt;
    int fd = -1, ok, send_err = 0;
    (void)user;
    pthread_mutex_lock(&se64_ahb.mutex);
    if (!se64_ahb.armed || se64_ahb.failed || slot >= SE64_PRESENT_AHB_SLOTS) {
        ++se64_ahb.cs_noop;
        ++se64_ahb.cs_done;
        pthread_cond_broadcast(&se64_ahb.cs_cond);
        pthread_mutex_unlock(&se64_ahb.mutex);
        return;
    }
    se64_ahb.cs_busy = 1;
    se64_ahb.cs_thread = pthread_self();
    pthread_mutex_unlock(&se64_ahb.mutex);

    ok = se64_ahb_blit_submit(slot, frame, &fd, 1) == 0; /* disarms itself on failure */

    pthread_mutex_lock(&se64_ahb.mutex);
    se64_ahb.cs_busy = 0;
    if (ok) {
        if (se64_ahb_deliver_locked(slot, frame, fd) < 0) send_err = 1;
        fd = -1;
        ++se64_ahb.cs_frames;
        dt = se64_ahb_now_ns() - t0;
        se64_ahb.cs_blit_ns += dt;
        if (dt > se64_ahb.cs_blit_max_ns) se64_ahb.cs_blit_max_ns = dt;
    }
    ++se64_ahb.cs_done;
    pthread_cond_broadcast(&se64_ahb.cs_cond);
    pthread_mutex_unlock(&se64_ahb.mutex);
    if (fd >= 0) close(fd);
    if (send_err) se64_ahb_disarm(0, "send_frame_error", frame);
}

/* live switch: probe the run-dir files every 64 presents (se64.pacsblit + se64.gpupace) */
static void se64_ahb_csblit_update(void) {
    int want;
    if (se64_ahb.csblit_poll) { --se64_ahb.csblit_poll; return; }
    se64_ahb.csblit_poll = 63;
    if (se64_ahb.csblit_env < 0 && se64_ahb.csblit_path[0]) {
        want = access(se64_ahb.csblit_path, F_OK) == 0;
        if (want != se64_ahb.csblit_want) {
            se64_ahb.csblit_want = want;
            ++se64_ahb.cs_switches;
            se64_ahb_log("csblit_switch", (unsigned long long)want, se64_ahb.cs_emit != NULL, se64_ahb.ring.presents);
        }
    }
    if (se64_ahb.gpupace_env < 0 && se64_ahb.gpupace_path[0]) {
        want = access(se64_ahb.gpupace_path, F_OK) == 0;
        if (want != se64_ahb.gpupace_want) {
            se64_ahb.gpupace_want = want;
            se64_ahb_log("gpupace_switch", (unsigned long long)want, se64_ahb.gpupace_waits, se64_ahb.ring.presents);
        }
    }
}

/* Present thread; caller holds se64_ahb.mutex. Waits while more than `limit`
 * CS callbacks are in flight (limit 0 = drain all before a legacy blit). */
static void se64_ahb_cs_wait_locked(uint64_t limit) {
    uint64_t t0 = 0;
    int waited = 0;
    while (se64_ahb.armed && !se64_ahb.failed && se64_ahb.cs_emitted - se64_ahb.cs_done > limit) {
        struct timespec ts;
        if (!waited) { waited = 1; t0 = se64_ahb_now_ns(); }
        clock_gettime(CLOCK_MONOTONIC, &ts);
        ts.tv_sec += 2;
        if (pthread_cond_timedwait(&se64_ahb.cs_cond, &se64_ahb.mutex, &ts) == ETIMEDOUT)
            se64_ahb_log("csblit_wait_slow", se64_ahb.cs_emitted, se64_ahb.cs_done, limit);
    }
    if (waited) { ++se64_ahb.cs_waits; se64_ahb.cs_wait_ns += se64_ahb_now_ns() - t0; }
}

static void se64_present_ahb_hook(void* provider, uint32_t interval, pthread_mutex_t* bridge_lock) {
    int slot;
    int fd = -1;
    int cs;
    uint64_t frame, h0, dt;
    (void)interval;
    if (!se64_ahb.worker_started) {
        if (!se64_ahb_arm(provider, bridge_lock)) { se64_ahb.failed = 1; return; }
    }
    /* apply display mode to the frozen bridge env (Present thread only) */
    if (se64_ahb.want_shm != se64_ahb.shm_current) {
        if (se64_ahb.want_shm) {
            if (se64_ahb.shm_saved) setenv("SE64_FRAME_SHM", se64_ahb.shm_path, 1);
            se64_ahb.shm_current = 1;
        } else {
            unsetenv("SE64_FRAME_SHM");
            se64_ahb.shm_current = 0;
        }
    }
    if (se64_ahb.failed || !se64_ahb.armed) return;
    h0 = se64_ahb_now_ns();
    se64_ahb_csblit_update();
    cs = se64_ahb.csblit_want && se64_ahb.cs_emit != NULL;

    pthread_mutex_lock(&se64_ahb.mutex);
    /* csblit: at most csq frames handed to the CS thread; legacy: none (the
     * command pool / per-slot objects must have a single user again) */
    se64_ahb_cs_wait_locked(cs ? (uint64_t)se64_ahb.csq - 1u : 0u);
    if (!se64_ahb.armed || se64_ahb.failed) { pthread_mutex_unlock(&se64_ahb.mutex); return; }
    if (se64_ahb.gpupace_want && se64_ahb.display_active &&
        se64_ahb.ring.state[se64_ahb.ring.fill_cursor % SE64_PRESENT_AHB_SLOTS] != SE64_PRESENT_AHB_SLOT_FREE) {
        struct timespec dl;
        uint64_t w0 = se64_ahb_now_ns();
        clock_gettime(CLOCK_MONOTONIC, &dl);
        dl.tv_nsec += 40000000L;
        if (dl.tv_nsec >= 1000000000L) { dl.tv_sec += 1; dl.tv_nsec -= 1000000000L; }
        while (se64_ahb.armed && !se64_ahb.failed && se64_ahb.display_active &&
               se64_ahb.ring.state[se64_ahb.ring.fill_cursor % SE64_PRESENT_AHB_SLOTS] != SE64_PRESENT_AHB_SLOT_FREE) {
            if (pthread_cond_timedwait(&se64_ahb.cs_cond, &se64_ahb.mutex, &dl) == ETIMEDOUT) break;
        }
        ++se64_ahb.gpupace_waits;
        se64_ahb.gpupace_wait_ns += se64_ahb_now_ns() - w0;
        if (!se64_ahb.armed || se64_ahb.failed) { pthread_mutex_unlock(&se64_ahb.mutex); return; }
    }
    slot = se64_present_ahb_ring_pick(&se64_ahb.ring);
    frame = se64_ahb.ring.presents;
    if (slot >= 0 && cs) ++se64_ahb.cs_emitted;
    pthread_mutex_unlock(&se64_ahb.mutex);
    if (slot < 0) return; /* ring full: dropped, counted */

    if (cs) {
        int rc;
        /* Flush (non-blocking; normally a no-op right after the bridge
         * Present's own Flush - it guarantees the frame's flushCommandList
         * precedes the callback even if the swapchain returned before its
         * Flush), then queue the callback behind it. */
        pthread_mutex_lock(bridge_lock);
        ((void (*)(Se64AhbObj*))se64_ahb.context->vt[SE64_AHB_CTX_FLUSH])(se64_ahb.context);
        rc = se64_ahb.cs_emit((void*)se64_ahb.context, se64_ahb_cs_callback, NULL, (frame << 8) | (uint64_t)(uint32_t)slot);
        pthread_mutex_unlock(bridge_lock);
        if (rc == 0) {
            dt = se64_ahb_now_ns() - h0;
            pthread_mutex_lock(&se64_ahb.mutex);
            ++se64_ahb.hook_calls; se64_ahb.hook_ns += dt; if (dt > se64_ahb.hook_max_ns) se64_ahb.hook_max_ns = dt;
            pthread_mutex_unlock(&se64_ahb.mutex);
            return;
        }
        /* refused (cannot happen with a valid immediate context): this frame
         * and every later one take the synchronous path */
        pthread_mutex_lock(&se64_ahb.mutex);
        --se64_ahb.cs_emitted;
        ++se64_ahb.cs_emit_fail;
        se64_ahb.cs_emit = NULL;
        pthread_mutex_unlock(&se64_ahb.mutex);
        se64_ahb_log("csblit_emit_refused", (unsigned long long)rc, frame, 0);
    }

    if (se64_ahb_blit_submit((uint32_t)slot, frame, &fd, 0) != 0) return; /* disarmed */

    pthread_mutex_lock(&se64_ahb.mutex);
    if (se64_ahb_deliver_locked((uint32_t)slot, frame, fd) < 0) {
        pthread_mutex_unlock(&se64_ahb.mutex);
        se64_ahb_disarm(0, "send_frame_error", frame);
        return;
    }
    dt = se64_ahb_now_ns() - h0;
    ++se64_ahb.hook_calls; se64_ahb.hook_ns += dt; if (dt > se64_ahb.hook_max_ns) se64_ahb.hook_max_ns = dt;
    pthread_mutex_unlock(&se64_ahb.mutex);
}

#endif /* SE64_PRESENT_AHB_DRIVER64_H */
