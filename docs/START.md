# Starting straight into play (`BB_START_CHECKPOINT`, `BB_START_CONTINUE`)

Code: `gpu/shim/bbport_start.cpp` (the sequence, the cover, the fallback), `src/runtime_start.c` (the games' own
Continue), `src/runtime_checkpoint.c` (the frame hook both run on: the menu manager's per-frame update, the game's
thread). The benchmark (`BENCHMARK.md`) starts its scene through the checkpoint start.

## Variables

| Variable | What happens |
|---|---|
| `BB_START_CHECKPOINT=<id>` | the game starts at that checkpoint, in practice mode. `<id>`: the task id in hex (`14d77ec3`, `0x14d77ec3`), the checkpoint number as the Checkpoints page shows it (`#18`), or the games' task name (`market`). Any checkpoint the page lists. |
| `BB_START_CONTINUE=1` | the game starts in the save the title's Continue would load. A Load chosen in the launcher (or the Saves page) writes `pending-load.txt` as before; it is applied before the game opens its saves, so Continue then loads that save. |
| `BB_START_VIA_TITLE=1` | Continue through the title's own items (start item, then the main menu's Continue) instead of the direct load request (A/B, fallback). |

`run.py` takes Uncharted 1 past the collection menu by itself for these (`BB_SKIP_COLLECTION_MENU=1`, with the
`403382eb` fix: the boot-loader task completes the game's own way, U1's main menu task with its music).

## Sequence

1. The boot as usual. A black cover hides the picture from the first frame hook until play begins
   (`Starting at the checkpoint...` / `Continuing your game...` in the corner). The controls are held (nothing pressed).
2. When the title is up **and** the shader warm-up has finished (and no save is being written), one second later:
   - checkpoint: the Checkpoints page's jump (`BbSaves::Jump`: practice copy of the campaign saves, then the game's
     task jump at the next frame hook);
   - Continue (Uncharted 3, 1.02 code): the menu host's own load request: `host+0x2980 = 5` and the host's load step
     (`image+0x6526a0`) on the game's one menu host (`image+0x17bd080`), exactly what the Continue item's case does.
     With `BB_START_VIA_TITLE=1` or when those bytes do not match: the menu host's item handler (`image+0x64ce90`)
     with `BUTTON_TITLE_START` (`0x2bbbb5c5`), then 0.5 s later `BUTTON_CONTINUE` (`0x161522f1`).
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
| `BB_START_CONTINUE` | not located | not located | not located | not located | not located | **tested** (EU, title items; direct load built, see report) |

Continue in Uncharted 2 uses the same menu data ids (`BUTTON_TITLE_START 0x2bbbb5c5`, `BUTTON_CONTINUE 0x161522f1`)
and the item handler is known (1.02 `image+0x5c8840`, 1.00 `image+0x29e980`, hooked by `runtime_exit_menu.c`); its
host and load step are not located yet. Uncharted 1 builds its menus in code (`runtime_exit_menu.c`): its Continue
item id and handler path are not located yet. Until then those games log the reason and stay at the title.
