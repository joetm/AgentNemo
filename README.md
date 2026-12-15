# AgentNemo

AgentNemo is a file manager for Linux, based on
[GNOME Files (Nautilus)](https://gitlab.gnome.org/GNOME/nautilus) 46.4 with
Ubuntu 24.04's patches. It installs next to Nautilus and keeps its own settings.

It is an independent project, not affiliated with or supported by GNOME or
Ubuntu. Please don't report its issues to them.

## What it adds

- **Columns view**: browse folders side by side (Miller columns). The view button
  goes through grid, list and columns.
- **Disk space panel** in the sidebar, with the free space of the current disk.
- **Disk usage**: click the disk space panel to see what takes up the space in
  the current folder. It goes away when leaving the folder.
- **Text size** setting in the main menu, and more zoom levels.
- **Smooth transitions** between folders and views. Off by default, see the
  preferences.
- **Transparent window background** (experimental), in the preferences.

| Shortcut | Action |
|---|---|
| Ctrl+1 | List view |
| Ctrl+2 | Grid view |
| Ctrl+3 | Columns view |
| Ctrl+4 | Show or hide the disk usage |

## Build and run

It is developed on Ubuntu 24.04. With source repositories (`deb-src`) enabled:

```sh
sudo apt build-dep nautilus
meson setup build
./run-agentnemo.sh
```

`run-agentnemo.sh` builds and runs it from this folder, without installing. It
first quits any AgentNemo which is already running.

To install it in `/usr/local` and make it your default file manager:

```sh
./deploy-agentnemo.sh
./deploy-agentnemo.sh --uninstall   # to undo it
```

Run the tests with `meson test -C build`.

## License

GPL-3.0-or-later, like Nautilus. See [LICENSE](LICENSE).

AgentNemo is a modified version of Nautilus, changed since December 2026. The
copyright of the original code belongs to the Nautilus contributors. This
repository starts from Ubuntu's package `1:46.4-0ubuntu0.2`, commit `49295ebc0`
of <https://git.launchpad.net/ubuntu/+source/nautilus>, where its earlier
history can be found.
