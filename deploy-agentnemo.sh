#!/bin/bash
# Deploy the AgentNemo build in this folder into the system (/usr/local) and
# make it the default file manager for the current user. Safe to re-run: each
# run rebuilds, reinstalls and restarts AgentNemo with the latest code.
#
#   ./deploy-agentnemo.sh              build, install, set as default
#   ./deploy-agentnemo.sh --uninstall  remove it and give folders back to Nautilus
#
# The stock Nautilus package stays installed (Ubuntu's desktop icons use its
# D-Bus API); it is only hidden from the app grid and replaced as default.
# Run as your normal user: the script asks for sudo when it needs it.
set -euo pipefail
cd "$(dirname "$0")"

APP_ID=org.example.AgentNemo
OLD_ID=org.gnome.Nautilus
BUILD=build
BUILDTYPE=debugoptimized   # optimised, but keeps symbols for useful backtraces
SYS_EXT_DIR=/usr/lib/x86_64-linux-gnu/nautilus/extensions-4
OVERRIDE="$HOME/.local/share/applications/$OLD_ID.desktop"
FOLDER_TYPES="inode/directory application/x-gnome-saved-search"

# Ubuntu 24.04's g-ir-scanner breaks with a newer pip-installed setuptools
# in ~/.local, so ignore user-site Python packages while building.
export PYTHONNOUSERSITE=1

say() { printf '\n\033[1m==> %s\033[0m\n' "$*"; }

if [ "$(id -u)" -eq 0 ]; then
    echo "Run this as your normal user, not with sudo: it also changes your own desktop settings." >&2
    exit 1
fi

prefix=$(meson introspect "$BUILD" --buildoptions |
         python3 -c "import json,sys; print(next(o['value'] for o in json.load(sys.stdin) if o['name']=='prefix'))")
libdir=$(meson introspect "$BUILD" --buildoptions |
         python3 -c "import json,sys; print(next(o['value'] for o in json.load(sys.stdin) if o['name']=='libdir'))")
EXT_DIR="$prefix/$libdir/nautilus/extensions-4"

quit_running() {  # only if running; --quit on its own would start one
    if pgrep -u "$(id -u)" -x agentnemo >/dev/null; then
        "$prefix/bin/agentnemo" --quit 2>/dev/null || pkill -u "$(id -u)" -x agentnemo || true
    fi
}

set_dock_entry() {  # set_dock_entry FROM TO
    local favs
    favs=$(gsettings get org.gnome.shell favorite-apps)
    case "$favs" in
        *"'$2.desktop'"*) favs=$(sed "s/, '$1.desktop'//; s/'$1.desktop', //; s/\['$1.desktop'\]/[]/" <<<"$favs") ;;
        *) favs=$(sed "s/'$1.desktop'/'$2.desktop'/" <<<"$favs") ;;
    esac
    gsettings set org.gnome.shell favorite-apps "$favs"
}

if [ "${1:-}" = "--uninstall" ]; then
    say "Quitting AgentNemo"
    quit_running

    say "Removing installed files from $prefix"
    sudo ninja -C "$BUILD" uninstall
    # Links this script made to the system's Nautilus extensions
    sudo find "$EXT_DIR" -maxdepth 1 -type l -lname "$SYS_EXT_DIR/*" -delete 2>/dev/null || true
    sudo ldconfig

    say "Giving folders, the dock and the app grid back to Nautilus"
    xdg-mime default "$OLD_ID.desktop" $FOLDER_TYPES
    set_dock_entry "$APP_ID" "$OLD_ID"
    if [ -f "$OVERRIDE" ] && grep -q '^X-AgentNemo-Override=true' "$OVERRIDE"; then
        rm "$OVERRIDE"
    fi

    say "Done. Log out and back in so 'Show in folder' goes back to Nautilus."
    exit 0
fi

say "Building ($BUILDTYPE)"
current=$(meson introspect "$BUILD" --buildoptions |
          python3 -c "import json,sys; print(next(o['value'] for o in json.load(sys.stdin) if o['name']=='buildtype'))")
if [ "$current" != "$BUILDTYPE" ]; then
    meson configure "$BUILD" -Dbuildtype="$BUILDTYPE"
fi
ninja -C "$BUILD"

say "Installing into $prefix (needs sudo)"
# --no-rebuild: never let root write into the build folder.
sudo env PYTHONNOUSERSITE=1 meson install -C "$BUILD" --no-rebuild --quiet
sudo chown "$(id -u):$(id -g)" "$BUILD/meson-logs/install-log.txt" 2>/dev/null || true
sudo ldconfig

say "Linking the system's Nautilus extensions so AgentNemo loads them too"
sudo mkdir -p "$EXT_DIR"
sudo find "$EXT_DIR" -maxdepth 1 -xtype l -delete   # extensions since uninstalled
for ext in "$SYS_EXT_DIR"/*.so; do
    [ -e "$ext" ] || continue
    name=$(basename "$ext")
    # Skip extensions this build installs itself (image/totem properties).
    if [ ! -e "$EXT_DIR/$name" ]; then
        sudo ln -s "$ext" "$EXT_DIR/$name"
        echo "  linked $name"
    fi
done

say "Making AgentNemo the default file manager"
xdg-mime default "$APP_ID.desktop" $FOLDER_TYPES
set_dock_entry "$OLD_ID" "$APP_ID"

# Hide the old "Files" entry. The [Desktop Entry] group is first in the file,
# so NoDisplay goes right after its header (not at the end, where the
# [Desktop Action ...] groups are).
mkdir -p "$(dirname "$OVERRIDE")"
if [ ! -f "$OVERRIDE" ] || grep -q '^X-AgentNemo-Override=true' "$OVERRIDE"; then
    sed '/^\[Desktop Entry\]$/a NoDisplay=true\nX-AgentNemo-Override=true' \
        "/usr/share/applications/$OLD_ID.desktop" > "$OVERRIDE"
else
    echo "  $OVERRIDE exists and was not made by this script; leaving it alone"
fi

say "Restarting AgentNemo"
quit_running
echo "  The next window you open runs the new build."

owner=$(busctl --user status org.freedesktop.FileManager1 2>/dev/null | sed -n 's/^CommandLine=//p' || true)
case "$owner" in
    *agentnemo*) ;;
    *) echo
       echo "Log out and back in once so 'Show in folder' (Firefox, VS Code, ...) opens AgentNemo." ;;
esac

say "Done. AgentNemo is installed in $prefix."
