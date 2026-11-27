// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: screenshots of the picture as presented (the game frame, its UI and the port's overlay), read back from the
// swapchain image after the frame's last draw, before its present. For the test scripts (external captures of the
// fullscreen flip-model window come back stale or fail) and for the player (F12).
//
// Requests:
//   BB_SHOT_DIR=<dir>: writing "<name>" into <dir>/request.txt makes the next presented frame <dir>/<name>.png; the
//   request file is deleted once the picture is written (a script waits for that, then for the .png). The file is
//   looked at every 100 ms by the present thread (one stat); nothing else runs without a request.
//   F12: the next presented frame into <BB_SHOT_DIR> (else <BB_GPU_USER_DIR>/screenshots) as shot_<date>_<time>.png.
//   BB_SHOT_SCALE=<0.1-1> (default 1): the picture scaled down by that factor (box filter) before it is written.
// HDR10 swapchains (PQ, Rec. 2020) are tone-mapped to sRGB: the paper white is 1.0, highlights roll off above it.

#pragma once

#include <cstdint>
#include <string>

namespace BbShot {

/// Swapchain formats the readback understands.
enum class Format { Bgra8, Rgba8, A2b10g10r10, A2r10g10b10, Rgba16f };

/// Present thread, once per presented frame: whether a picture is wanted now; `name` is its file path.
bool Take(std::string& path);
/// Present thread: a read-back image (rows `pitch` bytes apart). Converted and written on a thread of its own.
void Store(const void* data, uint32_t width, uint32_t height, uint32_t pitch, Format format, bool hdr10,
           std::string path);
/// The window's key handler: F12 pressed.
void Hotkey();

} // namespace BbShot
