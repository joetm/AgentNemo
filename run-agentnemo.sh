#!/bin/bash
# Run AgentNemo straight from the build folder, without installing it.
# Builds first if needed. Usage: ./run-agentnemo.sh [folder-or-uri...]
#
# Any AgentNemo that is already running is stopped first, closing its windows.
# Otherwise it would open the new window itself, with its own older code.
set -e

# Relative folders are relative to where the script was called from.
args=()
for arg in "$@"; do
    if [ -e "$arg" ]; then arg=$(realpath -s -- "$arg"); fi
    args+=("$arg")
done

cd "$(dirname "$0")"

APP_ID=org.example.AgentNemo
BINARY="$(realpath build/src)/agentnemo"

# Ubuntu 24.04's g-ir-scanner breaks with a newer pip-installed setuptools
# in ~/.local, so ignore user-site Python packages while building.
if ! build_log=$(PYTHONNOUSERSITE=1 ninja -C build 2>&1); then
    printf '%s\n' "$build_log" >&2
    exit 1
fi

# The org.example.agentnemo settings schema is compiled into build/data.
export GSETTINGS_SCHEMA_DIR="$PWD/build/data"

# Thumbnails fail here, because only the installed app has an AppArmor profile.
# Don't save that in ~/.cache/thumbnails/fail, or the installed app won't try.
export AGENTNEMO_NO_SAVED_THUMBNAIL_FAILURES=1

# Prints the program of the running AgentNemo, or nothing if there is none.
running_binary() {
    local pid
    pid=$(gdbus call --session --dest org.freedesktop.DBus \
                     --object-path /org/freedesktop/DBus \
                     --method org.freedesktop.DBus.GetConnectionUnixProcessID \
                     "$APP_ID" 2>/dev/null | sed -n 's/^(uint32 \([0-9]*\),)$/\1/p') || true
    if [ -n "$pid" ]; then readlink "/proc/$pid/exe" || echo unknown; fi
}

running=$(running_binary)
if [ -n "$running" ]; then
    echo "Stopping the running AgentNemo ($running)..."
    "$BINARY" --quit || true
    for _ in $(seq 60); do
        running=$(running_binary)
        if [ -z "$running" ]; then break; fi
        sleep 0.5
    done
    if [ -n "$running" ]; then
        # It stays around until file operations finish, so don't kill it.
        echo "It is still running, maybe because it is copying files. Try again once it's done." >&2
        exit 1
    fi
fi

echo "Running $BINARY"
exec "$BINARY" --new-window "${args[@]}"
