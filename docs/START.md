# Starting straight into play (`BB_START_CHECKPOINT`, `BB_START_CONTINUE`)

Code: `gpu/shim/bbport_start.cpp` (the sequence, the cover, the fallback), `src/runtime_start.c` (the games' own
Continue), `src/runtime_checkpoint.c` (the frame hook both run on: the menu manager's per-frame update, the game's
thread). The benchmark (`BENCHMARK.md`) starts its scene through the checkpoint start.

## Variables

| Variable | What happens |
|---|---|
| `BB_START_CHECKPOINT=<id>` | the game starts at that checkpoint, in practice mode. `<id>`: the task id in hex (`14d77ec3`, `0x14d77ec3`), the checkpoint number as the Checkpoints page shows it (`#18`), or the games' task name (`market`). Any checkpoint the page lists. |
| `BB_START_CONTINUE=1` | the game starts in the save the title's Continue would load. A Load chosen in the launcher (or the Saves page) writes `pending-load.txt` as before; it is applied before the game opens its saves, so Continue then loads that save. |
| `BB_START_VIA_TITLE=1` | the old route: wait for the title, then the start there (Continue: the title's start item, 0.5 s later the main menu's Continue item). Without it the start is made at the boot (below) where the release has the boot route, else at the title. |
| `BB_START_DIRECT=0` | at the title: the main menu's Continue item instead of the menu host's own load request (the default since run s1 showed its picture is fine; runs 8/9's black shots were stale captures). |
| `BB_START_COVER=0` | diagnosis: no black cover (what is under it shows; the controls are still held). |

`run.py` takes Uncharted 1 past the collection menu by itself for these (`BB_SKIP_COLLECTION_MENU=1`, with the
`403382eb` fix: the boot-loader task completes the game's own way, U1's main menu task with its music).

## Sequence

1. The boot as usual. A black cover hides the picture from the first frame hook until play begins
   (`Starting at the checkpoint...` / `Continuing your game...` in the corner). The controls are held (nothing pressed).
   The fast boot's 480 Hz vblank boost ends as soon as a start is asked for: with no title to end it, the boot's
   loading stalled until its 10 s were over (runs s7, s9).
2. **The boot route** (Uncharted 3 1.02; `runtime_start_boot_ready`): once the boot has read the save in play (the port
   saw a campaign save of this game mounted read-only and closed, `runtime_savedata_campaign_reads`) and the game's
   save manager is idle by the game's own test (its four request slots, status at +0x40, busy = 1, 2 or above 5;
   image+0x631a60) for 0.5 s - about 0.6 s after the first frame hook - the start is made before the title task
   (TaskManagerMainMenu, image+0x575690) asks for its title level (`title-screen`, `sky-desert-teaser`) or its
   music (534_natestheme):
   - checkpoint: the Checkpoints page's jump (`BbSaves::Jump`), as before;
   - Continue: the title's start item (`BUTTON_TITLE_START`: its one-time set-up, the save manager request
     `SetRequest(mgr, 1, 11, 0, 5, -1)`, the friends' table, then its main menu page) at the first frame hook, and when
     ready (and at least 0.5 s after the item) the menu host's own load: request 5 and the load step (image+0x6526a0).
     The load step's case 5 runs the host's state 6, whose end (after its fade) is the game's
     `RestoreActiveTaskAndGameClocks` (save data interface vtable+0x38 on the game state's save stream,
     image+0x654aec): what the title's Continue does.
   No play 30 s after a boot start: the title route once (fallback; run s13 used it and reached play).
3. The title route (`BB_START_VIA_TITLE=1`, a release without the boot route, the fallback): when the title is up
   **and** the shader warm-up has finished (and no save is being written), one second later the jump, or the start
   item and 0.5 s later the Continue (the host's load, or with `BB_START_DIRECT=0` the main menu's Continue item).
4. Play began = two seconds of gameplay frames in a row (`Start: in play ...`). The cover goes, the controls are the
   player's.

### What the runs showed (U3 EU 1.02, 2026-11-27, port screenshots at +1/+2/+4/+8 s, `BB_OPEN_LOG=1`)

| Run | Route | title-screen.pak | title music | play |
|---|---|---|---|---|
| s2 | no start (baseline) | 1 s after the first frame | 534_natestheme 3 s later | - |
| s1 | Continue at the title | loaded, title shown under the cover | not opened | 4.8 s after |
| s10, b1 | checkpoint #18 at the boot (0.6-0.7 s) | not opened | not opened | 4.5-4.6 s after; no menu page at all |
| s11/s12 | Continue: item when ready, load 0.5 s later | requested during the wait | not opened | 4.6 s after |
| s14 | Continue: item at the first hook, load when ready | not opened | not opened | 14.7 s after (s4 same order: 4.1 s) |

Open: the Continue at the boot reaches play with no title level and no title music, but in two of three runs with the
item made while the boot still read its saves (s3, s14) the game held its first save about 10 s. The main menu page
the start item opens exists for about 0.5 s under the cover (`Menu mouse: menu on screen`; it also sets
`runtime_title_shown`, so the log line `title on screen` comes from it).

## Failure: never a hang

Every failure logs `Start: <target>: <why>; the game stays at its title`, removes the cover and gives the controls back:

- no title within 300 s; an unknown checkpoint id/number/name; checkpoint jumps not available, the task not found or
  not supported (`-1`/`-2` from the jump); practice mode could not start;
- Continue: the release's code not matching (each address is checked against the original bytes first), the title
  not taking it within 20 s;
- no play within 120 s after the jump or Continue.

The benchmark turns these into its exit codes (61 / 63).

## Coverage (2026-11-27, evening)

All six releases start straight into play at the boot (EU runs; US shares each version's code):

| | Continue | Checkpoint | Notes |
|---|---|---|---|
| U3 1.02 | in play 3.8-3.9 s after the Continue | #18, 4.4-4.6 s | no title level, no title music |
| U3 1.00 | 3.9 s (run v100b_u3) | #18, 4.4 s (ck_u3_100) | no title level, no title music |
| U2 1.02 | 4.5 s (u2y) | #25, 4.3 s (u2k) | the title level (menu-temple) loads in the background for ~0.5 s, never shown, no title music |
| U2 1.00 | 4.6 s (v100d_u2) | #25, 5.2 s (ck_u2_100) | as 1.02 |
| U1 1.02 | in play (u1c) | #6, 2.6 s (ck_u1_102) | U1's front end opens its music (534_NatesTheme) before the boot has read the save (1.9 s), under the cover |
| U1 1.00 | 3.8 s (v100_u1) | #6, 3.8 s (ck_u1_100) | no front-end music, no menu level |

How each game's Continue is made (`runtime_start.c`, every address checked against the game's bytes first):

- The title's start item (the session set-up) at the first frame hook, then the main menu's Continue once the boot has
  read the save in play (a campaign save mounted read-only and closed; none on a fresh install) and the save manager
  has been idle 0.5 s. U3 uses the menu host's own load (request 5, load step); U1 and U2 the Continue item (U1: menu
  item 0x13, seen picked in run u1ids; its case 10 is New Game / Chapter Select).
- Uncharted 2 waits for the title task's entry into the menu host (host+0x27f8, its Enter 0x5ccce0 / 1.00 0x2a2485):
  that entry resets the host to its title state 4, which draws a black full-screen quad until the title level is up;
  a Continue made before it was undone and the picture stayed black in play (runs m4, u2c-u2v, found with the menu
  host trace). Made right after it, the host ends in state 0 as at the title.
- A release with a boot route waits for that route, not for the title (the start item's page counts as the title).
- A fresh profile (no profile save): Uncharted 3's first-start language list is answered the game's own way (its item
  0xfdef355a with the row of the console language the port reports, BB_LANGUAGE / the launcher's language), then the
  start; without it a jump reached play with a black picture (run fr1). A Continue with no save fails at once.
- The cover goes with the level's first frame after the load's gap (the game's own fade-in shows); the controls stay
  held until play is counted as begun (2 s of gameplay frames). The performance display is drawn over the cover.

The 10-12 s hold at the first level frame was DLSS's feature creation: NGX JIT-compiles its CUDA kernels, and NVIDIA's
default ComputeCache stored no new entries on the test PC. The port now keeps CUDA's cache in `user/cache/cuda`
(`CUDA_CACHE_PATH`, probe.c) and makes the DLSS feature ahead on a thread of its own (`bb:DlssCreate`). The first start
after a new cache fills it (~11 s); the next made the feature in 124 ms (runs c3, c4).

`BB_START_TRACE=1` (diagnosis): the save manager's request slots, the menu host's state (U2: also its fade and the
title camera flag), the presenter's scene frames and frame-hook gaps, timed; every thread's stack once if the frame
hook stands still or a save request runs 1.5 s.
