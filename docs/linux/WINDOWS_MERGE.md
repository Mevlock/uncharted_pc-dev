# Merging feature/linux into the Windows line

For the Windows session. `feature/linux` (pushed as `ci/linux-test` on Mevlock/uncharted_pc-dev) is
`test/0.3.6.69-test2` plus 41 Linux commits. The goal is one branch that builds both: each `v*` tag then gives the
Windows zip (build.yml) and the Linux AppImage (linux.yml, which adds its files to the release build.yml makes).

## Summary

A line-by-line review of all 79 changed files (an unifdef pass with `_WIN32` defined over the 38 C/C++ files,
base against branch, plus the other diffs read by hand) found **no change to default Windows behaviour**. Every
shared hunk is one of these:

- inside a platform guard (`#ifndef _WIN32`, `OperatingSystem.IsWindows()`, `os.name != 'nt'`, JS `HOST === 'linux'`)
- behind an env var that is unset by default
- the same code on Windows (helpers wrapping the same Win32 calls)
- comments, includes or `#define _GNU_SOURCE`

Nothing here has been **compiled on MinGW** yet. That is what to check.

## Check on Windows

| # | Change | Risk | Check |
|---|---|---|---|
| 1 | New `vk_present_log.cpp` (09159a0c, b9b4c069) is picked up by `GLOB_RECURSE` into bbgpu. The hooks are in vk_platform, vk_instance and vk_swapchain. It is inert without `BB_PRESENT_LOG`: the swapchain flags stay `{}` and `PresentNext` returns its input. With vulkan-headers ≥ 1.4.335 (`VK_EXT_present_timing`) the full code compiles on MinGW for the first time; older headers get a stub. | build: medium | Clean CI build. Then one run with `BB_PRESENT_LOG=C:\tmp\p.csv`, with Reflex on and off: the CSV fills and the game presents normally. |
| 2 | `runtime_info.h` PsColorBuffer: unnamed `u32 : 14` plus `static_assert(offsetof(swizzle)==4 && sizeof==8)` (19c741c7). Under MinGW's MS bitfield rules swizzle was already at byte 4; the filler only makes that explicit for SysV, where it was at byte 3. That mismatch broke Windows-recorded shader lists on Linux (U1 ch1 GPU fault). | low | The build passes the assert. U1 ch1 with the shipped prepared shaders shows no rejected or recompiled variants. |
| 3 | `gpu/CMakeLists.txt`: MiniUPnPc and xbyak moved out of `if(WIN32)` (51bf8778). Same finds and links on Windows. | low | CI build. |
| 4 | `vk_rasterizer.cpp` / `vk_semaphore.cpp`, only with `BB_GPU_CHECKPOINTS=1` (a6e32a7d): the report covers the whole in-flight range and also runs on a stall, not only on device-lost. Whether `vkGetQueueCheckpointDataNV` on a live queue is fine with the Windows NVIDIA driver: unclear. | low, diagnostics only | Optional: one run with `BB_GPU_CHECKPOINTS=1`. |
| 5 | `bbport_hints.cpp` (d2bc2131): VirtualQuery/ReadProcessMemory/WriteProcessMemory moved into helpers, same logic. The writable regions are now listed once before the scan instead of during it. | low | U1 with keyboard and mouse shows the reworded hints. An Xbox pad shows LB/RB and LT/RT in Controls. |
| 6 | `vk_dlss.cpp` (ebe0d359): `OpenModule`/`ModuleSymbol` wrap `LoadLibraryW`/`GetProcAddress`. `Configure` gets `directory.wstring().c_str()`, the same wchar content. | low | DLSS SR plus Frame Generation start on an RTX card ("DLSS:" log lines). |
| 7 | `WinProcess.cs` (06171d30): `Output` is now `Stream?` (still a FileStream on Windows). A libc `kill` import is used only on Unix. | low | The launcher builds, Play shows live log lines, Stop ends the game. |
| 8 | Launcher page: `index.html` inline `html,body{background:#0f0d0a}` (app.css sets the same colour later). `music.js` (c04ea081): on Windows `held` is false; the only difference is no duplicate `cmd('music')` while the track is loading. | none to low | The launcher opens with no flash. Music on/off; start a game and quit: music stops and resumes. |

Added after the review (078836c4): `gpu/third_party/sirit/src/stream.h` gains `#include <cstdlib>` (libc++ 23 no
longer brings in `std::abort`), and `build.sh`'s Linux branch prints a failed GPU build's error lines first. Neither
changes the Windows build.

No Windows effect (details in the review): `src/probe.c` (after unifdef, one declaration moved and comments),
`src/runtime_*.c`, `red_zone.c`, `build.sh` (the MINGW branch exits before any changed line), `dlss_bridge/*`,
`bbport_threads.h`, `bbport_perfmon.cpp`, `bbport_settings.cpp`, `bbport_stack.h` (`BbModuleBase()` is `&__ImageBase`
on Windows), `page_manager.cpp`, `path_util.cpp`, `vk_pipeline_serialization.cpp` (`_wfopen`/`_fseeki64`; the new log
needs `BB_PRELOAD_BINDINGS_LOG=1`), `videoout/driver.cpp` (`BB_FREEZE_EXIT=1` only), `run.py`, `port_options.py`,
`fsr4_opt.py`, the other launcher C# files, `app.js`, `app.css`, `i18n.json`. `.github/workflows/build.yml` and
`packaging/windows/*` are unchanged. `pgo-linux/merged.profdata` (4.9 MB) is Linux only.

## Test checklist (Windows)

1. Clean CI build of the merged branch: build.yml as is (PGO use with `pgo/`, `BB_PGO_MAX_UNMATCHED`). The
   PsColorBuffer assert passes and `vk_present_log.cpp` compiles with the runner's vulkan-headers.
2. DLSS bridge DLL and the launcher (`net10.0-windows`) build.
3. U1 ch1 with prepared shaders: no shader rejections or recompiles; frame time as on 0.3.6.69-test2.
4. U1 keyboard and mouse hints, then an Xbox pad (LB/RB, LT/RT names).
5. DLSS SR + FG with Reflex on RTX; FSR 4 and XeSS presets.
6. Launcher: no white flash, Music toggle, Play/Stop with live log, Steam add, update check, FSR 4 download,
   controller probe.
7. Spot checks: U2, and U3 ch14 on the ship.
8. Optional diagnostics: `BB_PRESENT_LOG` (with and without Reflex), `BB_GPU_CHECKPOINTS=1`.

## Related

- `perf/sun-shadows` needs 1fe6ba1c (on the Linux side, branch `test/sun-shadows-linux`): `#define _GNU_SOURCE` in
  `src/runtime_sunshadow.c`, otherwise `putenv`/`strdup` are undeclared on Linux (-std=c11). This is harmless on
  Windows, as in the other runtime files. Tested on Linux: U1 high ~180 against ~191 FPS; U3 market route at
  3440x1440 completes, 168 FPS.
- Both sessions push to this repo: fetch before working on a shared branch.
