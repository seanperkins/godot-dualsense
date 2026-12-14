#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."
root="$PWD"
godot="${GODOT_BIN:-godot}"
if [[ "$godot" == */* && "$godot" != /* ]]; then
    godot="$root/$godot"
fi

mkdir -p "$root/.tmp"
scratch="$(mktemp -d "$root/.tmp/godot-tests.XXXXXX")"
trap 'rm -r -- "$scratch"' EXIT
mkdir "$scratch/home"
export HOME="$scratch/home"
export XDG_DATA_HOME="$HOME/data"
export XDG_CONFIG_HOME="$HOME/config"
export XDG_CACHE_HOME="$HOME/cache"
export GODOT_DUALSENSE_ALLOW_HEADLESS_HARDWARE=0
unset GODOT_DUALSENSE_BACKEND

log="$scratch/godot.log"
run_godot() {
    local status=0
    "$godot" --headless --path "$root" --log-file "$scratch/engine.log" "$@" > "$log" 2>&1 || status=$?
    cat "$log"
    if (( status != 0 )); then
        return "$status"
    fi
    if grep -Eqi 'SCRIPT ERROR|Parse Error|ObjectDB instances leaked|resources still in use' "$log"; then
        return 1
    fi
}

# Load the extension at startup to avoid Godot's first-import crash (godotengine/godot#111048).
if [[ ! -e "$root/.godot/extension_list.cfg" ]]; then
    mkdir -p "$root/.godot"
    printf '%s\n' 'res://addons/godot_dualsense/godot_dualsense.gdextension' > "$root/.godot/extension_list.cfg"
fi
run_godot --import
run_godot --quit-after 120 --script res://tests/godot/test_dualsense.gd
if ! grep -Eq '^PASS: [1-9][0-9]* checks[[:space:]]*$' "$log"; then
    printf 'Godot did not report a nonzero passing check count.\n' >&2
    exit 1
fi
