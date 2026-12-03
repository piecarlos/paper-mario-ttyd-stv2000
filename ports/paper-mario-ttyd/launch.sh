#!/bin/sh
set -eu
umask 077

port=$(cd -- "$(dirname -- "$0")" && pwd)
cd "$port"

for file in ttyd-us gamecontrollerdb.txt rel/gor.so; do
    if [ ! -s "$file" ]; then
        echo "Paper Mario TTYD: missing $file" >&2
        exit 1
    fi
done

data_dir="${TTYD_DATA_DIR:-/storage/roms/ports/paper-mario-ttyd/data}"
if [ ! -d "$data_dir/files" ] || [ ! -d "$data_dir/sys" ]; then
    echo "Paper Mario TTYD: missing extracted ISO data at $data_dir" >&2
    exit 1
fi

mkdir -p saves
unset SDL_VIDEO_GL_DRIVER SDL_VIDEO_EGL_DRIVER
export SDL_VIDEODRIVER=mali
export SDL_AUDIODRIVER="${SDL_AUDIODRIVER:-alsa}"
export AUDIODEV="${AUDIODEV:-plughw:0,0}"
export SDL_GAMECONTROLLERCONFIG="$(cat "$port/gamecontrollerdb.txt")"
export TTYD_DATA_DIR="$data_dir"
export TTYD_USER_DIR="$port/saves"
if [ "${TTYD_STV_WALL_AUDIO:-1}" = 1 ]; then
    export TTYD_STV_WALL_AUDIO=1
else
    unset TTYD_STV_WALL_AUDIO
fi
export TTYD_STV_30FPS="${TTYD_STV_30FPS:-1}"
# A one-shot marker arms this from Ports and keeps the log across network drops.
if [ -f "$port/.capture-dialog" ]; then
    trace_log="$port/dialog-$(date +%Y%m%d_%H%M%S).log"
    exec >"$trace_log" 2>&1
    rm "$port/.capture-dialog"
    export TTYD_TRACE_DIALOG=1 TTYD_TRACE=2 TTYD_TRACE_EVERY=180 TTYD_STV_DEBUG=1
fi
exec "$port/ttyd-us" "$@"
