#!/usr/bin/env bash
# Starts one game of the collection: ./play.sh u1|u2|u3 [extra bb-probe arguments]
# The game folder (the one with eboot.bin) is given once with BB_GAME_DIR and remembered in game_dir.txt:
#   BB_GAME_DIR="/path/to/CUSA02343" ./play.sh u3
# Settings: bbport.ini next to this script (see README.txt). The output of the run: user/last_run.log.
set -euo pipefail
here=$(dirname -- "$(readlink -f -- "$0")")
cd -- "$here"
game=${1:-u1}
[[ $# -gt 0 ]] && shift
if [[ -n ${BB_GAME_DIR:-} ]]; then printf '%s\n' "$BB_GAME_DIR" > game_dir.txt; fi
if [[ ! -f game_dir.txt ]]; then
    echo 'First start: BB_GAME_DIR="/path/to/the game folder with eboot.bin" ./play.sh u3' >&2
    exit 1
fi
BB_GAME_DIR=$(cat game_dir.txt)
export BB_GAME_DIR BB_EXE=$game
[[ -f $BB_GAME_DIR/eboot.bin ]] || { echo "No eboot.bin in $BB_GAME_DIR" >&2; exit 1; }
mkdir -p user
python3 -u run.py "$@" 2>&1 | tee user/last_run.log
exit "${PIPESTATUS[0]}"
