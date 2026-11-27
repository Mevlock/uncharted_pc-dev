# Starting straight into play (`BB_START_CHECKPOINT`, `BB_START_CONTINUE`)

Code: `gpu/shim/bbport_start.cpp` (the sequence, the cover, the fallback), `src/runtime_start.c` (the games' own
Continue), `src/runtime_checkpoint.c` (the frame hook both run on: the menu manager's per-frame update, the game's
thread). The benchmark (`BENCHMARK.md`) starts its scene through the checkpoint start.

## Variables

| Variable | What happens |
|---|---|
| `BB_START_CHECKPOINT=<id>` | the game starts at that checkpoint, in practice mode. `<id>`: the task id in hex (`14d77ec3`, `0x14d77ec3`), the checkpoint number as the Checkpoints page shows it (`#18`), or the games' task name (`market`). Any checkpoint the page lists. |
| `BB_START_CONTINUE=1` | the game starts in the save the title's Continue would load. A Load chosen in the launcher (or the Saves page) writes `pending-load.txt` as before; it is applied before the game opens its saves, so Continue then loads that save. |
| `BB_START_DIRECT=1` | Continue: after the title's start item (the session set-up), the menu host's own load request instead of the main menu's Continue item (no main menu item run). Opt-in: not verified yet (see below). `BB_START_VIA_TITLE=1` forces the item route. |

`run.py` takes Uncharted 1 past the collection menu by itself for these (`BB_SKIP_COLLECTION_MENU=1`, with the
`403382eb` fix: the boot-loader task completes the game's own way, U1's main menu task with its music).

## Sequence

1. The boot as usual. A black cover hides the picture from the first frame hook until play begins
   (`Starting at the checkpoint...` / `Continuing your game...` in the corner). The controls are held (nothing pressed).
2. When the title is up **and** the shader warm-up has finished (and no save is being written), one second later:
   - checkpoint: the Checkpoints page's jump (`BbSaves::Jump`: practice copy of the campaign saves, then the game's
     task jump at the next frame hook);
   - Continue (Uncharted 3 and 2, 1.02 code): the menu host's item handler (U3 `image+0x64ce90`, U2 `image+0x5c8840`)
     with `BUTTON_TITLE_START` (`0x2bbbb5c5`; its case is the session set-up: the NP context with the offline NP ID,
     the profile save mount, the friends' data request), then 0.5 s later `BUTTON_CONTINUE` (`0x161522f1`). The host:
     U3's one menu host object (`image+0x17bd080`, from the game's own `lea` at `image+0x76da2b`), U2's menu builder's
     (kept by the menu data hook). With `BB_START_DIRECT=1` the second step is the Continue case's own work instead:
     the host's load request 5 (U3 `host+0x2980`, U2 `host+0x27fc`) and its load step (U3 `image+0x6526a0`, U2
     `image+0x5ccad0`); a direct load with no play in 30 s falls back to the item route. Skipping the start item made
     the load stop on the "Friend Stats are not available when offline" notice (run 7): the start item's set-up is
     what normally prevents it.
3. Play began = two seconds of gameplay frames in a row (`Start: in play ...`). The cover goes, the controls are the
   player's.

## Failure: never a hang

Every failure logs `Start: <target>: <why>; the game stays at its title`, removes the cover and gives the controls back:

- no title within 300 s; an unknown checkpoint id/number/name; checkpoint jumps not available, the task not found or
  not supported (`-1`/`-2` from the jump); practice mode could not start;
- Continue: the release's code not matching (each address is checked against the original bytes first), the title
  not taking it within 20 s;
- no play within 120 s after the jump or Continue.

The benchmark turns these into its exit codes (61 / 63).

## Coverage (2026-11-27)

| | U1 1.00 | U1 1.02 | U2 1.00 | U2 1.02 | U3 1.00 | U3 1.02 |
|---|---|---|---|---|---|---|
| `BB_START_CHECKPOINT` | jump code present (matrix 15/15 in Nov.), start not run | not run | jump code present, start not run | not run | jump code present, start not run | **tested** (EU, #16 and #18) |
| `BB_START_CONTINUE` | not located | not located | not located | built, not run | not located | **tested** (EU, item route, run 6; direct load: reaches play by the log in runs 8/9, picture not verified: the screenshots of those runs were stale captures) |

Continue in Uncharted 2 uses the same menu data ids (`BUTTON_TITLE_START 0x2bbbb5c5`, `BUTTON_CONTINUE 0x161522f1`)
and the item handler is known (1.02 `image+0x5c8840`, 1.00 `image+0x29e980`, hooked by `runtime_exit_menu.c`); its
host and load step are not located yet. Uncharted 1 builds its menus in code (`runtime_exit_menu.c`): its Continue
item id and handler path are not located yet. Until then those games log the reason and stay at the title.
