#!/bin/sh
# Load (or reload) the installed AppArmor profile so it takes effect
# without a reboot. Skipped for staged installs (DESTDIR) and when not
# running as root (e.g. packaging), where the package scripts handle it.

profile="$1"

if [ -n "$DESTDIR" ]; then
    exit 0
fi

if [ "$(id -u)" -ne 0 ]; then
    echo "Not running as root: load the AppArmor profile with" >&2
    echo "  sudo apparmor_parser -r $profile" >&2
    exit 0
fi

if command -v apparmor_parser >/dev/null 2>&1 && [ -d /sys/kernel/security/apparmor ]; then
    echo "Loading AppArmor profile $profile"
    apparmor_parser -r "$profile" || echo "Warning: failed to load $profile" >&2
fi

exit 0
