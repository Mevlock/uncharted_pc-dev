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
   image+0x631a60) - at once, about 0.1 s after the first frame hook (runs c3c, k3; with 0.5 s of idle on top the title task won the race in run c3_cont and its title level loaded under the cover) - the start is made before the title task
   (TaskManagerMainMenu, image+0x575690) asks for its title level (`title-screen`, `sky-desert-teaser`) or its
   music (534_natestheme):
   - checkpoint: the Checkpoints page's jump (`BbSaves::Jump`), as before;
   - Continue: the title's start item's set-up (`BUTTON_TITLE_START`'s one-time set-up: the save manager request
     `SetRequest(mgr, 1, 11, 0, 5, -1)`, the friends' table; not the item itself, see Coverage) at the first frame hook, and when
     ready (the set-up's own save request done too) the menu host's own load: request 5 and the load step (image+0x6526a0).
     The load step's case 5 runs the host's state 6, whose end (after its fade) is the game's
     `RestoreActiveTaskAndGameClocks` (save data interface vtable+0x38 on the game state's save stream,
     image+0x654aec): what the title's Continue does.
   A boot route whose code checks fail is gone for the start (the title route at once, not the same check every
   frame); a boot that has not read its saves 20 s after the shader preparation ended gets the title route too. A
   boot start whose load stands still 30 s (no file read, no pipeline compiled, no busy game thread) gets the title
   route once (fallback; run s13 used it and reached play); a slow load that goes on is waited for.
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

- no title within 300 s of the shader preparation's end; an unknown checkpoint id/number/name; checkpoint jumps not
  available, the task not found or not supported (`-1`/`-2` from the jump); practice mode could not start;
- Continue: the release's code not matching (each address is checked against the original bytes first), the title
  not taking it within 20 s;
- a game message on screen (a damaged save, a question) while the load stands still 10 s: at once, so the player can
  answer it;
- no play 120 s after the jump or Continue while the load stands still (10 s without progress), or 600 s in any case.

On a failure the title tasks get their title levels again (Uncharted 3's wants, Uncharted 2's skipped request: below);
the start variables are the first start's only (run.py drops them for a restart and for another game of the
collection).

The benchmark turns these into its exit codes (61 / 63).

## Coverage (2026-11-27, evening)

All six releases start straight into play at the boot (EU runs; US shares each version's code):

| | Continue | Checkpoint | Notes |
|---|---|---|---|
| U3 1.02 | 4.4 s after the Continue, made 0.1 s after the first hook (c3c) | #18, 4.9 s (k3) | no title level, no title music |
| U3 1.00 | 4.5 s (v3_100) | #18, 4.4 s (ck_u3_100) | no title level, no title music |
| U2 1.02 | 4.6 s (c2_cont, c2b_cont) | #25, 4.3 s (u2k) | no title level (menu-temple, see below), no title music |
| U2 1.00 | 4.6 s (v2_100) | #25, 5.2 s (ck_u2_100) | as 1.02 |
| U1 1.02 | 3.8-4.0 s (m1_cont, m1b_cont) | #6, 3.3 s (m1_ckpt) | no front-end music (the save read at the boot, Continue 0.2 s after the first hook), see below |
| U1 1.00 | 3.9 s (m1_v100) | #6, 3.8 s (ck_u1_100) | no front-end music, no menu level |

US releases: the same code as the EU ones of each version (identical executable images), not run (no US saves).

How each game's Continue is made at the boot (`runtime_start.c`, every address checked against the game's bytes first),
the same in all three games:

- At the first frame hook, the title's start item's session set-up, made without the item (`session_setup`): picking
  the item runs its case's set-up and then the UI, the main menu page and the handler's select sound (U2/U3: the menu
  sound 0 at the handler's end; U1: "select"), which played under the cover (the click heard at a U2 Continue). The
  set-up: in 1.02 once (a flag of its own) the save manager's request (1, data id 0xb, 0, 5, -1); in all six releases
  the friends' data table reset and its ready flag (the game's own functions; U2/U3 1.02 have the reset inline in the
  case, their out-of-line copies are checked against it). Without it the load stopped on the "Friend Stats are not
  available when offline" notice (run 7).
- Once the boot has read the save in play (a campaign save mounted read-only and closed; none on a fresh install) and
  the save manager is idle (no time on top): the menu host's own load, request 5 and its load step - what each game's
  Continue case does once the save's level is there (U1 0x14b0b0 with 5, U2/U3 BUTTON_CONTINUE). No menu item runs.
- Uncharted 1 1.02 reads the save in play at the boot only for a start: its save manager's first update requests the
  profile (01P) and the latest save (010) unless cfg+0x39c0 is clear, and u1data's gameconfig.txt "showbootloader"
  clears it (its parser 0x5cf263), so U1's front end requested them at its entry, with its music (534_NatesTheme,
  837_UCCMenuEdit opened under the cover, runs u1c, mu1_cont). 1.00 tests the command line's flag (cfg+0x4814, not set)
  and reads them at the boot. For a start the 1.02 test is 1.00's (`probe.c`, patch_collection_skip); a normal start
  is unchanged (Nate's theme at the menu, run m1_menu).
- The title route (`BB_START_VIA_TITLE=1`, the fallback) still picks the title's items (start item, then the main
  menu's Continue; U3 the host's own load).
- Uncharted 2 waits for the title task's entry into the menu host (host+0x27f8, its Enter 0x5ccce0 / 1.00 0x2a2485):
  that entry resets the host to its title state 4, which draws a black full-screen quad until the title level is up;
  a Continue made before it was undone and the picture stayed black in play (runs m4, u2c-u2v, found with the menu
  host trace). Made right after it, the host ends in state 0 as at the title.
- Uncharted 2's title task asks for its title level (menu-temple) in its first update with no condition (U3's skips it
  while a load is under way), and the task keeps updating through the load's fade, so the level loaded hidden for
  ~0.5 s (runs c2_cont, v2_100). For a start that request is held (`probe.c`, patch_u2_title_level; 1.02 0x4d48f4,
  1.00 0x8f0e9f): in play it stays dropped (the task's Exit then finds nothing to take back); when the start fails or
  takes the title route the request is made then, on the game's thread, while the title task lives (its own switch,
  levels+0x5bf9, is 1 for as long as it lives), so the title never stays black. A later title task (back to the main
  menu) asks for it as always, and a normal start is unchanged.
- A release with a boot route waits for that route, not for the title (the start item's page counts as the title).
- A new profile (no profile save of the game, SAVEDATA03P, or none of the collection, SAVEDATA0CC, which keeps the
  picked language): the start goes by the title, where Uncharted 3 may show its first-start language list. Whether it
  does is the game's own decision (only the European releases have the list, and only while the collection's profile
  has no language): the port reads which page the game's menu host put up. The list is answered the game's own way
  (its item 0xfdef355a) with the row of the launcher's Language: the PS4 system language (BB_LANGUAGE) mapped to the
  game's language by the game's own rule and looked up in the rows this copy's list has, both read from the game's
  language manager (src/runtime_start_language.c; the log lists the rows and the pick). A copy without a row for that
  language, or a language manager that does not look as expected: no answer, the list stays up to pick from and the
  start ends there. Then the start; without the answer a jump reached play with a black picture (run fr1). A Continue
  with no save fails at once.
- `python scripts/game_languages.py <game folder>` lists a copy's languages from its files (the rows of that list in
  order, the game's language ids, the PS4 system languages, the speech folders) without starting the game.
- The cover goes with the level's first frame after the load's gap (the game's own fade-in shows); the controls stay
  held until play is counted as begun (2 s of gameplay frames). The performance display is drawn over the cover.

The 10-12 s hold at the first level frame was DLSS's feature creation: NGX JIT-compiles its CUDA kernels, and NVIDIA's
default ComputeCache stored no new entries on the test PC. The port now keeps CUDA's cache in `user/cache/cuda`
(`CUDA_CACHE_PATH`, probe.c) and makes the DLSS feature ahead on a thread of its own (`bb:DlssCreate`). The first start
after a new cache fills it (~11 s); the next made the feature in 124 ms (runs c3, c4).

`BB_START_TRACE=1` (diagnosis): the save manager's request slots, the menu host's state (U2: also its fade and the
title camera flag), the presenter's scene frames and frame-hook gaps, timed; every thread's stack once if the frame
hook stands still or a save request runs 1.5 s.
