# Benchmark (`BB_BENCHMARK`)

A repeatable FPS run built into the game. Local feature (branch `feature/benchmark`); code in
`gpu/shim/bbport_benchmark.cpp`, the start in `gpu/shim/bbport_start.cpp` (see `START.md`).

## Starting it

Set `BB_BENCHMARK` and start the game as usual (launcher, `Play Uncharted.exe u3`, or `run.py` with `BB_EXE`):

| Value | Scene |
|---|---|
| `1` | the default scene of the game started |
| `u1-jungle` | Uncharted 1, checkpoint #6 `amazon-intro` (task `c2d12bf8`, chapter 2) |
| `u2-museum` | Uncharted 2, checkpoint #25 `museum-courtyard-1-gate` (task `c1b6cb9e`, chapter 2) |
| `u3-market` | Uncharted 3, checkpoint #18 `market` (task `14d77ec3`, chapter 2) |

`run.py` takes Uncharted 1 past the collection menu by itself (`BB_SKIP_COLLECTION_MENU=1`).

## What it does

1. The shader cache is checked first. A cache that is not prepared for this game (no shader list for the
   release, no preparation marker for the list, pack and cache versions, or prepared without the object motion
   shaders) ends the game at once with exit code **60** and a `Benchmark: REFUSED: ...` line.
2. The game boots and jumps to the scene's checkpoint the way the in-game Checkpoints page does, in **practice
   mode** (the campaign saves are not written): at the boot, before the title (Uncharted 3 1.02: once the boot has
   read its saves, about 0.6 s after the first frame), else when the title is up and the shader warm-up has finished
   (`START.md`). A black cover hides the picture meanwhile; the controls are held (nothing pressed).
3. It waits for two seconds of gameplay frames, then for **10 s of steady play** (gameplay frames, none over 100 ms;
   at most 40 s, else `settle_timeout` is true in the results).
4. **The turn, 60 s:** the right stick turns the camera once round on the spot. The stick is steered to a schedule
   (360 degrees evenly over the 60 s) by the follow camera's heading (`runtime_mouselook.c`), so the same view is on
   screen at the same moment of every run, whatever the game's stick curve or camera speed. Without a heading (that
   camera's hook missing) the stick stays at the scene's deflection (`pan.steered` false). The player's mouse and
   controller do nothing during the run.
   The one exception: **holding Esc or Options (the keyboard's Enter too) for 1 s stops the run** - the
   game closes at once with exit code 64 and writes no results (the panel says so: `Hold Esc or Options to stop`,
   `Stopping...` while held). On the results screen the same hold only closes the game sooner (exit code 0).
5. Every game frame the presenter shows is measured (the same times as the performance display).
6. The results panel shows for 10 s (centred, larger), the JSON is written, and the game ends the way the main menu's
   Quit does (a save being written finishes first). Exit code **0**.

The window: the performance display's own panel (its look, size and fonts from the menu's Performance display rows)
top left during the run (live FPS, lows, frame-time graph, time left), the results in the middle. The normal
performance display is hidden during the run. Texts go through the menu's translation table (`T()`); they are
English until translated.

## Repeatability

Six U3 market runs on one PC (2026-11-27, 3440x1440 DLAA): 192.6-201.8 fps, mean 198.3, about 1.7 % spread. Within each
run the six 10 s parts keep the same shape (the first and last 10 s slower: the view turns over the busy square) and
move together from run to run, so the difference is between whole runs, not short events in one.
`BB_BENCHMARK_PASSES=<1-5>` turns that many times in one run and writes each pass's average (`pass_avg_fps`, and a
`Benchmark: passes:` log line), to tell repeatability within a run from between runs.

## Exit codes

| Code | Meaning |
|---|---|
| 0 | done, results written |
| 60 | shaders not prepared for this game (nothing measured) |
| 61 | the scene was not reached (no title within 300 s, no play within 120 s of the jump, practice mode could not start) |
| 62 | `BB_BENCHMARK` names no scene, or a scene of another game |
| 63 | checkpoint jumps not supported in this release, or the checkpoint is not in it |
| 64 | stopped by the player (Esc / Options held 1 s): nothing measured, no results file |

## Results file

`<saves folder>/benchmarks/<YYYY-MM-DD_HHMMSS>_u<game>.json` (the saves folder is `BB_GPU_USER_DIR`, by default
`user/` of the install). Written once per finished run (to `.tmp`, then renamed).

```json
{
  "format": 1,
  "result": "done",
  "time": "2026-11-27T14:56:10",
  "scene": "u3-market", "scene_name": "Market", "checkpoint": "market, chapter 2", "task_id": "14d77ec3",
  "game": {"number": 3, "name": "...", "title_id": "CUSA02343", "app_version": "01.02", "game_code": "1.02"},
  "port": {"version": "0.3.6.68-menu-test2", "commit": "4dd740c5"},
  "machine": {"gpu": "NVIDIA GeForce RTX 5080", "gpu_vendor_id": 4318, "driver": "621.40 (NVIDIA, 621.40)", "cpu": "..."},
  "settings": {"render_size": "3440x1440", "output_size": "3440x1440", "scene_size": "", "active_render_size": "3440x1440",
               "window_size": "3440x1440", "fullscreen": "1", "upscaler": "DLSS", "dlss_model": "K",
               "frame_generation": "off", "frame_generation_multiplier": 2, "frame_rate": "240", "fps_limit": "0",
               "present_mode": "Immediate", "low_latency": "2", "frame_pacing": "1", "hdr": "0", "bloom": "0",
               "character_motion": "0", "ultrawide": "auto"},
  "settings_key": "render|output|scene|upscaler|fullscreen|dlss|fg|vblank|limit|present|latency|pacing|hdr|bloom|motion|gpu",
  "pan": {"seconds": 60.0, "degrees": 360.0, "steered": true},
  "settle_timeout": false,
  "frames_not_gameplay": 0,
  "shader_compiles": {"in_play": 0, "background": 0},
  "frames": 11778, "seconds": 60.0,
  "avg_fps": 196.3, "low1_fps": 124.8, "low01_fps": 74.1, "worst_ms": 19.0,
  "p50_ms": 4.9, "p95_ms": 6.6, "p99_ms": 7.6,
  "frames_over_25ms": 0, "frames_over_33ms": 0, "frames_over_50ms": 0,
  "fps_per_second": [196, 201, ...],
  "frame_times_ms": [5.081, 4.977, ...]
}
```

- `avg_fps` = frames / measured seconds; `low1_fps` / `low01_fps` = 1000 / the mean of the slowest 1 % / 0.1 % of
  the frame times (the port's test scripts' definition); `p50/p95/p99_ms` = frame-time percentiles.
- `frames_not_gameplay` > 0: a menu, a cutscene or a load interrupted the turn (the numbers are not comparable).
- `shader_compiles.in_play` > 0: shaders were built on the GPU thread during the turn (hitches; prepare again).
- The comparison on screen (and in the log, `Benchmark: vs ...`) is with the newest earlier file of the same
  `scene`, `task_id` and `settings_key` whose `result` is `done`.

## Log lines

`Benchmark: ...` in `last_run.log`: the scene, `in play`, `steady`, the turn every 5 s (degrees done / scheduled,
stick, camera heading), the one-line result, `results written to`, `vs <file>`, `closing the game (exit N)`.
