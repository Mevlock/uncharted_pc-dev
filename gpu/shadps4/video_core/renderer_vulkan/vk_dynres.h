// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: dynamic resolution (BB_DYN_RES=1, off by default; the Resistance port's governor, rsx_fsr.inc dynres_tick).
// With the upscale before the post-processing on stand-ins (TemporalUpscaler::EarlyScaled without OwnScene, DLSS or
// FSR 3.1) the scene's stand-ins are drawn at a share of the configured render size that follows the GPU's load: the
// upscaler's resources and its DLSS feature / FSR 3.1 context keep the configured size (their history is kept), each
// frame tells them the size it drew (DLSS: the render subrect; FSR 3.1: renderSize with dynamic resolution on).
//   BB_DYN_RES_FLOOR    the smallest share of the configured size (0.25 .. 0.95, default 0.75)
//   BB_DYN_RES_UP       windows of headroom before a step up (default 3; doubles while steps up are undone)
//   BB_DYN_RES_MAX_FPS  the frame rate aimed at at most (default 72, 0: no cap)
//   BB_DYN_RES_FX       0: no effects stage (default on, the Resistance 2/3 ports' RSX_DYN_RES_FX)
// Effects first: before the scene's size drops, the effect targets drawn during the scene (the stand-ins of the
// game's half- and quarter-size targets: particles and smoke, half-size passes; SceneTargets::SetSize) go to 75%, then
// 50% of their size (never below the console's own size of them), the scene's steps follow with them at 50%; going
// up, the scene recovers first and the effects last. "[dynres] effects A% -> B%".
// The GPU's busy time comes from GpuTimer (timed while this is on). Every ~1.5 s window votes: a step down (one level
// of 100/87.5/75/62.5/50/37.5/25 %) when the GPU is the limit and the frame rate below the target for two windows, a
// step up when the frame would still fit with room after it. Windows with a load (a frame over 250 ms), under 10
// frames or the upscaler not running (menus, videos) do not vote. Log lines: "[dynres]".

#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_dynres_governor.h"

namespace Vulkan::DynRes {

/// BB_DYN_RES=1 (read once).
bool Enabled();

/// Once per shown frame (the render thread). `eligible`: the frame's scene went through a DLSS / FSR 3.1 upscale on
/// stand-ins (else the window does not vote). `capable`: the upscaler in use takes a smaller frame (DLSS, FSR 3.1):
/// otherwise the full size is kept. `share`: the configured render size over the output size (one axis).
/// `effects_room`: lowering the effects would make some effect target smaller (else no effects stage; read once).
/// Returns the share of the configured render size to draw the next frames at (1: all of it) and the effects' share.
Level Tick(bool eligible, bool capable, double share, bool effects_room);

/// The size to draw at: `scale` of the configured `w` x `h`, a multiple of 8 below the full size (the half-size
/// stand-ins need an even size), at least 64.
void ScaledSize(double scale, u32 w, u32 h, u32& out_w, u32& out_h);

} // namespace Vulkan::DynRes
