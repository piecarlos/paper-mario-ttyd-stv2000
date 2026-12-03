#!/bin/sh
# install.sh — Paper Mario TTYD, STV-2000 / EmuELEC 4.3
#
# Installs ONLY the adaptation files from this repo onto an EmuELEC box.
# It checks first that the game files you must supply yourself are already
# present (ttyd-us, rel/gor.so, extracted disc data) and aborts if any is
# missing. It never copies, downloads or generates any game data.
#
# Usage, from the repo root, on the box over SSH:
#   sh install.sh [--dry-run]
#
# Expected SHA-256 of the adaptation files in this repo (see docs/MANIFEST.md):
#   launch.sh           ab3f1c1294a7aad2e53d1db6dd6e8d444a870ae7a6a59562274db4a1bb9c1753
#   gamecontrollerdb.txt 4296ca13171e716181afc50dbf7924103e525de45cfca63ef208459a8c83eb65
set -eu

DRY_RUN=0
if [ "${1:-}" = "--dry-run" ]; then
    DRY_RUN=1
elif [ "${1:-}" = "-h" ] || [ "${1:-}" = "--help" ]; then
    echo "Usage: sh install.sh [--dry-run]"
    echo "Installs the TTYD STV-2000 adaptation files onto an EmuELEC 4.3 box."
    echo "Requires ttyd-us, rel/gor.so and extracted disc data to be present already."
    exit 0
elif [ -n "${1:-}" ]; then
    echo "Unknown option: $1" >&2
    echo "Usage: sh install.sh [--dry-run]" >&2
    exit 2
fi

REPO_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
PORT_DIR="/storage/.local/ports/paper-mario-ttyd"
SCRIPTS_DIR="/storage/roms/ports_scripts"
DATA_DIR="${TTYD_DATA_DIR:-/storage/roms/ports/paper-mario-ttyd/data}"

fail() { echo "install.sh: $*" >&2; exit 1; }
note() { echo "install.sh: $*"; }

# --- prerequisites: this box, and the game files you supply yourself ---
[ -d /storage ] || fail "not an EmuELEC box: /storage not found"
[ -f "$PORT_DIR/ttyd-us" ] || fail "missing $PORT_DIR/ttyd-us — build/place your own ttyd-us first"
[ -s "$PORT_DIR/rel/gor.so" ] || fail "missing $PORT_DIR/rel/gor.so — place your own rel/*.so modules first"
[ -d "$DATA_DIR/files" ] || fail "missing $DATA_DIR/files — extract your own disc data first"
[ -d "$DATA_DIR/sys" ] || fail "missing $DATA_DIR/sys — extract your own disc data first"

for f in \
    "$REPO_DIR/ports/paper-mario-ttyd/launch.sh" \
    "$REPO_DIR/ports/paper-mario-ttyd/gamecontrollerdb.txt" \
    "$REPO_DIR/ports/paper-mario-ttyd/ports-script.sh" \
    "$REPO_DIR/ports/emuelec_port_env.sh"; do
    [ -f "$f" ] || fail "missing repo file: $f"
done

install_file() {
    src="$1"
    dst="$2"
    if [ "$DRY_RUN" = 1 ]; then
        note "would install $src -> $dst"
        return 0
    fi
    mkdir -p "$(dirname -- "$dst")"
    if [ -e "$dst" ]; then
        bak="$dst.bak-$(date +%Y%m%d_%H%M%S)"
        cp -- "$dst" "$bak"
        note "backed up $dst -> $bak"
    fi
    cp -- "$src" "$dst"
    note "installed $dst"
}

install_file "$REPO_DIR/ports/paper-mario-ttyd/launch.sh" "$PORT_DIR/launch.sh"
install_file "$REPO_DIR/ports/paper-mario-ttyd/gamecontrollerdb.txt" "$PORT_DIR/gamecontrollerdb.txt"
install_file "$REPO_DIR/ports/paper-mario-ttyd/ports-script.sh" "$SCRIPTS_DIR/Paper Mario - The Thousand-Year Door.sh"
install_file "$REPO_DIR/ports/emuelec_port_env.sh" "/storage/.local/ports/emuelec_port_env.sh"

if [ "$DRY_RUN" = 0 ]; then
    chmod +x "$PORT_DIR/launch.sh" "$SCRIPTS_DIR/Paper Mario - The Thousand-Year Door.sh"
    # Verify the installed adaptation files against the manifest hashes.
    if command -v sha256sum >/dev/null 2>&1; then
        echo "ab3f1c1294a7aad2e53d1db6dd6e8d444a870ae7a6a59562274db4a1bb9c1753  $PORT_DIR/launch.sh" | sha256sum -c - || fail "launch.sh hash mismatch after install"
        echo "4296ca13171e716181afc50dbf7924103e525de45cfca63ef208459a8c83eb65  $PORT_DIR/gamecontrollerdb.txt" | sha256sum -c - || fail "gamecontrollerdb.txt hash mismatch after install"
    fi
    note "done. Open the game from the Ports menu in EmulationStation."
    note "Log: /tmp/stv-paper-mario-ttyd-ports.log"
else
    note "dry run finished — nothing was changed."
fi
