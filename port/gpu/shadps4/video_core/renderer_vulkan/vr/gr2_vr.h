// SPDX-License-Identifier: GPL-2.0-or-later
// flat2vr harness: OpenXR output for the Vulkan renderer (stage 1: the finished frame on a floating screen).
// Opt-in with GR2_VR=1. Everything VR lives in renderer_vulkan/vr/; the renderer's own files call in at a few
// points marked "VR:". The OpenXR runtime comes from the loader (XR_RUNTIME_JSON picks e.g. the simulator).
// Design reference: the community-vr branch of hookmanuk/uncharted_pc (vr_openxr.cpp), trimmed to what GR2 needs.
#pragma once

#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan::Vr {

/// An OpenXR instance and headset system exist (made by the first call to InstanceExtensions).
bool Active();

/// The Vulkan instance / device extensions the runtime needs. The first call makes the OpenXR instance.
const std::vector<const char*>& InstanceExtensions();
const std::vector<const char*>& DeviceExtensions(VkInstance instance, VkPhysicalDevice physical_device);

/// Device creation: how many queues of the graphics family to create (`used` for the renderer, one more for the
/// headset's own so OpenXR never needs the game's queue lock). Remembers which index the headset gets.
u32 QueueCount(VkPhysicalDevice physical_device, u32 queue_family, u32 used);

/// After the Vulkan device exists: creates the session and starts the headset's frame thread.
void OnDeviceCreated(VkInstance instance, VkPhysicalDevice physical_device, VkDevice device, u32 queue_family);

/// Presenter, PrepareFrame, after the post pass wrote `frame` (General layout), before the flush: copies it into
/// the next screen image of the ring. SubmitFrame, after the flush: publishes it (the GPU work's timeline tick).
/// `layout`: the image's layout for transfer reads (General for the presenter's frame, TransferSrcOptimal for the
/// guest's display buffer); `srgb`: the image's format is an sRGB one (then the ring is sRGB too: the blit re-encodes).
void RecordFrame(vk::CommandBuffer cmd, vk::Image frame, vk::ImageLayout layout, u32 width, u32 height, bool srgb, bool rgba_ring = false,
                 bool stereo_layers = false);
/// `rgba_ring`: keep the bytes in the image's own RGBA byte order (the buffer's real order is BGRA: a ring in the swapchain's
/// BGRA order would swap red and blue). The image is scaled to GR2_VR_EYE_HEIGHT (default: its own size).
/// Whether the headset wants the guest's display buffer at the game's own size (VR on; GR2_VR_WINDOW_FRAME=1: no).
bool WantsDisplayBuffer();
void SubmitFrame(VkSemaphore semaphore, u64 tick);

/// Whether the game is drawing a 3D scene this frame (camera constants seen); the screen floats otherwise.
/// Called once per displayed frame (a 3D scene frame = NoteCamera saw the camera constants).
void SetSceneActive(bool active);

/// Every copy of the game's 352-byte scene constants (read only: the game's camera is never modified, the head steers
/// it through the right stick): notes the camera for the stick loop and the headset layer's pose and field of view.
void NoteCamera(const float* constants);

/// Rasterizer, per graphics draw: the scale (< 1) to apply to this vertex shader's UI draws (clip x/y around the
/// centre, so the HUD is not cropped by the layer's zoom), or 0 for no scaling. GR2_VR_UI_SCALE / GR2_VR_UI_VS.
float UiScale(u64 vs_hash, u32 target_width, u32 target_height);
/// The same draws' full transform (12 floats: three rows (a, b, c, 0), (x, y, 1) -> (X, Y, W)): a uniform scale, or with the
/// head camera (camera_mode "head", hud "world") the HUD drawn where the game's camera looks. False: leave the draw alone.
bool UiTransform(u64 vs_hash, u32 target_width, u32 target_height, float* rows);

/// Development: per-second statistics of graphics draws by render target size (HARNESS_DRAWSTATS=1): `on` is whether
/// SceneClip switched the head transform on for the draw.
/// Development: while C:\temp\harness\dumpcb.flag armed a dump, every constant buffer copied for the next two frames is
/// written (as floats) to C:\temp\harness\cb_dump.txt.
void DumpConstants(u64 stage_hash, u32 slot, const void* data, u64 size);
void NoteDraw(u32 width, u32 height, bool depth, bool on, u64 vs_hash);
/// Development (flag file passlog.flag): the next frame's draws (kind 'd') and dispatches ('c') in order.
/// Development (skip.txt): this shader's draws (kind 'p' pixel, 'v' vertex) or dispatches ('c') are not run.
bool SkipPass(char kind, u64 hash);
void PassLog(char kind, u64 a, u64 b, u32 w, u32 h, u32 mrt, bool depth);

} // namespace Vulkan::Vr
